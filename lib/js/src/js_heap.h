// The heap's cells: strings, shapes, objects, environments and compiled code, the names that properties are keyed by,
// and the collector.

#pragma once

#include "pr/assert.h"
#include "pr/js.h"
#include "pr/js_class.h"
#include "pr/js_module.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/random.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/regex.h"
#include "pr/text_buffer.h"
#include "pr/time_zone.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An index that names nothing.
constexpr uint32_t kJsNone = 0xffffffffu;

// ---------------------------------------------------------------------------------------------------------------------
// Values
//
// An object or a string is its cell's pointer, whose top 16 bits are zero. The other values sit outside the pointers:
// the constants below 16, of which undefined is zero so that zeroed memory reads as undefined, a number as its bits
// offset by 2^49, so that every number is at least the offset, and between the pointers and the numbers, a BigInt that
// fits in 48 bits as its two's complement offset by 2^48. A NaN is the one canonical NaN. A BigInt that fits in 48 bits
// is never a cell, so two BigInts are equal exactly when both are inline with the same bits, or both are cells with the
// same digits.

// The bits of the constants, and the bounds of the pointers and the numbers.
constexpr uint64_t kJsUndefinedBits = 0;
constexpr uint64_t kJsNullBits = 0x02;
constexpr uint64_t kJsFalseBits = 0x06;
constexpr uint64_t kJsTrueBits = 0x07;
constexpr uint64_t kJsHoleBits = 0x0e;       // an array's missing element, and a binding before its declaration
constexpr uint64_t kJsSmallestPointer = 0x10;
constexpr uint64_t kJsNumberOffset = uint64_t(1) << 49;
constexpr uint64_t kJsBigIntOffset = uint64_t(1) << 48;

// The number of the types of a typed array's elements (JsElementType).
constexpr uint32_t kJsElementTypeCount = 12;

// The range of a BigInt that a value holds inline.
constexpr int64_t kJsInlineBigIntMin = -(int64_t(1) << 47);
constexpr int64_t kJsInlineBigIntMax = (int64_t(1) << 47) - 1;

// The bits of the one NaN that a value holds, which every NaN becomes.
constexpr uint64_t kJsCanonicalNan = 0x7ff8000000000000ull;

// The value of a number, and the number of a value that holds one.
inline PrJsValue jsNumber(double value) {
    uint64_t bits = 0;
    prMemCopy(&bits, &value, sizeof(bits));
    if (value != value)
        bits = kJsCanonicalNan;
    return {bits + kJsNumberOffset};
}
inline double jsNumberOf(PrJsValue value) {
    uint64_t bits = value.bits - kJsNumberOffset;
    double number = 0;
    prMemCopy(&number, &bits, sizeof(number));
    return number;
}

// The kind of a value.
inline bool jsIsNumber(PrJsValue value) {
    return value.bits >= kJsNumberOffset;
}
inline bool jsIsCell(PrJsValue value) {
    return (value.bits >> 48) == 0 && value.bits >= kJsSmallestPointer;
}
inline bool jsIsUndefined(PrJsValue value) {
    return value.bits == kJsUndefinedBits;
}
inline bool jsIsNull(PrJsValue value) {
    return value.bits == kJsNullBits;
}
inline bool jsIsNullish(PrJsValue value) {
    return value.bits == kJsUndefinedBits || value.bits == kJsNullBits;
}
inline bool jsIsBool(PrJsValue value) {
    return value.bits == kJsFalseBits || value.bits == kJsTrueBits;
}
inline bool jsIsHole(PrJsValue value) {
    return value.bits == kJsHoleBits;
}
inline bool jsIsInlineBigInt(PrJsValue value) {
    return (value.bits >> 48) == 1;
}

// The value of a BigInt in the inline range, and the BigInt of a value that holds one inline.
inline PrJsValue jsInlineBigInt(int64_t value) {
    return {kJsBigIntOffset | (uint64_t(value) & (kJsBigIntOffset - 1))};
}
inline int64_t jsInlineBigIntOf(PrJsValue value) {
    // The low 48 bits, sign-extended.
    return int64_t(value.bits << 16) >> 16;
}

// The value of a boolean.
inline PrJsValue jsBool(bool value) {
    return {value ? kJsTrueBits : kJsFalseBits};
}

// The constants as values.
constexpr PrJsValue kJsUndefined = {kJsUndefinedBits};
constexpr PrJsValue kJsNull = {kJsNullBits};
constexpr PrJsValue kJsHole = {kJsHoleBits};

// ---------------------------------------------------------------------------------------------------------------------
// Cells

// What a cell is. A free cell's kind is zero.
enum {
    JsCellKind_Free,
    JsCellKind_String,
    JsCellKind_Object,
    JsCellKind_Shape,
    JsCellKind_Environment,
    JsCellKind_Code,
    JsCellKind_Accessor,
    JsCellKind_Symbol,
    JsCellKind_Weak,
    JsCellKind_Entry,
    JsCellKind_BigInt,
    JsCellKind_Host,            // a library's cell (prJsCellCreate)
};
typedef uint8_t JsCellKind;

// The header of every cell of the heap.
struct JsCell {
    JsCellKind kind;
    bool large : 1;             // allocated alone after a JsLargeHeader, rather than in a page
    bool old : 1;               // a collection found it alive, which the write barrier reads beside the cell itself
    bool remembered : 1;        // an old cell written since the last collection, in its heap's remembered set
    bool ephemeronKey : 1;      // a weak map's key, whose marking marks the values that wait for it (markEphemerons)
    bool kept : 1;              // in its heap's kept objects, which hold it once
};

// ---------------------------------------------------------------------------------------------------------------------
// Pages
//
// A cell of at most kJsLargestSmallCell bytes lives in a page: kJsPageSize bytes at a multiple of kJsPageSize, which
// holds cells of one size class, so that a cell finds its page from its own address. A page's mark bits lie beside its
// cells, one for each kJsGranule bytes. A larger cell is allocated alone, after a JsLargeHeader that holds its mark.
//
// The collector is generational, and its marks are sticky: a cell that a collection marks stays marked after it, and is
// old, and a cell allocated since is unmarked, and young. A minor collection marks the young cells that the roots and
// the old cells written since the last collection reach (jsWriteBarrier), and frees the young cells that it does not
// mark. A full collection clears every mark first, and frees every cell that it does not mark.
//
// A full collection that allocation starts marks incrementally, in steps between which script runs, and a cell that a
// step traces is old from then on, so that the write barrier records a write to it as it does any old cell's. The final
// step, with script stopped, marks the roots again and traces again the cells written since marking started, before it
// frees what is unmarked. A cell allocated while marking runs is unmarked, and lives if the final step finds it
// reachable.
//
// A collection sweeps its pages lazily, a full one every page and a minor one those that allocation took cells from
// since the last: allocation sweeps a page of a size class whose free cells run out, and steps sweep the rest before
// the next collection starts. A collection makes a cell old as it traces it, so that the write barrier sees each live
// cell as old from the end of the collection, whether or not the sweep has reached its page; and it finalizes a dead
// wrapper at once, since the wrapper's host finds it by its handle until then.

struct JsHeap;

// The size of a page, the unit of its mark bits, and the largest cell that a page holds.
constexpr size_t kJsPageSize = size_t(1) << 16;
constexpr size_t kJsGranule = 16;
constexpr size_t kJsLargestSmallCell = 2048;

// The number of size classes, whose sizes js_heap.cpp lists.
constexpr uint32_t kJsSizeClassCount = 20;

// Where a page is in its life: its class's page that allocation takes cells from, a page with free cells that waits for
// its turn, a page with none, or one whose dead cells the sweep has yet to free.
enum {
    JsPageState_Current,
    JsPageState_Available,
    JsPageState_Full,
    JsPageState_Unswept,
};
typedef uint8_t JsPageState;

// A page's header, which its cells follow.
struct JsPage {
    JsHeap* heap;
    uint32_t cellSize;
    uint32_t first;             // the offset of the first cell
    uint32_t count;             // the cells
    uint32_t sizeClass;
    uint32_t index;             // in the heap's pages
    JsPageState state;
    bool young;                          // it was its class's current page since the last collection
    struct JsFreeCell* PR_NULLABLE free; // its free cells, while it is available
    uint64_t marks[kJsPageSize / kJsGranule / 64];
};

// The header of a large cell, which the cell follows. The heap counts a large cell's bytes with the memory that its
// objects keep outside it (jsHeapAdjustExternal), so that large cells that die are collected as often as their bytes
// ask, not as one allocation each.
struct alignas(16) JsLargeHeader {
    JsHeap* heap;
    uint64_t size;
    bool marked;
};

// The page of a cell that is not large.
inline JsPage* jsPageOf(const JsCell* cell) {
    return reinterpret_cast<JsPage*>(uintptr_t(cell) & ~uintptr_t(kJsPageSize - 1));
}

// The header of a large cell.
inline JsLargeHeader* jsLargeHeaderOf(const JsCell* cell) {
    return reinterpret_cast<JsLargeHeader*>(const_cast<JsCell*>(cell)) - 1;
}

// The bit of a cell in its page's marks.
inline size_t jsMarkBit(const JsCell* cell) {
    return (uintptr_t(cell) & (kJsPageSize - 1)) / kJsGranule;
}

// Returns true if the collection that is running has marked the cell.
inline bool jsCellIsMarked(const JsCell* cell) {
    if (cell->large)
        return jsLargeHeaderOf(cell)->marked;
    size_t bit = jsMarkBit(cell);
    return (jsPageOf(cell)->marks[bit / 64] >> (bit % 64)) & 1;
}

// The heap that a cell belongs to.
inline JsHeap* jsCellHeap(const JsCell* cell) {
    return cell->large ? jsLargeHeaderOf(cell)->heap : jsPageOf(cell)->heap;
}

// Adds an old cell to its heap's remembered set (jsWriteBarrier).
void jsRemember(JsCell* cell);

// The write barrier: code that stores a value into a cell, or into what the cell owns, calls it with the cell, with no
// collection between the two. An old cell that is written joins its heap's remembered set, which the next minor
// collection traces, so that a young cell that only an old one reaches lives.
inline void jsWriteBarrier(const JsCell* cell) {
    if (cell->old && !cell->remembered)
        jsRemember(const_cast<JsCell*>(cell));
}

// A library's cell (prJsCellCreate), whose bytes follow its header.
struct alignas(16) JsHostCell : JsCell {
    const PrJsCellClass* cellClass;
};

// The bytes of a library's cell, and the cell of its bytes.
inline void* jsHostCellBytes(JsHostCell* cell) {
    return cell + 1;
}
inline JsHostCell* jsHostCellOf(void* bytes) {
    return static_cast<JsHostCell*>(bytes) - 1;
}

// A free cell in a page, which links the next free cell of its size class.
struct JsFreeCell : JsCell {
    JsFreeCell* PR_NULLABLE nextFree;
};

// The value's cell, or null if it holds none, and the value of a cell.
inline JsCell* PR_NULLABLE jsCellOf(PrJsValue value) {
    return jsIsCell(value) ? reinterpret_cast<JsCell*>(uintptr_t(value.bits)) : nullptr;
}
inline PrJsValue jsCellValue(const JsCell* cell) {
    return {uint64_t(uintptr_t(cell))};
}

// An immutable string, whose text follows the cell as WTF-8 in its one form: a surrogate pair is always the four bytes
// of its code point, and only a lone surrogate takes three. JavaScript indexes a string by UTF-16 code units. A
// position in the text is a byte offset, and the offset two bytes into a four-byte sequence lies between the halves of
// its pair. A string is ASCII exactly when its size is its length, and then unit `i` is byte `i`.
//
// A string made by concatenation can be a rope, which holds the two strings that it joins in place of its text, so that
// a string built by appending to it over and over is not copied at each append. A rope's text is made the first time
// something reads it, in a buffer that the string then owns. Its size and length are known from the start; its hash is
// known once it is flat.
struct JsString : JsCell {
    mutable uint8_t form;       // JsStringForm
    uint32_t size;              // bytes
    uint32_t length;            // UTF-16 code units
    mutable uint32_t hash;      // of the bytes, once the string is flat
    uint32_t atom;              // the string's name if it is interned, or kJsNone

    // The offset of each kJsStringStride-th unit, which a string that is not ASCII builds when it first needs one.
    mutable uint32_t* PR_NULLABLE index;
};

// Where a string's text is.
enum {
    JsStringForm_Flat,          // after the string
    JsStringForm_Rope,          // nowhere yet: a JsRope follows the string
    JsStringForm_Flattened,     // in a buffer that the string owns, whose address follows the string
};
typedef uint8_t JsStringForm;

// The strings that a rope joins, `left` and then `right`, neither of them empty.
struct JsRope {
    const JsString* left;
    const JsString* right;
};

// The units between the entries of a string's index.
constexpr uint32_t kJsStringStride = 64;

// The halves of a rope.
inline const JsRope* jsStringRope(const JsString* string) {
    return reinterpret_cast<const JsRope*>(string + 1);
}

// Makes a rope's text, which the string then owns, and lets go of the strings that it joined.
void jsStringFlatten(const JsString* string);

// The string's text, which a rope makes when it is first read.
inline const char* jsStringBytes(const JsString* string) {
    if (string->form == JsStringForm_Flat)
        return reinterpret_cast<const char*>(string + 1);
    if (string->form == JsStringForm_Rope)
        jsStringFlatten(string);
    return *reinterpret_cast<const char* const*>(string + 1);
}
inline PrStringView jsStringView(const JsString* string) {
    return {jsStringBytes(string), string->size};
}

// Returns true if the string is ASCII, whose units are its bytes.
inline bool jsStringIsAscii(const JsString* string) {
    return string->size == string->length;
}

// The value's string, or null if it is no string.
inline JsString* PR_NULLABLE jsStringOf(PrJsValue value) {
    JsCell* cell = jsCellOf(value);
    return cell != nullptr && cell->kind == JsCellKind_String ? static_cast<JsString*>(cell) : nullptr;
}

// A symbol: a value of its own identity, which keys properties as a name does. Its name is its id with kJsSymbolName
// set, in the heap's symbols, which a symbol leaves when it is freed.
struct JsSymbol : JsCell {
    JsString* PR_NULLABLE description;
    uint32_t id;
    bool registered;            // Symbol.for (ecma262/#sec-symbol.for) made the symbol, and its description is its key
                                // in the registry
    bool isPrivate;             // a class's private name, which keys a private element and no listing of keys shows
};

// A Map's or a Set's entry (js_collection.cpp), which a list in the order of addition links. A deleted entry leaves the
// list but keeps its next, so that an iterator that stands on it goes on to the entries after it. The list ends in a
// sentinel, which the next entry that is added fills, so that every chain of nexts reaches the entries added later.
struct JsEntry : JsCell {
    uint32_t hash;                      // the key's hash, which the collection's index finds it by
    PrJsValue key;                      // the hole for a deleted entry and the sentinel
    PrJsValue value;                    // a Map's value
    JsEntry* PR_NULLABLE next;          // the entry added after it, or null for the sentinel
    JsEntry* PR_NULLABLE previous;      // the live entry before it in the list, which the collector does not trace: an
                                        // entry in the list keeps the one before it alive
};

// The bit of a name that makes it a symbol's.
constexpr uint32_t kJsSymbolName = 0x80000000u;

// Returns true if a name is a symbol's.
inline bool jsNameIsSymbol(uint32_t name) {
    return (name & kJsSymbolName) != 0;
}

// The value's symbol, or null if it is no symbol.
inline JsSymbol* PR_NULLABLE jsSymbolOf(PrJsValue value) {
    JsCell* cell = jsCellOf(value);
    return cell != nullptr && cell->kind == JsCellKind_Symbol ? static_cast<JsSymbol*>(cell) : nullptr;
}

// An immutable BigInt outside the inline range: its sign, and the 64-bit limbs of its magnitude, least significant
// first, which follow the cell. The most significant limb is not zero.
struct JsBigInt : JsCell {
    bool negative;
    uint32_t length;            // limbs
};

// The limbs of a BigInt cell.
inline const uint64_t* jsBigIntLimbs(const JsBigInt* bigint) {
    return reinterpret_cast<const uint64_t*>(bigint + 1);
}

// The value's BigInt cell, or null if it holds none: an inline BigInt holds no cell.
inline JsBigInt* PR_NULLABLE jsBigIntOf(PrJsValue value) {
    JsCell* cell = jsCellOf(value);
    return cell != nullptr && cell->kind == JsCellKind_BigInt ? static_cast<JsBigInt*>(cell) : nullptr;
}

// Returns true if the value is a BigInt, inline or a cell.
inline bool jsIsBigInt(PrJsValue value) {
    return jsIsInlineBigInt(value) || jsBigIntOf(value) != nullptr;
}

// The symbols that the language names, which every realm of a heap shares.
enum {
    JsWellKnown_AsyncDispose,
    JsWellKnown_AsyncIterator,
    JsWellKnown_Dispose,
    JsWellKnown_HasInstance,
    JsWellKnown_IsConcatSpreadable,
    JsWellKnown_Iterator,
    JsWellKnown_Match,
    JsWellKnown_MatchAll,
    JsWellKnown_Replace,
    JsWellKnown_Search,
    JsWellKnown_Species,
    JsWellKnown_Split,
    JsWellKnown_ToPrimitive,
    JsWellKnown_ToStringTag,
    JsWellKnown_Unscopables,
    JsWellKnown_Count,
};
typedef uint8_t JsWellKnown;

// A getter and a setter, which an accessor property's slot holds.
struct JsAccessor : JsCell {
    PrJsValue getter;
    PrJsValue setter;
};

// The attributes of a property.
enum {
    JsPropertyFlag_Writable = 1 << 0,
    JsPropertyFlag_Enumerable = 1 << 1,
    JsPropertyFlag_Configurable = 1 << 2,
    JsPropertyFlag_Accessor = 1 << 3,     // the slot holds a JsAccessor
    JsPropertyFlag_Default = JsPropertyFlag_Writable | JsPropertyFlag_Enumerable | JsPropertyFlag_Configurable,
    JsPropertyFlag_Hidden = JsPropertyFlag_Writable | JsPropertyFlag_Configurable,
};
typedef uint8_t JsPropertyFlags;

// A transition from a shape to the shape with one more property.
struct JsTransition {
    uint32_t name;
    JsPropertyFlags flags;
    struct JsShape* shape;
};

// The layout of an object's named properties: a chain of shapes, each adding one property in a slot after its parent's.
// Objects that gain the same properties in the same order share a shape. A shape keeps its parent alive, and not the
// shapes that its transitions lead to: a collection removes the transitions to shapes that died, so that layouts that
// no object has any more, as objects keyed by ids make, do not accumulate.
struct JsShape : JsCell {
    JsShape* PR_NULLABLE parent;
    uint32_t name;              // the property that this shape adds, or kJsNone for a root
    uint32_t slot;
    uint32_t count;             // the properties of the chain
    JsPropertyFlags flags;
    RawArray<JsTransition> transitions;

    // The transitions by name and flags (jsTransitionKey), of a shape with more than a few, which fewer find by a scan.
    struct JsHashTable* PR_NULLABLE transitionIndex;

    // A table from each name in the chain to the shape that adds it, so that a lookup does not walk the chain. A shape
    // never changes, so the table is built on the first lookup of a long chain and kept until the shape is freed.
    struct JsShapeTable* PR_NULLABLE table;
};

// A property of an object keyed by an array index, outside an array's dense elements.
struct JsIndexedEntry {
    uint32_t index;
    JsPropertyFlags flags;
    PrJsValue value;
};

// A named property of an object in dictionary mode.
struct JsDictionaryEntry {
    uint32_t name;
    JsPropertyFlags flags;
    PrJsValue value;
};

// What kind of object an object is, which decides its internal slots and its exotic behavior.
enum {
    JsObjectClass_Plain,
    JsObjectClass_Array,
    JsObjectClass_Function,         // a function of script
    JsObjectClass_Native,           // a function of the host or of the builtins
    JsObjectClass_Bound,            // a bound function, which Function.prototype.bind
                                    // (ecma262/#sec-function.prototype.bind) makes
    JsObjectClass_Error,
    JsObjectClass_Arguments,
    JsObjectClass_RawJson,          // JSON.rawJSON's object, [[IsRawJSON]], whose text stringify writes
    JsObjectClass_MappedArguments,  // a sloppy function's arguments of simple parameters
                                    // (ecma262/#sec-arguments-exotic-objects): each element that `elements` maps by its
                                    // index to a slot of `environment` is the parameter's binding
    JsObjectClass_Boolean,
    JsObjectClass_Number,
    JsObjectClass_String,
    JsObjectClass_Wrapper,          // a host handle's wrapper
    JsObjectClass_Forwarding,       // a host handle's wrapper that forwards to what it presents
                                    // (PrJsHostClass::presentsFn)
    JsObjectClass_Date,             // a Date, whose time value is `primitive`
    JsObjectClass_Symbol,           // a Symbol object, whose symbol is `primitive`
    JsObjectClass_BigInt,           // a BigInt object, whose BigInt is `primitive`
    JsObjectClass_ArrayIterator,
    JsObjectClass_StringIterator,
    JsObjectClass_Map,
    JsObjectClass_Set,
    JsObjectClass_MapIterator,
    JsObjectClass_SetIterator,
    JsObjectClass_WeakMap,               // a WeakMap, whose JsWeak is `primitive`
    JsObjectClass_WeakSet,               // a WeakSet, whose JsWeak is `primitive`
    JsObjectClass_WeakRef,               // a WeakRef, whose JsWeak is `primitive`
    JsObjectClass_FinalizationRegistry,  // a FinalizationRegistry, whose JsWeak is `primitive`
    JsObjectClass_Promise,               // a promise: its JsPromiseState in `magic`, its result in `primitive`, and
                                         // while it is pending, its reactions in `elements`
    JsObjectClass_AsyncFunction,         // the state of an async function's call, as a generator's: its promise is
                                         // `primitive`
    JsObjectClass_Generator,             // a generator: its function in `target` and `code`, and while it is suspended,
                                         // its registers in `elements`, its environment, and in `length` where it
                                         // resumes
    JsObjectClass_AsyncGenerator,        // an async generator: as a generator, and the queue of its requests in `home`
    JsObjectClass_AsyncFromSyncIterator, // an async iterator of a sync iterator: the sync iterator in `primitive`, and
                                         // its next in `elements` (ecma262/#sec-createasyncfromsynciterator)
    JsObjectClass_RegExp,                // a RegExp, whose pattern is `regex`, source `primitive`, flags `magic`'s low
                                         // byte, and realm `realm`
    JsObjectClass_ArrayBuffer,           // an ArrayBuffer, whose bytes are `arrayBuffer`, and the owner of a host's
                                         // bytes in `primitive` (prJsObjectCreateArrayBufferOver)
    JsObjectClass_TypedArray,            // a typed array: its buffer in `target`, and where it lies in it in `view`
    JsObjectClass_DataView,              // a DataView: its buffer in `target`, and where it lies in it in `view`
    JsObjectClass_Proxy,                 // a Proxy: its target in `target` and its handler in `home`, both null once it
                                         // is revoked, and its JsProxyFlags in `magic`
    JsObjectClass_ObservableList,        // the handler of an observable array, which no script reaches: the backing
                                         // list in `elements`, the owner in `primitive`, and the hooks in
                                         // `nativeContext`
    JsObjectClass_NamedProperties,       // a named properties object (prJsObjectCreateNamedProperties), whose host
                                         // answers for its named properties with `namedFn` and `nativeContext`
    JsObjectClass_RegExpStringIterator,  // a RegExp's string iterator: its matcher in `target`, its string in
                                         // `primitive`, and its JsRegExpIteratorFlags in `magic`
    JsObjectClass_PairIterator,          // a host interface's default iterator (webidl/#es-default-iterator-object):
                                         // the wrapper that it iterates in `target`, the interface's iterator prototype
                                         // in `home`, its PrJsIterationKind in `magic`, and its index in `length`
    JsObjectClass_KeysIterator,          // a for-in loop's iterator, which no script reaches: the object whose keys it
                                         // iterates in `target`, the keys in `elements`, and its position in `length`
    JsObjectClass_Record,                // a record of the engine's own, which no script reaches, as a promise's
                                         // reaction is: its maker gives its internal slots their meaning
    JsObjectClass_Module,                // a module, which no script reaches: its record in `nativeContext`
                                         // (js_module.h), which it owns
    JsObjectClass_ModuleState,           // a module's body, suspended as a generator is: its module in `home`, and the
                                         // promise of a body that awaits in `primitive`
    JsObjectClass_IteratorHelper,        // an iterator helper (ecma262/#sec-%iteratorhelperprototype%-object), whose
                                         // state js_iterator_helpers.cpp lays out
    JsObjectClass_WrapForValidIterator,  // an iterator that Iterator.from wraps: the iterator and its next in
                                         // `elements`
    JsObjectClass_DisposeCapability,     // a DisposeCapability, which no script reaches, as js_dispose.cpp lays out
    JsObjectClass_DisposableStack,       // a DisposableStack: its capability in `target`, 1 in `magic` once disposed
    JsObjectClass_AsyncDisposableStack,  // an AsyncDisposableStack, as a DisposableStack
};
typedef uint8_t JsObjectClass;

// What a proxy can do, which its target decided when it was made: a proxy of a function is called, and of a constructor
// constructed.
enum {
    JsProxyFlag_Callable = 1 << 0,
    JsProxyFlag_Constructor = 1 << 1,
    JsProxyFlag_ObservableArray = 1 << 2,   // an observable array, whose internal methods answer for its handler
    JsProxyFlag_Opaque = 1 << 3,            // an opaque object (prJsObjectCreateOpaque), whose internal methods refuse
    JsProxyFlag_StandsFor = 1 << 4,         // a host's proxy that is, to prJsValueHandle, the wrapper in its primitive
};
typedef uint32_t JsProxyFlags;

struct JsCode;
struct JsEnvironment;

// An open-addressed table from a key of 64 bits, a pointer or a number, to a number. It never holds the key 0. Its keys
// are 64 bits wide on every target, so that a number's bits are its key where a pointer is narrower.
struct JsHashTable {
    RawArray<uint64_t> keys;
    RawArray<uint32_t> values;
    uint32_t count;

    void reset();
    void clear();

    // Returns the slot of `key`, or kArrayMissing if the table does not hold it.
    uint32_t find(uint64_t key) const;

    bool contains(uint64_t key) const { return find(key) != kArrayMissing; }
    uint32_t* findOrInsert(uint64_t key, uint32_t initial);
    void remove(uint64_t key);
};

// The lookup table of a long shape chain (JsShape::table): each name's slot, and the flags of each slot.
struct JsShapeTable {
    JsHashTable slots;                   // a name plus one to its slot
    RawArray<JsPropertyFlags> flags;     // by slot
};

struct JsRealm;
struct JsCallInfo;
struct JsArrayBuffer;
struct JsBufferView;

// A builtin or host function. Returns false with an exception pending.
typedef bool (*JsNativeFn)(JsCallInfo* call);

// The properties of an object that most objects have none of: those keyed by an array index outside an array's dense
// elements, and the named properties of an object in dictionary mode, which has no shape.
struct JsPropertyStore {
    // The indexed properties in no order, which they are sorted into, by ascending index, when their keys are listed,
    // so that adding them in any order costs no more than their number. A store of many keeps an index from each
    // property's index to its entry.
    RawArray<JsIndexedEntry> indexed;
    JsHashTable* PR_NULLABLE indexedIndex;
    bool indexedSorted;

    // The named properties in the order they were added. A removed one leaves a hole, an entry named kJsNone, until the
    // holes are half of the entries and the entries close up, so that removing many costs no more than their number.
    RawArray<JsDictionaryEntry> dictionary;
    uint32_t dictionaryHoles;

    // An index from each name in a long dictionary to its entry, so that a lookup does not scan the entries. Removing
    // an entry drops the index, and the next lookup rebuilds it.
    JsHashTable* PR_NULLABLE dictionaryIndex;
};

// An object. Named properties are in `slots`, laid out by `shape`, or in its store's dictionary once it has no shape. A
// property keyed by an array index is in its store's indexed properties, unless it is an element of an array's dense
// elements, which reach at most to its length. A name is never an array index, so the two never hold the same key.
//
// What an object's class adds is in the struct of its family, which follows the object in its cell and which jsAs
// reaches: an array's elements, a function's code, a wrapper's handle. An object that every family lacks, such as a
// plain object, is no more than this.
struct JsObject : JsCell {
    JsObjectClass objectClass;
    bool extensible : 1;
    bool weaklyHeld : 1;           // a weak collection's key or a weak reference's target, whose identity script
                                   // observes
    bool isConstructor : 1;        // a native function that new may call
    bool lengthReadOnly : 1;       // an array whose length is not writable, which takes no index past it
    bool cacheWatched : 1;         // a prototype, or a realm's global object or lexicals: an object whose structural
                                   // changes invalidate the property caches (JsHeap::cacheEpoch)
    bool slotsApart : 1;           // its slots outgrew those in its cell, and are allocated apart from it
    bool htmlDda : 1;              // [[IsHTMLDDA]] (ecma262/#sec-IsHTMLDDA-internal-slot): typeof and ToBoolean take it
                                   // for undefined, and == for undefined and null
    bool immutablePrototype : 1;   // [[SetPrototypeOf]] accepts only the prototype that it has
                                   // (ecma262/#sec-immutable-prototype-exotic-objects)
    mutable uint32_t identityHash; // the hash of the object as a key of a Map or a Set, or 0 until one needs it
    JsShape* PR_NULLABLE shape;
    JsObject* PR_NULLABLE proto;

    // The values of the shape's properties, by slot: in the cell after its family's fields, as many as it was made with
    // room for (jsObjectCreateWithSlots), and apart from it once they outgrow them.
    PrJsValue* PR_NULLABLE slots;
    uint32_t slotCount;
    uint32_t slotCapacity;
    JsPropertyStore* PR_NULLABLE store; // the indexed and dictionary properties, once it has any
};

// An array: its dense elements, with kJsHole for a missing one, and its length.
struct JsArrayObject : JsObject {
    RawArray<PrJsValue> elements;
    uint32_t length;

    static bool holds(JsObjectClass objectClass) {
        return objectClass == JsObjectClass_Array;
    }
};

// A function of script: its code, the environment that it closes over, and its realm. A method's home object is the
// object whose prototype super reads; a class constructor's is its prototype, and its fields are key and initializer
// pairs in `elements`.
struct JsFunctionObject : JsObject {
    JsRealm* PR_NULLABLE realm;
    JsCode* PR_NULLABLE code;
    JsEnvironment* PR_NULLABLE environment;
    JsObject* PR_NULLABLE home;
    RawArray<PrJsValue> elements;

    static bool holds(JsObjectClass objectClass) {
        return objectClass == JsObjectClass_Function;
    }
};

// A function of the builtins or of a host: the builtin's function, or the host's and its context. `magic` is a
// builtin's own number, for a function that serves several names, or a host function's arguments that a call must pass
// (PrJsMemberFlag_RequiresArguments). A builtin keeps what it closes over in `target`, `home` and `primitive`.
struct JsNativeObject : JsObject {
    JsRealm* PR_NULLABLE realm;
    JsNativeFn PR_NULLABLE native;
    void* PR_NULLABLE nativeContext;
    PrJsNativeFn PR_NULLABLE hostFn;
    const PrJsHandleGetter* PR_NULLABLE handleGetter;   // a host getter's fast form (PrJsMember::handleGetter)
    JsObject* PR_NULLABLE target;
    JsObject* PR_NULLABLE home;
    PrJsValue primitive;
    uint32_t magic;
    bool returnsPromise;        // a host function's exception rejects the promise that it returns (ReturnsPromise)
    bool crossOrigin;           // a host member that script of another origin may use (PrJsMemberFlag_CrossOrigin)
    bool getter;                // a host accessor's getter, which runs without its realm's host call scope

    static bool holds(JsObjectClass objectClass) {
        return objectClass == JsObjectClass_Native;
    }
};

// A bound function, which Function.prototype.bind (ecma262/#sec-function.prototype.bind) makes: its target, receiver
// and arguments.
struct JsBoundObject : JsObject {
    JsObject* target;
    PrJsValue primitive;
    RawArray<PrJsValue> elements;

    static bool holds(JsObjectClass objectClass) {
        return objectClass == JsObjectClass_Bound;
    }
};

// A host handle's wrapper: its class, its handle, the realm that made it, and the internal values that the binding
// keeps with it (prJsWrapperSetInternal) in `elements`.
struct JsWrapperObject : JsObject {
    JsRealm* PR_NULLABLE realm;
    const PrJsHostClass* PR_NULLABLE hostClass;
    void* PR_NULLABLE handle;
    RawArray<PrJsValue> elements;

    static bool holds(JsObjectClass objectClass) {
        return objectClass == JsObjectClass_Wrapper || objectClass == JsObjectClass_Forwarding;
    }
};

// Every other class's internal slots, whose meaning each class's comment at JsObjectClass gives.
struct JsInternalObject : JsObject {
    JsObject* PR_NULLABLE target;
    JsObject* PR_NULLABLE home;
    PrJsValue primitive;
    RawArray<PrJsValue> elements;
    uint32_t length;
    uint32_t magic;
    JsCode* PR_NULLABLE code;
    JsEnvironment* PR_NULLABLE environment;
    JsRealm* PR_NULLABLE realm;
    void* PR_NULLABLE nativeContext;
    PrRegex* PR_NULLABLE regex;             // a RegExp's compiled pattern, which the object owns

    // An ArrayBuffer's bytes, or a typed array's or DataView's place in its buffer, or a Map's or a Set's entries and
    // index, which the object owns, or a named properties object's host function, or a Map's or a Set's iterator's next
    // entry.
    union {
        JsArrayBuffer* PR_NULLABLE arrayBuffer;
        JsBufferView* PR_NULLABLE view;
        struct JsCollectionIndex* PR_NULLABLE collectionIndex;
        PrJsNamedFn PR_NULLABLE namedFn;
        JsEntry* PR_NULLABLE entry;
        const void* PR_NULLABLE opaqueKind;
    };

    static bool holds(JsObjectClass objectClass) {
        return objectClass != JsObjectClass_Plain && objectClass != JsObjectClass_Error &&
            objectClass != JsObjectClass_Arguments && !JsArrayObject::holds(objectClass) &&
            !JsFunctionObject::holds(objectClass) && !JsNativeObject::holds(objectClass) &&
            !JsBoundObject::holds(objectClass) && !JsWrapperObject::holds(objectClass);
    }
};

// The object as the struct of its family, which its class must be of.
template <typename T>
inline T* PR_NONNULL jsAs(JsObject* object) {
    PR_ASSERT(T::holds(object->objectClass));
    return static_cast<T*>(object);
}
template <typename T>
inline const T* PR_NONNULL jsAs(const JsObject* object) {
    PR_ASSERT(T::holds(object->objectClass));
    return static_cast<const T*>(object);
}

// The realm that an object records, as a function of script, a builtin, a wrapper or an internal object does, or null
// for an object that records none.
inline JsRealm* PR_NULLABLE jsObjectRealm(const JsObject* object) {
    JsObjectClass objectClass = object->objectClass;
    if (JsFunctionObject::holds(objectClass))
        return jsAs<JsFunctionObject>(object)->realm;
    if (JsNativeObject::holds(objectClass))
        return jsAs<JsNativeObject>(object)->realm;
    if (JsWrapperObject::holds(objectClass))
        return jsAs<JsWrapperObject>(object)->realm;
    if (JsInternalObject::holds(objectClass))
        return jsAs<JsInternalObject>(object)->realm;
    return nullptr;
}

// The host class of a wrapper, or null for any other object.
inline const PrJsHostClass* PR_NULLABLE jsHostClassOf(const JsObject* object) {
    return object->objectClass == JsObjectClass_Wrapper ? jsAs<JsWrapperObject>(object)->hostClass : nullptr;
}

// The value's object, or null if it is no object.
inline JsObject* PR_NULLABLE jsObjectOf(PrJsValue value) {
    JsCell* cell = jsCellOf(value);
    return cell != nullptr && cell->kind == JsCellKind_Object ? static_cast<JsObject*>(cell) : nullptr;
}

// IsCallable (ecma262/#sec-iscallable). Returns true if the object is a function.
inline bool jsIsCallable(const JsObject* object) {
    return object->objectClass == JsObjectClass_Function || object->objectClass == JsObjectClass_Native ||
        object->objectClass == JsObjectClass_Bound || (object->objectClass == JsObjectClass_Proxy &&
            (jsAs<JsInternalObject>(object)->magic & JsProxyFlag_Callable) != 0);
}

// The variables of a scope that closures capture.
struct JsEnvironment : JsCell {
    JsEnvironment* PR_NULLABLE parent;
    RawArray<PrJsValue> variables;
};

// A try block of compiled code: the instructions that it covers, where its catch begins, and the register that receives
// the exception.
struct JsHandler {
    uint32_t start;
    uint32_t end;
    uint32_t target;
    uint32_t exception;
};

// How a function's code runs.
enum {
    JsCodeFlag_Strict = 1 << 0,
    JsCodeFlag_Arrow = 1 << 1,              // its this and arguments are its enclosing function's
    JsCodeFlag_Arguments = 1 << 2,          // it reads its arguments object
    JsCodeFlag_Script = 1 << 3,             // the top level of a script
    JsCodeFlag_Method = 1 << 4,             // a method, accessor, field initializer or static block: no prototype, and
                                            // no construction
    JsCodeFlag_ClassConstructor = 1 << 5,   // only new may call it
    JsCodeFlag_Derived = 1 << 6,            // a derived class's constructor, whose this super() binds
    JsCodeFlag_DefaultConstructor = 1 << 7, // the constructor of a class that writes none, which runs without code
    JsCodeFlag_Generator = 1 << 8,          // a call makes a generator, which runs the code past its parameters
    JsCodeFlag_Async = 1 << 9,              // a call returns a promise of the code's result, and the code may await
    JsCodeFlag_Module = 1 << 10,            // a module's body, whose generator is the module's state
    JsCodeFlag_SimpleParameters = 1 << 11,  // its parameters are names alone, without defaults, patterns or a rest

    // The code whose calls construct or suspend, which run in an execution of their own rather than as an activation in
    // their caller's chain of handlers (JsActivation).
    JsCodeFlag_OwnExecution = JsCodeFlag_ClassConstructor | JsCodeFlag_Generator | JsCodeFlag_Async,
};
typedef uint16_t JsCodeFlags;

// The name of what a call calls, by where the call's instruction is, for the message of a value that it cannot call.
struct JsCallee {
    uint32_t pc;
    uint32_t name;
};

// One entry of a property read's inline cache: where a receiver found the property. The entry is valid only in the
// epoch that filled it (JsHeap::cacheEpoch). In that epoch, a receiver with the same shape and the same prototype finds
// the property in the same place: in its own slot `slot` if `holder` is null, and otherwise at `value`, in the storage
// of the prototype `holder`.
struct JsPropertyCacheEntry {
    uint64_t epoch;
    JsShape* PR_NULLABLE shape;
    JsObject* PR_NULLABLE proto;
    JsObject* PR_NULLABLE holder;
    PrJsValue* PR_NULLABLE value;
    uint32_t slot;
    JsPropertyFlags flags;
    JsObjectClass objectClass;      // the receiver's class, since an exotic receiver of the same shape reads otherwise
};

// The number of entries in a property read's inline cache: the receivers of different layouts or prototypes that one
// read serves without a lookup, such as a walk over elements and text nodes.
constexpr uint32_t kJsPropertyCacheEntries = 4;

// The inline cache of a property read (JsOp_GetProp). A miss fills an entry that is not valid, or else replaces the
// entries in turn.
struct JsPropertyCache {
    JsPropertyCacheEntry entries[kJsPropertyCacheEntries];
    uint32_t next;              // the entry that the next miss replaces, if every entry is valid
};

// An entry of a property store's cache, valid only in the epoch that filled it (JsHeap::cacheEpoch): a receiver of
// `objectClass` and `shape` either has the property in `slot`, a writable data property, when `to` is `shape`, or gains
// it as `to` adds it, when its prototype is `proto`, it is extensible and no property cache watches it.
struct JsStoreCacheEntry {
    uint64_t epoch;
    JsShape* PR_NULLABLE shape;
    JsShape* PR_NULLABLE to;
    JsObject* PR_NULLABLE proto;
    uint32_t slot;
    JsObjectClass objectClass;
};

// The inline cache of a property store (JsOp_SetProp, JsOp_DefineNamedField): the receivers of different layouts or
// prototypes that one store serves without a lookup, as a base class's constructor serves its subclasses' instances. A
// miss fills an entry that is not valid, or else replaces the entries in turn.
struct JsStoreCache {
    JsStoreCacheEntry entries[kJsPropertyCacheEntries];
    uint32_t next;              // the entry that the next miss replaces, if every entry is valid
};

// The inline cache of a global read (JsOp_GetGlobal and JsOp_TypeofGlobal): where the binding was found, valid only in
// the epoch that filled it (JsHeap::cacheEpoch). The binding is a lexical declaration of the realm's scripts if
// `lexical` is true, and otherwise a property of the global object or of an object on its prototype chain, `holder`.
// `value` points to the binding's storage in that object.
struct JsGlobalCache {
    uint64_t epoch;
    JsObject* PR_NULLABLE holder;
    PrJsValue* PR_NULLABLE value;
    JsPropertyFlags flags;
    bool lexical;
};

// The state that an execution's handlers share (js_interp.h), and the heap.
struct JsExecution;
struct JsHeap;
struct JsInstruction;

// Runs the instruction at `ip` over the frame's registers `r`, in `environment`. Each handler passes the next
// instruction its state, so that the state stays in the registers of the arguments (PR_PRESERVE_NONE). Returns the next
// instruction, or null once the execution ends.
typedef const JsInstruction* PR_NULLABLE (PR_PRESERVE_NONE* JsOpHandler)(const JsInstruction* ip, PrJsValue* r,
    JsEnvironment* PR_NULLABLE environment, JsHeap* heap, JsExecution* execution);

// An instruction: its handler and four operands, which are registers, indices, or a jump's distance in instructions. An
// instruction that needs more operands is followed by an instruction that only holds them.
struct JsInstruction {
    JsOpHandler PR_NULLABLE handler;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
};

// The operand at `field` of an instruction, 0 to 3.
inline uint32_t* jsOperand(JsInstruction* instruction, uint32_t field) {
    switch (field) {
        case 0:
            return &instruction->a;
        case 1:
            return &instruction->b;
        case 2:
            return &instruction->c;
        default:
            return &instruction->d;
    }
}

// A binding around a direct eval, which the eval's code reaches in its scope's environment: its name, its kind as the
// compiler's bindings have kinds, and its slot, or an import's entry.
struct JsEvalBinding {
    uint32_t name;
    uint32_t location;
    uint8_t kind;
};

// The kinds of scope around a direct eval that have environments: a function's, a block's, a with's, a module's, or the
// body of a function whose parameters have expressions, whose vars are apart from them. An eval's own code's is a
// block's to the evals in it.
enum {
    JsEvalScopeKind_Function,
    JsEvalScopeKind_Block,
    JsEvalScopeKind_With,
    JsEvalScopeKind_Module,
    JsEvalScopeKind_Body,
};
typedef uint8_t JsEvalScopeKind;

// A scope around a direct eval that has an environment, with its bindings.
struct JsEvalScope {
    uint32_t firstBinding;      // in its code's evalBindings
    uint32_t bindingCount;
    JsEvalScopeKind kind;
    bool arrow;                 // an arrow's function scope
    bool method;                // the function scope of a method, whose code reaches super's properties
    bool derived;               // the function scope of a derived constructor, whose this is unbound until super()
    bool field;                 // the function scope of a field's initializer, whose code has no arguments
};

// A direct eval of a code (ecma262/#sec-performeval): the scopes around the call whose environments the eval's code
// reaches, innermost first, and how the caller's code lets that code read them.
struct JsEvalSite {
    uint32_t firstScope;        // in its code's evalScopes
    uint32_t scopeCount;
    uint32_t varScope;          // the scope, of the site's, whose function takes a sloppy eval's vars, or kJsNone for
                                // the global object
    bool strict;                // whether the caller's code at the call is strict
    bool newTarget;             // in a function, whose new.target the code reads
    bool inParameters;          // in a function's parameters, whose eval declares no var named arguments
    bool inArrow;               // in an arrow function with no other function around it, whose this is the top level's
};

// A function's compiled code: instructions over registers, the values that they name, and the functions inside it.
struct JsCode : JsCell {
    RawArray<JsInstruction> instructions;
    RawArray<JsPropertyCache> caches;       // the caches of the code's property reads, by each read's operand
    RawArray<JsStoreCache> storeCaches;     // the caches of the code's property stores, by each store's operand
    RawArray<JsGlobalCache> globalCaches;   // the caches of the code's global reads, by each read's operand
    RawArray<PrJsValue> constants;
    RawArray<PrRegex*> regexes;             // the regexes of its literals, each of which it holds
    RawArray<JsCode*> functions;
    RawArray<JsHandler> handlers;
    RawArray<uint32_t> lines;          // the source line of each instruction
    RawArray<JsCallee> callees;        // the calls whose callee has a name, by ascending pc
    RawArray<JsEvalSite> evalSites;    // its direct evals, by the operand of each call (JsOp_CallEval)
    RawArray<JsEvalScope> evalScopes;
    RawArray<JsEvalBinding> evalBindings;

    // Of a sloppy function of simple parameters that reads its arguments, by parameter: the slot of the function's
    // environment that holds the parameter, which its arguments object's element maps to, or kJsNone for a parameter
    // that a later one of its name hides. Empty for a function whose arguments object maps nothing.
    RawArray<uint32_t> mappedArguments;

    uint32_t name;                     // kJsNone for an anonymous function
    uint32_t paramCount;
    uint32_t length;                    // the parameters before the first with a default or the rest
    uint32_t registerCount;
    uint32_t environmentSize;           // the variables of its own environment, or 0 if it makes none
    JsCodeFlags flags;
    JsString* PR_NULLABLE source;       // the script's name, for messages
    JsString* PR_NULLABLE text;         // the text of the script that the function is of, or null for a script's code
    uint32_t textStart;                 // the function's source text (ecma262/#sec-function.prototype.tostring) in it
    uint32_t textEnd;
    JsObject* PR_NULLABLE module;       // the module whose code it is, which its imports read through, or null
};

// The kinds of error (PrJsErrorKind), each with its constructor in every realm.
constexpr uint32_t kJsErrorCount = PrJsErrorKind_SuppressedError + 1;

// The legacy static properties of a realm's %RegExp% (tc39/proposal-regexp-legacy-features): what the last match of a
// RegExp that %RegExp% made gave, which RegExp.$1 and its kin read. The match's slices are read from its subject when
// they are asked for, so that a match only notes where its groups are.
struct JsRegExpLegacy {
    PrJsValue input;            // [[RegExpInput]], a string, or the hole once a match invalidates the properties
    PrJsValue subject;          // the string of the last match, a string, or the hole once invalidated
    PrRegexGroup groups[10];    // the match and its first nine groups, kPrRegexGroupNone for one that took no part
    PrRegexGroup lastParen;     // the pattern's last group, or none for a pattern without one
};

// A waiter of Atomics.waitAsync (ecma262/#sec-dowait): the element that it waits on, by its shared buffer and its byte
// index there, as GetWaiterList keys it (ecma262/#sec-getwaiterlist), which a grow that moves the bytes leaves
// unchanged; its promise, which a notify or its timeout settles; and its realm, whose job settles the promise. The
// waiter keeps its buffer alive, so that no other buffer takes its place.
struct JsAsyncWaiter {
    struct JsInternalObject* buffer;
    size_t byteIndex;
    struct JsInternalObject* promise;
    struct JsRealm* realm;
    uint64_t timeout;                       // its id (PrJsTimeoutFn), or 0 for none
};

// What a library keeps for a heap or a realm (prJsHeapSetData, prJsRealmSetData), by its key.
struct JsHostData {
    const void* key;
    void* data;
    PrJsHeapDataDestroyFn destroy;
    PrJsHeapDataTraceFn PR_NULLABLE trace;
};

// Members that the host adds to a class (prJsRealmExtendClass), which wait for the class's objects: copies of the
// members, whose names are in `names`, which the extension owns, as the host's may not outlive the call.
struct JsClassExtension {
    PrJsMember* members;
    char* PR_NULLABLE names;
    uint32_t count;
    void* PR_NULLABLE context;
};

// A legacy factory function of a class (prJsRealmDefineLegacyFactory), whose name it owns. Until the realm makes the
// class, its holder's property is a placeholder, as the class's is, and the function is null.
struct JsClassFactory {
    PrRawString name;
    uint32_t length;
    PrJsNativeFn fn;
    void* PR_NULLABLE context;
    JsObject* PR_NULLABLE placeholder;          // null once the function is made
    JsObject* PR_NULLABLE function;
};

// A class that the host defined in a realm (prJsRealmDefineClass), whose objects the realm makes once something needs
// them (jsHostPrototypeMade, jsClassBuildFor): until then its holder's property is a placeholder, a function that is
// the property's getter and setter.
struct JsClassRecord {
    PrJsClassDesc desc;
    void* PR_NULLABLE context;
    PrRawString qualifiedName;                  // "<namespace>.<name>" for a namespace's class, or null
    JsObject* PR_NULLABLE placeholder;          // null once the class is made
    RawArray<JsClassExtension> extensions;      // those that wait for the class to be made
    RawArray<JsClassFactory> factories;
    bool built;
};

// A realm: its global object, the intrinsic objects that its builtins share, and the classes that hosts define in it.
struct JsRealm {
    struct JsHeap* heap;
    PrJsHostCallScope hostCallScope;    // prJsRealmSetHostCallScope, whose `enter` is null for none
    JsObject* global;
    JsObject* objectPrototype;
    JsObject* functionPrototype;
    JsObject* arrayPrototype;
    JsObject* arrayConstructor;         // %Array%, which ArraySpeciesCreate of another realm does not construct with
    JsObject* stringPrototype;
    JsObject* numberPrototype;
    JsObject* booleanPrototype;
    JsObject* PR_NONNULL errorPrototypes[kJsErrorCount];
    JsObject* throwTypeError;           // the %ThrowTypeError% of strict arguments' callee
    JsAccessor* functionCaller;         // a sloppy function's own caller and arguments (jsFunctionLegacyInit)
    JsAccessor* functionArguments;
    JsObject* evalFunction;             // %eval%, which a call of the name eval runs as a direct eval
    JsObject* regExpPrototype;
    JsObject* regExpConstructor;
    JsObject* regExpStringIteratorPrototype;
    JsRegExpLegacy regExpLegacy;
    JsObject* datePrototype;
    JsObject* symbolPrototype;
    JsObject* bigIntPrototype;
    JsObject* iteratorPrototype;
    JsObject* iteratorConstructor;              // %Iterator%
    JsObject* disposableStackPrototype;         // %DisposableStack.prototype%
    JsObject* asyncDisposableStackPrototype;    // %AsyncDisposableStack.prototype%
    JsObject* iteratorHelperPrototype;          // %IteratorHelperPrototype%
    JsObject* wrapForValidIteratorPrototype;    // %WrapForValidIteratorPrototype%
    JsObject* arrayIteratorPrototype;
    JsObject* stringIteratorPrototype;
    JsObject* mapPrototype;
    JsObject* setPrototype;
    JsObject* mapIteratorPrototype;
    JsObject* setIteratorPrototype;
    JsObject* arrayIteratorNext;          // %ArrayIteratorPrototype%.next, which for-of steps without calling
    JsObject* arrayValues;                // Array.prototype.values (ecma262/#sec-array.prototype.values), the iterator
                                          // of every arguments object
    JsObject* generatorFunctionPrototype; // %GeneratorFunction.prototype%, which generator functions inherit
    JsObject* generatorPrototype;         // %GeneratorPrototype%, which generators inherit
    JsObject* promisePrototype;
    JsObject* asyncFunctionPrototype;          // %AsyncFunction.prototype%, which async functions inherit
    JsObject* asyncIteratorPrototype;          // %AsyncIteratorPrototype%
    JsObject* asyncGeneratorFunctionPrototype; // %AsyncGeneratorFunction.prototype%, which async generator functions
                                               // inherit
    JsObject* asyncGeneratorPrototype;         // %AsyncGeneratorPrototype%, which async generators inherit
    JsObject* asyncFromSyncIteratorPrototype;  // %AsyncFromSyncIteratorPrototype%
    JsObject* promiseConstructor;              // %Promise%, whose capabilities need no executor
    JsObject* weakMapPrototype;
    JsObject* weakSetPrototype;
    JsObject* weakRefPrototype;
    JsObject* finalizationRegistryPrototype;
    JsObject* arrayBufferPrototype;
    JsObject* arrayBufferConstructor;
    JsObject* sharedArrayBufferPrototype;
    JsObject* sharedArrayBufferConstructor;
    JsObject* typedArrayPrototype;                                      // %TypedArray.prototype%, which every typed
                                                                        // array's prototype inherits
    JsObject* PR_NONNULL typedArrayPrototypes[kJsElementTypeCount];     // by JsElementType
    JsObject* PR_NONNULL typedArrayConstructors[kJsElementTypeCount];   // by JsElementType
    JsObject* dataViewPrototype;
    JsHashTable hostPrototypes;          // a host class to its prototype's index in hostPrototypeObjects
    RawArray<JsObject*> hostPrototypeObjects;

    // By the same index: the object whose own properties each new wrapper of the class takes, its class's and its
    // ancestors' Instance members (PrJsMemberPlace_Instance), or null for none; and the shape that a wrapper has once
    // it took them, which a wrapper keeps while it holds no state, or null until one took them.
    RawArray<JsObject*> hostUnforgeables;
    RawArray<struct JsShape*> hostUnforgeableShapes;

    // The host classes (prJsRealmDefineClass): tables keyed by class name that hold each class's constructor, its
    // prototype object, and its @@unscopables object if it has unscopable members.
    JsObject* classConstructors;
    JsObject* classPrototypes;
    JsObject* classUnscopables;
    JsObject* PR_NULLABLE globalClassPrototype; // the prototype of the Global class (PrJsClassFlag_Global), if any
    bool insecure;                              // not a secure context (PrJsRealmDesc)
    JsObject* PR_NULLABLE globalThis;           // [[GlobalThisValue]] (prJsRealmSetGlobalThis), or null for the global

    // The realm's [[GlobalThisValue]]: what the host set, or the global object.
    JsObject* globalThisValue() const {
        return globalThis != nullptr ? globalThis : global;
    }

    JsObject* lexicals;                   // the let and const of the realm's scripts, which are holes until initialized
    JsObject* PR_NULLABLE modules;        // the realm's modules, an array by their numbers
    JsObject* PR_NULLABLE imports;        // the promises of import() that wait on the host, an array by request
    RawArray<uint32_t> importsFree;       // the requests that are finished, whose places new ones take
    PrJsModuleHost moduleHost;            // prJsRealmSetModuleHost
    PrRandom random;                      // the generator of Math.random (ecma262/#sec-math.random)
    const PrClock* clock;                 // the realm's own, or the heap's (PrJsRealmDesc)
    void* PR_NULLABLE hostContext;        // PrJsRealmDesc
    PrJsRealmFreedFn PR_NULLABLE freedFn;
    RawArray<JsClassRecord> classes;      // the classes that hosts define, made or not
    JsHashTable classNames;               // a class's name atom, its qualified name's for a namespace's, to its index
    JsHashTable classOfHost;              // a class's host class to its index
    RawArray<JsHostData> data;            // what libraries keep for the realm (prJsRealmSetData)
    PrJsGlobalFlags globalFlags;          // prJsRealmSetGlobalHandle
    uint32_t holds;                       // the host's holds on the realm (prJsRealmRetain), which keep it alive
    uint32_t markEpoch;                   // the last collection that reached it (JsHeap::realmEpoch)
};

// Frees a realm, with its freed function if the host released it: one that a collection found that nothing reaches, or
// one that the heap's destruction frees.
void jsRealmDestroy(JsRealm* realm);

// ---------------------------------------------------------------------------------------------------------------------
// Heaps

// A value that a program holds from outside script.
struct JsRoot {
    struct JsHeap* heap;
    PrJsValue value;
    uint32_t index;                 // in the heap's roots
};

// What a JsWeak holds weakly.
enum {
    JsWeakKind_Map,
    JsWeakKind_Set,
    JsWeakKind_Ref,
    JsWeakKind_Registry,
};
typedef uint8_t JsWeakKind;

// An entry of a JsWeak: a key that it holds weakly, a map's value or a registry's held value, and a registry's
// unregister token, which it holds weakly too, with the entries before and after it of the same token, kJsNone at
// either end of the chain that the registry's index finds by the token. The key of a WeakRef's entry whose target died
// is null, as is a registry's, whose cell's target is empty (ecma262/#sec-finalization-registry-objects) until its
// cleanup takes the cell, or an unregister removes it.
struct JsWeakEntry {
    JsCell* PR_NULLABLE key;
    PrJsValue value;
    JsCell* PR_NULLABLE token;
    uint32_t sameTokenBefore;
    uint32_t sameTokenAfter;
};

// A weak map's value that waits for its key's marking, and the next value that waits for the same key, or kJsNone.
struct JsEphemeronValue {
    PrJsValue value;
    uint32_t next;
};

// The storage of a WeakMap, a WeakSet, a WeakRef or a FinalizationRegistry, which the collector treats apart. No key
// keeps itself alive. A map's value lives while its key does, an ephemeron, and a registry's held values and callback
// live while the registry does. Each collection removes a map's and a set's entries whose keys died, and empties a
// registry's, whose cleanup it queues.
struct JsWeak : JsCell {
    JsWeakKind weakKind;
    RawArray<JsWeakEntry> entries;

    // A map's or a set's key to its entry, or a registry's token to the first entry of its chain.
    JsHashTable index;

    JsRealm* PR_NULLABLE realm;         // the realm whose job runs a registry's cleanup
    PrJsValue cleanup;                  // a registry's callback
    uint32_t emptyCells;                // a registry's entries whose targets died, which its cleanup takes
    bool cleanupQueued;
};

// A job of the queue that runs after the script that queued it, a microtask: a native function, or a host's. The heap
// links each queued job, oldest first, to mark what it reads, and the job's queue holds it (PrJsJob).
struct JsJob;
typedef bool (*JsJobFn)(JsRealm* realm, const JsJob* job);
struct JsJob {
    JsHeap* PR_NULLABLE heap;           // null once the heap is destroyed
    JsJob* PR_NULLABLE previous;
    JsJob* PR_NULLABLE next;
    JsRealm* realm;
    JsJobFn PR_NULLABLE fn;
    PrJsJobFn PR_NULLABLE hostFn;
    PrJsJobFn PR_NULLABLE hostDrop;     // what a host's job that never runs calls in its place
    void* PR_NULLABLE data;
    PrJsValue values[3];                // what the job reads, which the heap keeps alive
    PrJsJobKind kind;
};

// Where a size class's allocation takes cells: its current page's free cells, and then, for a page that was new or
// empty, the cells after `bump`, up to `end`, which allocation takes in order. A collection gives the page back first,
// with the cells that allocation did not take as its free cells.
struct JsAllocator {
    JsPage* PR_NULLABLE page;
    JsFreeCell* PR_NULLABLE free;
    uint8_t* PR_NULLABLE bump;
    uint8_t* PR_NULLABLE end;
};

// A number that became a string, and the string, as the heap's cache of them holds it (JsHeap::numberStrings).
struct JsNumberString {
    uint64_t bits;              // the number's value
    JsString* PR_NULLABLE string;
};

// The entries of the cache of numbers' strings, a power of two.
constexpr uint32_t kJsNumberStrings = 1024;

// The values that calls may hold on the stack together, past which a call throws a RangeError: the registers of the
// calls that are running, and the values that a builtin keeps there while it runs, as a sort keeps its elements.
constexpr uint32_t kJsStackSize = 1u << 26;

// The stack of the values that the collector reads in place: a reservation of kJsStackSize values that never moves, so
// that a frame's registers stay where they are while it calls, which is committed as the stack grows. A value goes on
// the stack only in the room that room() makes.
struct JsValueStack {
    PrJsValue* PR_NULLABLE data;
    uint32_t count;
    uint32_t committed;

    // Makes room for `size` more values, or returns false where the reservation ends. The room is not held: a full
    // collection trims the committed memory past the values pushed (jsValueStackTrim), so a caller that runs script
    // before it pushes pushes first, and fills its values in place.
    bool room(uint64_t size) {
        return size <= committed - count || grow(size);
    }

    void push(PrJsValue value) {
        PR_ASSERT(count < committed);
        data[count++] = value;
    }

    bool grow(uint64_t size);
};

// Reserves the stack, and frees it. Trimming gives back the committed memory that the stack's values left, past a
// little room, as a collection finds a long sort's values gone.
void jsValueStackInit(JsValueStack* stack);
void jsValueStackDestroy(JsValueStack* stack);
void jsValueStackTrim(JsValueStack* stack);

// The native stack that lib/js may use below its outermost entry by default (JsHeap::nativeStackSize), past which what
// would take more throws a RangeError. Script's calls of script take none of it: they run in the interpreter's loop,
// with their registers on the value stack, and kJsMaxActivations bounds them. Native recursion takes it: the parser and
// the compiler take frames at each level of nested source, and each call of script that a builtin makes, as a getter, a
// callback or a proxy's trap does, enters the interpreter again. The budget bounds bytes, not depth, so a build with
// larger frames reaches less deep. A thread that runs script needs 8 MB of stack: the budget, and room for native code
// past it. Under Emscripten the budget measures the stack that WebAssembly keeps in its memory, for the locals whose
// addresses are taken, while the frames themselves are on the stack of the JavaScript engine that runs the module,
// which Node.js and browsers keep at about 1 MB and do not let a page raise. Those frames take a few times what the
// budget measures, so the budget is a fraction of the stack that they have.
#if defined(__EMSCRIPTEN__)
constexpr uintptr_t kJsNativeStackSize = 256 * 1024;
#else
constexpr uintptr_t kJsNativeStackSize = 3 * 1024 * 1024;
#endif

// Returns true if a call would take the native stack past the heap's budget (JsHeap::nativeStackSize), which grows
// down, as a builtin that recurses checks at each level. The outermost call records where the stack begins.
bool jsStackExhausted(JsHeap* heap);

// The same check for work that recurses outside script, as parsing and compiling do: the work marks where the stack
// begins unless script runs around it, whose start it shares, and then asks at each level whether it went past.
void jsStackMark(JsHeap* heap);
bool jsStackPassed(const JsHeap* heap);

// The objects of one agent, and what the collector reads.
struct JsHeap {
    // The heap's address space: reservations of pages (js_heap.cpp), and of their pages those that hold cells, each at
    // its JsPage::index, those that are committed and empty, and those that are only reserved.
    RawArray<void*> chunks;
    RawArray<JsPage*> pages;
    RawArray<JsPage*> emptyPages;
    RawArray<JsPage*> reservedPages;
    RawArray<JsPage*> youngPages;           // the pages that were current since the last collection
    RawArray<JsCell*> largeCells;           // the old ones first, `largeOld` of them, and then the young
    uint32_t largeOld;
    JsAllocator allocators[kJsSizeClassCount];

    // By size class, the pages with free cells, which become current in turn, among which a page that changed state
    // since it was listed is passed over; and the pages that the sweep has yet to reach, which allocation sweeps first.
    RawArray<JsPage*> available[kJsSizeClassCount];
    RawArray<JsPage*> unswept[kJsSizeClassCount];
    uint32_t unsweptCount;

    // A collection's sweep that is under way, which ends in the scheduling of the next collection: a full one's, or a
    // minor one's, which judges the minor collection by the cells that it freed of those allocated before it.
    bool sweeping;
    bool sweepingMinor;
    uint32_t sweptCells;
    uint32_t sweepAllocated;
    uint32_t cellCount;
    uint32_t objectCount;                   // the cells that are objects, which stats report
    uint32_t allocatedSinceCollection;
    uint32_t collectionThreshold;           // the allocations after which jsMaybeCollect collects

    // The thread's allocated bytes (prMemoryThreadAllocated) when the last collection and the last full one began. The
    // memory that cells own outside their storage, as elements, properties, variables and text, grows without
    // allocating cells, and its growth makes collections due too.
    size_t bytesAtCollection;
    size_t bytesAtFull;
    uint32_t bytesCountdown;                // the calls of jsMaybeCollect until it next reads the allocated bytes
    uint32_t fullThreshold;                 // the cells past which the next collection is full
    bool fullDue;                           // the next collection is full, and waits as long as a full one does
    uint32_t fullsBeforeMinor;              // the full collections that come before a minor one tries again

    // The promises of Atomics.waitAsync that wait (JsAsyncWaiter), the host's scheduler of their timeouts, and the id
    // of the next timeout.
    RawArray<struct JsAsyncWaiter> asyncWaiters;
    PrJsTimeoutFn PR_NULLABLE timeoutFn;
    void* PR_NULLABLE timeoutContext;
    uint64_t nextTimeout;

    uint64_t externalBytes;                 // what objects keep outside the heap (prJsHeapAdjustExternal)
    uint64_t externalAtFull;                // and what they kept as the last full collection ended
    bool externalDue;                       // the next collection is a full one at once, for the external memory
    uint32_t realmsReleased;                // the realms that the host released since the last full collection, which
                                            // only a full one frees, and whose hosts' memory the cells do not count
    uint32_t minorBackoff;                  // how many full collections a minor one that pays nothing puts first

    // The old cells written since the last collection (jsWriteBarrier), and the cells that a host stored into its own
    // slots, where no barrier names what holds them (prJsSlotSet): the next minor collection marks both.
    RawArray<JsCell*> remembered;
    RawArray<JsCell*> rememberedValues;

    bool marking;                           // a full collection is marking, in steps between which script runs

    // In a build with assertions, checks the marks of each minor collection and of each incremental marking against a
    // full mark from scratch: every cell that the full mark reaches, they must have marked, or a write barrier is
    // missing. On by default there.
    bool verifyMarks;
    struct JsVerify* PR_NULLABLE verify;    // the marks under check while a check runs
    const JsCell* PR_NULLABLE tracing;      // the cell whose children are being marked, which a check reports

    // While the ephemerons are marked, the values of weak maps' entries whose keys are unmarked, by key: the key's
    // entry in `ephemeronWaiting` is the first of its values in `ephemeronValues`, which chain by `next`. Draining
    // marks a key's values as it traces the key, so that a chain of ephemerons costs one pass however it is ordered.
    JsHashTable ephemeronWaiting;
    RawArray<JsEphemeronValue> ephemeronValues;

    // The shapes with transitions that a collection marked, whose transitions to shapes that died it removes.
    RawArray<JsShape*> transitionParents;
    uint32_t ephemeronsReleased;            // the waiting values that draining marked

    // The epoch of the property caches (JsPropertyCache). It advances at each collection, which may free the shapes and
    // objects that caches point to, and at each structural change to a prototype: a property added, removed or
    // redefined, or a prototype replaced. It starts at 1, so that a cache that was never filled is never valid.
    uint64_t cacheEpoch;
    bool collectAlways;                     // collect at every safepoint, which finds a value that nothing roots
    bool canBlock;                          // its agent may suspend in Atomics.wait (prJsHeapSetCanBlock)

    // The local time zone of its dates (prJsHeapSetLocalTimeZone).
    PrTimeZone localZone;

    RawArray<JsCell*> scope;                // the cells of the open scopes, innermost last

    // The scope's first entries, which the last collection marked and which have stayed since: their cells are old, and
    // a minor collection marks only the entries after them. The scope shrinks through jsScopeRestore, which keeps the
    // count no greater than the scope's.
    uint32_t scopeMarked;

    // The entries of the scope, the roots, the stack and the names that the last marking of the roots read, which a
    // collection reads whatever it frees: the next minor collection waits for allocations in proportion to them, so
    // that reading them costs in proportion to allocating.
    uint32_t rootsScanned;
    RawArray<JsRoot*> roots;
    RawArray<JsObject*> joining;            // the objects whose elements a join is joining, innermost last

    RawArray<JsHostData> data;              // what libraries keep for the heap (prJsHeapSetData)
    JsValueStack stack;                     // the registers of the calls that are running
    RawArray<JsRealm*> realms;

    // The strings that numbers became, by a hash of the number, each entry the last number of its hash: a page writes
    // the same numbers as text over and over. Its strings are roots, and each full collection empties it first, so that
    // it keeps them only between full collections.
    JsNumberString numberStrings[kJsNumberStrings];

    // Names: interned strings, which live as long as the heap.
    RawArray<JsString*> names;
    RawArray<JsSymbol*> symbols;            // by id, with null for an id that no symbol holds
    RawArray<uint32_t> freeSymbols;         // the ids that no symbol holds
    JsSymbol* PR_NULLABLE wellKnown[JsWellKnown_Count];

    // The private name under which an object with [[ErrorData]] keeps its stack, which Error.prototype.stack reads
    // (jsDefineStack).
    JsSymbol* PR_NULLABLE stackName;

    // The private name under which an error keeps where it was made, as "<line>:<script's name>" (jsSetLocation).
    JsSymbol* PR_NULLABLE locationName;
    JsObject* PR_NULLABLE symbolRegistry;   // the symbols that Symbol.for (ecma262/#sec-symbol.for) made, by their
                                            // keys, once one is registered
    RawArray<uint32_t> nameChains;          // each name's next name of the same hash, or kJsNone
    JsHashTable nameTable;                  // a hash to its most recent name

    JsHashTable wrappers;                    // a handle to its wrapper's index in wrapperCells
    RawArray<JsWrapperObject*> wrapperCells; // the old ones first, `wrappersOld` of them, and then the young
    uint32_t wrappersOld;
    RawArray<JsCell*> kept;                 // the targets that weak references keep alive until the job ends
    bool hostClearsKept;                    // the host clears the kept objects, and the heap's jobs and calls do not

    // The queued jobs, oldest first, which the host's queue holds if the heap has one, and the heap otherwise.
    JsJob* PR_NULLABLE jobsFirst;
    JsJob* PR_NULLABLE jobsLast;
    PrJsEnqueueJobFn PR_NULLABLE enqueueJobFn;
    void* PR_NULLABLE enqueueJobContext;
    bool destroying;                        // the heap is being destroyed, and drops a job that is queued at once
    JsJobFn PR_NULLABLE registryCleanup;    // the job that gives a registry's callback its held values
    JsShape* PR_NULLABLE emptyShape;

    // The collector's state.
    RawArray<JsCell*> markStack;
    RawArray<JsWeak*> weakLive;          // the marked JsWeak cells of a collection
    JsHashTable liveRoots;               // the opaque roots of marked wrappers
    PrJsHeapStats stats;
    const PrClock* clock;                // times the collections, and is the realms' unless they have their own

    // The execution of script that a native call entered last, or null while none runs. Stack traces walk from it, or
    // from the activation that runs innermost in its chain.
    struct JsExecution* PR_NULLABLE entered;

    // An error that the engine made as an instruction of `pendingStackFrame` failed, whose stack names that instruction
    // once the raise that it causes knows it (jsErrorCaptureStack). The next throw of any value forgets it, so that no
    // frame that ends first leaves it to another. The collector keeps the error.
    JsObject* PR_NULLABLE pendingStack;
    struct JsExecution* PR_NULLABLE pendingStackFrame;

    // The host's HostPromiseRejectionTracker (prJsHeapSetRejectionTracker), or null.
    PrJsRejectionFn PR_NULLABLE rejectionFn;
    void* PR_NULLABLE rejectionContext;

    // What runs as a host's call of script ends (prJsHeapSetScriptEndFn), or null, and whether it is running.
    PrJsScriptEndFn PR_NULLABLE scriptEndFn;
    void* PR_NULLABLE scriptEndContext;
    bool scriptEnding;

    // The pending exception of a call that failed, which the call's caller takes.
    PrJsValue exception;
    bool hasException;
    bool terminating;                       // the exception stops script, and no handler of script takes it
    uint64_t moduleAsyncOrder;              // the modules that have begun to evaluate asynchronously
                                            // (ecma262/#sec-IncrementModuleAsyncEvaluationCount)

    // What asks whether to stop script (PrJsInterruptFn), and the safepoints until it is asked again.
    PrJsInterruptFn PR_NULLABLE interruptFn;
    void* PR_NULLABLE interruptContext;
    uint32_t interruptCountdown;
    uint32_t depth;                         // the calls of script and natives that are running

    // The calls of script that run in their callers' chains of handlers (JsActivation), kJsMaxActivations of them,
    // allocated on the first such call.
    struct JsActivation* PR_NULLABLE activations;
    uint32_t activationCount;
    uintptr_t stackBase;                    // where the native stack was at the outermost of them
    uintptr_t nativeStackSize;              // the stack that the calls may use (PrJsHeapLimits)
    size_t maxRegexBacktrackBytes;          // what a search may keep to go back to (PrJsHeapLimits)
    uint32_t maxStringLength;               // the most units of a string that script makes (PrJsHeapLimits)

    // The collection that marks, or the last one, by which a collection traces each realm that it reaches once
    // (JsRealm::markEpoch).
    uint32_t realmEpoch;

    // The realm of the script that runs innermost, which a native function that it calls has as its incumbent realm
    // (prJsCallIncumbentRealm), or null while no script runs.
    JsRealm* PR_NULLABLE scriptRealm;

    // The realm of what the host ran last of what still runs (jsEnter), the entry realm (prJsCallEntryRealm), or null
    // while the host runs nothing.
    JsRealm* PR_NULLABLE entryRealm;

    // The names that the engine reads most.
    uint32_t nameLength;
    uint32_t namePrototype;
    uint32_t nameConstructor;
    uint32_t nameName;
    uint32_t nameMessage;
    uint32_t nameValueOf;
    uint32_t nameToString;
    uint32_t nameCallee;
    uint32_t nameCaller;
    uint32_t nameArguments;
    uint32_t nameDone;
    uint32_t nameValue;
    uint32_t nameNext;

    // The names that RegExp's methods read on every call (jsRegExpHeapInit): lastIndex, exec, flags, Symbol.match's
    // fallbacks' index and groups, and the getters of the flags, in the order of the flags getter.
    uint32_t nameLastIndex;
    uint32_t nameExec;
    uint32_t nameFlags;
    uint32_t nameIndex;
    uint32_t nameGroups;
    uint32_t nameRegExpFlags[8];
};

// The host's run of script, a callback or a job (html/#prepare-to-run-script) makes `realm` the entry realm. Returns
// the entry realm before it, which the run gives back to the heap once it ends.
inline JsRealm* PR_NULLABLE jsEnter(JsHeap* heap, JsRealm* realm) {
    JsRealm* outer = heap->entryRealm;
    heap->entryRealm = realm;
    return outer;
}

// What a tracer does with the values that a host object reports: count them, to tell whether the object has state, or
// mark them. PrJsTracer is its public name.
struct JsTracer {
    JsHeap* heap;
    bool counting;
    uint32_t count;
};

// Prepares a zeroed heap: its stack and the names that the engine reads most.
void jsHeapInit(JsHeap* heap);

// Allocates a cell of `size` bytes of `kind`, zeroed and in the current scope.
JsCell* jsAllocate(JsHeap* heap, JsCellKind kind, size_t size);

// The bytes that a cell of `size` bytes takes: its size class's, or its own for a large cell.
size_t jsCellSize(size_t size);

// Keeps a value's cell alive until the current scope ends, as a call's result is kept for its caller.
inline void jsScopeKeep(JsHeap* heap, PrJsValue value) {
    if (JsCell* cell = jsCellOf(value))
        heap->scope.push(cell);
}

// Ends the scopes opened since the scope had `mark` entries: their cells are kept no longer.
inline void jsScopeRestore(JsHeap* heap, uint32_t mark) {
    heap->scope.count = mark;
    if (mark < heap->scopeMarked)
        heap->scopeMarked = mark;
}

// Takes the pending exception, which the current scope keeps, so that it lives while the caller allocates or runs
// script with it, as rejecting a promise with it does.
inline PrJsValue jsExceptionTake(JsHeap* heap) {
    PrJsValue exception = heap->exception;
    heap->exception = kJsUndefined;
    heap->hasException = false;
    jsScopeKeep(heap, exception);
    return exception;
}

// Frees what nothing reaches: the young cells in a minor collection, or every cell in a full one, which the heap's
// growth since the last full collection decides on. A full collection marks in steps, one at each call, and frees at
// the last. A host or the interpreter calls it only where every value it holds is in a scope, a root, a slot or the
// stack.
void jsCollect(JsHeap* heap);

// Collects every cell that nothing reaches, at once: a full collection from scratch, which a marking that is under way
// gives way to.
void jsCollectFull(JsHeap* heap);

// The bytes that the thread may allocate between collections, outside cells as well as in them, past which the next
// collection is due whatever the count of cells allocated.
constexpr size_t kJsCollectionBytes = size_t(32) << 20;

// The calls of jsMaybeCollect between its readings of the thread's allocated bytes, which cost more than the test of
// the cells allocated, at a safepoint of every loop's every iteration.
constexpr uint32_t kJsBytesCheckInterval = 64;

// Returns true if the bytes allocated since the last collection make one due, and starts the next interval of
// jsMaybeCollect's calls before it reads them again.
inline bool jsBytesDue(JsHeap* heap) {
    heap->bytesCountdown = kJsBytesCheckInterval;
    return prMemoryThreadAllocated() - heap->bytesAtCollection >= kJsCollectionBytes;
}

// Collects if enough has been allocated since the last collection, cells or bytes, or at every call while the heap
// collects always. The bytes are read at intervals of calls (kJsBytesCheckInterval).
inline void jsMaybeCollect(JsHeap* heap) {
    if (heap->allocatedSinceCollection >= heap->collectionThreshold ||
            (--heap->bytesCountdown == 0 && jsBytesDue(heap)))
        jsCollect(heap);
}

// Makes the heap collect at every safepoint, or only as allocation asks (collectAlways).
inline void jsHeapSetCollectAlways(JsHeap* heap, bool always) {
    heap->collectAlways = always;
    heap->collectionThreshold = always ? 0 : heap->allocatedSinceCollection + 1;
}

// Makes a host's root live in the collection that is marking, with the roots that it owns.
void jsReviveRootOf(JsHeap* heap, const PrJsHostClass* hostClass, void* handle);

// The shape of a wrapper of `hostClass` that took its class's Instance members and nothing more, or null if none has.
struct JsShape* PR_NULLABLE jsHostUnforgeableShape(const JsRealm* realm, const PrJsHostClass* hostClass);

// The prototype that the realm's wrappers of a host class inherit, or null if the host set none.
JsObject* PR_NULLABLE jsHostPrototype(const JsRealm* realm, const PrJsHostClass* hostClass);

// Queues a job, a microtask, which runs after the script that queued it.
void jsEnqueueJob(JsHeap* heap, const JsJob& job);

// Unlinks a queued job from its heap's jobs, after which the heap no longer keeps what it reads.
void jsUnlinkJob(JsJob* job);

// AddToKeptObjects (ecma262/#sec-addtokeptobjects) and ClearKeptObjects: a weak reference's target lives until the job
// that read it ends.
void jsKeepDuringJob(JsHeap* heap, JsCell* cell);
void jsClearKeptObjects(JsHeap* heap);

// Marks a value that a cell reaches, for the collector.
void jsMarkValue(JsHeap* heap, PrJsValue value);
void jsMarkCell(JsHeap* heap, JsCell* PR_NULLABLE cell);

// Marks a realm, which lives while something that lives belongs to it, and so what it holds, once in a collection.
void jsMarkRealm(JsHeap* heap, JsRealm* PR_NULLABLE realm);

// Counts `bytes` more of memory that objects keep outside the heap, or fewer for a negative count. Growth past what the
// last full collection left makes the next collection a full one at once, at the next safepoint, as the memory that
// waits for an incremental marking is not the heap's to pace.
void jsHeapAdjustExternal(JsHeap* heap, int64_t bytes);

// Frees every cell and the heap's tables.
void jsHeapReset(JsHeap* heap);

// ---------------------------------------------------------------------------------------------------------------------
// Strings and names

// Creates a string from text, which is WTF-8 in any form: a surrogate pair written as two surrogates joins, and each
// maximal subpart of an ill-formed sequence becomes U+FFFD. Or from UTF-16 code units.
JsString* jsStringFromText(JsHeap* heap, PrStringView text);
JsString* jsStringFromUnits(JsHeap* heap, const uint16_t* PR_NULLABLE units, uint32_t count);

// Creates a string from text as jsStringFromText does, or returns null after throwing a RangeError if it would be
// longer than kJsMaxStringLength, for text that script's values make, of any length.
JsString* PR_NULLABLE jsStringFromTextWithin(struct JsRealm* realm, PrStringView text);

// Returns true if the strings have the same code units, which is the same bytes.
bool jsStringEquals(const JsString* a, const JsString* b);

// Compares the strings by their UTF-16 code units, and returns a negative number, 0, or a positive one.
int jsStringCompare(const JsString* a, const JsString* b);

// Returns the string of `a` and then `b`. The longest string that script makes, in units (kPrJsMaxStringLength): its
// text then fits in 32 bits, as a unit takes at most three bytes. A string that would be longer throws a RangeError
// where it is made, as concatenation and builders make it.
constexpr uint32_t kJsMaxStringLength = kPrJsMaxStringLength;

// The concatenation of `a` and `b`, or null after throwing a RangeError if it would be longer than kJsMaxStringLength.
JsString* PR_NULLABLE jsStringConcat(JsRealm* realm, const JsString* a, const JsString* b);

// `string` between the ASCII texts `before` and `after`, as the engine composes a name ("get " and a key, or a symbol's
// description in brackets). The affixes may take it a few units past kJsMaxStringLength, which its text still fits in
// 32 bits for, so that making a name never fails.
JsString* jsStringAffix(JsHeap* heap, PrStringView before, const JsString* string, PrStringView after);

// Returns the units of `string` from `start` to `end`, which are at most its length, `start` first.
JsString* jsStringSlice(JsHeap* heap, const JsString* string, uint32_t start, uint32_t end);

// Reads the unit at `offset` in `text`, which is a string's, and returns the bytes that it takes: two for either half
// of a pair, whose code point's four bytes it splits.
uint32_t jsTextUnit(PrStringView text, uint32_t offset, uint16_t* out);

// The offset of unit `unit`, at most the length, and the index of the unit at `offset`, at most the size.
uint32_t jsStringOffset(const JsString* string, uint32_t unit);
uint32_t jsStringUnitIndex(const JsString* string, uint32_t offset);

// The unit at index `unit`, which is less than the length.
uint16_t jsStringUnitAt(const JsString* string, uint32_t unit);

// Writes the `count` units from index `start`, which end at most at the length, to `out`.
void jsStringReadUnits(const JsString* string, uint32_t start, uint32_t count, uint16_t* PR_NULLABLE out);

// The code point at unit `unit`, which is less than the length: a pair's code point at its high half, and a lone
// surrogate or a pair's low half as itself. Writes the units that it takes to `units`.
uint32_t jsStringCodePointAt(const JsString* string, uint32_t unit, uint32_t* PR_NULLABLE units);

// Finds `needle` in `haystack` by units: whether it matches at `at`, and the first match at `from` or after, or the
// last at `at` or before, or kJsNone. A needle that starts with a lone low surrogate or ends with a lone high one can
// match half of a pair.
bool jsStringMatchesAt(const JsString* haystack, const JsString* needle, uint32_t at);
uint32_t jsStringFind(const JsString* haystack, const JsString* needle, uint32_t from);
uint32_t jsStringFindLast(const JsString* haystack, const JsString* needle, uint32_t at);

// Text that is built by appending to it, and becomes a string. Zeroed storage is empty. Appended text keeps the one
// form: a high surrogate and then a low one become their pair.
struct JsStringBuilder {
    PrTextBuffer text;
    uint32_t length;
    bool tooLong;               // an append would have passed the limit, which this stopped short of

    // The most units that the builder takes, as a heap's limit for script's strings (JsHeap::maxStringLength) makes it,
    // or 0 for the longest that any heap allows (kJsMaxStringLength). Whatever it is, finish throws for a string past
    // its realm's heap's limit.
    uint32_t limit;

    void append(const JsString* string);
    void appendSlice(const JsString* string, uint32_t start, uint32_t end);

    // Appends text that is a string's, or a part of one between code points, whose length is `partLength`, or is
    // counted.
    void appendText(PrStringView part, uint32_t partLength);
    void appendText(PrStringView part);

    void appendAscii(PrStringView ascii);
    void appendUnit(uint16_t unit);
    void appendCodePoint(uint32_t codePoint);

    // Writes the string, and leaves the builder empty. A string that would be longer than the heap's limit for script's
    // strings throws a RangeError instead, and returns false.
    bool finish(JsRealm* realm, PrJsValue* out);

    // Returns the string of a builder that cannot have grown past kJsMaxStringLength, as a part of a string cannot.
    JsString* finishBounded(JsHeap* heap);
    void reset();

private:
    // Returns true if `units` more fit, and otherwise marks the builder too long.
    bool fits(uint64_t units);
};

// Returns the name of a string, interning it, or of text.
uint32_t jsName(JsHeap* heap, const JsString* string);
uint32_t jsNameFromText(JsHeap* heap, PrStringView text);

// The string of a name that is not a symbol's.
inline JsString* jsNameString(const JsHeap* heap, uint32_t name) {
    return heap->names.data[name];
}

// Creates a symbol with a description, or none.
JsSymbol* jsSymbolCreate(JsHeap* heap, JsString* PR_NULLABLE description);

// The name of a symbol, and the symbol of a name that is a symbol's.
inline uint32_t jsSymbolName(const JsSymbol* symbol) {
    return symbol->id | kJsSymbolName;
}
inline JsSymbol* jsNameSymbol(const JsHeap* heap, uint32_t name) {
    return heap->symbols.data[name & ~kJsSymbolName];
}

// Return true if a code point is WhiteSpace or a LineTerminator of the lexical grammar, which also bound the text that
// ToNumber (ecma262/#sec-tonumber) and trim read.
bool jsIsWhiteSpace(uint32_t c);
bool jsIsLineTerminator(uint32_t c);

// Returns `text` without the WhiteSpace and LineTerminators at its start, if `start`, and at its end, if `end`.
PrStringView jsTrimText(PrStringView text, bool start, bool end);

// Returns true if `string` is a canonical array index, below 2^32 - 1, and writes it to `index`.
bool jsStringIsIndex(const JsString* string, uint32_t* index);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

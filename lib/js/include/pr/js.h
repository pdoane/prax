// JavaScript's heap: the values and objects of one agent, and the collector that frees what nothing reaches.
//
// The C API of the engine counts references and needs no collector, and a program without script never creates a heap.
// A heap meets counted objects at wrappers: a wrapper is the object that stands for a host's handle, and it holds a
// counted reference to the handle. The other direction is never counted. A host object holds script's values only in
// slots, which the collector visits through the object's wrapper (PrJsHostClass::traceFn), so no cycle runs through a
// count. A program that holds a value from outside script, where script cannot reach it back, holds it by a root.
//
// The handles whose script state lives and dies together share an opaque root, as the nodes of one tree do. A wrapper
// with state, such as a listener in a slot or a property that script added, stays alive while its root is alive: while
// script reaches any wrapper of the root, or while something besides the heap holds the root (PrJsOpaqueRootKind). A
// wrapper without state is freed when script cannot reach it, and a new one is made the next time it is needed, which
// script cannot tell apart.
//
// A heap and its objects are used by one thread at a time.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/clock.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/time_zone.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Values

// A value: undefined, null, a boolean, a number, a string, a symbol, a BigInt, or an object. Its bits encode which, and
// zero bits are undefined.
typedef struct PrJsValue {
    uint64_t bits;
    PR_EQUALITY(PrJsValue)
} PrJsValue;

// An object of a heap (below).
typedef struct PrJsObject PrJsObject;

// The values of each kind. A NaN number is the one canonical NaN.
PrJsValue prJsUndefined(void);
PrJsValue prJsNull(void);
PrJsValue prJsBool(bool value);
PrJsValue prJsNumber(double value);
PrJsValue prJsObjectValue(const PrJsObject* object);

// The kind of a value.
bool prJsValueIsUndefined(PrJsValue value);
bool prJsValueIsNull(PrJsValue value);
bool prJsValueIsBool(PrJsValue value);
bool prJsValueIsNumber(PrJsValue value);
bool prJsValueIsString(PrJsValue value);
bool prJsValueIsSymbol(PrJsValue value);
bool prJsValueIsBigInt(PrJsValue value);

// Returns true if the value is a function, which prJsCall may call, as IsCallable (ecma262/#sec-iscallable) says.
bool prJsValueIsCallable(PrJsValue value);

// Returns true if the value is a constructor, which prJsConstruct may construct with, as IsConstructor
// (ecma262/#sec-isconstructor) says.
bool prJsValueIsConstructor(PrJsValue value);

// The value's boolean or number, which it holds (prJsValueIsBool, prJsValueIsNumber).
bool prJsValueBool(PrJsValue value);
double prJsValueNumber(PrJsValue value);

// The value's object, or null if it holds none.
PrJsObject* PR_NULLABLE prJsValueObject(PrJsValue value);

// The heap that strings and objects belong to (below).
typedef struct PrJsHeap PrJsHeap;

// A global object and the builtins that it holds (below). Script runs in a realm, and a heap may hold several.
typedef struct PrJsRealm PrJsRealm;

// The most units that a string that script makes may hold in any heap, and the limit of a heap that its host does not
// lower (PrJsHeapLimits). A string that the host makes of text may be longer, up to UINT32_MAX bytes, past which making
// it ends the process. A platform of 32-bit addresses, whose memory holds a fraction of that, has a quarter of the
// limit.
#if UINTPTR_MAX > 0xffffffffu
PR_CONSTANT uint32_t kPrJsMaxStringLength = (1u << 30) - 1;
#else
PR_CONSTANT uint32_t kPrJsMaxStringLength = (1u << 28) - 16;
#endif

// Creates a string of text, which is WTF-8, in the current scope. The null view is the empty string.
PrJsValue prJsString(PrJsHeap* heap, PrStringView text);

// The text of a string value (prJsValueIsString), as WTF-8, which is valid while the string lives.
PrStringView prJsStringView(PrJsValue value);

// A string by its UTF-16 code units, as script indexes it: their count, the unit at `index`, which is less than the
// count, and the code point there, a pair's at its high half and a lone surrogate as itself, as
// String.prototype.codePointAt reads it.
uint32_t prJsStringLength(PrJsValue string);
uint16_t prJsStringCodeUnit(PrJsValue string, uint32_t index);
uint32_t prJsStringCodePoint(PrJsValue string, uint32_t index);

// Writes the string's `count` code units from `start`, which end at most at its length, to `out`.
void prJsStringReadCodeUnits(PrJsValue string, uint32_t start, uint32_t count, uint16_t* PR_NULLABLE out);

// Creates a string of UTF-16 code units, which may be lone surrogates, in the current scope.
PrJsValue prJsStringFromCodeUnits(PrJsHeap* heap, const uint16_t* PR_NULLABLE units, uint32_t count);

// The units of a string from `start` to `end`, which are at most its length, `start` first, in the current scope.
PrJsValue prJsStringSlice(PrJsHeap* heap, PrJsValue string, uint32_t start, uint32_t end);

// Writes the string of `a` and then `b`, in the current scope. Returns false after throwing a RangeError if it would be
// longer than a string can be.
bool prJsStringConcat(PrJsRealm* realm, PrJsValue a, PrJsValue b, PrJsValue* out);

// Returns true if two strings have the same code units, and compares them by their code units, returning a negative
// number, 0, or a positive one, as IsLessThan orders strings (ecma262/#sec-islessthan).
bool prJsStringEquals(PrJsValue a, PrJsValue b);
int32_t prJsStringCompare(PrJsValue a, PrJsValue b);

// Creates the BigInt of a 64-bit integer, in the current scope if it needs a cell, as a WebAssembly i64 converts.
PrJsValue prJsBigIntFromInt64(PrJsHeap* heap, int64_t value);
PrJsValue prJsBigIntFromUint64(PrJsHeap* heap, uint64_t value);

// Creates a new symbol, as Symbol(description) does, in the current scope. The null view is no description.
PrJsValue prJsSymbolCreate(PrJsHeap* heap, PrStringView description);

// ---------------------------------------------------------------------------------------------------------------------
// Heaps

// Creates an empty heap, which times its collections on `clock` (PrJsHeapStats), and whose realms' dates read it unless
// a realm has a clock of its own (PrJsRealmDesc). The clock must outlive the heap.
PrJsHeap* prJsHeapCreate(const PrClock* clock);

// What script may take of a heap's host, past which what would take more throws a RangeError: the most units that a
// string that script makes holds, at most kPrJsMaxStringLength, the bytes of native stack that the calls of script may
// use together, which the stack of each thread that runs the heap's script must hold, with room for native code past
// them, and the bytes that a regular expression's search may keep to go back to. A host lowers them where memory or
// stack is scarce, and a test does to reach them at once.
typedef struct PrJsHeapLimits {
    uint32_t maxStringLength;
    size_t nativeStackSize;
    size_t maxRegexBacktrackBytes;
} PrJsHeapLimits;

// The heap's limits, which are the platform's until the host sets them.
PrJsHeapLimits prJsHeapLimits(const PrJsHeap* heap);
void prJsHeapSetLimits(PrJsHeap* heap, const PrJsHeapLimits* limits);

// Frees every object, and releases the handles that wrappers hold. The heap's data goes first (prJsHeapSetData), and
// then no root may remain.
void prJsHeapDestroy(PrJsHeap* PR_NULLABLE heap);

// Visits the values and cells that something reaches, for the collector (prJsTracerVisit, prJsTracerVisitCell).
typedef struct PrJsTracer PrJsTracer;

// Destroys what a library keeps for a heap or a realm (prJsHeapSetData, prJsRealmSetData), and reports the values and
// cells that it reaches.
typedef void (*PrJsHeapDataDestroyFn)(void* data);
typedef void (*PrJsHeapDataTraceFn)(void* data, PrJsTracer* tracer);

// Keeps `data` for the heap under `key`, an address that the library owns, as the state of an agent that the heap's
// realms share, such as a WebAssembly store. The heap destroys it with `destroy` as the heap is destroyed, before it
// frees any object, so the data may hold roots and objects. Each collection asks `trace`, if it is not null, for what
// the data reaches, which lives as long as the data reaches it, as a root's value does. A key is set once.
void prJsHeapSetData(PrJsHeap* heap, const void* key, void* data, PrJsHeapDataDestroyFn destroy,
    PrJsHeapDataTraceFn PR_NULLABLE trace);

// The data that the heap keeps under `key`, or null.
void* PR_NULLABLE prJsHeapData(const PrJsHeap* heap, const void* key);

// Frees every object that nothing reaches. A host calls it at a point where every value it holds is in a scope, a root
// or a slot. Script collects by itself as it runs.
void prJsHeapCollect(PrJsHeap* heap);

// Makes the heap collect at every safepoint of script, or again only as its allocation asks: a check for a host's
// tests, which finds a value that nothing roots, and in a build with assertions, a write barrier that is missing.
void prJsHeapSetCollectAlways(PrJsHeap* heap, bool always);

// Lets the heap's agent suspend in Atomics.wait ([[CanBlock]], ecma262/#sec-agents), as a worker's may, which a
// window's main thread may not. An agent that cannot throws a TypeError for a wait. None can, at first.
void prJsHeapSetCanBlock(PrJsHeap* heap, bool canBlock);

// The local time zone of the heap's dates (ecma262/#sec-localtime), which ECMA-402's default time zone is too: UTC,
// until the host sets the system's, as prAppTimeZone names it, and again as the user changes it. It is a zone of the
// database or an offset time zone (prTimeZoneFromOffset).
PrTimeZone prJsHeapLocalTimeZone(const PrJsHeap* heap);
void prJsHeapSetLocalTimeZone(PrJsHeap* heap, PrTimeZone zone);

// A safepoint of a host's own code that allocates in the heap, as WebAssembly's code does: collects if the heap's
// allocation asks, as script's loops and calls do. Every value and cell that the host holds is in a scope, a root, a
// slot, or what the heap traces (prJsHeapSetData).
void prJsHeapSafepoint(PrJsHeap* heap);

// Asked as script runs, at its loops and calls, whether to stop it, as a deadline does. Returns true to stop it: the
// script then throws an exception that no catch or finally of script sees, which the function that ran it returns.
typedef bool (*PrJsInterruptFn)(void* PR_NULLABLE context);

// Sets the heap's interrupt function, or clears it with null. The heap asks it at intervals, not at every chance.
void prJsHeapSetInterrupt(PrJsHeap* heap, PrJsInterruptFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Asks the heap's interrupt function now whether to stop, for code that runs apart from script, such as WebAssembly's,
// which asks at intervals of its own. Returns true to stop, which the code then does as prJsTerminate says. Returns
// false for a heap without an interrupt function.
bool prJsHeapAskInterrupt(PrJsHeap* heap);

// Stops script as an interrupt does: throws the exception that no catch or finally of script sees
// (prJsExceptionTerminates), and returns false.
bool prJsTerminate(PrJsRealm* realm);

// Statistics of a heap: what it holds now, and the work of its collections. Times are durations on the heap's clock.
typedef struct PrJsHeapStats {
    uint32_t cells;                         // every cell that the heap holds: objects, strings and the rest
    uint32_t objects;
    uint32_t wrappers;
    uint32_t realms;                        // those that the host holds and those that script reaches still
    uint32_t collections;
    uint32_t fullCollections;               // the collections of them that were full, and not minor
    uint32_t marked;                        // the objects that the last collection found alive
    uint32_t freed;                         // the objects that the last collection freed
    uint64_t collectionNanoseconds;         // the total time of every collection
    uint64_t longestCollectionNanoseconds;  // the time of the longest collection
    uint64_t lastCollectionNanoseconds;     // the time of the last collection
} PrJsHeapStats;

// Returns the heap's statistics.
PrJsHeapStats prJsHeapStats(const PrJsHeap* heap);

// Tells the heap of memory that its objects keep outside it, as a WebAssembly memory's cell keeps its bytes, by how
// much it grew or shrank, so that the heap collects as often as that memory asks too: it counts its own buffers' bytes,
// and a host the rest.
void prJsHeapAdjustExternal(PrJsHeap* heap, int64_t bytes);

// ---------------------------------------------------------------------------------------------------------------------
// Scopes and roots

// A scope keeps values alive for C, as a native function's locals are. Every function that makes a value leaves it in
// the current scope, as does every function that runs script with the values that it writes, but for prJsCellCreate. A
// function that reads a value from what holds it, such as an object's property (prJsObjectOwnProperty), a wrapper's
// internal value, a collection's entry, an observable array's item or a root's value, does not: the value lives while
// its holder holds it, which prJsScopeKeep extends to the scope.

// Begins a scope, and returns its mark. Scopes nest.
uint32_t prJsScopeBegin(PrJsHeap* heap);

// Ends the scope that `mark` began, and every scope inside it.
void prJsScopeEnd(PrJsHeap* heap, uint32_t mark);

// Keeps a value alive until the current scope ends.
void prJsScopeKeep(PrJsHeap* heap, PrJsValue value);

// A value that a program holds from outside script, such as an expression that it compiled and runs each frame. A root
// keeps its value alive until it is destroyed. Something that script can reach holds its values in slots instead, since
// a root that script reaches back is a cycle that the collector cannot free.
typedef struct PrJsRoot PrJsRoot;

// Creates a root of `value`, destroys one, and reads its value.
PrJsRoot* prJsRootCreate(PrJsHeap* heap, PrJsValue value);
void prJsRootDestroy(PrJsRoot* PR_NULLABLE root);
PrJsValue prJsRootValue(const PrJsRoot* root);

// ---------------------------------------------------------------------------------------------------------------------
// Objects

// Creates an object with no properties and no prototype, in the current scope.
PrJsObject* prJsObjectCreate(PrJsHeap* heap);

// Creates an object with no properties that inherits `prototype`, in the current scope.
PrJsObject* prJsObjectCreateInheriting(PrJsHeap* heap, PrJsObject* PR_NULLABLE prototype);

// The attributes of a property that a host defines.
enum {
    PrJsAttribute_Writable = 1 << 0,
    PrJsAttribute_Enumerable = 1 << 1,
    PrJsAttribute_Configurable = 1 << 2,

    // The combinations that properties most often have: all three, as an assignment's property and a Web IDL
    // operation's; all but enumerable, as a builtin's; and all but writable, which an accessor does not have, as a Web
    // IDL attribute's.
    PrJsAttribute_All = PrJsAttribute_Writable | PrJsAttribute_Enumerable | PrJsAttribute_Configurable,
    PrJsAttribute_Hidden = PrJsAttribute_Writable | PrJsAttribute_Configurable,
    PrJsAttribute_Accessor = PrJsAttribute_Enumerable | PrJsAttribute_Configurable,
};
typedef uint8_t PrJsAttributes;

// Defines the object's own property `name`: a data property with `value`, or an accessor of a getter and a setter,
// either of which may be null. Runs no script.
void prJsObjectDefine(PrJsHeap* heap, PrJsObject* object, PrStringView name, PrJsValue value, PrJsAttributes flags);
void prJsObjectDefineAccessor(PrJsHeap* heap, PrJsObject* object, PrStringView name, PrJsObject* PR_NULLABLE getter,
    PrJsObject* PR_NULLABLE setter, PrJsAttributes flags);

// Defines the object's own data property keyed by an array index. Runs no script.
void prJsObjectDefineIndex(PrJsHeap* heap, PrJsObject* object, uint32_t index, PrJsValue value, PrJsAttributes flags);

// The well-known symbols that a host keys properties by.
enum {
    PrJsWellKnownSymbol_Iterator,
    PrJsWellKnownSymbol_AsyncIterator,
    PrJsWellKnownSymbol_ToStringTag,
    PrJsWellKnownSymbol_Unscopables,
    PrJsWellKnownSymbol_HasInstance,
    PrJsWellKnownSymbol_IsConcatSpreadable,
    PrJsWellKnownSymbol_ToPrimitive,
};
typedef uint8_t PrJsWellKnownSymbol;

// Returns the well-known symbol, which every realm of the heap shares.
PrJsValue prJsWellKnownSymbolValue(PrJsHeap* heap, PrJsWellKnownSymbol symbol);

// Defines the object's own data property keyed by a well-known symbol. Runs no script.
void prJsObjectDefineSymbol(PrJsHeap* heap, PrJsObject* object, PrJsWellKnownSymbol symbol, PrJsValue value,
    PrJsAttributes flags);

// Sets the prototype of an object that the host made, without the checks of OrdinarySetPrototypeOf
// (ecma262/#sec-ordinarysetprototypeof). Script may have seen the object.
void prJsObjectSetPrototype(PrJsHeap* heap, PrJsObject* object, PrJsObject* PR_NULLABLE prototype);

// The value of the object's own data property `name`, or undefined if it has none. Runs no script.
PrJsValue prJsObjectOwnProperty(PrJsHeap* heap, const PrJsObject* object, PrStringView name);

// ---------------------------------------------------------------------------------------------------------------------
// Realms and script
//
// A function that runs script returns false if the script throws, with the exception pending in the heap until
// prJsExceptionTake takes it. The values that such a function writes are in the current scope.

// Called with a realm's host context as the heap frees the realm (prJsRealmRelease), once the wrappers of the realm are
// finalized. It runs inside a collection, so it may destroy roots but neither allocates in the heap nor runs script.
typedef void (*PrJsRealmFreedFn)(void* PR_NULLABLE context);

// What a realm is, for its life. A zero desc, as null gives, is a secure context whose dates read the heap's clock,
// with no host context.
typedef struct PrJsRealmDesc {
    // Not a secure context (html/#secure-context): the realm defines none of the [SecureContext] members and classes
    // (PrJsMemberFlag_SecureContext, PrJsClassFlag_SecureContext). A realm of a host without a notion of one is secure.
    bool insecure;

    // The clock that the realm's dates read the system time of, and its host reads for the realm's time stamps, in
    // place of the heap's, as a window's dates follow the window's own clock, or null for the heap's. It must outlive
    // the realm.
    const PrClock* PR_NULLABLE clock;

    // What the host binds to the realm, which its functions that receive the realm and no context of their own find
    // through it (prJsRealmHostContext), as a host class's indexFn and namedFn do, and what `freedFn` frees once the
    // heap frees a realm that the host released.
    void* PR_NULLABLE hostContext;
    PrJsRealmFreedFn PR_NULLABLE freedFn;
} PrJsRealmDesc;

// Creates a realm, which the host holds.
PrJsRealm* prJsRealmCreate(PrJsHeap* heap, const PrJsRealmDesc* PR_NULLABLE desc);

// A realm lives while the host holds it, and after that while script can reach it: while something that lives belongs
// to it, as its functions and the wrappers that it made do, or while script of it runs or a job of it waits. The host
// holds a realm from its creation and once more for each retain, and lets each hold go with a release. The heap frees a
// realm that the host no longer holds once a full collection finds nothing that reaches it, or else as the heap is
// destroyed, and calls its freed function first (PrJsRealmDesc). The host uses a realm that it released only as script
// hands it one, as a call's realm.
void prJsRealmRetain(PrJsRealm* realm);
void prJsRealmRelease(PrJsRealm* realm);

// The realm's heap and global object.
PrJsHeap* prJsRealmHeap(const PrJsRealm* realm);
PrJsObject* prJsRealmGlobal(const PrJsRealm* realm);

// Set and return the realm's [[GlobalThisValue]] (ecma262/#sec-global-environment-records): `this` in its global code
// and its indirect evals, the `this` of its sloppy functions called with undefined or null, and its globalThis, as a
// Window's realm's is its browsing context's WindowProxy (html/#windowproxy), whose global object script never meets.
// It is the global object until the host sets it.
void prJsRealmSetGlobalThis(PrJsRealm* realm, PrJsObject* value);
PrJsObject* prJsRealmGlobalThis(const PrJsRealm* realm);

// GetFunctionRealm (ecma262/#sec-getfunctionrealm): the realm of a function, of a bound function's target or of a
// proxy's target, and `realm` for any other object. Returns false with a TypeError pending for a revoked proxy.
bool prJsFunctionRealm(PrJsRealm* realm, PrJsObject* function, PrJsRealm* PR_NONNULL* PR_NONNULL out);

// The realm's Object.prototype (ecma262/#sec-object.prototype), which a host's prototypes inherit.
PrJsObject* prJsRealmObjectPrototype(const PrJsRealm* realm);

// The current time on the realm's clock, as Date.now() reads it: whole milliseconds since 1970 in UTC.
double prJsRealmNow(const PrJsRealm* realm);

// Keeps `data` for the realm under `key`, an address that the library owns, as the state of a library's binding in the
// realm, such as the realm's own constructors that it reaches from C. The heap destroys it with `destroy` as it frees
// the realm, once the realm's wrappers that died are finalized: a host cell that died with them (prJsCellCreate) may be
// finalized later, so its finalizeFn reads no realm data. The data holds no root, and holds the realm's values through
// `trace` instead: what it reaches lives while the realm does. A collection asks `trace` each time it marks the realm,
// so a value that the data stores needs no barrier. A key is set once.
void prJsRealmSetData(PrJsRealm* realm, const void* key, void* data, PrJsHeapDataDestroyFn destroy,
    PrJsHeapDataTraceFn PR_NULLABLE trace);

// The data that the realm keeps under `key`, or null.
void* PR_NULLABLE prJsRealmData(const PrJsRealm* realm, const void* key);

// The host's context of a realm (PrJsRealmDesc), or null.
void* PR_NULLABLE prJsRealmHostContext(const PrJsRealm* realm);

// The realm's clock (PrJsRealmDesc), or the heap's if the realm has none of its own.
const PrClock* prJsRealmClock(const PrJsRealm* realm);

// Creates an empty array of the realm, in the current scope, and appends a value to an array. Runs no script.
PrJsObject* prJsObjectCreateArray(PrJsRealm* realm);
void prJsArrayPush(PrJsObject* array, PrJsValue value);

// Returns a new iterator over an array's values, of the realm's %ArrayIteratorPrototype%, as the iterators of Web IDL's
// iterable and maplike declarations iterate a snapshot of their items. Runs no script.
PrJsObject* prJsObjectCreateArrayIterator(PrJsRealm* realm, PrJsObject* array);

// The named properties that a host answers for on an object (webidl/#dfn-support-named-properties): writes the value of
// the property named `name` and returns true, or returns false if the host supports no such name. Runs no script.
typedef bool (*PrJsNamedFn)(void* PR_NULLABLE context, PrJsRealm* realm, PrStringView name, PrJsValue* out);

// Creates a named properties object (webidl/#named-properties-object), as Window's is, whose prototype is `proto`. Its
// own properties are those that `named` answers for, called with `context`, and its ordinary ones. A name that an
// object above it on its prototype chain has as an own property is not its own (webidl/#dfn-named-property-visibility).
// Each named property is writable, configurable and not enumerable ([LegacyUnenumerableNamedProperties]). The object
// takes no property, deletes none, cannot be made non-extensible, and keeps its prototype.
PrJsObject* prJsObjectCreateNamedProperties(PrJsRealm* realm, PrJsObject* PR_NULLABLE proto, PrJsNamedFn named,
    void* PR_NULLABLE context);

// Parses `text`, which is WTF-8, as JSON.parse parses a string without a reviver (ecma262/#sec-json.parse), in the
// current scope, whatever script has done to JSON.parse. Returns false, with a SyntaxError pending, for text that is
// not JSON.
bool prJsJsonParse(PrJsRealm* realm, PrStringView text, PrJsValue* out);

// Serializes `value` as JSON.stringify serializes it without a replacer or a space (ecma262/#sec-json.stringify),
// whatever script has done to JSON.stringify: writes the text, a string, or undefined for a value that has none, in the
// current scope. Returns false with the exception that serializing threw pending, as a toJSON's.
bool prJsJsonStringify(PrJsRealm* realm, PrJsValue value, PrJsValue* out);

// Freezes an object, as Object.freeze (ecma262/#sec-object.freeze) does, as a FrozenArray's array is
// (webidl/#js-frozen-array). Returns false, with the exception pending, if the object refuses, as a proxy's trap may.
bool prJsObjectFreeze(PrJsRealm* realm, PrJsObject* object);

// The types of a typed array's elements, by their constructors.
enum {
    PrJsTypedArrayType_Int8,
    PrJsTypedArrayType_Uint8,
    PrJsTypedArrayType_Uint8Clamped,
    PrJsTypedArrayType_Int16,
    PrJsTypedArrayType_Uint16,
    PrJsTypedArrayType_Int32,
    PrJsTypedArrayType_Uint32,
    PrJsTypedArrayType_BigInt64,
    PrJsTypedArrayType_BigUint64,
    PrJsTypedArrayType_Float16,
    PrJsTypedArrayType_Float32,
    PrJsTypedArrayType_Float64,
};
typedef uint8_t PrJsTypedArrayType;

// Creates a typed array of `type` of the realm that holds a copy of `bytes`, its elements in the host's byte order, in
// a buffer of its own, in the current scope. The bytes are a whole number of elements.
PrJsObject* prJsObjectCreateTypedArray(PrJsRealm* realm, PrJsTypedArrayType type, PrByteView bytes);

// Writes the type of a typed array's elements. Returns false for any other value.
bool prJsTypedArrayType(PrJsValue value, PrJsTypedArrayType* out);

// The bytes that an ArrayBuffer, a typed array or a DataView spans, which are valid until script runs, as a
// BufferSource gives them (webidl/#BufferSource), and with `allowShared`, a SharedArrayBuffer or a view of one too, as
// an [AllowShared] BufferSource does (webidl/#AllowShared). Returns false for any other value. A view of a detached
// buffer spans none.
bool prJsValueBytes(PrJsValue value, bool allowShared, PrByteView* out);

// The bytes of a typed array, which script and the host may both write, valid until script runs, with its elements in
// the host's byte order. Returns false for any other value. A view of a detached buffer has none.
bool prJsTypedArrayBytes(PrJsValue value, uint8_t* PR_NULLABLE* PR_NONNULL data, size_t* size);

// Creates an ArrayBuffer of a copy of `bytes`, in the current scope.
PrJsObject* prJsObjectCreateArrayBuffer(PrJsRealm* realm, PrByteView bytes);

// Creates an ArrayBuffer over `size` bytes at `data`, which the host owns, in the current scope, as a WebAssembly
// memory's buffer is (wasm-js-api-2/#create-a-fixed-length-memory-buffer). `detachKey` is its [[ArrayBufferDetachKey]]
// (ecma262/#sec-properties-of-the-arraybuffer-instances): only a detach with that key detaches it, and script's
// transfers refuse it. Detaching it leaves the bytes to the host, which keeps them until then. The buffer keeps `owner`
// alive, the host's object that keeps the bytes, as a memory's object does.
PrJsObject* prJsObjectCreateArrayBufferOver(PrJsRealm* realm, uint8_t* PR_NULLABLE data, size_t size,
    const void* detachKey, PrJsValue owner);

// DetachArrayBuffer (ecma262/#sec-detacharraybuffer) with `key`, which is null for a buffer without a key: the buffer
// gives up its bytes, freeing those that it owns, so that it and every view of it then span none. Returns false if the
// value is no ArrayBuffer, `key` is not its detach key, or it is immutable, which never detaches.
bool prJsArrayBufferDetach(PrJsValue buffer, const void* PR_NULLABLE key);

// Runs `source` as a script of the realm, and writes its completion value. `name` names the script in messages, whose
// lines are numbered from `firstLine`, as an inline script's are of its document: 1 for a script of its own.
bool prJsEvaluate(PrJsRealm* realm, PrStringView source, PrStringView name, uint32_t firstLine, PrJsValue* PR_NULLABLE out);

// Makes a sloppy function of the realm, unless its body says it is strict, from the text of its parameters and of its
// body, which parse apart, as CreateDynamicFunction parses them (ecma262/#sec-createdynamicfunction), so that neither
// reaches past its own text. Its scope is the global environment, and then an object environment of each of `scopes`,
// the first outermost, as with statements make them, which then name what the objects hold. `name` names its source in
// messages, whose lines are numbered from `firstLine`. Throws a SyntaxError for text that does not parse.
bool prJsFunctionCreate(PrJsRealm* realm, PrStringView parameters, PrStringView body,
    const PrJsValue* PR_NULLABLE scopes, uint32_t scopeCount, PrStringView name, uint32_t firstLine,
    PrJsValue* PR_NULLABLE out);

// Calls a function with a receiver and arguments, or constructs with it as new does, as Reflect.construct does with
// `newTarget` (ecma262/#sec-reflect.construct), which undefined makes the callee itself.
bool prJsCall(PrJsRealm* realm, PrJsValue callee, PrJsValue receiver, const PrJsValue* PR_NULLABLE args,
    uint32_t argc, PrJsValue* PR_NULLABLE out);
bool prJsConstruct(PrJsRealm* realm, PrJsValue callee, const PrJsValue* PR_NULLABLE args, uint32_t argc,
    PrJsValue newTarget, PrJsValue* PR_NULLABLE out);

// Calls a function as prJsCall does, as a callback that `incumbent` stored (html/#prepare-to-run-a-callback): until
// script runs, the host's functions that the call reaches have `incumbent` as their incumbent realm
// (prJsCallIncumbentRealm), as a host function that a WebAssembly instance calls has the incumbent of its creation
// (wasm-js-api-2/#create-a-host-function).
bool prJsCallback(PrJsRealm* realm, PrJsRealm* incumbent, PrJsValue callee, PrJsValue receiver,
    const PrJsValue* PR_NULLABLE args, uint32_t argc, PrJsValue* PR_NULLABLE out);

// IsArray (ecma262/#sec-isarray): whether the value is an array, or a proxy of one, as Array.isArray answers. Returns
// false with a TypeError pending for a revoked proxy.
bool prJsValueIsArray(PrJsRealm* realm, PrJsValue value, bool* out);

// Reads a property of a value as script does, through prototypes and getters.
bool prJsValueProperty(PrJsRealm* realm, PrJsValue value, PrStringView name, PrJsValue* out);

// Reads the property of a value that an array index keys, as script does.
bool prJsValueIndex(PrJsRealm* realm, PrJsValue value, uint32_t index, PrJsValue* out);

// Reads the property of a value that `key` keys, a string or a symbol, as script does.
bool prJsValueKeyedProperty(PrJsRealm* realm, PrJsValue value, PrJsValue key, PrJsValue* out);

// HasProperty (ecma262/#sec-hasproperty): whether an object or its prototypes have the property `name`, which a proxy's
// trap may answer.
bool prJsObjectHasProperty(PrJsRealm* realm, PrJsObject* object, PrStringView name, bool* out);

// DefinePropertyOrThrow (ecma262/#sec-definepropertyorthrow) of a data property that `key` keys, a string or a symbol,
// with `value` and `flags`, through the object's [[DefineOwnProperty]], which may run a proxy's trap: throws a
// TypeError if the object refuses it.
bool prJsObjectDefinePropertyOrThrow(PrJsRealm* realm, PrJsObject* object, PrJsValue key, PrJsValue value,
    PrJsAttributes flags);

// OrdinaryHasInstance (ecma262/#sec-ordinaryhasinstance): whether `value` inherits from the prototype property of
// `constructor`, which a proxy's traps on the chain may answer, without the constructor's Symbol.hasInstance.
bool prJsOrdinaryHasInstance(PrJsRealm* realm, PrJsValue constructor, PrJsValue value, bool* out);

// Writes a property of a value as script does, through prototypes and setters (ecma262/#sec-set-o-p-v-throw): a write
// that the value refuses, as a read-only property does, throws a TypeError if `throws`, as in strict mode script, and
// does nothing if not.
bool prJsValueSetProperty(PrJsRealm* realm, PrJsValue value, PrStringView name, PrJsValue property, bool throws);

// CreateDataPropertyOrThrow (ecma262/#sec-createdatapropertyorthrow) as script runs it, through the object's
// [[DefineOwnProperty]], which may run a proxy's trap or a host's: defines a writable, enumerable and configurable data
// property, or throws a TypeError if the object refuses it.
bool prJsObjectCreateDataProperty(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrJsValue value);

// ToString (ecma262/#sec-tostring): converts a value to a string, which throws a TypeError for a symbol, and writes its
// text, as prJsStringView does. The current scope keeps the string alive.
bool prJsValueToString(PrJsRealm* realm, PrJsValue value, PrStringView* out);

// Converts a value to a 64-bit integer as ToBigInt64 (ecma262/#sec-tobigint64) and ToBigUint64
// (ecma262/#sec-tobiguint64) do: through ToBigInt, modulo 2^64. Returns false with the exception pending, as for a
// number, which ToBigInt refuses.
bool prJsValueToBigInt64(PrJsRealm* realm, PrJsValue value, int64_t* out);

// Converts a value through ToBigInt (ecma262/#sec-tobigint), as prJsValueToBigUint64 does, and writes in `exact`
// whether the result is the BigInt itself, which is then in [0, 2^64).
bool prJsValueToBigUint64Exact(PrJsRealm* realm, PrJsValue value, uint64_t* out, bool* exact);
bool prJsValueToBigUint64(PrJsRealm* realm, PrJsValue value, uint64_t* out);

// Converts a value to a Web IDL sequence (webidl/#js-sequence): calls `item` with each value that the value's iterator
// gives, in order, in the current scope, and stops at the first that `item` refuses by returning false, with an
// exception pending, after closing the iterator. Throws a TypeError for a value that is not an iterable object.
bool prJsValueSequence(PrJsRealm* realm, PrJsValue value, bool (*item)(void* PR_NULLABLE context, PrJsValue value),
    void* PR_NULLABLE context);

// Iterates as prJsValueSequence does, through the iterator that `method` gives for `value` as GetIteratorFromMethod
// does (ecma262/#sec-getiteratorfrommethod), for a caller that read the method itself, as Web IDL's overload resolution
// does (webidl/#create-sequence-from-iterable).
bool prJsValueIterate(PrJsRealm* realm, PrJsValue value, PrJsValue method,
    bool (*item)(void* PR_NULLABLE context, PrJsValue value), void* PR_NULLABLE context);

// GetMethod (ecma262/#sec-getmethod) of the value's property keyed by a well-known symbol: writes the function, or
// undefined where the property is undefined or null. Throws a TypeError for any other value that is not callable.
bool prJsValueMethod(PrJsRealm* realm, PrJsValue value, PrJsWellKnownSymbol symbol, PrJsValue* out);

// EnumerableOwnProperties (ecma262/#sec-enumerableownproperties) of keys: calls `key` with the name of each own
// enumerable property of an object that a string keys, in the order of [[OwnPropertyKeys]], in the current scope, and
// stops at the first that `key` refuses by returning false, with an exception pending. Throws a TypeError for a value
// that is not an object.
bool prJsValueOwnKeys(PrJsRealm* realm, PrJsValue value, bool (*key)(void* PR_NULLABLE context, PrStringView name),
    void* PR_NULLABLE context);

// Converts an object to a Web IDL record (webidl/#es-record): for each own key of [[OwnPropertyKeys]] that is a string,
// in order, reads the property's descriptor, and if it is there and enumerable, calls `key` with the key, a string,
// which the caller converts to the record's key type, then reads the property's value and calls `item` with it, which
// the caller converts to the record's value type, before the next key's descriptor is read. Stops at the first callback
// that refuses by returning false, with an exception pending. Throws a TypeError for a value that is not an object. The
// keys and values are in the current scope.
bool prJsValueRecord(PrJsRealm* realm, PrJsValue value, bool (*key)(void* PR_NULLABLE context, PrJsValue name),
    bool (*item)(void* PR_NULLABLE context, PrJsValue value), void* PR_NULLABLE context);

// Observable arrays (webidl/#idl-observable-array): the values of attributes of ObservableArray types. The hooks see
// each change to an array's backing list. A value set at an index is converted, and then the delete steps run for the
// value that the index held, if it held one, and then the set steps for the new value
// (webidl/#observable-array-exotic-object-set-the-indexed-value). A shorter length runs the delete steps for each value
// past it, last first. `owner` is the object whose attribute the array is. Each hook returns false if it threw.
typedef struct PrJsObservableArrayHooks {
    // Converts `value` to the IDL type, and writes the value that the list is to hold. An attribute whose set steps can
    // throw checks for that here, so that a value that throws changes nothing.
    bool (*convert)(PrJsRealm* realm, PrJsValue owner, PrJsValue value, PrJsValue* out);

    // The set steps (webidl/#observable-array-attribute-set-an-indexed-value) for a converted value at `index`, and the
    // delete steps (webidl/#observable-array-attribute-delete-an-indexed-value) for the value that the list holds at
    // `index`, or null for an attribute without them.
    bool (*PR_NULLABLE set)(PrJsRealm* realm, PrJsValue owner, PrJsValue value, uint32_t index);
    bool (*PR_NULLABLE remove)(PrJsRealm* realm, PrJsValue owner, PrJsValue value, uint32_t index);
} PrJsObservableArrayHooks;

// Creates an empty observable array for an attribute of `owner`, which the array keeps alive
// (webidl/#creating-an-observable-array-exotic-object). The hooks outlive the heap.
PrJsObject* prJsObjectCreateObservableArray(PrJsRealm* realm, PrJsValue owner, const PrJsObservableArrayHooks* hooks);

// Returns true if the value is an observable array.
bool prJsValueIsObservableArray(PrJsValue value);

// The size of an observable array's backing list, and the value that it holds at an index below the size.
uint32_t prJsObservableArrayLength(PrJsObject* array);
PrJsValue prJsObservableArrayItem(PrJsObject* array, uint32_t index);

// Replaces an observable array's backing list with the values of the sequence `values`, each passed through the hooks,
// as the attribute's setter does (webidl/#js-attributes).
bool prJsObservableArraySet(PrJsRealm* realm, PrJsObject* array, PrJsValue values);

// Opaque objects: objects that stand for a host's cells, which a script can hold, compare and use as keys but cannot
// look into, as WebAssembly's GC objects are to a script (wasm-js-api-2/#exported-gc-object). An opaque object has no
// prototype and no properties, and is not extensible. Every operation that would change it throws a TypeError, in
// either mode, but for setting its prototype and preventing its extensions, which fail as on a frozen object. `kind` is
// any address that the host owns, which tells its opaque objects from others. The object keeps its cell alive.
PrJsObject* prJsObjectCreateOpaque(PrJsRealm* realm, const void* kind, void* PR_NULLABLE cell);

// Creates a proxy (ecma262/#sec-proxycreate) of `target` whose traps are `handler`'s, in the current scope, as a host
// makes an exotic object whose internal methods its own functions implement. A proxy that stands for a wrapper is that
// wrapper to prJsValueHandle, and so to the host's functions that it is the `this` of, as a WindowProxy is its Window
// (webidl/#this).
PrJsObject* prJsObjectCreateProxy(PrJsRealm* realm, PrJsObject* target, PrJsObject* handler,
    PrJsObject* PR_NULLABLE standsFor);

// The internal methods that a proxy's handler traps (ecma262/#sec-proxy-object-internal-methods-and-internal-slots),
// each of which the Reflect function of the same name performs (ecma262/#sec-reflect-object).
enum {
    PrJsProxyTrap_GetPrototypeOf,
    PrJsProxyTrap_SetPrototypeOf,
    PrJsProxyTrap_IsExtensible,
    PrJsProxyTrap_PreventExtensions,
    PrJsProxyTrap_GetOwnPropertyDescriptor,
    PrJsProxyTrap_DefineProperty,
    PrJsProxyTrap_Has,
    PrJsProxyTrap_Get,
    PrJsProxyTrap_Set,
    PrJsProxyTrap_DeleteProperty,
    PrJsProxyTrap_OwnKeys,
    PrJsProxyTrap_Apply,
    PrJsProxyTrap_Construct,
};
typedef uint8_t PrJsProxyTrap;

// Calls the Reflect function of `trap` with `args`, as a host's proxy handler forwards the trap to another object,
// without reading the realm's Reflect, which script may change. The result is in the current scope. Returns false with
// an exception pending.
bool prJsReflect(PrJsRealm* realm, PrJsProxyTrap trap, const PrJsValue* PR_NULLABLE args, uint32_t argc,
    PrJsValue* PR_NONNULL out);

// The cell of an opaque object of `kind`, or null for any other value.
void* PR_NULLABLE prJsOpaqueCell(PrJsValue value, const void* kind);

// Converts a value to a number as ToNumber (ecma262/#sec-tonumber) does, which may run script and throw.
bool prJsValueToNumber(PrJsRealm* realm, PrJsValue value, double* out);

// Converts a value to an integer modulo 2^32 as ToUint32 (ecma262/#sec-touint32) does, as Web IDL converts an unsigned
// long, which may run script and throw.
bool prJsValueToUint32(PrJsRealm* realm, PrJsValue value, uint32_t* out);

// Converts a value to a signed integer modulo 2^32 as ToInt32 (ecma262/#sec-toint32) does, as Web IDL converts a long,
// which may run script and throw.
bool prJsValueToInt32(PrJsRealm* realm, PrJsValue value, int32_t* out);

// Converts a value to a boolean as ToBoolean (ecma262/#sec-toboolean) does, which runs no script.
bool prJsValueToBoolean(PrJsValue value);

// ToObject (ecma262/#sec-toobject): an object itself, or a primitive in a wrapper of the realm. Throws a TypeError for
// undefined and null.
bool prJsValueToObject(PrJsRealm* realm, PrJsValue value, PrJsObject* PR_NULLABLE* PR_NONNULL out);

// The type that a conversion to a primitive prefers (ecma262/#sec-toprimitive): none, which a Date takes as a string
// and any other object as a number, a number, or a string.
enum {
    PrJsPreferredType_Default,
    PrJsPreferredType_Number,
    PrJsPreferredType_String,
};
typedef uint8_t PrJsPreferredType;

// ToPrimitive (ecma262/#sec-toprimitive): a primitive itself, or what an object's Symbol.toPrimitive, or else its
// valueOf and toString in the order that `preferred` gives, return.
bool prJsValueToPrimitive(PrJsRealm* realm, PrJsValue value, PrJsPreferredType preferred, PrJsValue* out);

// Returns true if an exception is pending.
bool prJsExceptionPending(const PrJsHeap* heap);

// Takes the pending exception, which is then no longer pending, or undefined if none is, in the current scope. An
// interrupt's termination (prJsExceptionTerminates) is taken only once no script runs (prJsHeapScriptRunning): while
// script runs it stays pending, so that the script stops, as a host that would reject a promise with it or set it aside
// would otherwise let the script go on, and this returns undefined.
PrJsValue prJsExceptionTake(PrJsHeap* heap);

// Returns true if the pending exception is an interrupt's (PrJsInterruptFn), which stops script rather than being
// thrown to it. A host leaves it pending while script runs (prJsHeapScriptRunning), so that the script stops, and takes
// it once the outermost call returns it.
bool prJsExceptionTerminates(const PrJsHeap* heap);

// Returns true while script runs: a call of script or of a native is in progress, as in a host's callback that script
// reached, whose caller is script (html/#clean-up-after-running-script: the execution context stack is not empty).
bool prJsHeapScriptRunning(const PrJsHeap* heap);

// The errors that the builtins construct.
enum {
    PrJsErrorKind_Error,
    PrJsErrorKind_TypeError,
    PrJsErrorKind_RangeError,
    PrJsErrorKind_ReferenceError,
    PrJsErrorKind_SyntaxError,
    PrJsErrorKind_EvalError,
    PrJsErrorKind_URIError,
    PrJsErrorKind_AggregateError,
    PrJsErrorKind_SuppressedError,
};
typedef uint8_t PrJsErrorKind;

// Throws `value`, or an error of `kind` with `message`, and returns false, for a native function to return.
bool prJsThrow(PrJsHeap* heap, PrJsValue value);
bool prJsThrowError(PrJsRealm* realm, PrJsErrorKind kind, PrStringView message);

// Gives an object a stack as an error has, which Error.prototype.stack reads (tc39/proposal-error-stack-accessor), and
// with it [[ErrorData]], as a host's exception objects have, as DOMException's do: `header`, the line that names it,
// and then a line for each frame of script that runs, innermost first.
void prJsObjectDefineStack(PrJsRealm* realm, PrJsObject* object, PrStringView header);

// The stack that an object has (prJsObjectDefineStack), the null view for an object without one, which is valid while
// the object lives, and the stack that it is given, as a copy that deserialization makes keeps its original's.
PrStringView prJsObjectStack(PrJsHeap* heap, const PrJsObject* object);
void prJsObjectSetStack(PrJsHeap* heap, PrJsObject* object, PrStringView stack);

// Gives an object the [[IsHTMLDDA]] internal slot (ecma262/#sec-IsHTMLDDA-internal-slot), as document.all has it:
// typeof and ToBoolean take it for undefined, and == takes it as equal to undefined and null.
void prJsObjectSetHtmlDda(PrJsObject* object);

// Writes where an error was made: the name of the script whose code made it, as its stack's innermost frame names it,
// or of the script whose SyntaxError it is, and the line there, counting from the script's first line. The name is
// valid while the error lives. Returns false for a value that names no place, as an error that a host made without
// script does not.
bool prJsErrorLocation(PrJsRealm* realm, PrJsValue error, PrStringView* name, uint32_t* line);

// Sets where an error was made, as prJsErrorLocation reads it, for an error of a host's own text, such as a JSON
// module's SyntaxError. Does nothing for a value that is no object.
void prJsErrorSetLocation(PrJsRealm* realm, PrJsValue error, PrStringView name, uint32_t line);

// ---------------------------------------------------------------------------------------------------------------------
// Native functions

// A call of a native function.
typedef struct PrJsCall PrJsCall;

// A native function. Returns false with an exception pending, or true with its result set (undefined by default).
typedef bool (*PrJsNativeFn)(void* PR_NULLABLE context, PrJsCall* call);

// Creates a function named `name` that takes `length` arguments and calls `fn` with `context`, in the current scope.
PrJsObject* prJsObjectCreateFunction(PrJsRealm* realm, PrStringView name, uint32_t length, PrJsNativeFn fn,
    void* PR_NULLABLE context);

// The context of a host function that calls `fn` (prJsObjectCreateFunction), or null if the object is no such function,
// as a binding recognizes the functions that it made.
void* PR_NULLABLE prJsFunctionHostContext(const PrJsObject* function, PrJsNativeFn fn);

// Creates a function as prJsObjectCreateFunction does that holds `held` for its calls (prJsCallHeld), as a closure
// holds a value that it closes over: the function keeps it alive.
PrJsObject* prJsObjectCreateFunctionHolding(PrJsRealm* realm, PrStringView name, uint32_t length, PrJsNativeFn fn,
    void* PR_NULLABLE context, PrJsValue held);

// Creates a function as prJsObjectCreateFunction does that new may call too, whose prototype property is `prototype`,
// and whose constructor `prototype` names.
PrJsObject* prJsObjectCreateConstructor(PrJsRealm* realm, PrStringView name, uint32_t length, PrJsNativeFn fn,
    void* PR_NULLABLE context, PrJsObject* prototype);

// The kinds of members that a host defines on an object.
enum {
    PrJsMemberKind_Method,      // a function, which takes `length` arguments
    PrJsMemberKind_Accessor,    // a getter, and a setter unless it is null
    PrJsMemberKind_Number,      // a data property whose value is a number
    PrJsMemberKind_Intrinsic,   // a data property whose value is the realm's intrinsic `intrinsic`
};
typedef uint8_t PrJsMemberKind;

// The values of the realm that an Intrinsic member may be: undefined, and Object.prototype.valueOf
// (%Object.prototype.valueOf%), as a Location's own valueOf is (html/#the-location-interface).
enum {
    PrJsIntrinsic_Undefined,
    PrJsIntrinsic_ObjectPrototypeValueOf,
};
typedef uint8_t PrJsIntrinsic;

// Options for a member. RequiresArguments makes a method throw a TypeError if it is called with fewer than `length`
// arguments, as a Web IDL operation does. A setter takes undefined for a missing argument
// (webidl/#dfn-attribute-setter). Unscopable adds the member to the @@unscopables object of its class's prototype,
// which hides it from `with` statements. ReturnsPromise makes a method or getter whose type is a promise type return a
// promise rejected with what it throws, its arguments' check included, of its own realm, in place of throwing
// (webidl/#dfn-create-operation-function, webidl/#dfn-attribute-getter); what terminates script still terminates it.
// SecureContext makes it a [SecureContext] member (webidl/#SecureContext), which a realm that is not a secure context
// does not define (PrJsRealmDesc). CrossOrigin makes a method or a getter one that script of another origin may use,
// and CrossOriginSetter makes a setter one: its `this` skips the security check (PrJsHostClass::thisCheckFn), as a
// Window's and a Location's cross-origin properties do (html/#crossoriginproperties-(-o-)). Symbol keys an Intrinsic
// member by the well-known symbol `symbol` in place of `name`.
enum {
    PrJsMemberFlag_RequiresArguments = 1 << 0,
    PrJsMemberFlag_Unscopable = 1 << 1,
    PrJsMemberFlag_ReturnsPromise = 1 << 2,
    PrJsMemberFlag_SecureContext = 1 << 3,
    PrJsMemberFlag_CrossOrigin = 1 << 4,
    PrJsMemberFlag_CrossOriginSetter = 1 << 5,
    PrJsMemberFlag_Symbol = 1 << 6,
};
typedef uint8_t PrJsMemberFlags;

// The object of a class that a member is defined on. A static member goes on the constructor. A Web IDL constant goes
// on both the constructor and the prototype. An Instance member, a [LegacyUnforgeable] one (webidl/#LegacyUnforgeable),
// is each wrapper's own property, which its attributes keep from being configured, as its class's and its classes' that
// derive from it, and the global object's of a Global class; it is no state of the wrapper. A class takes its Instance
// members before it is made, from its description or an extension. prJsObjectDefineMembers ignores this field.
enum {
    PrJsMemberPlace_Prototype,
    PrJsMemberPlace_Constructor,
    PrJsMemberPlace_Both,
    PrJsMemberPlace_Instance,
};
typedef uint8_t PrJsMemberPlace;

// The fast form of a host getter whose result is a host object, as a node's firstChild is. `fn` returns the handle of
// the object that the getter returns for a receiver with the handle `handle`, or null where the getter returns null.
// The receiver is a wrapper of `thisClass` or a class derived from it, and the result's wrapper is in the slot that
// `resultClass` names (PrJsHostClass::wrapperSlotFn). Where the result has a wrapper, the engine returns it without
// calling the getter, so `fn` has no effects, cannot fail, and agrees with the getter.
typedef struct PrJsHandleGetter {
    const struct PrJsHostClass* thisClass;
    const struct PrJsHostClass* resultClass;
    void* PR_NULLABLE (*PR_NONNULL fn)(void* handle);
} PrJsHandleGetter;

// A property that a host defines on an object, usually as one entry in a table. Its functions receive the context that
// is passed with the table. An accessor's functions are named "get <name>" and "set <name>", as in a JavaScript class.
typedef struct PrJsMember {
    PrJsMemberKind kind;
    PrJsAttributes attributes;
    PrJsMemberFlags flags;
    PrJsMemberPlace place;
    PrStringView name;
    PrJsNativeFn PR_NULLABLE function;                // a method, or an accessor's getter
    PrJsNativeFn PR_NULLABLE setter;                  // an accessor's setter
    uint32_t length;                                  // a method's arguments
    double number;                                    // a number's value
    const PrJsHandleGetter* PR_NULLABLE handleGetter; // an accessor's getter's fast form, or null
    PrJsIntrinsic intrinsic;                          // an Intrinsic member's value
    PrJsWellKnownSymbol symbol;                       // a Symbol member's key
} PrJsMember;

// Defines the members on `object`, in order, with functions that are called with `context`. Their places and Unscopable
// are a class's to apply (prJsRealmDefineClass), which this ignores.
void prJsObjectDefineMembers(PrJsRealm* realm, PrJsObject* object, const PrJsMember* members, uint32_t count,
    void* PR_NULLABLE context);

// Returns true if new called the function.
bool prJsCallIsConstruct(const PrJsCall* call);

// The value that the called function holds (prJsObjectCreateFunctionHolding), or undefined for one that holds none.
PrJsValue prJsCallHeld(const PrJsCall* call);

// The constructor that new named, NewTarget (ecma262/#sec-built-in-function-objects), or undefined for a call without
// new.
PrJsValue prJsCallNewTarget(const PrJsCall* call);

// The call's realm, receiver, and arguments: undefined past the last.
PrJsRealm* prJsCallRealm(const PrJsCall* call);
PrJsValue prJsCallThis(const PrJsCall* call);
uint32_t prJsCallArgCount(const PrJsCall* call);
PrJsValue prJsCallArg(const PrJsCall* call, uint32_t index);

// The call's incumbent realm (html/#incumbent): the realm of the innermost script on the stack, which called the
// function directly or through builtins, or the call's own realm where no script runs.
PrJsRealm* prJsCallIncumbentRealm(const PrJsCall* call);

// The call's entry realm (html/#entry): the realm of what the host ran last of what still runs, a script that it
// evaluated, a function that it called or a job, or the call's own realm where the host runs none. Script that calls
// script of another realm does not change it.
PrJsRealm* prJsCallEntryRealm(const PrJsCall* call);

// Sets the call's result and returns true, for a native function to return, as prJsThrow returns false.
bool prJsCallReturn(PrJsCall* call, PrJsValue value);

// The result that the call's function set (prJsCallReturn), or undefined.
PrJsValue prJsCallResult(const PrJsCall* call);

// ---------------------------------------------------------------------------------------------------------------------
// Jobs

// What a host does around each call of a realm's host functions (PrJsNativeFn), wherever script calls them, for steps
// that every one of its operations and setters takes on entry and on return. A host accessor's getter runs without
// them, however script reaches it. `leave` runs whether or not the function threw, with no exception pending: the
// function's is set aside, and pending again after.
typedef struct PrJsHostCallScope {
    void (*PR_NONNULL enter)(void* PR_NULLABLE context);
    void (*PR_NONNULL leave)(void* PR_NULLABLE context);
    void* PR_NULLABLE context;
} PrJsHostCallScope;

// Sets the scope around calls of the realm's host functions, which the realm copies, or clears it with null.
void prJsRealmSetHostCallScope(PrJsRealm* realm, const PrJsHostCallScope* PR_NULLABLE scope);

// HostPromiseRejectionTracker (ecma262/#sec-host-promise-rejection-tracker): called with `handled` false when a promise
// is rejected with no handler, and with `handled` true when such a promise gets its first handler, in the realm whose
// operation did either. It runs no script; the promise and the reason are in the current scope.
typedef void (*PrJsRejectionFn)(void* PR_NULLABLE context, PrJsRealm* realm, PrJsObject* promise, PrJsValue reason, bool handled);

// Sets the heap's rejection tracker, or clears it with null.
void prJsHeapSetRejectionTracker(PrJsHeap* heap, PrJsRejectionFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Called as the host's call of a function ends with no other script running (prJsCall, prJsConstruct, prJsCallback):
// the end of running a callback, where HTML performs a microtask checkpoint (html/#clean-up-after-running-script). It
// may run script, and reports what that throws itself. The call's exception, if it threw one, waits meanwhile for the
// host's caller, which reports it after, and a call that stopped script calls it not. A host that runs a script
// brackets its evaluation and its report itself, as HTML's cleanup of a script follows the report of what it threw.
typedef void (*PrJsScriptEndFn)(void* PR_NULLABLE context);

// Sets the heap's end-of-script function, or clears it with null.
void prJsHeapSetScriptEndFn(PrJsHeap* heap, PrJsScriptEndFn PR_NULLABLE fn, void* PR_NULLABLE context);

// A job that a host queues, which the heap runs in its queue with script's own, such as a registry's cleanup.
typedef void (*PrJsJobFn)(void* PR_NULLABLE data);

// Queues a job of the host, a microtask, which runs after the jobs already queued. A job that never runs, as the heap
// is destroyed first, is dropped: `drop`, unless it is null, is called with `data` in its place.
void prJsRealmEnqueueJob(PrJsRealm* realm, PrJsJobFn fn, PrJsJobFn PR_NULLABLE drop, void* PR_NULLABLE data);

// Queues a job that calls `function` with no arguments, as queueMicrotask does. The queue keeps the function alive
// until the job runs.
void prJsRealmEnqueueCall(PrJsRealm* realm, PrJsValue function);

// A queued job, with what it needs to run, which the heap keeps alive for it. The queue that holds the job runs it or
// drops it, which frees it, and a queue may outlive the heap: a job whose heap was destroyed only frees. A job queued
// while the heap is destroyed is dropped at once.
typedef struct PrJsJob PrJsJob;

// The host operation that queues a job, which says how the host queues it.
enum {
    // HostEnqueuePromiseJob (ecma262/#sec-hostenqueuepromisejob): a promise's reaction, and a job or a call that the
    // host queues itself (prJsRealmEnqueueJob, prJsRealmEnqueueCall).
    PrJsJobKind_Promise,

    // HostEnqueueGenericJob (ecma262/#sec-hostenqueuegenericjob), as Atomics.waitAsync settles its promise.
    PrJsJobKind_Generic,

    // HostEnqueueFinalizationRegistryCleanupJob (ecma262/#sec-host-cleanup-finalization-registry), which gives a
    // registry's callback the held values of its targets that died.
    PrJsJobKind_FinalizationRegistryCleanup,
};
typedef uint8_t PrJsJobKind;

// The host's queue of jobs: called as the heap queues `job`, which the host then holds, so that it runs the jobs in an
// order of its own, as its kind says. It must not call the heap, which may be collecting.
typedef void (*PrJsEnqueueJobFn)(void* PR_NULLABLE context, PrJsJob* job);

// Sets the heap's queue of jobs, or clears it with null, while no job is queued. Without one, the heap holds its jobs
// itself, in the order prJsHeapRunJob runs them.
void prJsHeapSetEnqueueJobFn(PrJsHeap* heap, PrJsEnqueueJobFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Returns the realm that the job runs in, or null once the job's heap is destroyed.
PrJsRealm* PR_NULLABLE prJsJobRealm(const PrJsJob* job);

// Returns the host operation that queued the job.
PrJsJobKind prJsJobKind(const PrJsJob* job);

// Runs the job in the current scope, unless its heap is destroyed, and frees it. A job that throws leaves its exception
// pending, for the host to take and report for the job's realm. Call at a point where no script runs.
void prJsJobRun(PrJsJob* job);

// Frees the job without running it: a host's job calls its drop function in its place.
void prJsJobDrop(PrJsJob* job);

// Runs the oldest queued job of a heap that holds its own, and returns true, or returns false if none is queued. Writes
// the realm that the job runs in to `realm` unless it is null. A job that throws leaves its exception pending, for the
// host to take and report for that realm. The host runs the queue until it is empty, at a point where no script runs.
bool prJsHeapRunJob(PrJsHeap* heap, PrJsRealm* PR_NONNULL* PR_NULLABLE realm);

// Returns true if a job of the heap is queued, in the heap's own queue or in the host's.
bool prJsHeapJobsQueued(const PrJsHeap* heap);

// The host's scheduling of a timeout (HostEnqueueTimeoutJob, ecma262/#sec-hostenqueuetimeoutjob), as Atomics.waitAsync
// asks for one: once `milliseconds` pass, by `realm`'s clock, the host runs the timeout (prJsHeapRunTimeout). Without
// one, a timeout never passes.
typedef void (*PrJsTimeoutFn)(void* PR_NULLABLE context, PrJsRealm* realm, uint64_t timeout, double milliseconds);
void prJsHeapSetTimeoutFn(PrJsHeap* heap, PrJsTimeoutFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Runs a timeout that the heap asked the host for, which settles what waits for it, in the current scope. Does nothing
// for one that something else settled first.
void prJsHeapRunTimeout(PrJsHeap* heap, uint64_t timeout);

// ClearKeptObjects: lets go of the targets that weak references read, which they keep alive until the job that read
// them ends. The heap ends a job when the host's outermost call returns and when a job that it runs returns, unless the
// host says that it clears them itself, as HTML does once a microtask checkpoint ends
// (html/#perform-a-microtask-checkpoint); a host calls this where a job of its own ends.
void prJsHeapSetHostClearsKeptObjects(PrJsHeap* heap, bool clears);
void prJsHeapClearKeptObjects(PrJsHeap* heap);

// ---------------------------------------------------------------------------------------------------------------------
// Keyed collections

// What an array's or a collection's iterator gives: each index or key, each element or value, or each [key, value]
// entry. A Set's key is its value.
enum {
    PrJsIterationKind_Keys,
    PrJsIterationKind_Values,
    PrJsIterationKind_Entries,
};
typedef uint8_t PrJsIterationKind;

// Creates a Date of the realm, in the current scope, whose time value is `time` in milliseconds since 1970 in UTC, as
// TimeClip (ecma262/#sec-timeclip) bounds it: NaN for a time out of its range.
PrJsObject* prJsObjectCreateDate(PrJsRealm* realm, double time);

// Returns true if the value is a Date, and writes its time value ([[DateValue]]), which may be NaN.
bool prJsValueDateTime(PrJsValue value, double* out);

// Creates an empty Map or Set of the realm, in the current scope, as a maplike or setlike interface's backing map or
// set (webidl/#dfn-map-entries, webidl/#dfn-set-entries). The functions below change and read it as its builtin methods
// do, without running script, so that its iterators and forEach see what the host changes as they see script's: an
// entry added while they run is visited, and one deleted before they reach it is not.
PrJsObject* prJsObjectCreateMap(PrJsRealm* realm);
PrJsObject* prJsObjectCreateSet(PrJsRealm* realm);

// Creates an empty WeakMap of the realm, in the current scope, which holds its keys weakly: a host's record of objects
// that must not keep them alive, as HTML's outstanding rejected promises are
// (html/#outstanding-rejected-promises-weak-set). prJsCollectionHas, prJsCollectionSet and prJsCollectionDelete read
// and change it, with keys that are objects.
PrJsObject* prJsObjectCreateWeakMap(PrJsRealm* realm);

// Returns the number of entries of a Map or a Set.
uint32_t prJsCollectionSize(const PrJsObject* collection);

// Returns true if a Map, a Set or a WeakMap has `key`, and writes a map's value of it.
bool prJsCollectionHas(const PrJsObject* collection, PrJsValue key, PrJsValue* PR_NULLABLE value);

// Sets a Map's or a WeakMap's entry, or adds a Set's value, which ignores `value`.
void prJsCollectionSet(PrJsObject* collection, PrJsValue key, PrJsValue value);

// Deletes the entry of `key` from a Map, a Set or a WeakMap. Returns false if there is none.
bool prJsCollectionDelete(PrJsObject* collection, PrJsValue key);

// Deletes every entry.
void prJsCollectionClear(PrJsObject* collection);

// Deletes the oldest entry of a Map or a Set, and writes its key and a map's value, in the current scope, as a queue in
// the order of addition. Returns false for an empty one.
bool prJsCollectionTakeFirst(PrJsObject* collection, PrJsValue* key, PrJsValue* PR_NULLABLE value);

// Makes a collection hold `count` entries: deletes each entry whose key is not one of `keys`, and sets each of `keys`
// to its value in `values`, which a Set leaves null. An entry that it keeps keeps its place, so that an iterator that
// is running sees only what changed, as a backing map or set of a host's own entries does.
void prJsCollectionAssign(PrJsObject* collection, const PrJsValue* PR_NULLABLE keys,
    const PrJsValue* PR_NULLABLE values, uint32_t count);

// Returns a new iterator of a Map or a Set, in the current scope, as its keys, values and entries make one.
PrJsObject* prJsObjectCreateCollectionIterator(PrJsRealm* realm, PrJsObject* collection, PrJsIterationKind kind);

// Calls `callback` with each entry's value, its key, and `receiver`, as forEach does, with `thisArg` as the receiver of
// each call. A maplike's or setlike's forEach passes the interface's object as `receiver` (webidl/#es-forEach). Throws
// a TypeError if `callback` is not callable.
bool prJsCollectionForEach(PrJsRealm* realm, PrJsObject* collection, PrJsValue callback, PrJsValue thisArg, PrJsValue receiver);

// ---------------------------------------------------------------------------------------------------------------------
// Structured serialization (html/#safe-passing-of-structured-data)

// A serialization and a deserialization in progress, to which a serializable class writes and from which it reads its
// objects' state (PrJsHostClass::serializeFn).
typedef struct PrJsSerialWriter PrJsSerialWriter;
typedef struct PrJsSerialReader PrJsSerialReader;

// ---------------------------------------------------------------------------------------------------------------------
// Promises

// Returns a new pending promise of the realm's %Promise%, which the host settles.
PrJsObject* prJsObjectCreatePromise(PrJsRealm* realm);

// Resolves a promise with `resolution`, as its resolve function would: a thenable resolution is followed, and one whose
// then throws as it is read rejects the promise. A settled promise ignores it. Returns false only as script terminates
// (prJsExceptionTerminates), with the termination pending.
bool prJsPromiseResolve(PrJsRealm* realm, PrJsObject* promise, PrJsValue resolution);

// Rejects a promise with `reason`, as its reject function would. A settled promise ignores it.
void prJsPromiseReject(PrJsRealm* realm, PrJsObject* promise, PrJsValue reason);

// Marks a promise as handled ([[PromiseIsHandled]], webidl/#mark-a-promise-as-handled), so that its rejection reports
// no unhandled rejection though script never handles it.
void prJsPromiseMarkHandled(PrJsObject* promise);

// Returns true if a promise is handled ([[PromiseIsHandled]]): a reaction was added to it, or it was marked handled.
bool prJsPromiseIsHandled(const PrJsObject* promise);

// PromiseResolve (ecma262/#sec-promise-resolve) with %Promise%: `value` if it is a promise of %Promise%, or else a new
// promise resolved with it. Returns false, with the exception pending, if reading a thenable's constructor threw.
bool prJsPromiseFromValue(PrJsRealm* realm, PrJsValue value, PrJsObject* PR_NULLABLE* PR_NONNULL out);

// Calls `onFulfilled` with the value, or `onRejected` with the reason, in a job once the promise settles, as
// PerformPromiseThen (ecma262/#sec-performpromisethen) does for await: no then of script's is called.
void prJsPromiseThen(PrJsRealm* realm, PrJsObject* promise, PrJsValue onFulfilled, PrJsValue onRejected);

// ---------------------------------------------------------------------------------------------------------------------
// Host objects

// The kind of host handle that wrappers stand for (below).
typedef struct PrJsHostClass PrJsHostClass;

// The exotic steps of a host class's wrappers (PrJsHostClass::flags).
enum {
    PrJsHostClassFlag_ImmutablePrototype = 1 << 0,
    PrJsHostClassFlag_KeepsExtensible = 1 << 1,
};
typedef uint8_t PrJsHostClassFlags;

// What the collector asks of a kind of opaque root, whichever host class's handles live by it.
typedef struct PrJsOpaqueRootKind {
    // Returns true if something besides script holds the root for script: `wrappers` is the number of the heap's
    // wrappers of the root's handles, which a counted holder compares with its count, and prJsHeapOpaqueRootIsLive
    // answers for the roots that the root lives by. The heap asks again as more roots come alive. Null holds no root
    // from outside.
    bool (*PR_NULLABLE heldFn)(const void* root, uint32_t wrappers, const PrJsHeap* heap);

    // The root of the same kind that `root` keeps alive while it is alive, such as the document of a tree that is not
    // the document's own, or null. The heap treats it as script's edge, so that a cycle through it is garbage, and so a
    // holder does not count it in heldFn.
    const void* PR_NULLABLE (*PR_NULLABLE ownerFn)(const void* root);
} PrJsOpaqueRootKind;

// An opaque root: an identity that the handles whose script state lives and dies together share, and its kind, which is
// null for a root that nothing holds from outside and that owns no other.
typedef struct PrJsOpaqueRoot {
    const void* identity;
    const PrJsOpaqueRootKind* PR_NULLABLE kind;
} PrJsOpaqueRoot;

// Reports a value that a host object holds in a slot.
void prJsTracerVisit(PrJsTracer* tracer, PrJsValue value);

// Reports a handle that a host object keeps alive for script, which script may get back from it, as a range does its
// containers: the handle's root lives while the host object's wrapper does. It is no state of the wrapper.
void prJsTracerVisitHandle(PrJsTracer* tracer, const PrJsHostClass* hostClass, void* handle);

// A slot: a value that a host object holds, which only its wrapper's tracing keeps alive. A zeroed slot is undefined.
typedef struct PrJsSlot {
    PrJsValue value;
} PrJsSlot;

// Sets a slot of a host object, whose wrapper must exist.
void prJsSlotSet(PrJsHeap* heap, PrJsSlot* slot, PrJsValue value);

// Receives a name, as a host lists the names that its handle supports (PrJsHostClass::namesFn).
typedef void (*PrJsNameFn)(void* PR_NULLABLE context, PrStringView name);

// How a class's named properties meet the wrapper's other properties.
enum {
    // [LegacyOverrideBuiltIns] (webidl/#LegacyOverrideBuiltIns): a named property shows over a property of the same
    // name on the prototype chain.
    PrJsNamedFlag_OverrideBuiltIns = 1 << 0,

    // [LegacyUnenumerableNamedProperties] (webidl/#LegacyUnenumerableNamedProperties): the named properties are not
    // enumerable.
    PrJsNamedFlag_Unenumerable = 1 << 1,
};
typedef uint8_t PrJsNamedFlags;

// The kind of host handle that wrappers stand for, and how the heap treats it. The class outlives the heap.
struct PrJsHostClass {
    PrStringView name;

    // The class that this class derives from, whose members take this class's wrappers too (prJsValueHandle).
    const PrJsHostClass* PR_NULLABLE parent;

    // Add and release a counted reference to a handle, which each wrapper holds. The heap retains as it makes a
    // wrapper, and releases as it frees one, inside a collection or as the heap is destroyed: releaseFn and freedFn may
    // destroy roots and release other handles, but neither allocate in the heap, run script, nor read any wrapper. A
    // class whose wrappers own their handles, each made for its wrapper and freed with it, has no retainFn: the wrapper
    // takes the reference that made the handle, and its releaseFn frees it.
    void (*PR_NULLABLE retainFn)(void* handle);
    void (*releaseFn)(void* handle);

    // Called as the heap frees a wrapper, before releaseFn. `stateful` is true if a collection freed it while it held
    // state, which it does only once its root is dead: script must not meet the handle again, unless something holds it
    // for script first. A binding can check with it that its host holds what pending work gives back to script. Null
    // for a class that does not check.
    void (*PR_NULLABLE freedFn)(void* handle, bool stateful);

    // The handle's opaque root. The heap asks at each collection, so a handle that moves to another root needs no
    // notice. A root's kind answers for it, so the handles of several libraries can live by one, as a style sheet lives
    // by its owner node's tree. Null makes the handle its own root, of the class's rootKind.
    PrJsOpaqueRoot (*PR_NULLABLE rootFn)(void* handle);

    // The kind of the root that a handle without rootFn is.
    const PrJsOpaqueRootKind* PR_NULLABLE rootKind;

    // Reports the values of the handle's slots. Null for a class without slots.
    void (*PR_NULLABLE traceFn)(void* handle, PrJsTracer* tracer);

    // The address in the handle where the heap keeps the handle's wrapper, which holds null while the handle has none.
    // The heap reads and writes it, and nothing else writes it. Null for a class whose wrappers the heap finds in a
    // table of its own, which costs a hash lookup. A handle that keeps its wrapper can have a wrapper in one heap only.
    void* PR_NULLABLE* PR_NONNULL (*PR_NULLABLE wrapperSlotFn)(void* handle);

    // The handle's indexed properties, as a collection's are: writes the value at `index` and returns true, or returns
    // false past the last. Null for a class without them. The wrapper's own indexed properties are these, and only
    // indexSetFn changes them (webidl/#es-legacy-platform-objects).
    bool (*PR_NULLABLE indexFn)(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);

    // The indexed property setter (webidl/#dfn-indexed-property-setter), which a set of any index of the wrapper calls,
    // whether or not the handle has a value there. Returns false if it threw. Null for a class whose indexed properties
    // are read-only, whose wrappers refuse a set of an index.
    bool (*PR_NULLABLE indexSetFn)(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value);

    // The handle's named properties (webidl/#dfn-support-named-properties): writes the value of the property `name`, in
    // the current scope, and returns true, or returns false if the handle supports no such name. Runs no script. Null
    // for a class without them. The wrapper's named properties are those that the named property visibility algorithm
    // shows (webidl/#dfn-named-property-visibility): not an own property of the wrapper, nor, unless `namedFlags` has
    // OverrideBuiltIns, a property on its prototype chain. A class with indexed properties reads an array index only as
    // an index.
    bool (*PR_NULLABLE namedFn)(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue* out);

    // Calls `add` with each name that the handle supports, in the order of the class's supported property names. A
    // class with namedFn has it.
    void (*PR_NULLABLE namesFn)(PrJsRealm* realm, void* handle, PrJsNameFn add, void* PR_NULLABLE context);

    // The named property setter (webidl/#dfn-named-property-setter), which a set of any name of the wrapper itself
    // calls, whether or not the handle supports it, and the named property deleter
    // (webidl/#dfn-named-property-deleter), which a delete of a named property that shows calls. Each returns false if
    // it threw. Null for a class whose named properties are read-only, or cannot be deleted.
    bool (*PR_NULLABLE namedSetFn)(PrJsRealm* realm, void* handle, PrStringView name, PrJsValue value);
    bool (*PR_NULLABLE namedDeleteFn)(PrJsRealm* realm, void* handle, PrStringView name);
    PrJsNamedFlags namedFlags;

    // The serialization steps of a serializable platform object (html/#serialization-steps): writes the handle's state
    // with the writes of pr/js_serialize.h, and returns false after throwing. Null for a class whose objects are not
    // serializable; its subclasses have their own. deserializeFn reads the state back in another realm into a new
    // handle, and writes its wrapper (html/#deserialization-steps).
    bool (*PR_NULLABLE serializeFn)(PrJsRealm* realm, void* handle, PrJsSerialWriter* writer);
    bool (*PR_NULLABLE deserializeFn)(PrJsRealm* realm, PrJsSerialReader* reader, PrJsValue* out);

    // Returns true if a transferable platform object (html/#transferable-objects) can be transferred now, as one that
    // is detached cannot. Null for a class whose objects are not transferable (prJsSerialize).
    bool (*PR_NULLABLE transferableFn)(void* handle);

    // The object that a wrapper presents to script of `realm`, in the current scope, as a WindowProxy presents the
    // Window of its browsing context's active document (html/#windowproxy), or null once it presents none, which makes
    // each operation on the wrapper throw a TypeError. Null for a class of ordinary wrappers. A class with presentsFn
    // makes forwarding wrappers: each internal method of the wrapper is the presented object's, with the wrapper as the
    // receiver of a [[Get]] and a [[Set]], so that an accessor runs with it as its this. The wrapper has no properties
    // of its own and holds none of the invariants of a proxy, as a WindowProxy does not. The wrapper belongs to no
    // realm, as a WindowProxy, which every realm shares, does not, so it keeps none alive. To prJsValueHandle, and so
    // to the host's functions that it is the `this` of, the wrapper is what the class presents to a null realm: an
    // object that stands for what it presents to any realm, as a Window's global does for each view of the Window.
    PrJsObject* PR_NULLABLE (*PR_NULLABLE presentsFn)(void* handle, PrJsRealm* PR_NULLABLE realm);

    // The security check of a wrapper that a host member's `this` reaches through a forwarding wrapper or a proxy that
    // stands for it (webidl/#dfn-perform-a-security-check), as a Window is reached through its WindowProxy: returns
    // true if script of `realm` may use the wrapper as the `this` of a member that is not a cross-origin one
    // (PrJsMemberFlag_CrossOrigin), or throws and returns false. The nearest class that has one checks the wrappers of
    // its derived classes too. Null checks nothing.
    bool (*PR_NULLABLE thisCheckFn)(void* handle, PrJsRealm* realm);

    // The handle's value pairs, which a pair iterator gives (webidl/#dfn-value-pairs-to-iterate-over): writes the key
    // and the value at `index`, in the current scope, and returns true, or returns false past the last. An iterator
    // reads a pair at each step, so it sees what changes as it runs. Null for a class without pairs; the class of a
    // PairIterable interface (PrJsClassFlag_PairIterable), or a class that it derives from, has them.
    bool (*PR_NULLABLE pairFn)(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* key, PrJsValue* value);

    // The exotic steps of the class's wrappers, as a Location's (html/#the-location-interface): ImmutablePrototype
    // makes [[SetPrototypeOf]] refuse any prototype but the one that a wrapper has (html/#location-setprototypeof), and
    // KeepsExtensible makes [[PreventExtensions]] refuse (html/#location-preventextensions), so that a wrapper stays
    // extensible.
    PrJsHostClassFlags flags;
};

// Returns true if a root is alive in the collection that is asking PrJsOpaqueRootKind::heldFn: script reaches one of
// its wrappers, or something holds it, or a live root owns or reports it.
bool prJsHeapOpaqueRootIsLive(const PrJsHeap* heap, const void* root);

// Sets the prototype that the realm's wrappers of `hostClass` inherit. A wrapper whose prototype script replaces holds
// state.
void prJsRealmSetPrototype(PrJsRealm* realm, const PrJsHostClass* hostClass, PrJsObject* prototype);

// How a host's global object behaves beyond a [Global] platform object, whose prototype is immutable
// (webidl/#platform-object-setprototypeof).
enum {
    // The global stands for its WindowProxy as well, whose extensions cannot be prevented
    // (html/#windowproxy-preventextensions).
    PrJsGlobalFlag_WindowProxy = 1 << 0,
};
typedef uint8_t PrJsGlobalFlags;

// Makes the realm's global object the wrapper of `handle`, as a window is its realm's global: it inherits the realm's
// prototype of `hostClass`, retains the handle, and lives as long as the realm. The handle has no wrapper yet.
void prJsRealmSetGlobalHandle(PrJsRealm* realm, const PrJsHostClass* hostClass, void* handle, PrJsGlobalFlags flags);

// The handle's wrapper, in the current scope: the same object while it is alive, or a new one of the realm, which
// retains the handle. A handle has one wrapper in its heap, of the class and realm that first wrapped it.
PrJsObject* prJsWrap(PrJsRealm* realm, const PrJsHostClass* hostClass, void* handle);

// The handle's wrapper in the heap, in the current scope, or null if it has none: a notification about the handle
// reaches script only through a wrapper that script may hold, in that wrapper's realm.
PrJsObject* PR_NULLABLE prJsWrapperFind(PrJsHeap* heap, const PrJsHostClass* hostClass, void* handle);

// The handle that a wrapper stands for, or null if the object is no wrapper.
void* PR_NULLABLE prJsWrapperHandle(const PrJsObject* object);

// The handle of a wrapper whose class is `hostClass` or derives from it, or null for any other value.
void* PR_NULLABLE prJsValueHandle(PrJsValue value, const PrJsHostClass* hostClass);

// The handle of the call's `this`, a wrapper of `hostClass` or a class derived from it, as a Web IDL operation or
// attribute takes it: an undefined or null `this` is the realm's global object (webidl/#dfn-create-operation-function).
// A wrapper that `this` reaches through a forwarding wrapper or a proxy passes its class's security check for the
// call's realm, unless the callee is a cross-origin member (PrJsHostClass::thisCheckFn), or the check throws and this
// returns null. For any other value, throws a TypeError and returns null.
void* PR_NULLABLE prJsCallThisHandle(PrJsCall* call, const PrJsHostClass* hostClass);

// The wrapper whose handle prJsCallThisHandle gave the call: `this` itself, the global object for an undefined or null
// `this`, or the wrapper that `this` reaches through a forwarding wrapper or a proxy. The call has taken its handle.
PrJsObject* prJsCallThisWrapper(const PrJsCall* call);

// The realm that a wrapper was made in, whose prototype of its class it started with, or null for a wrapper that
// forwards to another object (PrJsHostClass::presentsFn), which belongs to no realm. The object is a wrapper.
PrJsRealm* PR_NULLABLE prJsWrapperRealm(const PrJsObject* wrapper);

// A wrapper's internal values: what the binding keeps for script with the wrapper, where script cannot see it, such as
// an event's detail. A wrapper with one holds state. An index past the last holds undefined.
void prJsWrapperSetInternal(PrJsObject* wrapper, uint32_t index, PrJsValue value);
PrJsValue prJsWrapperInternal(const PrJsObject* wrapper, uint32_t index);

// ---------------------------------------------------------------------------------------------------------------------
// Cells

// Memory in the heap that a library lays out, such as WebAssembly's GC objects, which the collector frees once nothing
// reaches it. A cell reaches values and other cells only as its class reports them, and script never sees one: an
// opaque object can stand for it (prJsObjectCreateOpaque).

// The kind of a library's cells. The class outlives the heap.
typedef struct PrJsCellClass {
    // Reports the values and cells that the cell reaches.
    void (*traceFn)(void* cell, PrJsTracer* tracer);

    // Frees what the cell owns outside the heap, such as a WebAssembly memory's bytes, once the collector finds it dead
    // or the heap is destroyed, or null for a cell that owns nothing. The cells that it reaches may be dead already, so
    // it reads none of them, and it neither allocates in the heap nor runs script.
    void (*PR_NULLABLE finalizeFn)(void* cell);
} PrJsCellClass;

// Creates a zeroed cell of `size` bytes, aligned to 16. No scope keeps it: it lives from the next safepoint on only if
// something that the heap traces reaches it, or a scope that prJsScopeKeepCell put it in.
void* prJsCellCreate(PrJsHeap* heap, const PrJsCellClass* cellClass, size_t size);

// Keeps a cell alive until the current scope ends.
void prJsScopeKeepCell(PrJsHeap* heap, void* cell);

// The write barrier of a cell: a library that stores a value or a cell into a cell calls it with the cell after the
// store, with no safepoint between the two.
void prJsCellWritten(void* cell);

// Reports a cell that a cell or a heap's data reaches.
void prJsTracerVisitCell(PrJsTracer* tracer, void* PR_NULLABLE cell);

// Reports a realm that a cell or a heap's data reaches, which lives while they do (prJsRealmRelease), as a host's
// function that runs in the realm needs it.
void prJsTracerVisitRealm(PrJsTracer* tracer, PrJsRealm* realm);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

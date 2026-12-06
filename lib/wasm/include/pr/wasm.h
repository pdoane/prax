// WebAssembly: modules decoded and validated from the binary format, instantiated in a store, and run by an
// interpreter.
//
// An engine holds what its modules and stores share: the canonical types that their types are. A module is immutable
// and may be instantiated in any number of its engine's stores. Everything a module's instantiation creates, and every
// memory, table, global and host function that the embedder creates, belongs to one store, and lives until the store is
// destroyed or, for a store whose embedder collects (PrWasmStoreOptions), until its collector frees it. An engine and
// its modules are thread-safe, and a store and its objects are used by one thread at a time.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Types

// What modules and stores share (above). An engine is reference counted, and its modules and stores hold references to
// it.
typedef struct PrWasmEngine PrWasmEngine;

// Creates an engine with no types yet.
PrWasmEngine* prWasmEngineCreate(void);

// Adds or releases a reference. The last release frees the engine.
void prWasmEngineRetain(PrWasmEngine* engine);
void prWasmEngineRelease(PrWasmEngine* PR_NULLABLE engine);

// The heap type of a reference: an abstract one, by the binary format's code, or a concrete type of an engine, which is
// kPrWasmHeapTypeConcrete plus the type's canonical index. Two concrete types of one engine are the same if and only if
// their heap types are equal.
enum {
    PrWasmHeapType_Exn = 0x69,
    PrWasmHeapType_Array = 0x6a,
    PrWasmHeapType_Struct = 0x6b,
    PrWasmHeapType_I31 = 0x6c,
    PrWasmHeapType_Eq = 0x6d,
    PrWasmHeapType_Any = 0x6e,
    PrWasmHeapType_Extern = 0x6f,
    PrWasmHeapType_Func = 0x70,
    PrWasmHeapType_None = 0x71,
    PrWasmHeapType_NoExtern = 0x72,
    PrWasmHeapType_NoFunc = 0x73,
    PrWasmHeapType_NoExn = 0x74,
};
typedef uint32_t PrWasmHeapType;

// The heap type of an engine's concrete type of canonical index 0, after which its other types follow.
enum { kPrWasmHeapTypeConcrete = 0x80 };

// The type of a value: a number's type, by the binary format's code, or a reference type, whose low byte is the code of
// a nullable or a non-nullable reference and whose higher bits are its heap type. The shorthands of the nullable
// references to the abstract heap types are listed too.
enum {
    PrWasmValueType_None = 0,
    PrWasmValueType_I32 = 0x7f,
    PrWasmValueType_I64 = 0x7e,
    PrWasmValueType_F32 = 0x7d,
    PrWasmValueType_F64 = 0x7c,
    PrWasmValueType_V128 = 0x7b,
    PrWasmValueType_NullableRef = 0x63,
    PrWasmValueType_Ref = 0x64,

    PrWasmValueType_FuncRef = PrWasmValueType_NullableRef | PrWasmHeapType_Func << 8,
    PrWasmValueType_ExternRef = PrWasmValueType_NullableRef | PrWasmHeapType_Extern << 8,
    PrWasmValueType_AnyRef = PrWasmValueType_NullableRef | PrWasmHeapType_Any << 8,
    PrWasmValueType_EqRef = PrWasmValueType_NullableRef | PrWasmHeapType_Eq << 8,
    PrWasmValueType_I31Ref = PrWasmValueType_NullableRef | PrWasmHeapType_I31 << 8,
    PrWasmValueType_StructRef = PrWasmValueType_NullableRef | PrWasmHeapType_Struct << 8,
    PrWasmValueType_ArrayRef = PrWasmValueType_NullableRef | PrWasmHeapType_Array << 8,
    PrWasmValueType_ExnRef = PrWasmValueType_NullableRef | PrWasmHeapType_Exn << 8,
    PrWasmValueType_NullRef = PrWasmValueType_NullableRef | PrWasmHeapType_None << 8,
    PrWasmValueType_NullExternRef = PrWasmValueType_NullableRef | PrWasmHeapType_NoExtern << 8,
    PrWasmValueType_NullFuncRef = PrWasmValueType_NullableRef | PrWasmHeapType_NoFunc << 8,
    PrWasmValueType_NullExnRef = PrWasmValueType_NullableRef | PrWasmHeapType_NoExn << 8,
};
typedef uint32_t PrWasmValueType;

// Returns true if `type` is a reference type, and true if it is a nullable one.
PR_CONSTEXPR bool prWasmValueTypeIsReference(PrWasmValueType type) {
    return (type & 0xff) == PrWasmValueType_NullableRef || (type & 0xff) == PrWasmValueType_Ref;
}
PR_CONSTEXPR bool prWasmRefTypeIsNullable(PrWasmValueType type) {
    return (type & 0xff) == PrWasmValueType_NullableRef;
}

// The heap type of a reference type, and the reference type of a heap type.
PR_CONSTEXPR PrWasmHeapType prWasmRefTypeHeap(PrWasmValueType type) {
    return type >> 8;
}
PR_CONSTEXPR PrWasmValueType prWasmRefType(PrWasmHeapType heap, bool nullable) {
    return heap << 8 | (nullable ? PrWasmValueType_NullableRef : PrWasmValueType_Ref);
}

// The top of a heap type's hierarchy, which an engine's concrete type belongs to: any, extern, func or exn.
PrWasmHeapType prWasmHeapTypeTop(const PrWasmEngine* engine, PrWasmHeapType heap);

// Returns true if value type `type` matches `expected`, of an engine's types (wasm-core-2/#matching): it is the same
// type or a subtype of it.
bool prWasmValueTypeMatches(const PrWasmEngine* engine, PrWasmValueType type, PrWasmValueType expected);

// A reference of the any and the extern hierarchies, which share their values (wasm-core-2/#syntax-ref): null, which is
// zero, an i31, which is a 31-bit integer that needs no object, an object of a struct or an array type, or a host
// value, which is a word of the embedder's that WebAssembly holds and passes on without looking into it. A conversion
// between the hierarchies keeps the reference.
typedef uint64_t PrWasmRef;

// An object of a struct or an array type, which belongs to a store.
typedef struct PrWasmObject PrWasmObject;

// A host value's reference, of a word below 2^62, and the word of a reference that is a host value.
PR_CONSTEXPR PrWasmRef prWasmRefFromHost(uint64_t word) {
    return word << 2 | 2;
}
PR_CONSTEXPR bool prWasmRefIsHost(PrWasmRef ref) {
    return (ref & 3) == 2;
}
PR_CONSTEXPR uint64_t prWasmRefHost(PrWasmRef ref) {
    return ref >> 2;
}

// An i31's reference, of the low 31 bits of `value`, and the value of a reference that is an i31, sign-extended.
PR_CONSTEXPR PrWasmRef prWasmRefFromI31(int32_t value) {
    return (uint64_t)((uint32_t)value << 1 | 1);
}
PR_CONSTEXPR bool prWasmRefIsI31(PrWasmRef ref) {
    return (ref & 1) != 0;
}
PR_CONSTEXPR int32_t prWasmRefI31(PrWasmRef ref) {
    return (int32_t)(uint32_t)ref >> 1;
}

// An object's reference, and the object of a reference that is one, or null.
PrWasmRef prWasmRefFromObject(PrWasmObject* object);
PrWasmObject* PR_NULLABLE prWasmRefObject(PrWasmRef ref);

// Returns true if `ref`, a reference of the any or the extern hierarchy, is a value of reference type `type` of an
// engine's types, which is of the same hierarchy.
bool prWasmRefMatches(const PrWasmEngine* engine, PrWasmRef ref, PrWasmValueType type);

// A function of an instance or of the host (below).
typedef struct PrWasmFunction PrWasmFunction;

// A value. Which member holds it depends on its type. A float keeps its bits, NaN payloads included. `bits` comes
// first, so that an initializer of zero zeroes every bit. A v128 takes two values in an array of them, its low half
// first, where a call's values and a global's are (prWasmFuncTypeWidth).
typedef union PrWasmValue {
    uint64_t bits;
    int32_t int32;
    int64_t int64;
    float float32;
    double float64;
    PrWasmFunction* PR_NULLABLE funcRef;
    PrWasmRef ref;              // of the any or the extern hierarchy
} PrWasmValue;
PR_STATIC_ASSERT(sizeof(PrWasmValue) == 8);

// The parameter and result types of a function, a canonical type of an engine, which lives as long as the engine. Two
// function types of an engine are the same if and only if their pointers are equal.
typedef struct PrWasmFuncType PrWasmFuncType;

// The function type's parameters and results.
uint32_t prWasmFuncTypeParamCount(const PrWasmFuncType* type);
PrWasmValueType prWasmFuncTypeParam(const PrWasmFuncType* type, uint32_t index);
uint32_t prWasmFuncTypeResultCount(const PrWasmFuncType* type);
PrWasmValueType prWasmFuncTypeResult(const PrWasmFuncType* type, uint32_t index);

// The values that a call of a function of `type` takes in its array (prWasmFunctionCall): the larger of its parameters'
// and its results', each a value but a v128, which takes two.
uint32_t prWasmFuncTypeWidth(const PrWasmFuncType* type);

// Returns true if `type` is `expected` or a declared subtype of it.
bool prWasmFuncTypeMatches(const PrWasmFuncType* type, const PrWasmFuncType* expected);

// Returns the engine's function type of `params` and `results`, a final type of its own recursive group, of the
// engine's value types, or null if the engine has no room for another type.
const PrWasmFuncType* PR_NULLABLE prWasmFuncTypeIntern(PrWasmEngine* engine, const PrWasmValueType* PR_NULLABLE params,
    uint32_t paramCount, const PrWasmValueType* PR_NULLABLE results, uint32_t resultCount);

// The storage type of a struct's field or an array's element: a value type, or a packed type, which holds an i32 in
// fewer bytes, by the binary format's code.
enum {
    PrWasmStorageType_I8 = 0x78,
    PrWasmStorageType_I16 = 0x77,
};
typedef uint32_t PrWasmStorageType;

// Returns the heap type of the engine's array type of `element`, whose elements are mutable if `isMutable`, a final
// type of its own recursive group, or 0 if the engine has no room for another type.
PrWasmHeapType prWasmArrayTypeIntern(PrWasmEngine* engine, PrWasmStorageType element, bool isMutable);

// The function type that a concrete heap type of an engine names, or null for a heap type that names none.
const PrWasmFuncType* PR_NULLABLE prWasmHeapTypeFuncType(const PrWasmEngine* engine, PrWasmHeapType heap);

// The bounds of a memory, in pages of 64 KiB, or of a table, in elements.
typedef struct PrWasmLimits {
    uint64_t min;
    uint64_t max;               // used if `hasMax`
    bool hasMax;
} PrWasmLimits;

// The size of a memory page in bytes, and the most pages that a memory may have.
enum { kPrWasmPageSize = 65536, kPrWasmMaxPages = 65536 };

// The most elements that a table may have.
PR_CONSTANT uint64_t kPrWasmMaxTableSize = 0xffffffffu;

// The most elements that the engine gives a table (wasm-js-api-2/#limits): a table that starts with more is not made,
// and a table does not grow past it.
PR_CONSTANT uint32_t kPrWasmMaxTableElements = 10000000;

// The type of the addresses of a table or a memory.
enum {
    PrWasmAddress_I32,
    PrWasmAddress_I64,
};
typedef uint8_t PrWasmAddress;

// The type of a table: the type of its elements and its addresses, and its bounds.
typedef struct PrWasmTableType {
    PrWasmValueType element;    // a reference type
    PrWasmAddress address;
    PrWasmLimits limits;
} PrWasmTableType;

// The type of a global: the type of its value, and whether instructions may set it.
typedef struct PrWasmGlobalType {
    PrWasmValueType value;
    bool isMutable;
} PrWasmGlobalType;

// The kind of an import or an export, with the binary format's code.
enum {
    PrWasmExternKind_Function = 0,
    PrWasmExternKind_Table = 1,
    PrWasmExternKind_Memory = 2,
    PrWasmExternKind_Global = 3,
    PrWasmExternKind_Tag = 4,
};
typedef uint8_t PrWasmExternKind;

// The type of an import or an export. Which member holds it depends on its kind: a tag's is `function`, the type of its
// exceptions' arguments.
typedef struct PrWasmExternType {
    PrWasmExternKind kind;
    const PrWasmFuncType* PR_NULLABLE function;
    PrWasmTableType table;
    PrWasmLimits memory;
    PrWasmGlobalType global;
} PrWasmExternType;

// ---------------------------------------------------------------------------------------------------------------------
// Modules

// A decoded and validated module, compiled for the interpreter. A module is immutable and reference counted, and is
// thread-safe.
typedef struct PrWasmModule PrWasmModule;

// Decodes, validates and compiles the binary module `bytes`, which the module copies, of the engine's types. Returns
// InvalidData if the bytes are malformed or the module is invalid, with a message in `error` if it is not null, and
// NotSupported if the module uses a feature that the engine does not implement. `module` is null on failure.
PrStatus prWasmModuleCreate(PrWasmEngine* engine, PrByteView bytes, const PrWasmModule* PR_NULLABLE* PR_NONNULL module,
    PrRawString* PR_NULLABLE error);

// Adds or releases a reference. The last release frees the module.
void prWasmModuleRetain(const PrWasmModule* module);
void prWasmModuleRelease(const PrWasmModule* PR_NULLABLE module);

// The engine whose types the module's are, which its stores belong to.
PrWasmEngine* prWasmModuleEngine(const PrWasmModule* module);

// An import of a module. The names are valid as long as the module.
typedef struct PrWasmImport {
    PrStringView module;
    PrStringView name;
    PrWasmExternType type;
} PrWasmImport;

// The module's imports, in the order that instantiation takes them.
uint32_t prWasmModuleImportCount(const PrWasmModule* module);
PrWasmImport prWasmModuleImport(const PrWasmModule* module, uint32_t index);

// An export of a module. The name is valid as long as the module.
typedef struct PrWasmExport {
    PrStringView name;
    PrWasmExternType type;
} PrWasmExport;

// The module's exports, in the order of its export section.
uint32_t prWasmModuleExportCount(const PrWasmModule* module);
PrWasmExport prWasmModuleExport(const PrWasmModule* module, uint32_t index);

// The module's custom sections, in order. The name and the contents are valid as long as the module.
typedef struct PrWasmCustomSection {
    PrStringView name;
    PrByteView contents;
} PrWasmCustomSection;

// The module's custom sections, in the order of the binary.
uint32_t prWasmModuleCustomSectionCount(const PrWasmModule* module);
PrWasmCustomSection prWasmModuleCustomSection(const PrWasmModule* module, uint32_t index);

// ---------------------------------------------------------------------------------------------------------------------
// Stores

// The objects of instantiated modules, and the state of the calls that run in them.
typedef struct PrWasmStore PrWasmStore;

// A linear memory (below).
typedef struct PrWasmMemory PrWasmMemory;

// An object of a store that an embedder's collector frees (Entities, below).
typedef struct PrWasmEntity PrWasmEntity;

// Called after a memory or a table of the store grows, whether a call or the API grew it, and whether or not it gained
// anything. A memory's earlier bytes may have moved, and the entity may keep more bytes (prWasmEntityBytes).
typedef void (*PrWasmEntityGrownFn)(void* PR_NULLABLE context, PrWasmEntity* entity);

// Asked as calls run, at intervals of their loops and function entries, whether to stop them, as a deadline does.
// Returns true to stop: the call from outside ends with PrWasmTrap_Interrupted, which no handler of the store's code
// catches.
typedef bool (*PrWasmInterruptFn)(void* PR_NULLABLE context);

// Allocates the memory of a GC object of `size` bytes, zeroed and aligned to 16, in the embedder's heap (below), or
// returns null if the heap has no room for it.
typedef void* PR_NULLABLE (*PrWasmAllocateFn)(void* PR_NULLABLE context, size_t size);

// The write barrier of the embedder's heap: called after a reference is stored into `object`.
typedef void (*PrWasmWrittenFn)(void* PR_NULLABLE context, PrWasmObject* object);

// Called with each entity that the store creates, for an embedder whose collector frees them: the store keeps none.
typedef void (*PrWasmEntityCreatedFn)(void* PR_NULLABLE context, PrWasmEntity* entity);

// The write barrier of the entities: called after a reference is stored into `entity`, a table or a global.
typedef void (*PrWasmEntityWrittenFn)(void* PR_NULLABLE context, PrWasmEntity* entity);

// Called when the process has no address space left for a memory, so that the embedder frees what it can, as a
// collection frees the memories that nothing reaches, before the store tries once more. It may collect where
// entityCreatedFn may.
typedef void (*PrWasmReclaimFn)(void* PR_NULLABLE context);

// How deep calls may nest in a store, what the embedder is told of its memories, and where the store's GC objects live.
// A call past either limit traps with PrWasmTrap_Exhaustion.
//
// An embedder with a collector of its own gives allocateFn, writtenFn, entityCreatedFn and entityWrittenFn, and its
// collector frees an object or an entity once neither it nor the store reaches it: the store reports what it reaches
// with prWasmStoreTrace, an object with prWasmObjectTrace, and an entity with prWasmEntityTrace. allocateFn may collect
// first, at a point where every reference that the store's calls hold is in what prWasmStoreTrace reports, and so may
// entityCreatedFn, at which the entity can be traced. Without them, the store keeps every object and entity until it is
// destroyed.
typedef struct PrWasmStoreOptions {
    uint32_t stackSlots;        // the 8-byte slots of locals and operands that calls may hold together
    uint32_t maxFrames;         // the calls that may be active together

    PrWasmEntityGrownFn PR_NULLABLE grownFn;
    PrWasmAllocateFn PR_NULLABLE allocateFn;
    PrWasmWrittenFn PR_NULLABLE writtenFn;
    PrWasmEntityCreatedFn PR_NULLABLE entityCreatedFn;
    PrWasmEntityWrittenFn PR_NULLABLE entityWrittenFn;
    PrWasmInterruptFn PR_NULLABLE interruptFn;
    PrWasmReclaimFn PR_NULLABLE reclaimFn;
    void* PR_NULLABLE context;  // the context of each function
} PrWasmStoreOptions;

// About two million slots and a hundred thousand frames, and no functions.
PrWasmStoreOptions prWasmStoreOptionsDefault(void);

// Creates an empty store of the engine, whose modules it instantiates. A null `options` means the defaults.
PrWasmStore* prWasmStoreCreate(PrWasmEngine* engine, const PrWasmStoreOptions* PR_NULLABLE options);

// Frees the store and every object in it.
void prWasmStoreDestroy(PrWasmStore* PR_NULLABLE store);

// The store's engine.
PrWasmEngine* prWasmStoreEngine(const PrWasmStore* store);

// Bounds the address space that the store's memories reserve together, which a memory reserves for its largest size
// where the process has the room. A memory that would pass the bound is made as one past the process's address space
// is: the store asks the embedder to reclaim (PrWasmReclaimFn) and tries once more. 0, the default, bounds them by the
// process alone.
void prWasmStoreSetMaxReserved(PrWasmStore* store, uint64_t bytes);

// Receives what a store, an object or an entity reaches: a reference of the any, the extern or the exn hierarchy, an
// object or a host value, never null or an i31, and an entity, which a function reference reaches as its instance, or
// as itself for a function of the host. A store that keeps its own entities reports none.
typedef struct PrWasmVisitor {
    void (*ref)(void* PR_NULLABLE context, PrWasmRef ref);
    void (*PR_NULLABLE entity)(void* PR_NULLABLE context, PrWasmEntity* entity);
    void* PR_NULLABLE context;
} PrWasmVisitor;

// Reports what the store holds: the frames of its calls, which hold references only at calls and allocations, and what
// the store's own entities reach, of a store that keeps them.
void prWasmStoreTrace(const PrWasmStore* store, const PrWasmVisitor* visitor);

// ---------------------------------------------------------------------------------------------------------------------
// Traps

// Why a call ended without its results.
enum {
    PrWasmTrap_None,
    PrWasmTrap_Unreachable,         // an unreachable instruction ran
    PrWasmTrap_MemoryOutOfBounds,
    PrWasmTrap_TableOutOfBounds,
    PrWasmTrap_NullFunction,        // call_indirect reached a null element
    PrWasmTrap_SignatureMismatch,   // call_indirect reached a function of another type
    PrWasmTrap_DivideByZero,
    PrWasmTrap_IntegerOverflow,     // a result that the integer type cannot hold, of a division or a truncation
    PrWasmTrap_InvalidConversion,   // a truncation of NaN to an integer
    PrWasmTrap_Exhaustion,          // the call stack is full (PrWasmStoreOptions)
    PrWasmTrap_NullReference,       // an instruction that needs a reference reached null
    PrWasmTrap_ArrayOutOfBounds,    // an array access past the array's length
    PrWasmTrap_CastFailure,         // ref.cast reached a reference of another type
    PrWasmTrap_AllocationTooLarge,  // an array of more bytes than the engine allows
    PrWasmTrap_Exception,           // an exception that no handler caught, which the store holds (below)
    PrWasmTrap_Host,                // a host function failed; the embedder holds the reason
    PrWasmTrap_Suspended,           // a host function suspended the call (prWasmFunctionCallSuspendable)
    PrWasmTrap_Interrupted,         // the store's interruptFn stopped the call (PrWasmStoreOptions)
    PrWasmTrap_Count,
};
typedef uint8_t PrWasmTrap;

// The message of `trap`, in the words of the specification where it has them.
PrStringView prWasmTrapMessage(PrWasmTrap trap);

// ---------------------------------------------------------------------------------------------------------------------
// Tags and exceptions (wasm-core-2/#exceptions)

// A tag: the identity that an exception carries, with the type of its arguments, a function type without results. A tag
// belongs to a store.
typedef struct PrWasmTag PrWasmTag;

// Creates a tag of `type`, of the store's engine, in `store`.
PrWasmTag* prWasmTagCreate(PrWasmStore* store, const PrWasmFuncType* type);

// The tag's type.
const PrWasmFuncType* prWasmTagType(const PrWasmTag* tag);

// An exception is an object (PrWasmObject) of the exn hierarchy: its tag and its arguments. Creates one of `tag`, whose
// arguments `values` holds as the tag's type lists them. It is allocated as code's objects are, so the embedder's
// allocateFn may collect, and returns null if it cannot allocate.
PrWasmObject* PR_NULLABLE prWasmObjectCreateException(PrWasmStore* store, PrWasmTag* tag, const PrWasmValue* PR_NULLABLE values);

// Returns true if an object is an exception, and an exception's tag and argument at `index`.
bool prWasmObjectIsException(const PrWasmObject* object);
PrWasmTag* prWasmObjectExceptionTag(const PrWasmObject* exception);
PrWasmValue prWasmObjectExceptionArg(const PrWasmObject* exception, uint32_t index);

// Throws `exception` from a host function, which then returns false: the call that reached the host function unwinds to
// a handler of the store's code, or ends with PrWasmTrap_Exception. A host function that returns false without one
// traps with PrWasmTrap_Host, which no handler catches.
void prWasmStoreThrow(PrWasmStore* store, PrWasmObject* exception);

// The exception of a call that ended with PrWasmTrap_Exception, which the store gives up, or null if none is pending.
PrWasmObject* PR_NULLABLE prWasmStoreTakeException(PrWasmStore* store);

// ---------------------------------------------------------------------------------------------------------------------
// Functions

// A function of an instance or of the host. Two values that refer to the same function compare equal.
//
// Receives a call of a host function. `values` holds the call's arguments, as the function's type lists them, and
// receives its results in their place. Returns false if the call fails, which traps with PrWasmTrap_Host: the embedder
// keeps the reason, such as a script's exception, and gives it to whoever made the outermost call. A host function may
// call into the store.
typedef bool (*PrWasmHostFn)(void* PR_NULLABLE context, PrWasmFunction* function, PrWasmValue* values);

// Creates a host function of `type`, of the store's engine, in `store`, whose index is `index`. It calls `fn` with
// `context`.
PrWasmFunction* prWasmFunctionCreateHost(PrWasmStore* store, const PrWasmFuncType* type, uint32_t index, PrWasmHostFn fn,
    void* PR_NULLABLE context);

// The function's type, a canonical type of its store's engine.
const PrWasmFuncType* prWasmFunctionType(const PrWasmFunction* function);

// The function's index in its instance's module, or the index that a host function was made with.
uint32_t prWasmFunctionIndex(const PrWasmFunction* function);

// The function's context if it is a host function, or null.
void* PR_NULLABLE prWasmFunctionHostContext(const PrWasmFunction* function);

// A word that the embedder keeps for the function, such as the object that stands for it in a script. It is null when
// the function is created.
void* PR_NULLABLE prWasmFunctionSlot(const PrWasmFunction* function);
void prWasmFunctionSetSlot(PrWasmFunction* function, void* PR_NULLABLE slot);

// Calls `function` in `store`. `values` holds the arguments, as the function's type lists them, and receives the
// results in their place, so it has room for the larger of the two (prWasmFuncTypeWidth). Returns PrWasmTrap_None if
// the call returned. A host function may make such a call while a call that reached it is active.
PrWasmTrap prWasmFunctionCall(PrWasmStore* store, PrWasmFunction* function, PrWasmValue* PR_NULLABLE values);

// ---------------------------------------------------------------------------------------------------------------------
// Suspension
//
// A call from outside may be suspendable: a host function that it reaches through the store's code alone may suspend
// it, which ends the call with PrWasmTrap_Suspended and keeps its frames apart from the stack, as a suspension, until
// the embedder resumes it. A suspended call takes no room on the stack, and it resumes on top of whatever calls are
// then in progress, so calls may suspend and resume in any order.

// A suspended call. The references that its frames hold are not the store's to trace: the embedder that keeps it traces
// them (prWasmSuspensionTrace), so that a suspension that nothing will resume dies with what holds it.
typedef struct PrWasmSuspension PrWasmSuspension;

// Calls `function` as prWasmFunctionCall does, except that the call may suspend: it then returns PrWasmTrap_Suspended
// and writes its suspension to `suspension`, which is written for no other outcome.
PrWasmTrap prWasmFunctionCallSuspendable(PrWasmStore* store, PrWasmFunction* function, PrWasmValue* PR_NULLABLE values,
    PrWasmSuspension* PR_NULLABLE* PR_NONNULL suspension);

// In a host function: returns true if it may suspend the call that reached it, which is suspendable and is the
// innermost call from outside, so that only the store's code has run since it began.
bool prWasmStoreCanSuspend(const PrWasmStore* store);

// Suspends the call that reached a host function that may (prWasmStoreCanSuspend), which then returns false. The host
// function's results are what the call resumes with.
void prWasmStoreSuspend(PrWasmStore* store);

// Resumes a suspended call: the host function that suspended it returns `results`, as its type lists them, or throws
// `exception` if it is not null. The call then continues on top of the calls in progress, and ends as
// prWasmFunctionCallSuspendable's does, with its results in `values`, or suspended again. The suspension is consumed.
PrWasmTrap prWasmSuspensionResume(PrWasmStore* store, PrWasmSuspension* suspension,
    const PrWasmValue* PR_NULLABLE results, PrWasmObject* PR_NULLABLE exception, PrWasmValue* PR_NULLABLE values,
    PrWasmSuspension* PR_NULLABLE* PR_NONNULL next);

// Abandons a suspended call, which will not resume, and frees it. A store frees those that remain when it is destroyed.
void prWasmSuspensionAbandon(PrWasmStore* store, PrWasmSuspension* suspension);

// Reports what a suspended call's frames hold.
void prWasmSuspensionTrace(const PrWasmSuspension* suspension, const PrWasmVisitor* visitor);

// ---------------------------------------------------------------------------------------------------------------------
// Objects

// A struct or an array, which an instance's code allocates. An object lives as long as its store, or until the
// collector of a store whose embedder collects frees it (PrWasmStoreOptions).

// The object's type, a concrete heap type of the store's engine.
PrWasmHeapType prWasmObjectType(const PrWasmObject* object);

// An array's length, and its elements, each of its element type's size: 1, 2, 4, 8 or 16 bytes, little-endian. An
// element that holds a reference is not written through them, which only an instruction's write barrier may.
uint32_t prWasmArrayLength(const PrWasmObject* array);
void* prWasmArrayElements(PrWasmObject* array);

// Reports what the object's fields or elements hold, and an exception's tag. The object's slot is the embedder's to
// report.
void prWasmObjectTrace(const PrWasmObject* object, const PrWasmVisitor* visitor);

// A word that the embedder keeps for the object, such as the object that stands for it in a script. It is null when the
// object is created.
void* PR_NULLABLE prWasmObjectSlot(const PrWasmObject* object);
void prWasmObjectSetSlot(PrWasmObject* object, void* PR_NULLABLE slot);

// ---------------------------------------------------------------------------------------------------------------------
// Memories

// A linear memory: bytes that are addressed from zero and grow in pages.

// Creates a memory of `limits.min` zeroed pages, which may grow to `limits.max`, or returns null if the process has no
// room for it. The limits are at most kPrWasmMaxPages, and `min` is at most `max`.
PrWasmMemory* PR_NULLABLE prWasmMemoryCreate(PrWasmStore* store, PrWasmLimits limits);

// The memory's limits, whose minimum is its size in pages.
PrWasmLimits prWasmMemoryType(const PrWasmMemory* memory);

// The memory's bytes, valid until it grows.
uint8_t* PR_NULLABLE prWasmMemoryData(const PrWasmMemory* memory);
uint64_t prWasmMemorySize(const PrWasmMemory* memory);

// Adds `pages` zeroed pages to the memory, and writes the earlier number of pages to `oldPages`. Returns false, and
// changes nothing, if the memory would pass its maximum.
bool prWasmMemoryGrow(PrWasmMemory* memory, uint64_t pages, uint64_t* PR_NULLABLE oldPages);

// A word that the embedder keeps for the memory, such as the buffer that a script sees. It is null when the memory is
// created.
void* PR_NULLABLE prWasmMemorySlot(const PrWasmMemory* memory);
void prWasmMemorySetSlot(PrWasmMemory* memory, void* PR_NULLABLE slot);

// ---------------------------------------------------------------------------------------------------------------------
// Tables

// A table of references, which call_indirect and the table instructions reach by index.
typedef struct PrWasmTable PrWasmTable;

// Creates a table of `type` whose elements are all `initial`, or returns null if `min` is past kPrWasmMaxTableElements.
// The limits are at most kPrWasmMaxTableSize, and `min` is at most `max`.
PrWasmTable* PR_NULLABLE prWasmTableCreate(PrWasmStore* store, PrWasmTableType type, PrWasmValue initial);

// The table's type, whose minimum is its size, and its size.
PrWasmTableType prWasmTableType(const PrWasmTable* table);
uint32_t prWasmTableSize(const PrWasmTable* table);

// The element at `index`, which is less than the size, and setting it. A write tells the embedder of the table's store
// (PrWasmStoreOptions::entityWrittenFn), as any reference that a table takes does.
PrWasmValue prWasmTableElement(const PrWasmTable* table, uint32_t index);
void prWasmTableSetElement(PrWasmStore* store, PrWasmTable* table, uint32_t index, PrWasmValue value);

// Adds `count` elements of `initial` to the table of `store`, and writes the earlier size to `oldSize`. Returns false,
// and changes nothing, if the table would pass its maximum.
bool prWasmTableGrow(PrWasmStore* store, PrWasmTable* table, uint32_t count, PrWasmValue initial, uint32_t* PR_NULLABLE oldSize);

// ---------------------------------------------------------------------------------------------------------------------
// Globals

// A value that instances share by import and export.
typedef struct PrWasmGlobal PrWasmGlobal;

// Creates a global of `type` that holds `value`.
PrWasmGlobal* prWasmGlobalCreate(PrWasmStore* store, PrWasmGlobalType type, const PrWasmValue* value);

// The global's type and value.
PrWasmGlobalType prWasmGlobalType(const PrWasmGlobal* global);
void prWasmGlobalValue(const PrWasmGlobal* global, PrWasmValue* out);

// Sets the value of a global of `store`, whether or not it is mutable, which tells the store's embedder
// (PrWasmStoreOptions::entityWrittenFn).
void prWasmGlobalSetValue(PrWasmStore* store, PrWasmGlobal* global, const PrWasmValue* value);

// ---------------------------------------------------------------------------------------------------------------------
// Instances

// A module instantiated in a store, with its own functions, tables, memories and globals and those it imports.
typedef struct PrWasmInstance PrWasmInstance;

// An object that an instance imports or exports. Which member is set depends on the kind.
typedef struct PrWasmExtern {
    PrWasmExternKind kind;
    union {
        PrWasmFunction* function;
        PrWasmTable* table;
        PrWasmMemory* memory;
        PrWasmGlobal* global;
        PrWasmTag* tag;
    };
} PrWasmExtern;

// How an instantiation failed.
typedef struct PrWasmInstantiateError {
    PrWasmTrap trap;            // the trap of a segment's initialization or of the start function, or None
    uint32_t import;            // the import that did not match its type, if `trap` is None
} PrWasmInstantiateError;

// Instantiates `module`, of the store's engine, in `store` with `imports`, one for each of the module's imports, in
// order, and runs its start function. Returns NotAllowed if an import does not match its type, which `error` names,
// Limit for a table that the module defines past kPrWasmMaxTableElements or a memory that the process has no room for,
// and InvalidState if a constant expression, a segment's initialization or the start function traps, with the trap in
// `error`. A store's objects that an instantiation changed before it trapped stay changed. `instance` is null on
// failure.
PrStatus prWasmInstanceCreate(PrWasmStore* store, const PrWasmModule* module, const PrWasmExtern* PR_NULLABLE imports,
    uint32_t importCount, PrWasmInstance* PR_NULLABLE* PR_NONNULL instance, PrWasmInstantiateError* PR_NULLABLE error);

// The module that the instance instantiates.
const PrWasmModule* prWasmInstanceModule(const PrWasmInstance* instance);

// The instance's export at `index`, which counts the module's exports (prWasmModuleExport).
PrWasmExtern prWasmInstanceExport(const PrWasmInstance* instance, uint32_t index);

// ---------------------------------------------------------------------------------------------------------------------
// Entities
//
// The functions of the host, the memories, the tables, the globals, the tags and the instances of a store, which an
// embedder's collector frees once nothing reaches them (PrWasmStoreOptions), as wasm-js-api-2 asks of a store whose
// script objects are collected. An instance is the entity of its own functions, which live as long as it does. The
// store tells the embedder of each entity that it creates, traces what each reaches, and frees one when the embedder
// asks, which needs neither the store nor any other entity, so that an embedder may free them in any order, the store
// first.

// What an entity is.
enum {
    PrWasmEntityKind_Function,      // a function of the host
    PrWasmEntityKind_Memory,
    PrWasmEntityKind_Table,
    PrWasmEntityKind_Global,
    PrWasmEntityKind_Tag,
    PrWasmEntityKind_Instance,
};
typedef uint8_t PrWasmEntityKind;

// The entity's kind.
PrWasmEntityKind prWasmEntityKind(const PrWasmEntity* entity);

// A word that the embedder keeps for the entity, such as its collector's cell. It is null when the store creates the
// entity, before the store tells the embedder of it.
void* PR_NULLABLE prWasmEntitySlot(const PrWasmEntity* entity);
void prWasmEntitySetSlot(PrWasmEntity* entity, void* PR_NULLABLE slot);

// The entities of the store's objects: a function's, which for a function of an instance is the instance's, and those
// of the others, which are themselves. An instance's memory that the store made for a module without one has no entity.
PrWasmEntity* prWasmFunctionEntity(PrWasmFunction* function);
PrWasmEntity* PR_NULLABLE prWasmMemoryEntity(PrWasmMemory* memory);
PrWasmEntity* prWasmTableEntity(PrWasmTable* table);
PrWasmEntity* prWasmGlobalEntity(PrWasmGlobal* global);
PrWasmEntity* prWasmTagEntity(PrWasmTag* tag);
PrWasmEntity* prWasmInstanceEntity(PrWasmInstance* instance);

// The object of an entity of a kind, or null for an entity of another kind.
PrWasmFunction* PR_NULLABLE prWasmEntityFunction(PrWasmEntity* entity);
PrWasmMemory* PR_NULLABLE prWasmEntityMemory(PrWasmEntity* entity);
PrWasmTable* PR_NULLABLE prWasmEntityTable(PrWasmEntity* entity);

// The bytes that an entity keeps apart from the objects of the embedder's heap, which an embedder that collects counts:
// a memory's pages, and a table's elements. 0 for an entity of another kind.
uint64_t prWasmEntityBytes(const PrWasmEntity* entity);
PrWasmInstance* PR_NULLABLE prWasmEntityInstance(PrWasmEntity* entity);

// Reports what the entity reaches: a table's elements, a global's value, and an instance's imports, tables, globals,
// tags and element segments. A function of the host reaches what its context does, which is the embedder's to report.
void prWasmEntityTrace(const PrWasmEntity* entity, const PrWasmVisitor* visitor);

// Frees an entity that the store told the embedder of (PrWasmEntityCreatedFn), with what it owns, such as a memory's
// bytes, once the embedder's collector finds that nothing reaches it, or as the embedder destroys its heap.
void prWasmEntityFinalize(PrWasmEntity* entity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

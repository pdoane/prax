// The interpreter's view of a store: the runtime objects that compiled code reaches, the compiled code's instructions,
// and the entry to a call. The interpreter is C, so that every compiler that tail-calls only in C runs it with tail
// calls, and the compiler and the runtime, which are C++, share these definitions with it.

#pragma once

#include "pr/base.h"
#include "pr/mem.h"
#include "pr/wasm.h"

#include "wasm/src/wasm_simd.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// 1 if each handler tail-calls the next instruction's, and 0 if a loop calls each one in turn.
#if defined(PR_MUSTTAIL)
#define WASM_TAIL_CALLS 1
#else
#define WASM_TAIL_CALLS 0
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Runtime objects

// A canonical type's identity, which every type of an engine begins with: its index among the engine's types, and the
// indices of its supertypes from the root down and then its own, so that a check of a subtype compares one index.
typedef struct WasmTypeHead {
    uint32_t index;
    uint32_t depth;                 // its supertypes' count
    const uint32_t* ancestors;      // depth + 1 of them
} WasmTypeHead;

// Returns true if `type` is `expected` or one of its subtypes (wasm-core-2/#match-heaptype).
static inline bool wasmTypeIsSubtype(const WasmTypeHead* type, const WasmTypeHead* expected) {
    return type == expected || (type->depth > expected->depth && type->ancestors[expected->depth] == expected->index);
}

// A function type of an engine, whose head is its type's, which the public API names PrWasmFuncType.
typedef struct PrWasmFuncType {
    WasmTypeHead head;
    uint32_t paramCount;
    uint32_t resultCount;
    uint32_t paramSlots;            // the slots of the parameters, and of the results, of which a v128 takes two
    uint32_t resultSlots;
    const PrWasmValueType* types;   // the parameters, then the results
} WasmFuncType;

// The kinds of composite types.
enum {
    WasmTypeKind_Func,
    WasmTypeKind_Struct,
    WasmTypeKind_Array,
};
typedef uint8_t WasmTypeKind;

// A field's storage type when it is packed (wasm-core-2/#syntax-packtype), or None for a value type.
enum {
    WasmPacked_None,
    WasmPacked_I8,
    WasmPacked_I16,
};
typedef uint8_t WasmPacked;

// How a collector traces a value (wasmValueTypeTrace): not at all, as a reference of the any, the extern or the exn
// hierarchy, or as a function reference, which reaches its function's entity. A value that is traced at all takes a
// write barrier where it is stored.
enum {
    WasmTrace_None,
    WasmTrace_Ref,
    WasmTrace_Func,
};
typedef uint8_t WasmTrace;

// A field of a struct, or the element of an array: its storage type, whether it is mutable, and where it lives in an
// object of a canonical type (WasmObject), which a declaration leaves zero.
typedef struct WasmFieldType {
    PrWasmValueType type;           // the value type, or I32 for a packed field
    WasmPacked packed;
    bool isMutable;
    uint8_t size;                   // in bytes: 1, 2, 4, 8 or 16
    WasmTrace traced;               // how a collector traces it
    uint32_t offset;                // a struct's field's from the object's start, and zero for an array's element
} WasmFieldType;

// A canonical type of an engine. Its `function` comes first: its head, which every type has, and a function type's
// parameters and results, so that a function type is its definition.
typedef struct WasmTypeDef {
    WasmFuncType function;
    WasmTypeKind kind;
    bool isFinal;
    uint32_t fieldCount;
    const WasmFieldType* PR_NULLABLE fields; // a struct's fields, or an array's element
    uint32_t size;                           // the bytes of a struct's object, header included
} WasmTypeDef;

// An object of a struct or an array type, whose fields follow its header at their offsets.
typedef struct WasmObject {
    const WasmTypeDef* type;
    void* PR_NULLABLE slot;         // the embedder's word (prWasmObjectSlot)
} WasmObject;

// An array's header, whose elements follow it.
typedef struct WasmArray {
    WasmObject object;
    uint32_t length;
} WasmArray;

// What an embedder's collector traces and frees (PrWasmEntity): a function of the host, a memory, a table, a global, a
// tag or an instance, each of which starts with it. kWasmNoEntity is the kind of what has no entity of its own: a
// function of an instance, whose instance's is its, and the memory that a store gives a module without one.
typedef struct WasmEntity {
    uint8_t kind;                   // PrWasmEntityKind, or kWasmNoEntity
    void* PR_NULLABLE slot;         // the embedder's word (prWasmEntitySlot)
} WasmEntity;

// The kind of what has no entity of its own (WasmEntity).
#define kWasmNoEntity 0xff

// A tag (PrWasmTag): the identity that exceptions carry, and their arguments' type, a function type without results.
typedef struct WasmTag {
    WasmEntity entity;
    const WasmTypeDef* type;
} WasmTag;

// An exception (PrWasmObject): an object of its tag's function type, whose parameters are its fields after this header.
typedef struct WasmException {
    WasmObject object;
    const WasmTag* tag;
} WasmException;

// Where an array's elements start.
#define WASM_ARRAY_ELEMENTS(array) ((uint8_t*)(array) + sizeof(WasmArray))

// A reference of the any and extern hierarchies, which share it (PrWasmRef): null is 0, an i31 is odd, a host value's
// low bits are 10, and an object is its pointer, whose low bits are 00. A reference of the func hierarchy is its
// WasmFunction.
static inline bool wasmRefIsI31(uint64_t ref) {
    return (ref & 1) != 0;
}
static inline bool wasmRefIsObject(uint64_t ref) {
    return ref != 0 && (ref & 3) == 0;
}

// An instruction, what an instance's code reaches, and a function (below).
typedef struct WasmOp WasmOp;
typedef struct WasmInstanceData WasmInstanceData;
typedef struct WasmFunction WasmFunction;

// A function of an instance, or of the host if `code` is null.
struct WasmFunction {
    WasmEntity entity;              // a function of the host's
    const PrWasmFuncType* type;
    WasmInstanceData* PR_NULLABLE instance;
    const WasmOp* PR_NULLABLE code;

    // The slots of a call's frame: its parameters, then its other locals, then its operands.
    uint32_t paramSlots;
    uint32_t localSlots;            // the locals past the parameters, which a call zeroes
    uint32_t frameSlots;

    PrWasmHostFn PR_NULLABLE hostFn;
    void* PR_NULLABLE hostContext;
    void* PR_NULLABLE slot;         // the embedder's word (prWasmFunctionSlot)
    uint32_t index;                 // in the module's functions, or zero for a host function
};

// Returns true if `ref`, a non-null reference of the hierarchy of `heap`, matches the heap type: an abstract one by its
// code, or a concrete one whose type is `concrete`. A function is a reference of the func hierarchy.
static inline bool wasmRefMatchesHeap(uint64_t ref, PrWasmHeapType heap, const WasmTypeDef* PR_NULLABLE concrete) {
    switch (heap) {
        case PrWasmHeapType_Any:
        case PrWasmHeapType_Extern:
        case PrWasmHeapType_Func:
            return true;
        case PrWasmHeapType_None:
        case PrWasmHeapType_NoExtern:
        case PrWasmHeapType_NoFunc:
        case PrWasmHeapType_NoExn:
            return false;
        case PrWasmHeapType_Eq:
            return wasmRefIsI31(ref) || wasmRefIsObject(ref);
        case PrWasmHeapType_I31:
            return wasmRefIsI31(ref);
        case PrWasmHeapType_Struct:
            return wasmRefIsObject(ref) && ((const WasmObject*)(uintptr_t)ref)->type->kind == WasmTypeKind_Struct;
        case PrWasmHeapType_Array:
            return wasmRefIsObject(ref) && ((const WasmObject*)(uintptr_t)ref)->type->kind == WasmTypeKind_Array;
        case PrWasmHeapType_Exn:
            return true;
        default:
            break;
    }
    if (concrete == NULL || !wasmRefIsObject(ref))
        return false;
    // A function of the func hierarchy has a function type, and an object of the any hierarchy its own type.
    const WasmTypeHead* type = NULL;
    if (concrete->kind == WasmTypeKind_Func)
        type = &((const WasmFunction*)(uintptr_t)ref)->type->head;
    else
        type = &((const WasmObject*)(uintptr_t)ref)->type->function.head;
    return wasmTypeIsSubtype(type, &concrete->function.head);
}

// The address space that a store's memories reserve together, and the most that they may. The store and each memory
// with a reservation hold the account, since an embedder's collector may free a memory after its store.
typedef struct WasmReservations {
    uint32_t references;
    uint64_t reserved;              // in bytes
    uint64_t limit;                 // in bytes, or 0 for what the process has (prWasmStoreSetMaxReserved)
} WasmReservations;

// A linear memory. `size` is a whole number of pages, and the bytes past it up to `reserved` are address space that a
// growth commits, where the platform reserves it. Without a reservation, growth reallocates `data`.
typedef struct WasmMemory {
    WasmEntity entity;
    uint8_t* PR_NULLABLE data;
    uint64_t size;                  // in bytes
    uint64_t reserved;              // in bytes, or 0 without a reservation
    PrWasmLimits limits;
    WasmReservations* PR_NULLABLE reservations;  // the store's account of the reservation, which the memory holds

    // What the store's options tell of the memory's growth (PrWasmStoreOptions).
    PrWasmEntityGrownFn PR_NULLABLE grownFn;
    void* PR_NULLABLE grownContext;

    void* PR_NULLABLE slot;         // the embedder's word (prWasmMemorySlot)
} WasmMemory;

// A table. A funcref element is a WasmFunction pointer, and any other element a reference (wasmRefIsObject), which
// keeps its 64 bits where pointers are narrower, as a host value's does. Zero is null.
typedef struct WasmTable {
    WasmEntity entity;
    PrWasmRef* PR_NULLABLE elements;
    uint32_t size;
    uint32_t capacity;
    PrWasmTableType type;
    WasmTrace trace;                // how a collector traces its elements

    // What the store's options tell of the table's growth (PrWasmStoreOptions).
    PrWasmEntityGrownFn PR_NULLABLE grownFn;
    void* PR_NULLABLE grownContext;
} WasmTable;

// A global's value and type. A v128's upper half is `high`.
typedef struct WasmGlobal {
    WasmEntity entity;
    uint64_t value;
    uint64_t high;
    PrWasmGlobalType type;
    WasmTrace trace;                // how a collector traces its value
} WasmGlobal;

// A data segment's bytes, which are empty once it is dropped.
typedef struct WasmData {
    const uint8_t* PR_NULLABLE bytes;
    uint32_t size;
} WasmData;

// An element segment's references, which are empty once it is dropped.
typedef struct WasmElem {
    PrWasmRef* PR_NULLABLE refs;
    uint32_t count;
} WasmElem;

// How a handler's clause takes an exception (wasm-core-2/#syntax-catch): by its tag or any, with its arguments, its
// reference after them, or both, and the catches of a legacy try, which leave the reference below the arguments, where
// rethrow finds it.
enum {
    WasmCatchKind_Catch,
    WasmCatchKind_CatchRef,
    WasmCatchKind_CatchAll,
    WasmCatchKind_CatchAllRef,
    WasmCatchKind_LegacyCatch,
    WasmCatchKind_LegacyCatchAll,
};
typedef uint8_t WasmCatchKind;

// A clause of a handler: what it takes, the slot where the values go, and the instruction where it continues.
typedef struct WasmCatchClause {
    WasmCatchKind kind;
    uint32_t tag;                   // the module's tag, for a clause of one
    uint32_t slot;
    uint32_t target;                // in the module's code
} WasmCatchClause;

// The handler of a try_table or a legacy try: its clauses take the exceptions that the instructions from `start` to
// `end` throw, of the function whose code ends at `limit`. A legacy try's delegate gives them instead to the handlers
// of the blocks whose labels nest at most `delegate` deep.
typedef struct WasmCatchRange {
    uint32_t start;
    uint32_t end;
    uint32_t limit;
    uint32_t label;                 // how deep its block's label nests, the function's being 0
    uint32_t delegate;              // or kWasmNoDelegate
    uint32_t firstClause;
    uint32_t clauseCount;
} WasmCatchRange;

// The delegate of a handler without one.
#define kWasmNoDelegate 0xffffffffu

// The polls between the questions to a store's interrupt function (PrWasmStoreOptions::interruptFn).
#define kWasmPollInterval 10000u

// What an instance's code reaches by index. Each array is indexed as the module's index space of its kind.
struct WasmInstanceData {
    WasmEntity entity;
    WasmMemory* memory;             // memory 0, or an empty memory if the module has none
    WasmFunction* PR_NULLABLE* PR_NULLABLE functions;
    WasmTable* PR_NULLABLE* PR_NULLABLE tables;
    WasmGlobal* PR_NULLABLE* PR_NULLABLE globals;
    const WasmTypeDef* PR_NULLABLE* PR_NULLABLE types;
    WasmData* PR_NULLABLE datas;
    WasmElem* PR_NULLABLE elems;
    WasmTag* PR_NULLABLE* PR_NULLABLE tags;

    // The module's code and handlers, in the order that their blocks begin.
    const WasmOp* PR_NULLABLE code;
    const WasmCatchRange* PR_NULLABLE ranges;
    uint32_t rangeCount;
    const WasmCatchClause* PR_NULLABLE clauses;
};

// ---------------------------------------------------------------------------------------------------------------------
// Compiled code

// The calls that a store runs (below).
typedef struct WasmThread WasmThread;

// Runs the instruction at `ip`, in the frame whose slots start at `fp`, over the bytes of the current instance's memory
// 0. Returns the next instruction, or null once the call that the thread is running ends.
typedef const WasmOp* PR_NULLABLE (PR_PRESERVE_NONE* WasmHandler)(const WasmOp* ip, uint64_t* fp, WasmThread* thread,
    uint8_t* PR_NULLABLE memory);

// An instruction: its handler and four operands, which are slots of the frame, indices, or a branch's distance in
// instructions. A 64-bit immediate is `c` and `d`, low half first. An instruction that needs more operands is followed
// by instructions that only hold them.
struct WasmOp {
    WasmHandler handler;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
};

// The instructions. Each one's operands are listed where the interpreter defines it. A binary numeric instruction has
// an immediate form, its name with Imm, whose second operand is the instruction's 64-bit immediate, and an i32
// comparison has the forms of a branch on it, BrIf and BrUnless with its name, which take their operands as it does and
// a branch's distance in a. Loads and stores of floats are the integer loads and stores of their width, and a
// reinterpretation is no instruction.
#define WASM_OPS(X)                                                                                         \
    X(Exit) X(TailReturn) X(Resume) X(ResumeThrow) X(Poll) X(Unreachable) X(Br) X(BrCopy) X(BrUnless) X(BrIf)       \
    X(BrOnNull) X(BrOnNonNull) X(BrTable) X(Return) X(Call) X(CallIndirect) X(CallRef) X(ReturnCall)        \
    X(ReturnCallIndirect) X(ReturnCallRef) X(Throw) X(ThrowRef) X(Copy) X(Select) X(Const) X(GlobalGet)     \
    X(GlobalSet) X(Copy128) X(Select128) X(Const128) X(GlobalGet128) X(GlobalSet128) X(V128Load)            \
    X(V128Store) X(I32Load) X(I64Load) X(I32Load8S) X(I32Load8U) X(I32Load16S) X(I32Load16U) X(I64Load8S)   \
    X(I64Load8U) X(I64Load16S) X(I64Load16U) X(I64Load32S) X(I64Load32U) X(I32Store) X(I64Store)            \
    X(I32Store8) X(I32Store16) X(I64Store8) X(I64Store16) X(I64Store32) X(MemorySize) X(MemoryGrow)         \
    X(MemoryFill) X(MemoryCopy) X(MemoryInit) X(DataDrop) X(TableGet) X(TableSet) X(TableSize) X(TableGrow) \
    X(TableFill) X(TableCopy) X(TableInit) X(ElemDrop) X(RefIsNull) X(RefFunc) X(RefAsNonNull) X(RefEq)     \
    X(RefTest) X(RefCast) X(BrOnCast) X(BrOnCastFail) X(RefI31) X(I31GetS) X(I31GetU) X(StructNew)          \
    X(StructNewDefault) X(StructGet8S) X(StructGet8U) X(StructGet16S) X(StructGet16U) X(StructGet32)        \
    X(StructGet64) X(StructGet128) X(StructSet8) X(StructSet16) X(StructSet32) X(StructSet64)               \
    X(StructSet128) X(StructSetRef) X(ArrayNew) X(ArrayNewDefault) X(ArrayNewFixed) X(ArrayNewData)         \
    X(ArrayNewElem) X(ArrayGet8S) X(ArrayGet8U) X(ArrayGet16S) X(ArrayGet16U) X(ArrayGet32) X(ArrayGet64)   \
    X(ArrayGet128) X(ArraySet8) X(ArraySet16) X(ArraySet32) X(ArraySet64) X(ArraySet128) X(ArraySetRef)     \
    X(ArrayLen) X(ArrayFill) X(ArrayCopy) X(ArrayInitData) X(ArrayInitElem) X(I32Eqz) X(I32Eq) X(I32Ne)     \
    X(I32LtS) X(I32LtU) X(I32GtS) X(I32GtU) X(I32LeS) X(I32LeU) X(I32GeS) X(I32GeU) X(I64Eqz) X(I64Eq)      \
    X(I64Ne) X(I64LtS) X(I64LtU) X(I64GtS) X(I64GtU) X(I64LeS) X(I64LeU) X(I64GeS) X(I64GeU) X(F32Eq)       \
    X(F32Ne) X(F32Lt) X(F32Gt) X(F32Le) X(F32Ge) X(F64Eq) X(F64Ne) X(F64Lt) X(F64Gt) X(F64Le) X(F64Ge)      \
    X(I32Clz) X(I32Ctz) X(I32Popcnt) X(I32Add) X(I32Sub) X(I32Mul) X(I32DivS) X(I32DivU) X(I32RemS)         \
    X(I32RemU) X(I32And) X(I32Or) X(I32Xor) X(I32Shl) X(I32ShrS) X(I32ShrU) X(I32Rotl) X(I32Rotr) X(I64Clz) \
    X(I64Ctz) X(I64Popcnt) X(I64Add) X(I64Sub) X(I64Mul) X(I64DivS) X(I64DivU) X(I64RemS) X(I64RemU)        \
    X(I64And) X(I64Or) X(I64Xor) X(I64Shl) X(I64ShrS) X(I64ShrU) X(I64Rotl) X(I64Rotr) X(F32Abs) X(F32Neg)  \
    X(F32Ceil) X(F32Floor) X(F32Trunc) X(F32Nearest) X(F32Sqrt) X(F32Add) X(F32Sub) X(F32Mul) X(F32Div)     \
    X(F32Min) X(F32Max) X(F32Copysign) X(F64Abs) X(F64Neg) X(F64Ceil) X(F64Floor) X(F64Trunc) X(F64Nearest) \
    X(F64Sqrt) X(F64Add) X(F64Sub) X(F64Mul) X(F64Div) X(F64Min) X(F64Max) X(F64Copysign) X(I32WrapI64)     \
    X(I32TruncF32S) X(I32TruncF32U) X(I32TruncF64S) X(I32TruncF64U) X(I64ExtendI32S) X(I64ExtendI32U)       \
    X(I64TruncF32S) X(I64TruncF32U) X(I64TruncF64S) X(I64TruncF64U) X(F32ConvertI32S) X(F32ConvertI32U)     \
    X(F32ConvertI64S) X(F32ConvertI64U) X(F32DemoteF64) X(F64ConvertI32S) X(F64ConvertI32U)                 \
    X(F64ConvertI64S) X(F64ConvertI64U) X(F64PromoteF32) X(I32Extend8S) X(I32Extend16S) X(I64Extend8S)      \
    X(I64Extend16S) X(I64Extend32S) X(I32TruncSatF32S) X(I32TruncSatF32U) X(I32TruncSatF64S)                \
    X(I32TruncSatF64U) X(I64TruncSatF32S) X(I64TruncSatF32U) X(I64TruncSatF64S) X(I64TruncSatF64U)          \
    X(I32EqImm) X(I32NeImm) X(I32LtSImm) X(I32LtUImm) X(I32GtSImm) X(I32GtUImm) X(I32LeSImm) X(I32LeUImm)   \
    X(I32GeSImm) X(I32GeUImm) X(I64EqImm) X(I64NeImm) X(I64LtSImm) X(I64LtUImm) X(I64GtSImm) X(I64GtUImm)   \
    X(I64LeSImm) X(I64LeUImm) X(I64GeSImm) X(I64GeUImm) X(F32EqImm) X(F32NeImm) X(F32LtImm) X(F32GtImm)     \
    X(F32LeImm) X(F32GeImm) X(F64EqImm) X(F64NeImm) X(F64LtImm) X(F64GtImm) X(F64LeImm) X(F64GeImm)         \
    X(I32AddImm) X(I32SubImm) X(I32MulImm) X(I32AndImm) X(I32OrImm) X(I32XorImm) X(I32ShlImm) X(I32ShrSImm) \
    X(I32ShrUImm) X(I32RotlImm) X(I32RotrImm) X(I64AddImm) X(I64SubImm) X(I64MulImm) X(I64AndImm)           \
    X(I64OrImm) X(I64XorImm) X(I64ShlImm) X(I64ShrSImm) X(I64ShrUImm) X(I64RotlImm) X(I64RotrImm)           \
    X(F32AddImm) X(F32SubImm) X(F32MulImm) X(F32DivImm) X(F32MinImm) X(F32MaxImm) X(F32CopysignImm)         \
    X(F64AddImm) X(F64SubImm) X(F64MulImm) X(F64DivImm) X(F64MinImm) X(F64MaxImm) X(F64CopysignImm)         \
    X(BrIfI32Eq) X(BrIfI32EqImm) X(BrUnlessI32Eq) X(BrUnlessI32EqImm) X(BrIfI32Ne) X(BrIfI32NeImm)          \
    X(BrUnlessI32Ne) X(BrUnlessI32NeImm) X(BrIfI32LtS) X(BrIfI32LtSImm) X(BrUnlessI32LtS)                   \
    X(BrUnlessI32LtSImm) X(BrIfI32LtU) X(BrIfI32LtUImm) X(BrUnlessI32LtU) X(BrUnlessI32LtUImm)              \
    X(BrIfI32GtS) X(BrIfI32GtSImm) X(BrUnlessI32GtS) X(BrUnlessI32GtSImm) X(BrIfI32GtU) X(BrIfI32GtUImm)    \
    X(BrUnlessI32GtU) X(BrUnlessI32GtUImm) X(BrIfI32LeS) X(BrIfI32LeSImm) X(BrUnlessI32LeS)                 \
    X(BrUnlessI32LeSImm) X(BrIfI32LeU) X(BrIfI32LeUImm) X(BrUnlessI32LeU) X(BrUnlessI32LeUImm)              \
    X(BrIfI32GeS) X(BrIfI32GeSImm) X(BrUnlessI32GeS) X(BrUnlessI32GeSImm) X(BrIfI32GeU) X(BrIfI32GeUImm)    \
    X(BrUnlessI32GeU) X(BrUnlessI32GeUImm)                                                                  \
    WASM_SIMD_OPS(X)

// An instruction's index in WASM_OPS.
#define WASM_OP_ENUM(name) WasmOpcode_##name,
enum {
    WASM_OPS(WASM_OP_ENUM)
    WasmOpcode_Count,
};
#undef WASM_OP_ENUM
typedef uint16_t WasmOpcode;

// The handler of each instruction, by WasmOpcode.
extern const WasmHandler PR_NONNULL wasmHandlers[WasmOpcode_Count];

// The instruction that ends a call from outside the store.
extern const WasmOp wasmExitOp;

// The instruction that a host function's call in tail position returns to: it returns to the caller of the function
// that made the call, whose frame holds the host function's results. Its record has no safepoint.
extern const WasmOp wasmTailReturnOp;

// ---------------------------------------------------------------------------------------------------------------------
// Calls

// A call in progress: where its caller continues, and the caller's frame and instance. A call of a host function from a
// function has one too, so that a collection finds the caller's frame. A call from outside the store has a null frame.
typedef struct WasmFrame {
    const WasmOp* returnIp;
    uint64_t* PR_NULLABLE fp;
    WasmInstanceData* PR_NULLABLE instance;
} WasmFrame;

// A call from outside that a host function suspended (prWasmFunctionCallSuspendable): the slots and the records of its
// frames, from its entry's record to the host function's call's, whose frame pointers point into `slots`. The host
// function's results go to `values` when the call resumes. A host function that was the call itself has no frames.
typedef struct WasmSuspension {
    struct WasmSuspension* PR_NULLABLE previous; // the thread's other suspensions, which its store frees at the end
    struct WasmSuspension* PR_NULLABLE next;
    WasmFunction* function;                      // the function that the call from outside called
    uint64_t* PR_NULLABLE slots;
    uint64_t* PR_NULLABLE values;
    WasmFrame* PR_NULLABLE frames;
    uint32_t slotCount;
    uint32_t frameCount;
    uint32_t resultSlots;                        // the host function's results' slots
} WasmSuspension;

// The calls that a store runs: a stack of slots that frames take in turn, and the frames' records.
struct WasmThread {
    WasmInstanceData* PR_NULLABLE instance; // the instance of the running function
    uint64_t memorySize;                    // the size of its memory 0, in bytes

    uint64_t* stack;
    uint64_t* stackEnd;
    uint64_t* top;                          // where the frame of a call from outside starts

    WasmFrame* frames;
    uint32_t frameCount;
    uint32_t frameMax;

    PrWasmTrap trap;                        // why the last call trapped, or None
    uint64_t exception;                     // the exception that is unwinding or that ended a call, or 0

    // Suspension: whether the innermost call from outside may suspend, whether a host function asks to suspend it, and
    // the host function's values and results' slots once it does. A call that suspends ends with PrWasmTrap_Suspended,
    // and `suspended` is its suspension, which joins the list from `suspensions`.
    bool suspendable;
    bool suspending;
    uint64_t* PR_NULLABLE suspendValues;
    uint32_t suspendResults;
    WasmSuspension* PR_NULLABLE suspended;
    WasmSuspension* PR_NULLABLE suspensions;

    // The objects that calls allocate: in the embedder's heap if it gives allocateFn (PrWasmStoreOptions), or else in
    // chunks whose bytes from `heapAt` to `heapEnd` are free, which the store frees.
    PrWasmAllocateFn PR_NULLABLE allocateFn;
    PrWasmWrittenFn PR_NULLABLE writtenFn;
    PrWasmEntityWrittenFn PR_NULLABLE entityWrittenFn;
    PrWasmInterruptFn PR_NULLABLE interruptFn;
    uint32_t pollCountdown;                 // the polls until the next asks interruptFn (kWasmPollInterval)
    void* PR_NULLABLE heapContext;
    uint8_t* PR_NULLABLE heapAt;
    uint8_t* PR_NULLABLE heapEnd;
    void* PR_NULLABLE heapChunks;           // the last chunk, whose first word is the one before it

    // The innermost call's frame and instruction while it allocates, which the embedder's collector reads through
    // prWasmStoreTrace; the frames outside it are in `frames`. Null at any other time.
    uint64_t* PR_NULLABLE safepointFp;
    const WasmOp* PR_NULLABLE safepointIp;

    // The operands of a constant expression that instantiation evaluates, which a collection reaches: `count` values,
    // each traced as `traced` says.
    const uint64_t* PR_NULLABLE evalValues;
    const WasmTrace* PR_NULLABLE evalTraced;
    uint32_t evalCount;

    // The frame and the memory between instructions, when a loop calls the handlers.
    uint64_t* PR_NULLABLE fp;
    uint8_t* PR_NULLABLE memory;
};

// The entity write barrier, after a reference is stored into `entity`, a table or a global.
static inline void wasmEntityWritten(const WasmThread* thread, WasmEntity* entity) {
    if (thread->entityWrittenFn != NULL)
        thread->entityWrittenFn(thread->heapContext, (PrWasmEntity*)(void*)entity);
}

// Calls `function` on `thread`. `values` holds the arguments and receives the results. A call that is `suspendable`
// ends with PrWasmTrap_Suspended if a host function suspends it.
PrWasmTrap wasmExecute(WasmThread* thread, WasmFunction* function, uint64_t* PR_NULLABLE values, bool suspendable);

// Resumes a suspended call on top of the calls in progress: the host function that suspended it returns `results`, or
// throws `exception` if it is not 0. The suspension is consumed, and the call ends as wasmExecute's does.
PrWasmTrap wasmResume(WasmThread* thread, WasmSuspension* suspension, const uint64_t* PR_NULLABLE results,
    uint64_t exception, uint64_t* PR_NULLABLE values);

// Frees a suspension that will not resume.
void wasmSuspensionFree(WasmThread* thread, WasmSuspension* suspension);

// Grows `memory` by `pages`, and returns its earlier size in pages, or -1 if it would pass its maximum.
int64_t wasmMemoryGrow(WasmMemory* memory, uint64_t pages);

// Grows `table` by `count` elements of `initial`, and returns its earlier size, or -1 if it would pass its maximum.
int64_t wasmTableGrow(WasmTable* table, uint32_t count, PrWasmRef initial);

// The slots of a field's value: two for a v128's, and one for any other.
static inline uint32_t wasmFieldSlots(uint32_t size) {
    return size == 16 ? 2 : 1;
}

// The target of a cast, which ref.test, ref.cast and br_on_cast name in a 64-bit immediate: a concrete type's
// WasmTypeDef, or an abstract heap type's code shifted left by three, either with 1 added if it is nullable.
static inline uint64_t wasmCastTarget(PrWasmHeapType heap, const WasmTypeDef* PR_NULLABLE concrete, bool nullable) {
    uint64_t target = concrete != NULL ? (uint64_t)(uintptr_t)concrete : (uint64_t)heap << 3;
    return target | (nullable ? 1 : 0);
}

// Returns true if `ref` is of the cast target `target`.
static inline bool wasmRefCastMatches(uint64_t ref, uint64_t target) {
    if (ref == 0)
        return (target & 1) != 0;
    uint64_t heap = target & ~(uint64_t)7;
    if (heap < (uint64_t)kPrWasmHeapTypeConcrete << 3)
        return wasmRefMatchesHeap(ref, (PrWasmHeapType)(heap >> 3), NULL);
    return wasmRefMatchesHeap(ref, kPrWasmHeapTypeConcrete, (const WasmTypeDef*)(uintptr_t)heap);
}

// Allocates a zeroed object of `type` of `size` bytes, header included, on `thread`, or returns null if `size` is past
// what an object may have. The embedder's allocateFn may collect, so whatever calls it has published what it holds: a
// call's frame as the thread's safepoint, and a constant expression's operands as its evaluation's.
WasmObject* PR_NULLABLE wasmObjectAllocate(WasmThread* thread, const WasmTypeDef* type, uint64_t size);

// Allocates an array of `type` of `length` zeroed elements, or returns null if it would be too large.
WasmArray* PR_NULLABLE wasmArrayAllocate(WasmThread* thread, const WasmTypeDef* type, uint32_t length);

// Frees every object that calls on `thread` allocated.
void wasmThreadFreeObjects(WasmThread* thread);

// Reads a field of `size` bytes as a slot's value, and writes a slot's value to one: a packed field's value is
// zero-extended, which get_s sign-extends. A field of 16 bytes, a v128's, is read and written as its two slots
// (wasmFieldReadSlots).
static inline uint64_t wasmFieldRead(const uint8_t* at, uint32_t size) {
    switch (size) {
        case 1:
            return *at;
        case 2: {
            uint16_t value;
            prMemCopy(&value, at, sizeof(value));
            return value;
        }
        case 4: {
            uint32_t value;
            prMemCopy(&value, at, sizeof(value));
            return value;
        }
        default: {
            uint64_t value;
            prMemCopy(&value, at, sizeof(value));
            return value;
        }
    }
}
static inline void wasmFieldWrite(uint8_t* at, uint32_t size, uint64_t value) {
    switch (size) {
        case 1:
            *at = (uint8_t)value;
            break;
        case 2: {
            uint16_t narrow = (uint16_t)value;
            prMemCopy(at, &narrow, sizeof(narrow));
            break;
        }
        case 4: {
            uint32_t narrow = (uint32_t)value;
            prMemCopy(at, &narrow, sizeof(narrow));
            break;
        }
        default:
            prMemCopy(at, &value, sizeof(value));
            break;
    }
}

// Reads a field into the slots at `slots`, and writes a field from them, by its size, and returns the slots: two for a
// v128's, and one for any other.
static inline uint32_t wasmFieldReadSlots(const uint8_t* at, uint32_t size, uint64_t* slots) {
    switch (size) {
        case 1:
            slots[0] = *at;
            return 1;
        case 2: {
            uint16_t value;
            prMemCopy(&value, at, sizeof(value));
            slots[0] = value;
            return 1;
        }
        case 4: {
            uint32_t value;
            prMemCopy(&value, at, sizeof(value));
            slots[0] = value;
            return 1;
        }
        case 8:
            prMemCopy(slots, at, 8);
            return 1;
        default:
            prMemCopy(slots, at, 16);
            return 2;
    }
}
static inline uint32_t wasmFieldWriteSlots(uint8_t* at, uint32_t size, const uint64_t* slots) {
    switch (size) {
        case 1:
            *at = (uint8_t)slots[0];
            return 1;
        case 2: {
            uint16_t value = (uint16_t)slots[0];
            prMemCopy(at, &value, sizeof(value));
            return 1;
        }
        case 4: {
            uint32_t value = (uint32_t)slots[0];
            prMemCopy(at, &value, sizeof(value));
            return 1;
        }
        case 8:
            prMemCopy(at, slots, 8);
            return 1;
        default:
            prMemCopy(at, slots, 16);
            return 2;
    }
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

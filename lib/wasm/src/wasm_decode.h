// Modules: what decoding a binary module yields, which instantiation reads, and the reader of the binary format that
// the decoder and the compiler share.

#pragma once

#include "pr/atomic.h"
#include "pr/raw_array.h"
#include "pr/wasm.h"

#include "wasm/src/wasm_exec.h"
#include "wasm/src/wasm_types.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An index that names nothing, such as the start function of a module that has none.
constexpr uint32_t kWasmNone = 0xffffffffu;

// An operation of a constant expression, by the binary format's opcode: a constant, ref.null, ref.func, global.get, an
// extended constant's integer add, sub or mul, or an instruction of the 0xfb prefix that allocates or converts.
struct WasmConstOp {
    uint8_t opcode;
    WasmTrace traced;           // how a collector traces its result (wasmValueTypeTrace)
    uint32_t index;             // the function of ref.func, the global of global.get, or the type of an allocation
    uint64_t value;             // the bits of a constant, or a 0xfb instruction's code and then array.new_fixed's count
    uint64_t high;              // the upper half of a v128 constant
};

// The constant expression ops' places in `value` for an instruction of the 0xfb prefix.
inline uint64_t wasmConstGcValue(uint32_t code, uint32_t count) {
    return uint64_t(code) | uint64_t(count) << 32;
}

// A constant expression: a range of the module's constant operations.
struct WasmConstExpr {
    uint32_t first;
    uint32_t count;
    uint32_t height;            // the most operands that it holds at once, which its evaluation makes room for
};

// How a segment is used.
enum {
    WasmSegmentMode_Active,         // copied into its table or memory at instantiation, then dropped
    WasmSegmentMode_Passive,        // copied by table.init or memory.init
    WasmSegmentMode_Declarative,    // only declares the functions that ref.func may name
};
typedef uint8_t WasmSegmentMode;

// A global that the module imports or defines, with its initial value if it defines it.
struct WasmGlobalRecord {
    PrWasmGlobalType type;
    WasmConstExpr init;         // empty for an import
};

// A table that the module imports or defines.
struct WasmTableRecord {
    PrWasmTableType type;
    WasmConstExpr init;         // the initial elements, or empty for null
};

// An export: its name, and the index of what it exports in its kind's index space.
struct WasmExportRecord {
    PrStringView name;
    PrWasmExternKind kind;
    uint32_t index;
};

// An element segment, whose references are constant expressions of the module's elemItems.
struct WasmElemRecord {
    WasmSegmentMode mode;
    PrWasmValueType type;
    uint32_t table;
    WasmConstExpr offset;
    uint32_t first;
    uint32_t count;
};

// A data segment, whose bytes are a range of the module's copy of its binary.
struct WasmDataRecord {
    WasmSegmentMode mode;
    uint32_t memory;
    WasmConstExpr offset;
    uint32_t start;
    uint32_t size;
};

// A function that the module defines: where its code starts in the module's code, and its frame (WasmFunction).
struct WasmCodeRecord {
    uint32_t start;
    uint32_t paramSlots;
    uint32_t localSlots;
    uint32_t frameSlots;
    uint32_t localRefs;         // the first of its locals that hold traced references, in the module's safepointSlots
    uint32_t localRefCount;
};

// A slot of a safepoint (WasmModule::safepointSlots) that holds a function reference, whose collector traces its
// entity, is flagged with this bit; the others hold references of the any, the extern or the exn hierarchy.
constexpr uint32_t kWasmFuncSlot = 0x80000000u;

// An instruction where a collection may find a call's frame, which calls or allocates: the slots past its function's
// locals that hold traced references there, those of its operands that the instruction does not hand to a callee.
struct WasmSafepoint {
    uint32_t op;                // in the module's code
    uint32_t code;              // the function's code record
    uint32_t first;             // in the module's safepointSlots
    uint32_t count;
};

// A decoded, validated and compiled module. Each index space lists its imports first. Its value types name its engine's
// canonical types.
struct WasmModule {
    mutable Atomic<uint32_t> references; // changed by the retains and releases of a const module
    WasmEngine* engine;                  // which the module holds a reference to
    uint8_t* PR_NULLABLE bytes;          // the copy of the binary, which names and segments view
    size_t size;

    RawArray<uint32_t> types;               // the canonical index of each type
    RawArray<PrWasmImport> imports;
    RawArray<uint32_t> functions;           // the type of each function
    RawArray<WasmTableRecord> tables;
    RawArray<PrWasmLimits> memories;
    RawArray<WasmGlobalRecord> globals;
    RawArray<uint32_t> tags;                // the type of each tag
    uint32_t importedFunctions;
    uint32_t importedTables;
    uint32_t importedMemories;
    uint32_t importedGlobals;
    uint32_t importedTags;
    RawArray<WasmExportRecord> exports;
    uint32_t start;                         // kWasmNone without a start function
    RawArray<WasmElemRecord> elems;
    RawArray<WasmConstExpr> elemItems;
    RawArray<WasmDataRecord> datas;
    RawArray<WasmCodeRecord> codes;         // by defined function, after the imported ones
    RawArray<WasmOp> code;
    RawArray<WasmSafepoint> safepoints;     // by op, ascending
    RawArray<uint32_t> safepointSlots;
    RawArray<WasmCatchRange> catchRanges;   // in the order that their blocks begin
    RawArray<WasmCatchClause> catchClauses;
    RawArray<WasmConstOp> constOps;
    RawArray<PrWasmCustomSection> customSections;
};

// ---------------------------------------------------------------------------------------------------------------------
// Reading

// A cursor over a range of the binary. The first failure stops it: every later read returns zero, and the failure's
// message and status are kept.
struct WasmReader {
    const uint8_t* data;
    size_t at;
    size_t end;
    const char* PR_NULLABLE error;
    PrStatus status;
    size_t errorAt;

    bool failed() const { return error != nullptr; }
    bool atEnd() const { return at >= end; }

    // Stops the reader with `message`, and returns false.
    bool fail(const char* message, PrStatus failure = PrStatus_InvalidData);

    uint8_t byte();
    uint32_t varU32();
    int32_t varS32();
    int64_t varS33();
    int64_t varS64();
    uint32_t fixedU32();
    uint64_t fixedU64();

    // Reads a name and checks that it is UTF-8.
    PrStringView name();

    // Reads `size` bytes and returns where they start, or null if there are fewer.
    const uint8_t* PR_NULLABLE bytes(size_t size);

    // Reads an integer of `bits`, which is below 64 for a signed one, in LEB128.
    uint64_t leb(uint32_t bits, bool isSigned);
};

// Reads a value type or a heap type of `module`, whose types it may name, failing on a code that is none.
PrWasmValueType wasmReadValueType(WasmReader* reader, const WasmModule* module);
PrWasmHeapType wasmReadHeapType(WasmReader* reader, const WasmModule* module);

// ---------------------------------------------------------------------------------------------------------------------
// Modules

// Decodes and validates `bytes` into `module`, which is zeroed but for its engine, and compiles its functions. Returns
// InvalidData with a message in `error` if the module is malformed or invalid, and NotSupported if it uses a feature
// that the engine does not implement.
PrStatus wasmModuleDecode(WasmModule* module, PrByteView bytes, PrRawString* PR_NULLABLE error);

// Frees what `module` holds.
void wasmModuleReset(WasmModule* module);

// The canonical type of the module's type `index`.
inline const WasmTypeDef* wasmModuleType(const WasmModule* module, uint32_t index) {
    return wasmTypeDef(module->engine, module->types.data[index]);
}

// The type of the module's function `function`.
const PrWasmFuncType* wasmModuleFunctionType(const WasmModule* module, uint32_t function);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

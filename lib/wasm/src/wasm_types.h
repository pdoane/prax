// Types: the canonical types that every module's types are, which the process shares, and how they match.
//
// A module declares its types in recursive groups. Two groups are the same if their types are the same structurally,
// each type of a group naming the others by their places in it (wasm-core-2/#rolling-and-unrolling), and a type's
// identity is its group's and its place. Every group is canonicalized as a module declares it, into its engine's
// registry, so that the same type of two modules of an engine is one canonical type with one index, which a value type
// names (PrWasmHeapType). Canonical types live as long as their engine.
//
// wasm-core-2 - https://webassembly.github.io/spec/core/

#pragma once

#include "pr/atomic.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/wasm.h"

#include "wasm/src/wasm_exec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most supertypes that a type may have above it (wasm-core-2/#subtyping).
constexpr uint32_t kWasmMaxSubtypeDepth = 63;

// The engine's limits on a module (wasm-js-api-2/#limits), past which a module does not compile: the JS API's, which
// the engine keeps for every embedder.
constexpr uint64_t kWasmMaxModuleBytes = uint64_t(1) << 30;
constexpr uint32_t kWasmMaxTypes = 1000000;
constexpr uint32_t kWasmMaxRecGroups = 1000000;
constexpr uint32_t kWasmMaxFunctions = 1000000;
constexpr uint32_t kWasmMaxImports = 1000000;
constexpr uint32_t kWasmMaxExports = 1000000;
constexpr uint32_t kWasmMaxGlobals = 1000000;
constexpr uint32_t kWasmMaxTags = 1000000;
constexpr uint32_t kWasmMaxDataSegments = 100000;
constexpr uint32_t kWasmMaxTables = 100000;
constexpr uint32_t kWasmMaxSegmentElements = 10000000;
constexpr uint32_t kWasmMaxParams = 1000;
constexpr uint32_t kWasmMaxResults = 1000;
constexpr uint32_t kWasmMaxBodyBytes = 7654321;
constexpr uint32_t kWasmMaxLocals = 50000;
constexpr uint32_t kWasmMaxStructFields = 10000;
constexpr uint32_t kWasmMaxFixedOperands = 10000;

// The heap type that names the type at `index` of the recursive group being declared, before the group is canonical,
// which kWasmRecHeapType marks.
constexpr PrWasmHeapType kWasmRecHeapType = 0x800000;

// The most canonical types: the concrete heap types below kWasmRecHeapType.
constexpr uint32_t kWasmMaxCanonicalTypes = kWasmRecHeapType - kPrWasmHeapTypeConcrete;

// A type of a recursive group as a module declares it. A value type that names a type of the same group names it by
// kWasmRecHeapType plus its place in the group, and any other concrete type canonically.
struct WasmTypeDecl {
    WasmTypeKind kind;
    bool isFinal;
    PrWasmHeapType supertype;         // a concrete heap type, or 0 for none
    RawArray<PrWasmValueType> values; // a function's parameters and then its results
    uint32_t paramCount;
    RawArray<WasmFieldType> fields;
};

// The canonical types live in chunks that never move, so that a type is read by its index without a lock.
constexpr uint32_t kWasmTypeChunkBits = 10;
constexpr uint32_t kWasmTypeChunks = (kWasmMaxCanonicalTypes >> kWasmTypeChunkBits) + 1;

// A canonical group: its key's place in the engine's keys, and its types' canonical indices.
struct WasmTypeGroup {
    uint64_t hash;
    uint32_t keyStart;
    uint32_t keySize;
    uint32_t first;
};

// What the modules and stores of an engine share: its canonical types, and its groups by the hash of their keys. A
// group's key spells its types: each type's kind, finality, supertype, values and fields, with the types of the group
// named by their places in it. The lock guards everything but the defined types themselves, which never change.
struct WasmEngine {
    mutable Atomic<uint32_t> references;
    PrMutex mutex;
    WasmTypeDef* PR_NULLABLE chunks[kWasmTypeChunks];
    uint32_t typeCount;
    RawArray<uint32_t> keys;
    RawArray<WasmTypeGroup> groups;
    RawArray<uint32_t> buckets;     // indices into groups, open-addressed by hash, or kWasmNone
};

// Initializes an engine, and frees what it holds.
void wasmEngineInit(WasmEngine* engine);
void wasmEngineReset(WasmEngine* engine);

// Canonicalizes a recursive group of `count` types in the engine, and writes each type's canonical index to `out`.
// Returns false if the engine has no room for them. Thread-safe.
bool wasmTypesCanonicalize(WasmEngine* engine, const WasmTypeDecl* decls, uint32_t count, uint32_t* out);

// The engine's canonical type at `index`. Thread-safe.
const WasmTypeDef* wasmTypeDef(const WasmEngine* engine, uint32_t index);

// The canonical type of a concrete heap type.
inline const WasmTypeDef* wasmHeapTypeDef(const WasmEngine* engine, PrWasmHeapType heap) {
    return wasmTypeDef(engine, heap - kPrWasmHeapTypeConcrete);
}

// The concrete heap type of a canonical type.
inline PrWasmHeapType wasmHeapTypeOf(uint32_t index) {
    return kPrWasmHeapTypeConcrete + index;
}

// The definition of a function type.
inline const WasmTypeDef* wasmFuncTypeDef(const PrWasmFuncType* type) {
    return reinterpret_cast<const WasmTypeDef*>(type);
}

// A type's canonical index, and its head, which subtyping reads (wasmTypeIsSubtype).
inline uint32_t wasmTypeIndex(const WasmTypeDef* type) {
    return type->function.head.index;
}
inline const WasmTypeHead* wasmTypeHead(const WasmTypeDef* type) {
    return &type->function.head;
}

// Returns true if heap type `a` matches `b`, and value type `a` matches `b` (wasm-core-2/#matching), of the engine's
// types.
bool wasmHeapTypeMatches(const WasmEngine* engine, PrWasmHeapType a, PrWasmHeapType b);
bool wasmValueTypeMatches(const WasmEngine* engine, PrWasmValueType a, PrWasmValueType b);

// The top and the bottom of a heap type's hierarchy: any and none, extern and noextern, func and nofunc, or exn and
// noexn.
PrWasmHeapType wasmHeapTypeTop(const WasmEngine* engine, PrWasmHeapType heap);
PrWasmHeapType wasmHeapTypeBottom(const WasmEngine* engine, PrWasmHeapType heap);

// Returns true if a value type is a reference of the any, the extern or the exn hierarchy, which a collector traces.
WasmTrace wasmValueTypeTrace(const WasmEngine* engine, PrWasmValueType type);

// Returns true if a value type has a default value, which a local or a table of it starts with: a number, or a nullable
// reference.
inline bool wasmValueTypeIsDefaultable(PrWasmValueType type) {
    return !prWasmValueTypeIsReference(type) || prWasmRefTypeIsNullable(type);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

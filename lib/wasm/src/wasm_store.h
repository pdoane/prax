// Stores: the objects that a store owns, and the handles of the public API.

#pragma once

#include "pr/raw_array.h"
#include "pr/wasm.h"

#include "wasm/src/wasm_decode.h"
#include "wasm/src/wasm_exec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The objects of a store, which it frees together, unless the embedder's collector frees its entities
// (PrWasmStoreOptions::entityCreatedFn), which the store then keeps no list of.
struct WasmStore {
    WasmEngine* engine;                     // which the store holds a reference to
    WasmReservations* reservations;
    WasmThread thread;
    PrWasmStoreOptions options;
    RawArray<WasmFunction*> hostFunctions;
    RawArray<WasmMemory*> memories;
    RawArray<WasmTable*> tables;
    RawArray<WasmGlobal*> globals;
    RawArray<WasmTag*> tags;
    RawArray<WasmInstanceData*> instances;
    WasmMemory emptyMemory;                 // the memory 0 of an instance without one
};

// What an instance owns beyond the arrays that its code reaches.
struct WasmInstance : WasmInstanceData {
    const PrWasmModule* module;
    WasmFunction* PR_NULLABLE defined;      // the module's own functions
    PrWasmRef* PR_NULLABLE elemRefs;        // the references of every element segment, which `elems` view
};

} // namespace pr_impl

// C opaque types
struct PrWasmEngine : pr_impl::WasmEngine {};
struct PrWasmModule : pr_impl::WasmModule {};
struct PrWasmStore : pr_impl::WasmStore {};
struct PrWasmFunction : WasmFunction {};
struct PrWasmObject : WasmObject {};
struct PrWasmTag : WasmTag {};
struct PrWasmMemory : WasmMemory {};
struct PrWasmTable : WasmTable {};
struct PrWasmGlobal : WasmGlobal {};
struct PrWasmInstance : pr_impl::WasmInstance {};
struct PrWasmEntity : WasmEntity {};

PR_ASSUME_NONNULL_END

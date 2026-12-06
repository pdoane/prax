// WebAssembly's JavaScript interface in lib/js: the WebAssembly namespace, its classes and its errors.
//
// wasm-js-api-2 - https://webassembly.github.io/spec/js-api/
// wasm-web-api-2 - https://webassembly.github.io/spec/web-api/

#pragma once

#include "pr/js.h"
#include "pr/wasm.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines the WebAssembly namespace in the realm. The realms of a heap share one store, the agent's, which lives as
// long as the heap.
void prWasmJsBind(PrJsRealm* realm);

// The store of the heap's agent, which its realms' modules are instantiated in, so that the host can set its limits.
PrWasmStore* prWasmJsStore(PrJsHeap* heap);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

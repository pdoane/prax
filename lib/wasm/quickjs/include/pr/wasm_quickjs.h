// JavaScript binding of WebAssembly: the WebAssembly namespace, its classes and its errors.
//
// wasm-js-api-2 - https://webassembly.github.io/spec/js-api/
// wasm-web-api-2 - https://webassembly.github.io/spec/web-api/

#pragma once

#include "pr/wasm.h"

#include "quickjs.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines the WebAssembly namespace on the global object of `ctx`. Each runtime has one store, which every realm of the
// runtime shares, and which lives as long as the runtime.
void prJsWasmBind(JSContext* ctx);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

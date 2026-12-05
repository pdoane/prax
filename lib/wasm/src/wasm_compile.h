// Function bodies: validated and compiled into the instructions of the interpreter.

#pragma once

#include "pr/raw_array.h"

#include "wasm/src/wasm_decode.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Decodes and validates the body of the module's function `function`, which `reader` holds, and compiles it into the
// module's code. `refs` holds a byte for each function that is 1 if ref.func may name it, and `dataCount` the count of
// data segments if the module has a data count section (`hasDataCount`).
bool wasmCompileFunction(WasmModule* module, uint32_t function, WasmReader* reader, const RawArray<uint8_t>& refs,
    bool hasDataCount, uint32_t dataCount);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

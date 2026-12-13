// The Windows backend of the standard streams, through their handles. It is the default binding of the standard streams
// on Windows.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/stdio.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes all of `bytes` to the handle of the output or error stream.
bool prCoreWindowsStdioStreamWrite(PrStdioStream stream, PrByteView bytes);

// Reads up to `capacity` bytes of the input stream's handle.
size_t prCoreWindowsStdioStreamRead(PrStdioStream stream, void* out, size_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

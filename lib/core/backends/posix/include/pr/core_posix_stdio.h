// The POSIX backend of the standard streams, through their descriptors. It serves the Unix-like targets, and it is the
// default binding of the standard streams on them.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/stdio.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes all of `bytes` to the descriptor of the output or error stream, retrying when a signal interrupts it.
bool prCorePosixStdioStreamWrite(PrStdioStream stream, PrByteView bytes);

// Reads up to `capacity` bytes of the input stream's descriptor, retrying when a signal interrupts it.
size_t prCorePosixStdioStreamRead(PrStdioStream stream, void* out, size_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

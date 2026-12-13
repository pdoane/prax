// The process's standard streams, through the platform.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The process's standard streams.
enum {
    PrStdioStream_Input,
    PrStdioStream_Output,
    PrStdioStream_Error,
};
typedef uint8_t PrStdioStream;

// Writes all of `bytes` to the output or error stream, as they are, with no translation of line endings and no
// buffering. Returns false if the stream cannot be written, as when it is closed.
bool prStdioStreamWrite(PrStdioStream stream, PrByteView bytes);

// Reads up to `capacity` bytes of the input stream into `out`, waiting until some are available, and returns how many
// it read. Returns zero at the end of the stream, and if it cannot be read.
size_t prStdioStreamRead(PrStdioStream stream, void* out, size_t capacity);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

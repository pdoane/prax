// The standard streams through the platform.

#include "pr/stdio.h"

#include "pr/assert.h"

#include "core/src/config.h"

#if !defined(PR_PLATFORM_STDIO_STREAM_WRITE)
#error "a target without a default for the group binds PR_PLATFORM_STDIO_STREAM_WRITE"
#endif

bool prStdioStreamWrite(PrStdioStream stream, PrByteView bytes) {
    PR_ASSERT(stream == PrStdioStream_Output || stream == PrStdioStream_Error);
    return PR_PLATFORM_STDIO_STREAM_WRITE(stream, bytes);
}

size_t prStdioStreamRead(PrStdioStream stream, void* out, size_t capacity) {
    PR_ASSERT(stream == PrStdioStream_Input);
    return PR_PLATFORM_STDIO_STREAM_READ(stream, out, capacity);
}

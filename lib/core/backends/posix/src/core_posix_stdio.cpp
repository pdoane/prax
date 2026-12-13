// The POSIX backend of the standard streams.

#include "pr/core_posix_stdio.h"

#include <errno.h>
#include <unistd.h>

bool prCorePosixStdioStreamWrite(PrStdioStream stream, PrByteView bytes) {
    int descriptor = stream == PrStdioStream_Error ? STDERR_FILENO : STDOUT_FILENO;
    size_t written = 0;
    while (written < bytes.size) {
        ssize_t wrote = write(descriptor, bytes.data + written, bytes.size - written);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            return false;
        written += size_t(wrote);
    }
    return true;
}

size_t prCorePosixStdioStreamRead(PrStdioStream, void* out, size_t capacity) {
    for (;;) {
        ssize_t got = read(STDIN_FILENO, out, capacity);
        if (got < 0 && errno == EINTR)
            continue;
        return got > 0 ? size_t(got) : 0;
    }
}

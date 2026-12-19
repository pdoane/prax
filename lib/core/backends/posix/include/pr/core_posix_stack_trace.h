// The POSIX backend of stack traces. It names each frame through the C library's backtraces, where it has them, and it
// is the default binding of stack traces on the Unix-like targets.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes the stack of the calling thread to the standard error, one frame a line, without the `skip` innermost frames
// of its caller's. It allocates nothing, so a signal handler may call it.
void prCorePosixStackTraceWrite(uint32_t skip);

// Writes the stack of each of the process's other threads to the standard error. On Apple's targets, each thread is
// suspended while its frame pointers are walked, which takes no lock and allocates nothing, and resumed before its
// frames are named. Other targets have no way to read another thread's stack, and say so.
void prCorePosixStackTraceWriteThreads(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// The Windows backend of stack traces. It names each frame through DbgHelp, from the program's symbols, and it is the
// default binding of stack traces there.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes the stack of the calling thread to the standard error, without the `skip` innermost frames of its caller's. A
// thread that fails within DbgHelp, such as by a crash there, writes its frames without their names rather than wait on
// itself.
void prCoreWindowsStackTraceWrite(uint32_t skip);

// Writes the stack of each of the process's other threads to the standard error. Each thread is suspended while its
// stack is unwound, by the unwind data of its functions, which takes no lock that the thread may hold, and resumed
// before its frames are named.
void prCoreWindowsStackTraceWriteThreads(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

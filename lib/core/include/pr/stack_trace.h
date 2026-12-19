// Stack traces: the functions that threads are in, written to the standard error through the platform, for a report of
// a process that failed, crashed or stopped making progress. A frame is named by its function and source line where the
// platform finds the program's symbols, and by its module and offset where not. A platform that cannot read a stack
// writes a line that says so.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes the stack of the calling thread, from its caller outward.
void prStackTraceWrite(void);

// Writes the stack of each of the process's other threads, each after a line that names the thread. Each thread stops
// while its stack is read, and goes on afterward, so that a report of a run that hangs shows where each thread waits or
// spins, as a watchdog's does before it ends the run. It is not for a signal handler: it allocates, and takes the locks
// of the platform's symbols.
void prStackTraceWriteThreads(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// Stack traces through the platform.

#include "pr/stack_trace.h"

#include "core/src/config.h"

#if !defined(PR_PLATFORM_STACK_TRACE_WRITE)
#error "a target without a default for the group binds PR_PLATFORM_STACK_TRACE_WRITE"
#endif

// Kept out of line, so that the frame that it skips is its own.
PR_NOINLINE void prStackTraceWrite(void) {
    PR_PLATFORM_STACK_TRACE_WRITE(1);
}

void prStackTraceWriteThreads(void) {
    PR_PLATFORM_STACK_TRACE_WRITE_THREADS();
}

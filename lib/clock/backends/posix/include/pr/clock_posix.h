// The system's clock on the Unix-like systems and the web, through clock_gettime.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the system's clock. Its monotonic time is CLOCK_BOOTTIME on Linux, which advances while the system is
// suspended, and CLOCK_MONOTONIC elsewhere. Its system time is CLOCK_REALTIME.
PrClock* prClockPosixCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

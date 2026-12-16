// The system's clock on Apple's platforms, through Mach's time base.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the system's clock. Its monotonic time is mach_continuous_time, which advances while the system sleeps, and
// its system time is CLOCK_REALTIME.
PrClock* prClockAppleCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

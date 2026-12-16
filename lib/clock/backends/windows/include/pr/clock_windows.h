// The system's clock on Windows.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the system's clock. Its monotonic time is the performance counter, which counts from boot, including the time
// that the system is in standby, hibernates or is in connected standby. Its system time is the precise system time
// (GetSystemTimePreciseAsFileTime).
PrClock* prClockWindowsCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

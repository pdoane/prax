// The Apple backend of the performance counter, which it reads from Mach's time base. It serves Apple's targets, and it
// is the default binding of the counter on them.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Implement the performance counter's reading and the conversion of a difference of its ticks: mach_absolute_time at
// the rate of mach_timebase_info.
uint64_t prCoreApplePerfNow(void);
double prCoreApplePerfMilliseconds(uint64_t ticks);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

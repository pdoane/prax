// The Windows backend of the performance counter. It serves Windows, and it is the default binding of the counter
// there.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Implement the performance counter's reading and the conversion of a difference of its ticks: QueryPerformanceCounter
// at the rate of QueryPerformanceFrequency.
uint64_t prCoreWindowsPerfNow(void);
double prCoreWindowsPerfMilliseconds(uint64_t ticks);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

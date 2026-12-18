// The POSIX backend of the performance counter, which it reads with clock_gettime. It serves the Unix-like targets, and
// it is the default binding of the counter on those other than Apple's.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Implement the performance counter's reading and the conversion of a difference of its ticks: CLOCK_MONOTONIC in
// nanoseconds.
uint64_t prCorePosixPerfNow(void);
double prCorePosixPerfMilliseconds(uint64_t ticks);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

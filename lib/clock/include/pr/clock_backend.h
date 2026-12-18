// The interface that clocks implement. Callers use the functions of pr/clock.h, which call these. Only clocks include
// this header.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a clock, at the start of its state. Each implements the function of pr/clock.h that it is named for,
// and may be called from any number of threads at once. A clock whose monotonic time is its own stamps its times with
// an identity that it takes once (prClockIdNew). A clock that reads another's time, as one that stands in for another,
// returns that clock's times as they are, identity and all.
struct PrClock {
    void (*destroyFn)(PrClock* clock);
    PrClockTime (*nowFn)(const PrClock* clock);
    PrTimeSystem (*systemNowFn)(const PrClock* clock);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

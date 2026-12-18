// The system's clock through POSIX.

#include "pr/clock_posix.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/clock_backend.h"
#include "pr/memory.h"

#include <time.h>

namespace pr_impl {

namespace {

#if defined(__linux__)
constexpr clockid_t kMonotonicClock = CLOCK_BOOTTIME;
#else
constexpr clockid_t kMonotonicClock = CLOCK_MONOTONIC;
#endif

// The system's clock, with the identity of its time.
struct PosixClock : PrClock {
    PrClockId id;
};

void destroyClock(PrClock* clock) {
    prMemoryFree(static_cast<PosixClock*>(clock));
}

PrClockTime monotonicNow(const PrClock* clock) {
    const PosixClock* posix = static_cast<const PosixClock*>(clock);
    timespec now;
    if (clock_gettime(kMonotonicClock, &now) != 0)
        PR_FAIL_AT("the monotonic clock is unavailable");
    return PrClockTime{double(now.tv_sec) * 1e3 + double(now.tv_nsec) / 1e6, posix->id};
}

PrTimeSystem systemNow(const PrClock*) {
    timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0)
        PR_FAIL_AT("the system time is unavailable");
    return prTimeSystemFromUnix(int64_t(now.tv_sec), uint32_t(now.tv_nsec));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrClock* prClockPosixCreate(void) {
    PosixClock* clock = allocZeroed<PosixClock>();
    clock->destroyFn = destroyClock;
    clock->nowFn = monotonicNow;
    clock->id = prClockIdNew();
    clock->systemNowFn = systemNow;
    return clock;
}

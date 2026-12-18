// The system's clock on Apple's platforms.

#include "pr/clock_apple.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/clock_backend.h"
#include "pr/memory.h"

#include <mach/mach_time.h>
#include <time.h>

namespace pr_impl {

namespace {

// The system's clock, with Mach's time base, which is fixed at boot, as a tick in milliseconds.
struct AppleClock : PrClock {
    PrClockId id;
    double milliseconds;
};

void destroyClock(PrClock* clock) {
    prMemoryFree(static_cast<AppleClock*>(clock));
}

PrClockTime monotonicNow(const PrClock* clock) {
    const AppleClock* apple = static_cast<const AppleClock*>(clock);
    return PrClockTime{double(mach_continuous_time()) * apple->milliseconds, apple->id};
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

PrClock* prClockAppleCreate(void) {
    AppleClock* clock = allocZeroed<AppleClock>();
    clock->destroyFn = destroyClock;
    clock->nowFn = monotonicNow;
    clock->id = prClockIdNew();
    clock->systemNowFn = systemNow;
    mach_timebase_info_data_t info{};
    mach_timebase_info(&info);
    clock->milliseconds = double(info.numer) / double(info.denom) / 1e6;
    return clock;
}

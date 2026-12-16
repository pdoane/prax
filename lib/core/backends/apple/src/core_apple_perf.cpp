// The Apple backend of the performance counter.

#include "pr/core_apple_perf.h"

#include <mach/mach_time.h>

namespace pr_impl {

namespace {

// The tick of Mach's time base, which is fixed at boot, in milliseconds.
double tickMilliseconds() {
    static const double value = [] {
        mach_timebase_info_data_t info{};
        mach_timebase_info(&info);
        return double(info.numer) / double(info.denom) / 1e6;
    }();
    return value;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint64_t prCoreApplePerfNow(void) {
    return mach_absolute_time();
}

double prCoreApplePerfMilliseconds(uint64_t ticks) {
    return double(ticks) * tickMilliseconds();
}

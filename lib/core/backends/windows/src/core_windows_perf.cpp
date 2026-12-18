// The Windows backend of the performance counter.

#include "pr/core_windows_perf.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace pr_impl {

namespace {

// The performance counter's tick, which is fixed at boot, in milliseconds.
double tickMilliseconds() {
    static const double value = [] {
        LARGE_INTEGER ticks;
        QueryPerformanceFrequency(&ticks);
        return 1e3 / double(ticks.QuadPart);
    }();
    return value;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint64_t prCoreWindowsPerfNow(void) {
    // The call succeeds on every Windows since XP.
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return uint64_t(now.QuadPart);
}

double prCoreWindowsPerfMilliseconds(uint64_t ticks) {
    return double(ticks) * tickMilliseconds();
}

// The system's clock on Windows.

#include "pr/clock_windows.h"

#include "pr/alloc.h"
#include "pr/clock_backend.h"
#include "pr/memory.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace pr_impl {

namespace {

// The system's clock, with the performance counter's frequency, which is fixed at boot, as a tick in milliseconds.
struct WindowsClock : PrClock {
    PrClockId id;
    double milliseconds;
};

void destroyClock(PrClock* clock) {
    prMemoryFree(static_cast<WindowsClock*>(clock));
}

PrClockTime monotonicNow(const PrClock* clock) {
    const WindowsClock* windows = static_cast<const WindowsClock*>(clock);
    // The call succeeds on every Windows since XP.
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return PrClockTime{double(now.QuadPart) * windows->milliseconds, windows->id};
}

PrTimeSystem systemNow(const PrClock*) {
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    return prTimeSystemFromWindowsFileTime((uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrClock* prClockWindowsCreate(void) {
    WindowsClock* clock = allocZeroed<WindowsClock>();
    clock->destroyFn = destroyClock;
    clock->nowFn = monotonicNow;
    clock->id = prClockIdNew();
    clock->systemNowFn = systemNow;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    clock->milliseconds = 1e3 / double(frequency.QuadPart);
    return clock;
}

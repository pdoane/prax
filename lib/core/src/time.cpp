// The system time's conversions.

#include "pr/time.h"

#include "pr/float.h"

namespace pr_impl {

namespace {

constexpr uint64_t kTicksPerSecond = kPrTimeSystemTicksPerSecond;
constexpr uint64_t kTicksPerMillisecond = kTicksPerSecond / 1000;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrTimeSystem prTimeSystemFromUnix(int64_t seconds, uint32_t nanoseconds) {
    constexpr int64_t kEpochSeconds = int64_t(kPrTimeSystemUnixEpoch / kTicksPerSecond);
    if (seconds < -kEpochSeconds)
        return PrTimeSystem{0};
    return PrTimeSystem{uint64_t(seconds + kEpochSeconds) * kTicksPerSecond + nanoseconds / 100};
}

int64_t prTimeSystemToUnixSeconds(PrTimeSystem time) {
    constexpr int64_t kEpochSeconds = int64_t(kPrTimeSystemUnixEpoch / kTicksPerSecond);
    return int64_t(time.ticks / kTicksPerSecond) - kEpochSeconds;
}

PrTimeSystem prTimeSystemFromWindowsFileTime(uint64_t fileTime) {
    return PrTimeSystem{fileTime + kPrTimeSystemWindowsFileTimeEpoch};
}

uint64_t prTimeSystemToWindowsFileTime(PrTimeSystem time) {
    return time.ticks > kPrTimeSystemWindowsFileTimeEpoch ? time.ticks - kPrTimeSystemWindowsFileTimeEpoch : 0;
}

// The conversions to and from milliseconds take whole milliseconds and the ticks within one apart, because a count of
// ticks since either epoch has more digits than a double holds.
PrTimeSystem prTimeSystemFromUnixMilliseconds(double milliseconds) {
    constexpr int64_t kEpochMilliseconds = int64_t(kPrTimeSystemUnixEpoch / kTicksPerMillisecond);
    constexpr double kLastMillisecond = double(UINT64_MAX / kTicksPerMillisecond - 1) - double(kEpochMilliseconds);
    if (!(milliseconds >= double(-kEpochMilliseconds)))
        return PrTimeSystem{0};
    if (milliseconds >= kLastMillisecond)
        return PrTimeSystem{UINT64_MAX};
    double whole = prF64Floor(milliseconds);
    uint64_t within = uint64_t((milliseconds - whole) * double(kTicksPerMillisecond));
    return PrTimeSystem{uint64_t(int64_t(whole) + kEpochMilliseconds) * kTicksPerMillisecond + within};
}

double prTimeSystemToUnixMilliseconds(PrTimeSystem time) {
    int64_t ticks = int64_t(time.ticks - kPrTimeSystemUnixEpoch);
    int64_t whole = ticks / int64_t(kTicksPerMillisecond);
    int64_t within = ticks % int64_t(kTicksPerMillisecond);
    return double(whole) + double(within) / double(kTicksPerMillisecond);
}

double prTimeSystemMilliseconds(PrTimeSystem start, PrTimeSystem end) {
    return double(int64_t(end.ticks - start.ticks)) / double(kTicksPerMillisecond);
}

PrTimeSystem prTimeSystemAdd(PrTimeSystem time, double milliseconds) {
    constexpr double kAllMilliseconds = double(UINT64_MAX / kTicksPerMillisecond);
    if (!(milliseconds > -kAllMilliseconds))
        return PrTimeSystem{0};
    if (milliseconds >= kAllMilliseconds)
        return PrTimeSystem{UINT64_MAX};
    double whole = prF64Floor(milliseconds);
    int64_t ticks = int64_t(whole) * int64_t(kTicksPerMillisecond) +
        int64_t((milliseconds - whole) * double(kTicksPerMillisecond));
    if (ticks < 0)
        return PrTimeSystem{uint64_t(-ticks) > time.ticks ? 0 : time.ticks - uint64_t(-ticks)};
    return PrTimeSystem{uint64_t(ticks) > UINT64_MAX - time.ticks ? UINT64_MAX : time.ticks + uint64_t(ticks)};
}

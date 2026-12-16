// The system time: a moment on the calendar, and its conversions to the counts of other systems. Reading the time is a
// clock's (pr/clock.h), and dates, and the time zones that a clock shows, are lib/date_time's.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The system time: units of 100 ns since 1600-03-01 00:00 UTC, without leap seconds, as Unix time counts. The epoch
// starts a 400-year cycle of the Gregorian calendar, with the leap day at the end of its years, so that a date
// (pr/date_time.h) follows from unsigned divisions. 64 bits reach past the year 58000. Adjusting the system's clock
// changes it.
typedef struct PrTimeSystem {
    uint64_t ticks;
} PrTimeSystem;

// The ticks of the system time in a second, and the system time of 1970-01-01 00:00 UTC, the Unix epoch.
PR_CONSTANT uint64_t kPrTimeSystemTicksPerSecond = 10000000;
PR_CONSTANT uint64_t kPrTimeSystemUnixEpoch = 116709120000000000;

// The system time of 1601-01-01 00:00 UTC, the epoch of a Windows FILETIME, which counts in the same units.
PR_CONSTANT uint64_t kPrTimeSystemWindowsFileTimeEpoch = 264384000000000;

// Returns the system time of `seconds` and `nanoseconds` since the Unix epoch, as a timespec holds a time, to the tick
// below it. A time before the epoch of the system time is its epoch.
PrTimeSystem prTimeSystemFromUnix(int64_t seconds, uint32_t nanoseconds);

// Returns `time` in whole seconds since the Unix epoch, rounded down.
int64_t prTimeSystemToUnixSeconds(PrTimeSystem time);

// Returns the system time of a Windows FILETIME, whose two halves `fileTime` holds as one number.
PrTimeSystem prTimeSystemFromWindowsFileTime(uint64_t fileTime);

// Returns `time` as a Windows FILETIME, its two halves as one number. A time before the FILETIME's epoch is its epoch.
uint64_t prTimeSystemToWindowsFileTime(PrTimeSystem time);

// Returns the system time of `milliseconds` since the Unix epoch, as JavaScript's Date counts it, to the tick below it.
// A time before the epoch of the system time, or NaN, is its epoch, and one past its range is the last tick.
PrTimeSystem prTimeSystemFromUnixMilliseconds(double milliseconds);

// Returns `time` in milliseconds since the Unix epoch, as JavaScript's Date counts it.
double prTimeSystemToUnixMilliseconds(PrTimeSystem time);

// Returns the time from `start` to `end`, two system times, in milliseconds, which is negative if `end` is before
// `start`.
double prTimeSystemMilliseconds(PrTimeSystem start, PrTimeSystem end);

// Returns the system time `milliseconds` after `time`, or before it for a negative count, to the tick below it. A time
// before the epoch of the system time is its epoch, and one past its range is the last tick.
PrTimeSystem prTimeSystemAdd(PrTimeSystem time, double milliseconds);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

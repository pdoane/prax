// Clocks: the monotonic time and the system time, through an object.
//
// A clock is a table of functions (pr/clock_backend.h): the system's, a manual clock that moves only when its owner
// moves it, or a caller's own, such as a virtual clock that runs a page as fast as the page's work allows. Whatever
// reads the time reads it from the clock that it was handed, so whoever hands out the clock chooses what the time
// means: for each deadline, timeout, timestamp, budget for work and date. Every function of a clock may be called from
// any number of threads at once.
//
// A clock has two readings, whose values do not mix:
// - The monotonic time times deadlines, timeouts, budgets and timestamps, in milliseconds from an origin that the clock
//   chooses, so the monotonic times of two clocks are not comparable, and each time carries its clock (PrClockTime). It
//   never goes back. Whether it advances while
//   the system sleeps is the clock's choice, which its backend documents, and nothing that reads it depends on either.
// - The system time is the moment on the calendar (pr/time.h), which may jump either way, as adjusting the system's
//   clock jumps it.

#pragma once

#include "pr/base.h"
#include "pr/time.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A clock: the system's, a manual one, or one of a caller's own.
typedef struct PrClock PrClock;

// The identity of a clock's monotonic time, which tells its times from another clock's (prClockIdNew). No clock's is
// kPrClockIdNone.
typedef uint32_t PrClockId;
PR_CONSTANT PrClockId kPrClockIdNone = 0;

// A time of a clock's monotonic time: milliseconds from the clock's origin, and the clock whose time it is. Only a
// reading makes one (prClockNow), and the functions that relate two times check that both are of one clock and that
// neither is absent. A time of no clock (kPrClockIdNone) is the absent time (prClockTimeNone), as a deadline that is
// not set or the time of something that has not happened is. A duration is a plain number of milliseconds, of no clock.
typedef struct PrClockTime {
    double milliseconds;
    PrClockId clock;
} PrClockTime;

// Returns an identity that no clock has had, for a clock whose monotonic time is its own. Any thread may call it.
PrClockId prClockIdNew(void);

// Frees the clock. Nothing may read it afterward.
void prClockDestroy(PrClock* PR_NULLABLE clock);

// Returns the time of `clock` now. A reading is never earlier than one before it.
PrClockTime prClockNow(const PrClock* clock);

// The absent time, and whether a time is absent.
static inline PrClockTime prClockTimeNone(void) {
    PrClockTime none = {0, kPrClockIdNone};
    return none;
}
static inline bool prClockTimeIsNone(PrClockTime time) {
    return time.clock == kPrClockIdNone;
}

// Returns the milliseconds from `earlier` to `later`, which are of one clock, and negative if `later` is the earlier.
double prClockTimeSince(PrClockTime later, PrClockTime earlier);

// Returns the time `milliseconds` after `time`, or before it if `milliseconds` is negative.
PrClockTime prClockTimeAfter(PrClockTime time, double milliseconds);

// Returns true if `time` is earlier than `other`, which is of the same clock.
bool prClockTimeIsBefore(PrClockTime time, PrClockTime other);

// Returns the earlier of two times of one clock, or the one that is present if the other is absent.
PrClockTime prClockTimeEarliest(PrClockTime time, PrClockTime other);

// Returns the milliseconds since `time`, a time of `clock`.
double prClockElapsed(const PrClock* clock, PrClockTime time);

// Returns the system time of `clock`.
PrTimeSystem prClockSystemNow(const PrClock* clock);

// Creates a clock that moves only when its owner moves it, which reads `milliseconds` and `system` until then. Its time
// is of a clock of its own. A test that times something moves it as the test requires, so the test's result is the same
// on every run.
PrClock* prClockManualCreate(double milliseconds, PrTimeSystem system);

// Moves a manual clock forward by `milliseconds`, which is not negative: its monotonic time and its system time move
// alike.
void prClockManualAdvance(PrClock* clock, double milliseconds);

// Sets the system time of a manual clock to `system`, as adjusting the system's clock does. Its monotonic time does not
// move.
void prClockManualSetSystem(PrClock* clock, PrTimeSystem system);

#if defined(__cplusplus)
}

// The C++ spelling of the functions that relate times: a difference in milliseconds, a time moved by a duration, and
// the order of two times of one clock. Equality holds between equal times of one clock, and between absent times.
inline double operator-(PrClockTime later, PrClockTime earlier) {
    return prClockTimeSince(later, earlier);
}
inline PrClockTime operator+(PrClockTime time, double milliseconds) {
    return prClockTimeAfter(time, milliseconds);
}
inline PrClockTime operator-(PrClockTime time, double milliseconds) {
    return prClockTimeAfter(time, -milliseconds);
}
inline bool operator<(PrClockTime time, PrClockTime other) {
    return prClockTimeIsBefore(time, other);
}
inline bool operator>(PrClockTime time, PrClockTime other) {
    return prClockTimeIsBefore(other, time);
}
inline bool operator<=(PrClockTime time, PrClockTime other) {
    return !prClockTimeIsBefore(other, time);
}
inline bool operator>=(PrClockTime time, PrClockTime other) {
    return !prClockTimeIsBefore(time, other);
}
inline bool operator==(PrClockTime time, PrClockTime other) {
    return time.clock == other.clock && (time.clock == kPrClockIdNone || time.milliseconds == other.milliseconds);
}
inline bool operator!=(PrClockTime time, PrClockTime other) {
    return !(time == other);
}
#endif

PR_ASSUME_NONNULL_END

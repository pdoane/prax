// The clocks of the tests and the tools. What a test hands to the code that it tests runs on a clock that the test
// moves (manualClock, TestClock, TickingClock), so that it behaves the same on every machine. The system's clock is the
// tools' and the benchmarks', and a test's only to check the times that the operating system stamps.

#pragma once

#include "pr/atomic.h"
#include "pr/base.h"
#include "pr/clock.h"
#include "pr/clock_backend.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// The system's clock, which the first call creates (pr/clock_select.h) and which lives as long as the process.
PrClock* systemClock();

// A manual clock (prClockManualCreate) that the first call creates and that lives as long as the process, which moves
// only as the tests move it, as a null network's advances do (prNetNullAdvance). It starts at kTestMilliseconds and
// kTestSystemTime.
PrClock* manualClock();

// Returns the time of the tests' manual clock (manualClock) that reads `milliseconds`, for a test that names the times
// that it hands to what it tests.
PrClockTime manualTime(double milliseconds);

// The system time at which a test's manual clock starts: 2026-01-01 00:00 UTC.
inline constexpr PrTimeSystem kTestSystemTime{
    kPrTimeSystemUnixEpoch + uint64_t(1767225600) * kPrTimeSystemTicksPerSecond,
};

// The monotonic time at which a test's manual clock starts, in milliseconds.
inline constexpr double kTestMilliseconds = 1000;

// A manual clock (prClockManualCreate) for a test, which reads kTestMilliseconds and kTestSystemTime until the test
// moves it, and which the test destroys as it ends.
class TestClock {
public:
    TestClock() : clock_(prClockManualCreate(kTestMilliseconds, kTestSystemTime)) {}
    ~TestClock() { prClockDestroy(clock_); }
    TestClock(const TestClock&) = delete;
    TestClock& operator=(const TestClock&) = delete;

    PrClock* get() const { return clock_; }

    // Returns the time of the clock that reads `milliseconds`.
    PrClockTime at(double milliseconds) const { return PrClockTime{milliseconds, prClockNow(clock_).clock}; }

private:
    PrClock* clock_;
};

// A clock that reads a test's own time in milliseconds, as a fixture that moves its time by assigning it does: its
// system time is that much past kTestSystemTime. The time must outlive the clock.
class VariableClock : public PrClock {
public:
    explicit VariableClock(const double* time) : PrClock{}, time_(time), id_(prClockIdNew()) {
        destroyFn = [](PrClock*) {};
        nowFn = [](const PrClock* clock) {
            const VariableClock* variable = static_cast<const VariableClock*>(clock);
            return PrClockTime{*variable->time_, variable->id_};
        };
        systemNowFn = [](const PrClock* clock) {
            double milliseconds = *static_cast<const VariableClock*>(clock)->time_;
            return prTimeSystemAdd(kTestSystemTime, milliseconds);
        };
    }
    // Returns the time of the clock when the test's time is `milliseconds`.
    PrClockTime at(double milliseconds) const { return PrClockTime{milliseconds, id_}; }

    VariableClock(const VariableClock&) = delete;
    VariableClock& operator=(const VariableClock&) = delete;

private:
    const double* time_;
    PrClockId id_;
};

// A clock that moves by `step` milliseconds each time it is read, from kTestMilliseconds and kTestSystemTime, as time
// passes while work that reads it runs. A test of work that runs for a budget of time sees it run out after the same
// reads on every machine.
class TickingClock : public PrClock {
public:
    explicit TickingClock(double step) : PrClock{}, step_(step), id_(prClockIdNew()) {
        destroyFn = [](PrClock*) {};
        nowFn = [](const PrClock* clock) {
            const TickingClock* ticking = static_cast<const TickingClock*>(clock);
            return PrClockTime{ticking->read(), ticking->id_};
        };
        systemNowFn = [](const PrClock* clock) {
            double milliseconds = static_cast<const TickingClock*>(clock)->read() - kTestMilliseconds;
            return prTimeSystemAdd(kTestSystemTime, milliseconds);
        };
    }

    TickingClock(const TickingClock&) = delete;
    TickingClock& operator=(const TickingClock&) = delete;

private:
    double read() const { return kTestMilliseconds + double(reads_.fetchAdd(1) + 1) * step_; }

    double step_;
    mutable Atomic<uint64_t> reads_{};
    PrClockId id_;
};

} // namespace harness

PR_ASSUME_NONNULL_END

// Clocks: the interface, and the manual clock.

#include "pr/clock.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/clock_backend.h"
#include "pr/memory.h"

namespace pr_impl {

namespace {

// A manual clock. Its readings are atomic, so that any thread reads them while its owner moves it. The monotonic time
// and the system time move together, so a reader may see one moved and not yet the other.
struct ManualClock : PrClock {
    PrClockId id;
    Atomic<double> milliseconds;
    Atomic<uint64_t> system;
};

void destroyManual(PrClock* clock) {
    prMemoryFree(static_cast<ManualClock*>(clock));
}

PrClockTime manualNow(const PrClock* clock) {
    const ManualClock* manual = static_cast<const ManualClock*>(clock);
    return PrClockTime{manual->milliseconds.load(), manual->id};
}

PrTimeSystem manualSystem(const PrClock* clock) {
    return PrTimeSystem{static_cast<const ManualClock*>(clock)->system.load()};
}

ManualClock* manual(PrClock* clock) {
    PR_ASSERT(clock->destroyFn == destroyManual);
    return static_cast<ManualClock*>(clock);
}

// The identities that clocks have taken (prClockIdNew).
Atomic<uint32_t> gClockIds;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrClockId prClockIdNew(void) {
    PrClockId id = gClockIds.fetchAdd(1) + 1;
    PR_ASSERT(id != kPrClockIdNone);
    return id;
}

void prClockDestroy(PrClock* PR_NULLABLE clock) {
    if (clock != nullptr)
        clock->destroyFn(clock);
}

PrClockTime prClockNow(const PrClock* clock) {
    PrClockTime time = clock->nowFn(clock);
    PR_ASSERT(!prClockTimeIsNone(time));
    return time;
}

double prClockTimeSince(PrClockTime later, PrClockTime earlier) {
    PR_ASSERT(!prClockTimeIsNone(later) && later.clock == earlier.clock);
    return later.milliseconds - earlier.milliseconds;
}

PrClockTime prClockTimeAfter(PrClockTime time, double milliseconds) {
    PR_ASSERT(!prClockTimeIsNone(time));
    return PrClockTime{time.milliseconds + milliseconds, time.clock};
}

bool prClockTimeIsBefore(PrClockTime time, PrClockTime other) {
    PR_ASSERT(!prClockTimeIsNone(time) && time.clock == other.clock);
    return time.milliseconds < other.milliseconds;
}

PrClockTime prClockTimeEarliest(PrClockTime time, PrClockTime other) {
    if (prClockTimeIsNone(time))
        return other;
    if (prClockTimeIsNone(other))
        return time;
    return prClockTimeIsBefore(other, time) ? other : time;
}

double prClockElapsed(const PrClock* clock, PrClockTime time) {
    return prClockTimeSince(prClockNow(clock), time);
}

PrTimeSystem prClockSystemNow(const PrClock* clock) {
    return clock->systemNowFn(clock);
}

PrClock* prClockManualCreate(double milliseconds, PrTimeSystem system) {
    ManualClock* clock = allocZeroed<ManualClock>();
    clock->destroyFn = destroyManual;
    clock->nowFn = manualNow;
    clock->id = prClockIdNew();
    clock->systemNowFn = manualSystem;
    clock->milliseconds.store(milliseconds);
    clock->system.store(system.ticks);
    return clock;
}

void prClockManualAdvance(PrClock* clock, double milliseconds) {
    PR_ASSERT(milliseconds >= 0);
    ManualClock* m = manual(clock);
    m->milliseconds.store(m->milliseconds.load() + milliseconds);
    m->system.store(prTimeSystemAdd(PrTimeSystem{m->system.load()}, milliseconds).ticks);
}

void prClockManualSetSystem(PrClock* clock, PrTimeSystem system) {
    manual(clock)->system.store(system.ticks);
}

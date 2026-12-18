#include "pr/clock.h"
#include "pr/clock_select.h"
#include "pr/thread.h"

#include "tools/harness/test.h"

extern "C" int prTestClockCApi(void);

namespace pr_impl {

namespace {

// Checks the system's clock that `clock` is: its monotonic time moves across a sleep, and its system time is a moment
// after 2026-01-01.
void checkSystemClock(PrClock* clock) {
    PrClockTime before = prClockNow(clock);
    prThreadSleep(1);
    PrClockTime after = prClockNow(clock);
    CHECK(after > before);
    CHECK(prClockElapsed(clock, before) >= after - before);
    PrTimeSystem now = prClockSystemNow(clock);
    CHECK(now.ticks > kPrTimeSystemUnixEpoch);
    CHECK(prTimeSystemToUnixMilliseconds(now) > 1767225600000.0);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestClockCApi() == 0);
}

TEST_CASE("each clock that the build includes keeps the system's time") {
    const PrBackendInterface* backends = prClockSelectInterface();
    for (uint32_t backend = 1; backend < PrClockBackend_Count; ++backend) {
        PrClock* clock = prClockCreate(PrClockBackend(backend));
        CHECK((clock != nullptr) == ((backends->built >> backend & 1) != 0));
        if (clock == nullptr)
            continue;
        CAPTURE(backend);
        checkSystemClock(clock);
        prClockDestroy(clock);
    }
    PrClock* chosen = prClockCreate(PrClockBackend_Default);
    REQUIRE(chosen != nullptr);
    checkSystemClock(chosen);
    prClockDestroy(chosen);
    prClockDestroy(nullptr);
}

TEST_CASE("a manual clock reads what its owner sets, and moves only when its owner moves it") {
    PrTimeSystem start = prTimeSystemFromUnix(1767225600, 0);
    PrClock* clock = prClockManualCreate(250, start);
    CHECK(prClockNow(clock).milliseconds == 250);
    CHECK(prClockSystemNow(clock).ticks == start.ticks);
    prThreadSleep(1);
    CHECK(prClockNow(clock).milliseconds == 250);
    // Advancing moves both readings alike.
    prClockManualAdvance(clock, 1500);
    CHECK(prClockNow(clock).milliseconds == 1750);
    CHECK(prTimeSystemMilliseconds(start, prClockSystemNow(clock)) == 1500);
    // Setting the system time leaves the monotonic time alone, and may move the system time back.
    PrTimeSystem earlier = prTimeSystemFromUnix(1700000000, 0);
    prClockManualSetSystem(clock, earlier);
    CHECK(prClockSystemNow(clock).ticks == earlier.ticks);
    CHECK(prClockNow(clock).milliseconds == 1750);
    prClockDestroy(clock);
}

TEST_CASE("each clock's times are its own") {
    PrClock* first = prClockManualCreate(100, prTimeSystemFromUnix(1767225600, 0));
    PrClock* second = prClockManualCreate(100, prTimeSystemFromUnix(1767225600, 0));
    PrClock* system = prClockCreate(PrClockBackend_Default);
    PrClockTime a = prClockNow(first);
    PrClockTime b = prClockNow(second);
    CHECK(a.clock != b.clock);
    CHECK(a.clock != prClockNow(system).clock);
    CHECK(a != b);
    CHECK(a == prClockNow(first));
    prClockDestroy(system);
    prClockDestroy(second);
    prClockDestroy(first);
}

TEST_CASE("a time moves by a duration, and two times of one clock differ by one") {
    PrClock* clock = prClockManualCreate(100, prTimeSystemFromUnix(1767225600, 0));
    PrClockTime start = prClockNow(clock);
    PrClockTime deadline = start + 50;
    CHECK(deadline.clock == start.clock);
    CHECK(deadline - start == 50);
    CHECK(start - deadline == -50);
    CHECK(start < deadline);
    CHECK(deadline > start);
    CHECK(start <= start);
    CHECK(!(deadline <= start));
    CHECK(deadline - 50 == start);
    prClockManualAdvance(clock, 20);
    CHECK(prClockElapsed(clock, start) == 20);
    prClockDestroy(clock);
}

TEST_CASE("the absent time is of no clock") {
    PrClockTime none = prClockTimeNone();
    CHECK(prClockTimeIsNone(none));
    CHECK(none == prClockTimeNone());
    PrClock* clock = prClockManualCreate(0, prTimeSystemFromUnix(1767225600, 0));
    CHECK(!prClockTimeIsNone(prClockNow(clock)));
    CHECK(prClockTimeEarliest(none, prClockNow(clock)) == prClockNow(clock));
    CHECK(prClockTimeEarliest(prClockNow(clock), none) == prClockNow(clock));
    CHECK(prClockTimeIsNone(prClockTimeEarliest(none, none)));
    CHECK(prClockTimeEarliest(prClockNow(clock) + 5, prClockNow(clock)) == prClockNow(clock));
    CHECK(none != prClockNow(clock));
    prClockDestroy(clock);
}

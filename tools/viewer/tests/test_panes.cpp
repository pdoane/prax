// Tests of the viewer's panes (panes.h).

#include "tools/harness/harness_clock.h"
#include "tools/viewer/panes.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace viewer;

TEST_CASE("the shared clock runs on the frames' time, so that frames that stand stand it") {
    SharedClock clock;
    clock.tick(manualTime(100000));
    clock.set(2, true);
    CHECK(clock.now() == 2);
    clock.tick(manualTime(100500));
    CHECK(clock.now() == 2.5);
    // Frames whose clock stands keep the time where it is.
    clock.tick(manualTime(100500));
    CHECK(clock.now() == 2.5);
    clock.tick(manualTime(101000));
    CHECK(clock.now() == 3);
}

TEST_CASE("the shared clock holds a time that is set standing, whatever the frames' time") {
    SharedClock clock;
    clock.tick(manualTime(10000));
    clock.set(4, false);
    clock.tick(manualTime(20000));
    CHECK(clock.now() == 4);
    CHECK_FALSE(clock.running());
    // Running on from there starts from the frame that it was set at.
    clock.set(clock.now(), true);
    CHECK(clock.now() == 4);
    clock.tick(manualTime(21000));
    CHECK(clock.now() == 5);
}

TEST_CASE("the shared clock never runs back when a frame's time is before the one it was set at") {
    SharedClock clock;
    clock.tick(manualTime(50000));
    clock.set(1, true);
    clock.tick(manualTime(49000));
    CHECK(clock.now() == 1);
}

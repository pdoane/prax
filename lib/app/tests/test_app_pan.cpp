// Pans: whose a finger's drag is, the scrolls that it makes, and the coast after it.

#include "pr/app_pan.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A pan with a slop of 10, and the scroll that it wrote last.
struct Fixture {
    PrAppPan* pan;
    PrAppEvent scroll{};
    PrClockTime time{1000, prClockIdNew()};

    explicit Fixture(PrAppPanCoast coast = PrAppPanCoast_Exponential) {
        PrAppPanOptions options{.slop = 10, .minSpeed = 50, .maxSpeed = 8000, .coast = coast};
        pan = prAppPanCreate(&options);
    }
    ~Fixture() { prAppPanDestroy(pan); }

    PrAppPanResult send(PrAppEventKind kind, float x, float y, PrAppPanFlags flags = 0, uint32_t id = 2,
            PrAppPointerType type = PrAppPointerType_Touch) {
        PrAppEvent event{};
        event.kind = kind;
        event.time = time;
        event.pointer.position = PrVec2{x, y};
        event.pointer.type = type;
        event.pointer.id = id;
        scroll = PrAppEvent{};
        return prAppPanEvent(pan, &event, flags, &scroll);
    }
    PrAppPanResult down(float x, float y, PrAppPanFlags flags, uint32_t id = 2) {
        return send(PrAppEventKind_PointerDown, x, y, flags, id);
    }
    PrAppPanResult move(float x, float y, uint32_t id = 2) { return send(PrAppEventKind_PointerMove, x, y, 0, id); }
    PrAppPanResult up(float x, float y, uint32_t id = 2) { return send(PrAppEventKind_PointerUp, x, y, 0, id); }

    // Flicks up from (100, 500) by `step` px every 10 ms.
    void flick(float step) {
        down(100, 500, PrAppPanFlag_Y);
        for (int i = 1; i <= 10; ++i) {
            time = time + 10;
            move(100, 500 - step * float(i));
        }
        up(100, 500 - step * 10);
    }

    // Coasts to rest by frames of `frame` ms, and returns how far. Writes how long it took to `took`.
    double coast(double frame, double* took) {
        PrClockTime from = time;
        double sum = 0;
        while (prAppPanCoast(pan, time = time + frame, &scroll)) {
            sum += double(scroll.scroll.delta.y);
            CHECK(scroll.scroll.phase == (prAppPanCoasts(pan) ? PrAppScrollPhase_Momentum : PrAppScrollPhase_End));
        }
        *took = time - from - frame;
        return sum;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a finger's drag pans once it is past the slop, from there, at the point where the finger went down") {
    Fixture f;
    CHECK(f.down(100, 100, PrAppPanFlag_Y) == PrAppPanResult_Content);
    CHECK(f.move(100, 92) == PrAppPanResult_Content);
    CHECK(f.move(100, 85) == PrAppPanResult_Begin);
    CHECK(f.scroll.kind == PrAppEventKind_Scroll);
    CHECK(f.scroll.scroll.phase == PrAppScrollPhase_Begin);
    CHECK(f.scroll.scroll.unit == PrAppScrollUnit_Pixel);
    CHECK(f.scroll.scroll.delta.y == doctest::Approx(5));
    CHECK(f.scroll.scroll.position == PrVec2{100, 100});
    CHECK(f.move(103, 80) == PrAppPanResult_Scroll);
    CHECK(f.scroll.scroll.phase == PrAppScrollPhase_Change);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 5});
    f.time = f.time + 100;
    CHECK(f.up(103, 80) == PrAppPanResult_Scroll);
    CHECK(f.scroll.scroll.phase == PrAppScrollPhase_End);
    // The finger rested before it lifted.
    CHECK(!prAppPanCoasts(f.pan));
}

TEST_CASE("a tap, and a drag along an axis that does not pan, stay the content's until the finger lifts") {
    Fixture f;
    CHECK(f.down(100, 100, PrAppPanFlag_Any) == PrAppPanResult_Content);
    CHECK(f.move(103, 100) == PrAppPanResult_Content);
    CHECK(f.up(103, 100) == PrAppPanResult_Content);
    CHECK(f.down(100, 100, PrAppPanFlag_Y) == PrAppPanResult_Content);
    CHECK(f.move(120, 101) == PrAppPanResult_Content);
    CHECK(f.move(120, 300) == PrAppPanResult_Content);
    CHECK(f.up(120, 300) == PrAppPanResult_Content);
    CHECK(f.down(100, 100, 0) == PrAppPanResult_Content);
    CHECK(f.move(100, 300) == PrAppPanResult_Content);
}

TEST_CASE("a pan along both axes keeps to one that it sets out along, and otherwise follows the finger") {
    Fixture f;
    f.down(100, 100, PrAppPanFlag_Any);
    CHECK(f.move(105, 70) == PrAppPanResult_Begin);
    f.move(95, 60);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 10});
    f.time = f.time + 100;
    f.up(95, 60);
    f.down(100, 100, PrAppPanFlag_Any);
    CHECK(f.move(80, 80) == PrAppPanResult_Begin);
    f.move(70, 75);
    CHECK(f.scroll.scroll.delta == PrVec2{10, 5});
}

TEST_CASE("a pan along one axis follows the finger once it turns along the other, if it may pan there") {
    Fixture f;
    f.down(100, 100, PrAppPanFlag_Any);
    f.move(100, 60);
    f.move(90, 40);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 20});
    // A drift that goes on along with the scroll is no turn.
    f.move(80, 20);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 20});
    f.move(60, 20);
    CHECK(f.scroll.scroll.delta == PrVec2{20, 0});
    f.time = f.time + 100;
    f.up(60, 20);
    f.down(100, 100, PrAppPanFlag_Y);
    f.move(100, 60);
    f.move(50, 60);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 0});
}

TEST_CASE("a pan that may set out one way goes both ways once it has") {
    Fixture f;
    // A finger that moves up scrolls down.
    CHECK(f.down(100, 100, PrAppPanFlag_Down) == PrAppPanResult_Content);
    CHECK(f.move(100, 80) == PrAppPanResult_Begin);
    CHECK(f.move(100, 200) == PrAppPanResult_Scroll);
    CHECK(f.scroll.scroll.delta == PrVec2{0, -120});
    f.time = f.time + 100;
    f.up(100, 200);
    CHECK(f.down(100, 100, PrAppPanFlag_Down) == PrAppPanResult_Content);
    CHECK(f.move(100, 120) == PrAppPanResult_Content);
    CHECK(f.move(100, 20) == PrAppPanResult_Content);
}

TEST_CASE("the content that wants a drag after all keeps it until every finger has lifted") {
    Fixture f;
    f.down(100, 100, PrAppPanFlag_Y);
    CHECK(f.move(100, 50) == PrAppPanResult_Begin);
    prAppPanReject(f.pan);
    CHECK(f.move(100, 20) == PrAppPanResult_Content);
    CHECK(f.up(100, 20) == PrAppPanResult_Content);
    CHECK(!prAppPanCoasts(f.pan));
    f.down(100, 100, PrAppPanFlag_Y);
    CHECK(f.move(100, 50) == PrAppPanResult_Begin);
}

TEST_CASE("fingers pan together by the mean of their moves, along the axes that both may") {
    Fixture f;
    f.down(100, 100, PrAppPanFlag_Any, 2);
    CHECK(f.down(200, 100, PrAppPanFlag_Y, 3) == PrAppPanResult_Content);
    CHECK(f.move(100, 60, 2) == PrAppPanResult_Begin);
    CHECK(f.scroll.scroll.delta.y == doctest::Approx(10));
    CHECK(f.move(200, 80, 3) == PrAppPanResult_Scroll);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 10});
    // A third finger joins the pan, and the pan goes on without the first.
    CHECK(f.down(300, 100, 0, 4) == PrAppPanResult_Taken);
    CHECK(f.up(100, 60, 2) == PrAppPanResult_Taken);
    CHECK(f.move(300, 80, 4) == PrAppPanResult_Scroll);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 10});
    CHECK(f.up(200, 80, 3) == PrAppPanResult_Taken);
    CHECK(f.up(300, 80, 4) == PrAppPanResult_Scroll);
    CHECK(f.scroll.scroll.phase == PrAppScrollPhase_End);
}

TEST_CASE("a flick coasts to rest, as far and as long as the system's does, whatever the frames") {
    // At 1000 px/s, UIScrollView coasts v / 1000 / -ln 0.998, less what is left at rest. OverScroller's formula gives
    // the other.
    struct Case {
        PrAppPanCoast coast;
        double distance;
        double time;
    };
    const Case cases[] = {{PrAppPanCoast_Exponential, 494.5, 2300}, {PrAppPanCoast_Spline, 194, 555}};
    for (const Case& c : cases) {
        for (double frame = 4; frame <= 16; frame += 4) {
            Fixture f(c.coast);
            f.flick(10);
            REQUIRE(prAppPanCoasts(f.pan));
            double took = 0;
            CHECK(f.coast(frame, &took) == doctest::Approx(c.distance).epsilon(0.02));
            CHECK(took >= c.time * 0.98);
            CHECK(took <= c.time * 1.02 + frame);
        }
    }
}

TEST_CASE("a slow lift does not coast, a fast one coasts no faster than the limit, and a canceled one stops") {
    Fixture slow;
    slow.flick(0.4f);
    CHECK(!prAppPanCoasts(slow.pan));
    double took = 0;
    Fixture fast;
    fast.flick(200);
    Fixture limit;
    limit.flick(80);
    CHECK(fast.coast(8, &took) == doctest::Approx(limit.coast(8, &took)).epsilon(0.001));
    Fixture canceled;
    canceled.down(100, 500, PrAppPanFlag_Y);
    for (int i = 1; i <= 10; ++i) {
        canceled.time = canceled.time + 10;
        canceled.move(100, 500 - 10 * float(i));
    }
    CHECK(canceled.send(PrAppEventKind_PointerCancel, 100, 400) == PrAppPanResult_Scroll);
    CHECK(canceled.scroll.scroll.phase == PrAppScrollPhase_End);
    CHECK(!prAppPanCoasts(canceled.pan));
}

TEST_CASE("a touch on coasting content stops it, presses nothing, and goes on scrolling without a slop") {
    Fixture f;
    f.flick(10);
    f.time = f.time + 100;
    CHECK(prAppPanCoast(f.pan, f.time, &f.scroll));
    CHECK(f.down(100, 300, PrAppPanFlag_Y) == PrAppPanResult_Taken);
    CHECK(!prAppPanCoasts(f.pan));
    CHECK(f.up(100, 300) == PrAppPanResult_Taken);
    // The next tap is a press again.
    CHECK(f.down(100, 300, PrAppPanFlag_Y) == PrAppPanResult_Content);
    f.up(100, 300);
    f.flick(10);
    CHECK(f.down(100, 300, PrAppPanFlag_Y) == PrAppPanResult_Taken);
    CHECK(f.move(100, 298) == PrAppPanResult_Begin);
    CHECK(f.scroll.scroll.delta == PrVec2{0, 2});
}

TEST_CASE("a mouse and a pen do not pan") {
    Fixture f;
    const PrAppPointerType types[] = {PrAppPointerType_Mouse, PrAppPointerType_Pen};
    for (PrAppPointerType type : types) {
        CHECK(f.send(PrAppEventKind_PointerDown, 100, 100, PrAppPanFlag_Any, 1, type) == PrAppPanResult_Content);
        CHECK(f.send(PrAppEventKind_PointerMove, 100, 200, 0, 1, type) == PrAppPanResult_Content);
    }
}

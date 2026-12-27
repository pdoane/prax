// Tests of scrollers (pr/layout_scroller.h), over a host of plain containers.

#include "pr/layout_scroller.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A container of the host: its offset in px, its range from zero to `extent`, and its axes.
struct Box {
    PrVec2 offset{};
    PrVec2 extent{};
    PrLayoutScrollFlags userAxes = PrLayoutScrollFlag_X | PrLayoutScrollFlag_Y;
    PrLayoutScrollFlags chainAxes = PrLayoutScrollFlag_X | PrLayoutScrollFlag_Y;
    bool taker = false;
    PrVec2 taken{};
};

// A host of boxes, each the link of its index as its node, with a scrollport of 100 px.
struct Boxes {
    Box boxes[3];
    uint32_t tookCount = 0;
    PrLayoutScroller* scroller;

    Boxes() {
        PrLayoutScrollerHost host{
            .context = this,
            .describe = [](void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out) {
                const Box& box = static_cast<Boxes*>(context)->boxes[link.node];
                *out = PrLayoutScrollLinkInfo{
                    .kind = PrLayoutScrollLinkKind(
                        box.taker ? PrLayoutScrollLinkKind_Taker : PrLayoutScrollLinkKind_Container),
                    .userAxes = box.userAxes,
                    .chainAxes = box.chainAxes,
                    .offset = prLayoutScrollVecFromVec(prLayoutVecFromPx(box.offset)),
                    .range = prLayoutScrollRangeFromRect(prLayoutRectFromPx(PrRect{0, 0, box.extent.x, box.extent.y})),
                    .port = prLayoutVecFromPx(PrVec2{100, 100}),
                };
                return true;
            },
            .move = [](void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
                static_cast<Boxes*>(context)->boxes[link.node].offset = prLayoutScrollVecToPxFloat(offset);
            },
            .take = [](void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutVec delta) {
                Box& box = static_cast<Boxes*>(context)->boxes[link.node];
                PrVec2 px = prLayoutVecToPx(delta);
                box.taken = PrVec2{box.taken.x + px.x, box.taken.y + px.y};
                return delta;
            },
            .took = [](void* PR_NULLABLE context, PrLayoutScrollLink) { ++static_cast<Boxes*>(context)->tookCount; },
        };
        scroller = prLayoutScrollerCreate(&host);
    }

    ~Boxes() { prLayoutScrollerDestroy(scroller); }
};

constexpr PrLayoutScrollLink kChain[] = {{.node = 0}, {.node = 1}, {.node = 2}};

PrLayoutVec px(float x, float y) {
    return prLayoutVecFromPx(PrVec2{x, y});
}

PrLayoutScrollVec scrollPx(float x, float y) {
    return prLayoutScrollVecFromVec(px(x, y));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a scroll takes what each link can and chains the rest, except along the axes a link contains") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 50};
    b.boxes[1].extent = PrVec2{0, 100};
    b.boxes[2].extent = PrVec2{0, 1000};
    b.boxes[1].chainAxes = PrLayoutScrollFlag_X;
    PrLayoutScrolled scrolled =
        prLayoutScrollerScrollBy(b.scroller, kChain, 3, px(0, 200), PrLayoutScrollerFlag_Chains, manualTime(0));
    CHECK(b.boxes[0].offset.y == 50);
    CHECK(b.boxes[1].offset.y == 100);
    // The second box contains the vertical axis, so the third takes nothing.
    CHECK(b.boxes[2].offset.y == 0);
    CHECK(scrolled.moved);
    CHECK(scrolled.mover.node == 0);
    CHECK(b.tookCount == 2);
    // Without chaining, only the first link scrolls.
    b.boxes[0].offset = PrVec2{0, 0};
    prLayoutScrollerScrollBy(b.scroller, kChain, 3, px(0, 20), 0, manualTime(0));
    CHECK(b.boxes[0].offset.y == 20);
}

TEST_CASE("a wheel sequence keeps the link that it first moved, to that link's end, and the next one chains past it") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 50};
    b.boxes[1].extent = PrVec2{0, 1000};
    PrLayoutVec at = px(10, 10);
    prLayoutScrollerWheel(b.scroller, kChain, 2, at, px(0, 40), PrLayoutWheelPhase_Unknown, 0, manualTime(0));
    prLayoutScrollerWheel(b.scroller, kChain, 2, at, px(0, 40), PrLayoutWheelPhase_Unknown, 0, manualTime(50));
    CHECK(b.boxes[0].offset.y == 50);
    CHECK(b.boxes[1].offset.y == 0);
    // After a pause, the next sequence starts at the chain again, and chains past the first at its end.
    prLayoutScrollerWheel(b.scroller, kChain, 2, at, px(0, 40), PrLayoutWheelPhase_Unknown, 0,
        manualTime(50 + kPrLayoutWheelSequenceGap + 1));
    CHECK(b.boxes[1].offset.y == 40);
}

TEST_CASE("a taker takes a scroll along its axes, and passes the others on") {
    Boxes b;
    b.boxes[0].taker = true;
    b.boxes[0].userAxes = PrLayoutScrollFlag_X;
    b.boxes[0].chainAxes = PrLayoutScrollFlag_Y;
    b.boxes[1].extent = PrVec2{1000, 1000};
    prLayoutScrollerScrollBy(b.scroller, kChain, 2, px(30, 40), PrLayoutScrollerFlag_Chains, manualTime(0));
    CHECK(b.boxes[0].taken.x == 30);
    CHECK(b.boxes[0].taken.y == 0);
    CHECK(b.boxes[1].offset.x == 0);
    CHECK(b.boxes[1].offset.y == 40);
}

TEST_CASE("a key scrolls the first container with room its way, by a line, a page or to the end") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 0};
    b.boxes[1].extent = PrVec2{0, 500};
    PrLayoutUnit line = prLayoutUnitFromPx(40);
    CHECK(prLayoutScrollerKey(b.scroller, kChain, 2, PrLayoutScrollKey_Line, PrVec2{0, 1}, line, 0, manualTime(0)));
    CHECK(b.boxes[1].offset.y == 40);
    CHECK(prLayoutScrollerKey(b.scroller, kChain, 2, PrLayoutScrollKey_Page, PrVec2{0, 1}, line, 0, manualTime(0)));
    CHECK(b.boxes[1].offset.y == 100);
    CHECK(prLayoutScrollerKey(b.scroller, kChain, 2, PrLayoutScrollKey_End, PrVec2{0, 1}, line, 0, manualTime(0)));
    CHECK(b.boxes[1].offset.y == 500);
    CHECK_FALSE(prLayoutScrollerKey(b.scroller, kChain, 2, PrLayoutScrollKey_Line, PrVec2{0, 1}, line, 0,
        manualTime(0)));
    // A container without room that contains the axis keeps the key from those after it.
    b.boxes[1].offset = PrVec2{0, 0};
    b.boxes[0].chainAxes = PrLayoutScrollFlag_X;
    CHECK_FALSE(prLayoutScrollerKey(b.scroller, kChain, 2, PrLayoutScrollKey_Line, PrVec2{0, 1}, line, 0,
        manualTime(0)));
}

TEST_CASE("smooth scrolls add up from their targets and step to them, and an instant scroll stops one") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 1000};
    prLayoutScrollerScrollBy(b.scroller, kChain, 1, px(0, 40), PrLayoutScrollerFlag_Smooth, manualTime(0));
    prLayoutScrollerScrollBy(b.scroller, kChain, 1, px(0, 40), PrLayoutScrollerFlag_Smooth, manualTime(10));
    PrLayoutScrollVec target{};
    CHECK(prLayoutScrollerTarget(b.scroller, kChain[0], &target));
    CHECK(prLayoutScrollVecToPx(target).y == 80);
    CHECK(b.boxes[0].offset.y == 0);
    uint32_t arrivals = 0;
    auto arrived = [](void* PR_NULLABLE context, PrLayoutScrollLink) { ++*static_cast<uint32_t*>(context); };
    CHECK_FALSE(prLayoutScrollerStep(b.scroller, manualTime(10 + kPrLayoutSmoothScrollMaxTime), arrived, &arrivals));
    CHECK(b.boxes[0].offset.y == 80);
    CHECK(arrivals == 1);
    prLayoutScrollerScrollTo(b.scroller, kChain[0], scrollPx(0, 500), true, manualTime(0));
    CHECK(prLayoutScrollerScrolls(b.scroller, kChain[0]));
    prLayoutScrollerScrollTo(b.scroller, kChain[0], scrollPx(0, 10), false, manualTime(0));
    CHECK_FALSE(prLayoutScrollerRunning(b.scroller));
    CHECK(b.boxes[0].offset.y == 10);
}

TEST_CASE("a smooth scroll goes on from where the container is, so that what else moves it moves the target too") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 1000};
    prLayoutScrollerScrollTo(b.scroller, kChain[0], scrollPx(0, 400), true, manualTime(0));
    prLayoutScrollerStep(b.scroller, manualTime(100), nullptr, nullptr);
    float stepped = b.boxes[0].offset.y;
    CHECK(stepped > 0);
    CHECK(stepped < 400);
    // Scroll anchoring moves the container 30 px down, as content grows above what it shows.
    b.boxes[0].offset.y = stepped + 30;
    CHECK_FALSE(prLayoutScrollerStep(b.scroller, manualTime(kPrLayoutSmoothScrollMaxTime), nullptr, nullptr));
    CHECK(b.boxes[0].offset.y == 430);
}

TEST_CASE("a smooth scroll to an edge of the range keeps to it as the range changes") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 1000};
    PrLayoutUnit line = prLayoutUnitFromPx(40);
    PrLayoutScrollerFlags smooth = PrLayoutScrollerFlag_Smooth;
    CHECK(prLayoutScrollerKey(b.scroller, kChain, 1, PrLayoutScrollKey_End, PrVec2{0, 1}, line, smooth, manualTime(0)));
    prLayoutScrollerStep(b.scroller, manualTime(100), nullptr, nullptr);
    // The content grows as the container scrolls, as a virtual list learns the sizes of its items.
    b.boxes[0].extent.y = 1600;
    prLayoutScrollerStep(b.scroller, manualTime(200), nullptr, nullptr);
    b.boxes[0].extent.y = 1800;
    CHECK_FALSE(prLayoutScrollerStep(b.scroller, manualTime(kPrLayoutSmoothScrollMaxTime), nullptr, nullptr));
    CHECK(b.boxes[0].offset.y == 1800);
    // A scroll that ends short of the edge keeps its place.
    prLayoutScrollerScrollTo(b.scroller, kChain[0], scrollPx(0, 1000), true, manualTime(0));
    b.boxes[0].extent.y = 2400;
    CHECK_FALSE(prLayoutScrollerStep(b.scroller, manualTime(kPrLayoutSmoothScrollMaxTime), nullptr, nullptr));
    CHECK(b.boxes[0].offset.y == 1000);
}

TEST_CASE("a press on a scrollbar's track moves the thumb's center to it, and the drag goes on from there") {
    Boxes b;
    b.boxes[0].extent = PrVec2{0, 900};
    // A track of 100 px for a range of 900: each px of the track is 10 px of scroll, and the thumb's center is at 5.
    PrLayoutScrollbarHit hit{
        .axis = PrLayoutScrollFlag_Y,
        .part = PrLayoutScrollbarPart_TrackAfter,
        .perPx = 10,
        .thumbCenter = 5,
    };
    CHECK(prLayoutScrollerPressScrollbar(b.scroller, kChain[0], &hit, PrVec2{0, 25}, manualTime(0)));
    CHECK(b.boxes[0].offset.y == 200);
    prLayoutScrollerDragScrollbar(b.scroller, PrVec2{0, 35}, manualTime(0));
    CHECK(b.boxes[0].offset.y == 300);
    // The drag stops at the end of the range.
    prLayoutScrollerDragScrollbar(b.scroller, PrVec2{0, 500}, manualTime(0));
    CHECK(b.boxes[0].offset.y == 900);
    prLayoutScrollerReleaseScrollbar(b.scroller);
    CHECK_FALSE(prLayoutScrollerHeldScrollbar(b.scroller, nullptr, nullptr));
}

// Fingers: what one scrolls, what one drags, and what a tap presses and focuses.

#include "pr/app_pan.h"
#include "pr/layout_query.h"
#include "pr/ui.h"

#include "tools/harness/ui_fixture.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A scroller of 400 by 400 px over 400 by 2000, with a pressable and focusable box in it.
struct Scene {
    UiFixture f;
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode box = kPrLayoutNodeNone;
    PrUiFlags flags = 0;
    uint32_t clicks = 0;
    uint32_t cancels = 0;
    PrUiDrag drag{};

    Scene() {
        f.build = [this] {
            PrLayoutNode content = kPrLayoutNodeNone;
            scroller = f.scroller(f.root, 0, 0, 400, 400, 400, 2000, &content);
            box = f.box(content, 0, 0, 400, 1000, PrUiFlag_Pressable | PrUiFlag_Focusable | flags);
            clicks += prUiClicked(f.ui, box, 0) ? 1 : 0;
            prUiDrag(f.ui, box, 0, 0, &drag);
            cancels += drag.cancelled ? 1 : 0;
        };
        f.frame();
        f.frame();
    }

    float offset() const { return prLayoutUnitToPx(prLayoutUnitFromRaw64(prLayoutNodeScroll(f.tree, scroller).y)); }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a finger scrolls what it is on, and presses and focuses nothing") {
    Scene s;
    float slop = prAppPanOptionsDefault().slop;
    s.f.swipe(PrVec2{100, 300}, PrVec2{100, 200});
    CHECK(s.offset() == doctest::Approx(100 - slop));
    CHECK(s.cancels == 1);
    // The finger rests, and leaves the content where it is.
    s.f.frame(100);
    s.f.finger(PrAppEventKind_PointerUp, 100, 200);
    s.f.frame();
    s.f.frame(500);
    CHECK(s.offset() == doctest::Approx(100 - slop));
    CHECK(s.clicks == 0);
    CHECK(prUiFocus(s.f.ui) == kPrLayoutNodeNone);
    CHECK(!prUiOutput(s.f.ui).wantsFrame);
}

TEST_CASE("a flick coasts, asks for its frames, and rests at the end of the content") {
    Scene s;
    s.f.swipe(PrVec2{100, 350}, PrVec2{100, 150});
    s.f.finger(PrAppEventKind_PointerUp, 100, 150);
    s.f.frame();
    float lifted = s.offset();
    CHECK(prUiOutput(s.f.ui).wantsFrame);
    int frames = 0;
    while (prUiOutput(s.f.ui).wantsFrame && ++frames < 1000)
        s.f.frame();
    CHECK(s.offset() > lifted + 100);
    CHECK(frames < 1000);
    // A few more reach the end, where the coast stops though its speed is left.
    for (int i = 0; i < 6; ++i) {
        s.f.swipe(PrVec2{100, 350}, PrVec2{100, 40}, 5);
        s.f.finger(PrAppEventKind_PointerUp, 100, 40);
        s.f.frame();
    }
    CHECK(s.offset() == 1600);
    s.f.frame();
    s.f.frame();
    CHECK(!prUiOutput(s.f.ui).wantsFrame);
}

TEST_CASE("a tap clicks and focuses as the finger lifts, and one that stops a coast does neither") {
    Scene s;
    s.f.finger(PrAppEventKind_PointerDown, 100, 100);
    s.f.frame();
    CHECK(prUiFocus(s.f.ui) == kPrLayoutNodeNone);
    s.f.finger(PrAppEventKind_PointerUp, 100, 100);
    s.f.frame();
    CHECK(s.clicks == 1);
    CHECK(prUiFocus(s.f.ui) == s.box);
    s.f.swipe(PrVec2{100, 350}, PrVec2{100, 250});
    s.f.finger(PrAppEventKind_PointerUp, 100, 250);
    s.f.frame();
    s.f.frame();
    float at = s.offset();
    s.f.tap(100, 100);
    s.f.frame(0);
    s.f.frame(100);
    CHECK(s.offset() == at);
    CHECK(s.clicks == 1);
    s.f.tap(100, 100);
    s.f.frame();
    CHECK(s.clicks == 2);
}

TEST_CASE("a node that a finger drags keeps it along its axes, and lets it scroll along the others") {
    Scene s;
    s.flags = PrUiFlag_TouchDragY;
    s.f.frame();
    s.f.swipe(PrVec2{100, 300}, PrVec2{100, 200});
    CHECK(s.offset() == 0);
    CHECK(s.drag.active);
    CHECK(s.drag.position == PrVec2{100, 200});
    s.f.finger(PrAppEventKind_PointerUp, 100, 200);
    s.f.frame();
    CHECK(s.cancels == 0);
    s.flags = PrUiFlag_TouchDragX;
    s.f.frame();
    s.f.swipe(PrVec2{100, 300}, PrVec2{200, 290});
    CHECK(s.offset() == 0);
    CHECK(s.drag.active);
    s.f.finger(PrAppEventKind_PointerUp, 200, 290);
    s.f.frame();
    s.f.swipe(PrVec2{100, 300}, PrVec2{110, 200});
    CHECK(s.offset() > 0);
    CHECK(s.cancels == 1);
}

TEST_CASE("a finger drags what is along an axis that nothing around it scrolls") {
    Scene s;
    s.f.swipe(PrVec2{100, 100}, PrVec2{300, 100});
    CHECK(s.drag.active);
    CHECK(s.drag.position == PrVec2{300, 100});
    CHECK(s.offset() == 0);
}

TEST_CASE("a finger pans a node that takes the wheel") {
    UiFixture f;
    PrLayoutNode canvas = kPrLayoutNodeNone;
    PrVec2 panned{};
    f.build = [&] {
        canvas = f.box(f.root, 0, 0, 400, 400, PrUiFlag_Pressable | PrUiFlag_Wheel);
        PrVec2 delta{};
        prUiWheel(f.ui, canvas, &delta);
        panned.x += delta.x;
        panned.y += delta.y;
    };
    f.frame();
    f.swipe(PrVec2{200, 200}, PrVec2{100, 100});
    CHECK(panned.x > 80);
    CHECK(panned.x == panned.y);
    f.finger(PrAppEventKind_PointerUp, 100, 100);
    f.frame();
    float lifted = panned.x;
    f.frame();
    CHECK(panned.x > lifted);
}

TEST_CASE("a second finger presses nothing, and pans with the first") {
    Scene s;
    s.f.finger(PrAppEventKind_PointerDown, 100, 300);
    s.f.finger(PrAppEventKind_PointerDown, 200, 300, 1);
    s.f.frame();
    s.f.finger(PrAppEventKind_PointerUp, 200, 300, 1);
    s.f.frame();
    CHECK(s.clicks == 0);
    CHECK(s.drag.active);
    s.f.finger(PrAppEventKind_PointerDown, 200, 300, 1);
    s.f.finger(PrAppEventKind_PointerMove, 200, 200, 1);
    s.f.frame();
    CHECK(s.offset() == doctest::Approx(50 - prAppPanOptionsDefault().slop));
    CHECK(s.cancels == 1);
}

TEST_CASE("the user's wheel, and a scroll by the program, end a coast") {
    Scene s;
    auto flick = [&] {
        s.f.swipe(PrVec2{100, 350}, PrVec2{100, 250});
        s.f.finger(PrAppEventKind_PointerUp, 100, 250);
        s.f.frame();
        s.f.frame();
    };
    flick();
    s.f.wheel(100, 100, 0, 1);
    s.f.frame(0);
    float at = s.offset();
    s.f.frame(100);
    CHECK(s.offset() == at);
    flick();
    prUiScrollTo(s.f.ui, s.scroller, prLayoutScrollVecFromPx(PrDVec2{0, 40}), PrUiScrollBehavior_Instant);
    s.f.frame(100);
    CHECK(s.offset() == 40);
}

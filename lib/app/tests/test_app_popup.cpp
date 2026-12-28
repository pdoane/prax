// Popup placement: the side and the alignment against the anchor, and the adjustments that keep a popup on its display.

#include "pr/app.h"

#include "app/src/app_popup.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The work area of the tests: a display of 200 by 100.
constexpr PrRect kWork{0, 0, 200, 100};

// Returns true if two rectangles are equal.
bool same(PrRect a, PrRect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a popup goes on its side of the anchor, its gap apart, aligned at the start, the center or the end") {
    PrRect anchor{40, 10, 80, 20};
    PrAppPopupPlacement below{.side = PrAppPopupSide_Below};
    CHECK(same(appPopupPlace(below, anchor, PrVec2{30, 20}, kWork), PrRect{40, 20, 70, 40}));
    below.align = PrAppPopupAlign_End;
    CHECK(same(appPopupPlace(below, anchor, PrVec2{30, 20}, kWork), PrRect{50, 20, 80, 40}));
    below.align = PrAppPopupAlign_Center;
    below.gap = 2;
    CHECK(same(appPopupPlace(below, anchor, PrVec2{30, 20}, kWork), PrRect{45, 22, 75, 42}));
    PrAppPopupPlacement above{.side = PrAppPopupSide_Above, .gap = 2};
    CHECK(same(appPopupPlace(above, PrRect{40, 50, 80, 60}, PrVec2{30, 20}, kWork), PrRect{40, 28, 70, 48}));
    PrAppPopupPlacement after{.side = PrAppPopupSide_After};
    CHECK(same(appPopupPlace(after, anchor, PrVec2{30, 20}, kWork), PrRect{80, 10, 110, 30}));
    // A right-to-left layout puts After to the left and the start at the right, the gap still apart from the anchor.
    after.direction = PrAppLayoutDirection_RightToLeft;
    after.gap = 4;
    CHECK(same(appPopupPlace(after, anchor, PrVec2{30, 20}, kWork), PrRect{6, 10, 36, 30}));
    PrAppPopupPlacement rtl{.direction = PrAppLayoutDirection_RightToLeft};
    CHECK(same(appPopupPlace(rtl, anchor, PrVec2{30, 20}, kWork), PrRect{50, 20, 80, 40}));
}

TEST_CASE("a popup that leaves the work area flips, then slides, then shrinks, as far as its adjustments allow") {
    PrRect anchor{40, 70, 80, 80};
    PrAppPopupPlacement placement{.side = PrAppPopupSide_Below};
    CHECK(same(appPopupPlace(placement, anchor, PrVec2{30, 30}, kWork), PrRect{40, 80, 70, 110}));
    placement.adjust = PrAppPopupAdjustFlag_Flip;
    CHECK(same(appPopupPlace(placement, anchor, PrVec2{30, 30}, kWork), PrRect{40, 40, 70, 70}));
    // A popup taller than either side's room slides to the work area's edge.
    placement.adjust = PrAppPopupAdjustFlag_Flip | PrAppPopupAdjustFlag_Slide;
    CHECK(same(appPopupPlace(placement, anchor, PrVec2{30, 75}, kWork), PrRect{40, 25, 70, 100}));
    // A popup taller than the work area shrinks to it.
    placement.adjust = PrAppPopupAdjustFlag_Slide | PrAppPopupAdjustFlag_Resize;
    CHECK(same(appPopupPlace(placement, anchor, PrVec2{30, 150}, kWork), PrRect{40, 0, 70, 100}));
}

TEST_CASE("a popup flips by its side's axis alone, and slides along the other") {
    // Below the anchor, the popup runs past the bottom and the right. Above it, it fits vertically, so it flips there
    // and slides left.
    PrRect anchor{180, 70, 200, 80};
    PrAppPopupPlacement placement{
        .side = PrAppPopupSide_Below,
        .adjust = PrAppPopupAdjustFlag_Flip | PrAppPopupAdjustFlag_Slide,
    };
    CHECK(same(appPopupPlace(placement, anchor, PrVec2{40, 30}, kWork), PrRect{160, 40, 200, 70}));
    // The gap keeps the popup apart from the anchor on the side that it flips to.
    placement.gap = 4;
    CHECK(same(appPopupPlace(placement, anchor, PrVec2{40, 30}, kWork), PrRect{160, 36, 200, 66}));
}

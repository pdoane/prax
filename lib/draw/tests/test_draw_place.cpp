#include "pr/draw_place.h"
#include "pr/float.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

bool near(double a, double b) {
    return prF64Abs(a - b) <= 1e-3;
}

PrDrawTransform transformOf(PrDAffine2 affine, PrDrawSnapFlags snap) {
    return PrDrawTransform{.affine = affine, .snap = snap};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a place composes the transforms from the root, snapping them as a renderer does") {
    PrDrawPlace place = prDrawPlaceFromDAffine2(prDAffine2FromAffine2(prAffine2Scale(PrVec2{1.5f, 1.5f})));
    // At a pixel ratio of 1.5, a snapped origin at 0.3 lands on the target pixel at 0.
    PrDrawTransform origin = transformOf(prDAffine2Translate(0.3, 0.3), PrDrawSnapFlag_X | PrDrawSnapFlag_Y);
    PrDrawPlace inside = prDrawPlacePush(&place, &origin);
    CHECK(near(inside.transform.e, 0));
    // A transform that snaps apart moves the place, and leaves the snap space where it was.
    PrDrawTransform apart = transformOf(prDAffine2Translate(4, 0), PrDrawSnapFlag_Apart);
    PrDrawPlace moved = prDrawPlacePush(&inside, &apart);
    CHECK(near(moved.transform.e, 6));
    CHECK(near(moved.snap.e, 0));
    moved = prDrawPlaceMoved(&moved, PrDVec2{2, 0});
    CHECK(near(moved.transform.e, 9));
    CHECK(!moved.degenerate);
}

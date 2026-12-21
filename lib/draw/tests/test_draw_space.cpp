#include "pr/float.h"
#include "pr/vec.h"

#include "draw/src/draw_space.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

bool near(float a, float b, float within = 1e-3f) {
    return prF32Abs(a - b) <= within;
}

// A rectangle whose edges lie between target pixels at a pixel ratio of 1.5.
constexpr PrRect kSnapRect{0.3f, 0.3f, 10.3f, 10.3f};

// The space of a pixel ratio of 1.5.
DrawSpace ratioSpace() {
    return drawSpaceFromDAffine2(prDAffine2FromAffine2(prAffine2Scale(PrVec2{1.5f, 1.5f})));
}

PrDrawTransform transformOf(PrDAffine2 affine, PrDrawSnapFlags snap = 0) {
    return PrDrawTransform{.affine = affine, .snap = snap};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a space is degenerate as the transforms compose, and stays so inside") {
    DrawSpace root = drawSpaceFromDAffine2(prDAffine2FromAffine2(prAffine2Identity()));
    CHECK(!root.degenerate);
    PrDrawTransform tinyScale = transformOf(prDAffine2FromAffine2(prAffine2Scale(PrVec2{1e-30f, 1e-30f})));
    DrawSpace tiny = drawSpacePush(&root, &tinyScale);
    CHECK(!tiny.degenerate);
    // Each transform is invertible, and their composition underflows to nothing.
    DrawSpace under = drawSpacePush(&tiny, &tinyScale);
    CHECK(under.degenerate);
    PrDrawTransform huge = transformOf(prDAffine2FromAffine2(prAffine2Scale(PrVec2{1e30f, 1e30f})));
    CHECK(drawSpacePush(&under, &huge).degenerate);
    PrDrawTransform flat = transformOf(PrDAffine2{1, 2, 2, 4, 0, 0});
    CHECK(drawSpacePush(&root, &flat).degenerate);
    // A move that is not finite collapses, and one inside a degenerate space stays degenerate.
    CHECK(drawSpaceMoved(&root, PrDVec2{1e300, 0}).degenerate);
    CHECK(drawSpaceMoved(&under, PrDVec2{1, 0}).degenerate);
}

TEST_CASE("snapped edges round to target pixels where they land, apart from a transform pushed apart") {
    // At 1.5 target pixels per unit, 0.3 lands at 0.45 and rounds to 0, and 10.3 lands at 15.45 and rounds to 15.
    DrawSpace space = ratioSpace();
    PrRect r = drawSpaceSnapRect(&space, kSnapRect);
    CHECK(near(r.left, 0));
    CHECK(near(r.right, 10));
    // Inside a translation by 0.2 pushed apart, the edges round where they would lie without it, and then move with it.
    PrDrawTransform apart = transformOf(prDAffine2Translate(0.2, 0), PrDrawSnapFlag_Apart);
    DrawSpace inside = drawSpacePush(&space, &apart);
    r = drawSpaceSnapRect(&inside, kSnapRect);
    CHECK(near(r.left, 0));
    CHECK(near(r.right, 10));
    // Without Apart, the edges round where the translation puts them: 0.5 lands at 0.75 and rounds to 1.
    PrDrawTransform moved = transformOf(prDAffine2Translate(0.2, 0));
    inside = drawSpacePush(&space, &moved);
    r = drawSpaceSnapRect(&inside, kSnapRect);
    CHECK(near((r.left + 0.2f) * 1.5f, 1));
    // A rotated space rounds nothing.
    DrawSpace turned = drawSpaceFromDAffine2(prDAffine2FromAffine2(prAffine2Rotate(0.5f)));
    r = drawSpaceSnapRect(&turned, kSnapRect);
    CHECK(r.left == kSnapRect.left);
    CHECK(r.right == kSnapRect.right);
}

TEST_CASE("a transform's snapped origin and rectangle land on target pixels") {
    DrawSpace space = ratioSpace();
    // The origin at 0.3 lands at 0.45 and rounds to 0.
    PrDrawTransform origin = transformOf(prDAffine2Translate(0.3, 0.3), PrDrawSnapFlag_X | PrDrawSnapFlag_Y);
    DrawSpace inside = drawSpacePush(&space, &origin);
    CHECK(near(float(inside.daffine.e), 0));
    CHECK(near(float(inside.daffine.f), 0));
    // A rectangle of 10 by 10 from 0.3 spans 0.45 to 15.45, which rounds to 0 to 15: its scale stretches to fill them.
    PrDrawTransform rect = transformOf(prDAffine2Translate(0.3, 0.3), PrDrawSnapFlag_Rect);
    rect.snapExtent = PrVec2{10, 10};
    inside = drawSpacePush(&space, &rect);
    CHECK(near(float(inside.daffine.e), 0));
    CHECK(near(float(inside.daffine.a * 10), 15));
}

TEST_CASE("the outer edges of a snapped border round to target pixels, and each side is whole target pixels wide") {
    // At 1.5 target pixels per unit, an outer edge at 11 lands at 16.5 and rounds to 17. A side of 0.66666 units is
    // just under one target pixel wide, like a 1px border after layout. Its inner edge would land at 17.4999 and round
    // to 17 too, so the side keeps a width of one target pixel instead. A side of 2 units is 3 target pixels, and a
    // side of 0.1 units is one target pixel.
    PrDrawBorder border{};
    border.shape.rect = PrRect{11, 11, 31, 25};
    const float widths[PrRectSide_Count] = {0.66666f, 2, 0.1f, 0};
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        border.sides[side].width = widths[side];
        border.sides[side].style = PrDrawBorderStyle_Solid;
        border.sides[side].color = prColor16FromColor(PrColor{1, 1, 1, 1});
    }
    DrawSpace space = ratioSpace();
    PrDrawBorder played = drawSpaceSnapBorder(&space, &border);
    CHECK(near(played.shape.rect.top * 1.5f, 17));
    CHECK(near(played.shape.rect.left * 1.5f, 17));
    CHECK(near(played.sides[PrRectSide_Top].width * 1.5f, 1));
    CHECK(near(played.sides[PrRectSide_Right].width * 1.5f, 3));
    CHECK(near(played.sides[PrRectSide_Bottom].width * 1.5f, 1));
    CHECK(played.sides[PrRectSide_Left].width == 0);
}

TEST_CASE("an image brush's tile snaps at its start, and at its far edge along an axis that pads") {
    PrDrawBrush brush{};
    brush.kind = PrDrawBrushKind_Image;
    brush.transform = prAffine2Identity();
    brush.opacity = 1;
    brush.image.tiles.tile = kSnapRect;
    brush.image.tiles.y = PrDrawExtend_Repeat;
    DrawSpace space = ratioSpace();
    PrRect tile = drawSpaceSnapTile(&space, &brush);
    CHECK(near(tile.left, 0));
    CHECK(near(tile.right, 10));
    CHECK(near(tile.top, 0));
    CHECK(near(tile.bottom, 10));
    // Along x it pads, so its far edge rounds: 10.3 lands at 15.45, then rounds to 15. Along y it repeats, so it keeps
    // its size from the rounded start.
    brush.image.tiles.tile = PrRect{0.3f, 0.3f, 10.5f, 10.5f};
    tile = drawSpaceSnapTile(&space, &brush);
    CHECK(near(tile.right * 1.5f, 16));
    CHECK(near(tile.bottom, 10.2f));
    // A brush in another space, or turned by other than quarter turns, keeps its tile.
    brush.space = PrDrawBrushSpace_Target;
    tile = drawSpaceSnapTile(&space, &brush);
    CHECK(tile.left == 0.3f);
    brush.space = PrDrawBrushSpace_User;
    brush.transform = prAffine2Scale(PrVec2{2, 2});
    tile = drawSpaceSnapTile(&space, &brush);
    CHECK(tile.left == 0.3f);
}

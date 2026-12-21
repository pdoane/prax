#include "pr/draw.h"
#include "pr/float.h"
#include "pr/vec.h"

#include "draw/src/draw_bounds.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawCApi(void);

namespace pr_impl {

namespace {

constexpr double kPi = 3.14159265358979;

bool near(float a, float b, float within = 1e-3f) {
    return prF32Abs(a - b) <= within;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestDrawCApi() == 0);
}

TEST_CASE("a source is valid if it names an object of its kind over a rect with area") {
    PrTextureView view{.texture = PrGpuTexture{7}, .alpha = PrTextureAlpha_Straight, .extent = {4, 4}};
    PrTexture* handle = prTextureCreate(nullptr, &view, 0);
    PrDrawSource texture = prDrawSourceTexture(handle, PrRect{0, 0, 4, 4}, PrTextureOrientationFlag_FlipX);
    CHECK(texture.kind == PrDrawSourceKind_Texture);
    CHECK(texture.texture == handle);
    CHECK(texture.orientation == PrTextureOrientationFlag_FlipX);
    CHECK(prDrawSourceIsValid(texture));
    texture.rect = PrRect{0, 0, 0, 4};
    CHECK(!prDrawSourceIsValid(texture));
    CHECK(!prDrawSourceIsValid(PrDrawSource{}));
    prTextureRelease(handle);
}

TEST_CASE("an upright image brush shows the stored texels turned as the orientation of the image says") {
    // A quarter turn clockwise, as EXIF's orientation 6 says, of an image of 2 by 1 stored texels in a slot at (40, 8),
    // shown as 1 by 2 texels.
    PrTextureOrientationFlags orientation = PrTextureOrientationFlag_Transpose | PrTextureOrientationFlag_FlipX;
    PrRect region{40, 8, 42, 9};
    PrTextureView view{.texture = PrGpuTexture{7}, .extent = {256, 256}};
    PrTexture* handle = prTextureCreate(nullptr, &view, 0);
    PrDrawSource source = prDrawSourceTexture(handle, PrRect{40, 8, 41, 10}, orientation);
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{10, 20, 20, 40}, PrDrawSampling_Linear);
    prDrawBrushImageUpright(&brush, orientation, region);
    CHECK(brush.image.source.rect.left == 40.0f);
    CHECK(brush.image.source.rect.right == 42.0f);
    CHECK(brush.image.source.rect.top == 8.0f);
    CHECK(brush.image.source.rect.bottom == 9.0f);
    CHECK(brush.image.source.orientation == 0);
    // The tile spans the stored texels, and the transform turns it onto the destination: the left texel shows on top,
    // and the right one below it.
    const PrRect& tile = brush.image.tiles.tile;
    PrVec2 left = prAffine2MapPoint(brush.transform,
        PrVec2{tile.left + (tile.right - tile.left) / 4, tile.top + (tile.bottom - tile.top) / 2});
    PrVec2 right = prAffine2MapPoint(brush.transform,
        PrVec2{tile.left + (tile.right - tile.left) * 3 / 4, tile.top + (tile.bottom - tile.top) / 2});
    CHECK(left.x == doctest::Approx(15));
    CHECK(left.y == doctest::Approx(25));
    CHECK(right.x == doctest::Approx(15));
    CHECK(right.y == doctest::Approx(35));
    // Any other brush, or no orientation, stays as it is.
    PrDrawBrush plain = prDrawBrushImage(source, PrRect{10, 20, 20, 40}, PrDrawSampling_Linear);
    prDrawBrushImageUpright(&plain, 0, region);
    CHECK(plain.image.source.rect.bottom == 10.0f);
    prTextureRelease(handle);
}

TEST_CASE("a layer is recorded if it has an effect, and is a backdrop root if it has one past its projection") {
    PrDrawLayer layer = prDrawLayerDefault();
    CHECK(!prDrawLayerIsLayer(&layer));
    CHECK(!prDrawLayerIsBackdropRoot(&layer));
    layer.isolated = true;
    CHECK(prDrawLayerIsLayer(&layer));
    CHECK(!prDrawLayerIsBackdropRoot(&layer));
    PrMatrix4 projection = prMatrix4Identity();
    layer = prDrawLayerDefault();
    layer.projection = &projection;
    CHECK(prDrawLayerIsLayer(&layer));
    CHECK(!prDrawLayerIsBackdropRoot(&layer));
    layer.opacity = 0.5f;
    CHECK(prDrawLayerIsBackdropRoot(&layer));
    layer = prDrawLayerDefault();
    layer.space = PrColorSpace_SrgbLinear;
    CHECK(prDrawLayerIsBackdropRoot(&layer));
    CHECK(prDrawCompositeIsUnbounded(PrDrawComposite_Copy));
    CHECK(!prDrawCompositeIsUnbounded(PrDrawComposite_SourceAtop));
}

TEST_CASE("a stroke's reach is a multiple of its width, twice as far when aligned") {
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 4;
    stroke.shape.miterLimit = 3;
    stroke.shape.join = PrPathJoin_Round;
    CHECK(drawStrokeReach(&stroke) == doctest::Approx(2));
    stroke.shape.join = PrPathJoin_Miter;
    CHECK(drawStrokeReach(&stroke) == doctest::Approx(6));
    stroke.align = PrDrawStrokeAlign_Outside;
    CHECK(drawStrokeReach(&stroke) == doctest::Approx(12));
}

TEST_CASE("fill bounds exclude the stroke and hold an ellipse and a path's arcs") {
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{50, 50}, PrVec2{10, 20});
    PrRect bounds = drawGeometryBounds(&ellipse);
    CHECK(near(bounds.left, 40));
    CHECK(near(bounds.top, 30));
    CHECK(near(bounds.right, 60));
    CHECK(near(bounds.bottom, 70));
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 2;
    stroke.shape.join = PrPathJoin_Round;
    PrRect stroked = drawShapeBounds(&ellipse, &stroke);
    CHECK(near(stroked.left, 39));
    CHECK(near(stroked.bottom, 71));
    // A quarter of a ring, clockwise from +x, lies in one quadrant.
    PrPath* path = prPathCreate();
    prPathAddSector(path, PrVec2{0, 0}, 5, 10, 0, float(kPi / 2));
    PrDrawGeometry sector = prDrawGeometryPath(path, PrPathFillRule_NonZero);
    bounds = drawGeometryBounds(&sector);
    CHECK(near(bounds.left, 0));
    CHECK(near(bounds.top, 0));
    CHECK(near(bounds.right, 10));
    CHECK(near(bounds.bottom, 10));
    prPathDestroy(path);
}

TEST_CASE("a shadow's bounds reach four sigmas and its spread past its offset caster, in target pixels if non-scaling") {
    CHECK(prDrawBlurReach(2) == 8);
    CHECK(prDrawBlurReach(-1) == 0);
    PrDrawShadow shadow{.shape = {.rect = {0, 0, 10, 10}}, .offset = {5, 0}, .sigma = 1, .spread = 2};
    float reach = -1;
    PrRect bounds = drawShadowBounds(&shadow, &reach);
    // A drop shadow paints nowhere near where its caster lies unmoved.
    CHECK(reach == 0);
    CHECK(near(bounds.left, -1));
    CHECK(near(bounds.right, 21));
    shadow.nonScaling = true;
    bounds = drawShadowBounds(&shadow, &reach);
    CHECK(near(bounds.right, 10));
    CHECK(near(reach, 11));
    shadow.kind = PrDrawShadowKind_Inner;
    bounds = drawShadowBounds(&shadow, &reach);
    CHECK(near(bounds.right, 10));
    CHECK(reach == 0);
}

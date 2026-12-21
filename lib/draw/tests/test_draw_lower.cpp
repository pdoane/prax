#include "pr/array.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/image_process.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/path_rasterizer.h"
#include "pr/vec.h"

#include "draw/src/draw_border.h"
#include "draw/src/draw_layers.h"
#include "draw/src/draw_lower.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

constexpr double kPi = 3.14159265358979;

// Returns the area that a nonzero or evenodd fill of the path covers within 128 by 128, measured at four times that
// resolution.
double areaOf(const PrPath* path, PrPathFillRule rule = PrPathFillRule_NonZero) {
    constexpr uint32_t kScale = 4;
    constexpr uint32_t kSize = 128 * kScale;
    Array<uint8_t> coverage(kSize * kSize);
    PrPixels mask{coverage.data(), kSize, {kSize, kSize}};
    PrPathRasterizer* rasterizer = prPathRasterizerCreate();
    PrPathPolyline polyline{};
    PrAffine2 scale = prAffine2Scale(PrVec2{float(kScale), float(kScale)});
    prPathFlatten(path, scale, 0.05f, PrPathFlattening_Balanced, &polyline);
    prPathRasterizerFill(rasterizer, &polyline, rule, PrPathCoverage_Area, PrIVec2{0, 0}, mask);
    prPathPolylineReset(&polyline);
    prPathRasterizerDestroy(rasterizer);
    double sum = 0;
    for (uint8_t c : coverage)
        sum += c / 255.0;
    return sum / (kScale * kScale);
}

double areaOf(const PrPathPolyline& polyline, PrPathFillRule rule = PrPathFillRule_NonZero) {
    PrPath* path = prPathCreate();
    prPathAddPolyline(path, &polyline, prAffine2Identity());
    double area = areaOf(path, rule);
    prPathDestroy(path);
    return area;
}

// Returns the default brush of `kind` over `stops`.
PrDrawBrush brushOf(PrDrawBrushKind kind, const PrDrawColorStop* PR_NULLABLE stops, uint32_t count) {
    PrDrawBrush brush = prDrawBrushDefault(kind);
    brush.stops = stops;
    brush.stopCount = count;
    return brush;
}

bool near(float a, float b, float within = 1e-3f) {
    return prF32Abs(a - b) <= within;
}

bool nearRect(PrRect a, PrRect b) {
    return near(a.left, b.left) && near(a.top, b.top) && near(a.right, b.right) && near(a.bottom, b.bottom);
}

bool sameRect(PrRect a, PrRect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// Collects a border's pieces: the area that each shape covers, and its side and color.
struct Pieces {
    Array<double> areas;
    Array<DrawBorderPiece> pieces;
};

void collect(void* context, const DrawBorderPiece* piece, const PrPathPolyline* shape) {
    Pieces& p = *static_cast<Pieces*>(context);
    p.pieces.push(*piece);
    p.areas.push(areaOf(*shape, piece->rule));
}

// Returns the border analysed.
DrawBorderShape analyzed(const PrDrawBorder& border) {
    DrawBorderShape shape{};
    drawBorderAnalyze(&border, &shape);
    return shape;
}

// Lowers the border into pieces, as drawBorderLower does.
void lower(const PrDrawBorder& border, float tolerance, DrawBorderEmitFn emit, void* context) {
    drawBorderLower(analyzed(border), tolerance, emit, context);
}

// Writes the ramp's colors in sRGB at each of `count` points of its parameter, in [-1, 2].
void rampAt(const PrDrawBrush* brush, PrColor color, const float* at, uint32_t count, PrColor* out) {
    Array<PrDrawRampPiece> pieces(prDrawGradientRampMaxPieces(brush->stopCount));
    Array<PrColor> colors(prDrawGradientRampMaxColors(brush->stopCount, 1024));
    pieces.resize(uint32_t(prDrawGradientRamp(brush, color, PrColorSpace_Srgb, 1024, pieces.data(), colors.data())));
    for (uint32_t i = 0; i < count; ++i)
        out[i] = prDrawRampColor(&pieces[prDrawRampPieceAt(pieces.data(), pieces.count(), at[i], 0)], colors.data(), at[i]);
}

// Writes the ramp's colors in sRGB at `count` even steps of its parameter from 0 to 1.
void evenRamp(const PrDrawBrush* brush, PrColor color, uint32_t count, PrColor* out) {
    Array<float> at(count);
    for (uint32_t i = 0; i < count; ++i)
        at[i] = float(i) / float(count - 1);
    rampAt(brush, color, at.data(), count, out);
}

// Returns true if a wedge's quarter keeps the whole of itself, or none of it.
bool keepsWhole(const PrDrawPlanWedge& wedge, uint32_t corner) {
    const float* l = wedge.lines[corner];
    return l[0] == 0 && l[1] == 0 && l[2] > 0;
}

bool keepsNone(const PrDrawPlanWedge& wedge, uint32_t corner) {
    const float* l = wedge.lines[corner];
    return l[0] == 0 && l[1] == 0 && l[2] < 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a geometry's path follows its kind, and a rect of no area keeps its sides") {
    PrPath* path = prPathCreate();
    PrDrawGeometry rect{.kind = PrDrawGeometryKind_Rect, .rect = PrRect{10, 10, 30, 10}};
    prDrawGeometryToPath(&rect, path);
    CHECK(prPathVerbCount(path) == 5);
    CHECK(sameRect(prPathBounds(path), PrRect{10, 10, 30, 10}));
    prPathClear(path);
    rect.rect = PrRect{10, 20, 50, 60};
    prDrawGeometryToPath(&rect, path);
    CHECK(areaOf(path) == doctest::Approx(40 * 40).epsilon(0.002));
    // A line is its segment.
    PrDrawGeometry line = prDrawGeometryLine(PrVec2{0, 0}, PrVec2{10, 0});
    prPathClear(path);
    prDrawGeometryToPath(&line, path);
    CHECK(prPathVerbCount(path) == 2);
    // A polyline keeps its contours, closed and open.
    PrPathPolyline polyline{};
    prPathPolylineMoveTo(&polyline, PrVec2{0, 0});
    prPathPolylineLineTo(&polyline, PrVec2{20, 0});
    prPathPolylineLineTo(&polyline, PrVec2{20, 20});
    prPathPolylineClose(&polyline);
    PrDrawGeometry lines{.kind = PrDrawGeometryKind_Polyline, .polyline = &polyline};
    prPathClear(path);
    prDrawGeometryToPath(&lines, path);
    CHECK(areaOf(path) == doctest::Approx(200).epsilon(0.01));
    prPathPolylineReset(&polyline);
    prPathDestroy(path);
}

TEST_CASE("a brush maps from target pixels through the space it names") {
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, nullptr, 0);
    const PrAffine2 doubled = prAffine2Scale(PrVec2{2, 2});
    const PrAffine2 identity = prAffine2Identity();
    PrAffine2 back{};
    REQUIRE(drawBrushFromTarget(&brush, doubled, identity, PrRect{}, &back));
    CHECK(near(prAffine2MapPoint(back, PrVec2{20, 40}).x, 10));
    // An ObjectBounds brush's unit square spans the bounds, and bounds of no area map nothing.
    brush.space = PrDrawBrushSpace_ObjectBounds;
    REQUIRE(drawBrushFromTarget(&brush, doubled, identity, PrRect{10, 10, 20, 30}, &back));
    PrVec2 unit = prAffine2MapPoint(back, PrVec2{40, 60});
    CHECK(near(unit.x, 1));
    CHECK(near(unit.y, 1));
    CHECK(!drawBrushFromTarget(&brush, doubled, identity, PrRect{10, 10, 10, 30}, &back));
    // A Target brush ignores the transform, and maps through the target's space.
    brush.space = PrDrawBrushSpace_Target;
    REQUIRE(drawBrushFromTarget(&brush, doubled, identity, PrRect{}, &back));
    CHECK(near(prAffine2MapPoint(back, PrVec2{20, 40}).x, 20));
    REQUIRE(drawBrushFromTarget(&brush, doubled, prAffine2Translate(PrVec2{-5, 0}), PrRect{}, &back));
    CHECK(near(prAffine2MapPoint(back, PrVec2{20, 40}).x, 25));
}

TEST_CASE("gradient parameters follow each kind's geometry") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{0, 0, 0, 1}},
        {.offset = 1, .color = PrColor{1, 1, 1, 1}},
    };
    PrDrawBrush linear = brushOf(PrDrawBrushKind_Linear, stops, 2);
    linear.linear.start = PrVec2{10, 0};
    linear.linear.end = PrVec2{20, 0};
    float t = 0;
    REQUIRE(prDrawGradientParameter(&linear, PrVec2{15, 99}, &t));
    CHECK(near(t, 0.5f));
    linear.linear.end = linear.linear.start;
    CHECK(!prDrawGradientParameter(&linear, PrVec2{15, 0}, &t));

    PrDrawBrush radial = brushOf(PrDrawBrushKind_Radial, stops, 2);
    radial.radial.end = PrVec2{0, 0};
    radial.radial.endRadius = 10;
    radial.radial.start = PrVec2{0, 0};
    radial.radial.startRadius = 0;
    REQUIRE(prDrawGradientParameter(&radial, PrVec2{3, 4}, &t));
    CHECK(near(t, 0.5f));
    // A cone between two circles paints nothing outside the cone.
    radial.radial.start = PrVec2{-50, 0};
    radial.radial.startRadius = 5;
    CHECK(!prDrawGradientParameter(&radial, PrVec2{-50, 40}, &t));

    PrDrawBrush conic = brushOf(PrDrawBrushKind_Conic, stops, 2);
    conic.conic.center = PrVec2{0, 0};
    conic.conic.angle = 0;
    REQUIRE(prDrawGradientParameter(&conic, PrVec2{0, 5}, &t));
    CHECK(near(t, 0.25f));

    PrDrawBrush diamond = brushOf(PrDrawBrushKind_Diamond, stops, 2);
    diamond.diamond.center = PrVec2{0, 0};
    diamond.diamond.radii = PrVec2{10, 20};
    REQUIRE(prDrawGradientParameter(&diamond, PrVec2{5, -10}, &t));
    CHECK(near(t, 1));
}

TEST_CASE("extending maps the parameter back into the unit interval, except for None") {
    auto extended = [](PrDrawExtend extend, float t) {
        REQUIRE(prDrawGradientExtend(extend, &t));
        return t;
    };
    CHECK(near(extended(PrDrawExtend_Pad, 1.4f), 1.4f));
    CHECK(near(extended(PrDrawExtend_Pad, 5), 2));
    CHECK(near(extended(PrDrawExtend_Pad, -5), -1));
    CHECK(near(extended(PrDrawExtend_Repeat, 1.25f), 0.25f));
    CHECK(near(extended(PrDrawExtend_Repeat, -0.25f), 0.75f));
    CHECK(near(extended(PrDrawExtend_Reflect, 1.25f), 0.75f));
    CHECK(near(extended(PrDrawExtend_Reflect, -0.25f), 0.25f));
    CHECK(near(extended(PrDrawExtend_None, 0.5f), 0.5f));
    float t = 1.25f;
    CHECK(!prDrawGradientExtend(PrDrawExtend_None, &t));
    t = -0.25f;
    CHECK(!prDrawGradientExtend(PrDrawExtend_None, &t));
}

TEST_CASE("a ramp finds the piece that holds a point among any number of pieces") {
    // A thousand hard stops within a hundredth of the parameter.
    Array<PrDrawColorStop> stops(1000);
    for (uint32_t i = 0; i < 1000; ++i) {
        PrColor color = (i / 2) % 2 == 0 ? PrColor{1, 0, 0, 1} : PrColor{0, 0, 1, 1};
        stops[i] = PrDrawColorStop{.offset = 0.5f + 0.01f * float(i / 2) / 500, .color = prColor16FromColor(color)};
    }
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, stops.data(), 1000);
    Array<PrDrawRampPiece> pieces(prDrawGradientRampMaxPieces(1000));
    Array<PrColor> colors(prDrawGradientRampMaxColors(1000, 256));
    PrColor white{1, 1, 1, 1};
    uint32_t count = prDrawGradientRamp(&brush, white, PrColorSpace_Srgb, 256, pieces.data(), colors.data());
    uint32_t wrong = 0;
    for (uint32_t i = 0; i <= 30000; ++i) {
        float t = -1 + 3 * float(i) / 30000;
        uint32_t k = 0;
        while (t > pieces[k].end || (t == pieces[k].end && t < 1))
            ++k;
        wrong += prDrawRampPieceAt(pieces.data(), count, t, 0) != k || prDrawRampPieceAt(pieces.data(), count, t, k) != k;
    }
    CHECK(wrong == 0);
}

TEST_CASE("a ramp's pieces meet at its stops, and a piece that mixes linearly is its two ends") {
    PrDrawColorStop stops[] = {
        {.offset = 0.25f, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{0, 0, 1, 1}},
        {.offset = 0.75f, .color = PrColor{0, 1, 0, 1}},
    };
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, stops, 4);
    PrDrawRampPiece pieces[7];
    Array<PrColor> colors(prDrawGradientRampMaxColors(4, 1024));
    REQUIRE(prDrawGradientRamp(&brush, PrColor{1, 1, 1, 1}, PrColorSpace_Srgb, 1024, pieces, colors.data()) == 6);
    // Red before 0, before the first stop and from it to the hard stop, blue to green, then green to 1 and past it.
    CHECK(pieces[0].start == -1.0f);
    CHECK(pieces[0].end == 0.0f);
    CHECK(pieces[1].start == 0.0f);
    CHECK(pieces[1].end == 0.25f);
    CHECK(pieces[1].count == 1);
    CHECK(pieces[2].end == 0.5f);
    CHECK(pieces[2].count == 1);
    CHECK(pieces[3].start == 0.5f);
    CHECK(pieces[3].count == 2);
    CHECK(pieces[4].end == 1.0f);
    CHECK(pieces[5].end == 2.0f);
    CHECK(pieces[5].first + pieces[5].count == 7);

    // The hard stop is exact on both sides: the later color at its offset, and only the earlier just before it, at the
    // float just below 0.5.
    float before = 0x1.fffffep-2f;
    PrColor red = prDrawRampColor(&pieces[prDrawRampPieceAt(pieces, 6, before, 0)], colors.data(), before);
    PrColor blue = prDrawRampColor(&pieces[prDrawRampPieceAt(pieces, 6, 0.5f, 0)], colors.data(), 0.5f);
    CHECK(red.r == 1.0f);
    CHECK(red.b == 0.0f);
    CHECK(blue.b == 1.0f);
    CHECK(blue.r == 0.0f);
    PrColor middle = prDrawRampColor(&pieces[prDrawRampPieceAt(pieces, 6, 0.625f, 4)], colors.data(), 0.625f);
    CHECK(near(middle.b, 0.5f));
    CHECK(near(middle.g, 0.5f));
}

TEST_CASE("a ramp holds 1 in the gradient's colors, and its end stops' colors before 0 and past 1") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0, .color = PrColor{0, 0, 1, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
        {.offset = 1, .color = PrColor{0, 1, 0, 1}},
    };
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Radial, stops, 4);
    const float at[] = {-0.5f, 0, 1, 1.5f};
    PrColor ramp[4];
    rampAt(&brush, PrColor{1, 1, 1, 1}, at, 4, ramp);
    CHECK(ramp[0].r == 1.0f);
    CHECK(ramp[1].b == 1.0f);
    CHECK(ramp[2].b == 1.0f);
    CHECK(ramp[3].g == 1.0f);
    CHECK(ramp[3].b == 0.0f);
}

TEST_CASE("a ramp's piece that mixes in another space has colors at the resolution asked") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{0, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{1, 1, 1, 1}},
    };
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, stops, 2);
    brush.interpolationSpace = PrColorSpace_SrgbLinear;
    PrDrawRampPiece pieces[5];
    Array<PrColor> colors(prDrawGradientRampMaxColors(2, 64));
    REQUIRE(prDrawGradientRamp(&brush, PrColor{1, 1, 1, 1}, PrColorSpace_Srgb, 64, pieces, colors.data()) == 4);
    CHECK(pieces[1].count == 33);
    CHECK(pieces[2].count == 1);
}

TEST_CASE("a ramp mixes stops premultiplied, in their space, and takes the color") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 0}},
    };
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, stops, 2);
    PrColor ramp[3];
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    // Because the mix is premultiplied, the transparent blue adds nothing to the color.
    CHECK(near(ramp[1].r, 0.5f));
    CHECK(near(ramp[1].b, 0));
    CHECK(near(ramp[1].a, 0.5f));
    evenRamp(&brush, PrColor{1, 1, 1, 0.5f}, 3, ramp);
    CHECK(near(ramp[0].a, 0.5f));
    CHECK(near(ramp[0].r, 0.5f));

    // A hint of a quarter makes the middle of the gap mostly the second stop's color.
    PrDrawColorStop hinted[] = {
        {.offset = 0, .color = PrColor{0, 0, 0, 1}, .hint = 0.25f},
        {.offset = 1, .color = PrColor{1, 1, 1, 1}},
    };
    brush = brushOf(PrDrawBrushKind_Linear, hinted, 2);
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(near(ramp[1].r, prF32Pow(0.5f, prF32Log(0.5f) / prF32Log(0.25f))));

    // Equal offsets make a hard stop, with the later stop's color at the offset.
    PrDrawColorStop hard[] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{0, 0, 1, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    brush = brushOf(PrDrawBrushKind_Linear, hard, 4);
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(near(ramp[1].b, 1));

    // In linear light, the middle of black and white is brighter than in sRGB.
    PrDrawColorStop grays[] = {
        {.offset = 0, .color = PrColor{0, 0, 0, 1}},
        {.offset = 1, .color = PrColor{1, 1, 1, 1}},
    };
    brush = brushOf(PrDrawBrushKind_Linear, grays, 2);
    brush.interpolationSpace = PrColorSpace_SrgbLinear;
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(near(ramp[1].r, 0.7354f, 1e-3f));
}

TEST_CASE("a ramp that mixes straight mixes color and alpha apart, toward the color of a transparent stop") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{1, 0.5f, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 0, 0}},
    };
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, stops, 2);
    brush.interpolationAlpha = PrDrawAlpha_Straight;
    PrColor ramp[3];
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    // Half way, the color is half way to black at half alpha: premultiplied, a quarter of the first stop's.
    CHECK(near(ramp[1].a, 0.5f));
    CHECK(near(ramp[1].r, 0.25f, 1e-2f));
    CHECK(near(ramp[1].g, 0.125f, 1e-2f));
    // The piece is not linear in the premultiplied output, so it has a color at each step.
    PrDrawRampPiece pieces[5];
    Array<PrColor> colors(prDrawGradientRampMaxColors(2, 64));
    REQUIRE(prDrawGradientRamp(&brush, PrColor{1, 1, 1, 1}, PrColorSpace_Srgb, 64, pieces, colors.data()) == 3);
    CHECK(pieces[1].count == 65);
    // Two stops of one alpha mix linearly, as premultiplied stops do.
    stops[1].color = PrColor{0, 0, 0, 1};
    REQUIRE(prDrawGradientRamp(&brush, PrColor{1, 1, 1, 1}, PrColorSpace_Srgb, 64, pieces, colors.data()) == 3);
    CHECK(pieces[1].count == 2);
    // The way stops mix decides the ramp, so it keys a cached ramp.
    PrDrawBrush premultiplied = brush;
    premultiplied.interpolationAlpha = PrDrawAlpha_Premultiplied;
    CHECK(!drawGradientRampEquals(&brush, PrColor{1, 1, 1, 1}, &premultiplied, PrColor{1, 1, 1, 1}));
}

TEST_CASE("hues interpolate the way asked, and a gray takes the hue of each stop it mixes with") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush brush = brushOf(PrDrawBrushKind_Linear, stops, 2);
    brush.interpolationSpace = PrColorSpace_Hsl;
    PrColor ramp[3];
    // Red (0) to blue (240): the shorter way passes magenta (300), the longer way green (120).
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(near(ramp[1].r, 1));
    CHECK(near(ramp[1].b, 1));
    brush.hueMethod = PrColorHueMethod_Longer;
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(near(ramp[1].g, 1));
    PrDrawColorStop fromGray[] = {
        {.offset = 0, .color = PrColor{0.5f, 0.5f, 0.5f, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    brush = brushOf(PrDrawBrushKind_Linear, fromGray, 2);
    brush.interpolationSpace = PrColorSpace_Hsl;
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(ramp[1].b > ramp[1].r + 0.1f);
    CHECK(near(ramp[1].r, ramp[1].g));
    // Between red and gray, the gray takes red's hue. Between gray and green, it takes green's hue.
    PrDrawColorStop throughGray[] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{0.5f, 0.5f, 0.5f, 1}},
        {.offset = 1, .color = PrColor{0, 1, 0, 1}},
    };
    brush = brushOf(PrDrawBrushKind_Linear, throughGray, 3);
    brush.interpolationSpace = PrColorSpace_Hsl;
    PrColor five[5];
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 5, five);
    CHECK(five[1].r > five[1].g + 0.1f);
    CHECK(near(five[1].g, five[1].b));
    CHECK(five[3].g > five[3].r + 0.1f);
    CHECK(near(five[3].r, five[3].b));

    // A gray with a stated hue keeps it: from a gray of hue 0 (red) to blue (240), the shorter way passes magenta.
    fromGray[0].hue = 0;
    fromGray[0].hasHue = true;
    brush = brushOf(PrDrawBrushKind_Linear, fromGray, 2);
    brush.interpolationSpace = PrColorSpace_Hsl;
    evenRamp(&brush, PrColor{1, 1, 1, 1}, 3, ramp);
    CHECK(ramp[1].r > ramp[1].g + 0.1f);
    CHECK(near(ramp[1].r, ramp[1].b));
}

TEST_CASE("gradients share a ramp when their stops, interpolation and color agree, whatever their geometry") {
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawColorStop copy[] = {{.offset = 0, .color = PrColor{1, 0, 0, 1}}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush linear = brushOf(PrDrawBrushKind_Linear, stops, 2);
    linear.linear.end = PrVec2{10, 0};
    PrDrawBrush radial = brushOf(PrDrawBrushKind_Radial, copy, 2);
    radial.radial.endRadius = 5;
    radial.extend = PrDrawExtend_Repeat;
    const PrColor white{1, 1, 1, 1};
    CHECK(drawGradientRampHash(&linear, white) == drawGradientRampHash(&radial, white));
    CHECK(drawGradientRampEquals(&linear, white, &radial, white));
    CHECK(!drawGradientRampEquals(&linear, white, &radial, PrColor{1, 1, 1, 0.5f}));
    radial.interpolationSpace = PrColorSpace_Oklab;
    CHECK(!drawGradientRampEquals(&linear, white, &radial, white));
    radial.interpolationSpace = linear.interpolationSpace;
    copy[1].offset = 0.5f;
    CHECK(!drawGradientRampEquals(&linear, white, &radial, white));
}

TEST_CASE("an aligned stroke is twice the width cut to the shape's inside or outside, and an open contour centered") {
    PrPath* square = prPathCreate();
    prPathAddRect(square, PrRect{20, 20, 60, 60});
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 4;
    stroke.align = PrDrawStrokeAlign_Inside;
    PrPathPolyline outline{};
    const PrAffine2 identity = prAffine2Identity();
    const PrAffine2 doubled = prAffine2Scale(PrVec2{2, 2});
    drawStrokeLower(square, &stroke, identity, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(40 * 40 - 32 * 32).epsilon(0.002));
    prPathPolylineClear(&outline);
    stroke.align = PrDrawStrokeAlign_Outside;
    drawStrokeLower(square, &stroke, identity, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(48 * 48 - 40 * 40).epsilon(0.002));
    // An open contour beside the closed one strokes centered.
    prPathMoveTo(square, PrVec2{80, 20});
    prPathLineTo(square, PrVec2{80, 60});
    prPathPolylineClear(&outline);
    drawStrokeLower(square, &stroke, identity, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(48 * 48 - 40 * 40 + 4 * 40).epsilon(0.002));
    // Under a similarity, a centered stroke's width scales with the shape.
    prPathClear(square);
    prPathAddRect(square, PrRect{20, 20, 60, 60});
    stroke.align = PrDrawStrokeAlign_Center;
    prPathPolylineClear(&outline);
    drawStrokeLower(square, &stroke, doubled, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(88 * 88 - 72 * 72).epsilon(0.002));
    prPathDestroy(square);
    prPathPolylineReset(&outline);
}

TEST_CASE("a stroke narrower than a pixel draws a pixel wide, faded, unless it is aliased") {
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 0.25f;
    PrDrawStroke drawn{};
    float fade = 0;
    REQUIRE(drawStrokeAsDrawn(&stroke, prAffine2Scale(PrVec2{2, 2}), false, &drawn, &fade));
    CHECK(near(drawn.shape.width, 0.5f));
    CHECK(near(fade, 0.5f));
    REQUIRE(drawStrokeAsDrawn(&stroke, prAffine2Scale(PrVec2{2, 2}), true, &drawn, &fade));
    CHECK(near(drawn.shape.width, 0.25f));
    CHECK(fade == 1);
    stroke.shape.width = 3;
    REQUIRE(drawStrokeAsDrawn(&stroke, prAffine2Identity(), false, &drawn, &fade));
    CHECK(drawn.shape.width == 3);
    CHECK(fade == 1);
    stroke.shape.width = 0;
    CHECK(!drawStrokeAsDrawn(&stroke, prAffine2Identity(), false, &drawn, &fade));
}

TEST_CASE("the caps of a contour of no length turn with the transform") {
    PrPath* dot = prPathCreate();
    prPathMoveTo(dot, PrVec2{50, 50});
    prPathLineTo(dot, PrVec2{50, 50});
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 20;
    stroke.shape.startCap = PrPathCap_Square;
    stroke.shape.endCap = PrPathCap_Square;
    PrPathPolyline fill{};
    // A rotation is a similarity, which strokes in target space: the square is turned 45° there and spans its diagonal.
    PrAffine2 turned = prAffine2Concat(prAffine2Rotate(0.78539816f), prAffine2Translate(PrVec2{20, -20}));
    drawStrokeLower(dot, &stroke, turned, 0.01f, &fill);
    CHECK(prRectWidth(prPathPolylineBounds(&fill)) == doctest::Approx(20 * 1.41421356).epsilon(0.001));
    CHECK(areaOf(fill) == doctest::Approx(400).epsilon(0.002));
    // A skew strokes in the path's space and maps the outline.
    prPathPolylineClear(&fill);
    PrAffine2 skew = prAffine2Identity();
    skew.c = 1;
    drawStrokeLower(dot, &stroke, skew, 0.01f, &fill);
    CHECK(prRectWidth(prPathPolylineBounds(&fill)) == doctest::Approx(40).epsilon(0.001));
    prPathDestroy(dot);
    prPathPolylineReset(&fill);
}

TEST_CASE("a shadow grows by its spread, and a small radius grows by less") {
    PrDrawShadow shadow{};
    shadow.shape.rect = PrRect{10, 10, 50, 50};
    shadow.offset = PrVec2{3, 4};
    shadow.sigma = 5;
    shadow.spread = 8;
    shadow.shape.corners[0] = PrCorner{{16, 16}, 1};
    shadow.shape.corners[1] = PrCorner{{4, 4}, 1};
    const PrAffine2 identity = prAffine2Identity();
    DrawShadowPlace g{};
    REQUIRE(drawShadowPlace(&shadow, identity, &g));
    CHECK(near(g.shape.rect.left, 5));
    CHECK(near(g.shape.rect.top, 6));
    CHECK(near(g.shape.rect.right, 61));
    CHECK(near(g.sigma, 5));
    CHECK(near(g.shape.corners[0].radii.x, 24));
    CHECK(near(g.shape.corners[1].radii.x, 4 + 8 * (1 + prF32Pow(0.5f - 1, 3.0f))));
    CHECK(near(g.shape.corners[2].radii.x, 0));
    CHECK(near(g.caster.rect.left, 10));
    shadow.kind = PrDrawShadowKind_Inner;
    REQUIRE(drawShadowPlace(&shadow, identity, &g));
    CHECK(near(g.shape.rect.left, 21));
    CHECK(near(g.shape.corners[0].radii.x, 8));
    CHECK(near(g.shape.corners[1].radii.x, 0));
}

TEST_CASE("a non-scaling shadow is placed by its offset in target pixels, and blurs in them") {
    PrDrawShadow shadow{.nonScaling = true, .shape = {.rect = {10, 10, 50, 50}}, .offset = {4, 6}, .sigma = 6};
    DrawShadowPlace g{};
    REQUIRE(drawShadowPlace(&shadow, prAffine2Scale(PrVec2{2, 2}), &g));
    // The shape lies where the caster does, in a space that the offset moves in target pixels.
    CHECK(near(g.shape.rect.left, 10));
    CHECK(near(g.caster.rect.left, 8));
    CHECK(near(g.caster.rect.top, 7));
    CHECK(near(g.sigma, 3));
    CHECK(near(g.toTarget.e, 4));
    CHECK(near(g.toTarget.f, 6));
    CHECK(!drawShadowPlace(&shadow, prAffine2Scale(PrVec2{0, 0}), &g));
}

TEST_CASE("decorations lower to their bands, dots and dashes") {
    PrDrawDecoration d{};
    d.origin = PrVec2{10, 50};
    d.length = 100;
    d.thickness = 4;
    PrPathPolyline outline{};
    d.style = PrDrawDecorationStyle_Solid;
    prPathPolylineClear(&outline);
    drawDecorationOutline(&d, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(400).epsilon(0.002));
    d.style = PrDrawDecorationStyle_Double;
    prPathPolylineClear(&outline);
    drawDecorationOutline(&d, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(800).epsilon(0.002));
    d.style = PrDrawDecorationStyle_Dashed;
    prPathPolylineClear(&outline);
    drawDecorationOutline(&d, 0.01f, &outline);
    // Five periods of 20, each with a dash of 12.
    CHECK(areaOf(outline) == doctest::Approx(5 * 12 * 4).epsilon(0.002));
    d.style = PrDrawDecorationStyle_Dotted;
    prPathPolylineClear(&outline);
    drawDecorationOutline(&d, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(13 * kPi * 4).epsilon(0.01));
    prPathPolylineReset(&outline);
}

TEST_CASE("a solid or double decoration is the rectangles that its outline fills, and no other style is") {
    PrDrawDecoration d{};
    d.origin = PrVec2{10, 50};
    d.length = 100;
    d.thickness = 4;
    PrRect rects[kDrawDecorationMaxRects];
    // A solid decoration is its thickness about the center line through the origin.
    REQUIRE(drawDecorationRects(&d, rects) == 1);
    CHECK(nearRect(rects[0], PrRect{10, 48, 110, 52}));
    // A double decoration's lines are a thickness above and below the center line.
    d.style = PrDrawDecorationStyle_Double;
    REQUIRE(drawDecorationRects(&d, rects) == 2);
    CHECK(nearRect(rects[0], PrRect{10, 44, 110, 48}));
    CHECK(nearRect(rects[1], PrRect{10, 52, 110, 56}));
    const PrDrawDecorationStyle others[] = {
        PrDrawDecorationStyle_Dotted, PrDrawDecorationStyle_Dashed, PrDrawDecorationStyle_Wavy,
    };
    for (PrDrawDecorationStyle style : others) {
        d.style = style;
        CHECK(drawDecorationRects(&d, rects) == 0);
    }
    d.style = PrDrawDecorationStyle_Solid;
    d.thickness = 0;
    CHECK(drawDecorationRects(&d, rects) == 0);
    d.thickness = 4;
    d.length = kPrF32Infinity;
    CHECK(drawDecorationRects(&d, rects) == 0);
}

TEST_CASE("a wavy decoration is its thickness along the sine, in points that follow the tolerance") {
    PrDrawDecoration d{};
    d.origin = PrVec2{10, 50};
    d.length = 100;
    d.thickness = 4;
    d.style = PrDrawDecorationStyle_Wavy;
    d.wavelength = 20;
    d.amplitude = 5;
    // The length of the sine over the decoration. Its slope is the amplitude times k times the cosine.
    const double k = 2 * kPi / 20;
    double arc = 0;
    for (int i = 0; i < 100000; ++i) {
        double slope = 5 * k * prF64Cos(k * (double(i) + 0.5) / 1000);
        arc += prF64Sqrt(1 + slope * slope) / 1000;
    }
    PrPathPolyline outline{};
    drawDecorationOutline(&d, 0.01f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(4 * arc).epsilon(0.01));
    uint32_t fine = outline.pointCount;
    prPathPolylineClear(&outline);
    drawDecorationOutline(&d, 0.25f, &outline);
    CHECK(areaOf(outline) == doctest::Approx(4 * arc).epsilon(0.02));
    // A coarser tolerance uses fewer points: five periods at a quarter pixel need fewer than forty points per period.
    CHECK(outline.pointCount < fine);
    CHECK(outline.pointCount < 5 * 40);
    prPathPolylineReset(&outline);
}

TEST_CASE("a decoration too long for its pattern draws a bounded number of dots and dashes") {
    PrPathPolyline outline{};
    const float lengths[] = {1e30f, kPrF32Infinity};
    const PrDrawDecorationStyle styles[] = {
        PrDrawDecorationStyle_Dotted, PrDrawDecorationStyle_Dashed, PrDrawDecorationStyle_Wavy,
    };
    for (float length : lengths) {
        PrDrawDecoration d{};
        d.length = length;
        d.thickness = 1;
        d.wavelength = 4;
        d.amplitude = 1;
        for (PrDrawDecorationStyle style : styles) {
            d.style = style;
            prPathPolylineClear(&outline);
            drawDecorationOutline(&d, 0.25f, &outline);
            // The outline has at most 4096 dots or dashes, or a wave of at most 65536 lines stroked on both sides.
            CHECK(outline.pointCount <= (style == PrDrawDecorationStyle_Wavy ? 4 * 65537 : 4096 * 16));
        }
    }
    prPathPolylineReset(&outline);
}

TEST_CASE("a nine-slice maps corners whole and tiles its edges by their modes") {
    constexpr PrRect kEverywhere{-kPrF32Max, -kPrF32Max, kPrF32Max, kPrF32Max};
    PrDrawNineSlice n{};
    for (uint32_t i = 0; i < 4; ++i) {
        n.slices[i] = 10;
        n.widths[i] = 10;
    }
    n.center = true;
    DrawNineSliceMap map{};
    PrDrawImageRect rects[64];
    auto pieces = [&](PrRect destination) {
        REQUIRE(drawNineSliceMap(&n, PrRect{0, 0, 30, 30}, destination, &map));
        return drawNineSlicePieces(map, kEverywhere, rects, 64);
    };
    CHECK(pieces(PrRect{0, 0, 100, 50}) == 9);
    CHECK(near(rects[0].destination.right, 10));
    CHECK(near(rects[0].source.right, 10));
    // Round fits whole copies: the top edge, 80 long, fits eight copies of 10, as do the center and the bottom edge.
    n.horizontal = PrDrawSliceMode_Round;
    n.vertical = PrDrawSliceMode_Stretch;
    CHECK(pieces(PrRect{0, 0, 100, 50}) == 4 + 8 + 8 + 2 + 8);
    // Space leaves even gaps: 85 fits eight copies, with 5 / 9 between them, where the nine-slice paints nothing.
    n.horizontal = PrDrawSliceMode_Space;
    CHECK(pieces(PrRect{0, 0, 105, 50}) == 4 + 8 + 8 + 2 + 8);
    CHECK(near(rects[1].destination.left, 10 + 5.0f / 9));
    // The piece that holds a point, or none between copies.
    PrDrawImageRect piece{};
    auto pieceAt = [&](PrVec2 point) {
        return drawNineSlicePieces(map, PrRect{point.x, point.y, point.x + 1e-3f, point.y + 1e-3f}, &piece, 1);
    };
    CHECK(pieceAt(PrVec2{10 + 2.0f / 9, 5}) == 0);
    CHECK(pieceAt(PrVec2{11, 5}) == 1);
    CHECK(near(piece.source.left, 10));
    // Repeat centers a copy, and cuts those at the ends: 85 holds the middle copy from 37.5 to 47.5.
    n.horizontal = PrDrawSliceMode_Repeat;
    pieces(PrRect{0, 0, 105, 50});
    CHECK(pieceAt(PrVec2{40, 5}) == 1);
    CHECK(near(piece.destination.left, 37.5f));
    CHECK(pieceAt(PrVec2{12, 5}) == 1);
    CHECK(near(piece.destination.left, 10));
    CHECK(near(piece.source.left, 12.5f));
    // Widths that exceed the destination scale down together.
    for (uint32_t i = 0; i < 4; ++i)
        n.widths[i] = 40;
    n.horizontal = PrDrawSliceMode_Stretch;
    uint32_t count = pieces(PrRect{0, 0, 60, 60});
    CHECK(near(rects[0].destination.right, 30));
    CHECK(drawNineSlicePieces(map, kEverywhere, nullptr, 0) == count);
    // Pieces past the area are left out, and copies as many as a page asks for are counted as fast as a few: a
    // hundred-thousandth of a unit wide, the center's copies along x over 10^6 units number 10^11.
    for (uint32_t i = 0; i < 4; ++i)
        n.widths[i] = 10;
    n.horizontal = PrDrawSliceMode_Repeat;
    n.vertical = PrDrawSliceMode_Stretch;
    REQUIRE(drawNineSliceMap(&n, PrRect{0, 0, 30, 30}, PrRect{0, 0, 100, 50}, &map));
    CHECK(drawNineSlicePieces(map, PrRect{0, 0, 9, 9}, rects, 64) == 1);
    CHECK(drawNineSlicePieces(map, PrRect{12, 12, 13, 13}, rects, 64) == 1);
    CHECK(near(rects[0].destination.left, 10));
    n.widths[PrRectSide_Top] = n.widths[PrRectSide_Bottom] = 1e-5f;
    REQUIRE(drawNineSliceMap(&n, PrRect{0, 0, 30, 30}, PrRect{0, 0, 1e6f, 50}, &map));
    CHECK(drawNineSlicePieces(map, kEverywhere, rects, 64) == 0xffffffffu);
    CHECK(drawNineSlicePieces(map, PrRect{100, 0, 100.0001f, 1}, rects, 64) < 100);
}

TEST_CASE("a side whose inner edge lies on the split of its ring keeps the pixels across the split") {
    // A right side as wide as its box is the whole ring, and the split lies on its left edge. The pixels left of the
    // edge, which antialias it, lie in the left quarters, where neither side paints.
    PrDrawBorder border{};
    border.shape.rect = PrRect{0, 0, 1, 12};
    border.sides[PrRectSide_Right] = PrDrawBorderSide{.width = 1, .style = PrDrawBorderStyle_Solid, .color = PrColor{0, 0, 1, 1}};
    DrawBorderRun runs[PrRectSide_Count];
    REQUIRE(drawBorderRuns(analyzed(border), true, runs) == 1);
    CHECK(runs[0].side == PrRectSide_Right);
    CHECK(near(runs[0].wedge.split.x, 0));
    for (uint32_t corner = 0; corner < PrRectCorner_Count; ++corner) {
        CAPTURE(corner);
        CHECK(keepsWhole(runs[0].wedge, corner));
    }
    // In a wider box, the ring does not reach the left quarters, and the right ones are the side's whole, since no side
    // beside it paints.
    border.shape.rect = PrRect{0, 0, 10, 12};
    REQUIRE(drawBorderRuns(analyzed(border), true, runs) == 1);
    CHECK(keepsNone(runs[0].wedge, PrRectCorner_TopLeft));
    CHECK(keepsNone(runs[0].wedge, PrRectCorner_BottomLeft));
    CHECK(keepsWhole(runs[0].wedge, PrRectCorner_TopRight));
    CHECK(keepsWhole(runs[0].wedge, PrRectCorner_BottomRight));
}

TEST_CASE("adjoining sides that paint alike are one run, which a corner's line divides from the next") {
    // A groove in one color sinks its outer band on the top and left sides and raises it on the others, and the reverse
    // for its inner band: the right and bottom sides are one run, and the left and top another.
    const PrColor gray{0.6f, 0.6f, 0.6f, 1};
    PrDrawBorder border{};
    border.shape.rect = PrRect{0, 0, 40, 30};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Groove, .color = gray};
    DrawBorderShape shape = analyzed(border);
    DrawBorderRun runs[PrRectSide_Count];
    REQUIRE(drawBorderRuns(shape, true, runs) == 2);
    CHECK(runs[0].side == PrRectSide_Right);
    CHECK(runs[1].side == PrRectSide_Left);
    CHECK(shape.bandCounts[PrRectSide_Right] == 2);
    const PrDrawPlanWedge& a = runs[0].wedge;
    const PrDrawPlanWedge& b = runs[1].wedge;
    CHECK(keepsWhole(a, PrRectCorner_BottomRight));
    CHECK(keepsNone(a, PrRectCorner_TopLeft));
    CHECK(keepsWhole(b, PrRectCorner_TopLeft));
    CHECK(keepsNone(b, PrRectCorner_BottomRight));
    // At the corners where they meet, each keeps the other side of the same line, and the run drawn first reaches
    // across it under the other.
    const uint32_t meeting[] = {PrRectCorner_TopRight, PrRectCorner_BottomLeft};
    for (uint32_t corner : meeting) {
        for (uint32_t k = 0; k < 3; ++k)
            CHECK(a.lines[corner][k] == -b.lines[corner][k]);
        CHECK((a.lines[corner][0] != 0 || a.lines[corner][1] != 0));
    }
    CHECK(a.reaching == ((1u << PrRectCorner_TopRight) | (1u << PrRectCorner_BottomLeft)));
    CHECK(b.reaching == 0);
    // The top right corner's line runs from the outer corner (40, 0) through the inner one (36, 4), positive toward the
    // right side.
    const float* line = a.lines[PrRectCorner_TopRight];
    CHECK(line[0] * 40 + line[1] * 0 + line[2] == 0);
    CHECK(line[0] * 36 + line[1] * 4 + line[2] == 0);
    CHECK(line[0] * 39 + line[1] * 15 + line[2] > 0);
    // A run that is not opaque draws first, and reaches under an opaque one, but only where the runs draw over.
    PrDrawBorder clear{};
    clear.shape.rect = PrRect{0, 0, 40, 30};
    clear.sides[PrRectSide_Top] = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Solid, .color = gray};
    clear.sides[PrRectSide_Left] =
        PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Solid, .color = PrColor{0, 0, 0, 0.5f}};
    REQUIRE(drawBorderRuns(analyzed(clear), true, runs) == 2);
    CHECK(runs[0].side == PrRectSide_Left);
    CHECK(runs[1].side == PrRectSide_Top);
    CHECK(runs[0].wedge.reaching == 1u << PrRectCorner_TopLeft);
    CHECK(runs[1].wedge.reaching == 0);
    REQUIRE(drawBorderRuns(analyzed(clear), false, runs) == 2);
    CHECK(runs[0].wedge.reaching == 0);
    // Sides of four colors are four runs, whichever their bands, and a dashed side lowers the border.
    for (uint32_t side = 0; side < 4; ++side)
        border.sides[side] = PrDrawBorderSide{
            .width = 6,
            .style = PrDrawBorderStyle(side == 0 ? PrDrawBorderStyle_Solid : PrDrawBorderStyle_Double),
            .color = PrColor{float(side) / 4, 0, 1, 1},
        };
    CHECK(drawBorderRuns(analyzed(border), true, runs) == 4);
    border.sides[PrRectSide_Left].style = PrDrawBorderStyle_Dashed;
    CHECK(drawBorderRuns(analyzed(border), true, runs) == 0);
}

TEST_CASE("a side's dashes fit its length, a dash centered on each corner, and lie within its band") {
    // A dashed bottom side of a box with square corners alone: its dashes cover three quarters of its length, half a
    // dash at each end, in one piece.
    PrDrawBorder border{.shape = {.rect = PrRect{10, 10, 120, 70}}};
    border.sides[PrRectSide_Bottom] =
        PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Dashed, .color = PrColor{0, 0, 1, 1}};
    Pieces square;
    lower(border, 0.01f, collect, &square);
    REQUIRE(square.pieces.count() == 1);
    CHECK(square.areas[0] == doctest::Approx(0.75 * 110 * 4).epsilon(0.002));
    // With round corners too: the dashes lie within the border's ring, so cutting them by its outer contour leaves
    // their area, and the corners' curves take some of it.
    border.shape = prCornerRectRound(border.shape.rect, 12);
    Pieces round;
    lower(border, 0.01f, collect, &round);
    REQUIRE(round.pieces.count() == 1);
    PrPathPolyline band{};
    PrPathPolyline dashes{};
    PrPathPolyline combined{};
    lower(border, 0.01f, [](void* context, const DrawBorderPiece*, const PrPathPolyline* shape) {
        prPathPolylineAddPolyline(static_cast<PrPathPolyline*>(context), shape, prAffine2Identity());
    }, &dashes);
    PrPath* path = prPathCreate();
    prPathAddCornerRect(path, drawBorderContour(analyzed(border), 0));
    prPathFlatten(path, prAffine2Identity(), 0.01f, PrPathFlattening_Balanced, &band);
    prPathPolylineCombine(&band, PrPathFillRule_NonZero, &dashes, PrPathFillRule_NonZero, PrPathPolylineOp_Intersect,
        &combined);
    CHECK(areaOf(combined) == doctest::Approx(round.areas[0]).epsilon(0.002));
    CHECK(round.areas[0] > 0.6 * 110 * 4);
    CHECK(round.areas[0] < 0.75 * 110 * 4);
    // Every side dashed, each meets its neighbors' half dashes along the corners' diagonals, so the sides' dashes cover
    // three quarters of the ring between them.
    border.shape = PrCornerRect{.rect = PrRect{10, 10, 110, 70}};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Dashed, .color = PrColor{0, 0, 1, 1}};
    Pieces all;
    lower(border, 0.01f, collect, &all);
    REQUIRE(all.pieces.count() == 4);
    double total = 0;
    for (double area : all.areas)
        total += area;
    CHECK(total == doctest::Approx(0.75 * (100 * 60 - 92 * 52)).epsilon(0.01));
    prPathDestroy(path);
    prPathPolylineReset(&band);
    prPathPolylineReset(&dashes);
    prPathPolylineReset(&combined);
}

TEST_CASE("a side's dots are discs as wide as it, and sides with the same dots share each corner's dot whole") {
    // Dots of a 4-wide side along 96 of its centerline, between its corners' diagonals: 12 periods, and 13 dots.
    PrDrawBorder border{.shape = {.rect = PrRect{10, 10, 110, 70}}};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Dotted, .color = PrColor{1, 0, 0, 1}};
    Pieces p;
    lower(border, 0.01f, collect, &p);
    REQUIRE(p.pieces.count() == 4);
    // The top side draws its own dots and the one at its end whole, and leaves the one at its start to the left side.
    double disc = kPi * 2 * 2;
    CHECK(p.areas[PrRectSide_Top] == doctest::Approx(12 * disc).epsilon(0.01));
    // A side beside one of other dots splits the corner's dot along the corner's diagonal.
    border.sides[PrRectSide_Left].width = 2;
    p = Pieces{};
    lower(border, 0.01f, collect, &p);
    REQUIRE(p.pieces.count() == 4);
    CHECK(p.areas[PrRectSide_Top] == doctest::Approx(12.5 * disc).epsilon(0.01));
}

TEST_CASE("a uniform border is one area, and sides that differ are pieces of their own") {
    PrDrawBorder border{};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{10, PrDrawBorderStyle_Solid, PrColor{0, 0, 1, 1}, nullptr, 0};
    Pieces p;
    border.shape.rect = PrRect{10, 10, 110, 70};
    lower(border, 0.01f, collect, &p);
    REQUIRE(p.pieces.count() == 1);
    CHECK(p.areas[0] == doctest::Approx(100 * 60 - 80 * 40).epsilon(0.002));

    border.sides[1].color = PrColor{1, 0, 0, 1};
    border.sides[3].width = 20;
    p = Pieces{};
    border.shape.rect = PrRect{10, 10, 110, 70};
    lower(border, 0.01f, collect, &p);
    REQUIRE(p.pieces.count() == 4);
    double total = 0;
    for (double area : p.areas)
        total += area;
    CHECK(total == doctest::Approx(100 * 60 - 70 * 40).epsilon(0.002));
    CHECK(p.pieces[1].side == PrRectSide_Right);

    // Inset shades the top and left: a quarter of the area has 0.55 of the color.
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{10, PrDrawBorderStyle_Inset, PrColor{1, 1, 1, 1}, nullptr, 0};
    p = Pieces{};
    border.shape.rect = PrRect{10, 10, 110, 70};
    lower(border, 0.01f, collect, &p);
    REQUIRE(p.pieces.count() == 4);
    CHECK(near(p.pieces[0].color.r, kDrawBorderShade));
    CHECK(near(p.pieces[2].color.r, 1));
}

TEST_CASE("the tones of a shaded band differ for every color, and mid and light colors light as themselves") {
    auto check = [](PrColor color, PrColor light, PrColor dark) {
        CAPTURE(color.r);
        CAPTURE(color.g);
        CAPTURE(color.b);
        // An outset side's band is lit on the top and in shadow on the bottom.
        PrDrawBorder outset{};
        for (PrDrawBorderSide& side : outset.sides)
            side = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Outset, .color = color};
        DrawBorderShape shape = analyzed(outset);
        PrColor l = shape.bands[PrRectSide_Top][0].color;
        PrColor d = shape.bands[PrRectSide_Bottom][0].color;
        CHECK(near(l.r, light.r));
        CHECK(near(l.g, light.g));
        CHECK(near(l.b, light.b));
        CHECK(near(d.r, dark.r));
        CHECK(near(d.g, dark.g));
        CHECK(near(d.b, dark.b));
        // Alpha is kept, and the largest channels of the two tones differ by at least 0.225.
        CHECK(l.a == color.a);
        CHECK(d.a == color.a);
        CHECK(prF32Max(l.r, prF32Max(l.g, l.b)) - prF32Max(d.r, prF32Max(d.g, d.b)) >= 0.225f - 1e-4f);
    };
    // Black lights to the mid gray, and stays black in shadow.
    check(PrColor{0, 0, 0, 1}, PrColor{0.5f, 0.5f, 0.5f, 1}, PrColor{0, 0, 0, 1});
    // White and the mid gray light as themselves.
    check(PrColor{1, 1, 1, 0.5f}, PrColor{1, 1, 1, 0.5f}, PrColor{0.55f, 0.55f, 0.55f, 0.5f});
    check(PrColor{0.5f, 0.5f, 0.5f, 1}, PrColor{0.5f, 0.5f, 0.5f, 1}, PrColor{0.275f, 0.275f, 0.275f, 1});
    // A saturated color lights as itself. A dark one is raised in every channel until its largest is 0.5.
    check(PrColor{0.9f, 0.1f, 0.2f, 0.75f}, PrColor{0.9f, 0.1f, 0.2f, 0.75f}, PrColor{0.495f, 0.055f, 0.11f, 0.75f});
    check(PrColor{0.3f, 0, 0.1f, 0.25f}, PrColor{0.5f, 0.2f, 0.3f, 0.25f}, PrColor{0.165f, 0, 0.055f, 0.25f});
    // A black groove's bands differ: the top's outer half is in shadow and its inner half lit.
    PrDrawBorder border{};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 4, .style = PrDrawBorderStyle_Groove, .color = PrColor{0, 0, 0, 1}};
    DrawBorderShape shape = analyzed(border);
    REQUIRE(shape.bandCounts[PrRectSide_Top] == 2);
    CHECK(near(shape.bands[PrRectSide_Top][0].color.r, 0));
    CHECK(near(shape.bands[PrRectSide_Top][1].color.r, 0.5f));
    REQUIRE(shape.bandCounts[PrRectSide_Bottom] == 2);
    CHECK(near(shape.bands[PrRectSide_Bottom][0].color.r, 0.5f));
    CHECK(near(shape.bands[PrRectSide_Bottom][1].color.r, 0));
    // Solid and double bands paint the color itself.
    border.sides[PrRectSide_Top].style = PrDrawBorderStyle_Double;
    shape = analyzed(border);
    REQUIRE(shape.bandCounts[PrRectSide_Top] == 2);
    CHECK(near(shape.bands[PrRectSide_Top][0].color.r, 0));
    CHECK(near(shape.bands[PrRectSide_Top][1].color.r, 0));
}

TEST_CASE("sides whose brushes are the same record, with stops of the same values, are uniform") {
    PrDrawColorStop stops[2][2] = {
        {{.offset = 0, .color = PrColor{1, 0, 0, 1}}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}},
        {{.offset = 0, .color = PrColor{1, 0, 0, 1}}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}},
    };
    PrDrawBrush brushes[2] = {
        brushOf(PrDrawBrushKind_Linear, stops[0], 2),
        brushOf(PrDrawBrushKind_Linear, stops[1], 2),
    };
    for (PrDrawBrush& brush : brushes)
        brush.linear = {{0, 0}, {10, 0}};
    PrDrawBorder border{};
    for (uint32_t i = 0; i < 4; ++i)
        border.sides[i] = PrDrawBorderSide{10, PrDrawBorderStyle_Solid, PrColor{1, 1, 1, 1}, &brushes[i % 2], 0};
    CHECK(analyzed(border).uniform != nullptr);
    stops[1][1].color.g = prFloat16FromFloat(1);
    CHECK(analyzed(border).uniform == nullptr);
    stops[1][1].color.g = prFloat16FromFloat(0);
    brushes[1].linear.end.x = 20;
    CHECK(analyzed(border).uniform == nullptr);
}

TEST_CASE("a border with a side that paints nothing is not one area, whether the side has no width or no style") {
    PrDrawBorder border{};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{1, PrDrawBorderStyle_Solid, PrColor{0, 1, 0, 1}, nullptr, 0};
    CHECK(analyzed(border).uniform == &border.sides[0]);
    // A solid side of no width draws as a side of no style does.
    border.sides[PrRectSide_Top].width = 0;
    CHECK(analyzed(border).uniform == nullptr);
    border.sides[PrRectSide_Top] = PrDrawBorderSide{1, PrDrawBorderStyle_None, PrColor{0, 1, 0, 1}, nullptr, 0};
    CHECK(analyzed(border).uniform == nullptr);
}

TEST_CASE("a list's texture is its area at its scale in target pixels, fitted within the limit with its aspect") {
    PrUVec2 layer = drawLayerExtent(PrVec2{10, 5}, PrVec2{2, 2}, 8192);
    CHECK(layer.x == 20);
    CHECK(layer.y == 10);
    layer = drawLayerExtent(PrVec2{100, 50}, PrVec2{200, 200}, 8192);
    CHECK(layer.x == 8192);
    CHECK(layer.y == 4096);
    layer = drawLayerExtent(PrVec2{0, 5}, PrVec2{2, 2}, 8192);
    CHECK(layer.x == 0);
    CHECK(layer.y == 0);
}

TEST_CASE("a mask of a picture keeps only the part of its area that can show, and any other mask stays as it is") {
    // The function reads only the source's kind, so any address stands for the picture.
    const uint64_t standIn = 0;
    const PrDrawPicture* picture = reinterpret_cast<const PrDrawPicture*>(&standIn);
    auto maskOf = [&](PrRect area, PrDrawMaskMode mode, PrColorSpace space) {
        PrDrawBrush brush = brushOf(PrDrawBrushKind_Image, nullptr, 0);
        brush.image.source = PrDrawSource{.kind = PrDrawSourceKind_Picture, .rect = area, .picture = picture};
        brush.image.tiles.tile = area;
        brush.image.tiles.x = PrDrawExtend_None;
        brush.image.tiles.y = PrDrawExtend_None;
        return PrDrawMask{.brush = brush, .mode = mode, .space = space};
    };
    auto sameMask = [](const PrDrawMask& a, const PrDrawMask& b) {
        return prMemEquals(&a.brush, &b.brush, sizeof a.brush) && a.mode == b.mode && a.space == b.space && a.invert == b.invert;
    };
    const PrAffine2 identity = prAffine2Identity();
    // An area of 10000 by 10000, of which the pixels from (-20, 10) to (100, 60) show, read with a pixel around them.
    PrDrawMask huge = maskOf(PrRect{0, 0, 10000, 10000}, PrDrawMaskMode_Luminance, PrColorSpace_SrgbLinear);
    huge.invert = true;
    PrDrawMask kept = drawMaskWithin(&huge, identity, PrIRect{-20, 10, 100, 60});
    CHECK(sameRect(kept.brush.image.tiles.tile, PrRect{0, 9, 101, 61}));
    CHECK(sameRect(kept.brush.image.source.rect, PrRect{0, 9, 101, 61}));
    CHECK(kept.brush.image.source.picture == picture);
    CHECK(kept.mode == PrDrawMaskMode_Luminance);
    CHECK(kept.space == PrColorSpace_SrgbLinear);
    CHECK(kept.invert);
    // The kept part's edges lie whole pixels from the area's corner, which lies a fraction of a pixel off the grid.
    PrDrawMask moved = drawMaskWithin(&huge, prAffine2Translate(PrVec2{0.5f, 0.25f}), PrIRect{10, 10, 20, 20});
    CHECK(sameRect(moved.brush.image.tiles.tile, PrRect{8, 8, 21, 21}));
    // An area that lies within what is read keeps its tile and rect.
    PrDrawMask small = maskOf(PrRect{0, 0, 50, 50}, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
    PrDrawMask whole = drawMaskWithin(&small, identity, PrIRect{0, 0, 50, 50});
    CHECK(sameMask(whole, small));
    // An area outside what shows keeps none of it, so the mask is zero.
    PrDrawMask none = drawMaskWithin(&huge, identity, PrIRect{-200, -200, -100, -100});
    CHECK(prRectIsEmpty(none.brush.image.tiles.tile));
    CHECK(prRectIsEmpty(none.brush.image.source.rect));
    // The brush's transform maps the tile into the layer's space, and a source rect that differs from the tile is cut
    // at the same fractions.
    PrDrawMask scaled = huge;
    scaled.brush.transform = prAffine2Scale(PrVec2{2, 2});
    scaled.brush.image.source.rect = PrRect{0, 0, 5000, 5000};
    PrDrawMask cut = drawMaskWithin(&scaled, identity, PrIRect{20, 40, 220, 140});
    CHECK(sameRect(cut.brush.image.tiles.tile, PrRect{9.5f, 19.5f, 110.5f, 70.5f}));
    CHECK(sameRect(cut.brush.image.source.rect, PrRect{4.75f, 9.75f, 55.25f, 35.25f}));
    // Along an axis that extends by Pad, the tile is cut only if what is read lies within it.
    PrDrawMask padded = huge;
    padded.brush.image.tiles.x = PrDrawExtend_Pad;
    PrDrawMask edge = drawMaskWithin(&padded, identity, PrIRect{-5, 0, 10, 10});
    CHECK(sameRect(edge.brush.image.tiles.tile, PrRect{0, 0, 10000, 11}));
    CHECK(edge.brush.image.tiles.x == PrDrawExtend_Pad);
    PrDrawMask inside = drawMaskWithin(&padded, identity, PrIRect{20, 20, 30, 30});
    CHECK(sameRect(inside.brush.image.tiles.tile, PrRect{19, 19, 31, 31}));
    // Along an axis whose tiles repeat, the part of the copy that holds what is read draws once, unless the copy is
    // mirrored or what is read crosses copies.
    PrDrawMask repeated = huge;
    repeated.brush.image.tiles.tile = PrRect{0, 0, 100, 100};
    repeated.brush.image.source.rect = PrRect{0, 0, 100, 100};
    repeated.brush.image.tiles.x = PrDrawExtend_Repeat;
    repeated.brush.image.tiles.y = PrDrawExtend_Reflect;
    PrDrawMask copy = drawMaskWithin(&repeated, identity, PrIRect{310, 220, 320, 230});
    CHECK(sameRect(copy.brush.image.tiles.tile, PrRect{309, 219, 321, 231}));
    CHECK(sameRect(copy.brush.image.source.rect, PrRect{9, 19, 21, 31}));
    CHECK(copy.brush.image.tiles.x == PrDrawExtend_None);
    CHECK(copy.brush.image.tiles.y == PrDrawExtend_None);
    PrDrawMask mirrored = drawMaskWithin(&repeated, identity, PrIRect{310, 120, 320, 130});
    CHECK(mirrored.brush.image.tiles.x == PrDrawExtend_None);
    CHECK(mirrored.brush.image.tiles.y == PrDrawExtend_Reflect);
    PrDrawMask across = drawMaskWithin(&repeated, identity, PrIRect{390, 220, 410, 230});
    CHECK(across.brush.image.tiles.x == PrDrawExtend_Repeat);
    // A mask that is not of a picture stays as it is.
    PrDrawColorStop stops[] = {{.offset = 0, .color = PrColor{1, 1, 1, 1}}, {.offset = 1, .color = PrColor{1, 1, 1, 0}}};
    PrDrawBrush gradient = brushOf(PrDrawBrushKind_Linear, stops, 2);
    gradient.linear.end = PrVec2{10000, 0};
    PrDrawMask ramp{.brush = gradient};
    CHECK(sameMask(drawMaskWithin(&ramp, identity, PrIRect{0, 0, 10, 10}), ramp));
}

TEST_CASE("a layer's resolution falls once its filters reach past the limit") {
    CHECK(drawLayerResolution(10) == 1.0f);
    CHECK(drawLayerResolution(float(kDrawFilterMaxReach)) == 1.0f);
    CHECK(drawLayerResolution(4.0f * float(kDrawFilterMaxReach)) == 0.25f);
}

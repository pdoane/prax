// Effects on boxes (css-masking-1, filter-effects-1, filter-effects-2, compositing-1): basic shapes, clip paths, the
// clip rectangle, mask layers and borders, filters, backdrop filters and blending, what they make of a box, and where
// it is hit.

#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"

#include "layout/tests/layout_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A stage 200 by 200 at the top left, with boxes in it styled by records that may name a compositing group.
struct Stage {
    Fixture f;
    PrLayoutNode stage = kPrLayoutNodeNone;
    float radius = 0;               // the radius of every corner of the boxes that follow

    Stage() {
        PrLayoutBoxStyle box = block();
        box.width = prLayoutLengthPx(200);
        box.height = prLayoutLengthPx(200);
        box.position = PrLayoutPosition_Relative;
        stage = f.element(kPrLayoutNodeNone, box);
    }

    // Adds a box under `parent` styled by `box`, a background of `color`, corners of `radius`, and `compositing`,
    // `effects` and `shadows`, if given.
    PrLayoutNode add(PrLayoutNode parent, PrLayoutBoxStyle box, PrColor color,
            const PrLayoutCompositingStyle* PR_NULLABLE compositing = nullptr,
            const PrLayoutEffectStyle* PR_NULLABLE effects = nullptr, PrLayoutShadowIndex shadows = kPrLayoutShadowNone) {
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        PrLayoutDecorationStyle decoration = background(color);
        decoration.shadows = shadows;
        for (PrLayoutLength& length : decoration.radii)
            length = prLayoutLengthPx(radius);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &decoration);
        if (compositing != nullptr)
            record.groups[PrLayoutGroup_Compositing] = prLayoutCompositingStyleIntern(f.tree, compositing);
        if (effects != nullptr)
            record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, effects);
        return prLayoutNodeCreateElement(f.tree, parent, prLayoutStyleIntern(f.tree, &record));
    }

    Array<uint8_t> pixels() {
        f.layout(px(200, 200));
        return render(f.tree, 200, 200);
    }
};

// Returns a block `width` by `height`.
PrLayoutBoxStyle sized(float width, float height) {
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(width);
    box.height = prLayoutLengthPx(height);
    return box;
}

// Returns an absolutely positioned box `width` by `height` at `left`, `top`.
PrLayoutBoxStyle absolute(float left, float top, float width, float height,
        PrLayoutPosition position = PrLayoutPosition_Absolute) {
    PrLayoutBoxStyle box = sized(width, height);
    box.position = position;
    box.inset[PrRectSide_Left] = prLayoutLengthPx(left);
    box.inset[PrRectSide_Top] = prLayoutLengthPx(top);
    return box;
}

constexpr PrColor kGreen{0, 1, 0, 1};
constexpr PrColor kRed{1, 0, 0, 1};
constexpr PrColor kBlue{0, 0, 1, 1};

const char* const kClear = "0 0 0 0";
const char* const kGreenPixel = "0 255 0 255";
const char* const kRedPixel = "255 0 0 255";
const char* const kBluePixel = "0 0 255 255";

// Returns the bounds of a shape's outline in `box`.
PrRect outlineOf(const PrLayoutShape& shape, PrRect box) {
    PrPath* path = prPathCreate();
    prLayoutShapePath(&shape, nullptr, box, path);
    PrRect bounds = prPathVerbCount(path) != 0 ? prPathTightBounds(path) : PrRect{};
    prPathDestroy(path);
    return bounds;
}

bool near(PrRect a, PrRect b) {
    bool same = prF32Abs(a.left - b.left) < 0.05f && prF32Abs(a.top - b.top) < 0.05f &&
        prF32Abs(a.right - b.right) < 0.05f && prF32Abs(a.bottom - b.bottom) < 0.05f;
    if (!same)
        MESSAGE("{" << a.left << ", " << a.top << ", " << a.right << ", " << a.bottom << "}");
    return same;
}

// Returns a group of a basic shape interned in `tree`, clipping in the border box.
PrLayoutCompositingStyle clipShape(PrLayoutTree* tree, const PrLayoutShape& shape) {
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clipKind = PrLayoutClipKind_Shape;
    c.clipShape = prLayoutShapeIntern(tree, &shape);
    return c;
}

// A clip that a picture opens: its geometry's kind, whether its edges are antialiased, and its rectangle and corners. A
// path's shape is left empty.
struct PushedClip {
    PrDrawGeometryKind kind;
    bool antialias;
    PrCornerRect shape;
};

// Returns the one clip with edges that do not snap that the stage's tree opens, which must be the clip path of its box.
// The clips of the boxes' containers snap.
PushedClip clipPathOf(Stage& s) {
    s.f.layout(px(200, 200));
    Painting painted = paintTree(s.f.tree);
    Array<PushedClip> clips;
    harnessWalkPicture(painted.picture, [&](PrDrawItem item, const PrDrawPlace&) {
        if (prDrawItemKind(item) != PrDrawItemKind_Clip)
            return;
        PrDrawClip c = prDrawItemClip(item);
        if (c.edges == PrDrawEdges_Snapped)
            return;
        PushedClip pushed{c.geometry.kind, c.edges == PrDrawEdges_Antialiased, {}};
        if (c.geometry.kind == PrDrawGeometryKind_Rect)
            pushed.shape = PrCornerRect{c.geometry.rect, {}};
        else if (c.geometry.kind == PrDrawGeometryKind_CornerRect)
            pushed.shape = c.geometry.cornerRect;
        clips.push(pushed);
    });
    REQUIRE(clips.count() == 1);
    return clips[0];
}

// Returns true if each corner of `shape` is round, with `radii`.
bool roundCorners(const PrCornerRect& shape, PrVec2 radii) {
    bool same = true;
    for (const PrCorner& corner : shape.corners) {
        same = same && corner.shape == 1 && prF32Abs(corner.radii.x - radii.x) < 0.05f &&
            prF32Abs(corner.radii.y - radii.y) < 0.05f;
    }
    return same;
}

// Returns the nodes of a filter list of one function.
Array<PrDrawFilterNode> nodesOf(const PrLayoutFilter& filter) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prLayoutFilterAppend(&filter, PrDrawFilterInput_Source, PrImageEdgeMode_None, builder);
    const PrDrawFilter* made = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    const PrDrawFilterNode* first = prDrawFilterNodes(made);
    Array<PrDrawFilterNode> nodes;
    nodes.append(first, prDrawFilterNodeCount(made));
    prDrawFilterRelease(made);
    return nodes;
}

// A source that clips to the left half of the reference box, and is hit there.
bool leftHalf(void*, PrRect box, PrDrawRecorder* recorder, PrLayoutSourceMask* out) {
    PrRect half{box.left, box.top, (box.left + box.right) / 2, box.bottom};
    prDrawShape(recorder, prDrawGeometryRect(half), PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    *out = PrLayoutSourceMask{.area = half, .mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
    return true;
}

bool inLeftHalf(void*, PrRect box, PrVec2 point) {
    return point.x < (box.left + box.right) / 2;
}

constexpr PrLayoutSourceFunctions kLeftHalf = {.draw = leftHalf, .contains = inLeftHalf};

// A source that masks to the left half of the reference box, over a region a hundred times the box's size on each axis,
// as an SVG mask's default region in objectBoundingBox units on a large factor gives.
bool leftHalfOfHugeRegion(void*, PrRect box, PrDrawRecorder* recorder, PrLayoutSourceMask* out) {
    PrRect half{box.left, box.top, (box.left + box.right) / 2, box.bottom};
    prDrawShape(recorder, prDrawGeometryRect(half), PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    PrRect region{box.left, box.top, box.left + prRectWidth(box) * 100, box.top + prRectHeight(box) * 100};
    *out = PrLayoutSourceMask{.area = region, .mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
    return true;
}

constexpr PrLayoutSourceFunctions kLeftHalfOfHugeRegion = {.draw = leftHalfOfHugeRegion};

// A source that masks nothing out, over the whole plane.
bool everywhere(void*, PrRect, PrDrawRecorder* recorder, PrLayoutSourceMask* out) {
    PrRect plane{-1e4f, -1e4f, 1e4f, 1e4f};
    prDrawShape(recorder, prDrawGeometryRect(plane), PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    *out = PrLayoutSourceMask{.area = plane, .mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
    return true;
}

constexpr PrLayoutSourceFunctions kEverywhere = {.draw = everywhere};

// A source that is a filter, which floods its box green.
bool floodGreen(void*, PrRect box, PrRect, PrDrawFilterInput, PrDrawFilterBuilder* builder, PrLayoutSourceFilter* out) {
    PrDrawFilterNode flood{.kind = PrDrawFilterKind_Flood, .region = box};
    flood.flood = PR_COLOR16(0, 1, 0, 1);
    *out = PrLayoutSourceFilter{.result = prDrawFilterBuilderAdd(builder, &flood), .region = box};
    return true;
}

constexpr PrLayoutSourceFunctions kFloodGreen = {.filter = floodGreen};

const PrLayoutColorStop kRedStops[] = {
    {.position = prLayoutLengthAuto(), .color = PR_COLOR16(1, 0, 0, 1)},
    {.position = prLayoutLengthAuto(), .color = PR_COLOR16(1, 0, 0, 1)},
};

// Returns a layer of a red gradient `width` by `height` at the top left, drawn once.
PrLayoutBackgroundLayer redLayer(float width, float height) {
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.kind = PrLayoutImageKind_Gradient;
    layer.gradient = prLayoutGradientDefault();
    layer.gradient.stops = kRedStops;
    layer.gradient.stopCount = 2;
    layer.repeatX = PrLayoutBackgroundRepeat_NoRepeat;
    layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    layer.sizeX = prLayoutLengthPx(width);
    layer.sizeY = prLayoutLengthPx(height);
    return layer;
}

// Adds a box under `parent` styled by `box`, with a background of `color` under `count` layers, top layer first.
PrLayoutNode addLayered(Stage& s, PrLayoutNode parent, PrLayoutBoxStyle box, PrColor color,
        const PrLayoutBackgroundLayer* layers, uint32_t count) {
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    PrLayoutDecorationStyle decoration = background(color);
    decoration.backgroundLayers = prLayoutBackgroundIntern(s.f.tree, layers, count);
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &decoration);
    return prLayoutNodeCreateElement(s.f.tree, parent, prLayoutStyleIntern(s.f.tree, &record));
}

// Calls `visit(source)` with the picture source of the mask of each layer that `picture` draws, in order, including
// through the pictures it plays.
template <typename Visit>
void forEachMask(const PrDrawPicture* picture, Visit&& visit) {
    harnessWalkPicture(picture, [&](PrDrawItem item, const PrDrawPlace&) {
        if (prDrawItemKind(item) != PrDrawItemKind_Layer)
            return;
        const PrDrawMask* mask = prDrawItemLayer(item)->mask;
        if (mask != nullptr && mask->brush.image.source.kind == PrDrawSourceKind_Picture)
            visit(mask->brush.image.source);
    });
}

// Appends the areas of the masks of `picture`'s layers, and of the layers of the pictures that those masks read.
void appendMaskAreas(const PrDrawPicture* picture, Array<PrRect>& out) {
    forEachMask(picture, [&](const PrDrawSource& source) {
        out.push(source.rect);
        appendMaskAreas(source.picture, out);
    });
}

// Paints the tree and returns the ids of the pictures that its masks read, in order.
Array<uint64_t> paintedMasks(PrLayoutTree* tree) {
    Painting painted = paintTree(tree);
    Array<uint64_t> ids;
    forEachMask(painted.picture, [&](const PrDrawSource& source) { ids.push(prDrawPictureId(source.picture)); });
    return ids;
}

// A painter that shares its context, fills the left half of what it is given, and counts its calls.
struct HalfPainter {
    uint32_t calls = 0;
    uint32_t references = 0;

    PrLayoutPainter painter() {
        PrLayoutPainter p{};
        p.context = this;
        p.paint = [](void* PR_NULLABLE context, PrVec2 extent, PrDrawRecorder* recorder) {
            ++static_cast<HalfPainter*>(context)->calls;
            prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, extent.x / 2, extent.y}), {.color = PR_COLOR16(0, 0, 0, 1)});
        };
        p.retain = [](void* PR_NULLABLE context) { ++static_cast<HalfPainter*>(context)->references; };
        p.release = [](void* PR_NULLABLE context) { --static_cast<HalfPainter*>(context)->references; };
        return p;
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an inset's insets and corners, and a circle's extent, resolve in the reference box") {
    PrRect box{10, 20, 110, 80};
    PrLayoutShape inset = prLayoutShapeDefault();
    for (PrLayoutLength& side : inset.inset)
        side = prLayoutLengthPercent(10);
    CHECK(near(outlineOf(inset, box), PrRect{20, 26, 100, 74}));
    // A pair of insets that meet leaves no shape.
    inset.inset[PrRectSide_Left] = prLayoutLengthPx(150);
    inset.inset[PrRectSide_Right] = prLayoutLengthPx(50);
    CHECK(near(outlineOf(inset, box), PrRect{}));
    PrLayoutShape circle = prLayoutShapeDefault();
    circle.kind = PrLayoutShapeKind_Circle;
    circle.extentX = PrLayoutRadialExtent_FarthestSide;
    circle.centerX = prLayoutLengthPx(20);
    CHECK(near(outlineOf(circle, box), PrRect{-50, -30, 110, 130}));
    PrLayoutShape ellipse = prLayoutShapeDefault();
    ellipse.kind = PrLayoutShapeKind_Ellipse;
    ellipse.extentX = PrLayoutRadialExtent_Radii;
    ellipse.radiusX = prLayoutLengthPercent(50);
    CHECK(near(outlineOf(ellipse, box), PrRect{10, 20, 110, 80}));
}

TEST_CASE("a polygon's round arcs each vertex, at most half of its shorter side") {
    PrLayoutLength points[] = {
        prLayoutLengthPx(0),   prLayoutLengthPx(0),   prLayoutLengthPx(100), prLayoutLengthPx(0),
        prLayoutLengthPx(100), prLayoutLengthPx(100), prLayoutLengthPx(0),   prLayoutLengthPx(100),
    };
    PrLayoutShape square = prLayoutShapeDefault();
    square.kind = PrLayoutShapeKind_Polygon;
    square.pointCount = 4;
    square.points = points;
    PrPath* path = prPathCreate();
    square.round = 20;
    prLayoutShapePath(&square, nullptr, PrRect{0, 0, 100, 100}, path);
    // The corner's arc keeps it 20 - 20 / sqrt(2) in from the vertex along the diagonal.
    CHECK_FALSE(prPathContains(path, PrVec2{2, 2}, PrPathFillRule_NonZero));
    CHECK(prPathContains(path, PrVec2{8, 8}, PrPathFillRule_NonZero));
    prPathClear(path);
    square.round = 500;
    prLayoutShapePath(&square, nullptr, PrRect{0, 0, 100, 100}, path);
    // Clamped to half a side, the square becomes a circle of radius 50.
    CHECK_FALSE(prPathContains(path, PrVec2{14, 14}, PrPathFillRule_NonZero));
    CHECK(prPathContains(path, PrVec2{50, 2}, PrPathFillRule_NonZero));
    prPathDestroy(path);
}

TEST_CASE("filter functions become nodes that compute in sRGB, as their filter-effects-1 equivalents do") {
    PrLayoutFilter gray{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
    Array<PrDrawFilterNode> nodes = nodesOf(gray);
    REQUIRE(nodes.count() == 1);
    CHECK(nodes[0].kind == PrDrawFilterKind_ColorMatrix);
    CHECK(nodes[0].space == PrColorSpace_Srgb);
    CHECK(nodes[0].matrix.m[0][0] == doctest::Approx(0.2126f));
    PrLayoutFilter invert{.kind = PrLayoutFilterKind_Invert, .amount = 1};
    // Transfers of linear functions become color matrices.
    nodes = nodesOf(invert);
    CHECK(nodes[0].kind == PrDrawFilterKind_ColorMatrix);
    CHECK(nodes[0].matrix.m[0][0] == -1);
    CHECK(nodes[0].matrix.m[0][4] == 1);
    CHECK(nodes[0].matrix.m[3][3] == 1);
    PrLayoutFilter opacity{.kind = PrLayoutFilterKind_Opacity, .amount = 0.25f};
    nodes = nodesOf(opacity);
    CHECK(nodes[0].matrix.m[3][3] == 0.25f);
    PrLayoutFilter contrast{.kind = PrLayoutFilterKind_Contrast, .amount = 2};
    nodes = nodesOf(contrast);
    CHECK(nodes[0].matrix.m[1][4] == -0.5f);
    PrLayoutFilter blur{.kind = PrLayoutFilterKind_Blur, .amount = 3};
    nodes = nodesOf(blur);
    CHECK(nodes[0].kind == PrDrawFilterKind_Blur);
    CHECK(nodes[0].blur.sigma.x == 3);
    CHECK(nodes[0].blur.edge == PrImageEdgeMode_None);
    PrLayoutFilter shadow{.kind = PrLayoutFilterKind_DropShadow, .offset = {1, 2}, .sigma = 3};
    nodes = nodesOf(shadow);
    CHECK(nodes[0].kind == PrDrawFilterKind_Shadow);
    CHECK(nodes[0].shadow.offset.y == 2);
}

TEST_CASE("a clip path of a basic shape clips the box and what it holds, without moving either") {
    Stage s;
    PrLayoutShape inset = prLayoutShapeDefault();
    for (PrLayoutLength& side : inset.inset)
        side = prLayoutLengthPx(10);
    PrLayoutCompositingStyle c = clipShape(s.f.tree, inset);
    PrLayoutNode box = s.add(s.stage, sized(100, 100), kGreen, &c);
    PrLayoutNode child = s.add(box, sized(150, 20), kBlue);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 5, 50) == kClear);
    CHECK(pixel(pixels, 200, 50, 50) == kGreenPixel);
    CHECK(pixel(pixels, 200, 50, 15) == kBluePixel);
    CHECK(pixel(pixels, 200, 120, 15) == kClear);
    CHECK(near(s.f.bounds(child), PrRect{0, 0, 150, 20}));
    CHECK(verified(s.f.tree));
}

TEST_CASE("an inset, a circle and an ellipse clip as rectangles with corners, and a polygon clips as a path") {
    // An inset without corners is a clip rectangle, with the edges of the path it outlines.
    PrLayoutShape inset = prLayoutShapeDefault();
    for (PrLayoutLength& side : inset.inset)
        side = prLayoutLengthPx(10);
    Stage a;
    PrLayoutCompositingStyle c = clipShape(a.f.tree, inset);
    a.add(a.stage, sized(100, 80), kGreen, &c);
    PushedClip clip = clipPathOf(a);
    CHECK(clip.kind == PrDrawGeometryKind_Rect);
    CHECK(clip.antialias);
    CHECK(near(clip.shape.rect, PrRect{10, 10, 90, 70}));
    // inset(4px 0 round 3px).
    inset.inset[PrRectSide_Left] = prLayoutLengthPx(0);
    inset.inset[PrRectSide_Right] = prLayoutLengthPx(0);
    inset.inset[PrRectSide_Top] = prLayoutLengthPx(4);
    inset.inset[PrRectSide_Bottom] = prLayoutLengthPx(4);
    for (uint32_t i = 0; i < 8; ++i)
        inset.radii[i] = prLayoutLengthPx(3);
    Stage b;
    c = clipShape(b.f.tree, inset);
    b.add(b.stage, sized(100, 80), kGreen, &c);
    clip = clipPathOf(b);
    CHECK(clip.kind == PrDrawGeometryKind_CornerRect);
    CHECK(clip.antialias);
    CHECK(near(clip.shape.rect, PrRect{0, 4, 100, 76}));
    CHECK(roundCorners(clip.shape, PrVec2{3, 3}));
    for (uint32_t i = 0; i < 8; i += 2)
        inset.radii[i] = prLayoutLengthPercent(80);
    Stage d;
    c = clipShape(d.f.tree, inset);
    d.add(d.stage, sized(100, 80), kGreen, &c);
    clip = clipPathOf(d);
    // Horizontal radii of 80% of the reference box's width overlap on a side 100px long, so every radius scales by 5/8
    // (css-backgrounds-3/#corner-overlap).
    CHECK(roundCorners(clip.shape, PrVec2{50, 1.875f}));
    // circle() is the largest circle in the box about its middle, and ellipse() the largest ellipse.
    PrLayoutShape circle = prLayoutShapeDefault();
    circle.kind = PrLayoutShapeKind_Circle;
    Stage e;
    c = clipShape(e.f.tree, circle);
    e.add(e.stage, sized(100, 80), kGreen, &c);
    clip = clipPathOf(e);
    CHECK(clip.kind == PrDrawGeometryKind_CornerRect);
    CHECK(near(clip.shape.rect, PrRect{10, 0, 90, 80}));
    CHECK(roundCorners(clip.shape, PrVec2{40, 40}));
    PrLayoutShape ellipse = prLayoutShapeDefault();
    ellipse.kind = PrLayoutShapeKind_Ellipse;
    ellipse.extentX = PrLayoutRadialExtent_Radii;
    ellipse.radiusX = prLayoutLengthPercent(25);
    ellipse.centerX = prLayoutLengthPx(30);
    Stage g;
    c = clipShape(g.f.tree, ellipse);
    g.add(g.stage, sized(100, 80), kGreen, &c);
    clip = clipPathOf(g);
    CHECK(clip.kind == PrDrawGeometryKind_CornerRect);
    CHECK(near(clip.shape.rect, PrRect{5, 0, 55, 80}));
    CHECK(roundCorners(clip.shape, PrVec2{25, 40}));
    PrLayoutLength points[] = {
        prLayoutLengthPx(0), prLayoutLengthPx(0), prLayoutLengthPx(100), prLayoutLengthPx(0),
        prLayoutLengthPx(0), prLayoutLengthPx(80),
    };
    PrLayoutShape triangle = prLayoutShapeDefault();
    triangle.kind = PrLayoutShapeKind_Polygon;
    triangle.pointCount = 3;
    triangle.points = points;
    Stage h;
    c = clipShape(h.f.tree, triangle);
    h.add(h.stage, sized(100, 80), kGreen, &c);
    CHECK(clipPathOf(h).kind == PrDrawGeometryKind_Path);
}

TEST_CASE("a corner rectangle of a clip path is hit where it is drawn, by the curves of its corners") {
    Stage s;
    PrLayoutShape inset = prLayoutShapeDefault();
    for (PrLayoutLength& radius : inset.radii)
        radius = prLayoutLengthPx(40);
    PrLayoutCompositingStyle c = clipShape(s.f.tree, inset);
    PrLayoutNode clipped = s.add(s.stage, sized(100, 100), kGreen, &c);
    Array<uint8_t> pixels = s.pixels();
    // (10.5, 10.5) lies outside the quarter circle of radius 40 about (40, 40), and (15.5, 15.5) inside it.
    CHECK(pixel(pixels, 200, 10, 10) == kClear);
    CHECK(pixel(pixels, 200, 15, 15) == kGreenPixel);
    CHECK(s.f.hit(PrVec2{10.5f, 10.5f}) == s.stage);
    CHECK(s.f.hit(PrVec2{15.5f, 15.5f}) == clipped);
    // An inset whose sides meet clips everything away, and the box is hit nowhere.
    Stage t;
    inset.inset[PrRectSide_Top] = prLayoutLengthPercent(60);
    inset.inset[PrRectSide_Bottom] = prLayoutLengthPercent(60);
    c = clipShape(t.f.tree, inset);
    t.add(t.stage, sized(100, 100), kGreen, &c);
    pixels = t.pixels();
    CHECK(pixel(pixels, 200, 50, 50) == kClear);
    CHECK(t.f.hit(PrVec2{50, 50}) == t.stage);
}

TEST_CASE("a clip path of a reference box takes the box's corners, from the border box's radii") {
    Stage s;
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clipKind = PrLayoutClipKind_Box;
    c.clipBox = PrLayoutGeometryBox_BorderBox;
    s.radius = 40;
    s.add(s.stage, sized(100, 100), kGreen, &c);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 3, 3) == kClear);
    CHECK(pixel(pixels, 200, 50, 3) == kGreenPixel);
    PushedClip clip = clipPathOf(s);
    CHECK(clip.kind == PrDrawGeometryKind_CornerRect);
    CHECK(near(clip.shape.rect, PrRect{0, 0, 100, 100}));
    CHECK(roundCorners(clip.shape, PrVec2{40, 40}));
    // The padding box's corners are the border box's, less the border.
    PrLayoutBoxStyle bordered = sized(100, 100);
    for (PrLayoutUnit& width : bordered.border)
        width = prLayoutUnitFromPx(10);
    c.clipBox = PrLayoutGeometryBox_PaddingBox;
    Stage t;
    t.radius = 40;
    t.add(t.stage, bordered, kGreen, &c);
    pixels = t.pixels();
    CHECK(pixel(pixels, 200, 5, 50) == kClear);
    CHECK(pixel(pixels, 200, 15, 50) == kGreenPixel);
    CHECK(pixel(pixels, 200, 13, 13) == kClear);
}

TEST_CASE("a box's background and border follow its corners, and it is hit only within them") {
    Stage s;
    s.radius = 40;
    PrLayoutNode box = s.add(s.stage, sized(100, 100), kGreen);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 3, 3) == kClear);
    CHECK(pixel(pixels, 200, 96, 96) == kClear);
    CHECK(pixel(pixels, 200, 50, 3) == kGreenPixel);
    CHECK(pixel(pixels, 200, 15, 15) == kGreenPixel);
    CHECK(s.f.hit(PrVec2{3, 3}) == s.stage);
    CHECK(s.f.hit(PrVec2{15, 15}) == box);
    CHECK(verified(s.f.tree));
}

TEST_CASE("a container clips its content to the curves of its padding box") {
    Stage s;
    s.radius = 40;
    PrLayoutBoxStyle clip = sized(100, 100);
    clip.overflowX = PrLayoutOverflow_Hidden;
    clip.overflowY = PrLayoutOverflow_Hidden;
    for (PrLayoutUnit& width : clip.border)
        width = prLayoutUnitFromPx(10);
    PrLayoutNode container = s.add(s.stage, clip, PrColor{0, 0, 0, 0});
    s.radius = 0;
    PrLayoutNode child = s.add(container, sized(150, 150), kBlue);
    Array<uint8_t> pixels = s.pixels();
    // The padding box's corners are the border box's less the border: 30px about (40, 40).
    CHECK(pixel(pixels, 200, 13, 13) == kClear);
    CHECK(pixel(pixels, 200, 50, 12) == kBluePixel);
    CHECK(pixel(pixels, 200, 22, 22) == kBluePixel);
    CHECK(s.f.hit(PrVec2{13, 13}) == container);
    CHECK(s.f.hit(PrVec2{22, 22}) == child);
    CHECK(verified(s.f.tree));
}

TEST_CASE("a change of corners paints the box again, and its clip path of the border box with it") {
    Stage s;
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clipKind = PrLayoutClipKind_Box;
    c.clipBox = PrLayoutGeometryBox_BorderBox;
    PrLayoutNode box = s.add(s.stage, sized(100, 100), kGreen, &c);
    PrLayoutNode child = s.add(box, sized(100, 100), kBlue);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 3, 3) == kBluePixel);
    PrLayoutDecorationStyle decoration = background(kGreen);
    for (PrLayoutLength& length : decoration.radii)
        length = prLayoutLengthPx(40);
    PrLayoutStyle record = prLayoutStyleRecord(s.f.tree, prLayoutNodeStyle(s.f.tree, box));
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &decoration);
    prLayoutNodeSetStyle(s.f.tree, box, prLayoutStyleIntern(s.f.tree, &record));
    pixels = s.pixels();
    CHECK(pixel(pixels, 200, 3, 3) == kClear);
    CHECK(pixel(pixels, 200, 50, 50) == kBluePixel);
    CHECK(s.f.hit(PrVec2{3, 3}) == s.stage);
    CHECK(s.f.hit(PrVec2{50, 50}) == child);
    CHECK(verified(s.f.tree));
}

TEST_CASE("the clip rectangle clips a box and what it holds, as a container that makes no stacking context") {
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clips = true;
    c.clip[PrRectSide_Top] = prLayoutLengthPx(10);
    c.clip[PrRectSide_Right] = prLayoutLengthPx(60);
    c.clip[PrRectSide_Bottom] = prLayoutLengthAuto();
    c.clip[PrRectSide_Left] = prLayoutLengthPx(-20);
    Stage s;
    PrLayoutBoxStyle box = absolute(0, 0, 100, 100);
    box.clipped = 1;
    PrLayoutNode clipped = s.add(s.stage, box, kGreen, &c);
    // The child at z-index 3 stacks in the stage's context, over the red box at 2 that follows, and is still clipped.
    PrLayoutBoxStyle above = absolute(0, 0, 150, 100);
    above.zIndexed = 1;
    PrLayoutEffectStyle level = prLayoutEffectStyleDefault();
    level.zIndex = 3;
    s.add(clipped, above, kBlue, nullptr, &level);
    PrLayoutBoxStyle middle = absolute(20, 40, 20, 20);
    middle.zIndexed = 1;
    PrLayoutEffectStyle two = prLayoutEffectStyleDefault();
    two.zIndex = 2;
    s.add(s.stage, middle, kRed, nullptr, &two);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 30, 5) == kClear);
    CHECK(pixel(pixels, 200, 30, 95) == kBluePixel);
    CHECK(pixel(pixels, 200, 30, 50) == kBluePixel);
    CHECK(pixel(pixels, 200, 70, 50) == kClear);
    CHECK(s.f.hit(PrVec2{30, 50}) != clipped);
    CHECK(s.f.hit(PrVec2{70, 50}) == s.stage);
    const PrLayoutScene* scene = prLayoutTreeScene(s.f.tree);
    CHECK_FALSE(prLayoutSceneHasLayer(scene, clipped));
    prLayoutSceneRelease(scene);
    CHECK(verified(s.f.tree));
}

TEST_CASE("hit testing follows a clip rectangle that changes without a layout") {
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clips = true;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        c.clip[side] = prLayoutLengthAuto();
    c.clip[PrRectSide_Right] = prLayoutLengthPx(60);
    Stage s;
    PrLayoutBoxStyle box = absolute(0, 0, 100, 100);
    box.clipped = 1;
    PrLayoutNode clipped = s.add(s.stage, box, kGreen, &c);
    PrLayoutNode child = s.add(clipped, sized(150, 100), kBlue);
    s.f.layout(px(200, 200));
    // The first hit test caches the clipped box's area, which the clip cuts at 60.
    CHECK(s.f.hit(PrVec2{30, 50}) == child);
    CHECK(s.f.hit(PrVec2{120, 50}) == s.stage);
    c.clip[PrRectSide_Right] = prLayoutLengthPx(140);
    PrLayoutStyle record = prLayoutStyleRecord(s.f.tree, prLayoutNodeStyle(s.f.tree, clipped));
    record.groups[PrLayoutGroup_Compositing] = prLayoutCompositingStyleIntern(s.f.tree, &c);
    prLayoutNodeSetStyle(s.f.tree, clipped, prLayoutStyleIntern(s.f.tree, &record));
    s.f.layout(px(200, 200));
    CHECK(s.f.hit(PrVec2{120, 50}) == child);
    CHECK(s.f.hit(PrVec2{145, 50}) == s.stage);
}

TEST_CASE("a scroll container's clip rectangle clips its scrollbars, as its recordings come and go") {
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clips = true;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        c.clip[side] = prLayoutLengthPx(side == PrRectSide_Top || side == PrRectSide_Left ? 10 : 90);
    Stage s;
    PrLayoutBoxStyle box = absolute(0, 0, 100, 100);
    box.clipped = 1;
    box.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode scroller = s.add(s.stage, box, kGreen, &c);
    s.add(scroller, sized(80, 400), kBlue);
    // Two boxes beside the scroller whose styles a third takes in turn.
    PrLayoutStyleIndex styles[2] = {
        prLayoutNodeStyle(s.f.tree, s.add(s.stage, absolute(120, 0, 30, 30), kRed)),
        prLayoutNodeStyle(s.f.tree, s.add(s.stage, absolute(120, 60, 30, 30), kRed)),
    };
    PrLayoutNode other = s.add(s.stage, absolute(160, 0, 30, 30), kRed);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 5, 50) == kClear);
    CHECK(pixel(pixels, 200, 50, 50) == kBluePixel);
    CHECK(verified(s.f.tree));
    // Recording the stage again keeps what it can of the nodes of the last recording, the scrollbars' among them.
    for (uint32_t i = 0; i < 2; ++i) {
        prLayoutNodeSetStyle(s.f.tree, other, styles[i]);
        pixels = s.pixels();
        CHECK(pixel(pixels, 200, 50, 50) == kBluePixel);
        CHECK(verified(s.f.tree));
    }
}

TEST_CASE("a clip path clips where a box is hit, and a mask does not") {
    Stage s;
    PrLayoutShape circle = prLayoutShapeDefault();
    circle.kind = PrLayoutShapeKind_Circle;
    PrLayoutCompositingStyle c = clipShape(s.f.tree, circle);
    PrLayoutNode clipped = s.add(s.stage, sized(100, 100), kGreen, &c);
    PrLayoutMaskLayer layer = prLayoutMaskLayerDefault();
    PrLayoutMask mask{.layerCount = 1, .layers = &layer, .border = prLayoutMaskBorderDefault()};
    PrLayoutCompositingStyle m = prLayoutCompositingStyleDefault();
    m.mask = prLayoutMaskIntern(s.f.tree, &mask);
    PrLayoutNode masked = s.add(s.stage, sized(100, 100), kGreen, &m);
    s.f.layout(px(200, 200));
    CHECK(s.f.hit(PrVec2{50, 50}) == clipped);
    CHECK(s.f.hit(PrVec2{3, 3}) == s.stage);
    // A transparent mask layer leaves nothing drawn, and the box is hit all the same.
    CHECK(s.f.hit(PrVec2{3, 103}) == masked);
}

TEST_CASE("a clip path from a source clips the box to what the source draws, and to where it is hit") {
    Stage s;
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.clipKind = PrLayoutClipKind_Source;
    c.clipSource = PrLayoutSource{.functions = &kLeftHalf};
    PrLayoutNode box = s.add(s.stage, sized(100, 100), kGreen, &c);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 25, 50) == kGreenPixel);
    CHECK(pixel(pixels, 200, 75, 50) == kClear);
    CHECK(s.f.hit(PrVec2{25, 50}) == box);
    CHECK(s.f.hit(PrVec2{75, 50}) == s.stage);
}

TEST_CASE("a mask whose region is far larger than the box covers no more than the box's content inks") {
    for (uint32_t count = 1; count <= 2; ++count) {
        Stage s;
        // One layer, or two that intersect, each the left half over a region a hundred times the box.
        PrLayoutMaskLayer layers[2] = {prLayoutMaskLayerDefault(), prLayoutMaskLayerDefault()};
        for (PrLayoutMaskLayer& layer : layers)
            layer.source = PrLayoutSource{.functions = &kLeftHalfOfHugeRegion};
        layers[0].composite = PrDrawComposite_SourceIn;
        PrLayoutMask mask{.layerCount = count, .layers = layers, .border = prLayoutMaskBorderDefault()};
        PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
        c.mask = prLayoutMaskIntern(s.f.tree, &mask);
        s.add(s.stage, sized(100, 100), kGreen, &c);
        Array<uint8_t> pixels = s.pixels();
        CHECK(pixel(pixels, 200, 25, 50) == kGreenPixel);
        CHECK(pixel(pixels, 200, 75, 50) == kClear);
        CHECK(pixel(pixels, 200, 25, 150) == kClear);
        Painting painted = paintTree(s.f.tree);
        Array<PrRect> areas;
        appendMaskAreas(painted.picture, areas);
        // The mask of the box, and those of its layers when they composite, each within the box's 100 by 100.
        CHECK(areas.count() == (count == 1 ? 1u : 3u));
        for (const PrRect& area : areas) {
            CHECK(prRectWidth(area) <= 100);
            CHECK(prRectHeight(area) <= 100);
        }
    }
}

TEST_CASE("mask layers place their images as backgrounds do, and composite from the bottom layer up") {
    Stage s;
    PrLayoutColorStop stops[] = {
        {.position = prLayoutLengthAuto(), .color = PR_COLOR16(0, 0, 0, 1)},
        {.position = prLayoutLengthAuto(), .color = PR_COLOR16(0, 0, 0, 0)},
    };
    PrLayoutMaskLayer layers[2] = {prLayoutMaskLayerDefault(), prLayoutMaskLayerDefault()};
    // The top layer, a gradient from opaque at the left to transparent at the right, in the left half alone.
    layers[0].image.kind = PrLayoutImageKind_Gradient;
    layers[0].image.gradient = prLayoutGradientDefault();
    layers[0].image.gradient.angle = 90;
    layers[0].image.gradient.stops = stops;
    layers[0].image.gradient.stopCount = 2;
    layers[0].image.repeatX = PrLayoutBackgroundRepeat_NoRepeat;
    layers[0].image.sizeX = prLayoutLengthPercent(50);
    // The bottom layer, an opaque gradient over the bottom half, which the top layer subtracts from.
    PrLayoutColorStop opaque[] = {
        {.position = prLayoutLengthAuto(), .color = PR_COLOR16(0, 0, 0, 1)},
        {.position = prLayoutLengthAuto(), .color = PR_COLOR16(0, 0, 0, 1)},
    };
    layers[1].image.kind = PrLayoutImageKind_Gradient;
    layers[1].image.gradient = prLayoutGradientDefault();
    layers[1].image.gradient.stops = opaque;
    layers[1].image.gradient.stopCount = 2;
    layers[1].image.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    layers[1].image.sizeY = prLayoutLengthPercent(50);
    layers[1].image.positionY = prLayoutLengthPercent(100);
    layers[0].composite = PrDrawComposite_Xor;
    PrLayoutMask mask{.layerCount = 2, .layers = layers, .border = prLayoutMaskBorderDefault()};
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.mask = prLayoutMaskIntern(s.f.tree, &mask);
    s.add(s.stage, sized(100, 100), kGreen, &c);
    Array<uint8_t> pixels = s.pixels();
    // Exclusion: the top layer alone at the top left, the bottom layer alone at the bottom right, and nearly neither
    // where both are nearly opaque. Pixels are premultiplied.
    CHECK(pixel(pixels, 200, 1, 25) == "0 247 0 247");
    CHECK(pixel(pixels, 200, 75, 25) == kClear);
    CHECK(pixel(pixels, 200, 75, 75) == kGreenPixel);
    CHECK(pixel(pixels, 200, 1, 75) == "0 8 0 8");
}

TEST_CASE("a mask border masks the border image area by its nine pieces, and the middle masks nothing without fill") {
    // An image 30 by 30, opaque in its 10px frame and transparent in its middle.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    const PrRect frame[] = {{0, 0, 30, 10}, {0, 20, 30, 30}, {0, 10, 10, 20}, {20, 10, 30, 20}};
    for (const PrRect& rect : frame) {
        PrDrawGeometry geometry = prDrawGeometryRect(rect);
        prDrawShape(recorder, geometry, PrDrawPaint{.color = PR_COLOR16(0, 0, 0, 1)});
    }
    const PrDrawPicture* image = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    const bool fills[] = {false, true};
    for (bool fill : fills) {
        Stage s;
        PrLayoutMask mask{.border = prLayoutMaskBorderDefault()};
        mask.border.image.kind = PrLayoutImageKind_Picture;
        mask.border.image.picture = image;
        mask.border.image.natural = natural(30, 30);
        for (PrLayoutLength& slice : mask.border.slice)
            slice = prLayoutLengthPx(10);
        mask.border.fill = fill;
        PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
        c.mask = prLayoutMaskIntern(s.f.tree, &mask);
        s.add(s.stage, sized(100, 100), kGreen, &c);
        Array<uint8_t> pixels = s.pixels();
        CHECK(pixel(pixels, 200, 5, 50) == kGreenPixel);
        CHECK(pixel(pixels, 200, 50, 50) == (fill ? kClear : kGreenPixel));
    }
    prDrawPictureRelease(image);
}

TEST_CASE("a filter applies to the box and what it holds, and holds the boxes out of flow in it") {
    Stage s;
    PrLayoutFilter gray{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.filter = prLayoutFilterIntern(s.f.tree, &gray, 1);
    PrLayoutBoxStyle box = sized(100, 100);
    box.margin[PrRectSide_Top] = prLayoutLengthPx(50);
    box.filtered = 1;
    PrLayoutNode filtered = s.add(s.stage, box, kRed, &c);
    PrLayoutNode fixed = s.add(filtered, absolute(10, 10, 20, 20, PrLayoutPosition_Fixed), kBlue);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 80, 80) == "54 54 54 255");
    CHECK(near(s.f.bounds(fixed), PrRect{10, 60, 30, 80}));
    CHECK(pixel(pixels, 200, 20, 70) == "18 18 18 255");
}

TEST_CASE("a mask covers the whole of the box's shadow, as far as the shadow's blur reaches") {
    // A shadow of sigma 10 shows faintly at 22 pixels from the box, past its blur radius of 20, with a mask that covers
    // everything or without one.
    for (uint32_t pass = 0; pass < 2; ++pass) {
        bool masked = pass == 1;
        CAPTURE(masked);
        Stage s;
        PrLayoutShadow shadow{.blur = 20, .color = prColor16FromColor(PrColor{0, 0, 0, 1})};
        PrLayoutMaskLayer layer = prLayoutMaskLayerDefault();
        layer.source = PrLayoutSource{.functions = &kEverywhere};
        PrLayoutMask mask{.layerCount = 1, .layers = &layer, .border = prLayoutMaskBorderDefault()};
        PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
        c.mask = masked ? prLayoutMaskIntern(s.f.tree, &mask) : kPrLayoutMaskNone;
        s.add(s.stage, absolute(70, 70, 60, 60), kRed, &c, nullptr, prLayoutShadowIntern(s.f.tree, &shadow, 1));
        Array<uint8_t> pixels = s.pixels();
        CHECK(pixels[(100 * 200 + 48) * 4 + 3] > 0);
        CHECK(pixel(pixels, 200, 10, 100) == kClear);
    }
}

TEST_CASE("a backdrop filter filters what lies beneath the box, within its border box") {
    Stage s;
    PrLayoutNode under = s.add(s.stage, sized(200, 100), kRed);
    PrLayoutFilter gray{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.backdrop = prLayoutFilterIntern(s.f.tree, &gray, 1);
    PrLayoutBoxStyle box = absolute(50, 0, 50, 50);
    box.filtered = 1;
    s.add(s.stage, box, PrColor{0, 0, 0, 0}, &c);
    (void)under;
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 75, 25) == "54 54 54 255");
    CHECK(pixel(pixels, 200, 25, 25) == kRedPixel);
    CHECK(pixel(pixels, 200, 75, 75) == kRedPixel);
}

TEST_CASE("an invisible box filters nothing beneath it, though a visible child of it shows") {
    Stage s;
    s.add(s.stage, sized(200, 100), kRed);
    PrLayoutFilter gray{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.backdrop = prLayoutFilterIntern(s.f.tree, &gray, 1);
    PrLayoutBoxStyle box = absolute(50, 0, 100, 50);
    box.filtered = 1;
    PrLayoutNode hidden = s.add(s.stage, box, PrColor{0, 0, 1, 1}, &c);
    PrLayoutStyle record = prLayoutStyleRecord(s.f.tree, prLayoutNodeStyle(s.f.tree, hidden));
    PrLayoutColorStyle color = prLayoutColorStyleDefault();
    color.visibility = PrLayoutVisibility_Hidden;
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(s.f.tree, &color);
    prLayoutNodeSetStyle(s.f.tree, hidden, prLayoutStyleIntern(s.f.tree, &record));
    PrLayoutColorStyle shown = prLayoutColorStyleDefault();
    PrLayoutStyle child = prLayoutStyleDefault();
    PrLayoutBoxStyle childBox = sized(20, 20);
    child.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &childBox);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    child.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &green);
    child.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(s.f.tree, &shown);
    prLayoutNodeCreateElement(s.f.tree, hidden, prLayoutStyleIntern(s.f.tree, &child));
    Array<uint8_t> pixels = s.pixels();
    // Neither the box's background nor its backdrop filter draws, and its child does.
    CHECK(pixel(pixels, 200, 100, 30) == kRedPixel);
    CHECK(pixel(pixels, 200, 60, 10) == kGreenPixel);
}

TEST_CASE("a box that blends multiplies what lies beneath it, up to the group of the box around it") {
    Stage s;
    PrLayoutCompositingStyle multiply = prLayoutCompositingStyleDefault();
    multiply.blendMode = PrDrawBlendMode_Multiply;
    s.add(s.stage, sized(200, 50), PrColor{1, 1, 0, 1});
    PrLayoutBoxStyle over = sized(100, 50);
    over.margin[PrRectSide_Top] = prLayoutLengthPx(-50);
    s.add(s.stage, over, PrColor{0, 1, 1, 1}, &multiply);
    // Inside a box with opacity, which isolates it, nothing lies beneath it in its group.
    PrLayoutEffectStyle faded = prLayoutEffectStyleDefault();
    faded.opacity = 0.999f;
    PrLayoutNode group = s.add(s.stage, sized(200, 50), PrColor{0, 0, 0, 0}, nullptr, &faded);
    s.add(group, sized(100, 50), PrColor{0, 1, 1, 1}, &multiply);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 50, 25) == kGreenPixel);
    CHECK(pixel(pixels, 200, 150, 25) == "255 255 0 255");
    CHECK(pixel(pixels, 200, 50, 75) == "0 255 255 255");
}

TEST_CASE("what blends in the root blends with the root's background, and not with the canvas color beneath it") {
    // The root's group is the page group, whose backdrop is transparent and which holds the root's background
    // (compositing-1/#pagebackdrop). Cyan multiplies a yellow background to green, and stays cyan over a yellow canvas.
    Stage s;
    PrLayoutCompositingStyle multiply = prLayoutCompositingStyleDefault();
    multiply.blendMode = PrDrawBlendMode_Multiply;
    s.add(s.stage, sized(100, 50), PrColor{0, 1, 1, 1}, &multiply);
    const char* expected = nullptr;
    SUBCASE("the root's background") {
        PrLayoutStyle record = prLayoutStyleDefault();
        PrLayoutBoxStyle box = block();
        box.width = prLayoutLengthPx(200);
        box.height = prLayoutLengthPx(200);
        box.position = PrLayoutPosition_Relative;
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
        PrLayoutDecorationStyle yellow = background(PrColor{1, 1, 0, 1});
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &yellow);
        prLayoutNodeSetStyle(s.f.tree, s.stage, prLayoutStyleIntern(s.f.tree, &record));
        expected = kGreenPixel;
    }
    SUBCASE("the canvas color beneath a root without a background") {
        prLayoutTreeSetCanvasColor(s.f.tree, prColor16FromColor(PrColor{1, 1, 0, 1}));
        expected = "0 255 255 255";
    }
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 50, 25) == expected);
    // Beside the box, the canvas shows yellow either way.
    CHECK(pixel(pixels, 200, 150, 25) == "255 255 0 255");
    CHECK(verified(s.f.tree));
}

TEST_CASE("the canvas color of a scene whose root plays in the page group is the host's alone") {
    // The page group draws the root's background, so the fill beneath it, which a host that fills the canvas itself
    // reads, holds only the canvas color that the host set (compositing-1/#pagebackdrop).
    Stage s;
    prLayoutTreeSetCanvasColor(s.f.tree, prColor16FromColor(PrColor{1, 1, 1, 1}));
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = sized(200, 200);
    box.position = PrLayoutPosition_Relative;
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    PrLayoutDecorationStyle yellow = background(PrColor{1, 1, 0, 1});
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &yellow);
    prLayoutNodeSetStyle(s.f.tree, s.stage, prLayoutStyleIntern(s.f.tree, &record));
    PrLayoutCompositingStyle multiply = prLayoutCompositingStyleDefault();
    SUBCASE("nothing blends: the root's background over the host's color") {
        s.add(s.stage, sized(100, 50), PrColor{0, 1, 1, 1});
        s.pixels();
        const PrLayoutScene* scene = prLayoutTreeScene(s.f.tree);
        PrColor color = prColorFromColor16(prLayoutSceneCanvasColor(scene));
        CHECK((color.r == 1 && color.g == 1 && color.b == 0 && color.a == 1));
        prLayoutSceneRelease(scene);
    }
    SUBCASE("something blends: the host's color alone") {
        multiply.blendMode = PrDrawBlendMode_Multiply;
        s.add(s.stage, sized(100, 50), PrColor{0, 1, 1, 1}, &multiply);
        Array<uint8_t> pixels = s.pixels();
        const PrLayoutScene* scene = prLayoutTreeScene(s.f.tree);
        PrColor color = prColorFromColor16(prLayoutSceneCanvasColor(scene));
        CHECK((color.r == 1 && color.g == 1 && color.b == 1 && color.a == 1));
        prLayoutSceneRelease(scene);
        // The root's background still paints once, in the group.
        CHECK(pixel(pixels, 200, 150, 25) == "255 255 0 255");
    }
    CHECK(verified(s.f.tree));
}

TEST_CASE("every stacking context isolates what blends in it, and takes a layer only while something does") {
    Stage s;
    // Yellow under a positioned box at z-index 0, a stacking context with no effect of its own.
    s.add(s.stage, absolute(0, 0, 200, 50), PrColor{1, 1, 0, 1});
    PrLayoutBoxStyle context = absolute(0, 0, 200, 50);
    context.zIndexed = 1;
    PrLayoutNode holder = s.add(s.stage, context, PrColor{0, 0, 0, 0});
    PrLayoutCompositingStyle multiply = prLayoutCompositingStyleDefault();
    multiply.blendMode = PrDrawBlendMode_Multiply;
    PrLayoutNode child = s.add(holder, sized(100, 50), PrColor{0, 1, 1, 1}, &multiply);
    Array<uint8_t> pixels = s.pixels();
    // Cyan multiplies nothing in the context's group, so it stays cyan over the yellow.
    CHECK(pixel(pixels, 200, 50, 25) == "0 255 255 255");
    const PrLayoutScene* scene = prLayoutTreeScene(s.f.tree);
    CHECK(prLayoutSceneHasLayer(scene, holder));
    prLayoutSceneRelease(scene);
    // Once nothing blends, the context paints in the recording around it.
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = sized(100, 50);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    PrLayoutDecorationStyle decoration = background(PrColor{0, 1, 1, 1});
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &decoration);
    prLayoutNodeSetStyle(s.f.tree, child, prLayoutStyleIntern(s.f.tree, &record));
    pixels = s.pixels();
    CHECK(pixel(pixels, 200, 50, 25) == "0 255 255 255");
    scene = prLayoutTreeScene(s.f.tree);
    CHECK_FALSE(prLayoutSceneHasLayer(scene, holder));
    prLayoutSceneRelease(scene);
    CHECK(verified(s.f.tree));
}

TEST_CASE("a compositing group makes a stacking context, and a change to it records no layer again") {
    Stage s;
    PrLayoutCompositingStyle isolated = prLayoutCompositingStyleDefault();
    isolated.isolated = true;
    PrLayoutBoxStyle parent = sized(100, 100);
    PrLayoutNode box = s.add(s.stage, parent, kRed, &isolated);
    PrLayoutBoxStyle under = absolute(0, 0, 50, 50, PrLayoutPosition_Absolute);
    under.zIndexed = 1;
    PrLayoutEffectStyle level = prLayoutEffectStyleDefault();
    level.zIndex = -1;
    s.add(box, under, kBlue, nullptr, &level);
    Array<uint8_t> pixels = s.pixels();
    // The child at z-index -1 stacks in the box's context, over its background.
    CHECK(pixel(pixels, 200, 25, 25) == kBluePixel);
    const PrLayoutScene* scene = prLayoutTreeScene(s.f.tree);
    CHECK(prLayoutSceneHasLayer(scene, box));
    prLayoutSceneRelease(scene);
    CHECK(verified(s.f.tree));
}

TEST_CASE("a backdrop root bounds what a backdrop filter in it reads, though it applies nothing itself") {
    const bool roots[] = {false, true};
    for (bool root : roots) {
        Stage s;
        s.add(s.stage, absolute(0, 0, 200, 50), kRed);
        PrLayoutCompositingStyle anticipated = prLayoutCompositingStyleDefault();
        anticipated.backdropRoot = root;
        PrLayoutBoxStyle parent = absolute(0, 0, 100, 50);
        PrLayoutNode holder = s.add(s.stage, parent, PrColor{0, 0, 0, 0}, &anticipated);
        PrLayoutFilter gray{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
        PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
        c.backdrop = prLayoutFilterIntern(s.f.tree, &gray, 1);
        PrLayoutBoxStyle box = absolute(100, 0, 50, 50);
        box.filtered = 1;
        s.add(holder, box, PrColor{0, 0, 0, 0}, &c);
        Array<uint8_t> pixels = s.pixels();
        // Within the root, nothing lies beneath the box, so the red beneath it shows unfiltered.
        CHECK(pixel(pixels, 200, 125, 25) == (root ? kRedPixel : "54 54 54 255"));
    }
}

TEST_CASE("a filter that a source appends applies in the first paint of a tree") {
    Stage s;
    PrLayoutBoxStyle box = sized(50, 50);
    box.filtered = 1;
    PrLayoutFilter source{.kind = PrLayoutFilterKind_Source, .source = {.functions = &kFloodGreen}};
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.filter = prLayoutFilterIntern(s.f.tree, &source, 1);
    s.add(s.stage, box, kRed, &c);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 25, 25) == kGreenPixel);
}

TEST_CASE("a filtered root is no containing block, so its fixed boxes stay the viewport's") {
    Fixture f;
    PrLayoutBoxStyle rootBox = block();
    for (PrLayoutUnit& width : rootBox.border)
        width = prLayoutUnitFromPx(10);
    rootBox.filtered = 1;
    PrLayoutFilter gray{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    c.filter = prLayoutFilterIntern(f.tree, &gray, 1);
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &rootBox);
    record.groups[PrLayoutGroup_Compositing] = prLayoutCompositingStyleIntern(f.tree, &c);
    f.root = prLayoutNodeCreateElement(f.tree, kPrLayoutNodeNone, prLayoutStyleIntern(f.tree, &record));
    PrLayoutNode fixed = f.element(f.root, absolute(0, 0, 20, 20, PrLayoutPosition_Fixed));
    f.layout(px(200, 200));
    // A containing block would place it in its padding box, inside the border.
    CHECK(near(f.bounds(fixed), PrRect{0, 0, 20, 20}));
}

TEST_CASE("background layers that blend do so with the background color, in a group apart from what lies beneath") {
    Stage s;
    PrLayoutBackgroundLayer layer = redLayer(50, 50);
    layer.blendMode = PrDrawBlendMode_Multiply;
    // Over a blue background color, red times blue is black. Over no color, the red blends with the group's transparent
    // start and stays red, though green lies beneath the box.
    addLayered(s, s.stage, sized(100, 50), kBlue, &layer, 1);
    PrLayoutNode under = s.add(s.stage, sized(100, 50), kGreen);
    addLayered(s, under, sized(100, 50), PrColor{0, 0, 0, 0}, &layer, 1);
    Array<uint8_t> pixels = s.pixels();
    CHECK(pixel(pixels, 200, 25, 25) == "0 0 0 255");
    CHECK(pixel(pixels, 200, 75, 25) == kBluePixel);
    CHECK(pixel(pixels, 200, 25, 75) == kRedPixel);
    CHECK(pixel(pixels, 200, 75, 75) == kGreenPixel);
}

TEST_CASE("a filtered image is filtered at its concrete object size, within that size") {
    Stage s;
    PrLayoutBackgroundLayer layer = redLayer(50, 50);
    PrLayoutFilter filters[] = {
        {.kind = PrLayoutFilterKind_Grayscale, .amount = 1},
        {.kind = PrLayoutFilterKind_DropShadow, .offset = PrVec2{20, 0}, .color = PR_COLOR16(0, 0, 1, 1)},
    };
    layer.filters = filters;
    layer.filterCount = 2;
    addLayered(s, s.stage, sized(100, 50), kGreen, &layer, 1);
    Array<uint8_t> pixels = s.pixels();
    // The gray of red, and no shadow past the image's 50 by 50, which is the filter's region.
    CHECK(pixel(pixels, 200, 25, 25) == "54 54 54 255");
    CHECK(pixel(pixels, 200, 60, 25) == kGreenPixel);
}

TEST_CASE("background layers intern by their blending and their filter lists' items") {
    Stage s;
    PrLayoutBackgroundLayer plain = redLayer(50, 50);
    PrLayoutBackgroundLayer blended = plain;
    blended.blendMode = PrDrawBlendMode_Screen;
    PrLayoutFilter half{.kind = PrLayoutFilterKind_Grayscale, .amount = 0.5f};
    PrLayoutFilter whole{.kind = PrLayoutFilterKind_Grayscale, .amount = 1};
    PrLayoutFilter again = half;
    PrLayoutBackgroundLayer halfGray = plain;
    halfGray.filters = &half;
    halfGray.filterCount = 1;
    PrLayoutBackgroundLayer wholeGray = halfGray;
    wholeGray.filters = &whole;
    PrLayoutBackgroundLayer halfAgain = halfGray;
    halfAgain.filters = &again;
    PrLayoutBackgroundIndex a = prLayoutBackgroundIntern(s.f.tree, &plain, 1);
    CHECK(prLayoutBackgroundIntern(s.f.tree, &blended, 1) != a);
    PrLayoutBackgroundIndex b = prLayoutBackgroundIntern(s.f.tree, &halfGray, 1);
    CHECK(b != a);
    CHECK(prLayoutBackgroundIntern(s.f.tree, &wholeGray, 1) != b);
    CHECK(prLayoutBackgroundIntern(s.f.tree, &halfAgain, 1) == b);
    // The tree keeps its own copy of the items.
    PrLayoutBackgroundLayer kept = prLayoutBackgroundLayer(s.f.tree, b, 0);
    CHECK(kept.filters != &half);
    CHECK(kept.filters[0].amount == 0.5f);
}

TEST_CASE("a mask layer that a painter draws keeps its list while its box records again") {
    HalfPainter half;
    {
        Stage s;
        prLayoutTreeSetTextures(s.f.tree, harnessMemoryTextures());
        PrLayoutMaskLayer layer = prLayoutMaskLayerDefault();
        layer.image.kind = PrLayoutImageKind_Painter;
        layer.image.painter = half.painter();
        PrLayoutMask mask{.layerCount = 1, .layers = &layer, .border = prLayoutMaskBorderDefault()};
        PrLayoutCompositingStyle m = prLayoutCompositingStyleDefault();
        m.mask = prLayoutMaskIntern(s.f.tree, &mask);
        s.add(s.stage, sized(100, 100), kGreen, &m);
        s.add(s.stage, sized(100, 100), kGreen, &m);
        s.f.layout(px(200, 200));
        Array<uint64_t> ids = paintedMasks(s.f.tree);
        REQUIRE(ids.count() == 2);
        CHECK(half.calls == 1);

        // A paint that records every box again reads the same lists, and does not call the painter.
        prLayoutTreeRepaint(s.f.tree);
        CHECK(paintedMasks(s.f.tree) == ids);
        CHECK(half.calls == 1);
        Array<uint8_t> pixels = s.pixels();
        CHECK(pixel(pixels, 200, 25, 50) == kGreenPixel);
        CHECK(pixel(pixels, 200, 75, 50) == kClear);
        CHECK(pixel(pixels, 200, 25, 150) == kGreenPixel);
        CHECK(pixel(pixels, 200, 75, 150) == kClear);
        CHECK(verified(s.f.tree));
        prLayoutTreeRepaint(s.f.tree);
        CHECK(paintedMasks(s.f.tree) == ids);
    }
    CHECK(half.references == 0);
}

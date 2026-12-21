#include "pr/draw.h"
#include "pr/draw_filter.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/texture.h"
#include "pr/vec.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_projection.h"
#include "draw/tests/draw_test_textures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

constexpr PrColor kRed{1, 0, 0, 1};

// Records pictures for one test, and releases them at its end.
struct Pictures {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    Array<const PrDrawPicture*> finished;

    Pictures() { prDrawRecorderBegin(recorder); }
    ~Pictures() {
        for (const PrDrawPicture* picture : finished)
            prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
    }

    // Finishes the picture and begins the next.
    const PrDrawPicture* finish() {
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        finished.push(picture);
        prDrawRecorderBegin(recorder);
        return picture;
    }
};

String dump(const PrDrawPicture* picture) {
    return String::adopt(prDrawPictureDump(picture));
}

// Returns the number of items in `items`, and in every scope among them.
uint32_t countItems(PrDrawItems items) {
    uint32_t count = 0;
    for (PrDrawItem item : items)
        count += 1 + (prDrawItemIsScope(item) ? countItems(prDrawItemChildren(item)) : 0);
    return count;
}

PrDrawItem firstItem(const PrDrawPicture* picture) {
    return PrDrawItem{prDrawPictureItems(picture).first};
}

PrDrawStroke stroke(float width) {
    PrDrawStroke s = prDrawStrokeDefault();
    s.shape.width = width;
    return s;
}

void rect(PrDrawRecorder* recorder, PrRect r, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryRect(r);
    prDrawShape(recorder, geometry, paint);
}

void pushTranslate(PrDrawRecorder* recorder, PrVec2 offset) {
    PrDrawTransform transform{.affine = prDAffine2Translate(double(offset.x), double(offset.y))};
    prDrawPushTransform(recorder, transform);
}

void pushClipRect(PrDrawRecorder* recorder, PrRect r, PrDrawEdges edges = PrDrawEdges_Antialiased) {
    PrDrawClip clip{.geometry = prDrawGeometryRect(r), .edges = edges};
    prDrawPushClip(recorder, clip);
}

bool same(PrRect a, PrRect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

const PrDrawFilter* filterOf(const PrDrawFilterNode& node, PrRect region = PrRect{}) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderSetRegion(builder, region);
    prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("shapes fill without a stroke and are stroked with one") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 10, 5}, {.color = kRed});
    PrDrawStroke thin = stroke(2);
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{5, 5}, PrVec2{3, 2});
    prDrawShape(p.recorder, ellipse, {.color = PrColor{0, 0, 1, 0.5f}, .stroke = &thin});
    PrDrawGeometry line{.kind = PrDrawGeometryKind_Line};
    line.line = {.start = {0, 0}, .end = {4, 4}};
    prDrawShape(p.recorder, line, {.color = kRed, .stroke = &thin});
    CHECK(dump(p.finish()) == "shape rect 0 0 10 5 color 1 0 0 1\n"
        "shape ellipse 5 5 3 2 stroke 2 4 0 miter butt butt butt color 0 0 1 0.5\n"
        "shape line 0 0 4 4 stroke 2 4 0 miter butt butt butt color 1 0 0 1\n");
}

TEST_CASE("a paint's operator, blend mode and edges are recorded into its item") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = kRed});
    rect(p.recorder, PrRect{0, 0, 1, 1}, {
        .color = kRed,
        .composite = PrDrawComposite_Copy,
        .blendMode = PrDrawBlendMode_Multiply,
        .edges = PrDrawEdges_Aliased,
    });
    const PrDrawPicture* picture = p.finish();
    PrDrawItem first = firstItem(picture);
    PrDrawItem second = prDrawItemNext(first);
    CHECK(prDrawItemNext(second).record == prDrawPictureItems(picture).last);
    CHECK(prDrawItemEdges(first) == PrDrawEdges_Antialiased);
    CHECK(prDrawItemComposite(first) == PrDrawComposite_SourceOver);
    CHECK(prDrawItemBlendMode(first) == PrDrawBlendMode_Normal);
    PrDrawPaint paint = prDrawItemPaint(second);
    CHECK(paint.edges == PrDrawEdges_Aliased);
    CHECK(paint.composite == PrDrawComposite_Copy);
    CHECK(paint.blendMode == PrDrawBlendMode_Multiply);
    CHECK(dump(picture) == "shape rect 0 0 1 1 color 1 0 0 1\nshape rect 0 0 1 1 color 1 0 0 1 composite 2 blend 1 aliased\n");
    CHECK((prDrawPictureFacts(picture).flags & PrDrawPictureFlag_ReadsDestination) != 0);
    // The operator is bounded to the shape.
    CHECK(!prDrawPictureFacts(picture).unbounded);
    CHECK(same(prDrawPictureFacts(picture).bounds, PrRect{0, 0, 1, 1}));
}

TEST_CASE("scopes and embedded pictures nest no deeper than a picture holds") {
    Pictures p;
    // Scopes within the depth record, with what they hold.
    for (uint32_t i = 0; i < kPrDrawMaxDepth; ++i)
        pushTranslate(p.recorder, PrVec2{1, 0});
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed});
    // A scope deeper records nothing, nor anything inside it, however deep.
    for (uint32_t i = 0; i < 3; ++i)
        pushTranslate(p.recorder, PrVec2{1, 0});
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed});
    for (uint32_t i = 0; i < kPrDrawMaxDepth + 3; ++i)
        prDrawPop(p.recorder);
    const PrDrawPicture* deepest = p.finish();
    CHECK(prDrawPictureDepth(deepest) == kPrDrawMaxDepth);
    CHECK(countItems(prDrawPictureItems(deepest)) == kPrDrawMaxDepth + 1);
    // An embed nests the picture one deeper than the scopes around it.
    prDrawEmbed(p.recorder, deepest, PrDVec2{0, 0});
    CHECK(countItems(prDrawPictureItems(p.finish())) == 0);
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed});
    const PrDrawPicture* leaf = p.finish();
    CHECK(prDrawPictureDepth(leaf) == 0);
    pushTranslate(p.recorder, PrVec2{1, 0});
    prDrawEmbed(p.recorder, leaf, PrDVec2{0, 0});
    prDrawPop(p.recorder);
    CHECK(prDrawPictureDepth(p.finish()) == 2);
}

TEST_CASE("a walk through every embedded picture visits a bounded multiple of the distinct items that it reaches") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed});
    const PrDrawPicture* leaf = p.finish();
    CHECK(prDrawPictureWalkItems(leaf) == 1);
    CHECK(prDrawPictureDistinctItems(leaf) == 1);

    // Each picture embeds the one before twice, until an embed would take it past the limit, which is the least limit
    // for so few distinct items.
    const PrDrawPicture* inner = leaf;
    uint64_t walked = 1;
    for (uint32_t level = 0; level < 40; ++level) {
        prDrawEmbed(p.recorder, inner, PrDVec2{0, 0});
        prDrawEmbed(p.recorder, inner, PrDVec2{1, 0});
        inner = p.finish();
        CHECK(prDrawPictureWalkItems(inner) <= uint64_t(kPrDrawMaxWalkItems));
        walked = prDrawPictureWalkItems(inner);
    }
    CHECK(walked > uint64_t(kPrDrawMaxWalkItems) / 4);
    // A picture that reaches few pictures counts their items exactly: the leaf, then two embeds a level.
    prDrawEmbed(p.recorder, leaf, PrDVec2{0, 0});
    const PrDrawPicture* once = p.finish();
    CHECK(prDrawPictureDistinctItems(once) == 2);

    // Pictures that each embed two distinct pictures, each of which embeds the one before: distinct pictures, whose
    // walk doubles a level all the same.
    inner = leaf;
    uint64_t distinct = 1;
    for (uint32_t level = 0; level < 40; ++level) {
        const PrDrawPicture* halves[2];
        for (const PrDrawPicture*& half : halves) {
            prDrawEmbed(p.recorder, inner, PrDVec2{0, 0});
            half = p.finish();
        }
        prDrawEmbed(p.recorder, halves[0], PrDVec2{0, 0});
        prDrawEmbed(p.recorder, halves[1], PrDVec2{1, 0});
        inner = p.finish();
        distinct += 4;
        uint64_t estimate = prDrawPictureDistinctItems(inner);
        CHECK(estimate > distinct / 2);
        CHECK(estimate < distinct * 2);
        CHECK(prDrawPictureWalkItems(inner) <= uint64_t(kPrDrawMaxWalkItems));
    }

    // A body of more items than the least limit, embedded once and in a picture that embeds it, draws whole, and so
    // does a page that shows it twice.
    for (uint32_t i = 0; i < uint32_t(kPrDrawMaxWalkItems) + 1000; ++i)
        rect(p.recorder, PrRect{float(i % 100), float(i / 100), float(i % 100) + 1, float(i / 100) + 1}, {.color = kRed});
    const PrDrawPicture* body = p.finish();
    prDrawEmbed(p.recorder, body, PrDVec2{0, 0});
    const PrDrawPicture* scene = p.finish();
    CHECK(prDrawPictureWalkItems(scene) == prDrawPictureWalkItems(body) + 1);
    prDrawEmbed(p.recorder, scene, PrDVec2{0, 0});
    prDrawEmbed(p.recorder, body, PrDVec2{0, 0});
    CHECK(prDrawPictureWalkItems(p.finish()) == 2 * prDrawPictureWalkItems(body) + 3);
}

TEST_CASE("what cannot paint is not recorded") {
    Pictures p;
    rect(p.recorder, PrRect{5, 5, 5, 10}, {.color = kRed});
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = PrColor{1, 0, 0, 0}});
    PrVec2 two[] = {{0, 0}, {1, 1}};
    uint32_t start = 0;
    uint64_t closed = 1;
    PrPathPolyline flat{two, &start, &closed, 2, 2, 1, 1};
    PrDrawGeometry polyline{.kind = PrDrawGeometryKind_Polyline};
    polyline.polyline = &flat;
    prDrawShape(p.recorder, polyline, {.color = kRed});
    PrPath* empty = prPathCreate();
    PrDrawGeometry path = prDrawGeometryPath(empty, PrPathFillRule_NonZero);
    prDrawShape(p.recorder, path, {.color = kRed});
    PrDrawStroke thin = stroke(1);
    prDrawShape(p.recorder, path, {.color = kRed, .stroke = &thin});
    prPathDestroy(empty);
    PrDrawStroke none = stroke(0);
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed, .stroke = &none});
    // A gradient without stops, or with no opacity, paints nothing.
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush noStops = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 0);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.brush = &noStops});
    PrDrawBrush faded = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    faded.opacity = 0;
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.brush = &faded});
    // An image brush over a source that is not valid paints nothing.
    PrDrawBrush image = prDrawBrushImage(PrDrawSource{}, PrRect{0, 0, 1, 1}, PrDrawSampling_Linear);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.brush = &image});
    const PrDrawPicture* nothing = p.finish();
    CHECK(prDrawPictureItems(nothing).first == prDrawPictureItems(nothing).last);
    CHECK(prRectIsEmpty(prDrawPictureFacts(nothing).bounds));
    CHECK(prDrawPictureMisses(nothing, prAffine2Identity(), PrRect{-1e6f, -1e6f, 1e6f, 1e6f}));
    // A rectangle with no area still strokes.
    rect(p.recorder, PrRect{5, 5, 5, 10}, {.color = kRed, .stroke = &thin});
    CHECK(countItems(prDrawPictureItems(p.finish())) == 1);
}

TEST_CASE("a picture's regions and slots are bounded where they lie, apart from what it paints") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed});
    prDrawPushTransform(p.recorder, PrDrawTransform{.affine = prDAffine2Translate(100, 0)});
    prDrawRegion(p.recorder, 1, prDrawGeometryRect(PrRect{0, 0, 20, 20}));
    // A clip cuts the regions inside it.
    prDrawPushClip(p.recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 50, 10, 60})});
    prDrawRegion(p.recorder, 2, prDrawGeometryRect(PrRect{0, 40, 30, 70}));
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    const PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    CHECK(same(facts.bounds, PrRect{0, 0, 10, 10}));
    CHECK(same(facts.regions, PrRect{100, 0, 120, 60}));
    // A scroll's regions lie wherever its range moves them.
    prDrawPushScroll(p.recorder, 3, PrRect{0, 0, 0, 100});
    prDrawRegion(p.recorder, 4, prDrawGeometryRect(PrRect{0, 200, 10, 210}));
    prDrawPop(p.recorder);
    CHECK(same(prDrawPictureFacts(p.finish()).regions, PrRect{0, 100, 10, 210}));
}

TEST_CASE("strokes, dashes, points and paths are copied as they are when recorded") {
    Pictures p;
    float dashes[] = {3, 1};
    PrDrawStroke dashed = stroke(1);
    dashed.shape.dashes = dashes;
    dashed.shape.dashCount = 2;
    PrVec2 points[] = {{0, 0}, {10, 0}, {10, 10}};
    uint32_t start = 0;
    uint64_t open = 0;
    PrPathPolyline polyline{points, &start, &open, 3, 3, 1, 1};
    PrDrawGeometry shape{.kind = PrDrawGeometryKind_Polyline};
    shape.polyline = &polyline;
    prDrawShape(p.recorder, shape, {.color = kRed, .stroke = &dashed});
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{0, 0});
    prPathQuadTo(path, PrVec2{5, 10}, PrVec2{10, 0});
    prPathClose(path);
    uint64_t id = prPathId(path);
    PrDrawGeometry curve = prDrawGeometryPath(path, PrPathFillRule_EvenOdd);
    prDrawShape(p.recorder, curve, {.color = kRed});
    dashes[0] = 9;
    points[1] = PrVec2{7, 7};
    prPathClear(path);
    prPathDestroy(path);
    // Enough points to grow the picture's storage many times, which moves what its items point to.
    for (int i = 0; i < 300; ++i)
        prDrawShape(p.recorder, shape, {.color = kRed, .stroke = &dashed});
    const PrDrawPicture* picture = p.finish();
    String text = dump(picture);
    CHECK(prStringStartsWith(text, "shape polyline open 0 0 10 0 10 10 stroke 1 4 0 miter butt butt butt dashes 3 1 "
        "color 1 0 0 1\nshape path M 0 0 Q 5 10 10 0 Z evenodd color 1 0 0 1\n"));
    // The clone keeps the path's id, which caches key on.
    PrDrawGeometry cloned = prDrawItemGeometry(prDrawItemNext(firstItem(picture)));
    CHECK(prPathId(cloned.path) == id);
    CHECK(prStringEndsWith(text, "open 0 0 7 7 10 10 stroke 1 4 0 miter butt butt butt dashes 9 1 color 1 0 0 1\n"));
}

TEST_CASE("a polyline records every contour, whether each is closed, and a copy of its points") {
    Pictures p;
    PrVec2 points[] = {{0, 0}, {10, 0}, {10, 10}, {20, 0}, {30, 0}};
    uint32_t contours[] = {0, 3};
    uint64_t closed = 1;
    PrPathPolyline polyline{points, contours, &closed, 5, 5, 2, 2};
    PrDrawGeometry shape{.kind = PrDrawGeometryKind_Polyline, .rule = PrPathFillRule_EvenOdd};
    shape.polyline = &polyline;
    prDrawShape(p.recorder, shape, {.color = kRed});
    points[0] = PrVec2{5, 5};
    closed = 0;
    // A fill with no contour of three points has no area.
    PrPathPolyline flat{points + 3, contours, &closed, 2, 2, 1, 1};
    shape = PrDrawGeometry{.kind = PrDrawGeometryKind_Polyline};
    shape.polyline = &flat;
    prDrawShape(p.recorder, shape, {.color = kRed});
    PrDrawStroke thin = stroke(1);
    prDrawShape(p.recorder, shape, {.color = kRed, .stroke = &thin});
    CHECK(dump(p.finish()) == "shape polyline closed 0 0 10 0 10 10 open 20 0 30 0 evenodd color 1 0 0 1\n"
        "shape polyline open 20 0 30 0 stroke 1 4 0 miter butt butt butt color 1 0 0 1\n");
}

TEST_CASE("scopes hold their children, which a reader skips with the scope") {
    Pictures p;
    pushTranslate(p.recorder, PrVec2{2, 3});
    pushClipRect(p.recorder, PrRect{0, 0, 5, 5});
    CHECK(prDrawRecorderDepth(p.recorder) == 2);
    rect(p.recorder, PrRect{1, 1, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPushMark(p.recorder, 7);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = kRed});
    CHECK(prDrawRecorderDepth(p.recorder) == 0);
    const PrDrawPicture* picture = p.finish();
    CHECK(dump(picture) == "transform 1 0 0 1 2 3\n"
        "  clip rect 0 0 5 5\n"
        "    shape rect 1 1 4 4 color 1 0 0 1\n"
        "  mark 7\n"
        "    shape rect 0 0 1 1 color 1 0 0 1\n"
        "shape rect 0 0 1 1 color 1 0 0 1\n");
    uint32_t top = 0;
    for (PrDrawItem item : prDrawPictureItems(picture)) {
        (void)item;
        ++top;
    }
    CHECK(top == 2);
    CHECK(countItems(prDrawPictureItems(picture)) == 6);
    PrDrawItem transform = firstItem(picture);
    CHECK(prDrawItemTransform(transform)->affine.e == 2);
    PrDrawItem clip = PrDrawItem{prDrawItemChildren(transform).first};
    CHECK(same(prDrawItemClip(clip).geometry.rect, PrRect{0, 0, 5, 5}));
    CHECK(prDrawItemMark(prDrawItemNext(clip)) == 7);
    // A scope's facts are in the space that it is recorded in.
    CHECK(same(prDrawItemFacts(clip).bounds, PrRect{1, 1, 4, 4}));
    CHECK(same(prDrawItemFacts(transform).bounds, PrRect{2, 3, 6, 7}));
    CHECK((prDrawItemFacts(transform).flags & PrDrawPictureFlag_Marks) != 0);
    CHECK(same(prDrawPictureFacts(picture).bounds, PrRect{0, 0, 6, 7}));
}

TEST_CASE("an empty scope, an identity transform and a layer with no effect record nothing of their own") {
    Pictures p;
    pushTranslate(p.recorder, PrVec2{2, 3});
    prDrawPushMark(p.recorder, 1);
    pushClipRect(p.recorder, PrRect{0, 0, 5, 5});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    pushTranslate(p.recorder, PrVec2{0, 0});
    PrDrawLayer plain = prDrawLayerDefault();
    prDrawPushLayer(p.recorder, &plain);
    CHECK(prDrawRecorderDepth(p.recorder) == 2);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    CHECK(dump(p.finish()) == "shape rect 0 0 1 1 color 1 0 0 1\n");
}

TEST_CASE("a transform that collapses the plane draws nothing inside it") {
    Pictures p;
    PrDrawTransform flat{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{0, 1}))};
    prDrawPushTransform(p.recorder, flat);
    rect(p.recorder, PrRect{0, 0, 10, 10}, {.color = kRed});
    prDrawPop(p.recorder);
    CHECK(dump(p.finish()).isEmpty());
}

TEST_CASE("a clip path that outlines a rectangle with round or square corners is recorded as that rectangle") {
    Pictures p;
    PrPath* path = prPathCreate();
    auto clipPath = [&](PrPathFillRule rule, PrDrawEdges edges) {
        PrDrawClip clip{.geometry = prDrawGeometryPath(path, rule), .edges = edges};
        prDrawPushClip(p.recorder, clip);
        rect(p.recorder, PrRect{0, 0, 100, 100}, {.color = kRed});
        prDrawPop(p.recorder);
    };
    // A rectangle, whose edges keep the path's: a path's edges do not snap.
    prPathAddRect(path, PrRect{1, 1, 2, 2});
    clipPath(PrPathFillRule_EvenOdd, PrDrawEdges_Snapped);
    clipPath(PrPathFillRule_NonZero, PrDrawEdges_Aliased);
    // A rounded rectangle, moved and scaled after it was built.
    prPathClear(path);
    PrCorner round = prCornerRound(PrVec2{2, 1});
    PrCorner square = prCornerRound(PrVec2{0, 0});
    PrPath* built = prPathCreate();
    prPathAddCornerRect(built, PrCornerRect{PrRect{0, 0, 8, 4}, {round, square, round, square}});
    prPathAddPath(path, built, prAffine2Concat(prAffine2Scale(PrVec2{0.5f, 2}), prAffine2Translate(PrVec2{10, 20})));
    clipPath(PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
    // A turned rectangle stays a path.
    prPathClear(path);
    prPathAddPath(path, built, prAffine2Rotate(0.5f));
    clipPath(PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
    prPathDestroy(built);
    prPathDestroy(path);
    String text = dump(p.finish());
    CHECK(prStringStartsWith(text, "clip rect 1 1 2 2\n  shape rect 0 0 100 100 color 1 0 0 1\n"
        "clip rect 1 1 2 2 aliased\n  shape rect 0 0 100 100 color 1 0 0 1\n"
        "clip corner-rect 10 20 14 28 corners 1 2 1 0 0 1 1 2 1 0 0 1\n  shape rect 0 0 100 100 color 1 0 0 1\n"
        "clip path M"));
}

TEST_CASE("a brush is copied, and consecutive items in an equal brush or stroke share the copy") {
    Pictures p;
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    PrDrawStroke thin = stroke(1);
    PrDrawStroke wide = stroke(1);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.brush = &brush, .stroke = &thin});
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{5, 5}, PrVec2{1, 1});
    prDrawShape(p.recorder, ellipse, {.brush = &brush, .stroke = &wide});
    stops[0].offset = 0.5f;
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.brush = &brush});
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = kRed});
    brush.opacity = 0.5f;
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.brush = &brush});
    const PrDrawPicture* picture = p.finish();
    PrDrawItem items[5];
    uint32_t count = 0;
    for (PrDrawItem item : prDrawPictureItems(picture))
        items[count++] = item;
    REQUIRE(count == 5);
    CHECK(prDrawItemBrush(items[0]) == prDrawItemBrush(items[1]));
    CHECK(prDrawItemStroke(items[0]) == prDrawItemStroke(items[1]));
    CHECK(prDrawItemBrush(items[0]) != prDrawItemBrush(items[2]));
    CHECK(prDrawItemBrush(items[0])->stops != stops);
    CHECK(prDrawItemBrush(items[0])->stops[0].offset == 0.0f);
    CHECK(prDrawItemBrush(items[2])->stops[0].offset == 0.5f);
    CHECK(prDrawItemBrush(items[3]) == nullptr);
    // An item in a brush has the brush's opacity as its color's alpha.
    CHECK(prColorFromColor16(prDrawItemColor(items[0])).a == 1.0f);
    CHECK(prColorFromColor16(prDrawItemColor(items[4])).a == 0.5f);
    // A shared brush and stroke are stored once, in the item that first paints them: an ellipse that shares them, whose
    // geometry is as large as a rect's, holds no more than a rect in a color.
    CHECK(items[1].record->size == items[3].record->size);
    CHECK(items[0].record->size > items[3].record->size);
}

TEST_CASE("bounds follow the transforms and clips, and a draw covers its shape whatever its operator") {
    Pictures p;
    PrDrawTransform scale{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{2, 3}))};
    prDrawPushTransform(p.recorder, scale);
    pushClipRect(p.recorder, PrRect{0, 0, 10, 10});
    rect(p.recorder, PrRect{5, 5, 20, 20}, {.color = kRed});
    rect(p.recorder, PrRect{1, 1, 2, 2}, {.color = kRed, .composite = PrDrawComposite_Copy});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    CHECK(!facts.unbounded);
    CHECK(same(facts.bounds, PrRect{2, 3, 20, 30}));
    CHECK(prDrawPictureMisses(picture, prAffine2Identity(), PrRect{22, 0, 40, 40}));
    CHECK(!prDrawPictureMisses(picture, prAffine2Identity(), PrRect{20.5f, 0, 40, 40}));
    CHECK(prDrawPictureMisses(picture, prAffine2Translate(PrVec2{100, 0}), PrRect{0, 0, 98, 40}));
    // Without a clip, an operator that changes what lies beneath where the source is transparent still covers only its
    // shape.
    rect(p.recorder, PrRect{1, 1, 2, 2}, {.color = kRed, .composite = PrDrawComposite_Clear});
    const PrDrawPicture* clear = p.finish();
    CHECK(!prDrawPictureFacts(clear).unbounded);
    CHECK(same(prDrawPictureFacts(clear).bounds, PrRect{1, 1, 2, 2}));
    CHECK(prDrawPictureMisses(clear, prAffine2Identity(), PrRect{50, 50, 60, 60}));
    // Contents clipped to nothing cover nothing, and are not recorded.
    pushClipRect(p.recorder, PrRect{0, 0, 0, 0}, PrDrawEdges_Snapped);
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    pushClipRect(p.recorder, PrRect{10, 10, 20, 20});
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    CHECK(dump(p.finish()).isEmpty());
}

TEST_CASE("a non-scaling shadow reaches past its bounds in target pixels, which clips and misses keep") {
    Pictures p;
    PrDrawShadow shadow{.nonScaling = true, .shape = {.rect = {0, 0, 10, 10}}, .offset = {0, 0}, .sigma = 1};
    PrDrawTransform scale{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{10, 10}))};
    prDrawPushTransform(p.recorder, scale);
    pushClipRect(p.recorder, PrRect{10, 0, 20, 10});
    prDrawShadow(p.recorder, &shadow, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    // The blur reaches past the box into the clip, which bounds it.
    CHECK(same(facts.bounds, PrRect{100, 0, 200, 100}));
    CHECK(facts.reach == 0);
    prDrawShadow(p.recorder, &shadow, {.color = kRed});
    facts = prDrawPictureFacts(p.finish());
    CHECK(same(facts.bounds, PrRect{0, 0, 10, 10}));
    CHECK(facts.reach == 4);
    CHECK(!prDrawPictureMisses(p.finished.last(), prAffine2Identity(), PrRect{13, 0, 20, 10}));
    CHECK(prDrawPictureMisses(p.finished.last(), prAffine2Identity(), PrRect{16, 0, 20, 10}));
}

TEST_CASE("a layer without bounds takes the bounds of its contents") {
    Pictures p;
    PrDrawLayer isolated = prDrawLayerDefault();
    isolated.isolated = true;
    prDrawPushLayer(p.recorder, &isolated);
    pushTranslate(p.recorder, PrVec2{10, 20});
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    CHECK(dump(picture) == "layer 10 20 14 24 isolated\n  transform 1 0 0 1 10 20\n    shape rect 0 0 4 4 color 1 0 0 1\n");
    // An operator that changes what lies outside the contents does not, and covers whatever it is clipped to.
    PrDrawLayer copy = prDrawLayerDefault();
    copy.composite = PrDrawComposite_Copy;
    prDrawPushLayer(p.recorder, &copy);
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    picture = p.finish();
    CHECK(prRectIsEmpty(prDrawItemLayer(firstItem(picture))->bounds));
    CHECK(prDrawPictureFacts(picture).unbounded);
    // With bounds, it covers them, even with no contents.
    copy.bounds = PrRect{0, 0, 8, 8};
    prDrawPushLayer(p.recorder, &copy);
    prDrawPop(p.recorder);
    picture = p.finish();
    CHECK(!prDrawPictureFacts(picture).unbounded);
    CHECK(same(prDrawPictureFacts(picture).bounds, PrRect{0, 0, 8, 8}));
    // A clip in the target's pixels, which need not be the layer's space, does not cut the contents' bounds.
    PrDrawLayer faded = prDrawLayerDefault();
    faded.opacity = 0.5f;
    prDrawPushLayer(p.recorder, &faded);
    PrDrawClip target{.geometry = prDrawGeometryRect(PrRect{0, 0, 105, 105}), .target = true};
    prDrawPushClip(p.recorder, target);
    rect(p.recorder, PrRect{100, 100, 120, 130}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    picture = p.finish();
    CHECK(same(prDrawItemLayer(firstItem(picture))->bounds, PrRect{100, 100, 120, 130}));
}

TEST_CASE("a layer that draws nothing is removed with its contents") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = kRed});
    PrDrawLayer transparent = prDrawLayerDefault();
    transparent.opacity = 0;
    prDrawPushLayer(p.recorder, &transparent);
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    PrDrawLayer isolated = prDrawLayerDefault();
    isolated.isolated = true;
    prDrawPushLayer(p.recorder, &isolated);
    pushClipRect(p.recorder, PrRect{0, 0, 0, 0}, PrDrawEdges_Snapped);
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    CHECK(dump(p.finish()) == "shape rect 0 0 1 1 color 1 0 0 1\n");

    // A transparent child of a knockout layer still knocks out what its siblings drew.
    PrDrawLayer knockout = prDrawLayerDefault();
    knockout.knockout = true;
    prDrawPushLayer(p.recorder, &knockout);
    prDrawPushLayer(p.recorder, &transparent);
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    CHECK(countItems(prDrawPictureItems(picture)) == 3);
    CHECK((prDrawPictureFacts(picture).flags & PrDrawPictureFlag_ReadsDestination) != 0);

    // What a removed layer referenced is released at once.
    PrTexture* texture = hostTexture(7, PrUVec2{1, 1});
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), PrRect{0, 0, 4, 4},
        PrDrawSampling_Linear);
    prDrawPushLayer(p.recorder, &transparent);
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.brush = &brush});
    CHECK(prTextureReferences(texture) == 2);
    prDrawPop(p.recorder);
    CHECK(prTextureReferences(texture) == 1);
    // And the next item in the same brush holds it again.
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.brush = &brush});
    picture = p.finish();
    CHECK(prDrawItemBrush(firstItem(picture))->image.source.texture == texture);
    CHECK(prTextureReferences(texture) == 2);
    prTextureRelease(texture);
}

TEST_CASE("a layer's result spreads past its contents by its filter's spread, within the filter's region") {
    PrDrawFilterNode shadow{.kind = PrDrawFilterKind_Shadow, .inputs = {PrDrawFilterInput_Source}};
    shadow.shadow = PrDrawFilterShadow{.offset = {10, -6}, .sigma = {2, 2}, .color = PR_COLOR16(0, 0, 0, 1)};
    PrDrawFilterNode flood{.kind = PrDrawFilterKind_Flood};
    flood.flood = PR_COLOR16(0, 0, 1, 1);
    const PrDrawFilter* shadows = filterOf(shadow);
    const PrDrawFilter* cut = filterOf(shadow, PrRect{0, 0, 125, 500});
    const PrDrawFilter* floods = filterOf(flood);
    const PrDrawFilter* regionFlood = filterOf(flood, PrRect{50, 60, 70, 80});
    // Records the layer over a rect, and returns its facts.
    auto record = [](const PrDrawLayer& layer) {
        Pictures p;
        prDrawPushLayer(p.recorder, &layer);
        rect(p.recorder, PrRect{100, 100, 120, 130}, {.color = kRed});
        prDrawPop(p.recorder);
        return prDrawPictureFacts(p.finish());
    };
    // The shadow moves right and up, and blurs by four sigmas.
    PrDrawLayer l = prDrawLayerDefault();
    l.filter = shadows;
    PrDrawPictureFacts facts = record(l);
    REQUIRE(!facts.unbounded);
    CHECK(facts.bounds.left == doctest::Approx(100 - 8));
    CHECK(facts.bounds.top == doctest::Approx(100 - 6 - 8));
    CHECK(facts.bounds.right == doctest::Approx(120 + 10 + 8));
    CHECK(facts.bounds.bottom == doctest::Approx(130 + 8));
    // The filter's region cuts the result.
    l.filter = cut;
    CHECK(record(l).bounds.right == doctest::Approx(125));
    // A flood draws over its region, or over the layer's bounds without one.
    l.filter = regionFlood;
    facts = record(l);
    CHECK(facts.bounds.left == doctest::Approx(50));
    CHECK(facts.bounds.bottom == doctest::Approx(80));
    l.filter = floods;
    facts = record(l);
    REQUIRE(!facts.unbounded);
    CHECK(facts.bounds.left == doctest::Approx(100));
    CHECK(facts.bounds.bottom == doctest::Approx(130));
    // A backdrop adds its own region, or the layer's bounds without one, and reads beneath.
    PrDrawLayer behind = prDrawLayerDefault();
    behind.backdrop = regionFlood;
    facts = record(behind);
    CHECK(facts.bounds.left == doctest::Approx(50));
    CHECK(facts.bounds.right == doctest::Approx(120));
    CHECK((facts.flags & PrDrawPictureFlag_ReadsBackdrop) != 0);
    behind.backdrop = shadows;
    facts = record(behind);
    REQUIRE(!facts.unbounded);
    CHECK(facts.bounds.left == doctest::Approx(100));
    CHECK(facts.bounds.right == doctest::Approx(120));
    // A layer holds its filters.
    Pictures p;
    prDrawPushLayer(p.recorder, &l);
    prDrawPop(p.recorder);
    prDrawFilterRelease(floods);
    const PrDrawPicture* picture = p.finish();
    CHECK(prDrawFilterNodeCount(prDrawItemLayer(firstItem(picture))->filter) == 1);
    prDrawFilterRelease(shadows);
    prDrawFilterRelease(cut);
    prDrawFilterRelease(regionFlood);
}

TEST_CASE("a backdrop reads beneath the picture unless a backdrop root holds it") {
    PrDrawFilterNode node{.kind = PrDrawFilterKind_Offset, .inputs = {PrDrawFilterInput_Backdrop}};
    const PrDrawFilter* filter = filterOf(node, PrRect{0, 0, 10, 10});
    PrDrawLayer inner = prDrawLayerDefault();
    inner.backdrop = filter;
    auto reads = [&](const PrDrawLayer& outer) {
        Pictures p;
        prDrawPushLayer(p.recorder, &outer);
        prDrawPushLayer(p.recorder, &inner);
        prDrawPop(p.recorder);
        prDrawPop(p.recorder);
        return (prDrawPictureFacts(p.finish()).flags & PrDrawPictureFlag_ReadsBackdrop) != 0;
    };
    // A projection or isolation alone does not make a backdrop root, and opacity or the flag does.
    PrMatrix4 identity = prMatrix4Identity();
    PrDrawLayer outer = prDrawLayerDefault();
    outer.bounds = PrRect{0, 0, 10, 10};
    outer.projection = &identity;
    CHECK(reads(outer));
    outer.projection = nullptr;
    outer.isolated = true;
    CHECK(reads(outer));
    outer.opacity = 0.5f;
    CHECK(!reads(outer));
    outer.opacity = 1;
    outer.backdropRoot = true;
    CHECK(!reads(outer));
    // A backdrop on a projected layer reads beneath it.
    PrDrawLayer projected = prDrawLayerDefault();
    projected.bounds = PrRect{0, 0, 10, 10};
    projected.projection = &identity;
    projected.backdrop = filter;
    Pictures p;
    prDrawPushLayer(p.recorder, &projected);
    prDrawPop(p.recorder);
    CHECK((prDrawPictureFacts(p.finish()).flags & PrDrawPictureFlag_ReadsBackdrop) != 0);
    prDrawFilterRelease(filter);
}

TEST_CASE("a layer in sRGB-linear is one layer, which reads the destination") {
    Pictures p;
    PrDrawLayer linear = prDrawLayerDefault();
    linear.space = PrColorSpace_SrgbLinear;
    linear.blendMode = PrDrawBlendMode_Multiply;
    prDrawPushLayer(p.recorder, &linear);
    PrDrawLayer faded = prDrawLayerDefault();
    faded.opacity = 0.5f;
    prDrawPushLayer(p.recorder, &faded);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 1, 1, 1}, .blendMode = PrDrawBlendMode_Screen});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    CHECK(dump(picture) == "layer 0 0 1 1 blend 1 linear\n  layer 0 0 1 1 opacity 0.5\n"
        "    shape rect 0 0 1 1 color 1 1 1 1 blend 2\n");
    PrDrawItem outer = firstItem(picture);
    CHECK(prDrawItemLayer(outer)->space == PrColorSpace_SrgbLinear);
    CHECK((prDrawPictureFacts(picture).flags & PrDrawPictureFlag_ReadsDestination) != 0);
    // The faded layer isolates the screen blend inside it.
    PrDrawItem fadedItem{prDrawItemChildren(outer).first};
    CHECK((prDrawItemFacts(fadedItem).flags & PrDrawPictureFlag_ReadsDestination) == 0);
}

TEST_CASE("a projected layer is copied and bounded by its projected plane, and holds the pixels written in it") {
    Pictures p;
    PrMatrix4 seen = prMatrix4Perspective(100);
    PrMatrix4 tilt = prMatrix4Rotate(PrVec3{1, 0, 0}, 0.8f);
    seen = prMatrix4Concat(&tilt, &seen);
    PrMatrix4 original = seen;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{-20, -20, 20, 20};
    layer.projection = &seen;
    prDrawPushLayer(p.recorder, &layer);
    rect(p.recorder, PrRect{-1000, -1000, 1000, 1000}, {.color = kRed});
    PrTexture* texture = hostTexture(7, PrUVec2{1, 1});
    prDrawPixels(p.recorder, prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), PrIVec2{500, 500});
    prTextureRelease(texture);
    prDrawPop(p.recorder);
    seen.m[0][0] = 0;
    const PrDrawPicture* picture = p.finish();
    const PrDrawLayer* recorded = prDrawItemLayer(firstItem(picture));
    CHECK(recorded->projection != &seen);
    CHECK(recorded->projection->m[0][0] == original.m[0][0]);
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    PrRect landed = drawProjectionBounds(&original, PrRect{-20, -20, 20, 20});
    CHECK(facts.bounds.left == doctest::Approx(landed.left));
    CHECK(facts.bounds.bottom == doctest::Approx(landed.bottom));
    CHECK(!facts.unbounded);
    CHECK((facts.flags & PrDrawPictureFlag_WritesPixels) == 0);
}

TEST_CASE("pixels are written wherever the clips are, and a source that is not valid writes none") {
    Pictures p;
    prDrawPixels(p.recorder, PrDrawSource{}, PrIVec2{10, 20});
    CHECK(dump(p.finish()).isEmpty());
    PrTexture* texture = hostTexture(7, PrUVec2{4, 4});
    PrDrawSource image = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);
    PrDrawTransform scale{.affine = PrDAffine2{2, 0, 0, 2, 100, 100}};
    prDrawPushTransform(p.recorder, scale);
    pushClipRect(p.recorder, PrRect{0, 0, 1, 1});
    prDrawPixels(p.recorder, image, PrIVec2{10, 20});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    prTextureRelease(texture);
    const PrDrawPicture* picture = p.finish();
    PrDrawPictureFacts facts = prDrawPictureFacts(picture);
    CHECK(facts.unbounded);
    CHECK((facts.flags & PrDrawPictureFlag_WritesPixels) != 0);
    CHECK(!prDrawPictureMisses(picture, prAffine2Identity(), PrRect{500, 500, 501, 501}));
    CHECK(dump(picture) == "transform 2 0 0 2 100 100\n  clip rect 0 0 1 1\n    pixels 10 20 source texture 0 0 4 4\n");
}

TEST_CASE("a picture embeds another, which it holds, moved by an offset") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPushMark(p.recorder, 3);
    rect(p.recorder, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 1, 1, 0}});
    prDrawPop(p.recorder);
    const PrDrawPicture* inner = prDrawRecorderFinish(p.recorder);
    prDrawRecorderBegin(p.recorder);
    prDrawEmbed(p.recorder, inner, PrDVec2{100, 50});
    uint64_t id = prDrawPictureId(inner);
    prDrawPictureRelease(inner);
    const PrDrawPicture* outer = p.finish();
    CHECK(prDrawPictureId(outer) != id);
    const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(firstItem(outer));
    CHECK(prDrawPictureId(embed->picture) == id);
    CHECK(embed->offset.x == 100.0);
    CHECK(same(prDrawPictureFacts(outer).bounds, PrRect{100, 50, 104, 54}));
    CHECK(dump(outer) == "embed 100 50\n  shape rect 0 0 4 4 color 1 0 0 1\n");
    // A picture that paints nothing is not embedded.
    const PrDrawPicture* empty = p.finish();
    prDrawEmbed(p.recorder, empty, PrDVec2{0, 0});
    CHECK(dump(p.finish()).isEmpty());
}

TEST_CASE("a picture holds the textures that it draws until it is freed") {
    PrTexture* texture = hostTexture(7, PrUVec2{1, 1});
    {
        Pictures p;
        PrDrawImageDraw image{.source = prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), .destination = {0, 0, 4, 4}};
        prDrawImage(p.recorder, &image, {.color = PrColor{1, 1, 1, 1}});
        CHECK(prTextureReferences(texture) == 2);
        const PrDrawPicture* picture = prDrawRecorderFinish(p.recorder);
        CHECK(prDrawItemImage(firstItem(picture))->source.texture == texture);
        prDrawPictureRelease(picture);
        CHECK(prTextureReferences(texture) == 1);
        // A picture begun again before it is finished is discarded, with what it holds.
        prDrawRecorderBegin(p.recorder);
        prDrawImage(p.recorder, &image, {.color = PrColor{1, 1, 1, 1}});
        prDrawRecorderBegin(p.recorder);
        CHECK(prTextureReferences(texture) == 1);
    }
    prTextureRelease(texture);
}

TEST_CASE("a picture awaits the textures that had not arrived, and so do the pictures that play or sample it") {
    const uint8_t texel[4] = {255, 255, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texel, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    // A cache without a device answers every ask with Pending.
    PrTextureCacheDesc desc = prTextureCacheDescDefault(nullptr);
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    {
        Pictures p;
        const PrTexture* texture = nullptr;
        PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);
        CHECK(prDrawRealize(p.recorder, cache, image, ask, &texture) == PrTextureCacheState_Pending);
        // An ask awaited twice is awaited once.
        prDrawAwait(p.recorder, image, ask);
        PrDrawImageDraw drawn{.source = prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), .destination = {0, 0, 4, 4}};
        prDrawImage(p.recorder, &drawn, {.color = PrColor{1, 1, 1, 1}});
        prTextureRelease(texture);
        const PrDrawPicture* inner = prDrawRecorderFinish(p.recorder);
        REQUIRE(prDrawPictureAwaitedCount(inner) == 1);
        CHECK(prDrawPictureAwaited(inner, 0).source == image);
        prDrawRecorderBegin(p.recorder);
        prDrawEmbed(p.recorder, inner, PrDVec2{0, 0});
        PrDrawBrush brush = prDrawBrushImage(prDrawSourcePicture(inner, PrRect{0, 0, 4, 4}), PrRect{0, 0, 4, 4},
            PrDrawSampling_Linear);
        rect(p.recorder, PrRect{0, 0, 4, 4}, {.brush = &brush});
        const PrDrawPicture* outer = p.finish();
        REQUIRE(prDrawPictureAwaitedCount(outer) == 1);
        CHECK(prDrawPictureAwaited(outer, 0).source == image);
        // A layer whose filter draws the picture awaits what it awaits.
        PrDrawFilterNode node{.kind = PrDrawFilterKind_Image};
        node.image = PrDrawFilterImage{.source = prDrawSourcePicture(inner, PrRect{0, 0, 4, 4}), .rect = {0, 0, 4, 4}};
        const PrDrawFilter* filter = filterOf(node);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.filter = filter;
        prDrawPushLayer(p.recorder, &layer);
        rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
        prDrawPop(p.recorder);
        prDrawFilterRelease(filter);
        CHECK(prDrawPictureAwaitedCount(p.finish()) == 1);
        prDrawPictureRelease(inner);
        // A picture that awaits nothing has no asks.
        rect(p.recorder, PrRect{0, 0, 4, 4}, {.color = kRed});
        CHECK(prDrawPictureAwaitedCount(p.finish()) == 0);
    }
    prTextureCacheDestroy(cache);
    CHECK(prTextureSourceReferences(image) == 1);
    prTextureSourceRelease(image);
}

TEST_CASE("each picture has an id of its own and storage of its own, sized from the last") {
    Pictures p;
    for (int i = 0; i < 1000; ++i)
        rect(p.recorder, PrRect{0, 0, float(i + 1), 1}, {.color = kRed});
    const PrDrawPicture* first = p.finish();
    for (int i = 0; i < 1000; ++i)
        rect(p.recorder, PrRect{0, 0, float(i + 1), 1}, {.color = kRed});
    const PrDrawPicture* second = p.finish();
    CHECK(prDrawPictureId(first) != prDrawPictureId(second));
    CHECK(dump(first) == dump(second));
    // The second picture started with the storage that the first ended with, and did not grow.
    CHECK(prDrawPictureBytes(second) <= prDrawPictureBytes(first));
    CHECK(prDrawPictureBytes(second) < 1000 * 48);
}

TEST_CASE("glyphs are copied, moved by their origin, and bounded by their cells") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, "NotoSans[wdth,wght].ttf")), 0, nullptr, &font) ==
        PrStatus_Ok);
    PrFontGlyph glyphs[2] = {{prFontCodePointGlyph(font, 'H'), {0, 0}}, {prFontCodePointGlyph(font, 'i'), {10, 0}}};
    const char text[] = "Hi";
    const uint32_t clusters[2] = {0, 1};
    PrFontGlyphRun run{
        .font = font,
        .size = 20,
        .glyphs = glyphs,
        .glyphCount = 2,
        .text = {text, 2},
        .clusters = clusters,
    };
    Pictures p;
    prDrawGlyphs(p.recorder, &run, PrVec2{100, 50}, {.color = kRed});
    glyphs[0].position.x = 7;
    prFontRelease(font);
    const PrDrawPicture* picture = p.finish();
    const PrFontGlyphRun* copy = &prDrawItemGlyphs(firstItem(picture))->run;
    CHECK(copy->glyphs != glyphs);
    CHECK(copy->glyphs[0].position.x == 100);
    CHECK(copy->glyphs[1].position.x == 110);
    CHECK(copy->text.data != text);
    CHECK(copy->clusters[1] == 1);
    PrRect bounds = prDrawPictureFacts(picture).bounds;
    CHECK(bounds.left <= 100);
    CHECK(bounds.top < 50 - 10);
    CHECK(bounds.bottom > 50);
    CHECK(bounds.right > 110);
    // The item holds the run's bounds, which its facts are, and no glyph of an outline font paints itself.
    CHECK(same(prDrawItemGlyphs(firstItem(picture))->bounds, bounds));
    CHECK(prDrawItemGlyphs(firstItem(picture))->flags == 0);
    CHECK(dump(picture) == "glyphs 2 size 20 at 100 50 color 1 0 0 1\n");
}

TEST_CASE("a run holds whether a glyph of it paints itself, and a stroke grows its facts and not its bounds") {
    const PrFont* emoji = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, "TwemojiSmileySbix.ttf")), 0, nullptr, &emoji) ==
        PrStatus_Ok);
    PrFontGlyph glyphs[2] = {{0, {0, 0}}, {0, {10, 0}}};
    for (uint16_t id = 1; id < prFontGlyphCount(emoji) && glyphs[1].id == 0; ++id) {
        PrFontGlyphImage image;
        if (prFontGlyphImage(emoji, id, 20, &image))
            glyphs[1].id = id;
    }
    REQUIRE(glyphs[1].id != 0);
    PrFontGlyphRun run{.font = emoji, .size = 20, .glyphs = glyphs, .glyphCount = 1};
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 4;
    Pictures p;
    prDrawGlyphs(p.recorder, &run, PrVec2{0, 0}, {.color = kRed});
    run.glyphCount = 2;
    prDrawGlyphs(p.recorder, &run, PrVec2{0, 0}, {.color = kRed});
    prDrawGlyphs(p.recorder, &run, PrVec2{0, 0}, {.color = kRed, .stroke = &stroke});
    prFontRelease(emoji);
    const PrDrawPicture* picture = p.finish();
    PrDrawItem item = firstItem(picture);
    CHECK(prDrawItemGlyphs(item)->flags == 0);
    item = prDrawItemNext(item);
    CHECK(prDrawItemGlyphs(item)->flags == PrDrawGlyphsFlag_Painted);
    PrDrawItem stroked = prDrawItemNext(item);
    CHECK(same(prDrawItemGlyphs(stroked)->bounds, prDrawItemGlyphs(item)->bounds));
    PrRect facts = prDrawItemFacts(stroked).bounds;
    PrRect bounds = prDrawItemGlyphs(item)->bounds;
    CHECK((facts.left <= bounds.left - 2 && facts.top <= bounds.top - 2 && facts.right >= bounds.right + 2));
}

TEST_CASE("a border records the sides that paint, and sides in an equal brush share it") {
    Pictures p;
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    PrDrawBorder border{.shape = {.rect = {0, 0, 10, 10}}};
    prDrawBorder(p.recorder, &border, {});
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 1, .style = PrDrawBorderStyle_Solid, .brush = &brush};
    prDrawBorder(p.recorder, &border, {.edges = PrDrawEdges_Snapped});
    const PrDrawPicture* picture = p.finish();
    PrDrawItem item = firstItem(picture);
    CHECK(prDrawItemNext(item).record == prDrawPictureItems(picture).last);
    const PrDrawBorder* recorded = prDrawItemBorder(item);
    CHECK(recorded->sides[0].brush != &brush);
    CHECK(recorded->sides[0].brush == recorded->sides[3].brush);
    CHECK(prDrawItemEdges(item) == PrDrawEdges_Snapped);
    CHECK(same(prDrawPictureFacts(picture).bounds, PrRect{0, 0, 10, 10}));
}

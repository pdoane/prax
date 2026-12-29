#include "pr/draw.h"
#include "pr/draw_filter.h"
#include "pr/draw_items.h"
#include "pr/draw_list.h"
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

// Records lists for one test, and releases them at its end.
struct Lists {
    PrDrawList* list = prDrawListCreate();      // the list being recorded
    Array<const PrDrawList*> frozen;

    Lists() = default;
    ~Lists() {
        for (const PrDrawList* done : frozen)
            prDrawListRelease(done);
        prDrawListRelease(list);
    }
    Lists(const Lists&) = delete;
    Lists& operator=(const Lists&) = delete;

    // Freezes the list being recorded, and begins the next.
    const PrDrawList* freeze() {
        const PrDrawList* done = prDrawListFreeze(list);
        frozen.push(done);
        list = prDrawListCreate();
        return done;
    }
};

String dump(const PrDrawList* list) {
    return String::adopt(prDrawListDump(list));
}

// Returns the number of items in `items`, and in every scope among them.
uint32_t countItems(PrDrawItems items) {
    uint32_t count = 0;
    for (PrDrawItem item : items)
        count += 1 + (prDrawItemIsScope(item) ? countItems(prDrawItemChildren(item)) : 0);
    return count;
}

PrDrawItem firstItem(const PrDrawList* list) {
    return PrDrawItem{prDrawListItems(list).first};
}

PrDrawStroke stroke(float width) {
    PrDrawStroke s = prDrawStrokeDefault();
    s.shape.width = width;
    return s;
}

void rect(PrDrawList* list, PrRect r, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryRect(r);
    prDrawShape(list, geometry, paint);
}

void pushTranslate(PrDrawList* list, PrVec2 offset) {
    PrDrawTransform transform{.affine = prDAffine2Translate(double(offset.x), double(offset.y))};
    prDrawPushTransform(list, transform);
}

void pushClipRect(PrDrawList* list, PrRect r, PrDrawEdges edges = PrDrawEdges_Antialiased) {
    PrDrawClip clip{.geometry = prDrawGeometryRect(r), .edges = edges};
    prDrawPushClip(list, clip);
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
    Lists p;
    rect(p.list, PrRect{0, 0, 10, 5}, {.color = kRed});
    PrDrawStroke thin = stroke(2);
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{5, 5}, PrVec2{3, 2});
    prDrawShape(p.list, ellipse, {.color = PrColor{0, 0, 1, 0.5f}, .stroke = &thin});
    PrDrawGeometry line{.kind = PrDrawGeometryKind_Line};
    line.line = {.start = {0, 0}, .end = {4, 4}};
    prDrawShape(p.list, line, {.color = kRed, .stroke = &thin});
    CHECK(dump(p.freeze()) == "shape rect 0 0 10 5 color 1 0 0 1\n"
        "shape ellipse 5 5 3 2 stroke 2 4 0 miter butt butt butt color 0 0 1 0.5\n"
        "shape line 0 0 4 4 stroke 2 4 0 miter butt butt butt color 1 0 0 1\n");
}

TEST_CASE("a paint's operator, blend mode and edges are recorded into its item") {
    Lists p;
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = kRed});
    rect(p.list, PrRect{0, 0, 1, 1}, {
        .color = kRed,
        .composite = PrDrawComposite_Copy,
        .blendMode = PrDrawBlendMode_Multiply,
        .edges = PrDrawEdges_Aliased,
    });
    const PrDrawList* list = p.freeze();
    PrDrawItem first = firstItem(list);
    PrDrawItem second = prDrawItemNext(first);
    CHECK(prDrawItemNext(second).record == prDrawListItems(list).last);
    CHECK(prDrawItemEdges(first) == PrDrawEdges_Antialiased);
    CHECK(prDrawItemComposite(first) == PrDrawComposite_SourceOver);
    CHECK(prDrawItemBlendMode(first) == PrDrawBlendMode_Normal);
    PrDrawPaint paint = prDrawItemPaint(second);
    CHECK(paint.edges == PrDrawEdges_Aliased);
    CHECK(paint.composite == PrDrawComposite_Copy);
    CHECK(paint.blendMode == PrDrawBlendMode_Multiply);
    CHECK(dump(list) == "shape rect 0 0 1 1 color 1 0 0 1\nshape rect 0 0 1 1 color 1 0 0 1 composite 2 blend 1 aliased\n");
    CHECK((prDrawListFacts(list).flags & PrDrawListFlag_ReadsDestination) != 0);
    // The operator is bounded to the shape.
    CHECK(!prDrawListFacts(list).unbounded);
    CHECK(same(prDrawListFacts(list).bounds, PrRect{0, 0, 1, 1}));
}

TEST_CASE("scopes and embedded lists nest no deeper than a list holds") {
    Lists p;
    // Scopes within the depth record, with what they hold.
    for (uint32_t i = 0; i < kPrDrawMaxDepth; ++i)
        pushTranslate(p.list, PrVec2{1, 0});
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed});
    // A scope deeper records nothing, nor anything inside it, however deep.
    for (uint32_t i = 0; i < 3; ++i)
        pushTranslate(p.list, PrVec2{1, 0});
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed});
    for (uint32_t i = 0; i < kPrDrawMaxDepth + 3; ++i)
        prDrawPop(p.list);
    const PrDrawList* deepest = p.freeze();
    CHECK(prDrawListDepth(deepest) == kPrDrawMaxDepth);
    CHECK(countItems(prDrawListItems(deepest)) == kPrDrawMaxDepth + 1);
    // An embed nests the list one deeper than the scopes around it.
    prDrawEmbed(p.list, deepest, PrDVec2{0, 0});
    CHECK(countItems(prDrawListItems(p.freeze())) == 0);
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed});
    const PrDrawList* leaf = p.freeze();
    CHECK(prDrawListDepth(leaf) == 0);
    pushTranslate(p.list, PrVec2{1, 0});
    prDrawEmbed(p.list, leaf, PrDVec2{0, 0});
    prDrawPop(p.list);
    CHECK(prDrawListDepth(p.freeze()) == 2);
}

TEST_CASE("a walk through every embedded list visits a bounded multiple of the distinct items that it reaches") {
    Lists p;
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed});
    const PrDrawList* leaf = p.freeze();
    CHECK(prDrawListWalkItems(leaf) == 1);
    CHECK(prDrawListDistinctItems(leaf) == 1);

    // Each list embeds the one before twice, until an embed would take it past the limit, which is the least limit for
    // so few distinct items.
    const PrDrawList* inner = leaf;
    uint64_t walked = 1;
    for (uint32_t level = 0; level < 40; ++level) {
        prDrawEmbed(p.list, inner, PrDVec2{0, 0});
        prDrawEmbed(p.list, inner, PrDVec2{1, 0});
        inner = p.freeze();
        CHECK(prDrawListWalkItems(inner) <= uint64_t(kPrDrawMaxWalkItems));
        walked = prDrawListWalkItems(inner);
    }
    CHECK(walked > uint64_t(kPrDrawMaxWalkItems) / 4);
    // A list that reaches few lists counts their items exactly: the leaf, then two embeds a level.
    prDrawEmbed(p.list, leaf, PrDVec2{0, 0});
    const PrDrawList* once = p.freeze();
    CHECK(prDrawListDistinctItems(once) == 2);

    // Lists that each embed two distinct lists, each of which embeds the one before: distinct lists, whose walk doubles
    // a level all the same.
    inner = leaf;
    uint64_t distinct = 1;
    for (uint32_t level = 0; level < 40; ++level) {
        const PrDrawList* halves[2];
        for (const PrDrawList*& half : halves) {
            prDrawEmbed(p.list, inner, PrDVec2{0, 0});
            half = p.freeze();
        }
        prDrawEmbed(p.list, halves[0], PrDVec2{0, 0});
        prDrawEmbed(p.list, halves[1], PrDVec2{1, 0});
        inner = p.freeze();
        distinct += 4;
        uint64_t estimate = prDrawListDistinctItems(inner);
        CHECK(estimate > distinct / 2);
        CHECK(estimate < distinct * 2);
        CHECK(prDrawListWalkItems(inner) <= uint64_t(kPrDrawMaxWalkItems));
    }

    // A body of more items than the least limit, embedded once and in a list that embeds it, draws whole, and so does a
    // page that shows it twice.
    for (uint32_t i = 0; i < uint32_t(kPrDrawMaxWalkItems) + 1000; ++i)
        rect(p.list, PrRect{float(i % 100), float(i / 100), float(i % 100) + 1, float(i / 100) + 1}, {.color = kRed});
    const PrDrawList* body = p.freeze();
    prDrawEmbed(p.list, body, PrDVec2{0, 0});
    const PrDrawList* scene = p.freeze();
    CHECK(prDrawListWalkItems(scene) == prDrawListWalkItems(body) + 1);
    prDrawEmbed(p.list, scene, PrDVec2{0, 0});
    prDrawEmbed(p.list, body, PrDVec2{0, 0});
    CHECK(prDrawListWalkItems(p.freeze()) == 2 * prDrawListWalkItems(body) + 3);
}

TEST_CASE("what cannot paint is not recorded") {
    Lists p;
    rect(p.list, PrRect{5, 5, 5, 10}, {.color = kRed});
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = PrColor{1, 0, 0, 0}});
    PrVec2 two[] = {{0, 0}, {1, 1}};
    uint32_t start = 0;
    uint64_t closed = 1;
    PrPathPolyline flat{two, &start, &closed, 2, 2, 1, 1};
    PrDrawGeometry polyline{.kind = PrDrawGeometryKind_Polyline};
    polyline.polyline = &flat;
    prDrawShape(p.list, polyline, {.color = kRed});
    PrPath* empty = prPathCreate();
    PrDrawGeometry path = prDrawGeometryPath(empty, PrPathFillRule_NonZero);
    prDrawShape(p.list, path, {.color = kRed});
    PrDrawStroke thin = stroke(1);
    prDrawShape(p.list, path, {.color = kRed, .stroke = &thin});
    prPathDestroy(empty);
    PrDrawStroke none = stroke(0);
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed, .stroke = &none});
    // A gradient without stops, or with no opacity, paints nothing.
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush noStops = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 0);
    rect(p.list, PrRect{0, 0, 1, 1}, {.brush = &noStops});
    PrDrawBrush faded = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    faded.opacity = 0;
    rect(p.list, PrRect{0, 0, 1, 1}, {.brush = &faded});
    // An image brush over a source that is not valid paints nothing.
    PrDrawBrush image = prDrawBrushImage(PrDrawSource{}, PrRect{0, 0, 1, 1}, PrDrawSampling_Linear);
    rect(p.list, PrRect{0, 0, 1, 1}, {.brush = &image});
    const PrDrawList* nothing = p.freeze();
    CHECK(prDrawListItems(nothing).first == prDrawListItems(nothing).last);
    CHECK(prRectIsEmpty(prDrawListFacts(nothing).bounds));
    CHECK(prDrawListMisses(nothing, prAffine2Identity(), PrRect{-1e6f, -1e6f, 1e6f, 1e6f}));
    // A rectangle with no area still strokes.
    rect(p.list, PrRect{5, 5, 5, 10}, {.color = kRed, .stroke = &thin});
    CHECK(countItems(prDrawListItems(p.freeze())) == 1);
}

TEST_CASE("a list's regions and slots are bounded where they lie, apart from what it paints") {
    Lists p;
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed});
    prDrawPushTransform(p.list, PrDrawTransform{.affine = prDAffine2Translate(100, 0)});
    prDrawRegion(p.list, 1, prDrawGeometryRect(PrRect{0, 0, 20, 20}));
    // A clip cuts the regions inside it.
    prDrawPushClip(p.list, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 50, 10, 60})});
    prDrawRegion(p.list, 2, prDrawGeometryRect(PrRect{0, 40, 30, 70}));
    prDrawPop(p.list);
    prDrawPop(p.list);
    const PrDrawList* list = p.freeze();
    const PrDrawListFacts facts = prDrawListFacts(list);
    CHECK(same(facts.bounds, PrRect{0, 0, 10, 10}));
    CHECK(same(facts.regions, PrRect{100, 0, 120, 60}));
    // A scroll's regions lie wherever its range moves them.
    prDrawPushScroll(p.list, 3, PrRect{0, 0, 0, 100});
    prDrawRegion(p.list, 4, prDrawGeometryRect(PrRect{0, 200, 10, 210}));
    prDrawPop(p.list);
    CHECK(same(prDrawListFacts(p.freeze()).regions, PrRect{0, 100, 10, 210}));
}

TEST_CASE("strokes, dashes, points and paths are copied as they are when recorded") {
    Lists p;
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
    prDrawShape(p.list, shape, {.color = kRed, .stroke = &dashed});
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{0, 0});
    prPathQuadTo(path, PrVec2{5, 10}, PrVec2{10, 0});
    prPathClose(path);
    uint64_t id = prPathId(path);
    PrDrawGeometry curve = prDrawGeometryPath(path, PrPathFillRule_EvenOdd);
    prDrawShape(p.list, curve, {.color = kRed});
    dashes[0] = 9;
    points[1] = PrVec2{7, 7};
    prPathClear(path);
    prPathDestroy(path);
    // Enough points to grow the list's storage many times, which moves what its items point to.
    for (int i = 0; i < 300; ++i)
        prDrawShape(p.list, shape, {.color = kRed, .stroke = &dashed});
    const PrDrawList* list = p.freeze();
    String text = dump(list);
    CHECK(prStringStartsWith(text, "shape polyline open 0 0 10 0 10 10 stroke 1 4 0 miter butt butt butt dashes 3 1 "
        "color 1 0 0 1\nshape path M 0 0 Q 5 10 10 0 Z evenodd color 1 0 0 1\n"));
    // The clone keeps the path's id, which caches key on.
    PrDrawGeometry cloned = prDrawItemGeometry(prDrawItemNext(firstItem(list)));
    CHECK(prPathId(cloned.path) == id);
    CHECK(prStringEndsWith(text, "open 0 0 7 7 10 10 stroke 1 4 0 miter butt butt butt dashes 9 1 color 1 0 0 1\n"));
}

TEST_CASE("a polyline records every contour, whether each is closed, and a copy of its points") {
    Lists p;
    PrVec2 points[] = {{0, 0}, {10, 0}, {10, 10}, {20, 0}, {30, 0}};
    uint32_t contours[] = {0, 3};
    uint64_t closed = 1;
    PrPathPolyline polyline{points, contours, &closed, 5, 5, 2, 2};
    PrDrawGeometry shape{.kind = PrDrawGeometryKind_Polyline, .rule = PrPathFillRule_EvenOdd};
    shape.polyline = &polyline;
    prDrawShape(p.list, shape, {.color = kRed});
    points[0] = PrVec2{5, 5};
    closed = 0;
    // A fill with no contour of three points has no area.
    PrPathPolyline flat{points + 3, contours, &closed, 2, 2, 1, 1};
    shape = PrDrawGeometry{.kind = PrDrawGeometryKind_Polyline};
    shape.polyline = &flat;
    prDrawShape(p.list, shape, {.color = kRed});
    PrDrawStroke thin = stroke(1);
    prDrawShape(p.list, shape, {.color = kRed, .stroke = &thin});
    CHECK(dump(p.freeze()) == "shape polyline closed 0 0 10 0 10 10 open 20 0 30 0 evenodd color 1 0 0 1\n"
        "shape polyline open 20 0 30 0 stroke 1 4 0 miter butt butt butt color 1 0 0 1\n");
}

TEST_CASE("scopes hold their children, which a reader skips with the scope") {
    Lists p;
    pushTranslate(p.list, PrVec2{2, 3});
    pushClipRect(p.list, PrRect{0, 0, 5, 5});
    CHECK(prDrawListOpenScopes(p.list) == 2);
    rect(p.list, PrRect{1, 1, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPushMark(p.list, 7);
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = kRed});
    CHECK(prDrawListOpenScopes(p.list) == 0);
    const PrDrawList* list = p.freeze();
    CHECK(dump(list) == "transform 1 0 0 1 2 3\n"
        "  clip rect 0 0 5 5\n"
        "    shape rect 1 1 4 4 color 1 0 0 1\n"
        "  mark 7\n"
        "    shape rect 0 0 1 1 color 1 0 0 1\n"
        "shape rect 0 0 1 1 color 1 0 0 1\n");
    uint32_t top = 0;
    for (PrDrawItem item : prDrawListItems(list)) {
        (void)item;
        ++top;
    }
    CHECK(top == 2);
    CHECK(countItems(prDrawListItems(list)) == 6);
    PrDrawItem transform = firstItem(list);
    CHECK(prDrawItemTransform(transform)->affine.e == 2);
    PrDrawItem clip = PrDrawItem{prDrawItemChildren(transform).first};
    CHECK(same(prDrawItemClip(clip).geometry.rect, PrRect{0, 0, 5, 5}));
    CHECK(prDrawItemMark(prDrawItemNext(clip)) == 7);
    // A scope's facts are in the space that it is recorded in.
    CHECK(same(prDrawItemFacts(clip).bounds, PrRect{1, 1, 4, 4}));
    CHECK(same(prDrawItemFacts(transform).bounds, PrRect{2, 3, 6, 7}));
    CHECK((prDrawItemFacts(transform).flags & PrDrawListFlag_Marks) != 0);
    CHECK(same(prDrawListFacts(list).bounds, PrRect{0, 0, 6, 7}));
}

TEST_CASE("an empty scope, an identity transform and a layer with no effect record nothing of their own") {
    Lists p;
    pushTranslate(p.list, PrVec2{2, 3});
    prDrawPushMark(p.list, 1);
    pushClipRect(p.list, PrRect{0, 0, 5, 5});
    prDrawPop(p.list);
    prDrawPop(p.list);
    prDrawPop(p.list);
    pushTranslate(p.list, PrVec2{0, 0});
    PrDrawLayer plain = prDrawLayerDefault();
    prDrawPushLayer(p.list, &plain);
    CHECK(prDrawListOpenScopes(p.list) == 2);
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    CHECK(dump(p.freeze()) == "shape rect 0 0 1 1 color 1 0 0 1\n");
}

TEST_CASE("a transform that collapses the plane draws nothing inside it") {
    Lists p;
    PrDrawTransform flat{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{0, 1}))};
    prDrawPushTransform(p.list, flat);
    rect(p.list, PrRect{0, 0, 10, 10}, {.color = kRed});
    prDrawPop(p.list);
    CHECK(dump(p.freeze()).isEmpty());
}

TEST_CASE("a clip path that outlines a rectangle with round or square corners is recorded as that rectangle") {
    Lists p;
    PrPath* path = prPathCreate();
    auto clipPath = [&](PrPathFillRule rule, PrDrawEdges edges) {
        PrDrawClip clip{.geometry = prDrawGeometryPath(path, rule), .edges = edges};
        prDrawPushClip(p.list, clip);
        rect(p.list, PrRect{0, 0, 100, 100}, {.color = kRed});
        prDrawPop(p.list);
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
    String text = dump(p.freeze());
    CHECK(prStringStartsWith(text, "clip rect 1 1 2 2\n  shape rect 0 0 100 100 color 1 0 0 1\n"
        "clip rect 1 1 2 2 aliased\n  shape rect 0 0 100 100 color 1 0 0 1\n"
        "clip corner-rect 10 20 14 28 corners 1 2 1 0 0 1 1 2 1 0 0 1\n  shape rect 0 0 100 100 color 1 0 0 1\n"
        "clip path M"));
}

TEST_CASE("a brush is copied, and consecutive items in an equal brush or stroke share the copy") {
    Lists p;
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    PrDrawStroke thin = stroke(1);
    PrDrawStroke wide = stroke(1);
    rect(p.list, PrRect{0, 0, 1, 1}, {.brush = &brush, .stroke = &thin});
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{5, 5}, PrVec2{1, 1});
    prDrawShape(p.list, ellipse, {.brush = &brush, .stroke = &wide});
    stops[0].offset = 0.5f;
    rect(p.list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = kRed});
    brush.opacity = 0.5f;
    rect(p.list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    const PrDrawList* list = p.freeze();
    PrDrawItem items[5];
    uint32_t count = 0;
    for (PrDrawItem item : prDrawListItems(list))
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
    Lists p;
    PrDrawTransform scale{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{2, 3}))};
    prDrawPushTransform(p.list, scale);
    pushClipRect(p.list, PrRect{0, 0, 10, 10});
    rect(p.list, PrRect{5, 5, 20, 20}, {.color = kRed});
    rect(p.list, PrRect{1, 1, 2, 2}, {.color = kRed, .composite = PrDrawComposite_Copy});
    prDrawPop(p.list);
    prDrawPop(p.list);
    const PrDrawList* list = p.freeze();
    PrDrawListFacts facts = prDrawListFacts(list);
    CHECK(!facts.unbounded);
    CHECK(same(facts.bounds, PrRect{2, 3, 20, 30}));
    CHECK(prDrawListMisses(list, prAffine2Identity(), PrRect{22, 0, 40, 40}));
    CHECK(!prDrawListMisses(list, prAffine2Identity(), PrRect{20.5f, 0, 40, 40}));
    CHECK(prDrawListMisses(list, prAffine2Translate(PrVec2{100, 0}), PrRect{0, 0, 98, 40}));
    // Without a clip, an operator that changes what lies beneath where the source is transparent still covers only its
    // shape.
    rect(p.list, PrRect{1, 1, 2, 2}, {.color = kRed, .composite = PrDrawComposite_Clear});
    const PrDrawList* clear = p.freeze();
    CHECK(!prDrawListFacts(clear).unbounded);
    CHECK(same(prDrawListFacts(clear).bounds, PrRect{1, 1, 2, 2}));
    CHECK(prDrawListMisses(clear, prAffine2Identity(), PrRect{50, 50, 60, 60}));
    // Contents clipped to nothing cover nothing, and are not recorded.
    pushClipRect(p.list, PrRect{0, 0, 0, 0}, PrDrawEdges_Snapped);
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    pushClipRect(p.list, PrRect{10, 10, 20, 20});
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    CHECK(dump(p.freeze()).isEmpty());
}

TEST_CASE("a non-scaling shadow reaches past its bounds in target pixels, which clips and misses keep") {
    Lists p;
    PrDrawShadow shadow{.nonScaling = true, .shape = {.rect = {0, 0, 10, 10}}, .offset = {0, 0}, .sigma = 1};
    PrDrawTransform scale{.affine = prDAffine2FromAffine2(prAffine2Scale(PrVec2{10, 10}))};
    prDrawPushTransform(p.list, scale);
    pushClipRect(p.list, PrRect{10, 0, 20, 10});
    prDrawShadow(p.list, &shadow, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    const PrDrawList* list = p.freeze();
    PrDrawListFacts facts = prDrawListFacts(list);
    // The blur reaches past the box into the clip, which bounds it.
    CHECK(same(facts.bounds, PrRect{100, 0, 200, 100}));
    CHECK(facts.reach == 0);
    prDrawShadow(p.list, &shadow, {.color = kRed});
    facts = prDrawListFacts(p.freeze());
    CHECK(same(facts.bounds, PrRect{0, 0, 10, 10}));
    CHECK(facts.reach == 4);
    CHECK(!prDrawListMisses(p.frozen.last(), prAffine2Identity(), PrRect{13, 0, 20, 10}));
    CHECK(prDrawListMisses(p.frozen.last(), prAffine2Identity(), PrRect{16, 0, 20, 10}));
}

TEST_CASE("a layer without bounds takes the bounds of its contents") {
    Lists p;
    PrDrawLayer isolated = prDrawLayerDefault();
    isolated.isolated = true;
    prDrawPushLayer(p.list, &isolated);
    pushTranslate(p.list, PrVec2{10, 20});
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    const PrDrawList* list = p.freeze();
    CHECK(dump(list) == "layer 10 20 14 24 isolated\n  transform 1 0 0 1 10 20\n    shape rect 0 0 4 4 color 1 0 0 1\n");
    // An operator that changes what lies outside the contents does not, and covers whatever it is clipped to.
    PrDrawLayer copy = prDrawLayerDefault();
    copy.composite = PrDrawComposite_Copy;
    prDrawPushLayer(p.list, &copy);
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    list = p.freeze();
    CHECK(prRectIsEmpty(prDrawItemLayer(firstItem(list))->bounds));
    CHECK(prDrawListFacts(list).unbounded);
    // With bounds, it covers them, even with no contents.
    copy.bounds = PrRect{0, 0, 8, 8};
    prDrawPushLayer(p.list, &copy);
    prDrawPop(p.list);
    list = p.freeze();
    CHECK(!prDrawListFacts(list).unbounded);
    CHECK(same(prDrawListFacts(list).bounds, PrRect{0, 0, 8, 8}));
    // A clip in the target's pixels, which need not be the layer's space, does not cut the contents' bounds.
    PrDrawLayer faded = prDrawLayerDefault();
    faded.opacity = 0.5f;
    prDrawPushLayer(p.list, &faded);
    PrDrawClip target{.geometry = prDrawGeometryRect(PrRect{0, 0, 105, 105}), .target = true};
    prDrawPushClip(p.list, target);
    rect(p.list, PrRect{100, 100, 120, 130}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    list = p.freeze();
    CHECK(same(prDrawItemLayer(firstItem(list))->bounds, PrRect{100, 100, 120, 130}));
}

TEST_CASE("a layer that draws nothing is removed with its contents") {
    Lists p;
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = kRed});
    PrDrawLayer transparent = prDrawLayerDefault();
    transparent.opacity = 0;
    prDrawPushLayer(p.list, &transparent);
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    PrDrawLayer isolated = prDrawLayerDefault();
    isolated.isolated = true;
    prDrawPushLayer(p.list, &isolated);
    pushClipRect(p.list, PrRect{0, 0, 0, 0}, PrDrawEdges_Snapped);
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    CHECK(dump(p.freeze()) == "shape rect 0 0 1 1 color 1 0 0 1\n");

    // A transparent child of a knockout layer still knocks out what its siblings drew.
    PrDrawLayer knockout = prDrawLayerDefault();
    knockout.knockout = true;
    prDrawPushLayer(p.list, &knockout);
    prDrawPushLayer(p.list, &transparent);
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPop(p.list);
    prDrawPop(p.list);
    const PrDrawList* list = p.freeze();
    CHECK(countItems(prDrawListItems(list)) == 3);
    CHECK((prDrawListFacts(list).flags & PrDrawListFlag_ReadsDestination) != 0);

    // What a removed layer referenced is released at once.
    PrTexture* texture = hostTexture(7, PrUVec2{1, 1});
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), PrRect{0, 0, 4, 4},
        PrDrawSampling_Linear);
    prDrawPushLayer(p.list, &transparent);
    rect(p.list, PrRect{0, 0, 4, 4}, {.brush = &brush});
    CHECK(prTextureReferences(texture) == 2);
    prDrawPop(p.list);
    CHECK(prTextureReferences(texture) == 1);
    // And the next item in the same brush holds it again.
    rect(p.list, PrRect{0, 0, 4, 4}, {.brush = &brush});
    list = p.freeze();
    CHECK(prDrawItemBrush(firstItem(list))->image.source.texture == texture);
    CHECK(prTextureReferences(texture) == 2);
    prTextureRelease(texture);
}

TEST_CASE("a scope that is removed takes what its own record pointed at, and what follows keeps its pointers") {
    // A clip whose polyline the record copies, around nothing, is removed. The items that take its place in the block
    // keep their own copies as the block grows.
    Lists p;
    PrVec2 triangle[] = {{0, 0}, {8, 0}, {0, 8}};
    uint32_t start = 0;
    uint64_t closed = 1;
    PrPathPolyline outline{triangle, &start, &closed, 3, 3, 1, 1};
    PrDrawGeometry shape{.kind = PrDrawGeometryKind_Polyline};
    shape.polyline = &outline;
    prDrawPushClip(p.list, PrDrawClip{.geometry = shape});
    prDrawPop(p.list);
    for (uint32_t i = 0; i < 1000; ++i)
        prDrawShape(p.list, shape, {.color = kRed});
    const PrDrawList* list = p.freeze();
    uint32_t count = 0;
    for (PrDrawItem item : prDrawListItems(list)) {
        ++count;
        const PrPathPolyline* copy = prDrawItemGeometry(item).polyline;
        REQUIRE(copy->pointCount == 3);
        CHECK(copy->points[1] == PrVec2{8, 0});
        CHECK(copy->points[2] == PrVec2{0, 8});
    }
    CHECK(count == 1000);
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
        Lists p;
        prDrawPushLayer(p.list, &layer);
        rect(p.list, PrRect{100, 100, 120, 130}, {.color = kRed});
        prDrawPop(p.list);
        return prDrawListFacts(p.freeze());
    };
    // The shadow moves right and up, and blurs by four sigmas.
    PrDrawLayer l = prDrawLayerDefault();
    l.filter = shadows;
    PrDrawListFacts facts = record(l);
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
    CHECK((facts.flags & PrDrawListFlag_ReadsBackdrop) != 0);
    behind.backdrop = shadows;
    facts = record(behind);
    REQUIRE(!facts.unbounded);
    CHECK(facts.bounds.left == doctest::Approx(100));
    CHECK(facts.bounds.right == doctest::Approx(120));
    // A layer holds its filters.
    Lists p;
    prDrawPushLayer(p.list, &l);
    prDrawPop(p.list);
    prDrawFilterRelease(floods);
    const PrDrawList* list = p.freeze();
    CHECK(prDrawFilterNodeCount(prDrawItemLayer(firstItem(list))->filter) == 1);
    prDrawFilterRelease(shadows);
    prDrawFilterRelease(cut);
    prDrawFilterRelease(regionFlood);
}

TEST_CASE("a backdrop reads beneath the list unless a backdrop root holds it") {
    PrDrawFilterNode node{.kind = PrDrawFilterKind_Offset, .inputs = {PrDrawFilterInput_Backdrop}};
    const PrDrawFilter* filter = filterOf(node, PrRect{0, 0, 10, 10});
    PrDrawLayer inner = prDrawLayerDefault();
    inner.backdrop = filter;
    auto reads = [&](const PrDrawLayer& outer) {
        Lists p;
        prDrawPushLayer(p.list, &outer);
        prDrawPushLayer(p.list, &inner);
        prDrawPop(p.list);
        prDrawPop(p.list);
        return (prDrawListFacts(p.freeze()).flags & PrDrawListFlag_ReadsBackdrop) != 0;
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
    Lists p;
    prDrawPushLayer(p.list, &projected);
    prDrawPop(p.list);
    CHECK((prDrawListFacts(p.freeze()).flags & PrDrawListFlag_ReadsBackdrop) != 0);
    prDrawFilterRelease(filter);
}

TEST_CASE("a layer in sRGB-linear is one layer, which reads the destination") {
    Lists p;
    PrDrawLayer linear = prDrawLayerDefault();
    linear.space = PrColorSpace_SrgbLinear;
    linear.blendMode = PrDrawBlendMode_Multiply;
    prDrawPushLayer(p.list, &linear);
    PrDrawLayer faded = prDrawLayerDefault();
    faded.opacity = 0.5f;
    prDrawPushLayer(p.list, &faded);
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 1, 1, 1}, .blendMode = PrDrawBlendMode_Screen});
    prDrawPop(p.list);
    prDrawPop(p.list);
    const PrDrawList* list = p.freeze();
    CHECK(dump(list) == "layer 0 0 1 1 blend 1 linear\n  layer 0 0 1 1 opacity 0.5\n"
        "    shape rect 0 0 1 1 color 1 1 1 1 blend 2\n");
    PrDrawItem outer = firstItem(list);
    CHECK(prDrawItemLayer(outer)->space == PrColorSpace_SrgbLinear);
    CHECK((prDrawListFacts(list).flags & PrDrawListFlag_ReadsDestination) != 0);
    // The faded layer isolates the screen blend inside it.
    PrDrawItem fadedItem{prDrawItemChildren(outer).first};
    CHECK((prDrawItemFacts(fadedItem).flags & PrDrawListFlag_ReadsDestination) == 0);
}

TEST_CASE("a projected layer is copied and bounded by its projected plane, and holds the pixels written in it") {
    Lists p;
    PrMatrix4 seen = prMatrix4Perspective(100);
    PrMatrix4 tilt = prMatrix4Rotate(PrVec3{1, 0, 0}, 0.8f);
    seen = prMatrix4Concat(&tilt, &seen);
    PrMatrix4 original = seen;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{-20, -20, 20, 20};
    layer.projection = &seen;
    prDrawPushLayer(p.list, &layer);
    rect(p.list, PrRect{-1000, -1000, 1000, 1000}, {.color = kRed});
    PrTexture* texture = hostTexture(7, PrUVec2{1, 1});
    prDrawPixels(p.list, prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), PrIVec2{500, 500});
    prTextureRelease(texture);
    prDrawPop(p.list);
    seen.m[0][0] = 0;
    const PrDrawList* list = p.freeze();
    const PrDrawLayer* recorded = prDrawItemLayer(firstItem(list));
    CHECK(recorded->projection != &seen);
    CHECK(recorded->projection->m[0][0] == original.m[0][0]);
    PrDrawListFacts facts = prDrawListFacts(list);
    PrRect landed = drawProjectionBounds(&original, PrRect{-20, -20, 20, 20});
    CHECK(facts.bounds.left == doctest::Approx(landed.left));
    CHECK(facts.bounds.bottom == doctest::Approx(landed.bottom));
    CHECK(!facts.unbounded);
    CHECK((facts.flags & PrDrawListFlag_WritesPixels) == 0);
}

TEST_CASE("pixels are written wherever the clips are, and a source that is not valid writes none") {
    Lists p;
    prDrawPixels(p.list, PrDrawSource{}, PrIVec2{10, 20});
    CHECK(dump(p.freeze()).isEmpty());
    PrTexture* texture = hostTexture(7, PrUVec2{4, 4});
    PrDrawSource image = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);
    PrDrawTransform scale{.affine = PrDAffine2{2, 0, 0, 2, 100, 100}};
    prDrawPushTransform(p.list, scale);
    pushClipRect(p.list, PrRect{0, 0, 1, 1});
    prDrawPixels(p.list, image, PrIVec2{10, 20});
    prDrawPop(p.list);
    prDrawPop(p.list);
    prTextureRelease(texture);
    const PrDrawList* list = p.freeze();
    PrDrawListFacts facts = prDrawListFacts(list);
    CHECK(facts.unbounded);
    CHECK((facts.flags & PrDrawListFlag_WritesPixels) != 0);
    CHECK(!prDrawListMisses(list, prAffine2Identity(), PrRect{500, 500, 501, 501}));
    CHECK(dump(list) == "transform 2 0 0 2 100 100\n  clip rect 0 0 1 1\n    pixels 10 20 source texture 0 0 4 4\n");
}

TEST_CASE("a list embeds another, which it holds, moved by an offset") {
    Lists p;
    rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawPushMark(p.list, 3);
    rect(p.list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 1, 1, 0}});
    prDrawPop(p.list);
    const PrDrawList* inner = prDrawListFreeze(p.list);
    p.list = prDrawListCreate();
    prDrawEmbed(p.list, inner, PrDVec2{100, 50});
    uint64_t id = prDrawListId(inner);
    prDrawListRelease(inner);
    const PrDrawList* outer = p.freeze();
    CHECK(prDrawListId(outer) != id);
    const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(firstItem(outer));
    CHECK(prDrawListId(embed->list) == id);
    CHECK(embed->offset.x == 100.0);
    CHECK(same(prDrawListFacts(outer).bounds, PrRect{100, 50, 104, 54}));
    CHECK(dump(outer) == "embed 100 50\n  shape rect 0 0 4 4 color 1 0 0 1\n");
    // A list that paints nothing is not embedded.
    const PrDrawList* empty = p.freeze();
    prDrawEmbed(p.list, empty, PrDVec2{0, 0});
    CHECK(dump(p.freeze()).isEmpty());
}

TEST_CASE("a list holds the textures that it draws until it is freed") {
    PrTexture* texture = hostTexture(7, PrUVec2{1, 1});
    PrDrawImageDraw image{.source = prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), .destination = {0, 0, 4, 4}};
    PrDrawList* list = prDrawListCreate();
    prDrawImage(list, &image, {.color = PrColor{1, 1, 1, 1}});
    CHECK(prTextureReferences(texture) == 2);
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(prDrawItemImage(firstItem(frozen))->source.texture == texture);
    prDrawListRelease(frozen);
    CHECK(prTextureReferences(texture) == 1);
    // A list released before it is frozen is discarded, with what it holds.
    PrDrawList* discarded = prDrawListCreate();
    prDrawImage(discarded, &image, {.color = PrColor{1, 1, 1, 1}});
    CHECK(prTextureReferences(texture) == 2);
    prDrawListRelease(discarded);
    CHECK(prTextureReferences(texture) == 1);
    prTextureRelease(texture);
}

TEST_CASE("a list awaits the textures that had not arrived, and so do the lists that play or sample it") {
    const uint8_t texel[4] = {255, 255, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texel, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    // A cache without a device answers every ask with Pending.
    PrTextureCacheDesc desc = prTextureCacheDescDefault(nullptr);
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    {
        Lists p;
        const PrTexture* texture = nullptr;
        PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);
        CHECK(prDrawRealize(p.list, cache, image, ask, &texture) == PrTextureCacheState_Pending);
        // An ask awaited twice is awaited once.
        prDrawAwait(p.list, image, ask);
        PrDrawImageDraw drawn{.source = prDrawSourceTexture(texture, PrRect{0, 0, 1, 1}, 0), .destination = {0, 0, 4, 4}};
        prDrawImage(p.list, &drawn, {.color = PrColor{1, 1, 1, 1}});
        prTextureRelease(texture);
        const PrDrawList* inner = prDrawListFreeze(p.list);
        REQUIRE(prDrawListAwaitedCount(inner) == 1);
        CHECK(prDrawListAwaited(inner, 0).source == image);
        p.list = prDrawListCreate();
        prDrawEmbed(p.list, inner, PrDVec2{0, 0});
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(inner, PrRect{0, 0, 4, 4}), PrRect{0, 0, 4, 4},
            PrDrawSampling_Linear);
        rect(p.list, PrRect{0, 0, 4, 4}, {.brush = &brush});
        const PrDrawList* outer = p.freeze();
        REQUIRE(prDrawListAwaitedCount(outer) == 1);
        CHECK(prDrawListAwaited(outer, 0).source == image);
        // A layer whose filter draws the list awaits what it awaits.
        PrDrawFilterNode node{.kind = PrDrawFilterKind_Image};
        node.image = PrDrawFilterImage{.source = prDrawSourceList(inner, PrRect{0, 0, 4, 4}), .rect = {0, 0, 4, 4}};
        const PrDrawFilter* filter = filterOf(node);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.filter = filter;
        prDrawPushLayer(p.list, &layer);
        rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
        prDrawPop(p.list);
        prDrawFilterRelease(filter);
        CHECK(prDrawListAwaitedCount(p.freeze()) == 1);
        prDrawListRelease(inner);
        // A list that awaits nothing has no asks.
        rect(p.list, PrRect{0, 0, 4, 4}, {.color = kRed});
        CHECK(prDrawListAwaitedCount(p.freeze()) == 0);
    }
    prTextureCacheDestroy(cache);
    CHECK(prTextureSourceReferences(image) == 1);
    prTextureSourceRelease(image);
}

TEST_CASE("each list has an id of its own, and once frozen, storage of what it holds") {
    Lists p;
    for (int i = 0; i < 1000; ++i)
        rect(p.list, PrRect{0, 0, float(i + 1), 1}, {.color = kRed});
    const PrDrawList* first = p.freeze();
    for (int i = 0; i < 1000; ++i)
        rect(p.list, PrRect{0, 0, float(i + 1), 1}, {.color = kRed});
    const PrDrawList* second = p.freeze();
    CHECK(prDrawListId(first) != prDrawListId(second));
    CHECK(dump(first) == dump(second));
    CHECK(prDrawListBytes(second) == prDrawListBytes(first));
    CHECK(prDrawListBytes(second) < 1000 * 48);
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
    Lists p;
    prDrawGlyphs(p.list, &run, PrVec2{100, 50}, {.color = kRed});
    glyphs[0].position.x = 7;
    prFontRelease(font);
    const PrDrawList* list = p.freeze();
    const PrFontGlyphRun* copy = &prDrawItemGlyphs(firstItem(list))->run;
    CHECK(copy->glyphs != glyphs);
    CHECK(copy->glyphs[0].position.x == 100);
    CHECK(copy->glyphs[1].position.x == 110);
    CHECK(copy->text.data != text);
    CHECK(copy->clusters[1] == 1);
    PrRect bounds = prDrawListFacts(list).bounds;
    CHECK(bounds.left <= 100);
    CHECK(bounds.top < 50 - 10);
    CHECK(bounds.bottom > 50);
    CHECK(bounds.right > 110);
    // The item holds the run's bounds, which its facts are, and no glyph of an outline font paints itself.
    CHECK(same(prDrawItemGlyphs(firstItem(list))->bounds, bounds));
    CHECK(prDrawItemGlyphs(firstItem(list))->flags == 0);
    CHECK(dump(list) == "glyphs 2 size 20 at 100 50 color 1 0 0 1\n");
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
    Lists p;
    prDrawGlyphs(p.list, &run, PrVec2{0, 0}, {.color = kRed});
    run.glyphCount = 2;
    prDrawGlyphs(p.list, &run, PrVec2{0, 0}, {.color = kRed});
    prDrawGlyphs(p.list, &run, PrVec2{0, 0}, {.color = kRed, .stroke = &stroke});
    prFontRelease(emoji);
    const PrDrawList* list = p.freeze();
    PrDrawItem item = firstItem(list);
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
    Lists p;
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    PrDrawBorder border{.shape = {.rect = {0, 0, 10, 10}}};
    prDrawBorder(p.list, &border, {});
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 1, .style = PrDrawBorderStyle_Solid, .brush = &brush};
    prDrawBorder(p.list, &border, {.edges = PrDrawEdges_Snapped});
    const PrDrawList* list = p.freeze();
    PrDrawItem item = firstItem(list);
    CHECK(prDrawItemNext(item).record == prDrawListItems(list).last);
    const PrDrawBorder* recorded = prDrawItemBorder(item);
    CHECK(recorded->sides[0].brush != &brush);
    CHECK(recorded->sides[0].brush == recorded->sides[3].brush);
    CHECK(prDrawItemEdges(item) == PrDrawEdges_Snapped);
    CHECK(same(prDrawListFacts(list).bounds, PrRect{0, 0, 10, 10}));
}

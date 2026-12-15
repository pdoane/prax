#include "pr/draw_commands.h"
#include "pr/draw_filter.h"
#include "pr/draw_list.h"
#include "pr/draw_transform.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/mem.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/vec.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

String dump(const PrDrawList* list) {
    return String::adopt(prDrawListDump(list));
}

// The first `lines` lines of `text`, each with its newline, or all of `text` if it has fewer.
PrStringView firstLines(PrStringView text, uint32_t lines) {
    size_t end = 0;
    for (uint32_t i = 0; i < lines && end < text.size; ++i)
        end += prStringFindByte(prStringSlice(text, end, text.size - end), '\n') + 1;
    return prStringSlice(text, 0, end < text.size ? end : text.size);
}

PrDrawStroke stroke(float width) {
    PrDrawStroke s = prDrawStrokeDefault();
    s.shape.width = width;
    return s;
}

constexpr PrColor kRed{1, 0, 0, 1};

// Maps the straight color `in` by `matrix` into `out`.
void apply(const PrAffine4& matrix, const float in[4], float out[4]) {
    for (int row = 0; row < 4; ++row) {
        out[row] = matrix.m[row][4];
        for (int column = 0; column < 4; ++column)
            out[row] += matrix.m[row][column] * in[column];
    }
}

// Returns a list, frozen, that fills a rectangle with an image of `source`. Returns a texture of 4 by 4 texels that no
// device holds, which a list only records, with `flags` and a reference for the caller.
PrTexture* fakeTexture(PrTextureFlags flags = 0) {
    PrTextureView view{
        .texture = PrGpuTexture{7},
        .format = PrGpuFormat_Rgba8,
        .extent = PrUVec2{4, 4},
        .levelCount = 1,
        .rect = PrRect{0, 0, 4, 4},
    };
    return prTextureCreate(nullptr, &view, flags);
}

// Returns a frozen list with a group that draws into a host's texture, which keeps the list from being settled.
PrDrawList* layeredList() {
    static uint64_t drawn = 0;
    PrDrawGroupLayer layer{.texture = PrGpuTexture{8}, .extent = PrUVec2{4, 4}, .drawn = &drawn, .revision = 1};
    PrDrawGroup group = prDrawGroupDefault();
    group.bounds = PrRect{0, 0, 4, 4};
    group.layer = &layer;
    PrDrawList* list = prDrawListCreate();
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListPopGroup(list);
    prDrawListFreeze(list);
    return list;
}

PrDrawList* imageList(PrDrawSource source) {
    PrDrawList* list = prDrawListCreate();
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{0, 0, 4, 4}, PrDrawSampling_Linear);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.brush = &brush});
    prDrawListFreeze(list);
    return list;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestDrawCApi() == 0);
}

TEST_CASE("shapes fill without a stroke and are stroked with one") {
    PrDrawList* list = prDrawListCreate();
    prDrawListClearRect(list, PrRect{0, 0, 64, 64}, PrColor{1, 1, 1, 1});
    prDrawListRect(list, PrRect{0, 0, 10, 5}, {.color = kRed});
    PrDrawStroke thin = stroke(2);
    prDrawListEllipse(list, PrVec2{5, 5}, PrVec2{3, 2}, 0, {.color = PrColor{0, 0, 1, 0.5f}, .stroke = &thin});
    prDrawListLine(list, PrVec2{0, 0}, PrVec2{4, 4}, {.color = kRed, .stroke = &thin});
    CHECK(dump(list) == "push-clip-rect 0 0 64 64\n"
        "clear 1 1 1 1\n"
        "pop-clip\n"
        "rect 0 0 10 5 color 1 0 0 1\n"
        "ellipse 5 5 3 2 0 stroke 2 4 0 miter butt butt butt color 0 0 1 0.5\n"
        "line 0 0 4 4 stroke 2 4 0 miter butt butt butt color 1 0 0 1\n");
    prDrawListRelease(list);
}

TEST_CASE("a paint's operator, blend mode and edges are recorded into its shape") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = kRed});
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {
        .color = kRed,
        .composite = PrDrawComposite_Copy,
        .blendMode = PrDrawBlendMode_Multiply,
        .edges = PrDrawEdges_Aliased,
    });
    REQUIRE(prDrawListCommandCount(list) == 2);
    const PrDrawCommand* commands = prDrawListCommands(list);
    CHECK(commands[0].antialias);
    CHECK(commands[0].composite == PrDrawComposite_SourceOver);
    CHECK(commands[0].blendMode == PrDrawBlendMode_Normal);
    CHECK(!commands[1].antialias);
    CHECK(commands[1].composite == PrDrawComposite_Copy);
    CHECK(commands[1].blendMode == PrDrawBlendMode_Multiply);
    CHECK(dump(list) == "rect 0 0 1 1 color 1 0 0 1\nrect 0 0 1 1 color 1 0 0 1 composite 2 blend 1 aliased\n");
    prDrawListRelease(list);
}

TEST_CASE("what cannot paint is not recorded") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{5, 5, 5, 10}, {.color = kRed});
    prDrawListRect(list, PrRect{0, 0, 10, 10}, {.color = PrColor{1, 0, 0, 0}});
    PrVec2 two[] = {{0, 0}, {1, 1}};
    prDrawListPolylineContour(list, two, 2, PrDrawContour_Closed, PrPathFillRule_NonZero, {.color = kRed});
    PrPath* empty = prPathCreate();
    prDrawListPath(list, empty, PrPathFillRule_NonZero, {.color = kRed});
    prPathDestroy(empty);
    CHECK(prDrawListCommandCount(list) == 0);
    PrDrawStroke thin = stroke(1);
    prDrawListRect(list, PrRect{5, 5, 5, 10}, {.color = kRed, .stroke = &thin});
    CHECK(prDrawListCommandCount(list) == 1);
    prDrawListRelease(list);
}

TEST_CASE("strokes, dashes, points and paths are copied as they are when recorded") {
    PrDrawList* list = prDrawListCreate();
    float dashes[] = {3, 1};
    PrDrawStroke dashed = stroke(1);
    dashed.shape.dashes = dashes;
    dashed.shape.dashCount = 2;
    PrVec2 points[] = {{0, 0}, {10, 0}, {10, 10}};
    prDrawListPolylineContour(list, points, 3, PrDrawContour_Open, PrPathFillRule_NonZero, {.color = kRed, .stroke = &dashed});
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{0, 0});
    prPathQuadTo(path, PrVec2{5, 10}, PrVec2{10, 0});
    prPathClose(path);
    prDrawListPath(list, path, PrPathFillRule_EvenOdd, {.color = kRed});
    dashes[0] = 9;
    points[1] = PrVec2{7, 7};
    prPathClear(path);
    prPathDestroy(path);
    for (int i = 0; i < 300; ++i)
        prDrawListPolylineContour(list, points, 3, PrDrawContour_Closed, PrPathFillRule_NonZero, {.color = kRed});
    String text = dump(list);
    CHECK(firstLines(text, 2) == "polyline open 0 0 10 0 10 10 stroke 1 4 0 miter butt butt butt dashes 3 1 color 1 0 0 1\n"
        "path M 0 0 Q 5 10 10 0 Z evenodd color 1 0 0 1\n");
    prDrawListRelease(list);
    prDrawListRelease(nullptr);
}

TEST_CASE("a polyline records every contour, whether each is closed, and a copy of its points") {
    PrDrawList* list = prDrawListCreate();
    PrVec2 points[] = {{0, 0}, {10, 0}, {10, 10}, {20, 0}, {30, 0}};
    uint32_t contours[] = {0, 3};
    uint64_t closed = 1;
    PrPathPolyline polyline{points, contours, &closed, 5, 5, 2, 2};
    prDrawListPolyline(list, &polyline, PrPathFillRule_EvenOdd, {.color = kRed});
    points[0] = PrVec2{5, 5};
    closed = 0;
    // A fill with no contour of three points has no area.
    PrPathPolyline flat{points + 3, contours, &closed, 2, 2, 1, 1};
    prDrawListPolyline(list, &flat, PrPathFillRule_NonZero, {.color = kRed});
    PrDrawStroke thin = stroke(1);
    prDrawListPolyline(list, &flat, PrPathFillRule_NonZero, {.color = kRed, .stroke = &thin});
    CHECK(dump(list) == "polyline closed 0 0 10 0 10 10 open 20 0 30 0 evenodd color 1 0 0 1\n"
        "polyline open 20 0 30 0 stroke 1 4 0 miter butt butt butt color 1 0 0 1\n");
    prDrawListRelease(list);
}

TEST_CASE("pushes and pops nest in one order") {
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{2, 3}));
    prDrawListPushClipRect(list, PrRect{0, 0, 5, 5}, PrDrawEdges_Antialiased);
    CHECK(prDrawListDepth(list) == 2);
    prDrawListPopClip(list);
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{1, 1});
    prPathLineTo(path, PrVec2{2, 1});
    prPathLineTo(path, PrVec2{1, 2});
    prPathClose(path);
    prDrawListPushClipPath(list, path, PrPathFillRule_EvenOdd, PrDrawEdges_Antialiased);
    prPathDestroy(path);
    prDrawListPopClip(list);
    prDrawListPopTransform(list);
    CHECK(prDrawListDepth(list) == 0);
    CHECK(dump(list) == "push-transform-affine 1 0 0 1 2 3\n"
        "push-clip-rect 0 0 5 5\n"
        "pop-clip\n"
        "push-clip-path M 1 1 L 2 1 L 1 2 Z evenodd\n"
        "pop-clip\n"
        "pop-transform\n");
    prDrawListRelease(list);
}

TEST_CASE("a clip path that outlines a rectangle with round or square corners is recorded as that rectangle") {
    PrDrawList* list = prDrawListCreate();
    PrPath* path = prPathCreate();
    // A rectangle, whose edges keep the path's: a path's edges do not snap.
    prPathAddRect(path, PrRect{1, 1, 2, 2});
    prDrawListPushClipPath(list, path, PrPathFillRule_EvenOdd, PrDrawEdges_Snapped);
    prDrawListPopClip(list);
    prDrawListPushClipPath(list, path, PrPathFillRule_NonZero, PrDrawEdges_Aliased);
    prDrawListPopClip(list);
    // A rounded rectangle, moved and scaled after it was built.
    prPathClear(path);
    PrCorner round = prCornerRound(PrVec2{2, 1});
    PrCorner square = prCornerRound(PrVec2{0, 0});
    PrPath* built = prPathCreate();
    prPathAddCornerRect(built, PrCornerRect{PrRect{0, 0, 8, 4}, {round, square, round, square}});
    prPathAddPath(path, built, prAffine2Concat(prAffine2Scale(PrVec2{0.5f, 2}), prAffine2Translate(PrVec2{10, 20})));
    prDrawListPushClipPath(list, path, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
    prDrawListPopClip(list);
    // An ellipse.
    prPathClear(path);
    prPathAddEllipse(path, PrVec2{5, 5}, PrVec2{4, 2}, 0);
    prDrawListPushClipPath(list, path, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
    prDrawListPopClip(list);
    // A turned rectangle stays a path.
    prPathClear(path);
    prPathAddPath(path, built, prAffine2Rotate(0.5f));
    prDrawListPushClipPath(list, path, PrPathFillRule_NonZero, PrDrawEdges_Antialiased);
    prDrawListPopClip(list);
    const PrDrawCommand* commands = prDrawListCommands(list);
    REQUIRE(prDrawListCommandCount(list) == 10);
    CHECK(firstLines(dump(list), 8) == "push-clip-rect 1 1 2 2\npop-clip\npush-clip-rect 1 1 2 2 aliased\npop-clip\n"
        "push-clip-corner-rect 10 20 14 28 corners 1 2 1 0 0 1 1 2 1 0 0 1\npop-clip\n"
        "push-clip-corner-rect 1 3 9 7 corners 4 2 1 4 2 1 4 2 1 4 2 1\npop-clip\n");
    CHECK(commands[8].kind == PrDrawCommandKind_PushClipPath);
    prPathDestroy(built);
    prPathDestroy(path);
    prDrawListRelease(list);
}

TEST_CASE("a group in sRGB-linear is recorded as groups in sRGB, which one pop closes") {
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.space = PrColorSpace_SrgbLinear;
    group.blendMode = PrDrawBlendMode_Multiply;
    // Without other effects, one group reads what lies beneath and copies its result over it.
    prDrawListPushGroup(list, &group);
    CHECK(prDrawListDepth(list) == 1);
    // With opacity, a group inside holds it.
    PrDrawGroup inner = group;
    inner.opacity = 0.5f;
    inner.blendMode = PrDrawBlendMode_Normal;
    prDrawListPushGroup(list, &inner);
    CHECK(prDrawListDepth(list) == 3);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 1, 1, 1}});
    prDrawListPopGroup(list);
    CHECK(prDrawListDepth(list) == 1);
    prDrawListPopGroup(list);
    CHECK(prDrawListDepth(list) == 0);
    REQUIRE(prDrawListCommandCount(list) == 7);
    const PrDrawCommand* commands = prDrawListCommands(list);
    const PrDrawGroup* outer = commands[0].group;
    CHECK(commands[0].composite == PrDrawComposite_Copy);
    CHECK(outer->space == PrColorSpace_Srgb);
    REQUIRE(outer->filter != nullptr);
    const PrDrawFilterNode& node = prDrawFilterNodes(outer->filter)[0];
    CHECK(node.kind == PrDrawFilterKind_Blend);
    CHECK(node.blend == PrDrawBlendMode_Multiply);
    CHECK(node.space == PrColorSpace_SrgbLinear);
    CHECK(node.inputs[1] == PrDrawFilterInput_Backdrop);
    CHECK(prDrawListReadsBackdrop(list));
    CHECK(commands[2].group->opacity == 0.5f);
    CHECK(commands[2].composite == PrDrawComposite_SourceOver);
    prDrawListRelease(list);
}

TEST_CASE("a list reads the destination where it composites with it, plus-lighter only where the target does not "
        "clamp, and a clear only at a clip's partial pixels") {
    const PrDrawTransform identity = prDrawTransformFromAffine2(prAffine2Identity());
    const PrDrawTransform half = prDrawTransformFromAffine2(prAffine2Translate(PrVec2{0.5f, 0}));
    const PrDrawTransform turned = prDrawTransformFromAffine2(prAffine2Rotate(0.3f));
    const PrColor16 clear = prColor16FromColor(PrColor{0, 0, 0, 0});

    PrDrawList* plain = prDrawListCreate();
    prDrawListRect(plain, PrRect{0, 0, 4, 4}, {.color = kRed});
    CHECK_FALSE(prDrawListReadsDestination(plain, &identity, true));
    prDrawListRect(plain, PrRect{0, 0, 4, 4}, {.color = kRed, .blendMode = PrDrawBlendMode_Multiply});
    CHECK(prDrawListReadsDestination(plain, &identity, true));
    prDrawListRelease(plain);

    // Plus-lighter adds as lighter into a target that clamps its channels, and reads one that does not, in an embedded
    // list too.
    PrDrawList* plus = prDrawListCreate();
    prDrawListRect(plus, PrRect{0, 0, 4, 4}, {.color = kRed, .composite = PrDrawComposite_PlusLighter});
    prDrawListFreeze(plus);
    CHECK_FALSE(prDrawListReadsDestination(plus, &identity, true));
    CHECK(prDrawListReadsDestination(plus, &identity, false));
    PrDrawList* playsPlus = prDrawListCreate();
    prDrawListEmbed(playsPlus, plus, PrDVec2{0, 0});
    CHECK_FALSE(prDrawListReadsDestination(playsPlus, &identity, true));
    CHECK(prDrawListReadsDestination(playsPlus, &identity, false));
    prDrawListRelease(playsPlus);
    prDrawListRelease(plus);

    PrDrawList* knockout = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.knockout = true;
    prDrawListPushGroup(knockout, &group);
    prDrawListRect(knockout, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawListPopGroup(knockout);
    CHECK(prDrawListReadsDestination(knockout, &identity, true));
    prDrawListRelease(knockout);

    // A clear within a rectangle on pixels writes, until a transform moves its edges off them or turns it.
    PrDrawList* cleared = prDrawListCreate();
    prDrawListClearRect(cleared, PrRect{1, 1, 5, 5}, clear);
    prDrawListFreeze(cleared);
    CHECK_FALSE(prDrawListReadsDestination(cleared, &identity, true));
    CHECK(prDrawListReadsDestination(cleared, &half, true));
    CHECK(prDrawListReadsDestination(cleared, &turned, true));
    prDrawListRelease(cleared);

    // An aliased clip covers whole pixels wherever its edges lie.
    PrDrawList* aliased = prDrawListCreate();
    prDrawListPushClipRect(aliased, PrRect{0.25f, 0.25f, 8.5f, 8.5f}, PrDrawEdges_Aliased);
    prDrawListClearRect(aliased, PrRect{0, 0, 16, 16}, clear);
    prDrawListPopClip(aliased);
    CHECK_FALSE(prDrawListReadsDestination(aliased, &identity, true));
    prDrawListRelease(aliased);

    // A clear in an embedded list lies within the clips of the list that plays it.
    PrDrawList* inner = prDrawListCreate();
    prDrawListPushClipRect(inner, PrRect{0, 0, 4, 4}, PrDrawEdges_Antialiased);
    prDrawListClearRect(inner, PrRect{0, 0, 4, 4}, clear);
    prDrawListPopClip(inner);
    prDrawListFreeze(inner);
    PrDrawList* outer = prDrawListCreate();
    prDrawListEmbed(outer, inner, PrDVec2{0, 0});
    CHECK_FALSE(prDrawListReadsDestination(outer, &identity, true));
    prDrawListEmbed(outer, inner, PrDVec2{0.5, 0});
    CHECK(prDrawListReadsDestination(outer, &identity, true));
    prDrawListRelease(outer);
    prDrawListRelease(inner);
}

TEST_CASE("a group draws without a layer if it is only isolated and nothing reads, or fades one shape") {
    // Records a group with `group`'s effects around what `contents` records, and returns how it draws.
    auto drawingOf = [](PrDrawGroup group, auto contents, PrDrawGroupSurface surface = PrDrawGroupSurface{}) {
        PrDrawList* list = prDrawListCreate();
        prDrawListPushGroup(list, &group);
        contents(list);
        prDrawListPopGroup(list);
        PrDrawGroupDrawing drawing = prDrawGroupDrawing(prDrawListCommands(list), prDrawListCommandCount(list), surface);
        prDrawListRelease(list);
        return drawing;
    };
    auto rect = [](PrDrawList* list) { prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed}); };
    PrDrawGroup none = prDrawGroupDefault();
    PrDrawGroup isolated = prDrawGroupDefault();
    isolated.isolated = true;
    PrDrawGroup faded = prDrawGroupDefault();
    faded.opacity = 0.5f;
    PrDrawGroup both = faded;
    both.isolated = true;
    PrDrawGroup knockout = prDrawGroupDefault();
    knockout.knockout = true;

    CHECK(drawingOf(none, rect) == PrDrawGroupDrawing_Direct);
    CHECK(drawingOf(knockout, rect) == PrDrawGroupDrawing_Layer);

    // Isolation matters only if something inside reads what lies beneath.
    CHECK(drawingOf(isolated, [&](PrDrawList* list) {
        rect(list);
        prDrawListPushGroup(list, &faded);
        rect(list);
        rect(list);
        prDrawListPopGroup(list);
    }) == PrDrawGroupDrawing_Direct);
    CHECK(drawingOf(isolated, [](PrDrawList* list) {
        prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed, .blendMode = PrDrawBlendMode_Multiply});
    }) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(isolated, [&](PrDrawList* list) {
        prDrawListPushGroup(list, &knockout);
        rect(list);
        prDrawListPopGroup(list);
    }) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(isolated, [](PrDrawList* list) {
        prDrawListClearRect(list, PrRect{0, 0, 4, 4}, prColor16FromColor(PrColor{0, 0, 0, 0.5f}));
    }) == PrDrawGroupDrawing_Layer);
    PrDrawList* reads = prDrawListCreate();
    prDrawListRect(reads, PrRect{0, 0, 4, 4}, {.color = kRed, .composite = PrDrawComposite_DestinationOut});
    prDrawListFreeze(reads);
    CHECK(drawingOf(isolated, [&](PrDrawList* list) { prDrawListEmbed(list, reads, PrDVec2{0, 0}); }) ==
        PrDrawGroupDrawing_Layer);
    prDrawListRelease(reads);

    // Opacity folds into one filled rectangle or corner rectangle, with or without isolation.
    CHECK(drawingOf(faded, rect) == PrDrawGroupDrawing_Faded);
    CHECK(drawingOf(both, rect) == PrDrawGroupDrawing_Faded);
    CHECK(drawingOf(faded, [](PrDrawList* list) {
        prDrawListPushClipRect(list, PrRect{1, 1, 3, 3}, PrDrawEdges_Antialiased);
        prDrawListCornerRect(list, prCornerRectRound(PrRect{0, 0, 4, 4}, 1), {.color = kRed});
        prDrawListPopClip(list);
    }) == PrDrawGroupDrawing_Faded);
    CHECK(drawingOf(faded, [&](PrDrawList* list) {
        rect(list);
        rect(list);
    }) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(faded, [](PrDrawList* list) {
        prDrawListEllipse(list, PrVec2{2, 2}, PrVec2{2, 2}, 0, {.color = kRed});
    }) == PrDrawGroupDrawing_Faded);
    CHECK(drawingOf(faded, [](PrDrawList* list) {
        PrPath* path = prPathCreate();
        prPathAddRect(path, PrRect{0, 0, 4, 4});
        prDrawListPath(list, path, PrPathFillRule_NonZero, {.color = kRed});
        prPathDestroy(path);
    }) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(faded, [](PrDrawList* list) {
        prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed, .blendMode = PrDrawBlendMode_Screen});
    }) == PrDrawGroupDrawing_Layer);
    PrDrawStroke stroke = prDrawStrokeDefault();
    CHECK(drawingOf(faded, [&](PrDrawList* list) {
        prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed, .stroke = &stroke});
    }) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(faded, [&](PrDrawList* list) {
        prDrawListEllipse(list, PrVec2{2, 2}, PrVec2{2, 2}, 0, {.color = kRed, .stroke = &stroke});
    }) == PrDrawGroupDrawing_Layer);

    // On a knockout group's surface, a group with an effect is one child, in a layer. Under a clip that covers some of
    // its pixels in part, an isolated group needs the layer, and a faded shape meets the clip once.
    PrDrawGroupSurface knockedOut{.knockout = true};
    PrDrawGroupSurface clipped{.clippedInPart = true};
    CHECK(drawingOf(none, rect, knockedOut) == PrDrawGroupDrawing_Direct);
    CHECK(drawingOf(isolated, rect, knockedOut) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(faded, rect, knockedOut) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(none, rect, clipped) == PrDrawGroupDrawing_Direct);
    CHECK(drawingOf(isolated, rect, clipped) == PrDrawGroupDrawing_Layer);
    CHECK(drawingOf(faded, rect, clipped) == PrDrawGroupDrawing_Faded);
}

TEST_CASE("a rectangle clip covers in part only the pixels of a box that its edges cut") {
    // Edges on pixels cut none.
    CHECK_FALSE(prDrawClipRectCoversInPart(PrRect{10, 10, 20, 20}, PrIRect{0, 0, 40, 40}));
    // A fractional edge cuts the pixel that it lies in, whether the box ends at that pixel or reaches past the clip.
    PrRect fractional{10.5f, 10, 20.5f, 20};
    CHECK(prDrawClipRectCoversInPart(fractional, PrIRect{10, 12, 15, 18}));
    CHECK(prDrawClipRectCoversInPart(fractional, PrIRect{15, 12, 21, 18}));
    CHECK(prDrawClipRectCoversInPart(fractional, PrIRect{0, 0, 40, 40}));
    // A box that touches the edge pixels' neighbors, or reaches past an edge on pixels, meets no partial pixel.
    CHECK_FALSE(prDrawClipRectCoversInPart(fractional, PrIRect{11, 12, 20, 18}));
    CHECK_FALSE(prDrawClipRectCoversInPart(fractional, PrIRect{11, 0, 20, 40}));
    // A box outside the clip meets none of its pixels.
    CHECK_FALSE(prDrawClipRectCoversInPart(fractional, PrIRect{30, 0, 40, 40}));
    // A clip narrower than a pixel covers its one pixel in part.
    CHECK(prDrawClipRectCoversInPart(PrRect{10.2f, 10, 10.8f, 20}, PrIRect{0, 0, 40, 40}));
}

TEST_CASE("a brush is copied, and commands in an equal brush share the copy") {
    PrDrawList* list = prDrawListCreate();
    PrDrawColorStop stops[] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PrColor{0, 0, 1, 1}}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    prDrawListEllipse(list, PrVec2{5, 5}, PrVec2{1, 1}, 0, {.brush = &brush});
    stops[0].offset = 0.5f;
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = kRed});
    REQUIRE(prDrawListCommandCount(list) == 4);
    const PrDrawCommand* commands = prDrawListCommands(list);
    CHECK(commands[0].brush == commands[1].brush);
    CHECK(commands[0].brush != commands[2].brush);
    CHECK(commands[0].brush->stops[0].offset == 0.0f);
    CHECK(commands[2].brush->stops[0].offset == 0.5f);
    CHECK(commands[3].brush == nullptr);
    // A command in a brush has the brush's opacity as its color's alpha.
    CHECK(prColorFromColor16(commands[0].color).a == 1.0f);
    brush.opacity = 0.5f;
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    CHECK(prColorFromColor16(prDrawListCommands(list)[4].color).a == 0.5f);
    // A gradient without stops, or with no opacity, paints nothing.
    brush.opacity = 0;
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    brush.opacity = 1;
    brush.stopCount = 0;
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    CHECK(prDrawListCommandCount(list) == 5);
    prDrawListRelease(list);
}

TEST_CASE("a singular transform is recorded as any other, for its backend to compose") {
    PrDrawList* list = prDrawListCreate();
    prDrawListPushTransformAffine2(list, prAffine2Scale(PrVec2{0, 1}));
    prDrawListRect(list, PrRect{0, 0, 10, 10}, {.color = kRed});
    prDrawListPopTransform(list);
    CHECK(dump(list) == "push-transform-affine 0 0 0 1 0 0\n"
        "rect 0 0 10 10 color 1 0 0 1\n"
        "pop-transform\n");
    prDrawListRelease(list);
}

TEST_CASE("new shapes, clips and groups record what they are given") {
    PrDrawList* list = prDrawListCreate();
    PrCornerRect shape{PrRect{0, 0, 10, 10}, {{{4, 4}, 2}, {{0, 0}, 1}, {{2, 3}, -1}, {{1, 1}, 1}}};
    prDrawListCornerRect(list, shape, {.color = kRed});
    prDrawListSector(list, PrVec2{5, 5}, 1, 4, 0, 2, {.color = kRed});
    prDrawListCapsule(list, PrVec2{0, 0}, PrVec2{4, 0}, 2, {.color = kRed});
    prDrawListPushClipCornerRect(list, shape, PrDrawEdges_Antialiased);
    prDrawListPushClipTargetRect(list, PrRect{0, 0, 3, 3}, PrDrawEdges_Antialiased);
    PrDrawGroup group = prDrawGroupDefault();
    group.opacity = 0.5f;
    group.isolated = true;
    group.bounds = PrRect{0, 0, 2, 2};
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = kRed});
    prDrawListPopGroup(list);
    prDrawListPopClip(list);
    prDrawListPopClip(list);
    shape.corners[0].shape = 7;
    CHECK(dump(list) == "corner-rect 0 0 10 10 corners 4 4 2 0 0 1 2 3 -1 1 1 1 color 1 0 0 1\n"
        "sector 5 5 1 4 0 2 color 1 0 0 1\n"
        "capsule 0 0 4 0 2 color 1 0 0 1\n"
        "push-clip-corner-rect 0 0 10 10 corners 4 4 2 0 0 1 2 3 -1 1 1 1\n"
        "push-clip-target-rect 0 0 3 3\n"
        "push-group 0 0 2 2 opacity 0.5 isolated\n"
        "rect 0 0 1 1 color 1 0 0 1\n"
        "pop-group\n"
        "pop-clip\n"
        "pop-clip\n");
    prDrawListRelease(list);
}

TEST_CASE("a group without bounds takes the bounds of its contents") {
    PrDrawList* list = prDrawListCreate();
    PrDrawGroup group = prDrawGroupDefault();
    group.isolated = true;
    prDrawListPushGroup(list, &group);
    prDrawListPushTransformAffine2(list, prAffine2Translate(PrVec2{10, 20}));
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawListPopTransform(list);
    prDrawListPopGroup(list);
    // The bounds reach as far as antialiasing does.
    CHECK(dump(list) == "push-group 9 19 15 25 opacity 1 isolated\n"
        "push-transform-affine 1 0 0 1 10 20\n"
        "rect 0 0 4 4 color 1 0 0 1\n"
        "pop-transform\n"
        "pop-group\n");
    prDrawListRelease(list);

    // An operator that changes what lies outside the contents takes their bounds, and its result covers the whole clip.
    list = prDrawListCreate();
    group = prDrawGroupDefault();
    group.composite = PrDrawComposite_Copy;
    prDrawListPushGroup(list, &group);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawListPopGroup(list);
    CHECK(prDrawListCommands(list)[0].group->bounds.right == 5);
    PrRect area{};
    CHECK_FALSE(prDrawGroupResultArea(prDrawListCommands(list)[0].group, &area));
    CHECK_FALSE(prDrawListMisses(list, prAffine2Identity(), PrRect{50, 50, 60, 60}));
    prDrawListRelease(list);

    // A group with a layer covers its bounds even with no contents.
    list = prDrawListCreate();
    uint64_t drawn = 0;
    PrDrawGroupLayer layer = {.extent = {4, 4}, .drawn = &drawn};
    group = prDrawGroupDefault();
    group.bounds = PrRect{0, 0, 4, 4};
    group.layer = &layer;
    prDrawListPushGroup(list, &group);
    prDrawListPopGroup(list);
    CHECK(prDrawListCommandCount(list) == 2);
    CHECK_FALSE(prDrawListMisses(list, prAffine2Identity(), PrRect{0, 0, 10, 10}));
    prDrawListRelease(list);
}

TEST_CASE("a group that draws nothing is removed with its contents") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = kRed});
    PrDrawGroup transparent = prDrawGroupDefault();
    transparent.opacity = 0;
    prDrawListPushGroup(list, &transparent);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawListPopGroup(list);
    // Contents clipped to nothing cover nothing.
    PrDrawGroup isolated = prDrawGroupDefault();
    isolated.isolated = true;
    prDrawListPushGroup(list, &isolated);
    prDrawListPushClipRect(list, PrRect{0, 0, 0, 0}, PrDrawEdges_Snapped);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawListPopClip(list);
    prDrawListPopGroup(list);
    CHECK(dump(list) == "rect 0 0 1 1 color 1 0 0 1\n");

    // A transparent child of a knockout group still knocks out what its siblings drew.
    PrDrawGroup knockout = prDrawGroupDefault();
    knockout.knockout = true;
    prDrawListPushGroup(list, &knockout);
    prDrawListPushGroup(list, &transparent);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = kRed});
    prDrawListPopGroup(list);
    prDrawListPopGroup(list);
    CHECK(prDrawListCommandCount(list) == 6);
    prDrawListRelease(list);
}

TEST_CASE("a list embeds another, which it holds and which stays frozen from then on") {
    PrDrawList* inner = prDrawListCreate();
    prDrawListPushTransformAffine2(inner, prAffine2Translate(PrVec2{10, 0}));
    PrDrawList* outer = prDrawListCreate();
    // A list with open pushes is not embedded.
    prDrawListEmbed(outer, inner, PrDVec2{0, 0});
    CHECK(prDrawListCommandCount(outer) == 0);
    uint64_t open = prDrawListId(inner);
    prDrawListRect(inner, PrRect{0, 0, 5, 5}, {.color = kRed});
    prDrawListPopTransform(inner);
    CHECK(prDrawListId(inner) != open);
    prDrawListEmbed(outer, inner, PrDVec2{0, 0});
    REQUIRE(prDrawListCommandCount(outer) == 1);
    PrRect bounds = prDrawListBounds(inner);
    CHECK(bounds.left <= 10.0f);
    CHECK(bounds.right >= 15.0f);
    CHECK(bounds.right <= 17.0f);
    uint64_t frozen = prDrawListId(inner);
    prDrawListRelease(inner);
    // The outer list's reference keeps the inner list alive.
    const PrDrawList* embedded = prDrawListCommands(outer)[0].embed.list;
    CHECK(prDrawListCommandCount(embedded) == 3);
    CHECK(prDrawListId(embedded) == frozen);
    prDrawListRelease(outer);
}

TEST_CASE("an embed moved by an offset is one command, and its bounds move with it") {
    PrDrawList* inner = prDrawListCreate();
    prDrawListRect(inner, PrRect{0, 0, 4, 4}, {.color = kRed});
    PrDrawList* outer = prDrawListCreate();
    prDrawListEmbed(outer, inner, PrDVec2{100, 50});
    REQUIRE(prDrawListCommandCount(outer) == 1);
    CHECK(prDrawListCommands(outer)[0].embed.offset.x == 100.0);
    PrRect bounds = prDrawListBounds(outer);
    // Bounds are outset for antialiasing.
    CHECK((bounds.left >= 96.0f && bounds.left <= 100.0f));
    CHECK((bounds.top >= 46.0f && bounds.top <= 50.0f));
    CHECK((bounds.right >= 104.0f && bounds.right <= 108.0f));
    prDrawListRelease(inner);
    prDrawListRelease(outer);
}

TEST_CASE("a list holds the textures that its sources draw until it is emptied or freed") {
    PrTexture* texture = fakeTexture();
    PrDrawSource source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);
    PrDrawList* list = prDrawListCreate();
    // Two brushes, which the list keeps apart.
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{0, 0, 4, 4}, PrDrawSampling_Linear);
    PrDrawBrush other = prDrawBrushImage(source, PrRect{8, 8, 12, 12}, PrDrawSampling_Nearest);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.brush = &brush});
    prDrawListRect(list, PrRect{8, 8, 12, 12}, {.brush = &other});
    CHECK(prTextureReferences(texture) == 3);
    prDrawListClear(list);
    CHECK(prTextureReferences(texture) == 1);
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.brush = &brush});
    CHECK(prTextureReferences(texture) == 2);
    prDrawListRelease(list);
    CHECK(prTextureReferences(texture) == 1);
    prTextureRelease(texture);
}

TEST_CASE("a list awaits the textures that it was recorded without, and so does a list that embeds it") {
    const uint8_t texel[4] = {255, 255, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texel, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    // A cache without a device answers every ask with Pending.
    PrTextureCacheDesc desc = prTextureCacheDescDefault(nullptr);
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    PrDrawList* inner = prDrawListCreate();
    const PrTexture* texture = nullptr;
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(0);
    CHECK(prDrawListRealize(inner, cache, image, ask, &texture) == PrTextureCacheState_Pending);
    prTextureRelease(texture);
    prDrawListRect(inner, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    REQUIRE(prDrawListAwaitedCount(inner) == 1);
    CHECK(prDrawListAwaited(inner, 0).source == image);
    PrDrawList* outer = prDrawListCreate();
    prDrawListEmbed(outer, inner, PrDVec2{0, 0});
    REQUIRE(prDrawListAwaitedCount(outer) == 1);
    CHECK(prDrawListAwaited(outer, 0).source == image);
    prDrawListRelease(inner);
    prDrawListClear(outer);
    CHECK(prDrawListAwaitedCount(outer) == 0);
    prDrawListRelease(outer);
    prTextureCacheDestroy(cache);
    CHECK(prTextureSourceReferences(image) == 1);
    prTextureSourceRelease(image);
}

TEST_CASE("a frozen list is settled unless it awaits an ask or draws into a host's texture, whatever it samples") {
    PrTexture* texture = fakeTexture();
    PrDrawSource source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);

    // A list that is not frozen may still change.
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    CHECK_FALSE(prDrawListIsSettled(list));
    prDrawListFreeze(list);
    CHECK(prDrawListIsSettled(list));
    prDrawListRelease(list);

    // A texture that does not animate draws the same from one frame to the next.
    PrDrawList* sampled = imageList(source);
    CHECK(prDrawListIsSettled(sampled));
    PrDrawNineSlice slices{};
    PrDrawList* nineSlice = prDrawListCreate();
    prDrawListNineSlice(nineSlice, source, &slices, PrRect{0, 0, 4, 4}, PrDrawSampling_Linear, {.color = PrColor{1, 1, 1, 1}});
    prDrawListFreeze(nineSlice);
    CHECK(prDrawListIsSettled(nineSlice));

    // A list that awaits an ask is replaced when the texture arrives.
    const uint8_t texel[4] = {255, 255, 255, 255};
    const PrTextureSource* image =
        prTextureSourceCreateCopy(PrPixelView{texel, 4, {1, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(nullptr);
    PrTextureCache* cache = prTextureCacheCreate(&desc);
    PrDrawList* awaiting = prDrawListCreate();
    const PrTexture* pending = nullptr;
    REQUIRE(prDrawListRealize(awaiting, cache, image, prTextureCacheAskEncoded(0), &pending) ==
        PrTextureCacheState_Pending);
    prTextureRelease(pending);
    prDrawListRect(awaiting, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListFreeze(awaiting);
    CHECK_FALSE(prDrawListIsSettled(awaiting));

    // A group that draws into the host's texture keeps what it drew there before.
    PrDrawList* layered = layeredList();
    CHECK_FALSE(prDrawListIsSettled(layered));

    PrDrawList* lists[] = {sampled, nineSlice, awaiting, layered};
    for (PrDrawList* l : lists)
        prDrawListRelease(l);
    prTextureCacheDestroy(cache);
    prTextureSourceRelease(image);
    prTextureRelease(texture);
}

TEST_CASE("a list that samples a texture that animates, by an embed, as a source, as a mask or through a filter, is "
        "unsettled") {
    PrTexture* texture = fakeTexture(PrTextureFlag_Animates);
    PrDrawList* inner = imageList(prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0));

    PrDrawList* embeds = prDrawListCreate();
    prDrawListEmbed(embeds, inner, PrDVec2{0, 0});
    prDrawListFreeze(embeds);
    PrDrawList* samples = imageList(prDrawSourceList(embeds, PrRect{0, 0, 4, 4}));
    PrDrawMask mask = prDrawMaskFromList(inner, PrRect{0, 0, 4, 4}, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
    PrDrawGroup group = prDrawGroupDefault();
    group.mask = &mask;
    PrDrawList* masked = prDrawListCreate();
    prDrawListPushGroup(masked, &group);
    prDrawListRect(masked, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListPopGroup(masked);
    prDrawListFreeze(masked);
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode node{};
    node.kind = PrDrawFilterKind_Image;
    node.image.source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);
    node.image.rect = PrRect{0, 0, 4, 4};
    prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawGroup filtered = prDrawGroupDefault();
    filtered.filter = filter;
    PrDrawList* filters = prDrawListCreate();
    prDrawListPushGroup(filters, &filtered);
    prDrawListRect(filters, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListPopGroup(filters);
    prDrawListFreeze(filters);

    PrDrawList* made[] = {inner, embeds, samples, masked, filters};
    for (uint32_t i = 0; i < 5; ++i) {
        CAPTURE(i);
        CHECK_FALSE(prDrawListIsSettled(made[i]));
    }
    CHECK_FALSE(prDrawFilterIsSettled(filter));
    prDrawFilterRelease(filter);
    for (PrDrawList* l : made)
        prDrawListRelease(l);
    prTextureRelease(texture);
}

TEST_CASE("a list that plays an unsettled list, by an embed, as a source, as a mask or through a filter, is unsettled") {
    PrTexture* texture = fakeTexture();
    PrDrawList* settled = imageList(prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0));
    PrDrawList* unsettled = layeredList();
    REQUIRE(prDrawListIsSettled(settled));
    REQUIRE_FALSE(prDrawListIsSettled(unsettled));
    PrDrawList* inners[] = {settled, unsettled};
    for (PrDrawList* inner : inners) {
        bool expected = inner == settled;
        CAPTURE(expected);

        PrDrawList* embeds = prDrawListCreate();
        prDrawListEmbed(embeds, inner, PrDVec2{0, 0});
        prDrawListFreeze(embeds);
        CHECK(prDrawListIsSettled(embeds) == expected);

        // Two levels deep: a list that samples a list that embeds the inner one.
        PrDrawList* samples = imageList(prDrawSourceList(embeds, PrRect{0, 0, 4, 4}));
        CHECK(prDrawListIsSettled(samples) == expected);

        PrDrawMask mask = prDrawMaskFromList(inner, PrRect{0, 0, 4, 4}, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
        PrDrawGroup group = prDrawGroupDefault();
        group.mask = &mask;
        PrDrawList* masked = prDrawListCreate();
        prDrawListPushGroup(masked, &group);
        prDrawListRect(masked, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListPopGroup(masked);
        prDrawListFreeze(masked);
        CHECK(prDrawListIsSettled(masked) == expected);

        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        PrDrawFilterNode node{};
        node.kind = PrDrawFilterKind_Image;
        node.image.source = prDrawSourceList(inner, PrRect{0, 0, 4, 4});
        node.image.rect = PrRect{0, 0, 4, 4};
        prDrawFilterBuilderAdd(builder, &node);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        CHECK(prDrawFilterIsSettled(filter) == expected);
        PrDrawGroup filtered = prDrawGroupDefault();
        filtered.filter = filter;
        PrDrawList* filters = prDrawListCreate();
        prDrawListPushGroup(filters, &filtered);
        prDrawListRect(filters, PrRect{0, 0, 4, 4}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListPopGroup(filters);
        prDrawListFreeze(filters);
        CHECK(prDrawListIsSettled(filters) == expected);
        prDrawFilterRelease(filter);

        PrDrawList* made[] = {embeds, samples, masked, filters};
        for (PrDrawList* l : made)
            prDrawListRelease(l);
    }
    prDrawListRelease(settled);
    prDrawListRelease(unsettled);
    prTextureRelease(texture);
}

TEST_CASE("a texture source samples its rect where the texture's view holds the picture") {
    // A picture of 2 by 1 texels in a slot of a shared page, at (40, 8).
    PrTextureView view{
        .texture = PrGpuTexture{7},
        .format = PrGpuFormat_Rgba8,
        .alpha = PrTextureAlpha_Premultiplied,
        .extent = PrUVec2{256, 256},
        .levelCount = 1,
        .rect = PrRect{40, 8, 42, 9},
        .source = PrUVec2{2, 1},
    };
    PrTexture* texture = prTextureCreate(nullptr, &view, 0);
    PrDrawSource source = prDrawSourceTexture(texture, PrRect{0, 0, 2, 1}, 0);
    CHECK(source.kind == PrDrawSourceKind_Texture);
    CHECK(prDrawSourceTexels(source).x == 2);
    CHECK(prDrawSourceTexels(source).y == 1);
    PrDrawSampled sampled{};
    REQUIRE(prDrawSourceSampled(source, &sampled));
    CHECK(sampled.view.texture.id == 7);
    CHECK(sampled.view.alpha == PrTextureAlpha_Premultiplied);
    CHECK(sampled.view.extent.x == 256);
    CHECK(sampled.rect.left == 40.0f);
    CHECK(sampled.rect.right == 42.0f);
    CHECK(sampled.rect.top == 8.0f);
    PrDrawList* list = prDrawListCreate();
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{0, 0, 20, 10}, PrDrawSampling_Linear);
    prDrawListRect(list, PrRect{0, 0, 20, 10}, {.brush = &brush});
    CHECK(prDrawListCommands(list)[0].brush->image.source.texture == texture);
    prDrawListRelease(list);
    // A texture that holds nothing samples nothing.
    PrTextureView none{};
    prTextureSet(texture, nullptr, &none, 0);
    CHECK_FALSE(prDrawSourceSampled(source, &sampled));
    prTextureRelease(texture);
}

TEST_CASE("an upright image brush shows the stored texels turned as the orientation of the image says") {
    // A quarter turn clockwise, as EXIF's orientation 6 says, of an image of 2 by 1 stored texels in a slot at (40, 8).
    PrTextureDesc desc = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{2, 1}, PrTextureAlpha_Straight);
    desc.orientation = PrTextureOrientationFlag_Transpose | PrTextureOrientationFlag_FlipX;
    PrUVec2 shown = prTextureDescDisplayedExtent(&desc);
    CHECK(shown.x == 1);
    CHECK(shown.y == 2);
    PrTextureView view{
        .texture = PrGpuTexture{7},
        .format = PrGpuFormat_Rgba8,
        .extent = PrUVec2{256, 256},
        .levelCount = 1,
        .rect = PrRect{40, 8, 42, 9},
        .source = PrUVec2{2, 1},
    };
    PrTexture* texture = prTextureCreate(nullptr, &view, 0);
    PrRect displayed{0, 0, 1, 2};
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, displayed, desc.orientation),
        PrRect{10, 20, 20, 40}, PrDrawSampling_Linear);
    prDrawBrushImageUpright(&brush, desc.orientation, PrRect{0, 0, float(desc.extent.x), float(desc.extent.y)});
    // The source's rect is the stored texels of the picture, which the texture's view maps to the slot.
    CHECK(brush.image.source.rect.left == 0.0f);
    CHECK(brush.image.source.rect.right == 2.0f);
    CHECK(brush.image.source.rect.top == 0.0f);
    CHECK(brush.image.source.rect.bottom == 1.0f);
    PrDrawSampled sampled{};
    REQUIRE(prDrawSourceSampled(brush.image.source, &sampled));
    CHECK(sampled.rect.left == 40.0f);
    CHECK(sampled.rect.right == 42.0f);
    CHECK(sampled.rect.top == 8.0f);
    CHECK(sampled.rect.bottom == 9.0f);
    prTextureRelease(texture);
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
}

TEST_CASE("a filter builder numbers its nodes in order") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_SourceAlpha;
    blur.blur.sigma = PrVec2{2, 2};
    CHECK(prDrawFilterBuilderAdd(builder, &blur) == 0);
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = 0;
    offset.offset = PrVec2{3, 4};
    CHECK(prDrawFilterBuilderAdd(builder, &offset) == 1);
    const PrDrawFilter* filter = nullptr;
    filter = prDrawFilterCreate(builder);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    PrRect outset = prDrawFilterOutset(filter);
    CHECK(outset.right >= 6.0f);
    CHECK(outset.left <= -6.0f);
    PrDrawGroup group = prDrawGroupDefault();
    group.filter = filter;
    PrDrawList* list = prDrawListCreate();
    prDrawListPushGroup(list, &group);
    prDrawListPopGroup(list);
    prDrawFilterRelease(filter);
    CHECK(prDrawFilterNodeCount(prDrawListCommands(list)[0].group->filter) == 2);
    prDrawListRelease(list);
    // Octaves beyond those that add anything visible are dropped.
    PrDrawFilterNode noise{};
    noise.kind = PrDrawFilterKind_Turbulence;
    noise.turbulence.baseFrequency = PrVec2{0.1f, 0.1f};
    noise.turbulence.octaves = 1000;
    prDrawFilterBuilderAdd(builder, &noise);
    filter = prDrawFilterCreate(builder);
    CHECK(prDrawFilterNodes(filter)[0].turbulence.octaves == 16);
    prDrawFilterRelease(filter);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("a filter composes a chain of color transforms where that changes no result") {
    auto matrixNode = [](PrDrawFilterInput input, PrAffine4 m, PrColorSpace space = PrColorSpace_Srgb) {
        PrDrawFilterNode n{};
        n.kind = PrDrawFilterKind_ColorMatrix;
        n.space = space;
        n.inputs[0] = input;
        n.matrix = m;
        return n;
    };
    auto opacityNode = [](PrDrawFilterInput input, float amount) {
        PrDrawFilterNode n{};
        n.kind = PrDrawFilterKind_ComponentTransfer;
        n.inputs[0] = input;
        n.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = amount};
        return n;
    };
    // Grayscale at half strength keeps every color within [0, 1], and opacity keeps transparency.
    PrAffine4 gray{};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            gray.m[r][c] = 0.5f * (c == 0 ? 0.2126f : c == 1 ? 0.7152f : 0.0722f) + (r == c ? 0.5f : 0);
    }
    gray.m[3][3] = 1;
    auto build = [](Span<const PrDrawFilterNode> nodes) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        for (const PrDrawFilterNode& n : nodes)
            prDrawFilterBuilderAdd(builder, &n);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        return filter;
    };
    const PrDrawFilterNode chain[] = {matrixNode(PrDrawFilterInput_Source, gray), opacityNode(0, 0.25f)};
    const PrDrawFilter* filter = build(chain);
    REQUIRE(prDrawFilterNodeCount(filter) == 1);
    const PrDrawFilterNode& one = prDrawFilterNodes(filter)[0];
    CHECK(one.kind == PrDrawFilterKind_ColorMatrix);
    CHECK(one.inputs[0] == PrDrawFilterInput_Source);
    CHECK(one.matrix.m[0][0] == doctest::Approx(gray.m[0][0]));
    CHECK(one.matrix.m[3][3] == doctest::Approx(0.25f));
    prDrawFilterRelease(filter);
    // Saturation past 1 takes colors out of [0, 1], whose clamp the composition would skip.
    const PrDrawFilterNode saturated[] = {
        matrixNode(PrDrawFilterInput_Source, prDrawColorMatrixSaturate(2)), matrixNode(0, gray),
    };
    filter = build(saturated);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    prDrawFilterRelease(filter);
    // An alpha that a color sets would show the color that the first node's transparent result loses.
    PrAffine4 opaque = gray;
    opaque.m[3][4] = 0.5f;
    const PrDrawFilterNode revealing[] = {matrixNode(PrDrawFilterInput_Source, gray), matrixNode(0, opaque)};
    filter = build(revealing);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    prDrawFilterRelease(filter);
    // Nodes in different spaces, and a node that another also reads, stay apart.
    const PrDrawFilterNode spaces[] = {
        matrixNode(PrDrawFilterInput_Source, gray), matrixNode(0, gray, PrColorSpace_SrgbLinear),
    };
    filter = build(spaces);
    CHECK(prDrawFilterNodeCount(filter) == 2);
    prDrawFilterRelease(filter);
    PrDrawFilterNode merge{};
    merge.kind = PrDrawFilterKind_Composite;
    merge.inputs[0] = 1;
    merge.inputs[1] = 0;
    const PrDrawFilterNode shared[] = {matrixNode(PrDrawFilterInput_Source, gray), opacityNode(0, 0.5f), merge};
    filter = build(shared);
    CHECK(prDrawFilterNodeCount(filter) == 3);
    prDrawFilterRelease(filter);
}

TEST_CASE("a filter keeps transparency where each node's result is transparent where the inputs it needs are") {
    auto node = [](PrDrawFilterKind kind, PrDrawFilterInput a = PrDrawFilterInput_Source,
            PrDrawFilterInput b = PrDrawFilterInput_Source) {
        PrDrawFilterNode n{};
        n.kind = kind;
        n.inputs[0] = a;
        n.inputs[1] = b;
        return n;
    };
    auto keeps = [](Span<const PrDrawFilterNode> nodes) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        for (const PrDrawFilterNode& n : nodes)
            prDrawFilterBuilderAdd(builder, &n);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        bool answer = prDrawFilterKeepsTransparency(filter);
        prDrawFilterRelease(filter);
        return answer;
    };
    PrDrawFilterNode shadow = node(PrDrawFilterKind_DropShadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {3, 4}, .sigma = {2, 2}, .color = PR_COLOR16(0, 0, 0, 0.5f)};
    CHECK(keeps(Span<const PrDrawFilterNode>(&shadow, 1)));
    PrDrawFilterNode blur = node(PrDrawFilterKind_Blur);
    blur.blur.sigma = PrVec2{2, 2};
    CHECK(keeps(Span<const PrDrawFilterNode>(&blur, 1)));
    // A blur that wraps reads the far side of its input's region.
    blur.blur.edge = PrImageEdgeMode_Wrap;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&blur, 1)));
    // Opacity keeps it, and an alpha that a matrix or a transfer sets from nothing does not.
    PrDrawFilterNode matrix = node(PrDrawFilterKind_ColorMatrix);
    matrix.matrix.m[3][3] = 0.5f;
    CHECK(keeps(Span<const PrDrawFilterNode>(&matrix, 1)));
    matrix.matrix.m[3][4] = 0.1f;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&matrix, 1)));
    PrDrawFilterNode transfer = node(PrDrawFilterKind_ComponentTransfer);
    transfer.transfer[PrDrawChannel_A] = PrDrawTransfer{.kind = PrDrawTransferKind_Gamma, .amplitude = 1, .exponent = 2};
    CHECK(keeps(Span<const PrDrawFilterNode>(&transfer, 1)));
    transfer.transfer[PrDrawChannel_A].exponent = 0;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&transfer, 1)));
    // A flood is clear only without alpha, and source-in of the contents over a flood is clear where they are.
    PrDrawFilterNode flood = node(PrDrawFilterKind_Flood);
    flood.flood = PR_COLOR16(1, 0, 0, 1);
    CHECK(!keeps(Span<const PrDrawFilterNode>(&flood, 1)));
    PrDrawFilterNode in = node(PrDrawFilterKind_Composite, 0, PrDrawFilterInput_Source);
    in.composite = PrDrawComposite_SourceIn;
    const PrDrawFilterNode floodIn[] = {flood, in};
    CHECK(keeps(floodIn));
    PrDrawFilterNode over = in;
    over.composite = PrDrawComposite_SourceOver;
    const PrDrawFilterNode floodOver[] = {flood, over};
    CHECK(!keeps(floodOver));
    // Arithmetic with a constant term, the backdrop, and generators do not keep it.
    PrDrawFilterNode arithmetic = node(PrDrawFilterKind_Arithmetic);
    arithmetic.k[1] = 1;
    CHECK(keeps(Span<const PrDrawFilterNode>(&arithmetic, 1)));
    arithmetic.k[3] = 0.1f;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&arithmetic, 1)));
    PrDrawFilterNode backdrop = node(PrDrawFilterKind_Offset, PrDrawFilterInput_Backdrop);
    CHECK(!keeps(Span<const PrDrawFilterNode>(&backdrop, 1)));
    PrDrawFilterNode noise = node(PrDrawFilterKind_Turbulence);
    noise.turbulence.baseFrequency = PrVec2{0.1f, 0.1f};
    noise.turbulence.octaves = 1;
    CHECK(!keeps(Span<const PrDrawFilterNode>(&noise, 1)));
}

TEST_CASE("a group's result spreads past its contents by its filter's spread, within the filter's region") {
    auto build = [](const PrDrawFilterNode& n, PrRect region) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderSetRegion(builder, region);
        prDrawFilterBuilderAdd(builder, &n);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        return filter;
    };
    PrDrawFilterNode shadow{};
    shadow.kind = PrDrawFilterKind_DropShadow;
    shadow.inputs[0] = PrDrawFilterInput_Source;
    shadow.shadow = PrDrawFilterShadow{.offset = {10, -6}, .sigma = {2, 2}, .color = PR_COLOR16(0, 0, 0, 1)};
    PrDrawFilterNode flood{};
    flood.kind = PrDrawFilterKind_Flood;
    flood.flood = PR_COLOR16(0, 0, 1, 1);
    const PrDrawFilter* shadows = build(shadow, PrRect{});
    const PrDrawFilter* cut = build(shadow, PrRect{0, 0, 125, 500});
    const PrDrawFilter* floods = build(flood, PrRect{});
    const PrDrawFilter* regionFlood = build(flood, PrRect{50, 60, 70, 80});
    // Records the group over a rect, and writes the bounds that the list gives it and the area of its result. Returns
    // whether the result has an area.
    auto record = [](const PrDrawGroup& g, PrRect* bounds, PrRect* area) {
        PrDrawList* list = prDrawListCreate();
        prDrawListPushGroup(list, &g);
        prDrawListRect(list, PrRect{100, 100, 120, 130}, {.color = PrColor{1, 0, 0, 1}});
        prDrawListPopGroup(list);
        const PrDrawGroup& recorded = *prDrawListCommands(list)[0].group;
        *bounds = recorded.bounds;
        bool known = prDrawGroupResultArea(&recorded, area);
        prDrawListRelease(list);
        return known;
    };
    // The bounds are the contents', a unit past the rect for antialiasing, whatever the filter. The shadow moves right
    // and up, and blurs by four sigmas.
    PrDrawGroup g = prDrawGroupDefault();
    g.filter = shadows;
    PrRect bounds{};
    PrRect area{};
    REQUIRE(record(g, &bounds, &area));
    CHECK(bounds.left == doctest::Approx(99));
    CHECK(bounds.bottom == doctest::Approx(131));
    CHECK(area.left == doctest::Approx(99 - 8));
    CHECK(area.top == doctest::Approx(99 - 6 - 8));
    CHECK(area.right == doctest::Approx(121 + 10 + 8));
    CHECK(area.bottom == doctest::Approx(131 + 8));
    // The filter's region cuts the result.
    g.filter = cut;
    REQUIRE(record(g, &bounds, &area));
    CHECK(area.right == doctest::Approx(125));
    // A flood draws over its region, or anywhere without one.
    g.filter = regionFlood;
    REQUIRE(record(g, &bounds, &area));
    CHECK(area.left == doctest::Approx(50));
    CHECK(area.bottom == doctest::Approx(80));
    g.filter = floods;
    CHECK_FALSE(record(g, &bounds, &area));
    CHECK(bounds.left == doctest::Approx(99));
    // A group without a filter covers its contents.
    PrDrawGroup faded = prDrawGroupDefault();
    faded.opacity = 0.5f;
    REQUIRE(record(faded, &bounds, &area));
    CHECK(area.left == doctest::Approx(99));
    CHECK(area.bottom == doctest::Approx(131));
    // A backdrop adds its own region, and draws anywhere without one.
    PrDrawGroup behind = prDrawGroupDefault();
    behind.backdrop = regionFlood;
    REQUIRE(record(behind, &bounds, &area));
    CHECK(area.left == doctest::Approx(50));
    CHECK(area.right == doctest::Approx(121));
    behind.backdrop = shadows;
    CHECK_FALSE(record(behind, &bounds, &area));
    // A clip in the target's pixels, which need not be the group's space, does not cut the contents' bounds.
    PrDrawList* list = prDrawListCreate();
    prDrawListPushGroup(list, &faded);
    prDrawListPushClipTargetRect(list, PrRect{0, 0, 105, 105}, PrDrawEdges_Antialiased);
    prDrawListRect(list, PrRect{100, 100, 120, 130}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListPopClip(list);
    prDrawListPopGroup(list);
    CHECK(prDrawListCommands(list)[0].group->bounds.right == doctest::Approx(121));
    prDrawListRelease(list);
    prDrawFilterRelease(shadows);
    prDrawFilterRelease(cut);
    prDrawFilterRelease(floods);
    prDrawFilterRelease(regionFlood);
}

TEST_CASE("a filter node clamps negative sizes and produces nothing for parameters that are not finite") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode blur{};
    blur.kind = PrDrawFilterKind_Blur;
    blur.inputs[0] = PrDrawFilterInput_Source;
    blur.blur.sigma = PrVec2{-1, 2};
    prDrawFilterBuilderAdd(builder, &blur);
    PrDrawFilterNode shadow{};
    shadow.kind = PrDrawFilterKind_DropShadow;
    shadow.inputs[0] = PrDrawFilterInput_Source;
    shadow.region = PrRect{0, 0, 10, 10};
    shadow.shadow.sigma = PrVec2{kPrF32Infinity, 1};
    prDrawFilterBuilderAdd(builder, &shadow);
    PrDrawFilterNode morphology{};
    morphology.kind = PrDrawFilterKind_Morphology;
    morphology.inputs[0] = PrDrawFilterInput_Source;
    morphology.morphology.radius = PrVec2{1, kPrF32Nan};
    prDrawFilterBuilderAdd(builder, &morphology);
    PrDrawFilterNode offset{};
    offset.kind = PrDrawFilterKind_Offset;
    offset.inputs[0] = PrDrawFilterInput_Source;
    offset.offset = PrVec2{kPrF32Infinity, 0};
    prDrawFilterBuilderAdd(builder, &offset);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    CHECK(nodes[0].kind == PrDrawFilterKind_Blur);
    CHECK(nodes[0].blur.sigma.x == 0.0f);
    CHECK(nodes[0].blur.sigma.y == 2.0f);
    for (uint32_t i = 1; i < 4; ++i) {
        CHECK(nodes[i].kind == PrDrawFilterKind_Flood);
        CHECK(prFloat16ToFloat(nodes[i].flood.a) == 0.0f);
    }
    CHECK(nodes[1].region.right == 10.0f);
    PrRect outset = prDrawFilterOutset(filter);
    CHECK(prF32IsFinite(outset.left));
    CHECK(prF32IsFinite(outset.right));
    prDrawFilterRelease(filter);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("a convolution's default divisor is its kernel's sum, and 1 for a kernel that sums to zero within rounding") {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    const float blur[3] = {0.1f, 0.1f, 0.1f};
    const float edges[9] = {0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f, 0.1f, -0.8f};
    PrDrawFilterNode convolve{};
    convolve.kind = PrDrawFilterKind_Convolution;
    convolve.inputs[0] = PrDrawFilterInput_Source;
    convolve.convolution = PrDrawFilterConvolution{.kernel = blur, .extent = PrUVec2{3, 1}};
    prDrawFilterBuilderAdd(builder, &convolve);
    convolve.convolution = PrDrawFilterConvolution{.kernel = edges, .extent = PrUVec2{3, 3}};
    prDrawFilterBuilderAdd(builder, &convolve);
    convolve.convolution.divisor = 2;
    prDrawFilterBuilderAdd(builder, &convolve);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    CHECK(nodes[0].convolution.divisor == doctest::Approx(0.3f));
    CHECK(nodes[1].convolution.divisor == 1.0f);
    CHECK(nodes[2].convolution.divisor == 2.0f);
    prDrawFilterRelease(filter);
    prDrawFilterBuilderDestroy(builder);
}

TEST_CASE("writing the pixels of a source that is not valid records nothing") {
    PrDrawList* list = prDrawListCreate();
    prDrawListWritePixels(list, PrDrawSource{}, PrIVec2{10, 20});
    CHECK(prRectIsEmpty(prDrawListBounds(list)));
    CHECK(!prDrawListWritesPixels(list));
    prDrawListRelease(list);
}

TEST_CASE("pixels written cover their image wherever the clips are") {
    PrDrawList* list = prDrawListCreate();
    PrTexture* texture = fakeTexture();
    PrDrawSource image = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);
    prDrawListPushTransformAffine2(list, PrAffine2{2, 0, 0, 2, 100, 100});
    prDrawListPushClipRect(list, PrRect{0, 0, 1, 1}, PrDrawEdges_Antialiased);
    prDrawListWritePixels(list, image, PrIVec2{10, 20});
    prDrawListPopClip(list);
    prDrawListPopTransform(list);
    PrRect bounds = prDrawListBounds(list);
    CHECK(bounds.left == 10.0f);
    CHECK(bounds.top == 20.0f);
    CHECK(bounds.right == 14.0f);
    CHECK(bounds.bottom == 24.0f);
    prDrawListRelease(list);
    prTextureRelease(texture);
}

TEST_CASE("a list that would reference itself does not") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = PrColor{1, 0, 0, 1}});
    prDrawListEmbed(list, list, PrDVec2{0, 0});
    CHECK(prDrawListCommandCount(list) == 1);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.color = PrColor{0, 0, 1, 1}});
    CHECK(prDrawListCommandCount(list) == 2);

    // A source of the list freezes the list. Each call below would draw the list into itself, and records nothing.
    PrDrawSource source = prDrawSourceList(list, PrRect{0, 0, 1, 1});
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{0, 0, 1, 1}, PrDrawSampling_Linear);
    prDrawListRect(list, PrRect{0, 0, 1, 1}, {.brush = &brush});
    PrDrawNineSlice slices{};
    prDrawListNineSlice(list, source, &slices, PrRect{0, 0, 1, 1}, PrDrawSampling_Linear, {.color = PrColor{1, 1, 1, 1}});
    PrDrawBorder border{};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{1, PrDrawBorderStyle_Solid, PrColor{1, 1, 1, 1}, &brush, 0};
    border.shape.rect = PrRect{0, 0, 4, 4};
    prDrawListBorder(list, &border, {});
    CHECK(prDrawListCommandCount(list) == 2);
    prDrawListRelease(list);
}

TEST_CASE("color matrices saturate, rotate hues and move luminance to alpha, keeping gray and alpha as they are") {
    const float gray[4] = {0.5f, 0.5f, 0.5f, 0.75f};
    const float red[4] = {1, 0, 0, 1};
    float out[4];
    const PrAffine4 matrices[] = {prDrawColorMatrixSaturate(0.3f), prDrawColorMatrixHueRotate(1)};
    for (const PrAffine4& matrix : matrices) {
        apply(matrix, gray, out);
        for (int channel = 0; channel < 3; ++channel)
            CHECK(out[channel] == doctest::Approx(0.5f));
        CHECK(out[3] == doctest::Approx(0.75f));
    }
    apply(prDrawColorMatrixSaturate(0), red, out);
    CHECK(out[0] == doctest::Approx(0.2126f));
    CHECK(out[1] == doctest::Approx(0.2126f));
    apply(prDrawColorMatrixSaturate(1), red, out);
    CHECK(out[0] == doctest::Approx(1));
    CHECK(out[1] == doctest::Approx(0).epsilon(0.0001));
    apply(prDrawColorMatrixHueRotate(0), red, out);
    CHECK(out[0] == doctest::Approx(1));
    CHECK(out[2] == doctest::Approx(0).epsilon(0.0001));
    apply(prDrawColorMatrixLuminanceToAlpha(), red, out);
    CHECK(out[0] == 0);
    CHECK(out[3] == doctest::Approx(0.2126f));
}

TEST_CASE("a mask of a list keeps only the part of its area that can show, and any other mask stays as it is") {
    PrDrawList* list = prDrawListCreate();
    prDrawListRect(list, PrRect{0, 0, 50, 50}, {.color = PrColor{1, 1, 1, 1}});
    auto same = [](PrRect a, PrRect b) {
        return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
    };
    auto sameMask = [](const PrDrawMask& a, const PrDrawMask& b) {
        return prMemEquals(&a.brush, &b.brush, sizeof a.brush) && a.mode == b.mode && a.space == b.space && a.invert == b.invert;
    };
    const PrAffine2 identity = prAffine2Identity();
    // An area of 10000 by 10000, of which the pixels from (-20, 10) to (100, 60) show, read with a pixel around them.
    PrDrawMask huge = prDrawMaskFromList(list, PrRect{0, 0, 10000, 10000}, PrDrawMaskMode_Luminance,
        PrColorSpace_SrgbLinear);
    huge.invert = true;
    PrDrawMask kept = prDrawMaskWithin(&huge, identity, PrIRect{-20, 10, 100, 60});
    CHECK(same(kept.brush.image.tiles.tile, PrRect{0, 9, 101, 61}));
    CHECK(same(kept.brush.image.source.rect, PrRect{0, 9, 101, 61}));
    CHECK(kept.brush.image.source.list == list);
    CHECK(kept.mode == PrDrawMaskMode_Luminance);
    CHECK(kept.space == PrColorSpace_SrgbLinear);
    CHECK(kept.invert);
    // The kept part's edges lie whole pixels from the area's corner, which lies a fraction of a pixel off the grid.
    PrDrawMask moved = prDrawMaskWithin(&huge, prAffine2Translate(PrVec2{0.5f, 0.25f}), PrIRect{10, 10, 20, 20});
    CHECK(same(moved.brush.image.tiles.tile, PrRect{8, 8, 21, 21}));
    // An area that lies within what is read keeps its tile and rect.
    PrDrawMask small = prDrawMaskFromList(list, PrRect{0, 0, 50, 50}, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
    PrDrawMask whole = prDrawMaskWithin(&small, identity, PrIRect{0, 0, 50, 50});
    CHECK(sameMask(whole, small));
    // An area outside what shows keeps none of it, so the mask is zero.
    PrDrawMask none = prDrawMaskWithin(&huge, identity, PrIRect{-200, -200, -100, -100});
    CHECK(prRectIsEmpty(none.brush.image.tiles.tile));
    CHECK(prRectIsEmpty(none.brush.image.source.rect));
    // The brush's transform maps the tile into the group's space, and a source rect that differs from the tile is cut
    // at the same fractions.
    PrDrawMask scaled = huge;
    scaled.brush.transform = prAffine2Scale(PrVec2{2, 2});
    scaled.brush.image.source.rect = PrRect{0, 0, 5000, 5000};
    PrDrawMask cut = prDrawMaskWithin(&scaled, identity, PrIRect{20, 40, 220, 140});
    CHECK(same(cut.brush.image.tiles.tile, PrRect{9.5f, 19.5f, 110.5f, 70.5f}));
    CHECK(same(cut.brush.image.source.rect, PrRect{4.75f, 9.75f, 55.25f, 35.25f}));
    // Along an axis that extends by Pad, the tile is cut only if what is read lies within it.
    PrDrawMask padded = huge;
    padded.brush.image.tiles.x = PrDrawExtend_Pad;
    PrDrawMask edge = prDrawMaskWithin(&padded, identity, PrIRect{-5, 0, 10, 10});
    CHECK(same(edge.brush.image.tiles.tile, PrRect{0, 0, 10000, 11}));
    CHECK(edge.brush.image.tiles.x == PrDrawExtend_Pad);
    PrDrawMask inside = prDrawMaskWithin(&padded, identity, PrIRect{20, 20, 30, 30});
    CHECK(same(inside.brush.image.tiles.tile, PrRect{19, 19, 31, 31}));
    // Along an axis whose tiles repeat, the part of the copy that holds what is read draws once, unless the copy is
    // mirrored or what is read crosses copies.
    PrDrawMask repeated = huge;
    repeated.brush.image.tiles.tile = PrRect{0, 0, 100, 100};
    repeated.brush.image.source.rect = PrRect{0, 0, 100, 100};
    repeated.brush.image.tiles.x = PrDrawExtend_Repeat;
    repeated.brush.image.tiles.y = PrDrawExtend_Reflect;
    PrDrawMask copy = prDrawMaskWithin(&repeated, identity, PrIRect{310, 220, 320, 230});
    CHECK(same(copy.brush.image.tiles.tile, PrRect{309, 219, 321, 231}));
    CHECK(same(copy.brush.image.source.rect, PrRect{9, 19, 21, 31}));
    CHECK(copy.brush.image.tiles.x == PrDrawExtend_None);
    CHECK(copy.brush.image.tiles.y == PrDrawExtend_None);
    PrDrawMask mirrored = prDrawMaskWithin(&repeated, identity, PrIRect{310, 120, 320, 130});
    CHECK(mirrored.brush.image.tiles.x == PrDrawExtend_None);
    CHECK(mirrored.brush.image.tiles.y == PrDrawExtend_Reflect);
    PrDrawMask across = prDrawMaskWithin(&repeated, identity, PrIRect{390, 220, 410, 230});
    CHECK(across.brush.image.tiles.x == PrDrawExtend_Repeat);
    // A mask that is not of a list stays as it is.
    PrDrawColorStop stops[] = {{.offset = 0, .color = PrColor{1, 1, 1, 1}}, {.offset = 1, .color = PrColor{1, 1, 1, 0}}};
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10000, 0}, stops, 2);
    PrDrawMask ramp = prDrawMaskDefault(&gradient);
    CHECK(sameMask(prDrawMaskWithin(&ramp, identity, PrIRect{0, 0, 10, 10}), ramp));
    prDrawListRelease(list);
}

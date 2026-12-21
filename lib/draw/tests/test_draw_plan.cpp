#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/draw_plan.h"
#include "pr/draw_renderer.h"
#include "pr/float16.h"
#include "pr/path.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "draw/tests/draw_test_executor.h"
#include "draw/tests/draw_test_pictures.h"
#include "draw/tests/draw_test_textures.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

constexpr PrColor kRed{1, 0, 0, 1};
constexpr PrColor kBlue{0, 0, 1, 1};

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

PrDrawPaint fill(PrColor color) {
    return PrDrawPaint{.color = color};
}

void rect(PrDrawRecorder* recorder, PrRect r, PrDrawPaint paint) {
    PrDrawGeometry geometry = prDrawGeometryRect(r);
    prDrawShape(recorder, geometry, paint);
}

void cornerRect(PrDrawRecorder* recorder, PrRect r, float radius, PrDrawPaint paint) {
    PrCorner round = prCornerRound(PrVec2{radius, radius});
    PrDrawGeometry geometry = prDrawGeometryCornerRect(PrCornerRect{r, {round, round, round, round}});
    prDrawShape(recorder, geometry, paint);
}

void pushClipRect(PrDrawRecorder* recorder, PrRect r) {
    PrDrawClip clip{.geometry = prDrawGeometryRect(r)};
    prDrawPushClip(recorder, clip);
}

void pushOpacity(PrDrawRecorder* recorder, float opacity) {
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = opacity;
    prDrawPushLayer(recorder, &layer);
}

PrDrawStroke strokeOf(float width) {
    PrDrawStroke s = prDrawStrokeDefault();
    s.shape.width = width;
    return s;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a rectangle on whole pixels is one solid instance into the target") {
    Pictures p;
    rect(p.recorder, PrRect{2, 3, 10, 12}, fill(kRed));
    TestRenderer r;
    CHECK(r.dump(p.finish(), PrUVec2{16, 16}) == "plan 16 16\n"
        "surface 0 target target [ 0 0 16 16 ] drawn passes 0 0\n"
        "pass 0 draw surface 0 render\n"
        "    run blend solid\n"
        "      quad [ 2 3 10 12 ] color 1 0 0 1\n");
}

TEST_CASE("shapes lower to the coverage kinds that evaluate them") {
    Pictures p;
    rect(p.recorder, PrRect{1.5f, 1, 6, 4}, fill(kRed));
    cornerRect(p.recorder, PrRect{10, 10, 30, 20}, 4, fill(kBlue));
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{40, 40}, PrVec2{8, 4});
    prDrawShape(p.recorder, ellipse, fill(kBlue));
    PrDrawStroke stroke = strokeOf(2);
    PrDrawPaint stroked{.color = kRed, .stroke = &stroke};
    rect(p.recorder, PrRect{4, 30, 24, 50}, stroked);
    PrDrawGeometry line{.kind = PrDrawGeometryKind_Line};
    line.line.start = PrVec2{50, 2};
    line.line.end = PrVec2{60, 2};
    prDrawShape(p.recorder, line, stroked);
    TestRenderer r;
    // A rectangle off whole pixels is its whole pixels and a column of the part of a pixel that it covers, in the
    // color; the stroke of a rectangle on whole pixels is the four rectangles of its ring. The solids, apart from the
    // rounded shapes, move past them into one run.
    CHECK(r.dump(p.finish()) == "plan 64 64\n"
        "surface 0 target target [ 0 0 64 64 ] drawn passes 0 0\n"
        "pass 0 draw surface 0 render\n"
        "    run blend solid\n"
        "      quad [ 1 1 2 4 ] color 0.5 0 0 0.5\n"
        "      quad [ 2 1 6 4 ] color 1 0 0 1\n"
        "      quad [ 3 29 25 31 ] color 1 0 0 1\n"
        "      quad [ 3 49 25 51 ] color 1 0 0 1\n"
        "      quad [ 3 31 5 49 ] color 1 0 0 1\n"
        "      quad [ 23 31 25 49 ] color 1 0 0 1\n"
        "      quad [ 50 1 60 3 ] color 1 0 0 1\n"
        "    run blend generic\n"
        "      quad [ 9 9 31 21 ] color 0 0 1 1 rounded\n"
        "      quad [ 31 35 49 45 ] color 0 0 1 1 rounded\n");
}

TEST_CASE("the Paths reference draws every shape as a path") {
    Pictures p;
    cornerRect(p.recorder, PrRect{10, 10, 30, 20}, 4, fill(kBlue));
    TestRenderer r;
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Paths);
    String dumped = r.dump(p.finish());
    CHECK(prStringContains(dumped, " cell\n"));
    CHECK(!prStringContains(dumped, "rounded"));
}

TEST_CASE("draws outside the clips are culled, and clips narrow or shape what draws") {
    Pictures p;
    pushClipRect(p.recorder, PrRect{0, 0, 20.5f, 20});
    rect(p.recorder, PrRect{2, 2, 30, 10}, fill(kRed));
    rect(p.recorder, PrRect{2, 12, 10, 18}, fill(kRed));
    rect(p.recorder, PrRect{40, 40, 50, 50}, fill(kRed));
    PrCorner round = prCornerRound(PrVec2{3, 3});
    PrDrawClip shaped{.geometry = prDrawGeometryCornerRect(PrCornerRect{{4, 4, 16, 16}, {round, round, round, round}})};
    prDrawPushClip(p.recorder, shaped);
    rect(p.recorder, PrRect{0, 0, 20, 20}, fill(kBlue));
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    TestRenderer r;
    const PrDrawPlan& plan = r.prepare(p.finish());
    // The clip's edge through a column of pixels covers half of each; the shaped clip is a rounded cover.
    CHECK(planDump(plan) == "plan 64 64\n"
        "surface 0 target target [ 0 0 64 64 ] drawn passes 0 0\n"
        "pass 0 draw surface 0 render\n"
        "    run blend solid\n"
        "      quad [ 2 2 20 10 ] color 1 0 0 1\n"
        "      quad [ 20 2 21 10 ] color 0.5 0 0 0.5\n"
        "      quad [ 2 12 10 18 ] color 1 0 0 1\n"
        "    run blend generic\n"
        "      quad [ 4 4 16 16 ] color 0 0 1 1 rounded\n");
    CHECK(prDrawFrameStats(r.frame).plan.culled == 1);
}

TEST_CASE("a clip that no record evaluates draws into a mask surface") {
    Pictures p;
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{4, 4});
    prPathLineTo(path, PrVec2{20, 4});
    prPathLineTo(path, PrVec2{4, 20});
    prPathClose(path);
    PrDrawClip clip{.geometry = prDrawGeometryPath(path, PrPathFillRule_NonZero)};
    prDrawPushClip(p.recorder, clip);
    rect(p.recorder, PrRect{0, 0, 32, 32}, fill(kRed));
    prDrawPop(p.recorder);
    prPathDestroy(path);
    TestRenderer r;
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Paths);
    CHECK(r.dump(p.finish()) == "plan 64 64\n"
        "surface 0 target target [ 0 0 64 64 ] drawn passes 1 1\n"
        "surface 1 transient coverage8 clip-mask [ 4 4 20 20 ] drawn passes 0 1\n"
        "view 0 surface 1 over color 0 0 0 0\n"
        "pass 0 draw surface 1 clear\n"
        "    run blend glyph\n"
        "      quad [ 4 4 20 20 ] color 1 1 1 1 cell\n"
        "pass 1 draw surface 0 render reads 1 slots view 0\n"
        "    run blend generic\n"
        "      quad [ 4 4 20 20 ] color 1 0 0 1 view 1\n");
}

TEST_CASE("a translucent layer of one fill fades it, and of more draws into a surface") {
    Pictures p;
    pushOpacity(p.recorder, 0.5f);
    rect(p.recorder, PrRect{0, 0, 8, 8}, fill(kRed));
    prDrawPop(p.recorder);
    pushOpacity(p.recorder, 0.5f);
    rect(p.recorder, PrRect{10, 10, 20, 20}, fill(kRed));
    rect(p.recorder, PrRect{15, 15, 25, 25}, fill(kBlue));
    prDrawPop(p.recorder);
    TestRenderer r;
    CHECK(r.dump(p.finish()) == "plan 64 64\n"
        "surface 0 target target [ 0 0 64 64 ] drawn passes 1 1\n"
        "surface 1 kept target opacity [ 10 10 25 25 ] drawn keyed passes 0 1\n"
        "view 0 surface 1 over color 0 0 0 0\n"
        "pass 0 draw surface 1 clear\n"
        "    run blend solid\n"
        "      quad [ 10 10 20 20 ] color 1 0 0 1\n"
        "      quad [ 15 15 25 25 ] color 0 0 1 1\n"
        "pass 1 draw surface 0 render reads 1 slots view 0\n"
        "    run blend solid\n"
        "      quad [ 0 0 8 8 ] color 0.5019531 0 0 0.5019531\n"
        "    run blend image\n"
        "      quad [ 10 10 25 25 ] color 0.5 0.5 0.5 0.5 view slot 1\n");
}

TEST_CASE("a layer's surface and its composite shrink from its bounds to what its contents drew, kept or not") {
    Pictures p;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    layer.bounds = PrRect{0, 0, 64, 64};
    prDrawPushLayer(p.recorder, &layer);
    rect(p.recorder, PrRect{10, 10, 20, 20}, fill(kRed));
    rect(p.recorder, PrRect{15, 15, 25, 25}, fill(kBlue));
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    TestRenderer r;
    String kept = r.dump(picture);
    CHECK(prStringContains(kept, "surface 1 kept target opacity [ 10 10 25 25 ]"));
    CHECK(prStringContains(kept, "quad [ 10 10 25 25 ] color 0.5 0.5 0.5 0.5 view slot 1"));
    TestRenderer transient;
    prDrawRendererSetReference(transient.renderer, PrDrawPlanReferenceFlag_Redraw);
    String dumped = transient.dump(picture);
    CHECK(prStringContains(dumped, "surface 1 transient target opacity [ 10 10 25 25 ]"));
    CHECK(prStringContains(dumped, "quad [ 10 10 25 25 ] color 0.5 0.5 0.5 0.5 view slot 1"));
}

TEST_CASE("a layer paint reads a view of a surface alone: a backdrop's stack draws as its parts or flattened") {
    // Backdrops under contents, composited whole, at half opacity, under a mask and inside a clip.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* pictures[2] = {draw_test::recordBackdrops(recorder), draw_test::recordEffects(recorder)};
    for (const PrDrawPicture* picture : pictures) {
        TestRenderer r;
        const PrDrawPlan& plan = r.prepare(picture, PrUVec2{192, 160});
        uint32_t layers = 0;
        for (const TestInstance& instance : instancesOf(plan)) {
            if (instance.view == 0)
                continue;
            const PrDrawPlanView& view = plan.views[instance.view - 1];
            CHECK(view.surface != 0);
            CHECK(view.under == 0);
            CHECK(prFloat16ToFloat(view.color.a) == 0);
            ++layers;
        }
        CHECK(layers > 0);
        prDrawPictureRelease(picture);
    }
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("the Layers reference gives every layer a surface") {
    Pictures p;
    pushOpacity(p.recorder, 0.5f);
    rect(p.recorder, PrRect{0, 0, 8, 8}, fill(kRed));
    prDrawPop(p.recorder);
    TestRenderer r;
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Layers);
    const PrDrawPlan& plan = r.prepare(p.finish());
    CHECK(plan.surfaceCount == 2);
    CHECK(plan.passCount == 2);
}

TEST_CASE("a draw that reads the destination reads a snapshot on an executor that cannot read it") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 32, 32}, fill(kBlue));
    PrDrawPaint multiply = fill(kRed);
    multiply.blendMode = PrDrawBlendMode_Multiply;
    rect(p.recorder, PrRect{4, 4, 12, 12}, multiply);
    rect(p.recorder, PrRect{20, 20, 28, 28}, multiply);
    rect(p.recorder, PrRect{8, 8, 24, 24}, multiply);
    TestRenderer reads;
    const PrDrawPlan& direct = reads.prepare(p.finish());
    CHECK(direct.surfaceCount == 1);
    TestRenderer copies(0);
    CHECK(copies.dump(p.finished[0], PrUVec2{32, 32}) == "plan 32 32\n"
        "surface 0 target target [ 0 0 32 32 ] drawn passes 5 5\n"
        "surface 1 transient target root [ 0 0 32 32 ] drawn passes 0 5\n"
        "surface 2 transient target snapshot [ 4 4 28 28 ] drawn passes 1 2\n"
        "surface 3 transient target snapshot [ 8 8 24 24 ] drawn passes 3 4\n"
        "view 0 surface 2 over color 0 0 0 0\n"
        "view 1 surface 3 over color 0 0 0 0\n"
        "view 2 surface 1 over color 0 0 0 0\n"
        "pass 0 draw surface 1 clear\n"
        "    run blend solid\n"
        "      quad [ 0 0 32 32 ] color 0 0 1 1\n"
        "pass 1 copy surface 2 from 1 [ 4 4 28 28 ] reads 1\n"
        "pass 2 draw surface 1 snapshot view 0 reads 2\n"
        "    run read read\n"
        "      quad [ 4 4 12 12 ] color 1 0 0 1\n"
        "      quad [ 20 20 28 28 ] color 1 0 0 1\n"
        "pass 3 copy surface 3 from 1 [ 8 8 24 24 ] reads 1\n"
        "pass 4 draw surface 1 snapshot view 1 reads 3\n"
        "    run read read\n"
        "      quad [ 8 8 24 24 ] color 1 0 0 1\n"
        "pass 5 draw surface 0 render reads 1 slots view 2\n"
        "    run blend image\n"
        "      quad [ 0 0 32 32 ] color 1 1 1 1 view slot 1\n");
}

TEST_CASE("a layer composited by reading a snapshot reads the layer's view that it named before the split") {
    // Layers that blend, each overlapping the one before, so that each composite reads a snapshot of its own, taken by
    // a split after the composite names the view of its layer.
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 64, 64}, fill(kBlue));
    for (uint32_t i = 0; i < 3; ++i) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.blendMode = PrDrawBlendMode_Multiply;
        prDrawPushLayer(p.recorder, &layer);
        float at = 4 + 12 * float(i);
        rect(p.recorder, PrRect{at, at, at + 16, at + 16}, fill(kRed));
        rect(p.recorder, PrRect{at + 4, at + 4, at + 24, at + 24}, fill(kBlue));
        prDrawPop(p.recorder);
    }
    TestRenderer copies(0);
    const PrDrawPlan& plan = copies.prepare(p.finish());
    uint32_t reads = 0;
    for (const TestInstance& instance : instancesOf(plan)) {
        if (instance.run.mode != PrDrawStreamMode_Read)
            continue;
        ++reads;
        CHECK(plan.passes[instance.pass].snapshot != 0);
        REQUIRE(instance.view != 0);
        const PrDrawPlanView& view = plan.views[instance.view - 1];
        REQUIRE(view.surface != 0);
        // The layer's surface lies where its composite draws.
        const PrIRect drawn{instance.quad.lo.x, instance.quad.lo.y, instance.quad.hi.x, instance.quad.hi.y};
        CHECK(prIRectContains(plan.surfaces[view.surface - 1].box, drawn));
    }
    CHECK(reads == 3);
}

TEST_CASE("each draw that reads where the one before it drew reads a snapshot of its own") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 64, 64}, fill(kBlue));
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = kBlue}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 0}, stops, 2);
    PrDrawPaint multiply{.color = PR_COLOR16(1, 1, 1, 1), .brush = &brush, .blendMode = PrDrawBlendMode_Multiply};
    constexpr uint32_t kShapes = 40;
    for (uint32_t i = 0; i < kShapes; ++i) {
        float at = float(i);
        cornerRect(p.recorder, PrRect{at, at, at + 20.5f, at + 20.5f}, 5, multiply);
    }
    TestRenderer copies(0);
    const PrDrawPlan& plan = copies.prepare(p.finish());
    uint32_t snapshots = 0;
    for (uint32_t i = 0; i < plan.passCount; ++i)
        snapshots += plan.passes[i].kind == PrDrawPassKind_Copy ? 1 : 0;
    CHECK(snapshots == kShapes);
    // Each pass that reads a snapshot draws one shape.
    Array<uint32_t> reads(plan.passCount, 0u);
    for (const TestInstance& instance : instancesOf(plan)) {
        if (instance.run.mode == PrDrawStreamMode_Read)
            ++reads[instance.pass];
    }
    for (uint32_t i = 0; i < plan.passCount; ++i)
        CHECK(reads[i] == (plan.passes[i].snapshot != 0 ? 1u : 0u));
}

TEST_CASE("an embedded picture draws in the runs of the picture that embeds it") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 4, 4}, fill(kRed));
    const PrDrawPicture* inner = p.finish();
    rect(p.recorder, PrRect{10, 10, 14, 14}, fill(kBlue));
    prDrawEmbed(p.recorder, inner, PrDVec2{20, 20});
    rect(p.recorder, PrRect{30, 30, 34, 34}, fill(kBlue));
    TestRenderer r;
    CHECK(r.dump(p.finish()) == "plan 64 64\n"
        "surface 0 target target [ 0 0 64 64 ] drawn passes 0 0\n"
        "pass 0 draw surface 0 render\n"
        "    run blend solid\n"
        "      quad [ 10 10 14 14 ] color 0 0 1 1\n"
        "      quad [ 20 20 24 24 ] color 1 0 0 1\n"
        "      quad [ 30 30 34 34 ] color 0 0 1 1\n");
}

TEST_CASE("a large embedded picture draws in the runs of the picture that embeds it") {
    Pictures p;
    for (uint32_t i = 0; i < 64; ++i)
        rect(p.recorder, PrRect{float(i % 8), float(i / 8), float(i % 8) + 1, float(i / 8) + 1}, fill(kRed));
    const PrDrawPicture* inner = p.finish();
    REQUIRE(prDrawPictureBytes(inner) > 2048);
    rect(p.recorder, PrRect{10, 10, 14, 14}, fill(kBlue));
    prDrawEmbed(p.recorder, inner, PrDVec2{20, 20});
    rect(p.recorder, PrRect{30, 30, 34, 34}, fill(kBlue));
    TestRenderer r;
    Array<TestInstance> instances = instancesOf(r.prepare(p.finish()));
    REQUIRE(instances.count() == 66);
    for (const TestInstance& instance : instances)
        CHECK((instance.pass == instances[0].pass && instance.runIndex == instances[0].runIndex));
}

TEST_CASE("a picture that writes pixels is planned once and writes them past the clips") {
    Pictures p;
    PrTexture* texture = hostTexture(7, PrUVec2{4, 4});
    PrDrawSource image = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0);
    PrDrawTransform scale{.affine = PrDAffine2{2, 0, 0, 2, 3, 3}};
    prDrawPushTransform(p.recorder, scale);
    pushClipRect(p.recorder, PrRect{0, 0, 4, 4});
    rect(p.recorder, PrRect{0, 0, 8, 8}, fill(kBlue));
    prDrawPixels(p.recorder, image, PrIVec2{30, 40});
    prDrawPop(p.recorder);
    prDrawPop(p.recorder);
    const PrDrawPicture* picture = p.finish();
    prTextureRelease(texture);
    TestRenderer r;
    String first = planDump(r.prepare(picture));
    PrDrawFrame* other = prDrawFrameCreate(r.renderer);
    String second = planDump(r.prepare(PrDrawPlay{.picture = picture}, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, other));
    CHECK(second == first);
    CHECK(prStringContains(first, "[ 30 40 34 44 ]"));
    prDrawFrameDestroy(other);
}

TEST_CASE("a gradient paints through its ramp") {
    Pictures p;
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = kBlue}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{16, 0}, stops, 2);
    rect(p.recorder, PrRect{0, 0, 16, 16}, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1), .brush = &brush});
    rect(p.recorder, PrRect{16, 0, 32, 16}, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1), .brush = &brush});
    TestRenderer r;
    const PrDrawPlan& plan = r.prepare(p.finish());
    Array<TestInstance> instances = instancesOf(plan);
    REQUIRE(instances.count() == 2);
    for (const TestInstance& instance : instances)
        CHECK(instance.quad.paint == PrDrawStreamPaintForm_Ramp);
    // The two instances share one ramp.
    CHECK(rampCountOf(plan) == 1);
}

TEST_CASE("borders draw as rectangles, rings, rings under wedges or pieces") {
    Pictures p;
    PrDrawBorder border{.shape = {{4, 4, 28, 28}, {}}};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 2, .style = PrDrawBorderStyle_Solid, .color = kRed};
    prDrawBorder(p.recorder, &border, PrDrawPaint{});
    PrCorner round = prCornerRound(PrVec2{6, 6});
    PrDrawBorder rounded = border;
    rounded.shape = PrCornerRect{{34, 4, 60, 28}, {round, round, round, round}};
    prDrawBorder(p.recorder, &rounded, PrDrawPaint{});
    PrDrawBorder dashed = border;
    dashed.shape.rect = PrRect{4, 34, 28, 60};
    dashed.sides[0].style = PrDrawBorderStyle_Dashed;
    prDrawBorder(p.recorder, &dashed, PrDrawPaint{});
    TestRenderer r;
    const PrDrawPlan& plan = r.prepare(p.finish());
    String dumped = planDump(plan);
    // The square border is four rectangles on whole pixels; the round one a ring; the dashed one paths' cells.
    CHECK(prStringContains(dumped, "quad [ 4 4 28 6 ] color 1 0 0 1\n"));
    CHECK(prStringContains(dumped, " ring\n"));
    CHECK(prStringContains(dumped, " cell\n"));
    // A round border whose sides differ is a ring under each side's wedge.
    Pictures q;
    PrDrawBorder sides = rounded;
    sides.sides[PrRectSide_Top].color = kBlue;
    prDrawBorder(q.recorder, &sides, PrDrawPaint{});
    TestRenderer s;
    String wedged = planDump(s.prepare(q.finish()));
    CHECK(prStringContains(wedged, " ring wedge\n"));
}

TEST_CASE("a shadow is one instance of a Shadow cover") {
    Pictures p;
    PrDrawShadow shadow{.shape = {{10, 10, 30, 30}, {}}, .offset = {2, 2}, .sigma = 3};
    prDrawShadow(p.recorder, &shadow, fill(PrColor{0, 0, 0, 0.5f}));
    TestRenderer r;
    Array<TestInstance> instances = instancesOf(r.prepare(p.finish()));
    REQUIRE(instances.count() == 1);
    CHECK((instances[0].quad.covers[0].kind & kPrDrawStreamCoverKind) == PrDrawStreamCover_Shadow);
}

TEST_CASE("a large shape divides into slabs that cover only its edges, Solid within and nothing past them") {
    // A turned ellipse, and a ring between two circles.
    Pictures p;
    prDrawPushTransform(p.recorder, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{160, 160}))),
    });
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{150, 100});
    prDrawShape(p.recorder, ellipse, fill(kRed));
    prDrawPop(p.recorder);
    PrDrawGeometry circle = prDrawGeometryEllipse(PrVec2{480, 160}, PrVec2{140, 140});
    PrDrawStroke stroke = strokeOf(8);
    prDrawShape(p.recorder, circle, PrDrawPaint{.color = kBlue, .stroke = &stroke});
    TestRenderer r;
    const PrDrawPlan& plan = r.prepare(p.finish(), PrUVec2{640, 320});
    uint64_t covered[2] = {};
    uint64_t solid[2] = {};
    for (const TestInstance& instance : instancesOf(plan)) {
        const uint32_t shape = instance.quad.lo.x < 320 ? 0 : 1;
        const uint64_t area = prIRectArea(PrIRect{
            instance.quad.lo.x, instance.quad.lo.y, instance.quad.hi.x,
            instance.quad.hi.y,
        });
        if (instance.run.program == PrDrawStreamProgram_Solid)
            solid[shape] += area;
        else
            covered[shape] += area;
    }
    // The ellipse covers about 47000 pixels, and its box about 88000. The ring covers about 7000, too few whole to draw
    // Solid, and its box about 80000.
    CHECK(solid[0] > 40000);
    CHECK(covered[0] < 12000);
    CHECK(solid[1] == 0);
    CHECK(covered[1] < 20000);
}

TEST_CASE("a filter's chain of per-pixel steps computes in one pass, unless the Filters reference steps each node") {
    // A color matrix of the source composited over a flood, then blurred and composited over the source.
    PrDrawFilterNode nodes[5] = {
        draw_test::nodeOf(PrDrawFilterKind_ColorMatrix), draw_test::nodeOf(PrDrawFilterKind_Flood),
        draw_test::nodeOf(PrDrawFilterKind_Composite, 0), draw_test::blurOf(2, 2),
        draw_test::nodeOf(PrDrawFilterKind_Composite, 3),
    };
    nodes[0].matrix = prDrawColorMatrixSaturate(0.5f);
    nodes[1].flood = prColor16FromColor(PrColor{0, 0, 1, 0.5f});
    nodes[2].inputs[1] = 1;
    nodes[2].composite = PrDrawComposite_SourceOver;
    nodes[4].composite = PrDrawComposite_SourceOver;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.filter = draw_test::filterOf(nodes, 5);
    Pictures p;
    prDrawPushLayer(p.recorder, &layer);
    rect(p.recorder, PrRect{16, 16, 48, 48}, fill(kRed));
    prDrawPop(p.recorder);
    prDrawFilterRelease(layer.filter);
    const PrDrawPicture* picture = p.finish();
    TestRenderer r;
    // A pass is a chain, in which each step reads at most the result of the one before it: the composite reads the
    // color matrix's in its pass, and the flood's from a pass of its own.
    String fused = r.dump(picture);
    CHECK(prStringContains(fused, "color-matrix composite ["));
    CHECK(prStringContains(fused, " flood ["));
    CHECK(prStringContains(fused, "blur-y"));
    TestRenderer reference;
    prDrawRendererSetReference(reference.renderer, PrDrawPlanReferenceFlag_Filters);
    String stepped = reference.dump(picture);
    CHECK(!prStringContains(stepped, "color-matrix flood"));
    CHECK(!prStringContains(stepped, "color-matrix composite"));
    CHECK(prStringContains(stepped, " flood ["));
}

TEST_CASE("a blur's edge mode pads its input or its first halving, and a blur without one reads its input as it is") {
    auto planned = [](PrImageEdgeMode edge, float sigma) {
        PrDrawFilterNode blur = draw_test::blurOf(sigma);
        blur.blur.edge = edge;
        PrDrawLayer layer = prDrawLayerDefault();
        layer.filter = draw_test::filterOf(&blur, 1);
        Pictures p;
        prDrawPushLayer(p.recorder, &layer);
        rect(p.recorder, PrRect{16, 16, 48, 48}, fill(kRed));
        prDrawPop(p.recorder);
        prDrawFilterRelease(layer.filter);
        TestRenderer r;
        return r.dump(p.finish());
    };
    // A narrow blur pads its input; a wide one's first halving reads its input by the edge mode, at no pass of its own.
    CHECK(!prStringContains(planned(PrImageEdgeMode_None, 2), " pad ["));
    String narrow = planned(PrImageEdgeMode_Duplicate, 2);
    CHECK(prStringContains(narrow, " pad ["));
    CHECK(prStringContains(narrow, "blur-y"));
    String wide = planned(PrImageEdgeMode_Duplicate, 12);
    CHECK(!prStringContains(wide, " pad ["));
    CHECK(prStringContains(wide, " reduce ["));
    CHECK(prStringContains(wide, "blur-y"));
}

TEST_CASE("an 8-bit target rounds solid colors without clamping them, and a half-float target keeps them") {
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 4, 4}, fill(PrColor{1.5f, 0.3f, 0, 1}));
    const PrDrawPicture* picture = p.finish();
    TestRenderer r;
    PrDrawPlay play{.picture = picture};
    PrColor narrow = prColorFromColor16(instancesOf(r.prepare(play))[0].quad.color);
    // The surface clips what lies outside [0, 1] as it stores it; the plan keeps it.
    CHECK(narrow.r == doctest::Approx(383.0f / 255).epsilon(1e-3));
    CHECK(narrow.g == doctest::Approx(77.0f / 255).epsilon(1e-3));
    PrColor wide = prColorFromColor16(instancesOf(r.prepare(play, PrUVec2{8, 8}, PrPixelFormat_RgbaF16))[0].quad.color);
    CHECK(wide.r == 1.5f);
}

TEST_CASE("an 8-bit target rounds a translucent color as a color of 8 bits premultiplies") {
    // #ffa500 at half alpha: 165 by an alpha of 128, over 255, is 82.8, where the half-float color times one half is a
    // hair below 82.5.
    Pictures p;
    rect(p.recorder, PrRect{0, 0, 4, 4}, fill(PrColor{1, 165.0f / 255, 0, 0.5f}));
    TestRenderer r;
    PrColor c = prColorFromColor16(instancesOf(r.prepare(p.finish()))[0].quad.color);
    CHECK(c.a == doctest::Approx(128.0f / 255).epsilon(1e-3));
    CHECK(c.g == doctest::Approx(83.0f / 255).epsilon(1e-3));
    CHECK(c.r == doctest::Approx(128.0f / 255).epsilon(1e-3));
}

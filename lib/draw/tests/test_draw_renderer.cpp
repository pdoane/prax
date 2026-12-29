#include "pr/draw.h"
#include "pr/draw_list.h"
#include "pr/draw_plan.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "draw/src/draw_renderer.h"
#include "draw/tests/draw_test_executor.h"
#include "draw/tests/draw_test_lists.h"
#include "draw/tests/draw_test_textures.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

// The lists of one test, released at its end.
struct Fixture {
    PrDrawList* list = nullptr;
    Array<const PrDrawList*> lists;

    ~Fixture() {
        for (const PrDrawList* frozen : lists)
            prDrawListRelease(frozen);
    }

    const PrDrawList* finish() {
        const PrDrawList* frozen = prDrawListFreeze(list);
        lists.push(frozen);
        return frozen;
    }

    // Returns a list of enough shapes in `rect` that a plan keeps it apart from what embeds it.
    const PrDrawList* large(PrRect rect, PrColor color = PrColor{1, 0, 0, 1}) {
        list = prDrawListCreate();
        for (uint32_t i = 0; i < 64; ++i)
            prDrawShape(list, prDrawGeometryRect(rect), PrDrawPaint{.color = color});
        return finish();
    }

    // Returns a list that embeds each of the lists given.
    const PrDrawList* embeds(const PrDrawList* a, const PrDrawList* PR_NULLABLE b = nullptr,
            const PrDrawList* PR_NULLABLE c = nullptr) {
        list = prDrawListCreate();
        const PrDrawList* PR_NULLABLE embedded[3] = {a, b, c};
        for (const PrDrawList* frozen : embedded) {
            if (frozen != nullptr)
                prDrawEmbed(list, frozen, PrDVec2{0, 0});
        }
        return finish();
    }

    // Returns a list that fills `rect` with `color`.
    const PrDrawList* fill(PrRect rect, PrColor color = PrColor{1, 0, 0, 1}) {
        list = prDrawListCreate();
        PrDrawGeometry geometry = prDrawGeometryRect(rect);
        prDrawShape(list, geometry, PrDrawPaint{.color = color});
        const PrDrawList* frozen = prDrawListFreeze(list);
        lists.push(frozen);
        return frozen;
    }

    // Returns a list that fills `rect` with an image brush of `source`, a list.
    const PrDrawList* fillWith(const PrDrawList* source, PrRect rect) {
        list = prDrawListCreate();
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(source, PrRect{0, 0, 8, 8}), rect, PrDrawSampling_Linear);
        PrDrawGeometry geometry = prDrawGeometryRect(rect);
        prDrawShape(list, geometry, PrDrawPaint{.color = PrColor{1, 1, 1, 1}, .brush = &brush});
        const PrDrawList* frozen = prDrawListFreeze(list);
        lists.push(frozen);
        return frozen;
    }
};

// An executor that translates plays, and counts what the renderer hands it.
struct TranslatingExecutor : PrDrawExecutor {
    uint32_t translated = 0;
    uint32_t renders = 0;
    bool planned = false;           // whether a render received a plan
};

struct TranslatingFrame : PrDrawExecutorFrame {
    TranslatingExecutor* executor;
};

// Creates the executor on `device`.
TranslatingExecutor* translatingExecutor(PrGpuDevice* device) {
    TranslatingExecutor* e = create<TranslatingExecutor>();
    e->destroyFn = [](PrDrawExecutor* executor) { destroy(static_cast<TranslatingExecutor*>(executor)); };
    e->name = "translating";
    e->device = device;
    e->frameCreateFn = [](PrDrawExecutor* executor) -> PrDrawExecutorFrame* {
        TranslatingFrame* f = create<TranslatingFrame>();
        f->executor = static_cast<TranslatingExecutor*>(executor);
        f->destroyFn = [](PrDrawExecutorFrame* frame) { destroy(static_cast<TranslatingFrame*>(frame)); };
        f->translateFn = [](PrDrawExecutorFrame* frame, const PrDrawPlay* play, const PrDrawTarget*) -> PrStatus {
            CHECK(play->list != nullptr);
            ++static_cast<TranslatingFrame*>(frame)->executor->translated;
            return PrStatus_Ok;
        };
        f->renderFn = [](PrDrawExecutorFrame* frame, const PrDrawPlan* PR_NULLABLE plan, PrGpuPass*, PrIVec2) {
            TranslatingExecutor& t = *static_cast<TranslatingFrame*>(frame)->executor;
            ++t.renders;
            t.planned = t.planned || plan != nullptr;
        };
        return f;
    };
    return e;
}

uint32_t countSurfaces(const PrDrawPlan& plan, PrDrawSurfaceKind kind, bool drawn) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < plan.surfaceCount; ++i) {
        const PrDrawPlanSurface& s = plan.surfaces[i];
        count += s.kind == kind && ((s.flags & PrDrawSurfaceFlag_Drawn) != 0) == drawn ? 1 : 0;
    }
    return count;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a frame prepares, renders, and plans a steady list once") {
    Fixture f;
    const PrDrawList* list = f.fill(PrRect{0, 0, 8, 8});
    TestRenderer r;
    uint64_t first = r.prepare(list).id;
    uint64_t again = r.prepare(list).id;
    CHECK(again == first);
    uint64_t other = r.prepare(f.fill(PrRect{0, 0, 4, 4})).id;
    CHECK(other != first);
    CHECK(r.executor->prepares == 3);
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Replan);
    CHECK(r.prepare(f.lists[1]).id != other);
}

TEST_CASE("a list source is kept, read by later prepares, and drawn again after a cancel") {
    Fixture f;
    const PrDrawList* source = f.fill(PrRect{0, 0, 8, 8});
    const PrDrawList* list = f.fillWith(source, PrRect{0, 0, 32, 32});
    TestRenderer r;
    PrDrawPlay play{.list = list};
    const PrDrawPlan& drew = r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, true);
    CHECK(countSurfaces(drew, PrDrawSurfaceKind_Kept, true) == 1);
    // The cancelled prepare drew nothing that lasts: the next draws the source again, and releases the key.
    const PrDrawPlan& redrew = r.prepare(play);
    CHECK(countSurfaces(redrew, PrDrawSurfaceKind_Kept, true) == 1);
    CHECK(r.executor->released.count() == 1);
    // A list that reads it, but is another list, reads it without drawing it.
    const PrDrawPlan& read = r.prepare(f.fillWith(source, PrRect{0, 0, 32, 32}));
    CHECK(countSurfaces(read, PrDrawSurfaceKind_Kept, true) == 0);
    CHECK(countSurfaces(read, PrDrawSurfaceKind_Kept, false) == 1);
    CHECK(read.passCount == 1);
    CHECK(prDrawFrameStats(r.frame).plan.keptSurfaces == 1);
}

TEST_CASE("Kept surfaces past the budget are released") {
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.surfaceBudget = 1;
    Fixture f;
    TestRenderer r(PrDrawExecutorFlag_ReadsDestination, &options);
    r.prepare(f.fillWith(f.fill(PrRect{0, 0, 8, 8}), PrRect{0, 0, 32, 32}));
    r.prepare(f.fillWith(f.fill(PrRect{0, 0, 8, 8}, PrColor{0, 0, 1, 1}), PrRect{0, 0, 32, 32}));
    CHECK(r.executor->released.count() == 1);
}

TEST_CASE("a play gives keyed scopes its values, and draws no region") {
    Fixture f;
    f.list = prDrawListCreate();
    prDrawPushTransform(f.list, PrDrawTransform{.affine = prDAffine2Translate(10, 10)});
    prDrawShape(f.list, prDrawGeometryRect(PrRect{0, 0, 4, 4}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    prDrawPop(f.list);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    layer.key = 3;
    prDrawPushLayer(f.list, &layer);
    prDrawShape(f.list, prDrawGeometryRect(PrRect{20, 20, 30, 30}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    prDrawPop(f.list);
    prDrawRegion(f.list, 5, prDrawGeometryRect(PrRect{40, 40, 50, 50}));
    TestRenderer r;
    PrDrawPlay play{.list = f.finish()};
    String recorded = planDump(r.prepare(play));
    CHECK(prStringContains(recorded, "quad [ 10 10 14 14 ] color 1 0 0 1\n"));
    CHECK(prStringContains(recorded, "quad [ 20 20 30 30 ] color 0.5019531 0 0 0.5019531\n"));
    CHECK(!prStringContains(recorded, "[ 40 40 50 50 ]"));
    // A value of the key fades the layer, and leaves the list as it is.
    PrDrawValue fade{.key = 3, .flags = PrDrawValueFlag_Opacity, .opacity = 0.25f};
    play.values = &fade;
    play.valueCount = 1;
    CHECK(prStringContains(planDump(r.prepare(play)), "quad [ 20 20 30 30 ] color 0.25097656 0 0 0.25097656\n"));
}

TEST_CASE("a slot draws its fill within its bounds") {
    Fixture outer;
    Fixture inner;
    // The list's own drawing lies outside the render, and its slot's inside.
    outer.list = prDrawListCreate();
    prDrawShape(outer.list, prDrawGeometryRect(PrRect{-100, -100, -90, -90}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    prDrawSlot(outer.list, 7, PrRect{0, 0, 45, 64});
    PrDrawSlotFill fill{.key = 7, .play = {.list = inner.fill(PrRect{40, 40, 50, 50})}};
    PrDrawPlay play{.list = outer.finish(), .slotCount = 1, .slots = &fill};
    TestRenderer r;
    CHECK(prStringContains(planDump(r.prepare(play)), "quad [ 40 40 45 50 ]"));
}

TEST_CASE("a part of a list prepares in its own space") {
    Fixture f;
    const PrDrawList* list = f.fill(PrRect{0, 0, 4, 4});
    TestRenderer r;
    DrawPart part{
        .list = list,
        .items = prDrawListItems(list),
        .space = drawSpaceFromDAffine2(prDAffine2Translate(5, 6)),
    };
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(r.device, nullptr, &commands));
    PrDrawTarget target{.extent = {16, 16}, .format = PrPixelFormat_Rgba8, .commands = commands};
    REQUIRE(drawFramePreparePart(r.frame, &part, &target) == PrStatus_Ok);
    prGpuCommandsSubmit(commands);
    const PrDrawPlan* plan = prDrawFramePlan(r.frame);
    REQUIRE(plan != nullptr);
    checkPlan(*plan);
    Array<TestInstance> instances = instancesOf(*plan);
    REQUIRE(instances.count() == 1);
    CHECK(instances[0].quad.lo.x == 5);
    CHECK(instances[0].quad.lo.y == 6);
}

TEST_CASE("a render into pixels prepares and renders a frame on a memory device") {
    Fixture f;
    TestRenderer r;
    uint8_t bytes[8 * 8 * 4] = {};
    PrPixels pixels{.data = bytes, .stride = 32, .extent = {8, 8}};
    PrDrawPlay play{.list = f.fill(PrRect{0, 0, 4, 4})};
    CHECK(prDrawRendererRenderPixels(r.renderer, &play, pixels, PrPixelFormat_Rgba8) == PrStatus_Ok);
    CHECK(r.executor->renders == 1);
}

TEST_CASE("a render larger than the limit, or of another format, fails") {
    Fixture f;
    TestRenderer r;
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(r.device, nullptr, &commands));
    PrDrawPlay play{.list = f.fill(PrRect{0, 0, 4, 4})};
    PrDrawTarget large{.extent = {kPrDrawRenderMaxSize + 1, 4}, .format = PrPixelFormat_Rgba8, .commands = commands};
    CHECK(prDrawFramePrepare(r.frame, &play, &large) == PrStatus_Limit);
    CHECK(prDrawFramePlan(r.frame) == nullptr);
    prGpuCommandsSubmit(commands);
}

TEST_CASE("a steady play keeps its plan, and a change walks only the lists that changed") {
    Fixture f;
    const PrDrawList* parts[3];
    for (uint32_t i = 0; i < 3; ++i) {
        float x = float(i) * 16;
        parts[i] = f.large(PrRect{x, 0, x + 8, 8});
    }
    TestRenderer r;
    PrDrawPlay play{.list = f.embeds(parts[0], parts[1], parts[2])};
    const PrDrawPlan& first = r.prepare(play);
    uint64_t id = first.id;
    CHECK(prDrawFrameStats(r.frame).fragmentsPlanned == 4);
    CHECK(r.prepare(play).id == id);
    // A list that embeds another in place of one walks that one, and itself; the others add their fragments of the
    // first plan again.
    play.list = f.embeds(parts[0], f.large(PrRect{16, 0, 24, 8}, PrColor{0, 0, 1, 1}), parts[2]);
    const PrDrawPlan& changed = r.prepare(play);
    CHECK(changed.id != id);
    PrDrawStats stats = prDrawFrameStats(r.frame);
    CHECK(stats.fragmentsTaken == 2);
    CHECK(stats.fragmentsPlanned == 2);
    // The Replan reference walks every list.
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Replan);
    r.prepare(play);
    CHECK(prDrawFrameStats(r.frame).fragmentsTaken == 0);
}

TEST_CASE("a scroll draws the scrolled content where it moves it, within the clip") {
    Fixture f;
    f.list = prDrawListCreate();
    prDrawPushClip(f.list, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 32, 32})});
    prDrawPushScroll(f.list, 1, PrRect{0, 0, 0, 100});
    // Content past the clip, which a scroll brings into view.
    for (uint32_t i = 0; i < 8; ++i) {
        PrDrawGeometry rect = prDrawGeometryRect(PrRect{2, float(i) * 12, 12, float(i) * 12 + 8});
        prDrawShape(f.list, rect, PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    }
    prDrawPop(f.list);
    prDrawPop(f.list);
    PrDrawValue scrolled{.key = 1, .flags = PrDrawValueFlag_Scroll};
    PrDrawPlay play{.list = f.finish(), .values = &scrolled, .valueCount = 1};
    TestRenderer r;
    r.prepare(play);
    scrolled.scroll = PrDVec2{0, 20};
    // The rectangles move up; those that the clip leaves out draw nothing, and the one that it cuts draws in part.
    Array<TestInstance> moved = instancesOf(r.prepare(play));
    REQUIRE(moved.count() == 3);
    CHECK(moved[0].quad.lo.x == 2);
    CHECK(moved[0].quad.hi.x == 12);
    CHECK(moved[2].quad.lo.x == 2);
    CHECK(moved[2].quad.hi.x == 12);
}

TEST_CASE("a leaf that samples a list leaves the fragments beside it to later plays") {
    Fixture f;
    const PrDrawList* source = f.fill(PrRect{0, 0, 8, 8}, PrColor{0, 0, 1, 1});
    const PrDrawList* large = f.large(PrRect{0, 0, 8, 8});
    const PrDrawList* filled = f.fillWith(source, PrRect{8, 0, 16, 8});
    PrDrawPlay play{.list = f.embeds(large, filled)};
    TestRenderer r;
    // The first play draws the source's surface, a pass, and the next reads it through a slot, neither of which a
    // fragment holds: the lists around the leaf are walked again, and the one beside it is taken.
    r.prepare(play);
    CHECK(prDrawFrameStats(r.frame).fragmentsPlanned == 2);
    r.prepare(play);
    PrDrawStats stats = prDrawFrameStats(r.frame);
    CHECK(stats.fragmentsTaken == 1);
    CHECK(stats.fragmentsPlanned == 0);
}

TEST_CASE("a list with a layer is reused where it was planned, and each frame keeps its own plan") {
    Fixture f;
    f.list = prDrawListCreate();
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    prDrawPushLayer(f.list, &layer);
    for (uint32_t i = 0; i < 32; ++i) {
        PrDrawGeometry a = prDrawGeometryRect(PrRect{0, 0, 20, 20});
        prDrawShape(f.list, a, PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
        PrDrawGeometry b = prDrawGeometryRect(PrRect{10, 10, 30, 30});
        prDrawShape(f.list, b, PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
    }
    prDrawPop(f.list);
    const PrDrawList* layered = f.finish();
    TestRenderer r;
    // The layer's contents draw anew each frame rather than from a surface that they are retained in.
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Redraw);
    PrDrawPlay play{.list = f.embeds(layered, f.large(PrRect{40, 40, 50, 50}))};
    String first = planDump(r.prepare(play));
    CHECK(prStringContains(first, "opacity"));
    play.list = f.embeds(layered, f.large(PrRect{40, 40, 50, 50}, PrColor{0, 1, 0, 1}));
    PrDrawFrame* second = prDrawFrameCreate(r.renderer);
    const PrDrawPlan& again = r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, second);
    CHECK(again.surfaceCount == 2);
    // The first frame's plan stays whole as the second plans again.
    play.list = f.embeds(f.large(PrRect{40, 40, 50, 50}, PrColor{0, 1, 0, 1}));
    r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, second);
    CHECK(planDump(*prDrawFramePlan(r.frame)) == first);
    prDrawFrameDestroy(second);
}

TEST_CASE("a layer whose contents hold a scroll scope keeps them in a surface while the play's values stay") {
    Fixture f;
    f.list = prDrawListCreate();
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    prDrawPushLayer(f.list, &layer);
    prDrawPushClip(f.list, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 32, 32})});
    prDrawPushScroll(f.list, 1, PrRect{0, 0, 0, 100});
    for (uint32_t i = 0; i < 4; ++i) {
        PrDrawGeometry rect = prDrawGeometryRect(PrRect{2, float(i) * 12, 12, float(i) * 12 + 8});
        prDrawShape(f.list, rect, PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    }
    prDrawPop(f.list);
    prDrawPop(f.list);
    prDrawPop(f.list);
    const PrDrawList* layered = f.finish();
    PrDrawValue scrolled{.key = 1, .flags = PrDrawValueFlag_Scroll, .scroll = {0, 4}};
    TestRenderer r;
    // Each play changes what lies beside the layer, so that the frame plans again. The layer's contents are drawn into
    // a Kept surface once they are seen again, and read from it after that.
    for (uint32_t i = 0; i < 3; ++i) {
        PrDrawPlay play{
            .list = f.embeds(layered, f.large(PrRect{40, 40, 50, 50}, PrColor{0, float(i) / 4, 1, 1})),
            .values = &scrolled,
            .valueCount = 1,
        };
        const PrDrawPlan& plan = r.prepare(play);
        CHECK(countSurfaces(plan, PrDrawSurfaceKind_Kept, true) == (i == 1 ? 1u : 0u));
        CHECK(countSurfaces(plan, PrDrawSurfaceKind_Kept, false) == (i == 2 ? 1u : 0u));
    }
    // Another scroll draws them again.
    scrolled.scroll = PrDVec2{0, 8};
    PrDrawPlay play{.list = f.embeds(layered), .values = &scrolled, .valueCount = 1};
    CHECK(countSurfaces(r.prepare(play), PrDrawSurfaceKind_Kept, false) == 0);
}

TEST_CASE("a layer keeps its surface from its first play, and a surface that no later prepare reads is released") {
    Fixture f;
    auto layered = [&](PrColor color) {
        f.list = prDrawListCreate();
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        prDrawPushLayer(f.list, &layer);
        prDrawShape(f.list, prDrawGeometryRect(PrRect{10, 10, 20, 20}), PrDrawPaint{.color = color});
        prDrawShape(f.list, prDrawGeometryRect(PrRect{15, 15, 25, 25}), PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
        prDrawPop(f.list);
        return f.finish();
    };
    const PrDrawList* list = layered(PrColor{1, 0, 0, 1});
    TestRenderer r;
    const PrDrawPlan& first = r.prepare(list);
    CHECK(countSurfaces(first, PrDrawSurfaceKind_Kept, true) == 1);
    // The next prepare reads it, over what its contents drew, with no pass but the target's.
    const PrDrawPlan& read = r.prepare(list);
    REQUIRE(countSurfaces(read, PrDrawSurfaceKind_Kept, false) == 1);
    CHECK(read.passCount == 1);
    for (uint32_t i = 0; i < read.surfaceCount; ++i) {
        if (read.surfaces[i].kind == PrDrawSurfaceKind_Kept)
            CHECK(prIRectEquals(read.surfaces[i].box, PrIRect{10, 10, 25, 25}));
    }
    // Contents that play once keep their surface only until the next prepare, which releases it.
    uint32_t released = r.executor->released.count();
    r.prepare(layered(PrColor{0, 1, 0, 1}));
    CHECK(r.executor->released.count() == released);
    r.prepare(layered(PrColor{1, 1, 0, 1}));
    CHECK(r.executor->released.count() == released + 1);
}

TEST_CASE("a layer that shows a texture that animates draws its contents for each plan, which serves as it changes") {
    Fixture f;
    PrTexture* texture = hostTexture(7, PrUVec2{4, 4});
    textureChanged(texture, PrTextureFlag_Animates);
    f.list = prDrawListCreate();
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    prDrawPushLayer(f.list, &layer);
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0),
        .destination = PrRect{10, 10, 26, 26},
    };
    prDrawImage(f.list, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    prDrawShape(f.list, prDrawGeometryRect(PrRect{15, 15, 30, 30}), PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
    prDrawPop(f.list);
    const PrDrawList* list = f.finish();
    TestRenderer r;
    auto kept = [](const PrDrawPlan& plan) {
        return countSurfaces(plan, PrDrawSurfaceKind_Kept, true) + countSurfaces(plan, PrDrawSurfaceKind_Kept, false);
    };
    // The first play learns what the contents show, and the next draws them for the plan alone, which then serves.
    CHECK(kept(r.prepare(list)) == 0);
    const PrDrawPlan& settled = r.prepare(list);
    CHECK(kept(settled) == 0);
    const uint64_t id = settled.id;
    REQUIRE(settled.passCount >= 2);
    const uint64_t target = settled.passes[settled.passCount - 1].id;
    CHECK(r.prepare(list).id == id);
    // A frame of the texture draws only the layer's pass anew.
    textureChanged(texture, PrTextureFlag_Animates);
    const PrDrawPlan& moved = r.prepare(list);
    CHECK(moved.id != id);
    CHECK(kept(moved) == 0);
    CHECK(moved.passes[moved.passCount - 1].id == target);
    REQUIRE(imagesOf(moved).count() == 1);
    CHECK(imagesOf(moved)[0].image.texture.id == 7);
    prTextureRelease(texture);
}

TEST_CASE("a layer keeps its contents under the values of their own keys, as a scroll around it moves them") {
    Fixture f;
    f.list = prDrawListCreate();
    prDrawPushScroll(f.list, 2, PrRect{0, 0, 0, 100});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    prDrawPushLayer(f.list, &layer);
    prDrawPushClip(f.list, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 20, 32, 52})});
    prDrawPushScroll(f.list, 1, PrRect{0, 0, 0, 100});
    for (uint32_t i = 0; i < 4; ++i) {
        PrDrawGeometry rect = prDrawGeometryRect(PrRect{2, 20 + float(i) * 12, 12, 28 + float(i) * 12});
        prDrawShape(f.list, rect, PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    }
    prDrawPop(f.list);
    prDrawPop(f.list);
    prDrawPop(f.list);
    prDrawPop(f.list);
    const PrDrawList* scrolled = f.finish();
    // The scroll around the layer moves it by whole pixels each play, and its contents are drawn into a Kept surface
    // once they are seen again under the same values of the key inside, and read from it after that.
    PrDrawValue values[2] = {
        PrDrawValue{.key = 1, .flags = PrDrawValueFlag_Scroll, .scroll = {0, 4}},
        PrDrawValue{.key = 2, .flags = PrDrawValueFlag_Scroll},
    };
    TestRenderer r;
    for (uint32_t i = 0; i < 4; ++i) {
        values[1].scroll = PrDVec2{0, double(i) * 3};
        PrDrawPlay play{.list = scrolled, .values = values, .valueCount = 2};
        const PrDrawPlan& plan = r.prepare(play);
        CHECK(countSurfaces(plan, PrDrawSurfaceKind_Kept, true) == (i == 1 ? 1u : 0u));
        CHECK(countSurfaces(plan, PrDrawSurfaceKind_Kept, false) == (i >= 2 ? 1u : 0u));
    }
    // A scroll inside draws them again.
    values[0].scroll = PrDVec2{0, 8};
    PrDrawPlay play{.list = scrolled, .values = values, .valueCount = 2};
    CHECK(countSurfaces(r.prepare(play), PrDrawSurfaceKind_Kept, false) == 0);
}

TEST_CASE("a layer that shows in part keeps its contents, and its filter's result, as a scroll moves it") {
    for (uint32_t pass = 0; pass < 2; ++pass) {
        bool filtered = pass == 1;
        CAPTURE(filtered);
        Fixture f;
        const PrDrawFilter* filter = nullptr;
        if (filtered) {
            PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
            PrDrawFilterNode blur{};
            blur.kind = PrDrawFilterKind_Blur;
            blur.inputs[0] = PrDrawFilterInput_Source;
            blur.blur.sigma = PrVec2{2, 2};
            prDrawFilterBuilderAdd(builder, &blur);
            filter = prDrawFilterCreate(builder);
            prDrawFilterBuilderDestroy(builder);
        }
        f.list = prDrawListCreate();
        prDrawPushScroll(f.list, 1, PrRect{0, 0, 0, 1000});
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        layer.filter = filter;
        prDrawPushLayer(f.list, &layer);
        for (uint32_t i = 0; i < 20; ++i) {
            PrDrawGeometry rect = prDrawGeometryRect(PrRect{2, float(i) * 10, 30, float(i) * 10 + 6});
            prDrawShape(f.list, rect, PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
        }
        prDrawPop(f.list);
        prDrawPop(f.list);
        const PrDrawList* scrolled = f.finish();
        prDrawFilterRelease(filter);
        // The layer is 200 pixels tall in a target of 64, and a scroll moves it by whole pixels: its first play keeps
        // what shows, the move after it keeps what shows and half as far again around it, and the plays after that read
        // it.
        PrDrawValue value{.key = 1, .flags = PrDrawValueFlag_Scroll};
        TestRenderer r;
        for (uint32_t i = 0; i < 5; ++i) {
            value.scroll = PrDVec2{0, double(i) * 5};
            PrDrawPlay play{.list = scrolled, .values = &value, .valueCount = 1};
            const PrDrawPlan& plan = r.prepare(play);
            CHECK(countSurfaces(plan, PrDrawSurfaceKind_Kept, true) == (i < 2 ? 1u : 0u));
            CHECK(countSurfaces(plan, PrDrawSurfaceKind_Kept, false) == (i >= 2 ? 1u : 0u));
            if (i >= 2)
                CHECK(plan.passCount == 1);
        }
        // A scroll that shows what it did not keep draws it again.
        value.scroll = PrDVec2{0, 130};
        PrDrawPlay play{.list = scrolled, .values = &value, .valueCount = 1};
        CHECK(countSurfaces(r.prepare(play), PrDrawSurfaceKind_Kept, true) == 1);
    }
}

TEST_CASE("a projected layer bounds what it holds where the play moves the keyed layers in it") {
    Fixture f;
    f.list = prDrawListCreate();
    PrDrawLayer plane = prDrawLayerDefault();
    plane.key = 1;
    prDrawPushLayer(f.list, &plane);
    prDrawShape(f.list, prDrawGeometryRect(PrRect{0, 0, 16, 16}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    PrDrawLayer inner = prDrawLayerDefault();
    inner.key = 2;
    prDrawPushLayer(f.list, &inner);
    prDrawShape(f.list, prDrawGeometryRect(PrRect{0, 0, 8, 8}), PrDrawPaint{.color = PrColor{0, 1, 0, 1}});
    prDrawPop(f.list);
    prDrawPop(f.list);
    const PrDrawList* nested = f.finish();
    // The outer layer is projected by a translation alone, and the inner one is moved past what the outer one held as
    // recorded, where it still draws.
    PrDrawValue values[2] = {
        PrDrawValue{.key = 1, .flags = PrDrawValueFlag_Projection, .projection = prMatrix4Identity()},
        PrDrawValue{
            .key = 2,
            .flags = PrDrawValueFlag_Transform,
            .transform = PrDrawTransform{.affine = prDAffine2Translate(24, 24)},
        },
    };
    values[0].projection.m[0][3] = 4;
    PrDrawPlay play{.list = nested, .values = values, .valueCount = 2};
    TestRenderer r;
    const PrDrawPlan& plan = r.prepare(play, PrUVec2{64, 64});
    bool reaches = false;
    for (uint32_t i = 0; i < plan.surfaceCount; ++i)
        reaches = reaches || (i != 0 && plan.surfaces[i].box.right >= 32 && plan.surfaces[i].box.bottom >= 32);
    CHECK(reaches);
}

TEST_CASE("a keyed layer keeps its surface from its first play, which its opacity and moves composite again") {
    draw_test::AnimatedScene scene;
    TestRenderer r;
    const PrDrawPlan& first = r.prepare(scene.play(0.5f), PrUVec2{96, 64});
    CHECK(countSurfaces(first, PrDrawSurfaceKind_Kept, true) == 1);
    // The next play reads it, with no pass but the target's.
    const PrDrawPlan& third = r.prepare(scene.play(0.7f), PrUVec2{96, 64});
    CHECK(countSurfaces(third, PrDrawSurfaceKind_Kept, false) == 1);
    CHECK(third.passCount == 1);
    // A move by whole pixels reads it too, placed elsewhere; a move by part of a pixel draws it again.
    const PrDrawPlan& moved = r.prepare(scene.play(0.7f, PrDVec2{5, 3}), PrUVec2{96, 64});
    CHECK(countSurfaces(moved, PrDrawSurfaceKind_Kept, false) == 1);
    const PrDrawPlan& apart = r.prepare(scene.play(0.7f, PrDVec2{5.5, 3}), PrUVec2{96, 64});
    CHECK(countSurfaces(apart, PrDrawSurfaceKind_Kept, false) == 0);
    // A steady play settles the same way, and then keeps its plan.
    TestRenderer steady;
    PrDrawPlay play = scene.play(0.5f);
    CHECK(countSurfaces(steady.prepare(play, PrUVec2{96, 64}), PrDrawSurfaceKind_Kept, true) == 1);
    uint64_t id = steady.prepare(play, PrUVec2{96, 64}).id;
    CHECK(countSurfaces(*prDrawFramePlan(steady.frame), PrDrawSurfaceKind_Kept, false) == 1);
    CHECK(steady.prepare(play, PrUVec2{96, 64}).id == id);
}

TEST_CASE("a list that samples a texture keeps its plan, which draws what the texture holds at each prepare") {
    Fixture f;
    PrTexture* texture = hostTexture(7, PrUVec2{4, 4});
    f.list = prDrawListCreate();
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0),
        .destination = PrRect{0, 0, 16, 16},
    };
    // Enough shapes beneath it that a plan keeps the list apart.
    for (uint32_t i = 0; i < 64; ++i)
        prDrawShape(f.list, prDrawGeometryRect(PrRect{0, 0, 1, 1}), PrDrawPaint{.color = PrColor{0, 1, 0, 1}});
    prDrawImage(f.list, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    const PrDrawList* textured = f.finish();
    TestRenderer r;
    PrDrawPlay play{.list = f.embeds(textured, f.large(PrRect{20, 20, 30, 30}))};
    const PrDrawPlan& first = r.prepare(play);
    uint64_t id = first.id;
    REQUIRE(imagesOf(first).count() == 1);
    CHECK(imagesOf(first)[0].image.texture.id == 7);
    CHECK(r.prepare(play).id == id);
    // Another change takes the fragment that draws the texture.
    play.list = f.embeds(textured, f.large(PrRect{20, 20, 30, 30}, PrColor{0, 0, 1, 1}));
    r.prepare(play);
    CHECK(prDrawFrameStats(r.frame).fragmentsTaken == 1);
    id = r.prepare(play).id;
    // A texture that moves to another view is read again, with no walk of the play, and the plan samples the view as a
    // plan of its own.
    PrTextureView moved{.texture = PrGpuTexture{8}, .extent = {8, 8}, .levelCount = 1, .rect = {0, 0, 8, 8}, .source = {4, 4}};
    prTextureSet(texture, nullptr, &moved, 0);
    const PrDrawPlan& changed = r.prepare(play);
    CHECK(changed.id != id);
    CHECK(prDrawFrameStats(r.frame).fragmentsTaken == 0);
    CHECK(prDrawFrameStats(r.frame).fragmentsPlanned == 0);
    REQUIRE(imagesOf(changed).count() == 1);
    CHECK(imagesOf(changed)[0].image.texture.id == 8);
    CHECK(imagesOf(changed)[0].texels.right == 8);
    id = r.prepare(play).id;
    // So is a change to its texels in place.
    textureChanged(texture);
    CHECK(r.prepare(play).id != id);
    // A texture that animates counts each change as any texture does, so a frame that it holds still in keeps the plan.
    textureChanged(texture, PrTextureFlag_Animates);
    id = r.prepare(play).id;
    CHECK(r.prepare(play).id == id);
    textureChanged(texture, PrTextureFlag_Animates);
    CHECK(r.prepare(play).id != id);
    // A texture that holds nothing gives its image a view of no texture, which draws nothing.
    PrTextureView none{};
    prTextureSet(texture, nullptr, &none, 0);
    REQUIRE(imagesOf(r.prepare(play)).count() == 1);
    CHECK(imagesOf(r.prepare(play))[0].image.texture.id == 0);
    // And once it holds a view, the plan draws it.
    prTextureSet(texture, nullptr, &moved, 0);
    REQUIRE(imagesOf(r.prepare(play)).count() == 1);
    CHECK(imagesOf(r.prepare(play))[0].image.texture.id == 8);
    prTextureRelease(texture);
}

TEST_CASE("a list source that shows a texture keeps its surface while the texture holds still, unless it animates") {
    Fixture f;
    PrTexture* texture = hostTexture(7, PrUVec2{4, 4});
    f.list = prDrawListCreate();
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0),
        .destination = PrRect{0, 0, 16, 16},
    };
    prDrawImage(f.list, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    const PrDrawList* inner = prDrawListFreeze(f.list);
    f.list = prDrawListCreate();
    PrDrawBrush brush = prDrawBrushImage(prDrawSourceList(inner, PrRect{0, 0, 16, 16}), PrRect{0, 0, 16, 16},
        PrDrawSampling_Linear);
    brush.image.tiles.x = PrDrawExtend_Repeat;
    PrDrawGeometry rect = prDrawGeometryRect(PrRect{0, 0, 48, 16});
    prDrawShape(f.list, rect, PrDrawPaint{.color = PrColor{1, 1, 1, 1}, .brush = &brush});
    prDrawListRelease(inner);
    f.lists.push(prDrawListFreeze(f.list));
    PrDrawPlay play{.list = f.lists.last()};
    TestRenderer r;
    CHECK(countSurfaces(r.prepare(play), PrDrawSurfaceKind_Kept, true) == 1);
    // Another frame object of the renderer plans the list again, and reads its own Kept surface.
    PrDrawFrame* other = prDrawFrameCreate(r.renderer);
    r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, other);
    CHECK(countSurfaces(r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, other), PrDrawSurfaceKind_Kept,
        false) == 1);
    textureChanged(texture);
    CHECK(countSurfaces(r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, other), PrDrawSurfaceKind_Kept,
        true) == 1);
    // A texture that animates is unlikely to hold still, so the source is drawn for each plan alone, and the plan
    // serves each later prepare, reading what the texture holds with no walk.
    auto prepare = [&]() -> const PrDrawPlan& {
        return r.prepare(play, PrUVec2{64, 64}, PrPixelFormat_Rgba8, false, other);
    };
    auto kept = [](const PrDrawPlan& plan) {
        return countSurfaces(plan, PrDrawSurfaceKind_Kept, true) + countSurfaces(plan, PrDrawSurfaceKind_Kept, false);
    };
    textureChanged(texture, PrTextureFlag_Animates);
    CHECK(kept(prepare()) == 0);
    const PrDrawPlan& still = prepare();
    const uint64_t id = still.id;
    REQUIRE(still.passCount >= 2);
    const uint64_t source = still.passes[0].id;
    const uint64_t target = still.passes[still.passCount - 1].id;
    CHECK(prepare().id == id);
    // Only the pass that samples the texture draws anew: a walk would plan every pass again.
    textureChanged(texture, PrTextureFlag_Animates);
    const PrDrawPlan& moved = prepare();
    CHECK(moved.id != id);
    CHECK(kept(moved) == 0);
    CHECK(moved.passes[0].id != source);
    CHECK(moved.passes[moved.passCount - 1].id == target);
    prDrawFrameDestroy(other);
    prTextureRelease(texture);
}

TEST_CASE("a translating executor receives the plays, and the renderer plans nothing") {
    Fixture f;
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    TranslatingExecutor* executor = translatingExecutor(device);
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawRendererCreate(executor, nullptr, &renderer) == PrStatus_Ok);
    PrDrawPlay play{.list = f.fill(PrRect{0, 0, 4, 4})};
    PrDrawFrame* frame = prDrawFrameCreate(renderer);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    PrDrawTarget target{.extent = {8, 8}, .format = PrPixelFormat_Rgba8, .commands = commands};
    REQUIRE(prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok);
    CHECK(prDrawFramePlan(frame) == nullptr);
    CHECK(prDrawFrameStats(frame).plan.passes == 0);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{8, 8}, PrGpuTextureUsageFlag_RenderTarget);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{});
    PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
    prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
    prGpuPassEnd(encoder);
    prGpuCommandsSubmit(commands);
    CHECK(executor->translated == 1);
    CHECK(executor->renders == 1);
    CHECK(!executor->planned);
    // A translating executor draws through its own API, not into pixels.
    uint8_t bytes[8 * 8 * 4] = {};
    PrPixels pixels{.data = bytes, .stride = 32, .extent = {8, 8}};
    CHECK(prDrawRendererRenderPixels(renderer, &play, pixels, PrPixelFormat_Rgba8) == PrStatus_NotSupported);
    prGpuTextureRelease(device, texture);
    prDrawFrameDestroy(frame);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
}

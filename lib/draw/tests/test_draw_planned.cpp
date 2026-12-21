// Plans rendered by the CPU executor: each optimization of the planner renders what its reference renders.

#include "pr/array.h"
#include "pr/draw.h"
#include "pr/draw_cpu.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_stream.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/format.h"
#include "pr/gpu_memory.h"
#include "pr/path.h"
#include "pr/string.h"

#include "draw/tests/draw_test_pictures.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace draw_test;
using namespace pr;

// Returns the number of the plan's streams' instances that read the destination.
uint32_t destinationReads(const PrDrawPlan& plan) {
    uint32_t reads = 0;
    for (uint32_t p = 0; p < plan.passCount; ++p) {
        if (plan.passes[p].kind != PrDrawPassKind_Draw)
            continue;
        PrDrawStreamPassData data;
        prDrawStreamPass(plan.stream, plan.passes[p].stream, &data);
        for (uint32_t k = 0; k < data.runCount; ++k)
            reads += data.runs[k].mode == PrDrawStreamMode_Read ? data.runs[k].count : 0;
    }
    return reads;
}

// A CPU renderer on a memory device of its own.
struct CpuRenderer {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;   // which each render prepares, so that it keeps surfaces from one to the next

    explicit CpuRenderer(PrDrawPlanReferenceFlags reference = 0) {
        PrDrawExecutor* executor = nullptr;
        REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, nullptr, &renderer) == PrStatus_Ok);
        prDrawRendererSetReference(renderer, reference);
        frame = prDrawFrameCreate(renderer);
    }
    ~CpuRenderer() {
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prGpuDeviceDestroy(device);
    }

    // Returns a texture of the device that holds the Rgba8 texels.
    PrGpuTexture texture(PrPixelView texels) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, texels.extent, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture t{};
        REQUIRE(prGpuTextureCreate(device, &desc, &t) == PrStatus_Ok);
        prGpuTextureWrite(device, t, PrIVec2{0, 0}, texels);
        return t;
    }

    // Renders the picture over transparent pixels, 8-bit RGBA, with what lies beneath the render.
    Array<uint8_t> render(const PrDrawPicture* picture, PrUVec2 extent, const PrDrawBeneath* PR_NULLABLE beneath = nullptr,
            PrDrawStats* PR_NULLABLE stats = nullptr) {
        return render(PrDrawPlay{.picture = picture}, extent, beneath, stats);
    }

    // Renders the play into pixels of `format`, Rgba8 or RgbaF16, over transparent.
    Array<uint8_t> render(const PrDrawPlay& play, PrUVec2 extent, const PrDrawBeneath* PR_NULLABLE beneath = nullptr,
            PrDrawStats* PR_NULLABLE stats = nullptr, PrPixelFormat targetFormat = PrPixelFormat_Rgba8) {
        const size_t bytesPerPixel = prPixelFormatSize(targetFormat);
        const PrGpuFormat gpuFormat = prGpuFormatFromPixelFormat(targetFormat);
        Array<uint8_t> bytes(size_t(extent.x) * extent.y * bytesPerPixel);
        for (uint8_t& byte : bytes)
            byte = 0;
        PrPixels pixels{.data = bytes.data(), .stride = size_t(extent.x) * bytesPerPixel, .extent = extent};
        PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {pixels, gpuFormat}};
        PrGpuTextureDesc described = prGpuTextureDesc2d(gpuFormat, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture target{};
        REQUIRE(prGpuTextureAdopt(device, &native, &described, nullptr, nullptr, &target) == PrStatus_Ok);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget t{.extent = extent, .format = targetFormat, .commands = commands, .beneath = beneath};
        CHECK(prDrawFramePrepare(frame, &play, &t) == PrStatus_Ok);
        PrGpuPassDesc desc = prGpuPassDescColor(target, PrGpuLoad_Keep, PrColor{});
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        prDrawFrameRender(frame, pass, PrIVec2{0, 0});
        prGpuPassEnd(pass);
        prGpuCommandsSubmit(commands);
        if (stats != nullptr)
            *stats = prDrawFrameStats(frame);
        prGpuTextureRelease(device, target);
        return bytes;
    }
};

// Renders the picture on a CPU renderer with the reference flags, over transparent pixels.
Array<uint8_t> render(const PrDrawPicture* picture, PrDrawPlanReferenceFlags reference, PrUVec2 extent) {
    CpuRenderer r(reference);
    return r.render(picture, extent);
}

// Returns one pixel's bytes as "r g b a", or a row's alphas.
String pixel(const Array<uint8_t>& bytes, PrUVec2 extent, uint32_t x, uint32_t y) {
    const uint8_t* p = bytes.data() + (size_t(y) * extent.x + x) * 4;
    return format("{} {} {} {}", p[0], p[1], p[2], p[3]);
}
String alphaRow(const Array<uint8_t>& bytes, PrUVec2 extent, uint32_t y) {
    String row;
    for (uint32_t x = 0; x < extent.x; ++x) {
        if (x != 0)
            row.append(' ');
        formatTo(row, "{}", bytes[(y * extent.x + x) * 4 + 3]);
    }
    return row;
}

// How far two renders are apart: the largest difference of a channel, and the channels that differ by more than 8.
struct Difference {
    uint32_t worst;
    uint32_t differing;
};

Difference differenceOf(const Array<uint8_t>& a, const Array<uint8_t>& b) {
    REQUIRE(a.count() == b.count());
    Difference d{};
    for (uint32_t i = 0; i < a.count(); ++i) {
        uint32_t x = a[i] > b[i] ? uint32_t(a[i] - b[i]) : uint32_t(b[i] - a[i]);
        d.worst = x > d.worst ? x : d.worst;
        d.differing += x > 8 ? 1 : 0;
    }
    return d;
}

// Records `rect` in `color` inside a layer, which takes the filter's reference.
const PrDrawPicture* filtered(PrDrawRecorder* recorder, PrDrawLayer layer, PrRect rect, PrColor color) {
    prDrawRecorderBegin(recorder);
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(rect), PrDrawPaint{.color = color});
    prDrawPop(recorder);
    prDrawFilterRelease(layer.filter);
    prDrawFilterRelease(layer.backdrop);
    return prDrawRecorderFinish(recorder);
}

constexpr PrColor kBlack{0, 0, 0, 1};
constexpr PrColor kWhite{1, 1, 1, 1};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the planner's optimizations render what its references render") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, "NotoSans[wdth,wght].ttf")), 0, nullptr, &font) ==
        PrStatus_Ok);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordFeatures(recorder, font);
    PrUVec2 extent{128, 184};
    Array<uint8_t> optimized = render(picture, 0, extent);
    Array<uint8_t> reference = render(picture,
        PrDrawPlanReferenceFlag_Paths | PrDrawPlanReferenceFlag_Layers | PrDrawPlanReferenceFlag_Boxes, extent);
    // Analytic coverage and path coverage differ by a little along edges; nowhere by much.
    uint32_t worst = 0;
    uint32_t differing = 0;
    uint32_t inked = 0;
    for (uint32_t i = 0; i < optimized.count(); ++i) {
        uint32_t a = optimized[i];
        uint32_t b = reference[i];
        uint32_t difference = a > b ? a - b : b - a;
        worst = difference > worst ? difference : worst;
        differing += difference > 8 ? 1 : 0;
        inked += a != 0 ? 1 : 0;
    }
    CHECK(inked > 10000);
    CHECK(worst <= 24);
    CHECK(differing < 64);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    prFontRelease(font);
}

TEST_CASE("a nine-slice paints only its pieces") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordNineSlices(recorder);
    PrUVec2 extent{80, 56};
    Array<uint8_t> pixels = render(picture, 0, extent);
    auto alpha = [&](uint32_t x, uint32_t y) { return pixels[(y * extent.x + x) * 4 + 3]; };
    // Without its center, the frame's middle stays transparent.
    CHECK(alpha(6, 20) == 255);
    CHECK(alpha(18, 28) == 0);
    // Spaced copies leave the space between them transparent: a copy of the left edge ends at 21.5, the next starts at
    // 23.
    CHECK(alpha(43, 17) == 255);
    CHECK(alpha(43, 22) == 0);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draws divided into boxes render what whole draws render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordBoxes(recorder);
    PrUVec2 extent{320, 240};
    PrDrawStats stats{};
    PrDrawStats whole{};
    CpuRenderer optimized;
    CpuRenderer reference(PrDrawPlanReferenceFlag_Boxes);
    Array<uint8_t> boxes = optimized.render(picture, extent, nullptr, &stats);
    Array<uint8_t> drawn = reference.render(picture, extent, nullptr, &whole);
    // A box limits which pixels a draw changes, never their values.
    CHECK(differenceOf(boxes, drawn).worst == 0);
    CHECK(stats.plan.occluded >= 2);
    CHECK(whole.plan.occluded == 0);
    CHECK(stats.plan.draws != whole.plan.draws);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("turned shapes divided into boxes render what whole draws render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordTurned(recorder);
    const PrUVec2 extent{240, 180};
    // The middles that draw Solid, or nothing, are whole pixels that the coverage covers whole, or not at all, as the
    // rasterizer measures it to within a rounding.
    Difference d = differenceOf(render(picture, 0, extent), render(picture, PrDrawPlanReferenceFlag_Boxes, extent));
    CHECK(d.worst <= 1);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("scrolled content painted by a brush in target pixels renders what plans made anew render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 64, 48})});
    prDrawPushScroll(recorder, 3, PrRect{0, 0, 0, 100});
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = kBlue}};
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{0, 48}, stops, 2);
    gradient.space = PrDrawBrushSpace_Target;
    for (uint32_t i = 0; i < 6; ++i) {
        float y = float(i) * 20;
        PrDrawPaint paint{.color = PrColor{1, 1, 1, 1}, .brush = &gradient};
        shape(recorder, prDrawGeometryRect(PrRect{4, y, 60, y + 16}), paint);
    }
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{64, 48};
    CpuRenderer reused;
    CpuRenderer fresh(PrDrawPlanReferenceFlag_Replan);
    const double scrolls[] = {0, 5, 20, 21, 40};
    for (double by : scrolls) {
        CAPTURE(by);
        PrDrawValue value{.key = 3, .flags = PrDrawValueFlag_Scroll, .scroll = PrDVec2{0, by}};
        PrDrawPlay play{.picture = picture, .values = &value, .valueCount = 1};
        CHECK(differenceOf(reused.render(play, extent), fresh.render(play, extent)).worst == 0);
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("content that scrolls renders what plans made anew render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    ScrolledScene scene(recorder);
    PrUVec2 extent{96, 64};
    CpuRenderer reused;
    CpuRenderer fresh(PrDrawPlanReferenceFlag_Replan);
    // The scene's layer keeps its surface from the third play on.
    const double scrolls[] = {0, 0, 0, 7, 33, 33, 12.5, 90, 3};
    for (double by : scrolls) {
        CAPTURE(by);
        Array<uint8_t> pixels = reused.render(scene.play(by), extent);
        CHECK(differenceOf(pixels, fresh.render(scene.play(by), extent)).worst == 0);
    }
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("keyed layers in scrolled content draw where they show after a scroll past what showed first") {
    // A column of keyed layers in a scroll scope, taller than the viewport: those below what showed at the first plan
    // show once the content scrolls.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 64, 48})});
    prDrawPushScroll(recorder, 3, PrRect{0, 0, 0, 100});
    for (uint32_t i = 0; i < 9; ++i) {
        float y = float(i) * 16;
        shape(recorder, prDrawGeometryRect(PrRect{0, y, 64, y + 1}), PrDrawPaint{.color = kBlue});
        PrDrawLayer keyed = prDrawLayerDefault();
        keyed.key = 10 + i;
        keyed.opacity = 0.5f;
        prDrawPushLayer(recorder, &keyed);
        // Shapes that overlap, which the layer fades as a group, in a surface.
        shape(recorder, prDrawGeometryRect(PrRect{4, y + 4, 40, y + 12}), PrDrawPaint{.color = kRed});
        shape(recorder, prDrawGeometryRect(PrRect{24, y + 6, 60, y + 10}), PrDrawPaint{.color = kBlue});
        prDrawPop(recorder);
    }
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{64, 48};
    CpuRenderer reused;
    CpuRenderer fresh(PrDrawPlanReferenceFlag_Replan);
    const double scrolls[] = {0, 24, 48, 40};
    for (double by : scrolls) {
        CAPTURE(by);
        PrDrawValue value{.key = 3, .flags = PrDrawValueFlag_Scroll, .scroll = PrDVec2{0, by}};
        PrDrawPlay play{.picture = picture, .values = &value, .valueCount = 1};
        Array<uint8_t> pixels = reused.render(play, extent);
        CHECK(differenceOf(pixels, fresh.render(play, extent)).worst == 0);
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a mask in scrolled content that showed nothing draws once a scroll shows it") {
    // A shape under a clip whose mask covers only what shows, below what shows at the first plan: the mask covers
    // nothing then, and draws once a scroll shows it.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 64, 48})});
    prDrawPushScroll(recorder, 3, PrRect{0, 0, 0, 100});
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 64, 4}), PrDrawPaint{.color = kBlue});
    PrPath* triangle = prPathCreate();
    prPathMoveTo(triangle, PrVec2{8, 60});
    prPathLineTo(triangle, PrVec2{56, 60});
    prPathLineTo(triangle, PrVec2{32, 84});
    prPathClose(triangle);
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryPath(triangle, PrPathFillRule_NonZero)});
    shape(recorder, prDrawGeometryRect(PrRect{0, 56, 64, 88}), PrDrawPaint{.color = kRed});
    prDrawPop(recorder);
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prPathDestroy(triangle);
    PrUVec2 extent{64, 48};
    CpuRenderer reused;
    CpuRenderer fresh(PrDrawPlanReferenceFlag_Replan);
    const double scrolls[] = {0, 2, 30, 36};
    for (double by : scrolls) {
        CAPTURE(by);
        PrDrawValue value{.key = 3, .flags = PrDrawValueFlag_Scroll, .scroll = PrDVec2{0, by}};
        PrDrawPlay play{.picture = picture, .values = &value, .valueCount = 1};
        Array<uint8_t> pixels = reused.render(play, extent);
        CHECK(differenceOf(pixels, fresh.render(play, extent)).worst == 0);
    }
    // The triangle shows once the scroll brings it in.
    PrDrawValue value{.key = 3, .flags = PrDrawValueFlag_Scroll, .scroll = PrDVec2{0, 36}};
    PrDrawPlay play{.picture = picture, .values = &value, .valueCount = 1};
    CHECK(pixel(reused.render(play, extent), extent, 32, 30) != "0 0 0 0");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("an embedded picture whose layer filters after another's step data draws what a plan made anew draws") {
    // A color matrix adds step data before the embedded picture, whose layer's filter has steps with none.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    // The content's copy of itself, moved and composited under it, in a knockout layer, which keeps no retained
    // contents, so that each plan of the picture plans its steps.
    PrDrawFilterNode copied[2] = {nodeOf(PrDrawFilterKind_Offset), nodeOf(PrDrawFilterKind_Composite)};
    copied[0].offset = PrVec2{3, 0};
    copied[1].inputs[0] = PrDrawFilterInput_Source;
    copied[1].inputs[1] = 0;
    copied[1].composite = PrDrawComposite_SourceOver;
    PrDrawLayer moved = prDrawLayerDefault();
    moved.knockout = true;
    moved.filter = filterOf(copied, 2);
    prDrawRecorderBegin(recorder);
    prDrawPushLayer(recorder, &moved);
    for (uint32_t i = 0; i < 64; ++i)
        shape(recorder, prDrawGeometryRect(PrRect{float(i % 8), float(i / 8), float(i % 8) + 1, float(i / 8) + 1}),
            PrDrawPaint{.color = kBlack});
    prDrawPop(recorder);
    prDrawFilterRelease(moved.filter);
    const PrDrawPicture* inner = prDrawRecorderFinish(recorder);
    PrDrawFilterNode tinted[2] = {nodeOf(PrDrawFilterKind_ColorMatrix), nodeOf(PrDrawFilterKind_Offset, 0)};
    for (uint32_t i = 0; i < 4; ++i)
        tinted[0].matrix.m[i][i] = 0.5f;
    tinted[1].offset = PrVec2{1, 0};
    PrDrawLayer tinting = prDrawLayerDefault();
    tinting.knockout = true;
    tinting.filter = filterOf(tinted, 2);
    PrUVec2 extent{40, 32};
    CpuRenderer reused;
    // Each frame's picture is a new one around the same inner picture.
    for (uint32_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        prDrawRecorderBegin(recorder);
        prDrawPushLayer(recorder, &tinting);
        shape(recorder, prDrawGeometryRect(PrRect{20, 4, 28, 12}), PrDrawPaint{.color = kBlue});
        prDrawPop(recorder);
        prDrawEmbed(recorder, inner, PrDVec2{2, 20});
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        Array<uint8_t> pixels = reused.render(PrDrawPlay{.picture = picture}, extent);
        CHECK(differenceOf(pixels, render(picture, PrDrawPlanReferenceFlag_Replan, extent)).worst == 0);
        prDrawPictureRelease(picture);
    }
    prDrawFilterRelease(tinting.filter);
    prDrawPictureRelease(inner);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a run beneath a later run's opaque fill draws only what the fill leaves") {
    // Two scroll scopes, whose contents plan segments of their own: the second's opaque fill covers the top half of the
    // first's, which is drawn below it alone, and a translucent shape over it reads nothing beneath it.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPushScroll(recorder, 3, PrRect{});
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 256, 256}), PrDrawPaint{.color = kRed});
    shape(recorder, prDrawGeometryRect(PrRect{8, 8, 40, 40}), PrDrawPaint{.color = kBlue});
    prDrawPop(recorder);
    prDrawPushScroll(recorder, 4, PrRect{});
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 256, 128}), PrDrawPaint{.color = kBlack});
    shape(recorder, prDrawGeometryRect(PrRect{16, 16, 64, 64}), PrDrawPaint{.color = PrColor{1, 1, 1, 0.5f}});
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{256, 256};
    CpuRenderer renderer;
    PrDrawStats stats{};
    Array<uint8_t> pixels = renderer.render(picture, extent, nullptr, &stats);
    CHECK(stats.plan.occluded != 0);
    CHECK(differenceOf(pixels, render(picture, PrDrawPlanReferenceFlag_Boxes, extent)).worst == 0);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a scroll scope under a clip shape, embedded away from the origin, draws under the shape where it lies") {
    // A scroll scope under a rounded clip, in a picture embedded away from the origin, under the clip's shape moved
    // with the picture.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrCorner round = prCornerRound(PrVec2{8, 8});
    PrDrawClip shaped{.geometry = prDrawGeometryCornerRect(PrCornerRect{{0, 0, 40, 30}, {round, round, round, round}})};
    prDrawPushClip(recorder, shaped);
    prDrawPushScroll(recorder, 5, PrRect{0, 0, 0, 60});
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 40, 60}), PrDrawPaint{.color = kBlue});
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* inner = prDrawRecorderFinish(recorder);
    PrUVec2 extent{64, 48};
    CpuRenderer reused;
    // Each frame's picture is a new one around the same inner picture.
    for (uint32_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        prDrawRecorderBegin(recorder);
        prDrawEmbed(recorder, inner, PrDVec2{12, 9});
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        Array<uint8_t> pixels = reused.render(PrDrawPlay{.picture = picture}, extent);
        CHECK(differenceOf(pixels, render(picture, PrDrawPlanReferenceFlag_Replan, extent)).worst == 0);
        prDrawPictureRelease(picture);
    }
    prDrawPictureRelease(inner);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a keyed layer in an embedded picture draws beneath what follows it, frame after frame") {
    // A keyed layer under a fill, in a picture that each frame embeds anew.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawLayer keyed = prDrawLayerDefault();
    keyed.key = 1;
    keyed.opacity = 0.5f;
    prDrawPushLayer(recorder, &keyed);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 20, 20}), PrDrawPaint{.color = kRed});
    prDrawPop(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{10, 10, 30, 30}), PrDrawPaint{.color = kBlue});
    const PrDrawPicture* inner = prDrawRecorderFinish(recorder);
    PrUVec2 extent{48, 40};
    CpuRenderer reused;
    for (uint32_t i = 0; i < 3; ++i) {
        CAPTURE(i);
        prDrawRecorderBegin(recorder);
        prDrawEmbed(recorder, inner, PrDVec2{6, 4});
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        Array<uint8_t> pixels = reused.render(PrDrawPlay{.picture = picture}, extent);
        CHECK(differenceOf(pixels, render(picture, PrDrawPlanReferenceFlag_Replan, extent)).worst == 0);
        prDrawPictureRelease(picture);
    }
    prDrawPictureRelease(inner);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a layer's kept surface, animated by overrides, renders what plans made anew render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    AnimatedScene scene(recorder);
    PrUVec2 extent{96, 64};
    CpuRenderer retained;
    CpuRenderer fresh(PrDrawPlanReferenceFlag_Replan);
    struct Step {
        float opacity;
        PrDVec2 by;
    };
    const Step steps[] = {{0.5f, {0, 0}}, {0.6f, {0, 0}}, {0.7f, {0, 0}}, {0.8f, {6, -2}}, {0.4f, {6.5, 1}}, {1, {0, 0}}};
    for (const Step& step : steps) {
        CAPTURE(step.opacity);
        Array<uint8_t> pixels = retained.render(scene.play(step.opacity, step.by), extent);
        CHECK(differenceOf(pixels, fresh.render(scene.play(step.opacity, step.by), extent)).worst == 0);
    }
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a corner that reaches past the middle of its sides draws Solid only inside its curve") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrCornerRect shape{PrRect{4, 4, 364, 264}, {}};
    shape.corners[PrRectCorner_TopRight] = prCornerRound(PrVec2{146, 260});
    PrDrawGeometry geometry = prDrawGeometryCornerRect(shape);
    prDrawShape(recorder, geometry, PrDrawPaint{.color = kBlack});
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    const PrUVec2 extent{368, 268};
    Difference d = differenceOf(render(picture, 0, extent), render(picture, PrDrawPlanReferenceFlag_Boxes, extent));
    CHECK(d.worst <= 1);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("the planner's layer effects render what their references render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordEffects(recorder);
    PrUVec2 extent{192, 160};
    Array<uint8_t> optimized = render(picture, 0, extent);
    // The reference blurs at full resolution, steps every node, and draws every layer into a surface.
    Array<uint8_t> reference = render(picture,
        PrDrawPlanReferenceFlag_Layers | PrDrawPlanReferenceFlag_Filters | PrDrawPlanReferenceFlag_Boxes, extent);
    Difference d = differenceOf(optimized, reference);
    // A blur halved and expanded approximates the Gaussian to within a few levels.
    CHECK(d.worst <= 12);
    CHECK(d.differing < 64);
    uint32_t inked = 0;
    for (uint32_t i = 3; i < optimized.count(); i += 4)
        inked += optimized[i] != 0 ? 1 : 0;
    CHECK(inked > 20000);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a filter moves a layer's contents") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawFilterNode offset = nodeOf(PrDrawFilterKind_Offset);
    offset.offset = PrVec2{3, 0};
    PrDrawLayer layer = prDrawLayerDefault();
    layer.filter = filterOf(offset);
    const PrDrawPicture* picture = filtered(recorder, layer, PrRect{0, 0, 2, 1}, kBlack);
    PrUVec2 extent{6, 1};
    CHECK(alphaRow(render(picture, 0, extent), extent, 0) == "0 0 0 255 255 0");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a drop shadow falls under its source, moved and tinted") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawFilterNode shadow = nodeOf(PrDrawFilterKind_Shadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {4, 0}, .sigma = {0, 0}, .color = PrColor{0, 0, 1, 1}};
    PrDrawLayer layer = prDrawLayerDefault();
    layer.filter = filterOf(shadow);
    const PrDrawPicture* picture = filtered(recorder, layer, PrRect{5, 0, 10, 10}, PrColor{1, 0, 0, 1});
    PrUVec2 extent{20, 10};
    const PrDrawPlanReferenceFlags references[] = {0, PrDrawPlanReferenceFlag_Filters};
    for (PrDrawPlanReferenceFlags reference : references) {
        CAPTURE(reference);
        Array<uint8_t> pixels = render(picture, reference, extent);
        CHECK(alphaRow(pixels, extent, 5) == "0 0 0 0 0 255 255 255 255 255 255 255 255 255 0 0 0 0 0 0");
        CHECK(pixel(pixels, extent, 7, 5) == "255 0 0 255");
        CHECK(pixel(pixels, extent, 12, 5) == "0 0 255 255");
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a wide blur halves and expands, keeping its weight and its symmetry") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawLayer layer = prDrawLayerDefault();
    PrDrawFilterNode blur = blurOf(12);
    layer.filter = filterOf(blur);
    const PrDrawPicture* picture = filtered(recorder, layer, PrRect{48, 48, 80, 80}, kBlack);
    PrUVec2 extent{128, 128};
    Array<uint8_t> reduced = render(picture, 0, extent);
    Array<uint8_t> full = render(picture, PrDrawPlanReferenceFlag_Filters, extent);
    double sumReduced = 0;
    double sumFull = 0;
    for (uint32_t i = 3; i < reduced.count(); i += 4) {
        sumReduced += reduced[i];
        sumFull += full[i];
    }
    CHECK(sumReduced == doctest::Approx(sumFull).epsilon(0.01));
    CHECK(differenceOf(reduced, full).worst <= 6);
    // The blur is symmetric about the square's center.
    for (uint32_t x = 30; x < 64; x += 5)
        CHECK(reduced[(64 * 128 + x) * 4 + 3] == reduced[(64 * 128 + 127 - x) * 4 + 3]);
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a layer's last color matrix folds into its composite") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawFilterNode nodes[2] = {blurOf(1), nodeOf(PrDrawFilterKind_ColorMatrix, 0)};
    nodes[1].matrix = prDrawColorMatrixHueRotate(2);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.filter = filterOf(nodes, 2);
    const PrDrawPicture* picture = filtered(recorder, layer, PrRect{4, 4, 20, 20}, PrColor{0.9f, 0.3f, 0.1f, 1});
    PrUVec2 extent{24, 24};
    Array<uint8_t> folded = render(picture, 0, extent);
    Array<uint8_t> stepped = render(picture, PrDrawPlanReferenceFlag_Filters, extent);
    CHECK(differenceOf(folded, stepped).worst <= 2);
    CHECK(pixel(folded, extent, 12, 12) != "0 0 0 0");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a layer in sRGB-linear composites onto what lies beneath in linear light") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 3, 1}), PrDrawPaint{.color = kBlack});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.space = PrColorSpace_SrgbLinear;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 1, 1}), PrDrawPaint{.color = PrColor{1, 1, 1, 0.5f}});
    prDrawPop(recorder);
    // With opacity, the layer's result is halved before it composites.
    layer.opacity = 0.5f;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{1, 0, 2, 1}), PrDrawPaint{.color = kWhite});
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{3, 1};
    Array<uint8_t> pixels = render(picture, 0, extent);
    // Half of white over black is 0.5 in linear light, which is 188 in sRGB.
    CHECK(pixel(pixels, extent, 0, 0) == "188 188 188 255");
    CHECK(pixel(pixels, extent, 1, 0) == "188 188 188 255");
    CHECK(pixel(pixels, extent, 2, 0) == "0 0 0 255");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("knockout lets each child replace those before it") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.knockout = true;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 2, 1}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{1, 0, 3, 1}), PrDrawPaint{.color = PrColor{0, 0, 1, 0.5f}});
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{3, 1};
    Array<uint8_t> pixels = render(picture, 0, extent);
    CHECK(pixel(pixels, extent, 0, 0) == "255 0 0 255");
    CHECK(pixel(pixels, extent, 1, 0) == "0 0 128 128");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a mask multiplies the layer's result by its value") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawColorStop stops[] = {
        {.offset = 0, .color = kWhite},
        {.offset = 0.5f, .color = kWhite},
        {.offset = 0.5f, .color = PrColor{1, 1, 1, 0}},
        {.offset = 1, .color = PrColor{1, 1, 1, 0}},
    };
    PrDrawMask mask{.brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{2, 0}, stops, 4), .mode = PrDrawMaskMode_Alpha};
    PrUVec2 extent{2, 1};
    const bool inverts[] = {false, true};
    for (bool invert : inverts) {
        mask.invert = invert;
        PrDrawLayer layer = prDrawLayerDefault();
        layer.mask = &mask;
        const PrDrawPicture* picture = filtered(recorder, layer, PrRect{0, 0, 2, 1}, kBlack);
        CHECK(alphaRow(render(picture, 0, extent), extent, 0) == (invert ? "0 255" : "255 0"));
        prDrawPictureRelease(picture);
    }
    // A luminance mask of white keeps all, and of black none.
    PrDrawColorStop shades[] = {{.offset = 0, .color = kWhite}, {.offset = 1, .color = kBlack}};
    mask = PrDrawMask{
        .brush = prDrawBrushLinear(PrVec2{0.5f, 0}, PrVec2{1.5f, 0}, shades, 2),
        .mode = PrDrawMaskMode_Luminance,
    };
    PrDrawLayer layer = prDrawLayerDefault();
    layer.mask = &mask;
    const PrDrawPicture* picture = filtered(recorder, layer, PrRect{0, 0, 2, 1}, kBlack);
    CHECK(alphaRow(render(picture, 0, extent), extent, 0) == "255 0");
    prDrawPictureRelease(picture);
    // Of mid gray: half, or a fifth in linear light, and inverted, what is left.
    const PrColor gray{0.5f, 0.5f, 0.5f, 1};
    PrDrawColorStop grays[] = {{.offset = 0, .color = gray}, {.offset = 1, .color = gray}};
    mask.brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{2, 0}, grays, 2);
    struct Case {
        PrColorSpace space;
        bool invert;
        const char* alphas;
    };
    const Case cases[] = {
        {PrColorSpace_Srgb, false, "128 128"},
        {PrColorSpace_Srgb, true, "127 127"},
        {PrColorSpace_SrgbLinear, false, "55 55"},
        {PrColorSpace_SrgbLinear, true, "200 200"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.alphas);
        mask.space = c.space;
        mask.invert = c.invert;
        picture = filtered(recorder, layer, PrRect{0, 0, 2, 1}, kBlack);
        CHECK(alphaRow(render(picture, 0, extent), extent, 0) == c.alphas);
        prDrawPictureRelease(picture);
    }
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("an isolated layer composites over its backdrop, and one that is not draws its contents over it") {
    // Over blue, a layer at half opacity whose backdrop is what lies beneath, unchanged, holds red that multiplies.
    // Isolated, the red multiplies nothing, and the layer is red over the blue; not isolated, the red multiplies the
    // blue to black, and the layer is black over the blue.
    auto draw = [](bool isolated) {
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(recorder);
        shape(recorder, prDrawGeometryRect(PrRect{0, 0, 2, 1}), PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
        PrDrawFilterNode copy = nodeOf(PrDrawFilterKind_ComponentTransfer, PrDrawFilterInput_Backdrop);
        copy.space = PrColorSpace_Srgb;
        PrDrawLayer layer = prDrawLayerDefault();
        layer.bounds = PrRect{0, 0, 2, 1};
        layer.opacity = 0.5f;
        layer.isolated = isolated;
        layer.backdrop = filterOf(copy);
        prDrawPushLayer(recorder, &layer);
        shape(recorder, prDrawGeometryRect(PrRect{0, 0, 2, 1}),
            PrDrawPaint{.color = PrColor{1, 0, 0, 1}, .blendMode = PrDrawBlendMode_Multiply});
        prDrawPop(recorder);
        prDrawFilterRelease(layer.backdrop);
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        prDrawRecorderDestroy(recorder);
        PrUVec2 extent{2, 1};
        String drawn = pixel(render(picture, 0, extent), extent, 1, 0);
        prDrawPictureRelease(picture);
        return drawn;
    };
    CHECK(draw(true) == "128 0 127 255");
    CHECK(draw(false) == "0 0 127 255");
}

TEST_CASE("a backdrop reads what lies beneath the render") {
    // A backdrop over the whole render that inverts what lies beneath turns red cyan, and the layer composites over
    // what the render holds, which is nothing.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix, PrDrawFilterInput_Backdrop);
    const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
    for (uint32_t i = 0; i < 20; ++i)
        invert.matrix.m[i / 5][i % 5] = matrix[i];
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{0, 0, 4, 1};
    layer.backdrop = filterOf(invert);
    const PrDrawPicture* picture = filtered(recorder, layer, PrRect{0, 0, 0, 0}, kBlack);
    PrUVec2 extent{4, 1};
    CpuRenderer r;
    PrDrawBeneath color{.kind = PrDrawBeneathKind_Color, .color = PrColor{1, 0, 0, 1}};
    CHECK(pixel(r.render(picture, extent, &color), extent, 3, 0) == "0 255 255 255");
    // A texture beneath: red on the left, transparent on the right, whose texel (0, 0) is the render's (-1, 0).
    const uint8_t texels[5 * 4] = {0, 0, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0};
    PrGpuTexture texture = r.texture(PrPixelView{texels, 20, {5, 1}});
    PrDrawBeneath textured{.kind = PrDrawBeneathKind_Texture, .texture = texture, .extent = {5, 1}, .origin = {1, 0}};
    Array<uint8_t> pixels = r.render(picture, extent, &textured);
    CHECK(pixel(pixels, extent, 0, 0) == "0 255 255 255");
    CHECK(pixel(pixels, extent, 3, 0) == "0 0 0 0");
    prGpuTextureRelease(r.device, texture);
    // A host that draws what lies beneath, red on the left half, into a pass of the renderer's.
    PrDrawBeneath drawn{
        .kind = PrDrawBeneathKind_Draw,
        .draw = [](void* PR_NULLABLE, PrGpuPass* pass, PrIRect area) {
            static PrIRect drawnArea;
            drawnArea = area;
            prGpuPassNativeDraw(pass, PrGpuNativeTargetKind_Pixels, [](void* PR_NULLABLE context,
                const PrGpuNativeTarget* native) {
                    const PrIRect& a = *static_cast<const PrIRect*>(context);
                    const PrPixels& p = native->pixels.pixels;
                    for (int32_t x = a.left; x < a.right && x < 2; ++x) {
                        uint8_t* at = p.data + size_t(x - a.left) * 4;
                        at[0] = 255;
                        at[3] = 255;
                    }
                }, &drawnArea);
        },
    };
    pixels = r.render(picture, extent, &drawn);
    CHECK(pixel(pixels, extent, 0, 0) == "0 255 255 255");
    CHECK(pixel(pixels, extent, 1, 0) == "0 255 255 255");
    CHECK(pixel(pixels, extent, 3, 0) == "0 0 0 0");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a backdrop in a scroll scope's content leaves the runs before it beneath it") {
    // Red beneath a backdrop that inverts it to cyan, in a scroll scope whose content is planned past what shows: the
    // read ends the pass that the red is in, whose runs the content's runs must not draw again over the backdrop.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix, PrDrawFilterInput_Backdrop);
    const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
    for (uint32_t i = 0; i < 20; ++i)
        invert.matrix.m[i / 5][i % 5] = matrix[i];
    // Pictures of many shapes, each a run: blue on the right, then red.
    const PrDrawPicture* parts[2];
    for (uint32_t i = 0; i < 2; ++i) {
        prDrawRecorderBegin(recorder);
        for (uint32_t j = 0; j < 64; ++j) {
            PrRect rect = i == 0 ? PrRect{3, 0, 4, 1} : PrRect{0, 0, 3, 1};
            shape(recorder, prDrawGeometryRect(rect), PrDrawPaint{.color = i == 0 ? PrColor{0, 0, 1, 1} : PrColor{1, 0, 0, 1}});
        }
        parts[i] = prDrawRecorderFinish(recorder);
    }
    prDrawRecorderBegin(recorder);
    for (const PrDrawPicture* part : parts)
        prDrawEmbed(recorder, part, PrDVec2{0, 0});
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 4, 1})});
    prDrawPushScroll(recorder, 1, PrRect{});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{0, 0, 4, 1};
    layer.backdrop = filterOf(invert);
    prDrawPushLayer(recorder, &layer);
    prDrawPop(recorder);
    prDrawFilterRelease(layer.backdrop);
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{4, 1};
    CpuRenderer r;
    CHECK(pixel(r.render(picture, extent), extent, 2, 0) == "0 255 255 255");
    prDrawPictureRelease(picture);
    for (const PrDrawPicture* part : parts)
        prDrawPictureRelease(part);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a keyed layer that plays with no effect leaves what blends inside it to blend with what lies beneath") {
    // Yellow blends by difference over red, inside a keyed layer: green, as if there were no layer.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 4, 1}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    PrDrawLayer keyed = prDrawLayerDefault();
    keyed.key = 1;
    prDrawPushLayer(recorder, &keyed);
    PrDrawLayer blended = prDrawLayerDefault();
    blended.blendMode = PrDrawBlendMode_Difference;
    prDrawPushLayer(recorder, &blended);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 4, 1}), PrDrawPaint{.color = PrColor{1, 1, 0, 1}});
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{4, 1};
    CpuRenderer r;
    CHECK(pixel(r.render(picture, extent), extent, 1, 0) == "0 255 0 255");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a layer draws what a keyed layer inside it that the play moves draws past its recorded bounds") {
    // A keyed layer inside another, each bounded by what it holds: one pixel, which the inner one's value moves right.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawLayer outer = prDrawLayerDefault();
    outer.key = 1;
    prDrawPushLayer(recorder, &outer);
    PrDrawLayer inner = prDrawLayerDefault();
    inner.key = 2;
    prDrawPushLayer(recorder, &inner);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 1, 1}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    prDrawPop(recorder);
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrDrawValue moved{
        .key = 2,
        .flags = PrDrawValueFlag_Transform,
        .transform = {.affine = PrDAffine2{1, 0, 0, 1, 2, 0}},
    };
    PrUVec2 extent{4, 1};
    CpuRenderer r;
    Array<uint8_t> pixels = r.render(PrDrawPlay{.picture = picture, .values = &moved, .valueCount = 1}, extent);
    CHECK(pixel(pixels, extent, 0, 0) == "0 0 0 0");
    CHECK(pixel(pixels, extent, 2, 0) == "255 0 0 255");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a backdrop inside an isolated layer reads what lies beneath it, unless the layer is a backdrop root") {
    // Red lies beneath the left half. A backdrop that moves what it reads to the right finds it through the layer.
    PrDrawFilterNode offset = nodeOf(PrDrawFilterKind_Offset, PrDrawFilterInput_Backdrop);
    offset.offset = PrVec2{16, 0};
    const PrDrawFilter* filter = filterOf(offset);
    PrDrawLayer inner = prDrawLayerDefault();
    inner.bounds = PrRect{0, 0, 32, 32};
    inner.backdrop = filter;
    const PrDrawBlendMode blends[] = {PrDrawBlendMode_Multiply, PrDrawBlendMode_Normal};
    const bool roots[] = {false, true};
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrUVec2 extent{32, 32};
    for (PrDrawBlendMode blend : blends) {
        CAPTURE(int(blend));
        for (bool root : roots) {
            CAPTURE(root);
            prDrawRecorderBegin(recorder);
            shape(recorder, prDrawGeometryRect(PrRect{0, 0, 16, 32}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
            PrDrawLayer isolated = prDrawLayerDefault();
            isolated.isolated = true;
            isolated.backdropRoot = root;
            prDrawPushLayer(recorder, &isolated);
            shape(recorder, prDrawGeometryRect(PrRect{0, 16, 16, 32}),
                PrDrawPaint{.color = PrColor{0, 1, 0, 1}, .blendMode = blend});
            prDrawPushLayer(recorder, &inner);
            prDrawPop(recorder);
            prDrawPop(recorder);
            const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
            const PrDrawPlanReferenceFlags references[] = {0, PrDrawPlanReferenceFlag_Layers};
            for (PrDrawPlanReferenceFlags reference : references) {
                CAPTURE(reference);
                Array<uint8_t> pixels = render(picture, reference, extent);
                // A backdrop root's backdrop reads only what the layer drew.
                CHECK(pixel(pixels, extent, 24, 8) == (root ? "0 0 0 0" : "255 0 0 255"));
                CHECK(pixel(pixels, extent, 24, 24) == "0 255 0 255");
                CHECK(pixel(pixels, extent, 8, 8) == "255 0 0 255");
                CHECK(pixel(pixels, extent, 8, 24) == "0 255 0 255");
            }
            prDrawPictureRelease(picture);
        }
    }
    prDrawFilterRelease(filter);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("an operator is bounded to the shape, and the coverage mixes its result with the destination") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordOperators(recorder);
    PrUVec2 extent{8, 4};
    const PrDrawPlanReferenceFlags references[] = {0, PrDrawPlanReferenceFlag_Paths};
    for (PrDrawPlanReferenceFlags reference : references) {
        CAPTURE(reference);
        Array<uint8_t> pixels = render(picture, reference, extent);
        CHECK(pixel(pixels, extent, 0, 1) == "128 0 127 255");
        CHECK(pixel(pixels, extent, 1, 1) == "255 0 0 255");
        CHECK(pixel(pixels, extent, 3, 1) == "0 0 255 255");
        CHECK(pixel(pixels, extent, 5, 1) == "0 0 0 0");
        CHECK(pixel(pixels, extent, 6, 1) == "0 0 127 127");
        CHECK(pixel(pixels, extent, 7, 1) == "0 0 255 255");
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a layer cuts its contents at its bounds, rounded out to whole pixels") {
    // Overlapping fills that reach past the bounds of a translucent layer, which draws them into a surface.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{0, 0, 4.5f, 2};
    layer.opacity = 0.6f;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 8, 2}), PrDrawPaint{.color = kWhite});
    shape(recorder, prDrawGeometryRect(PrRect{2, 0, 8, 2}), PrDrawPaint{.color = kWhite});
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{8, 2};
    Array<uint8_t> pixels = render(picture, 0, extent);
    // The pixel that the bounds cover in part takes the layer's result whole.
    CHECK(pixel(pixels, extent, 3, 1) == "153 153 153 153");
    CHECK(pixel(pixels, extent, 4, 1) == "153 153 153 153");
    CHECK(pixel(pixels, extent, 5, 1) == "0 0 0 0");
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a backdrop draws only within its layer's bounds") {
    // Red then blue beneath a blurred backdrop over the red and a pixel of the blue.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 5, 4}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{5, 0, 16, 4}), PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{0, 0, 6, 4};
    PrDrawFilterNode blur = blurOf(2);
    blur.blur.edge = PrImageEdgeMode_Duplicate;
    layer.backdrop = filterOf(blur);
    prDrawPushLayer(recorder, &layer);
    prDrawPop(recorder);
    prDrawFilterRelease(layer.backdrop);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{16, 4};
    const PrDrawPlanReferenceFlags references[] = {0, PrDrawPlanReferenceFlag_Layers};
    for (PrDrawPlanReferenceFlags reference : references) {
        CAPTURE(reference);
        Array<uint8_t> pixels = render(picture, reference, extent);
        // The blur mixes the colors within the bounds, and leaves the blue past them as it is.
        CHECK(pixels[(1 * extent.x + 4) * 4 + 2] > 0);
        CHECK(pixel(pixels, extent, 6, 1) == "0 0 255 255");
        CHECK(pixel(pixels, extent, 7, 1) == "0 0 255 255");
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("what draws before a backdrop stays drawn outside the clips around the backdrop") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordBackdrops(recorder);
    PrUVec2 extent{64, 32};
    const PrDrawPlanReferenceFlags references[] = {0, PrDrawPlanReferenceFlag_Layers};
    for (PrDrawPlanReferenceFlags reference : references) {
        CAPTURE(reference);
        Array<uint8_t> pixels = render(picture, reference, extent);
        // The background stays around the backdrops, and each backdrop inverts it.
        const char* red = "219 51 46 255";
        const char* inverted = "36 204 209 255";
        CHECK(pixel(pixels, extent, 1, 1) == red);
        CHECK(pixel(pixels, extent, 32, 16) == red);
        CHECK(pixel(pixels, extent, 62, 30) == red);
        CHECK(pixel(pixels, extent, 16, 16) == inverted);
        CHECK(pixel(pixels, extent, 48, 16) == inverted);
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a projected layer whose matrix is affine draws as its contents under that transform") {
    PrAffine2 t = prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{16, 16}));
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrDrawTransform transform{.affine = prDAffine2FromAffine2(t)};
    prDrawPushTransform(recorder, transform);
    shape(recorder, prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{10, 6}), PrDrawPaint{.color = kBlack});
    prDrawPop(recorder);
    const PrDrawPicture* flat = prDrawRecorderFinish(recorder);
    prDrawRecorderBegin(recorder);
    PrMatrix4 m = prMatrix4FromAffine2(t);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{-12, -12, 12, 12};
    layer.projection = &m;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{10, 6}), PrDrawPaint{.color = kBlack});
    prDrawPop(recorder);
    const PrDrawPicture* projected = prDrawRecorderFinish(recorder);
    PrUVec2 extent{32, 32};
    Array<uint8_t> a = render(flat, 0, extent);
    Array<uint8_t> b = render(projected, 0, extent);
    // The content is resampled once, bilinearly, so it agrees within that resampling's error along its edge.
    CHECK(differenceOf(a, b).worst <= 64);
    CHECK(pixel(b, extent, 16, 16) == "0 0 0 255");
    prDrawPictureRelease(flat);
    prDrawPictureRelease(projected);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("a projected layer tilted back is narrower at its far edge") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrMatrix4 seen = tiltedPlane(0.8f, 60, PrVec2{20, 20});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{-16, -16, 16, 16};
    layer.projection = &seen;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{-16, -16, 16, 16}), PrDrawPaint{.color = kBlack});
    prDrawPop(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    PrUVec2 extent{40, 40};
    Array<uint8_t> pixels = render(picture, 0, extent);
    auto widthOf = [&](uint32_t y) {
        uint32_t count = 0;
        for (uint32_t x = 0; x < 40; ++x)
            count += pixels[(y * 40 + x) * 4 + 3] > 128 ? 1 : 0;
        return count;
    };
    uint32_t top = 0;
    while (top < 40 && widthOf(top) == 0)
        ++top;
    uint32_t bottom = 39;
    while (bottom > 0 && widthOf(bottom) == 0)
        --bottom;
    REQUIRE(top < bottom);
    CHECK(widthOf(top + 1) < widthOf(bottom - 1));
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("lighter adds without a limit of its own, which an 8-bit target clips and a half-float target keeps") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordAdds(recorder, PrDrawComposite_Lighter);
    const PrUVec2 extent{32, 8};
    CpuRenderer r;
    PrDrawPlay play{.picture = picture};
    // Each draw adds (0.5, 0.25, 0, 0.5), rounded to 8 bits, reading nothing.
    Array<uint8_t> narrow = r.render(play, extent);
    CHECK(destinationReads(*prDrawFramePlan(r.frame)) == 0);
    CHECK(pixel(narrow, extent, 4, 4) == "255 192 0 255");
    CHECK(pixel(narrow, extent, 12, 4) == "128 64 0 128");
    CHECK(pixel(narrow, extent, 20, 4) == "255 255 255 255");
    CHECK(pixel(narrow, extent, 28, 4) == "192 192 0 255");
    // A half-float target keeps the sums, alpha included, and the layers' colors beyond one.
    Array<uint8_t> wide = r.render(play, extent, nullptr, nullptr, PrPixelFormat_RgbaF16);
    CHECK(destinationReads(*prDrawFramePlan(r.frame)) == 0);
    PrColor summed = halfPixel(wide, extent, 4, 4);
    CHECK(summed.r == doctest::Approx(1.5f).epsilon(0.01));
    CHECK(summed.g == doctest::Approx(0.75f).epsilon(0.01));
    CHECK(summed.a == doctest::Approx(1.5f).epsilon(0.01));
    PrColor layers = halfPixel(wide, extent, 20, 4);
    CHECK(layers.r == doctest::Approx(2).epsilon(0.01));
    CHECK(layers.a == doctest::Approx(1).epsilon(0.01));
    PrColor opaque = halfPixel(wide, extent, 28, 4);
    CHECK(opaque.r == doctest::Approx(0.75f).epsilon(0.01));
    CHECK(opaque.a == doctest::Approx(2).epsilon(0.01));
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("plus-lighter limits its sums at one, adding in 8 bits and reading the destination in half floats") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordAdds(recorder, PrDrawComposite_PlusLighter);
    const PrUVec2 extent{32, 8};
    CpuRenderer r;
    PrDrawPlay play{.picture = picture};
    // An 8-bit surface's clip is plus-lighter's limit, so it adds as lighter does.
    Array<uint8_t> narrow = r.render(play, extent);
    CHECK(destinationReads(*prDrawFramePlan(r.frame)) == 0);
    CHECK(pixel(narrow, extent, 4, 4) == "255 192 0 255");
    CHECK(pixel(narrow, extent, 12, 4) == "128 64 0 128");
    CHECK(pixel(narrow, extent, 20, 4) == "255 255 255 255");
    CHECK(pixel(narrow, extent, 28, 4) == "192 192 0 255");
    Array<uint8_t> wide = r.render(play, extent, nullptr, nullptr, PrPixelFormat_RgbaF16);
    CHECK(destinationReads(*prDrawFramePlan(r.frame)) > 0);
    PrColor summed = halfPixel(wide, extent, 4, 4);
    CHECK(summed.r == doctest::Approx(1).epsilon(0.01));
    CHECK(summed.g == doctest::Approx(0.75f).epsilon(0.01));
    CHECK(summed.a == doctest::Approx(1).epsilon(0.01));
    PrColor layers = halfPixel(wide, extent, 20, 4);
    CHECK(layers.r == doctest::Approx(1).epsilon(0.01));
    CHECK(layers.a == doctest::Approx(1).epsilon(0.01));
    PrColor opaque = halfPixel(wide, extent, 28, 4);
    CHECK(opaque.r == doctest::Approx(0.75f).epsilon(0.01));
    CHECK(opaque.a == doctest::Approx(1).epsilon(0.01));
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("colors beyond one stay unclamped until a surface stores them") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordExtended(recorder);
    const PrUVec2 extent{16, 8};
    CpuRenderer r;
    PrDrawPlay play{.picture = picture};
    // The 8-bit target clips the premultiplied color as it stores it, not the color before alpha applies.
    Array<uint8_t> narrow = r.render(play, extent);
    CHECK(pixel(narrow, extent, 4, 4) == "255 0 0 128");
    // A half-float target and its layer keep them.
    Array<uint8_t> wide = r.render(play, extent, nullptr, nullptr, PrPixelFormat_RgbaF16);
    PrColor direct = halfPixel(wide, extent, 4, 4);
    CHECK(direct.r == doctest::Approx(1).epsilon(0.01));
    CHECK(direct.a == doctest::Approx(0.5f).epsilon(0.01));
    PrColor layered = halfPixel(wide, extent, 12, 4);
    CHECK(layered.r == doctest::Approx(1.5f).epsilon(0.01));
    CHECK(layered.g == doctest::Approx(0.25f).epsilon(0.01));
    CHECK(layered.a == doctest::Approx(0.5f).epsilon(0.01));
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("cubic sampling stays within the texels that it reads, without clipping a texture beyond one") {
    CpuRenderer r;
    Array<PrFloat16> texels = hdrTexels();
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(r.device, &desc, &texture) == PrStatus_Ok);
    prGpuTextureWrite(r.device, texture, PrIVec2{0, 0},
        PrPixelView{reinterpret_cast<const uint8_t*>(texels.data()), 4 * sizeof(PrFloat16) * 4, {4, 4}});
    PrTextureView view = prTextureViewWhole(r.device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(r.device, &view, 0);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordCubic(recorder, handle);
    const PrUVec2 extent{32, 8};
    Array<uint8_t> wide = r.render(PrDrawPlay{.picture = picture}, extent, nullptr, nullptr, PrPixelFormat_RgbaF16);
    // Within each half, the texels are alike, and the cubic is what they hold.
    PrColor bright = halfPixel(wide, extent, 2, 4);
    CHECK(bright.r == doctest::Approx(2).epsilon(0.01));
    CHECK(bright.a == doctest::Approx(1).epsilon(0.01));
    PrColor green = halfPixel(wide, extent, 29, 4);
    CHECK(green.g == doctest::Approx(1).epsilon(0.01));
    CHECK(green.r == doctest::Approx(0).epsilon(0.01));
    // Across the edge, no channel rings past the range of the texels.
    for (uint32_t x = 0; x < extent.x; ++x) {
        PrColor c = halfPixel(wide, extent, x, 4);
        CHECK(c.r >= 0);
        CHECK(c.r <= 2.002f);
        CHECK(c.g >= 0);
        CHECK(c.g <= 2.002f);
        CHECK(c.a == doctest::Approx(1).epsilon(0.01));
    }
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    prTextureRelease(handle);
    prGpuTextureRelease(r.device, texture);
}

TEST_CASE("a faded layer renders what its surface would, which an 8-bit surface clips before the layer's opacity") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    // A color past one, and a gradient whose colors are past one, each alone in a layer at half opacity.
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PR_COLOR16(3, 0.5f, 0, 1)},
        {.offset = 1, .color = PR_COLOR16(2, 2, 0, 1)},
    };
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{8, 0}, PrVec2{16, 0}, stops, 2);
    const PrDrawPaint paints[2] = {PrDrawPaint{.color = PR_COLOR16(3, 0.5f, 0, 1)}, PrDrawPaint{.brush = &brush}};
    for (uint32_t i = 0; i < 2; ++i) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        prDrawPushLayer(recorder, &layer);
        shape(recorder, prDrawGeometryRect(PrRect{8 * float(i), 0, 8 * float(i) + 8, 8}), paints[i]);
        prDrawPop(recorder);
    }
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    const PrUVec2 extent{16, 8};
    Array<uint8_t> faded = render(picture, 0, extent);
    Array<uint8_t> surfaces = render(picture, PrDrawPlanReferenceFlag_Layers, extent);
    CHECK(pixel(faded, extent, 4, 4) == "128 64 0 128");
    for (uint32_t x = 8; x < 16; ++x)
        CHECK(pixel(faded, extent, x, 4) == pixel(surfaces, extent, x, 4));
    CHECK(prMemEquals(faded.data(), surfaces.data(), faded.count()));
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

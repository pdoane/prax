// Pictures planned and rendered by the GPU executor on the platform's device, on each binding tier: they render what
// the CPU executor renders, what the planner's references render, and the same again in a steady frame.

#include "pr/array.h"
#include "pr/color_space.h"
#include "pr/draw_cpu.h"
#include "pr/draw_gpu.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/font.h"
#include "pr/format.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/gpu_select.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/texture.h"
#include "pr/time.h"

#include "draw/tests/draw_test_pictures.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/test_files.h"
#include "tools/harness/test_gpu.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace draw_test;
using namespace harness;
using namespace pr;

// A GPU renderer on a device, a frame of it, and a target that it renders into and reads back.
struct GpuRender {
    PrGpuDevice* device;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;
    PrGpuTexture texture{};
    PrUVec2 extent;
    PrPixelFormat format;
    PrDrawGpuTimesFn PR_NULLABLE times = nullptr;   // what the prepares of run() time their work with, if not null
    void* PR_NULLABLE timesContext = nullptr;

    // Renders into a texture of `f`, Rgba8 or RgbaF16, with the executor's reference flags `executorReference`.
    GpuRender(PrGpuDevice* d, PrUVec2 e, PrDrawPlanReferenceFlags reference = 0, PrPixelFormat f = PrPixelFormat_Rgba8,
            PrDrawGpuReferenceFlags executorReference = 0) : device(d), extent(e), format(f) {
        PrDrawExecutor* executor = nullptr;
        PrDrawGpuOptions options{.reference = executorReference};
        REQUIRE(prDrawGpuCreate(device, &options, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, nullptr, &renderer) == PrStatus_Ok);
        prDrawRendererSetReference(renderer, reference);
        frame = prDrawFrameCreate(renderer);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(format), e,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    }

    ~GpuRender() {
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        prGpuTextureRelease(device, texture);
    }

    Array<uint8_t> run(const PrDrawPicture* picture) {
        return run(PrDrawPlay{.picture = picture});
    }

    Array<uint8_t> run(const PrDrawPlay& play) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget target{
            .extent = extent,
            .format = format,
            .commands = commands,
            .times = times,
            .timesContext = timesContext,
        };
        REQUIRE(prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok);
        return render(commands);
    }

    // Prepares the play, and cancels the commands that the prepare recorded into, which a host may do in place of
    // submitting them.
    void cancel(const PrDrawPlay& play) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget target{.extent = extent, .format = format, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok);
        prGpuCommandsCancel(commands);
    }

    // Renders as a host's event loop does, with a frame that does not wait for pipelines: each Pending prepare's
    // commands, into which it recorded nothing, are submitted, and the frame prepared again, until it renders. Counts
    // the Pending prepares in `*pending`.
    Array<uint8_t> runUnwaited(const PrDrawPicture* picture, uint32_t* pending) {
        prDrawFrameSetWaits(frame, false);
        PrDrawPlay play{.picture = picture};
        *pending = 0;
        for (;;) {
            PrGpuCommands* commands = nullptr;
            REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
            PrDrawTarget target{.extent = extent, .format = format, .commands = commands};
            PrStatus status = prDrawFramePrepare(frame, &play, &target);
            if (status != PrStatus_Pending) {
                REQUIRE(status == PrStatus_Ok);
                return render(commands);
            }
            ++*pending;
            // The host's event loop turns before it prepares again, which is where a page compiles the pipelines; the
            // submission, which the test waits for, turns it here.
            gpuSubmitAndWait(commands);
        }
    }

    // Renders the prepared frame into the texture in `commands`, submits them, and reads the texture back.
    Array<uint8_t> render(PrGpuCommands* commands) {
        PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        prDrawFrameRender(frame, pass, PrIVec2{0, 0});
        prGpuPassEnd(pass);
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
        gpuSubmitAndWait(commands);
        const size_t bytes = prPixelFormatSize(format);
        Array<uint8_t> pixels(size_t(extent.x) * extent.y * bytes);
        gpuTextureRead(device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{pixels.data(), size_t(extent.x) * bytes, extent});
        return pixels;
    }

    // Returns the primitives that the last prepare drew with the pipelines whose names start with `prefix`.
    uint32_t primitives(PrStringView prefix) const {
        PrDrawStats stats = prDrawFrameStats(frame);
        uint32_t count = 0;
        for (uint32_t i = 0; i < stats.pipelineCount; ++i) {
            if (prStringStartsWith(stats.pipelines[i].name, prefix))
                count += stats.pipelines[i].primitives;
        }
        return count;
    }

    // Returns the primitives that the last prepare drew by reading the destination, and those that it added.
    uint32_t reads() const {
        return primitives("read");
    }

    // Returns the draws that the last prepare drew by reading the destination.
    uint32_t readDraws() const {
        PrDrawStats stats = prDrawFrameStats(frame);
        uint32_t count = 0;
        for (uint32_t i = 0; i < stats.pipelineCount; ++i) {
            if (prStringStartsWith(stats.pipelines[i].name, "read"))
                count += stats.pipelines[i].draws;
        }
        return count;
    }
    uint32_t adds() const {
        return primitives("add ");
    }
};

// Returns one pixel's bytes of an 8-bit render as "r g b a".
String pixelOf(const Array<uint8_t>& bytes, PrUVec2 extent, uint32_t x, uint32_t y) {
    const uint8_t* p = bytes.data() + (size_t(y) * extent.x + x) * 4;
    return format("{} {} {} {}", p[0], p[1], p[2], p[3]);
}

// Returns the picture rendered by the CPU renderer onto transparent pixels.
Array<uint8_t> renderCpu(const PrDrawPicture* picture, PrUVec2 extent) {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrDrawExecutor* executor = nullptr;
    REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawRendererCreate(executor, nullptr, &renderer) == PrStatus_Ok);
    Array<uint8_t> pixels(size_t(extent.x) * extent.y * 4);
    for (uint8_t& byte : pixels)
        byte = 0;
    PrDrawPlay play{.picture = picture};
    CHECK(prDrawRendererRenderPixels(renderer, &play, PrPixels{pixels.data(), size_t(extent.x) * 4, extent},
        PrPixelFormat_Rgba8) == PrStatus_Ok);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
    return pixels;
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

// Runs `test` with a device of each binding tier that the platform has.
template <typename Test>
void onEachTier(Test test) {
    const bool tiers[] = {false, true};
    REQUIRE(testGpuDevice() != nullptr);
    for (bool slotsOnly : tiers) {
        PrGpuDevice* device = testGpuDevice(slotsOnly);
        if (device == nullptr)
            continue;
        bool bindless = (prGpuDeviceInfo(device).features & PrGpuFeatureFlag_Bindless) != 0;
        if (bindless == slotsOnly)
            continue;
        CAPTURE(bindless);
        test(device);
    }
}

} // namespace

} // namespace pr_impl

using namespace harness;
using namespace pr;
using namespace pr_impl;

// The tests that draw on the platform's GPU, which a run without one skips (harness::gpuTests).
TEST_SUITE_BEGIN("draw gpu" * doctest::skip(!gpuTests()));

TEST_CASE("draw gpu: planned pictures render what the CPU executor renders") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, "NotoSans[wdth,wght].ttf")), 0, nullptr, &font) ==
        PrStatus_Ok);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordFeatures(recorder, font);
    const PrUVec2 extent{128, 184};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        // The two executors run the same plan; analytic coverage differs from rasterized coverage a little along curved
        // edges.
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 8);
        CHECK(d.differing == 0);
        // A steady frame renders the same pixels.
        Array<uint8_t> again = gpu.run(picture);
        CHECK(differenceOf(pixels, again).worst == 0);
        // The planner's references render what its optimizations render, but for the corners of strokes, which the
        // reference flattens into paths.
        GpuRender reference(device, extent,
            PrDrawPlanReferenceFlag_Paths | PrDrawPlanReferenceFlag_Layers | PrDrawPlanReferenceFlag_Boxes);
        Difference r = differenceOf(pixels, reference.run(picture));
        CHECK(r.worst <= 24);
        CHECK(r.differing < 96);
        // Draws that read the destination read snapshots of it alike, as on a device that reads no target.
        GpuRender snapshots(device, extent, 0, PrPixelFormat_Rgba8, PrDrawGpuReferenceFlag_Snapshots);
        CHECK(differenceOf(pixels, snapshots.run(picture)).worst <= 1);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    prFontRelease(font);
}

TEST_CASE("draw gpu: draws divided into boxes render what whole draws and the CPU executor render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordBoxes(recorder);
    const PrUVec2 extent{320, 240};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        GpuRender reference(device, extent, PrDrawPlanReferenceFlag_Boxes);
        // A box limits which pixels a draw changes, never their values.
        CHECK(differenceOf(pixels, reference.run(picture)).worst == 0);
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 8);
        CHECK(d.differing == 0);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: large shapes drawn as slabs render what whole draws render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    prDrawPushTransform(recorder, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{160, 160}))),
    });
    PrDrawGeometry ellipse = prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{150, 100});
    prDrawShape(recorder, ellipse, PrDrawPaint{.color = PrColor{0.8f, 0.1f, 0.1f, 1}});
    prDrawPop(recorder);
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 8;
    PrDrawGeometry circle = prDrawGeometryEllipse(PrVec2{480, 160}, PrVec2{140, 140});
    prDrawShape(recorder, circle, PrDrawPaint{.color = PrColor{0.1f, 0.1f, 0.8f, 0.7f}, .stroke = &stroke});
    PrCornerRect card = prCornerRectRound(PrRect{40, 20, 600, 300}, 24);
    prDrawShape(recorder, prDrawGeometryCornerRect(card), PrDrawPaint{.color = PrColor{0.2f, 0.7f, 0.3f, 0.5f}});
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    const PrUVec2 extent{640, 320};
    onEachTier([&](PrGpuDevice* device) {
        GpuRender slabs(device, extent);
        GpuRender whole(device, extent, 0, PrPixelFormat_Rgba8, PrDrawGpuReferenceFlag_Whole);
        CHECK(differenceOf(slabs.run(picture), whole.run(picture)).worst <= 1);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: turned shapes divided into boxes render what whole draws and the CPU executor render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordTurned(recorder);
    const PrUVec2 extent{240, 180};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        // A whole draw interpolates its local space over other corners than its pieces do, a rounding apart.
        GpuRender reference(device, extent, PrDrawPlanReferenceFlag_Boxes);
        CHECK(differenceOf(pixels, reference.run(picture)).worst <= 1);
        // Analytic coverage differs from rasterized coverage a little along the turned edges, and most at the sharp
        // tips where a concave corner meets the rectangle's edges, whose pixels it covers in part.
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 48);
        CHECK(d.differing < 24);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: image brushes whose tiles do not extend render what the CPU executor renders") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordTiles(recorder);
    const PrUVec2 extent{240, 120};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    // Inside each tile, and the gray past its edges, along both axes and along one where the other repeats.
    CHECK(pixelOf(cpu, extent, 32, 42) == "92 126 66 255");
    CHECK(pixelOf(cpu, extent, 46, 42) == "128 128 128 255");
    CHECK(pixelOf(cpu, extent, 32, 22) == "128 128 128 255");
    CHECK(pixelOf(cpu, extent, 90, 66) == "128 128 128 255");
    // Spaced tiles: one from 200 to 224, a gap to 230, the next from 230.
    CHECK(pixelOf(cpu, extent, 212, 42) == "92 126 66 255");
    CHECK(pixelOf(cpu, extent, 227, 42) == "128 128 128 255");
    CHECK(pixelOf(cpu, extent, 196, 42) == "128 128 128 255");
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        Difference d = differenceOf(pixels, cpu);
        // The executors measure the corners of a turned tile apart, as they do a turned shape's.
        CHECK(d.worst <= 48);
        CHECK(d.differing < 24);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: content that scrolls renders what plans made anew render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    ScrolledScene scene(recorder);
    const PrUVec2 extent{96, 64};
    onEachTier([&](PrGpuDevice* device) {
        GpuRender reused(device, extent);
        GpuRender fresh(device, extent, PrDrawPlanReferenceFlag_Replan);
        const double scrolls[] = {0, 7, 33, 12.5, 90, 3};
        for (double by : scrolls) {
            CAPTURE(by);
            Array<uint8_t> pixels = reused.run(scene.play(by));
            CHECK(differenceOf(pixels, fresh.run(scene.play(by))).worst == 0);
        }
    });
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: a layer's kept surface, animated by overrides, renders what plans made anew render") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    AnimatedScene scene(recorder);
    const PrUVec2 extent{96, 64};
    onEachTier([&](PrGpuDevice* device) {
        GpuRender retained(device, extent);
        GpuRender fresh(device, extent, PrDrawPlanReferenceFlag_Replan);
        const float opacities[] = {0.5f, 0.6f, 0.7f, 0.8f, 1};
        for (uint32_t i = 0; i < 5; ++i) {
            CAPTURE(i);
            PrDVec2 by{i == 3 ? 6.0 : 0.0, i == 3 ? -2.0 : 0.0};
            Array<uint8_t> pixels = retained.run(scene.play(opacities[i], by));
            CHECK(differenceOf(pixels, fresh.run(scene.play(opacities[i], by))).worst == 0);
        }
    });
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: a cancelled prepare changes nothing that the prepares after it render") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, "NotoSans[wdth,wght].ttf")), 0, nullptr, &font) ==
        PrStatus_Ok);
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* features = recordFeatures(recorder, font);
    AnimatedScene scene(recorder);
    const PrUVec2 extent{128, 184};
    onEachTier([&](PrGpuDevice* device) {
        // The first prepare, which fills the atlas and uploads its pages and every segment, is cancelled.
        GpuRender expected(device, extent);
        GpuRender cancelled(device, extent);
        PrDrawPlay play{.picture = features};
        cancelled.cancel(play);
        CHECK(differenceOf(cancelled.run(features), expected.run(features)).worst == 0);
        // Prepares that draw a layer's kept surface, and prepares that read it, are cancelled between renders.
        GpuRender fresh(device, extent, PrDrawPlanReferenceFlag_Replan);
        GpuRender retained(device, extent);
        const float opacities[] = {0.5f, 0.6f, 0.7f, 0.8f, 1};
        for (uint32_t i = 0; i < 5; ++i) {
            CAPTURE(i);
            PrDVec2 by{i == 3 ? 6.0 : 0.0, i == 3 ? -2.0 : 0.0};
            retained.cancel(scene.play(opacities[i], by));
            if (i % 2 == 1)
                retained.cancel(scene.play(opacities[i - 1], PrDVec2{}));
            Array<uint8_t> pixels = retained.run(scene.play(opacities[i], by));
            CHECK(differenceOf(pixels, fresh.run(scene.play(opacities[i], by))).worst == 0);
        }
    });
    prDrawPictureRelease(features);
    prDrawRecorderDestroy(recorder);
    prFontRelease(font);
}

TEST_CASE("draw gpu: glyphs drawn from the color atlas render what the CPU executor renders") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, "ColrTestGlyphs.ttf")), 0, nullptr, &font) ==
        PrStatus_Ok);
    // Color glyphs at quarter pixels, opaque, faded, and under a blend mode.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrFontGlyph glyphs[8];
    for (uint32_t i = 0; i < 8; ++i)
        glyphs[i] = PrFontGlyph{uint16_t(10 + i % 4), {14.25f * float(i) + 2, 24.5f + float(i % 2) * 0.25f}};
    PrFontGlyphRun run{.font = font, .size = 14, .glyphs = glyphs, .glyphCount = 8};
    prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 60, 128, 120}), PrDrawPaint{.color = PrColor{0.2f, 0.5f, 0.8f, 1}});
    prDrawGlyphs(recorder, &run, PrVec2{0, 0}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    prDrawGlyphs(recorder, &run, PrVec2{0, 50}, PrDrawPaint{.color = PrColor{0, 0, 0, 0.5f}});
    prDrawGlyphs(recorder, &run, PrVec2{0, 100},
        PrDrawPaint{.color = PrColor{0, 0, 0, 1}, .blendMode = PrDrawBlendMode_Multiply});
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    const PrUVec2 extent{128, 160};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        CHECK(differenceOf(pixels, cpu).worst <= 2);
        // A steady frame reads the pages that the first drew.
        CHECK(differenceOf(gpu.run(picture), pixels).worst == 0);
        // A cancelled prepare's pages are drawn again by the next.
        GpuRender cancelled(device, extent);
        cancelled.cancel(PrDrawPlay{.picture = picture});
        CHECK(differenceOf(cancelled.run(picture), pixels).worst == 0);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    prFontRelease(font);
}

TEST_CASE("draw gpu: nine-slices render what the CPU executor renders") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordNineSlices(recorder);
    const PrUVec2 extent{80, 56};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        // Each piece samples only its own texels, so no color bleeds across the edge between two pieces.
        Difference d = differenceOf(gpu.run(picture), cpu);
        CHECK(d.worst <= 8);
        CHECK(d.differing == 0);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: operators are bounded to the shape, as the CPU executor bounds them") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordOperators(recorder);
    const PrUVec2 extent{8, 4};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        CHECK(differenceOf(gpu.run(picture), cpu).worst <= 1);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: blend modes render what the CPU executor renders") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordBlendModes(recorder);
    const PrUVec2 extent{144, 72};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        // Every blended circle reads what lies beneath it, from the target or from a snapshot of it, by the Read
        // program, which composites the view of a surface that the circle's gradient is drawn into first.
        CHECK(gpu.reads() > 0);
        // The render is opaque where the tiles lie, and not black.
        CHECK(pixelOf(pixels, extent, 2, 2) == pixelOf(cpu, extent, 2, 2));
        uint64_t lit = 0;
        for (uint32_t i = 0; i < pixels.count(); i += 4)
            lit += pixels[i] + pixels[i + 1] + pixels[i + 2] > 96 ? 1 : 0;
        CHECK(lit > uint64_t(extent.x) * extent.y / 2);
        // Analytic coverage differs a little along the circles' edges, and a blend mode's arithmetic in half floats
        // from the CPU executor's in floats.
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 8);
        CHECK(d.differing == 0);
        // Draws that read the destination read snapshots of it alike, as on a device that reads no target.
        GpuRender snapshots(device, extent, 0, PrPixelFormat_Rgba8, PrDrawGpuReferenceFlag_Snapshots);
        CHECK(differenceOf(pixels, snapshots.run(picture)).worst <= 1);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: reads of every blend mode and operator draw by one pipeline of the Read program") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    const PrUVec2 extent{8 * PrDrawBlendMode_Count, 16};
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, float(extent.x), 16}),
        PrDrawPaint{.color = PrColor{0.8f, 0.4f, 0.2f, 0.75f}});
    for (uint32_t mode = 0; mode < PrDrawBlendMode_Count; ++mode) {
        shape(recorder, prDrawGeometryRect(PrRect{8.0f * float(mode), 0, 8.0f * float(mode) + 8, 8}),
            PrDrawPaint{.color = PrColor{0.2f, 0.6f, 0.9f, 0.8f}, .blendMode = PrDrawBlendMode(mode)});
    }
    for (uint32_t op = 0; op < PrDrawComposite_Count; ++op) {
        shape(recorder, prDrawGeometryRect(PrRect{8.0f * float(op), 8, 8.0f * float(op) + 8, 16}),
            PrDrawPaint{.color = PrColor{0.2f, 0.6f, 0.9f, 0.8f}, .composite = PrDrawComposite(op)});
    }
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        // How each instance composites is its own, so that every read draws by one pipeline, beside those of the colors
        // that blend and that add (Lighter and PlusLighter).
        CHECK(gpu.reads() > 0);
        CHECK(gpu.adds() > 0);
        CHECK(prDrawFrameStats(gpu.frame).devicePipelines == 3);
        // The reads, apart from each other, move past the colors between them, which they do not touch, into one draw.
        CHECK(gpu.readDraws() == 1);
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 2);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: what draws before a backdrop stays drawn outside the clips around the backdrop") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordBackdrops(recorder);
    const PrUVec2 extent{64, 32};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 1);
        // The background stays around the backdrops.
        const uint8_t* corner = pixels.data() + (size_t(30) * extent.x + 62) * 4;
        CHECK(corner[0] == 219);
        CHECK(corner[3] == 255);
        GpuRender snapshots(device, extent, 0, PrPixelFormat_Rgba8, PrDrawGpuReferenceFlag_Snapshots);
        CHECK(differenceOf(pixels, snapshots.run(picture)).worst <= 1);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: a prepare times its work by the causes of its surfaces, within the command buffer's time") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordBackdrops(recorder);
    const PrUVec2 extent{64, 32};
    onEachTier([&](PrGpuDevice* device) {
        struct Timed {
            uint32_t calls = 0;
            PrDrawGpuTimes times{};
        } timed;
        GpuRender gpu(device, extent);
        gpu.times = [](void* PR_NULLABLE context, const PrDrawGpuTimes* PR_NULLABLE times) {
            Timed& t = *static_cast<Timed*>(context);
            ++t.calls;
            if (times != nullptr)
                t.times = *times;
        };
        gpu.timesContext = &timed;
        Array<uint8_t> pixels = gpu.run(picture);
        // The device calls the function on its thread once the work is done, which the run waited for.
        for (int i = 0; i < 1000 && timed.calls == 0; ++i)
            prGpuDeviceWaitIdle(device);
        if ((prGpuDeviceInfo(device).features & PrGpuFeatureFlag_SpanTimestamps) == 0) {
            CHECK(timed.calls == 0);
            return;
        }
        CHECK(timed.calls == 1);
        CHECK(timed.times.untimed == 0);
        CHECK(timed.times.surfaces[PrDrawSurfaceCause_Backdrop] > 0);
        CHECK(timed.times.surfaces[PrDrawSurfaceCause_Filter] == 0);
        double total = timed.times.data;
        for (double ms : timed.times.surfaces)
            total += ms;
        // A small frame's offscreen work is well under a frame's time.
        CHECK(total < 16);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: layer effects render what the CPU executor renders") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordEffects(recorder);
    const PrUVec2 extent{192, 160};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender gpu(device, extent);
        Array<uint8_t> pixels = gpu.run(picture);
        // The two executors run the same steps; they differ by the rounding of half floats and of their samplers.
        Difference d = differenceOf(pixels, cpu);
        CHECK(d.worst <= 8);
        CHECK(d.differing == 0);
        CHECK(differenceOf(pixels, gpu.run(picture)).worst == 0);
        GpuRender snapshots(device, extent, 0, PrPixelFormat_Rgba8, PrDrawGpuReferenceFlag_Snapshots);
        CHECK(differenceOf(pixels, snapshots.run(picture)).worst <= 1);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: a wide blur halves its input by each edge mode as the CPU executor does") {
    // A wide blur of a layer whose contents reach its bounds, which its first halving extends by the edge mode.
    const PrUVec2 extent{96, 64};
    for (uint32_t mode = 0; mode < 4; ++mode) {
        CAPTURE(mode);
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(recorder);
        PrDrawFilterNode blur = draw_test::blurOf(12);
        blur.blur.edge = PrImageEdgeMode(mode);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.bounds = PrRect{16, 16, 80, 48};
        layer.filter = draw_test::filterOf(blur);
        prDrawPushLayer(recorder, &layer);
        prDrawShape(recorder, prDrawGeometryRect(PrRect{16, 16, 48, 48}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
        prDrawShape(recorder, prDrawGeometryRect(PrRect{48, 16, 80, 32}), PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
        prDrawPop(recorder);
        prDrawFilterRelease(layer.filter);
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        Array<uint8_t> cpu = renderCpu(picture, extent);
        onEachTier([&](PrGpuDevice* device) {
            GpuRender gpu(device, extent);
            Difference d = differenceOf(gpu.run(picture), cpu);
            CHECK(d.worst <= 8);
            CHECK(d.differing == 0);
        });
        prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
    }
}

TEST_CASE("draw gpu: a frame that does not wait is Pending while its pipelines compile, and then renders") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordEffects(recorder);
    const PrUVec2 extent{192, 160};
    onEachTier([&](PrGpuDevice* device) {
        GpuRender waited(device, extent);
        Array<uint8_t> pixels = waited.run(picture);
        // A renderer of its own asks for its pipelines anew. Whether they compile before its first prepare looks
        // depends on the device, but a Pending prepare records nothing that changes what the frame renders after.
        GpuRender unwaited(device, extent);
        uint32_t pending = 0;
        CHECK(differenceOf(pixels, unwaited.runUnwaited(picture, &pending)).worst == 0);
        CHECK(differenceOf(pixels, unwaited.runUnwaited(picture, &pending)).worst == 0);
        CHECK(pending == 0);
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: lighter adds one and one, which an 8-bit target clips and a half-float target keeps") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordAdds(recorder, PrDrawComposite_Lighter);
    const PrUVec2 extent{32, 8};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender narrow(device, extent);
        Array<uint8_t> pixels = narrow.run(picture);
        CHECK(differenceOf(pixels, cpu).worst <= 1);
        CHECK(pixelOf(pixels, extent, 4, 4) == "255 192 0 255");
        CHECK(pixelOf(pixels, extent, 20, 4) == "255 255 255 255");
        CHECK(pixelOf(pixels, extent, 28, 4) == "192 192 0 255");
        CHECK(narrow.reads() == 0);
        CHECK(narrow.adds() > 0);
        GpuRender wide(device, extent, 0, PrPixelFormat_RgbaF16);
        Array<uint8_t> halves = wide.run(picture);
        CHECK(wide.reads() == 0);
        CHECK(wide.adds() > 0);
        PrColor summed = halfPixel(halves, extent, 4, 4);
        CHECK(summed.r == doctest::Approx(1.5f).epsilon(0.01));
        CHECK(summed.g == doctest::Approx(0.75f).epsilon(0.01));
        CHECK(summed.a == doctest::Approx(1.5f).epsilon(0.01));
        PrColor layers = halfPixel(halves, extent, 20, 4);
        CHECK(layers.r == doctest::Approx(2).epsilon(0.01));
        CHECK(layers.a == doctest::Approx(1).epsilon(0.01));
        PrColor opaque = halfPixel(halves, extent, 28, 4);
        CHECK(opaque.r == doctest::Approx(0.75f).epsilon(0.01));
        CHECK(opaque.a == doctest::Approx(2).epsilon(0.01));
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: plus-lighter adds into an 8-bit target and reads the destination of a half-float one") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordAdds(recorder, PrDrawComposite_PlusLighter);
    const PrUVec2 extent{32, 8};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender narrow(device, extent);
        Array<uint8_t> pixels = narrow.run(picture);
        CHECK(differenceOf(pixels, cpu).worst <= 1);
        CHECK(pixelOf(pixels, extent, 4, 4) == "255 192 0 255");
        CHECK(narrow.reads() == 0);
        CHECK(narrow.adds() > 0);
        GpuRender wide(device, extent, 0, PrPixelFormat_RgbaF16);
        Array<uint8_t> halves = wide.run(picture);
        CHECK(wide.reads() > 0);
        CHECK(wide.adds() == 0);
        PrColor summed = halfPixel(halves, extent, 4, 4);
        CHECK(summed.r == doctest::Approx(1).epsilon(0.01));
        CHECK(summed.g == doctest::Approx(0.75f).epsilon(0.01));
        CHECK(summed.a == doctest::Approx(1).epsilon(0.01));
        PrColor layers = halfPixel(halves, extent, 20, 4);
        CHECK(layers.r == doctest::Approx(1).epsilon(0.01));
        PrColor opaque = halfPixel(halves, extent, 28, 4);
        CHECK(opaque.r == doctest::Approx(0.75f).epsilon(0.01));
        CHECK(opaque.a == doctest::Approx(1).epsilon(0.01));
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: colors beyond one stay unclamped until a surface stores them") {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = recordExtended(recorder);
    const PrUVec2 extent{16, 8};
    Array<uint8_t> cpu = renderCpu(picture, extent);
    onEachTier([&](PrGpuDevice* device) {
        GpuRender narrow(device, extent);
        Array<uint8_t> pixels = narrow.run(picture);
        CHECK(differenceOf(pixels, cpu).worst <= 1);
        CHECK(pixelOf(pixels, extent, 4, 4) == "255 0 0 128");
        GpuRender wide(device, extent, 0, PrPixelFormat_RgbaF16);
        Array<uint8_t> halves = wide.run(picture);
        PrColor layered = halfPixel(halves, extent, 12, 4);
        CHECK(layered.r == doctest::Approx(1.5f).epsilon(0.01));
        CHECK(layered.g == doctest::Approx(0.25f).epsilon(0.01));
        CHECK(layered.a == doctest::Approx(0.5f).epsilon(0.01));
    });
    prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
}

TEST_CASE("draw gpu: cubic sampling stays within the texels that it reads, without clipping a texture beyond one") {
    Array<PrFloat16> texels = hdrTexels();
    onEachTier([&](PrGpuDevice* device) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
        prGpuTextureWrite(device, texture, PrIVec2{0, 0},
            PrPixelView{reinterpret_cast<const uint8_t*>(texels.data()), 4 * sizeof(PrFloat16) * 4, {4, 4}});
        PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
        PrTexture* handle = prTextureCreate(device, &view, 0);
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        const PrDrawPicture* picture = recordCubic(recorder, handle);
        const PrUVec2 extent{32, 8};
        {
            GpuRender wide(device, extent, 0, PrPixelFormat_RgbaF16);
            Array<uint8_t> halves = wide.run(picture);
            PrColor bright = halfPixel(halves, extent, 2, 4);
            CHECK(bright.r == doctest::Approx(2).epsilon(0.01));
            CHECK(bright.a == doctest::Approx(1).epsilon(0.01));
            PrColor green = halfPixel(halves, extent, 29, 4);
            CHECK(green.g == doctest::Approx(1).epsilon(0.01));
            CHECK(green.r == doctest::Approx(0).epsilon(0.01));
            for (uint32_t x = 0; x < extent.x; ++x) {
                PrColor c = halfPixel(halves, extent, x, 4);
                CHECK(c.r >= 0);
                CHECK(c.r <= 2.002f);
                CHECK(c.g >= 0);
                CHECK(c.g <= 2.002f);
                CHECK(c.a == doctest::Approx(1).epsilon(0.01));
            }
        }
        prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
        prTextureRelease(handle);
        prGpuTextureRelease(device, texture);
    });
}

TEST_CASE("draw gpu: a limit scales down the texels of a texture and the colors of a picture") {
    Array<PrFloat16> texels = hdrTexels();
    onEachTier([&](PrGpuDevice* device) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
        prGpuTextureWrite(device, texture, PrIVec2{0, 0},
            PrPixelView{reinterpret_cast<const uint8_t*>(texels.data()), 4 * sizeof(PrFloat16) * 4, {4, 4}});
        PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
        PrTexture* handle = prTextureCreate(device, &view, 0);
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        const PrDrawPicture* picture = recordLimited(recorder, handle, 1.5f);
        const PrUVec2 extent{32, 8};
        // (2, 2, 2) is 4.95 in linear light, and (3, 0.5, 0) 13.2 at its brightest: each scales down to 1.5.
        const float limited = prColorLimit(PrColor{2, 2, 2, 1}, 1.5f).r;
        const PrColor pictured = prColorLimit(PrColor{3, 0.5f, 0, 1}, 1.5f);
        {
            GpuRender wide(device, extent, 0, PrPixelFormat_RgbaF16);
            Array<uint8_t> halves = wide.run(picture);
            CHECK(halfPixel(halves, extent, 2, 4).r == doctest::Approx(limited).epsilon(0.01));
            CHECK(halfPixel(halves, extent, 12, 4).g == doctest::Approx(1).epsilon(0.01));
            PrColor right = halfPixel(halves, extent, 24, 4);
            CHECK(right.r == doctest::Approx(pictured.r).epsilon(0.01));
            CHECK(right.g == doctest::Approx(pictured.g).epsilon(0.01));
            CHECK(right.a == doctest::Approx(1).epsilon(0.01));
        }
        prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
        prTextureRelease(handle);
        prGpuTextureRelease(device, texture);
    });
}

TEST_CASE("draw gpu: a texture of straight alpha is filtered premultiplied, as the CPU executor filters it") {
    // Opaque red beside transparent texels that hold green, which a filter of straight texels would bleed in.
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 255, 0, 0};
    onEachTier([&](PrGpuDevice* device) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{2, 1}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
        prGpuTextureWrite(device, texture, PrIVec2{0, 0}, PrPixelView{texels, 8, {2, 1}});
        PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Straight);
        PrTexture* handle = prTextureCreate(device, &view, 0);
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(recorder);
        PrDrawImageDraw image{
            .source = prDrawSourceTexture(handle, PrRect{0, 0, 2, 1}, 0),
            .destination = PrRect{0, 0, 32, 8},
            .sampling = PrDrawSampling_Linear,
        };
        prDrawImage(recorder, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
        const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        const PrUVec2 extent{32, 8};
        {
            GpuRender render(device, extent, 0, PrPixelFormat_RgbaF16);
            Array<uint8_t> halves = render.run(picture);
            PrColor middle = halfPixel(halves, extent, 16, 4);
            CHECK(middle.r == doctest::Approx(middle.a).epsilon(0.02));
            CHECK(middle.a > 0.3f);
            for (uint32_t x = 0; x < extent.x; ++x)
                CHECK(halfPixel(halves, extent, x, 4).g < 0.01f);
        }
        prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
        prTextureRelease(handle);
        prGpuTextureRelease(device, texture);
    });
}

TEST_SUITE_END();

// The GPU executor's tests: plans built by hand, of streams that the tests give draws to as the walk does, run on the
// platform's device on each binding tier, and read back. Each plan also runs on an executor with every reference flag
// (the plan's order, a texture of its own for each surface, no cache of what it derives of streams) and on the CPU
// executor, whose pixels must match within a level.

#include "pr/array.h"
#include "pr/color_ycbcr.h"
#include "pr/draw_cpu.h"
#include "pr/draw_gpu.h"
#include "pr/draw_plan.h"
#include "pr/draw_renderer_backend.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#include "pr/gpu_select.h"
#include "pr/mem.h"
#include "pr/thread.h"

#include "draw/tests/draw_test_streams.h"
#include "draw/tests/draw_test_textures.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/test_gpu.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawGpuCApi(void);

namespace pr_impl {

namespace {

using namespace harness;
using namespace pr;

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

PrColor16 color16(float r, float g, float b, float a) {
    return prColor16FromColor(PrColor{r, g, b, a});
}

PrDrawPlanQuad quadOf(PrRect rect) {
    return PrDrawPlanQuad{.rect = rect, .toSurface = prAffine2Identity()};
}

PrDrawPlanCornerRect cornerRectOf(PrRect rect, float radius) {
    PrDrawPlanCornerRect c{};
    c.rect = rect;
    for (uint32_t k = 0; k < 4; ++k) {
        c.radii[k] = PrVec2{radius, radius};
        c.shapes[k] = 1;
    }
    return c;
}

// A plan for an executor of `flags`, onto an Rgba8 target.
struct Plan : TestPlan {
    Plan(PrUVec2 extent, PrDrawExecutorFlags flags) : TestPlan(extent, PrPixelFormat_Rgba8, flags) {}
};

// Returns a texture of the device of `format` and `extent`, holding `texels`, rows packed.
PrGpuTexture textureOf(PrGpuDevice* device, PrGpuFormat format, PrUVec2 extent, const void* texels) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    size_t row = size_t(extent.x) * prGpuFormatBlock(format).bytes;
    prGpuTextureWrite(device, texture, PrIVec2{0, 0}, PrPixelView{static_cast<const uint8_t*>(texels), row, extent});
    return texture;
}

PrDrawPlanImage planImage(PrGpuTexture texture, PrUVec2 extent, PrTextureAlpha alpha = PrTextureAlpha_Premultiplied) {
    return PrDrawPlanImage{
        .texture = texture,
        .format = PrGpuFormat_Rgba8,
        .alpha = alpha,
        .extent = extent,
        .levelCount = 1,
    };
}

constexpr PrColor kWhite{1, 1, 1, 1};

// An executor on a device, one frame of it, and a target texture that its renders read back.
struct Runner {
    PrGpuDevice* device;
    PrDrawExecutor* executor = nullptr;
    PrDrawExecutorFrame* frame = nullptr;
    PrGpuTexture texture{};
    PrUVec2 extent;
    PrDrawStats stats{};

    bool cpu = false;               // the CPU executor, on a device of memory that the runner owns

    Runner(PrGpuDevice* d, PrUVec2 e, PrDrawGpuReferenceFlags reference = 0) : device(d), extent(e) {
        PrDrawGpuOptions options{.reference = reference};
        REQUIRE(prDrawGpuCreate(device, &options, &executor) == PrStatus_Ok);
        begin();
    }

    // The CPU executor on a device of memory of its own.
    explicit Runner(PrUVec2 e) : device(prGpuMemoryCreate(nullptr)), extent(e), cpu(true) {
        REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
        begin();
    }

    void begin() {
        frame = executor->frameCreateFn(executor);
        // The plans run as a renderer's frame that waits for its pipelines runs them.
        frame->waits = true;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    }

    ~Runner() {
        frame->destroyFn(frame);
        executor->destroyFn(executor);
        prGpuTextureRelease(device, texture);
        if (cpu)
            prGpuDeviceDestroy(device);
    }

    // What the executor draws of a stream (PrDrawExecutorFlag_StreamSlots and the others).
    PrDrawExecutorFlags flags() const {
        return executor->capabilities.flags;
    }

    // Prepares the plan, and cancels the commands that the prepare recorded into, as a host that presents nothing does.
    void cancel(const PrDrawPlan* plan) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
        REQUIRE(frame->prepareFn(frame, plan, &target) == PrStatus_Ok);
        prGpuCommandsCancel(commands);
    }

    // Prepares and renders the plan over a target cleared to `clear`, and reads it back.
    Array<uint8_t> run(const PrDrawPlan* plan, PrColor clear = PrColor{0, 0, 0, 0},
            const PrDrawBeneath* PR_NULLABLE beneath = nullptr) {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands, .beneath = beneath};
        REQUIRE(frame->prepareFn(frame, plan, &target) == PrStatus_Ok);
        PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Clear, clear);
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        frame->renderFn(frame, plan, pass, PrIVec2{0, 0});
        prGpuPassEnd(pass);
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
        gpuSubmitAndWait(commands);
        stats = PrDrawStats{};
        frame->statsFn(frame, &stats);
        Array<uint8_t> pixels(size_t(extent.x) * extent.y * 4);
        PrPixels out{pixels.data(), size_t(extent.x) * 4, extent};
        gpuTextureRead(device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, out);
        return pixels;
    }

    // Runs the plan until it draws with no pipeline that compiles (PrDrawStats::compilingPipelines), whose draws the
    // generic program stands in for until then.
    Array<uint8_t> runCompiled(const PrDrawPlan* plan) {
        Array<uint8_t> pixels = run(plan);
        for (uint32_t tries = 0; stats.compilingPipelines != 0 && tries < 10000; ++tries) {
            prThreadSleep(1);
            pixels = run(plan);
        }
        CHECK(stats.compilingPipelines == 0);
        return pixels;
    }
};

uint32_t maxDifference(const Array<uint8_t>& a, const Array<uint8_t>& b) {
    REQUIRE(a.count() == b.count());
    uint32_t most = 0;
    for (uint32_t i = 0; i < a.count(); ++i) {
        uint32_t d = a[i] > b[i] ? uint32_t(a[i] - b[i]) : uint32_t(b[i] - a[i]);
        most = d > most ? d : most;
    }
    return most;
}

// Runs the plan that `build` makes of a Plan for each executor, as a stream's draws depend on what the executor draws:
// on an executor, on one with every reference flag, and on the CPU executor. Checks that they agree within `tolerance`,
// and returns the pixels. Approximations, such as a blurred shadow's, need agree only as closely as each approximates.
// A plan of images, which are textures of the device, runs on the device's executors alone.
template <typename Build>
Array<uint8_t> render(PrGpuDevice* device, PrUVec2 extent, const Build& build, PrDrawStats* stats = nullptr,
        uint32_t tolerance = 1) {
    Runner fast(device, extent);
    Plan planned(extent, fast.flags());
    build(planned);
    Array<uint8_t> pixels = fast.runCompiled(planned.finish());
    auto check = [&](Runner& runner, uint32_t most) {
        Plan p(extent, runner.flags());
        build(p);
        CHECK(maxDifference(pixels, runner.run(p.finish())) <= most);
    };
    {
        Runner reference(device, extent,
            PrDrawGpuReferenceFlag_Order | PrDrawGpuReferenceFlag_OwnTextures | PrDrawGpuReferenceFlag_NoCache);
        check(reference, tolerance);
    }
    {
        // The generic program, which draws while the others compile, finds the pixels that they do.
        Runner generic(device, extent, PrDrawGpuReferenceFlag_Generic);
        check(generic, 0);
    }
    if (planned.stream.images.images.count == 0) {
        Runner cpu(extent);
        check(cpu, tolerance);
    }
    if (stats != nullptr)
        *stats = fast.stats;
    return pixels;
}

const uint8_t* pixelAt(const Array<uint8_t>& pixels, PrUVec2 extent, uint32_t x, uint32_t y) {
    return pixels.data() + (size_t(y) * extent.x + x) * 4;
}

void checkPixel(const Array<uint8_t>& pixels, PrUVec2 extent, uint32_t x, uint32_t y, uint32_t r, uint32_t g,
        uint32_t b, uint32_t a, uint32_t tolerance = 1) {
    const uint8_t* p = pixelAt(pixels, extent, x, y);
    CAPTURE(x);
    CAPTURE(y);
    CAPTURE(uint32_t(p[0]));
    CAPTURE(uint32_t(p[1]));
    CAPTURE(uint32_t(p[2]));
    CAPTURE(uint32_t(p[3]));
    auto near = [&](uint32_t value, uint32_t expected) {
        return (value > expected ? value - expected : expected - value) <= tolerance;
    };
    CHECK((near(p[0], r) && near(p[1], g) && near(p[2], b) && near(p[3], a)));
}

// The device draws of the executor's pipeline of the name (PrDrawPipelineStats), as a render's stats report them.
uint32_t drawsOf(const PrDrawStats& stats, const char* name) {
    for (uint32_t p = 0; p < stats.pipelineCount; ++p) {
        if (stats.pipelines[p].name == PrStringView(name))
            return stats.pipelines[p].draws;
    }
    return 0;
}

// The sum of alpha over the pixels, in units of a whole pixel.
double alphaSum(const Array<uint8_t>& pixels) {
    double sum = 0;
    for (uint32_t i = 3; i < pixels.count(); i += 4)
        sum += pixels[i] / 255.0;
    return sum;
}

} // namespace

} // namespace pr_impl

using namespace harness;
using namespace pr;
using namespace pr_impl;

// The tests that draw on the platform's GPU, which a run without one skips (harness::gpuTests).
TEST_SUITE_BEGIN("draw gpu" * doctest::skip(!gpuTests()));

TEST_CASE("draw gpu: solid and rect coverage") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            p.drawPass(0);
            p.fill(PrIRect{2, 2, 10, 10}, PrColor{1, 0, 0, 1});
            CHECK(p.draw(PrIRect{12, 2, 20, 10}, PrDrawCoverage_Rect, quadOf(PrRect{12.5f, 2, 20, 10}),
                p.ink(PrColor{0, 1, 0, 1})));
            CHECK(p.draw(PrIRect{22, 2, 30, 10}, PrDrawCoverage_Rect, quadOf(PrRect{22.4f, 2, 30, 10}),
                p.ink(PrColor{0, 0, 1, 1}), true));
        }, &stats);
        // The rectangles draw as solid pieces of whole pixels, with the opaque draw in one draw.
        CHECK(drawsOf(stats, "solid") == 1);
        checkPixel(pixels, extent, 5, 5, 255, 0, 0, 255);
        checkPixel(pixels, extent, 12, 5, 0, 128, 0, 128);
        checkPixel(pixels, extent, 13, 5, 0, 255, 0, 255);
        checkPixel(pixels, extent, 22, 5, 0, 0, 255, 255);
        checkPixel(pixels, extent, 21, 5, 0, 0, 0, 0);
        checkPixel(pixels, extent, 5, 12, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: analytic coverage") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{64, 64};
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            p.drawPass(0);
            // A circle.
            const PrDrawPlanShapeRecord circle{
                .quad = quadOf(PrRect{2, 2, 22, 22}),
                .shape = cornerRectOf(PrRect{2, 2, 22, 22}, 10),
            };
            CHECK(p.draw(PrIRect{2, 2, 22, 22}, PrDrawCoverage_CornerRect, circle, p.ink(kWhite)));
            // A ring drawn in two pieces.
            const PrDrawPlanRingRecord ring{
                .quad = quadOf(PrRect{30, 2, 60, 30}),
                .outer = cornerRectOf(PrRect{30, 2, 60, 30}, 6),
                .inner = cornerRectOf(PrRect{34, 6, 56, 26}, 2),
            };
            CHECK(p.draw(PrIRect{30, 2, 60, 16}, PrDrawCoverage_Ring, ring, p.ink(PrColor{0, 0, 1, 1})));
            CHECK(p.draw(PrIRect{30, 16, 60, 30}, PrDrawCoverage_Ring, ring, p.ink(PrColor{0, 0, 1, 1})));
            // A ring under two wedges, each a draw, divided by a line through the centers of row 47: red above it and
            // green below. Red, drawn first, reaches across the line, and green covers half of each pixel there over
            // it.
            const PrDrawPlanRingRecord square{
                .quad = quadOf(PrRect{34, 34, 62, 62}),
                .outer = cornerRectOf(PrRect{34, 34, 62, 62}, 0),
                .inner = cornerRectOf(PrRect{38, 38, 58, 58}, 0),
            };
            const DrawStreamClip open = p.clip;
            for (uint32_t half = 0; half < 2; ++half) {
                PrDrawPlanWedge wedge{.split = PrVec2{48, 48}, .reaching = half == 0 ? 0xfu : 0u};
                const float sign = half == 0 ? -1.0f : 1.0f;
                for (uint32_t k = 0; k < 4; ++k) {
                    wedge.lines[k][1] = sign;
                    wedge.lines[k][2] = -sign * 47.5f;
                }
                p.clip = open;
                p.clipWedge(wedge, prAffine2Identity());
                const PrColor color = half == 0 ? PrColor{1, 0, 0, 1} : PrColor{0, 1, 0, 1};
                CHECK(p.draw(PrIRect{34, 34, 62, 62}, PrDrawCoverage_Ring, square, p.ink(color)));
            }
            p.clip = open;
        }, &stats);
        // The circle and the ring of elliptic corners draw by the generic program's closed forms, and the rings under
        // the wedges by it too, masked by cells of the wedge's coverage.
        CHECK(drawsOf(stats, "generic") >= 1);
        checkPixel(pixels, extent, 12, 12, 255, 255, 255, 255);
        checkPixel(pixels, extent, 2, 2, 0, 0, 0, 0);
        checkPixel(pixels, extent, 31, 15, 0, 0, 255, 255);
        checkPixel(pixels, extent, 45, 15, 0, 0, 0, 0);
        checkPixel(pixels, extent, 48, 35, 255, 0, 0, 255);
        checkPixel(pixels, extent, 48, 60, 0, 255, 0, 255);
        checkPixel(pixels, extent, 48, 48, 0, 0, 0, 0);
        checkPixel(pixels, extent, 35, 47, 127, 128, 0, 255);
        checkPixel(pixels, extent, 35, 46, 255, 0, 0, 255);
        checkPixel(pixels, extent, 35, 48, 0, 255, 0, 255);
    });
}

TEST_CASE("draw gpu: shadows blur their shapes") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            p.drawPass(0);
            const PrDrawPlanShadowRecord shadow{
                .quad = quadOf(PrRect{0, 0, 32, 32}),
                .shape = cornerRectOf(PrRect{8, 8, 24, 24}, 2),
                .caster = cornerRectOf(PrRect{0, 0, 0, 0}, 0),
                .sigma = 3,
            };
            CHECK(p.draw(PrIRect{0, 0, 32, 32}, PrDrawCoverage_Shadow, shadow, p.ink(PrColor{0, 0, 0, 1})));
        }, nullptr, 6);
        // The Gaussian's integral over the shape, integrated numerically: 0.4700 at (9.5, 9.5), and 0.9837 at the
        // center.
        CHECK(pixelAt(pixels, extent, 9, 9)[3] == doctest::Approx(0.47 * 255).epsilon(0.03));
        CHECK(pixelAt(pixels, extent, 16, 16)[3] == doctest::Approx(0.9837 * 255).epsilon(0.02));
        CHECK(pixelAt(pixels, extent, 0, 0)[3] == 0);
    });
}

TEST_CASE("draw gpu: shadows sharp and blurred, outset and inset, draw in one draw of the generic program") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{64, 64};
        // Each in a quadrant: its shape, sharp or blurred, outside its caster, or inset within the caster and outside
        // the shape.
        Array<PrDrawPlanShadowRecord> records;
        for (uint32_t k = 0; k < 4; ++k) {
            const float x = float(k % 2 * 32);
            const float y = float(k / 2 * 32);
            const bool inset = k >= 2;
            PrDrawPlanShadowRecord shadow{
                .quad = quadOf(PrRect{x, y, x + 32, y + 32}),
                .shape = cornerRectOf(PrRect{x + 8, y + 8, x + 24, y + 24}, 6),
                .caster = cornerRectOf(PrRect{x + 12, y + 12, x + 20, y + 20}, 2),
                .sigma = k % 2 != 0 ? 3.0f : 0.0f,
                .inner = inset ? 1u : 0u,
            };
            if (inset)
                shadow.caster = cornerRectOf(PrRect{x + 4, y + 4, x + 28, y + 28}, 4);
            records.push(shadow);
        }
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            for (const PrDrawPlanShadowRecord& r : records) {
                CHECK(p.draw(prIRectRoundOut(r.quad.rect), PrDrawCoverage_Shadow, r, p.ink(PrColor{0, 0, 0, 1})));
            }
        }, &stats, 12);
        CHECK(drawsOf(stats, "generic") == 1);
        // Each pixel's coverage, as the plan defines it.
        for (uint32_t y = 0; y < extent.y; y += 3) {
            for (uint32_t x = 0; x < extent.x; x += 3) {
                const PrDrawPlanShadowRecord& r = records[y / 32 * 2 + x / 32];
                float expected = prDrawPlanShadowCoverage(&r, PrVec2{float(x) + 0.5f, float(y) + 0.5f}, PrVec2{1, 0},
                    PrVec2{0, 1});
                CAPTURE(x);
                CAPTURE(y);
                CHECK(prF32Abs(float(pixelAt(pixels, extent, x, y)[3]) - expected * 255) <= 8);
            }
        }
    });
}

TEST_CASE("draw gpu: large shadows leave out their casters, and the generic program draws each kind of corner") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{512, 512};
        // In each quadrant, a blurred shadow over the whole quadrant: a drop shadow whose shape and caster have one
        // radius at every corner; a drop shadow of ellipses of other radii at each corner; and inner shadows of one
        // radius, and of curves of n = 4, which the generic program draws as ellipses.
        Array<PrDrawPlanShadowRecord> records;
        for (uint32_t k = 0; k < 4; ++k) {
            const float x = float(k % 2 * 256);
            const float y = float(k / 2 * 256);
            const bool inset = k >= 2;
            PrDrawPlanShadowRecord shadow{
                .quad = quadOf(PrRect{x, y, x + 256, y + 256}),
                .shape = cornerRectOf(PrRect{x + 56, y + 60, x + 208, y + 212}, 24),
                .caster = cornerRectOf(PrRect{x + 48, y + 48, x + 200, y + 200}, 24),
                .sigma = 10,
                .inner = inset ? 1u : 0u,
            };
            if (k == 1) {
                const PrVec2 radii[4] = {{8, 32}, {40, 16}, {0, 0}, {24, 24}};
                for (uint32_t c = 0; c < 4; ++c) {
                    shadow.shape.radii[c] = radii[c];
                    shadow.caster.radii[c] = radii[c];
                }
            }
            if (inset) {
                shadow.caster = cornerRectOf(PrRect{x + 16, y + 16, x + 240, y + 240}, 32);
                shadow.shape = cornerRectOf(PrRect{x + 24, y + 28, x + 232, y + 236}, 24);
            }
            for (uint32_t c = 0; c < 4 && k == 3; ++c)
                shadow.shape.shapes[c] = 2;
            records.push(shadow);
        }
        PrDrawStats stats{};
        // The executors approximate a blurred shadow's corners each its own way.
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            for (const PrDrawPlanShadowRecord& r : records) {
                CHECK(p.draw(prIRectRoundOut(r.quad.rect), PrDrawCoverage_Shadow, r, p.ink(PrColor{0, 0, 0, 1})));
            }
        }, &stats, 32);
        // Every kind's shadows, whether the caster's edge crosses them or not, draw by the generic program's variants:
        // one of the box shadows, and one of those of other corners.
        CHECK(drawsOf(stats, "generic") == 2);
        // What a caster leaves out is drawn by none: of the drop shadows, the casters' insides, and of the inner
        // shadows, where their shapes cover all that their Gaussians reach.
        uint64_t drawn = 0;
        for (uint32_t i = 0; i < stats.pipelineCount; ++i) {
            if (stats.pipelines[i].name == "generic")
                drawn = stats.pipelines[i].pixels;
        }
        CHECK(drawn < 4 * 256 * 256 - 2 * 140 * 140 - 2 * 120 * 120);
        // Each pixel's coverage, as the plan defines it, whose eight rows of each band of corners the program takes in
        // four.
        for (uint32_t y = 0; y < extent.y; y += 5) {
            for (uint32_t x = 0; x < extent.x; x += 5) {
                const PrDrawPlanShadowRecord& r = records[y / 256 * 2 + x / 256];
                float expected = prDrawPlanShadowCoverage(&r, PrVec2{float(x) + 0.5f, float(y) + 0.5f}, PrVec2{1, 0},
                    PrVec2{0, 1});
                CAPTURE(x);
                CAPTURE(y);
                // The inner shadow of curves of n = 4 draws them as ellipses, which its blur approximates.
                CHECK(prF32Abs(float(pixelAt(pixels, extent, x, y)[3]) - expected * 255) <= (r.shape.shapes[0] != 1 ? 28 : 5));
            }
        }
    });
}

TEST_CASE("draw gpu: a tile of more segments than the tiles program integrates is covered as the program would") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        // Circles of 96 segments within one tile, by each rule, beside a triangle of few segments a tile.
        auto circle = [](TestPolyline& polyline, PrVec2 center, float radius) {
            PrVec2 points[96];
            for (uint32_t i = 0; i < 96; ++i) {
                float a = float(i) * 2 * kPrF32Pi / 96;
                points[i] = PrVec2{center.x + radius * prF32Cos(a), center.y + radius * prF32Sin(a)};
            }
            polyline.contour(points);
        };
        TestPolyline nonzero;
        circle(nonzero, PrVec2{8, 8}, 6);
        TestPolyline evenOdd;
        circle(evenOdd, PrVec2{24, 8}, 6);
        const PrVec2 triangle[] = {{2, 18}, {30, 18}, {2, 30}};
        TestPolyline few;
        few.contour(triangle);
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            p.path(nonzero.polyline, PrPathFillRule_NonZero, p.ink(kWhite));
            p.path(evenOdd.polyline, PrPathFillRule_EvenOdd, p.ink(kWhite));
            p.path(few.polyline, PrPathFillRule_NonZero, p.ink(kWhite));
        });
        // The circles' areas, a polygon's of 96 sides, and the triangle's.
        double polygon = 96 * 36 * prF64Sin(2 * kPrF64Pi / 96) / 2;
        CHECK(alphaSum(pixels) == doctest::Approx(2 * polygon + 28.0 * 12.0 / 2).epsilon(0.005));
        checkPixel(pixels, extent, 8, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 24, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 1, 1, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: dense tiles past a row of a texture's cells, after tiles of few segments, cover as drawn") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{320, 256};
        // A band in each row of tiles whose top zigzags every 0.4 pixels, 40 segments a tile: 320 dense tiles, more
        // than two rows of cells hold, after the few tiles of a triangle's, which take the first cells.
        const PrVec2 triangle[] = {{2, 12.5f}, {60, 12.5f}, {2, 15.5f}};
        TestPolyline few;
        few.contour(triangle);
        TestPolyline bands;
        for (uint32_t row = 0; row < 16; ++row) {
            float top = float(row * 16);
            Array<PrVec2> points;
            for (uint32_t i = 0; i <= 800; ++i)
                points.push(PrVec2{float(i) * 0.4f, top + 2 + float(i % 2) * 2});
            points.push(PrVec2{320, top + 12});
            points.push(PrVec2{0, top + 12});
            bands.contour(points.span());
        }
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            p.path(few.polyline, PrPathFillRule_NonZero, p.ink(kWhite));
            p.path(bands.polyline, PrPathFillRule_NonZero, p.ink(kWhite));
        });
        // Each band's area, its height below the zigzag's mean, and the triangle's, which lies below the first band.
        for (uint32_t row = 0; row < 16; ++row) {
            checkPixel(pixels, extent, 100, row * 16 + 8, 255, 255, 255, 255);
            checkPixel(pixels, extent, 300, row * 16 + 14, 0, 0, 0, 0);
        }
        CHECK(alphaSum(pixels) == doctest::Approx(16 * 320 * 9.0 + 58.0 * 3.0 / 2).epsilon(0.002));
    });
}

TEST_CASE("draw gpu: paths fill by tiles") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{64, 64};
        const PrVec2 triangle[] = {{4, 4}, {60, 4}, {4, 60}};
        TestPolyline filled;
        filled.contour(triangle);
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            p.path(filled.polyline, PrPathFillRule_NonZero, p.ink(kWhite));
        }, &stats);
        CHECK(alphaSum(pixels) == doctest::Approx(56.0 * 56.0 / 2).epsilon(0.005));
        // The path's edge tiles are texels of the pass's coverage texture, which a glyph program draws in one draw with
        // its interior's spans.
        CHECK(drawsOf(stats, "glyph") >= 1);
        checkPixel(pixels, extent, 10, 10, 255, 255, 255, 255);
        checkPixel(pixels, extent, 50, 50, 0, 0, 0, 0);

        // A square less a smaller square, by the even-odd rule.
        const PrVec2 outer[] = {{8, 8}, {56, 8}, {56, 56}, {8, 56}};
        const PrVec2 inner[] = {{16, 16}, {48, 16}, {48, 48}, {16, 48}};
        TestPolyline cut;
        cut.contour(outer).contour(inner);
        Array<uint8_t> ring = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            p.path(cut.polyline, PrPathFillRule_EvenOdd, p.ink(kWhite));
        });
        CHECK(alphaSum(ring) == doctest::Approx(48.0 * 48 - 32.0 * 32).epsilon(0.002));
        checkPixel(ring, extent, 32, 32, 0, 0, 0, 0);
        checkPixel(ring, extent, 10, 10, 255, 255, 255, 255);

        // A contour that goes down an edge and back up it, as the outline of a stroke of no width does, covers nothing,
        // though the two passes of the edge differ in their last bits: a nearly vertical segment's coverage is measured
        // without cancellation (the streaks of draw_features 44, whose contour this is).
        const PrVec2 there[] = {
            {120.896004f, 867.599976f}, {117.922928f, 869.308777f}, {113.965706f, 871.595398f},
            {110.297508f, 873.728455f}, {106.918343f, 875.707886f}, {104.704002f, 877.015991f},
            {102.600365f, 878.258728f}, {99.7555466f, 879.92218f}, {97.0642776f, 881.477234f},
            {94.5265656f, 882.923828f}, {92.8240051f, 883.880005f}, {89.8183594f, 885.570129f},
            {85.6993179f, 887.93927f}, {82.8800049f, 889.599976f}, {82.8800049f, 894.991333f},
            {82.8800049f, 902.718872f}, {82.8800049f, 908.255981f}, {82.8800049f, 912.264404f},
            {82.8799973f, 918.177917f}, {82.8800049f, 924.378418f}, {82.8800049f, 928.935974f},
            {82.8800049f, 932.591003f}, {82.8800125f, 938.014465f}, {82.8800049f, 943.736023f},
            {82.8800049f, 949.755615f}, {82.8800049f, 954.192017f}, {82.8800049f, 957.938782f},
            {82.8800125f, 963.473389f}, {82.8800049f, 969.283936f}, {82.8800049f, 975.370911f},
            {82.8800049f, 981.733948f}, {82.8800049f, 986.400024f}, {82.8800049f, 981.733948f},
            {82.8800125f, 975.370972f}, {82.8800049f, 969.283936f}, {82.8800049f, 963.473267f},
            {82.8800049f, 957.938782f}, {82.8800049f, 954.192017f}, {82.8800049f, 949.755615f},
            {82.8800125f, 943.735962f}, {82.8800049f, 938.014465f}, {82.8800049f, 932.591003f},
            {82.8800049f, 928.935974f}, {82.8800049f, 924.378479f}, {82.8799973f, 918.177917f},
            {82.8800049f, 912.264343f}, {82.8800049f, 908.255981f}, {82.8800049f, 902.718933f},
            {82.8800049f, 894.991272f}, {82.8800049f, 889.599976f}, {85.6993256f, 887.93927f},
            {89.8183594f, 885.570068f}, {92.8240051f, 883.880005f}, {94.5265579f, 882.923889f},
            {97.0642776f, 881.477173f}, {99.7555466f, 879.92218f}, {102.600365f, 878.258667f},
            {104.704002f, 877.015991f}, {106.918343f, 875.707886f}, {110.297508f, 873.728455f},
            {113.965706f, 871.595398f}, {117.922928f, 869.308777f}, {120.896004f, 867.599976f},
        };
        TestPolyline retraced;
        retraced.contour(there);
        const PrUVec2 tall{128, 992};
        Array<uint8_t> nothing = render(device, tall, [&](Plan& p) {
            p.drawPass(0);
            p.path(retraced.polyline, PrPathFillRule_NonZero, p.ink(kWhite));
        });
        uint32_t worst = 0;
        for (uint32_t i = 3; i < nothing.count(); i += 4)
            worst = nothing[i] > worst ? nothing[i] : worst;
        CHECK(worst <= 2);
    });
}

TEST_CASE("draw gpu: atlas entries") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        uint8_t texels[16 * 16];
        for (uint32_t i = 0; i < 16 * 16; ++i)
            texels[i] = uint8_t((i % 16) * 16);
        const PrDrawPlanAtlasEntry entries[] = {
            {.texel = {0, 0}, .extent = {16, 4}, .origin = {2, 2}, .page = 0},
            {.texel = {4, 8}, .extent = {8, 8}, .origin = {20, 20}, .page = 0},
        };
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.pages.push(PrDrawPlanPage{.texels = PrPixelView{texels, 16, {16, 16}}, .changed = {0, 0, 16, 16}, .id = 7});
            p.drawPass(0);
            p.atlas(entries, p.ink(kWhite));
        });
        checkPixel(pixels, extent, 2 + 5, 3, 80, 80, 80, 80);
        checkPixel(pixels, extent, 20 + 1, 21, 80, 80, 80, 80);
        checkPixel(pixels, extent, 2, 10, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: gradients and images") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{64, 32};
        // A linear gradient from red at x = 0 to blue at x = 32.
        const PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
        };
        const PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{32, 0}, stops, 2);
        // A 2 by 2 image scaled to 16 by 16, sampled at the nearest texel.
        const uint8_t image[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
        PrGpuTexture texture = textureOf(device, PrGpuFormat_Rgba8, {2, 2}, image);
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            p.draw(PrIRect{0, 0, 32, 16}, PrDrawCoverage_Solid, nullptr, p.gradient(gradient));
            p.draw(PrIRect{40, 8, 56, 24}, PrDrawCoverage_Solid, nullptr,
                p.image(planImage(texture, {2, 2}), PrRect{0, 0, 2, 2}, PrRect{40, 8, 56, 24}, PrDrawExtend_Pad,
                    PrDrawExtend_Pad, PrDrawSampling_Nearest));
        }, &stats);
        // The image is sampled by the nearest sampler, at coordinates that its vertices carry.
        CHECK(drawsOf(stats, "image") == 1);
        checkPixel(pixels, extent, 0, 4, 251, 0, 4, 255, 2);
        checkPixel(pixels, extent, 31, 4, 4, 0, 251, 255, 2);
        checkPixel(pixels, extent, 42, 10, 255, 0, 0, 255);
        checkPixel(pixels, extent, 52, 10, 0, 255, 0, 255);
        checkPixel(pixels, extent, 42, 20, 0, 0, 255, 255);
        checkPixel(pixels, extent, 52, 20, 255, 255, 255, 255);
        prGpuTextureRelease(device, texture);
    });
}

TEST_CASE("draw gpu: shapes that no program of their paint computes draw masked by cells of their coverage") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{96, 32};
        const PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
        };
        const PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{96, 0}, stops, 2);
        PrDrawStats stats{};
        // The executors measure the coverage of curved edges apart, within a few levels.
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            // A circle painted by a gradient, a turned square in a color, an aliased circle, and a gradient's ring.
            const PrDrawPlanShapeRecord circle{
                .quad = quadOf(PrRect{2, 2, 30, 30}),
                .shape = cornerRectOf(PrRect{2, 2, 30, 30}, 14),
            };
            CHECK(p.draw(PrIRect{2, 2, 30, 30}, PrDrawCoverage_CornerRect, circle, p.gradient(gradient)));
            // The turned square's quad holds the center of every pixel that it reaches.
            const PrDrawPlanShapeRecord turned{
                .quad = PrDrawPlanQuad{
                    .rect = PrRect{-10, -10, 10, 10},
                    .toSurface = prAffine2Concat(prAffine2Rotate(0.5f), prAffine2Translate(PrVec2{48, 16})),
                },
                .shape = cornerRectOf(PrRect{-8, -8, 8, 8}, 0),
            };
            CHECK(p.draw(PrIRect{34, 2, 62, 30}, PrDrawCoverage_CornerRect, turned, p.ink(PrColor{0, 1, 0, 1})));
            const PrDrawPlanShapeRecord aliased{
                .quad = quadOf(PrRect{64, 2, 78, 16}),
                .shape = cornerRectOf(PrRect{64, 2, 78, 16}, 7),
            };
            CHECK(p.draw(PrIRect{64, 2, 78, 16}, PrDrawCoverage_CornerRect, aliased, p.ink(kWhite), true));
            const PrDrawPlanRingRecord ring{
                .quad = quadOf(PrRect{64, 16, 94, 30}),
                .outer = cornerRectOf(PrRect{64, 16, 94, 30}, 4),
                .inner = cornerRectOf(PrRect{68, 20, 90, 26}, 1),
            };
            CHECK(p.draw(PrIRect{64, 16, 94, 30}, PrDrawCoverage_Ring, ring, p.gradient(gradient)));
        }, &stats, 8);
        CHECK(drawsOf(stats, "generic") >= 1);
        checkPixel(pixels, extent, 16, 16, 212, 0, 43, 255, 2);
        checkPixel(pixels, extent, 3, 3, 0, 0, 0, 0);
        checkPixel(pixels, extent, 48, 16, 0, 255, 0, 255);
        checkPixel(pixels, extent, 35, 3, 0, 0, 0, 0);
        checkPixel(pixels, extent, 71, 9, 255, 255, 255, 255);
        checkPixel(pixels, extent, 64, 2, 0, 0, 0, 0);
        checkPixel(pixels, extent, 79, 23, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: images of parts and of copies filtered apart draw by the image program") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{96, 32};
        // A 4 by 4 image of four colors, each 2 by 2.
        uint8_t image[64];
        for (uint32_t y = 0; y < 4; ++y) {
            for (uint32_t x = 0; x < 4; ++x) {
                uint8_t* p = image + (y * 4 + x) * 4;
                uint32_t quarter = (y / 2) * 2 + x / 2;
                p[0] = quarter == 0 || quarter == 3 ? 255 : 0;
                p[1] = quarter == 1 || quarter == 3 ? 255 : 0;
                p[2] = quarter == 2 ? 255 : 0;
                p[3] = 255;
            }
        }
        PrGpuTexture texture = textureOf(device, PrGpuFormat_Rgba8, {4, 4}, image);
        const PrDrawPlanImage planned = planImage(texture, {4, 4});
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            // The top left quarter alone, repeated, each copy filtered on its own.
            p.draw(PrIRect{34, 2, 62, 30}, PrDrawCoverage_Solid, nullptr,
                p.image(planned, PrRect{0, 0, 2, 2}, PrRect{34, 2, 41, 9}, PrDrawExtend_Repeat, PrDrawExtend_Reflect,
                    PrDrawSampling_Linear, prColor16FromColor(kWhite), prAffine2Identity(), true));
            // The bottom right quarter of the texture, extended by Pad.
            p.draw(PrIRect{66, 2, 94, 30}, PrDrawCoverage_Solid, nullptr,
                p.image(planned, PrRect{2, 2, 4, 4}, PrRect{70, 10, 78, 18}, PrDrawExtend_Pad, PrDrawExtend_Pad,
                    PrDrawSampling_Linear));
        }, nullptr, 2);
        // The copies are red everywhere, each filtered within its quarter alone.
        checkPixel(pixels, extent, 34, 2, 255, 0, 0, 255);
        checkPixel(pixels, extent, 40, 8, 255, 0, 0, 255);
        checkPixel(pixels, extent, 61, 29, 255, 0, 0, 255);
        // The part is yellow everywhere, its edges extended.
        checkPixel(pixels, extent, 67, 3, 255, 255, 0, 255);
        checkPixel(pixels, extent, 93, 29, 255, 255, 0, 255);
        prGpuTextureRelease(device, texture);
    });
}

TEST_CASE("draw gpu: clips' shapes mask each program by cells of their coverage, and leave out what they cover") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{128, 64};
        // A gradient under a rounded rectangle, an image outside one, and a rounded rectangle under a turned one.
        const PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
        };
        const PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 0}, stops, 2);
        const uint8_t image[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
        PrGpuTexture texture = textureOf(device, PrGpuFormat_Rgba8, {2, 2}, image);
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            const DrawStreamClip open = p.clip;
            p.clipShape(cornerRectOf(PrRect{4, 4, 60, 60}, 20), prAffine2Identity());
            p.draw(PrIRect{0, 0, 64, 64}, PrDrawCoverage_Solid, nullptr, p.gradient(gradient));
            p.clip = open;
            p.clipShape(cornerRectOf(PrRect{72.5f, 8, 120, 56}, 12), prAffine2Identity(), true);
            p.draw(PrIRect{64, 0, 128, 64}, PrDrawCoverage_Solid, nullptr,
                p.image(planImage(texture, {2, 2}), PrRect{0, 0, 2, 2}, PrRect{64, 0, 128, 64}, PrDrawExtend_Pad,
                    PrDrawExtend_Pad, PrDrawSampling_Nearest));
            // Turned by 30 degrees about (32, 32).
            const float c = prF32Cos(kPrF32Pi / 6);
            const float n = prF32Sin(kPrF32Pi / 6);
            p.clip = open;
            p.clipShape(cornerRectOf(PrRect{-24, -12, 24, 12}, 6), PrAffine2{c, -n, n, c, -(c * 32 + n * 32), n * 32 - c * 32});
            const PrDrawPlanShapeRecord rounded{
                .quad = quadOf(PrRect{8, 8, 56, 56}),
                .shape = cornerRectOf(PrRect{8, 8, 56, 56}, 10),
            };
            CHECK(p.draw(PrIRect{8, 8, 56, 56}, PrDrawCoverage_CornerRect, rounded, p.ink(PrColor{0, 0, 1, 0.5f})));
            p.clip = open;
        });
        // Inside each clip, outside it, and across its edge.
        checkPixel(pixels, extent, 1, 1, 0, 0, 0, 0);
        checkPixel(pixels, extent, 5, 32, 233, 0, 22, 255, 2);
        checkPixel(pixels, extent, 70, 4, 255, 0, 0, 255);
        checkPixel(pixels, extent, 96, 32, 0, 0, 0, 0);
        checkPixel(pixels, extent, 121, 60, 255, 255, 255, 255);
        CHECK(pixelAt(pixels, extent, 32, 4)[3] == 255);
        checkPixel(pixels, extent, 72, 32, 0, 0, 128, 128, 2);
        prGpuTextureRelease(device, texture);
    });
}

TEST_CASE("draw gpu: each kind of gradient, extended each way, draws by a variant of the generic program") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{128, 32};
        // Red to 0.5 and blue past it, a hard stop.
        const PrDrawColorStop stops[4] = {
            {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 0.5f, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 0.5f, .color = PR_COLOR16(0, 0, 1, 1)},
            {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
        };
        // Each over 32 by 16 pixels, whose brush space starts at its box's top left.
        struct Drawn {
            PrIRect box;
            PrDrawBrush brush;
            PrDrawExtend extend;
        };
        const Drawn drawn[] = {
            {{0, 0, 32, 16}, prDrawBrushLinear(PrVec2{0, 0}, PrVec2{16, 0}, stops, 4), PrDrawExtend_Pad},
            {{32, 0, 64, 16}, prDrawBrushLinear(PrVec2{0, 0}, PrVec2{16, 0}, stops, 4), PrDrawExtend_Repeat},
            {{64, 0, 96, 16}, prDrawBrushLinear(PrVec2{0, 0}, PrVec2{16, 0}, stops, 4), PrDrawExtend_Reflect},
            {{96, 0, 128, 16}, prDrawBrushRadial(PrVec2{16, 8}, 0, PrVec2{16, 8}, 16, stops, 4), PrDrawExtend_Pad},
            // A start circle within the end circle and touching it: the parameter is a root of a linear equation.
            {{0, 16, 32, 32}, prDrawBrushRadial(PrVec2{0, 8}, 0, PrVec2{8, 8}, 8, stops, 4), PrDrawExtend_Pad},
            {{32, 16, 64, 32}, prDrawBrushConic(PrVec2{16, 8}, 0, stops, 4), PrDrawExtend_Pad},
            {{64, 16, 96, 32}, prDrawBrushDiamond(PrVec2{16, 8}, PrVec2{8, 8}, stops, 4), PrDrawExtend_Pad},
            {{96, 16, 128, 32}, prDrawBrushDiamond(PrVec2{16, 8}, PrVec2{8, 8}, stops, 4), PrDrawExtend_Repeat},
        };
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            for (const Drawn& d : drawn) {
                PrDrawBrush brush = d.brush;
                brush.extend = d.extend;
                const PrAffine2 fromSurface = prAffine2Translate(PrVec2{-float(d.box.left), -float(d.box.top)});
                p.draw(d.box, PrDrawCoverage_Solid, nullptr, p.gradient(brush, fromSurface));
            }
        }, &stats);
        // A draw of the generic program's variant of each kind and extend, a diamond's that of a linear gradient, and
        // none by another program.
        CHECK(drawsOf(stats, "generic") == 6);
        auto red = [&](uint32_t x, uint32_t y) { checkPixel(pixels, extent, x, y, 255, 0, 0, 255); };
        auto blue = [&](uint32_t x, uint32_t y) { checkPixel(pixels, extent, x, y, 0, 0, 255, 255); };
        // Linear: t is (x + 0.5) / 16 from each box's left.
        red(7, 4);
        blue(8, 4);
        blue(30, 4);
        red(32 + 20, 4);
        blue(32 + 28, 4);
        blue(64 + 20, 4);
        red(64 + 28, 4);
        // Radial: the distance from the center over 16.
        red(96 + 16, 8);
        blue(96 + 30, 8);
        // Focal: |p|^2 / (16 p.x) from the start.
        red(4, 16 + 8);
        blue(12, 16 + 8);
        // Conic: the turn from +x, toward +y.
        red(32 + 28, 16 + 12);
        blue(32 + 28, 16 + 3);
        // Diamond: |dx| / 8 + |dy| / 8, padded, then repeated.
        red(64 + 16, 16 + 8);
        blue(64 + 26, 16 + 8);
        red(96 + 26, 16 + 8);
        blue(96 + 16, 16 + 13);
    });
}

TEST_CASE("draw gpu: an image of Y'CbCr draws as the picture's RGB, in its planes or through its resolve") {
    onEachTier([](PrGpuDevice* device) {
        const PrGpuTextureUsageFlags sampled = PrGpuTextureUsageFlag_Sampled;
        if (!prGpuDeviceSupportsFormat(device, PrGpuFormat_Gbr8Biplanar420, sampled))
            return;
        const PrUVec2 extent{64, 32};
        // 8 by 8 luma that steps along x and y, and chroma alike everywhere, so that its filtering changes nothing.
        uint8_t luma[8][8];
        for (uint32_t y = 0; y < 8; ++y) {
            for (uint32_t x = 0; x < 8; ++x)
                luma[y][x] = uint8_t(16 + 25 * x + 2 * y);
        }
        uint8_t chroma[4][8];
        for (uint32_t y = 0; y < 4; ++y) {
            for (uint32_t x = 0; x < 4; ++x) {
                chroma[y][2 * x] = 90;
                chroma[y][2 * x + 1] = 170;
            }
        }
        PrColorYcbcr ycbcr{.bitDepth = 8, .siting = PrColorChromaSiting_Left, .subsamplingX = 1, .subsamplingY = 1};
        REQUIRE(prColorYcbcrFromCicp(1, 1, false, &ycbcr));
        PrGpuTextureDesc pictureDesc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, {8, 8}, sampled);
        PrGpuTexture picture{};
        REQUIRE(prGpuTextureCreate(device, &pictureDesc, &picture) == PrStatus_Ok);
        PrGpuTextureRegion lumaRegion = prGpuTextureRegion2d({0, 0}, {8, 8});
        prGpuTextureUpload(device, picture, &lumaRegion, luma, 8, 0);
        PrGpuTextureRegion chromaRegion = prGpuTextureRegion2d({0, 0}, {4, 4});
        chromaRegion.plane = 1;
        prGpuTextureUpload(device, picture, &chromaRegion, chroma, 8, 0);
        // The same picture converted on the CPU, as opaque RGB texels.
        float matrix[12];
        prColorYcbcrMatrix(&ycbcr, 8, matrix);
        uint8_t texels[8 * 8 * 4];
        for (uint32_t y = 0; y < 8; ++y) {
            for (uint32_t x = 0; x < 8; ++x) {
                const float sample[3] = {float(luma[y][x]) / 255, 90.0f / 255, 170.0f / 255};
                for (uint32_t c = 0; c < 3; ++c) {
                    const float* row = matrix + c * 4;
                    float v = row[0] * sample[0] + row[1] * sample[1] + row[2] * sample[2] + row[3];
                    texels[(y * 8 + x) * 4 + c] = uint8_t(prF32Clamp(v, 0, 1) * 255 + 0.5f);
                }
                texels[(y * 8 + x) * 4 + 3] = 255;
            }
        }
        PrGpuTexture rgb = textureOf(device, PrGpuFormat_Rgba8, {8, 8}, texels);
        PrDrawStats stats{};
        auto draw = [&](PrDrawPlanImage image, PrDrawSampling sampling) {
            return render(device, extent, [&](Plan& p) {
                p.drawPass(0);
                p.draw(PrIRect{4, 4, 60, 28}, PrDrawCoverage_Solid, nullptr,
                    p.image(image, PrRect{0, 0, 8, 8}, PrRect{4, 4, 60, 28}, PrDrawExtend_Pad, PrDrawExtend_Pad,
                        sampling));
            }, &stats);
        };
        // Nearest samples the planes, and a cubic the resolve, each by the image program. (Filtering the planes differs
        // from filtering RGB where the conversion clamps.)
        const PrDrawSampling samplings[] = {PrDrawSampling_Nearest, PrDrawSampling_Cubic};
        for (PrDrawSampling sampling : samplings) {
            CAPTURE(sampling);
            Array<uint8_t> drawn = draw(PrDrawPlanImage{
                .texture = picture,
                .format = PrGpuFormat_Gbr8Biplanar420,
                .alpha = PrTextureAlpha_None,
                .extent = {8, 8},
                .levelCount = 1,
                .ycbcr = ycbcr,
            }, sampling);
            CHECK(drawsOf(stats, "image") == 1);
            Array<uint8_t> expected = draw(planImage(rgb, {8, 8}, PrTextureAlpha_None), sampling);
            CHECK(maxDifference(drawn, expected) <= 2);
            // The picture's color shows: luma alone would leave the pixels gray.
            const uint8_t* middle = pixelAt(drawn, extent, 32, 16);
            CHECK(middle[0] != middle[2]);
        }
        prGpuTextureRelease(device, rgb);
        prGpuTextureRelease(device, picture);
    });
}

TEST_CASE("draw gpu: an image in a layer of an array texture draws that layer, in every draw that samples it") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{48, 16};
        // Two layers of one texel each: red, then green.
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
        desc.kind = PrGpuTextureKind_2dArray;
        desc.extent.depth = 2;
        PrGpuTexture array{};
        REQUIRE(prGpuTextureCreate(device, &desc, &array) == PrStatus_Ok);
        const uint8_t layers[2][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}};
        for (uint16_t layer = 0; layer < 2; ++layer) {
            PrGpuTextureRegion region = prGpuTextureRegion2d({0, 0}, {1, 1});
            region.firstLayer = layer;
            prGpuTextureUpload(device, array, &region, layers[layer], 4, 0);
        }
        // Three squares, each of an image: the first two of layer 1, the last of layer 0.
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            for (uint32_t k = 0; k < 3; ++k) {
                PrDrawPlanImage image = planImage(array, {1, 1});
                image.layer = k < 2 ? 1u : 0u;
                const PrIRect box{int32_t(k * 16), 0, int32_t(k * 16 + 16), 16};
                p.draw(box, PrDrawCoverage_Solid, nullptr,
                    p.image(image, PrRect{0, 0, 1, 1}, prRectFromIRect(box), PrDrawExtend_Pad, PrDrawExtend_Pad,
                        PrDrawSampling_Nearest));
            }
        });
        checkPixel(pixels, extent, 8, 8, 0, 255, 0, 255);
        checkPixel(pixels, extent, 24, 8, 0, 255, 0, 255);
        checkPixel(pixels, extent, 40, 8, 255, 0, 0, 255);
        prGpuTextureRelease(device, array);
    });
}

TEST_CASE("draw gpu: layers composite through views, packed into one texture") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{64, 16};
        // Four small layers, each a color, composited at half opacity.
        const PrColor colors[4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 1}};
        PrDrawStats stats{};
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            PrIRect boxes[4];
            uint32_t views[4];
            for (uint32_t k = 0; k < 4; ++k) {
                boxes[k] = PrIRect{int32_t(k * 16 + 2), 2, int32_t(k * 16 + 14), 14};
                const uint32_t surface = p.surface(boxes[k]);
                p.drawPass(surface);
                p.fill(boxes[k], colors[k]);
                views[k] = p.view(surface);
            }
            p.drawPass(0);
            for (uint32_t k = 0; k < 4; ++k)
                p.view(p.slot(views[k]), boxes[k], color16(0.5f, 0.5f, 0.5f, 0.5f), p.ink(kWhite));
        }, &stats);
        checkPixel(pixels, extent, 8, 8, 128, 0, 0, 128);
        checkPixel(pixels, extent, 24, 8, 0, 128, 0, 128);
        checkPixel(pixels, extent, 40, 8, 0, 0, 128, 128);
        checkPixel(pixels, extent, 56, 8, 128, 128, 128, 128);
        checkPixel(pixels, extent, 1, 8, 0, 0, 0, 0);
        // The four layers share one texture and one render pass, besides the target's, and each view of one surface is
        // drawn by the image program, in one draw.
        CHECK(stats.devicePasses == 2);
        CHECK(drawsOf(stats, "image") >= 1);
    });
}

TEST_CASE("draw gpu: a view of a surface of color or of one channel, or masked, draws by an image variant") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{48, 16};
        // Red in the middle of the first square, a mask of one channel in the middle of the second, and red under a
        // circle's clip in the third.
        const PrIRect boxes[3] = {{4, 4, 12, 12}, {20, 4, 28, 12}, {32, 0, 48, 16}};
        const PrDrawSurfaceFormat formats[3] = {
            PrDrawSurfaceFormat_Color8, PrDrawSurfaceFormat_Coverage8, PrDrawSurfaceFormat_Color8,
        };
        const PrColor colors[3] = {{1, 0, 0, 1}, {1, 1, 1, 1}, {1, 0, 0, 1}};
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            uint32_t views[3];
            for (uint32_t k = 0; k < 3; ++k) {
                const uint32_t surface = p.surface(boxes[k], formats[k]);
                p.drawPass(surface);
                p.fill(boxes[k], colors[k]);
                views[k] = p.view(surface);
            }
            p.drawPass(0);
            const DrawStreamClip open = p.clip;
            for (uint32_t k = 0; k < 3; ++k) {
                if (k == 2)
                    p.clipShape(cornerRectOf(PrRect{34, 2, 46, 14}, 6), prAffine2Identity());
                p.view(p.slot(views[k]), PrIRect{int32_t(k * 16), 0, int32_t(k * 16 + 16), 16}, color16(1, 1, 1, 1),
                    p.ink(kWhite));
            }
            p.clip = open;
        });
        checkPixel(pixels, extent, 8, 8, 255, 0, 0, 255);
        checkPixel(pixels, extent, 1, 1, 0, 0, 0, 0);
        checkPixel(pixels, extent, 24, 8, 0, 0, 0, 255);
        checkPixel(pixels, extent, 17, 8, 0, 0, 0, 0);
        checkPixel(pixels, extent, 40, 8, 255, 0, 0, 255);
        checkPixel(pixels, extent, 34, 2, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: clips of rectangles, shapes and masks") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{48, 16};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            // A mask: the left half of its box.
            const uint32_t mask = p.surface(PrIRect{32, 0, 48, 16}, PrDrawSurfaceFormat_Coverage8);
            p.drawPass(mask);
            p.fill(PrIRect{32, 0, 40, 16}, kWhite);
            const uint32_t maskView = p.view(mask);
            p.drawPass(0);
            const DrawStreamClip open = p.clip;
            p.clipMask(p.slot(maskView));
            p.fill(PrIRect{32, 0, 48, 16}, kWhite);
            p.clip = open;
            p.clipRect(PrRect{2.5f, 0, 14, 16});
            p.fill(PrIRect{0, 0, 16, 16}, kWhite);
            p.clip = open;
            p.clipShape(cornerRectOf(PrRect{16, 0, 32, 16}, 8), prAffine2Identity());
            p.fill(PrIRect{16, 0, 32, 16}, kWhite);
            p.clip = open;
        });
        checkPixel(pixels, extent, 2, 8, 128, 128, 128, 128);
        checkPixel(pixels, extent, 8, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 14, 8, 0, 0, 0, 0);
        checkPixel(pixels, extent, 24, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 16, 0, 0, 0, 0, 0);
        checkPixel(pixels, extent, 36, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 44, 8, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: a clip's rounded rectangle covers a shape, a gradient and a color alike") {
    onEachTier([](PrGpuDevice* device) {
        // A rounded rectangle, a gradient and a solid color, each unmasked beside one under a circle's clip.
        const PrUVec2 extent{96, 32};
        const PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
        };
        const PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{96, 0}, stops, 2);
        // The executors measure the coverage of curved edges apart, within a few levels.
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            p.drawPass(0);
            const DrawStreamClip open = p.clip;
            for (uint32_t half = 0; half < 2; ++half) {
                const int32_t x = int32_t(half * 16);
                const float fx = float(x);
                auto clipped = [&](uint32_t k) {
                    p.clip = open;
                    if (half != 0)
                        p.clipShape(cornerRectOf(PrRect{float(k * 32) + 16, 0, float(k * 32) + 32, 16}, 8),
                            prAffine2Identity());
                };
                const PrDrawPlanShapeRecord rounded{
                    .quad = quadOf(PrRect{fx, 0, fx + 16, 16}),
                    .shape = cornerRectOf(PrRect{fx, 0, fx + 16, 16}, 2),
                };
                clipped(0);
                CHECK(p.draw(PrIRect{x, 0, x + 16, 16}, PrDrawCoverage_CornerRect, rounded, p.ink(kWhite)));
                clipped(1);
                p.draw(PrIRect{32 + x, 0, 48 + x, 16}, PrDrawCoverage_Solid, nullptr, p.gradient(gradient));
                clipped(2);
                p.fill(PrIRect{64 + x, 0, 80 + x, 16}, PrColor{0, 1, 0, 1});
            }
            p.clip = open;
        }, nullptr, 2);
        // Each unmasked half whole, and each masked half within its circle alone.
        checkPixel(pixels, extent, 8, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 24, 8, 255, 255, 255, 255);
        checkPixel(pixels, extent, 17, 1, 0, 0, 0, 0);
        CHECK(pixelAt(pixels, extent, 40, 8)[3] == 255);
        CHECK(pixelAt(pixels, extent, 56, 8)[3] == 255);
        checkPixel(pixels, extent, 49, 1, 0, 0, 0, 0);
        checkPixel(pixels, extent, 72, 8, 0, 255, 0, 255);
        checkPixel(pixels, extent, 88, 8, 0, 255, 0, 255);
        checkPixel(pixels, extent, 81, 1, 0, 0, 0, 0);
        checkPixel(pixels, extent, 88, 24, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: a view of color masks any program by its alpha, and a shape any rectangle by cells") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{64, 16};
        const PrDrawColorStop stops[2] = {
            {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
            {.offset = 1, .color = PR_COLOR16(1, 0, 0, 1)},
        };
        const PrDrawBrush gradient = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 0}, stops, 2);
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            // A mask of color, whose alpha is one at the left half of its box and a half at the right; and a mask of
            // one channel, the left half of its box.
            const uint32_t colorMask = p.surface(PrIRect{0, 0, 32, 16}, PrDrawSurfaceFormat_Color8);
            p.drawPass(colorMask);
            p.fill(PrIRect{0, 0, 16, 16}, PrColor{0, 0, 0, 1});
            p.fill(PrIRect{16, 0, 32, 16}, PrColor{0, 0, 0, 0.5f});
            const uint32_t channelMask = p.surface(PrIRect{32, 0, 48, 16}, PrDrawSurfaceFormat_Coverage8);
            p.drawPass(channelMask);
            p.fill(PrIRect{32, 0, 40, 16}, kWhite);
            const uint32_t colorView = p.view(colorMask);
            const uint32_t channelView = p.view(channelMask);
            p.drawPass(0);
            const DrawStreamClip open = p.clip;
            p.clipMask(p.slot(colorView));
            p.draw(PrIRect{0, 0, 32, 16}, PrDrawCoverage_Solid, nullptr, p.gradient(gradient));
            p.clip = open;
            p.clipMask(p.slot(channelView));
            p.draw(PrIRect{32, 0, 48, 16}, PrDrawCoverage_Solid, nullptr, p.gradient(gradient));
            // A circle's clip, cut by a rectangle of other than whole pixels.
            p.clip = open;
            p.clipRect(PrRect{48, 0.5f, 64, 15.5f});
            p.clipShape(cornerRectOf(PrRect{48, 0, 64, 16}, 8), prAffine2Identity());
            p.draw(PrIRect{48, 0, 64, 16}, PrDrawCoverage_Solid, nullptr, p.gradient(gradient));
            p.clip = open;
        });
        checkPixel(pixels, extent, 8, 8, 255, 0, 0, 255);
        checkPixel(pixels, extent, 24, 8, 128, 0, 0, 128);
        checkPixel(pixels, extent, 36, 8, 255, 0, 0, 255);
        checkPixel(pixels, extent, 44, 8, 0, 0, 0, 0);
        checkPixel(pixels, extent, 56, 8, 255, 0, 0, 255);
        // The top row's pixels are half within the rectangle.
        CHECK(pixelAt(pixels, extent, 56, 0)[3] > 100);
        CHECK(pixelAt(pixels, extent, 56, 0)[3] < 135);
        checkPixel(pixels, extent, 49, 1, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: filter steps") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            // A source square, blurred along x and y by a kernel of radius 2, then offset and composited.
            const uint32_t source = p.surface(PrIRect{0, 0, 32, 32}, PrDrawSurfaceFormat_ColorF16);
            p.drawPass(source);
            p.fill(PrIRect{12, 12, 20, 20}, kWhite);
            // The kernel: radius 2, weights 0.4, 0.2, 0.1.
            const float kernel[] = {2, 0.4f, 0.2f, 0.1f};
            PrDrawPlanStep blurX{.box = {0, 0, 32, 32}, .inputs = {p.view(source), 0, 0}, .op = PrDrawStepOp_BlurX};
            blurX.values[2] = 32;
            blurX.values[3] = 32;
            const uint32_t across = p.surface(PrIRect{0, 0, 32, 32}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(across, blurX, kernel);
            PrDrawPlanStep blurY = blurX;
            blurY.op = PrDrawStepOp_BlurY;
            blurY.inputs[0] = p.view(across);
            const uint32_t down = p.surface(PrIRect{0, 0, 32, 32}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(down, blurY, kernel);
            PrDrawPlanStep offset{.box = {0, 0, 32, 32}, .inputs = {p.view(down), 0, 0}, .op = PrDrawStepOp_Offset};
            offset.values[0] = 4;
            const uint32_t moved = p.surface(PrIRect{0, 0, 32, 32}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(moved, offset);
            const uint32_t movedView = p.view(moved);
            p.drawPass(0);
            p.view(p.slot(movedView), PrIRect{0, 0, 32, 32}, color16(1, 1, 1, 1), p.ink(kWhite));
        });
        CHECK(alphaSum(pixels) == doctest::Approx(64).epsilon(0.02));
        checkPixel(pixels, extent, 20, 16, 255, 255, 255, 255);
        // The edge, moved 4 pixels right: 0.4 + 0.2 + 0.1 of the way in along x, 1 along y.
        CHECK(pixelAt(pixels, extent, 16, 16)[3] == doctest::Approx(0.7 * 255).epsilon(0.02));
        checkPixel(pixels, extent, 4, 16, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: a head reads its input as transparent past what it reads, whatever holds the input") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            // A white square, blurred along x within the left half, and moved by a pixel over a view of the square over
            // blue, each step's result composited into the target's halves.
            const uint32_t source = p.surface(PrIRect{0, 0, 32, 32}, PrDrawSurfaceFormat_ColorF16);
            p.drawPass(source);
            p.fill(PrIRect{8, 8, 24, 24}, kWhite);
            const float kernel[] = {2, 0.4f, 0.2f, 0.1f};
            PrDrawPlanStep blur{.box = {0, 0, 32, 16}, .inputs = {p.view(source), 0, 0}, .op = PrDrawStepOp_BlurX};
            blur.values[2] = 16;
            blur.values[3] = 32;
            const uint32_t blurred = p.surface(PrIRect{0, 0, 32, 16}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(blurred, blur, kernel);
            PrDrawPlanStep offset{
                .box = {0, 16, 32, 32},
                .inputs = {p.view(source, 0, color16(0, 0, 1, 1)), 0, 0},
                .op = PrDrawStepOp_Offset,
            };
            offset.values[0] = 1;
            const uint32_t moved = p.surface(PrIRect{0, 16, 32, 32}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(moved, offset);
            const uint32_t blurredView = p.view(blurred);
            const uint32_t movedView = p.view(moved);
            p.drawPass(0);
            p.view(p.slot(blurredView), PrIRect{0, 0, 32, 16}, color16(1, 1, 1, 1), p.ink(kWhite));
            p.view(p.slot(movedView), PrIRect{0, 16, 32, 32}, color16(1, 1, 1, 1), p.ink(kWhite));
        });
        // The blur reads the square up to x = 16 alone: 0.1 + 0.2 of it at 16, and none past 18.
        checkPixel(pixels, extent, 12, 12, 255, 255, 255, 255);
        CHECK(pixelAt(pixels, extent, 16, 12)[3] == doctest::Approx(0.3 * 255).epsilon(0.03));
        checkPixel(pixels, extent, 20, 12, 0, 0, 0, 0);
        // The square over blue, moved right by a pixel, which is blue left of the square and wherever it reads.
        checkPixel(pixels, extent, 0, 20, 0, 0, 255, 255);
        checkPixel(pixels, extent, 8, 20, 0, 0, 255, 255);
        checkPixel(pixels, extent, 9, 20, 255, 255, 255, 255);
        checkPixel(pixels, extent, 28, 20, 0, 0, 255, 255);
    });
}

TEST_CASE("draw gpu: point steps and a fused drop shadow") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 16};
        Array<uint8_t> pixels = render(device, extent, [](Plan& p) {
            // A source of two squares, its alpha blurred into a surface of one channel, a drop shadow under it, then
            // color filters, the last of which steps into the target.
            const uint32_t source = p.surface(PrIRect{0, 0, 32, 16}, PrDrawSurfaceFormat_ColorF16);
            p.drawPass(source);
            p.fill(PrIRect{4, 4, 12, 12}, PrColor{1, 0, 0, 1});
            p.fill(PrIRect{18, 4, 26, 12}, PrColor{0, 1, 0, 0.5f});
            const uint32_t sourceView = p.view(source);
            const float kernel[] = {1, 0.5f, 0.25f};
            PrDrawPlanStep blur{
                .box = {0, 0, 32, 16},
                .inputs = {sourceView, 0, 0},
                .op = PrDrawStepOp_BlurX,
                .flags = PrDrawStepFlag_Alpha,
            };
            blur.values[2] = 32;
            blur.values[3] = 16;
            const uint32_t alpha = p.surface(PrIRect{0, 0, 32, 16}, PrDrawSurfaceFormat_AlphaF16);
            p.stepPass(alpha, blur, kernel);
            PrDrawPlanStep shadow{
                .box = {0, 0, 32, 16},
                .inputs = {sourceView, p.view(alpha), 0},
                .op = PrDrawStepOp_Shadow,
            };
            shadow.values[0] = 2;
            shadow.values[1] = 2;
            shadow.values[4] = 1;
            shadow.values[5] = 0.5f;
            shadow.values[7] = 1;
            shadow.values[8] = 1;
            const uint32_t shadowed = p.surface(PrIRect{0, 0, 32, 16}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(shadowed, shadow);
            // Red to blue, by a matrix of straight color.
            const float swap[20] = {0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0};
            PrDrawPlanStep matrix{
                .box = {0, 0, 32, 16},
                .inputs = {p.view(shadowed), 0, 0},
                .op = PrDrawStepOp_ColorMatrix,
            };
            const uint32_t swapped = p.surface(PrIRect{0, 0, 32, 16}, PrDrawSurfaceFormat_ColorF16);
            p.stepPass(swapped, matrix, swap);
            PrDrawPlanStep over{
                .box = {0, 0, 32, 16},
                .inputs = {p.view(swapped), sourceView, 0},
                .op = PrDrawStepOp_Composite,
            };
            over.values[0] = PrDrawComposite_SourceOver;
            p.stepPass(0, over);
        });
        checkPixel(pixels, extent, 8, 8, 0, 0, 255, 255);
        CHECK(pixelAt(pixels, extent, 13, 13)[3] > 0);
        checkPixel(pixels, extent, 1, 1, 0, 0, 0, 0);
    });
}

TEST_CASE("draw gpu: a knockout draw composites over transparent") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{16, 16};
        const bool targetReads = (prGpuDeviceInfo(device).features & PrGpuFeatureFlag_TargetReads) != 0;
        Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
            const uint32_t layer = p.surface(PrIRect{0, 0, 16, 16});
            p.drawPass(layer);
            p.fill(PrIRect{0, 0, 16, 16}, PrColor{1, 0, 0, 1});
            // The knockout reads the destination: from the target where the device reads it, or else from a snapshot.
            if (!targetReads) {
                const uint32_t snapshot = p.surface(PrIRect{0, 0, 16, 16});
                p.copyPass(snapshot, layer, PrIRect{4, 4, 12, 12});
                p.drawPass(layer, 0, p.view(snapshot));
            }
            CHECK(p.draw(PrIRect{4, 4, 12, 12}, PrDrawCoverage_Rect, quadOf(PrRect{4, 4, 11.5f, 12}),
                p.ink(PrColor{0, 0, 1, 0.5f}, PrDrawComposite_SourceOver, PrDrawBlendMode_Normal, false, true)));
            const uint32_t view = p.view(layer);
            p.drawPass(0);
            p.view(p.slot(view), PrIRect{0, 0, 16, 16}, color16(1, 1, 1, 1), p.ink(kWhite));
        });
        checkPixel(pixels, extent, 6, 6, 0, 0, 128, 128);
        checkPixel(pixels, extent, 11, 6, 128, 0, 64, 191);
        checkPixel(pixels, extent, 2, 2, 255, 0, 0, 255);
    });
}

TEST_CASE("draw gpu: draws that read the destination") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{16, 16};
        auto multiply = [](Plan& p) {
            p.draw(PrIRect{4, 4, 12, 12}, PrDrawCoverage_Solid, nullptr,
                p.ink(PrColor{0.5f, 1, 1, 1}, PrDrawComposite_SourceOver, PrDrawBlendMode_Multiply));
        };
        // Through a snapshot: the play draws into a root surface that the target composites, and a copy pass takes the
        // snapshot that the multiplying draw reads.
        Array<uint8_t> snapshotted = render(device, extent, [&](Plan& p) {
            const uint32_t root = p.surface(PrIRect{0, 0, 16, 16});
            const uint32_t snapshot = p.surface(PrIRect{0, 0, 16, 16});
            p.drawPass(root);
            p.fill(PrIRect{0, 0, 16, 16}, PrColor{1, 0.5f, 0, 1});
            p.copyPass(snapshot, root, PrIRect{4, 4, 12, 12});
            p.drawPass(root, 0, p.view(snapshot));
            multiply(p);
            const uint32_t view = p.view(root);
            p.drawPass(0);
            p.view(p.slot(view), PrIRect{0, 0, 16, 16}, color16(1, 1, 1, 1), p.ink(kWhite));
        });
        checkPixel(snapshotted, extent, 8, 8, 128, 128, 0, 255);
        checkPixel(snapshotted, extent, 2, 2, 255, 128, 0, 255);
        // From the target, where the device reads it.
        if ((prGpuDeviceInfo(device).features & PrGpuFeatureFlag_TargetReads) != 0) {
            Array<uint8_t> pixels = render(device, extent, [&](Plan& p) {
                p.drawPass(0);
                p.fill(PrIRect{0, 0, 16, 16}, PrColor{1, 0.5f, 0, 1});
                multiply(p);
            });
            checkPixel(pixels, extent, 8, 8, 128, 128, 0, 255);
            CHECK(maxDifference(pixels, snapshotted) <= 1);
        }
    });
}

TEST_CASE("draw gpu: a plan's passes are kept between its prepares") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        Runner runner(device, extent);
        Plan p(extent, runner.flags());
        p.drawPass(0);
        // Enough draws that the pass's records outweigh the frame's own data, which each prepare uploads.
        for (uint32_t k = 0; k < 16; ++k) {
            const float x = float(k % 4 * 8);
            const float y = float(k / 4 * 8);
            const PrRect rect{x, y, x + 8, y + 8};
            const PrDrawPlanShapeRecord circle{.quad = quadOf(rect), .shape = cornerRectOf(rect, 4)};
            CHECK(p.draw(prIRectRoundOut(rect), PrDrawCoverage_CornerRect, circle, p.ink(PrColor{1, 1, 1, 0.25f})));
        }
        const PrDrawPlan* plan = p.finish();
        Array<uint8_t> first = runner.run(plan);
        uint64_t firstUpload = runner.stats.uploadBytes;
        // The first prepare streams the pass's records, and the second, which draws them again, stores them.
        Array<uint8_t> second = runner.run(plan);
        CHECK(maxDifference(first, second) == 0);
        Array<uint8_t> third = runner.run(plan);
        CHECK(maxDifference(first, third) == 0);
        CHECK(runner.stats.uploadBytes < firstUpload / 2);
    });
}

TEST_CASE("draw gpu: a cancelled prepare's page uploads serve the prepares after it") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{32, 32};
        uint8_t texels[16 * 16];
        for (uint32_t i = 0; i < 16 * 16; ++i)
            texels[i] = uint8_t((i % 16) * 16);
        const PrDrawPlanAtlasEntry entries[] = {{.texel = {0, 0}, .extent = {16, 4}, .origin = {12, 20}, .page = 0}};
        // A plan of a circle, then one of the circle and glyphs of a page new to it.
        auto build = [&](Plan& p, bool glyphs, bool changed) {
            if (glyphs)
                p.pages.push(PrDrawPlanPage{
                    .texels = PrPixelView{texels, 16, {16, 16}},
                    .changed = changed ? PrIRect{0, 0, 16, 16} : PrIRect{},
                    .id = 9,
                });
            p.drawPass(0);
            const PrDrawPlanShapeRecord circle{
                .quad = quadOf(PrRect{20, 2, 28, 10}),
                .shape = cornerRectOf(PrRect{20, 2, 28, 10}, 4),
            };
            CHECK(p.draw(PrIRect{20, 2, 28, 10}, PrDrawCoverage_CornerRect, circle, p.ink(PrColor{1, 0, 0, 1})));
            if (glyphs)
                p.atlas(entries, p.ink(PrColor{0, 1, 0, 1}));
        };
        Array<uint8_t> expected = render(device, extent, [&](Plan& p) { build(p, true, true); });
        checkPixel(expected, extent, 24, 6, 255, 0, 0, 255);
        checkPixel(expected, extent, 12 + 5, 21, 0, 80, 0, 80);
        // The prepare that uploads the page is cancelled. The same plan prepared again, whose page changes the executor
        // holds as uploaded, renders what a fresh executor does.
        for (uint32_t anew = 0; anew < 2; ++anew) {
            CAPTURE(anew);
            Runner runner(device, extent);
            Plan circle(extent, runner.flags());
            build(circle, false, false);
            runner.run(circle.finish(1));
            Plan glyphs(extent, runner.flags());
            build(glyphs, true, true);
            runner.cancel(glyphs.finish(2));
            // So does a plan made anew, which changes nothing of the page, as the next plan of the atlas does.
            Plan again(extent, runner.flags());
            build(again, true, anew == 0);
            CHECK(maxDifference(runner.run(again.finish(anew == 0 ? 2 : 3)), expected) == 0);
        }
    });
}

TEST_CASE("draw gpu: kept surfaces outlive the plans that draw them") {
    onEachTier([](PrGpuDevice* device) {
        const PrUVec2 extent{16, 16};
        constexpr uint64_t kKey = 0x51;
        Runner runner(device, extent);
        // A plan that reads the kept surface over the target, and first draws it if `draws`, and releases it first if
        // `releases`.
        auto reader = [&](Plan& p, bool draws, bool releases) {
            if (releases)
                p.releases.push(kKey);
            const uint32_t kept = p.surface(PrIRect{0, 0, 8, 8}, PrDrawSurfaceFormat_Color8, PrDrawSurfaceKind_Kept,
                kKey, draws ? PrDrawSurfaceFlag_Drawn : 0);
            if (draws) {
                p.drawPass(kept);
                p.fill(PrIRect{0, 0, 8, 8}, PrColor{0, 1, 0, 1});
            }
            const uint32_t view = p.view(kept);
            p.drawPass(0);
            p.view(p.slot(view), PrIRect{0, 0, 16, 16}, color16(1, 1, 1, 1), p.ink(kWhite));
        };
        // The first plan draws the kept surface; the second only reads it.
        Plan drawn(extent, runner.flags());
        reader(drawn, true, false);
        Array<uint8_t> first = runner.run(drawn.finish(1));
        checkPixel(first, extent, 4, 4, 0, 255, 0, 255);
        Plan read(extent, runner.flags());
        reader(read, false, false);
        Array<uint8_t> second = runner.run(read.finish(2));
        CHECK(maxDifference(first, second) == 0);
        // Released, it reads as transparent.
        Plan released(extent, runner.flags());
        reader(released, false, true);
        Array<uint8_t> third = runner.run(released.finish(3));
        checkPixel(third, extent, 4, 4, 0, 0, 0, 0);
    });
}

TEST_SUITE_END();

TEST_CASE("draw gpu: the public header compiles as C") {
    CHECK(prTestDrawGpuCApi() == 0);
}

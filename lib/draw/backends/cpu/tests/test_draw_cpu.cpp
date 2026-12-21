// The CPU executor runs plans built by hand, of streams that the tests give draws to as the walk does, and its pixels
// are checked against what each draw means.

#include "pr/array.h"
#include "pr/draw_cpu.h"
#include "pr/draw_filter.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/gpu_memory.h"
#include "pr/image_process.h"
#include "pr/mem.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/string.h"
#include "pr/task_select.h"
#include "pr/texture_ycbcr.h"

#include "draw/backends/cpu/src/draw_cpu_executor.h"
#include "draw/backends/cpu/src/draw_cpu_lanes.h"
#include "draw/backends/cpu/src/draw_cpu_sample.h"
#include "draw/tests/draw_test_streams.h"
#include "draw/tests/draw_test_textures.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawCpuCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

PrGpuDevice* memoryDevice() {
    static PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    return device;
}

constexpr PrAffine2 kIdentity{1, 0, 0, 1, 0, 0};

// An executor and a frame of it.
struct Executor {
    PrDrawExecutor* executor;
    PrDrawExecutorFrame* frame;

    explicit Executor(PrTaskPool* PR_NULLABLE pool = nullptr) {
        executor = drawCpuExecutorCreate(memoryDevice(), PrDrawCpuOptions{.pool = pool});
        frame = executor->frameCreateFn(executor);
    }
    ~Executor() {
        frame->destroyFn(frame);
        executor->destroyFn(executor);
    }
};

// How the CPU executor draws streams (PrDrawExecutorFlag_StreamSlots and the others).
PrDrawExecutorFlags cpuFlags() {
    static const PrDrawExecutorFlags flags = [] {
        Executor e;
        return e.executor->capabilities.flags;
    }();
    return flags;
}

// A plan for the CPU executor.
struct Plan : TestPlan {
    explicit Plan(PrUVec2 extent, PrPixelFormat format = PrPixelFormat_Rgba8) : TestPlan(extent, format, cpuFlags()) {}
};

struct Target {
    Array<uint8_t> bytes;
    PrPixels pixels;
    PrPixelFormat format;

    Target(uint32_t width, uint32_t height, PrPixelFormat f = PrPixelFormat_Rgba8) : format(f) {
        uint32_t size = prPixelFormatSize(f);
        bytes = Array<uint8_t>(size_t(width) * height * size);
        prMemZero(bytes.data(), bytes.count());
        pixels = PrPixels{bytes.data(), size_t(width) * size, {width, height}};
    }

    const uint8_t* at(uint32_t x, uint32_t y) const {
        return pixels.data + y * pixels.stride + x * prPixelFormatSize(format);
    }
};

void run(Executor& e, const PrDrawPlan* plan, Target& t) {
    drawCpuFrameRelease(e.frame, plan);
    drawCpuFrameRun(e.frame, plan, t.pixels, nullptr);
}

void run(const PrDrawPlan* plan, Target& t) {
    Executor e;
    run(e, plan, t);
}

// Returns the 8-bit pixel as "r g b a".
String pixel(const Target& t, uint32_t x, uint32_t y) {
    const uint8_t* p = t.at(x, y);
    return format("{} {} {} {}", p[0], p[1], p[2], p[3]);
}

// Returns the sum of the target's alphas in pixels.
double alphaArea(const Target& t) {
    double sum = 0;
    for (uint32_t y = 0; y < t.pixels.extent.y; ++y) {
        for (uint32_t x = 0; x < t.pixels.extent.x; ++x)
            sum += t.at(x, y)[3] / 255.0;
    }
    return sum;
}

// Returns a rect with round corners of `radius`: quarters of ellipses (shape 1).
PrDrawPlanCornerRect cornerRect(PrRect rect, float radius = 0) {
    PrDrawPlanCornerRect c{};
    c.rect = rect;
    for (uint32_t i = 0; i < 4; ++i) {
        c.radii[i] = PrVec2{radius, radius};
        c.shapes[i] = 1;
    }
    return c;
}

PrDrawPlanQuad quad(PrRect rect, PrAffine2 toSurface = kIdentity) {
    return PrDrawPlanQuad{.rect = rect, .toSurface = toSurface};
}

// Returns a texture of the memory device of `format` and `extent`, holding `texels`, rows packed.
PrGpuTexture textureOf(PrGpuFormat format, PrUVec2 extent, const void* texels) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(memoryDevice(), &desc, &texture) == PrStatus_Ok);
    size_t row = size_t(extent.x) * prGpuFormatBlock(format).bytes;
    prGpuTextureWrite(memoryDevice(), texture, PrIVec2{0, 0}, PrPixelView{static_cast<const uint8_t*>(texels), row, extent});
    return texture;
}

// Renders `image` over a target of `extent` in `format`, stretched over `tile` and padded past it, by `sampling`, times
// `color`, premultiplied.
Target drawImage(const PrDrawPlanImage& image, PrUVec2 extent, PrRect tile, PrPixelFormat format,
        PrDrawSampling sampling, PrColor color = PrColor{1, 1, 1, 1}) {
    Target t(extent.x, extent.y, format);
    Plan p(extent, format);
    p.drawPass(0);
    const PrRect texels{0, 0, float(image.extent.x), float(image.extent.y)};
    const DrawStreamInk ink =
        p.image(image, texels, tile, PrDrawExtend_Pad, PrDrawExtend_Pad, sampling, prColor16FromColor(color));
    p.draw(PrIRect{0, 0, int32_t(extent.x), int32_t(extent.y)}, PrDrawCoverage_Solid, nullptr, ink);
    run(p.finish(), t);
    return t;
}

// Renders `image` stretched over a target of `extent` in `format`, by `sampling`, times `color`.
Target drawImage(const PrDrawPlanImage& image, PrUVec2 extent, PrPixelFormat format, PrDrawSampling sampling,
        PrColor color = PrColor{1, 1, 1, 1}) {
    return drawImage(image, extent, PrRect{0, 0, float(extent.x), float(extent.y)}, format, sampling, color);
}

PrDrawPlanImage planImage(PrGpuTexture texture, PrGpuFormat format, PrUVec2 extent,
        PrTextureAlpha alpha = PrTextureAlpha_Premultiplied) {
    return PrDrawPlanImage{.texture = texture, .format = format, .alpha = alpha, .extent = extent, .levelCount = 1};
}

// Returns the half-float pixel (x, y) of a target.
PrColor halfAt(const Target& t, uint32_t x, uint32_t y) {
    PrFloat16 c[4];
    prMemCopy(c, t.at(x, y), sizeof(c));
    return PrColor{prFloat16ToFloat(c[0]), prFloat16ToFloat(c[1]), prFloat16ToFloat(c[2]), prFloat16ToFloat(c[3])};
}

// Returns the alpha of the half-float pixel (x, 0).
float alphaAt(const Target& t, uint32_t x) {
    return halfAt(t, x, 0).a;
}

constexpr PrColor kRed{1, 0, 0, 1};
constexpr PrColor kBlack{0, 0, 0, 1};
constexpr PrColor kWhite{1, 1, 1, 1};

} // namespace

} // namespace pr_impl

using namespace pr;
using namespace pr_impl;

TEST_CASE("the backend's header compiles as C") {
    CHECK(prTestDrawCpuCApi() == 0);
}

TEST_CASE("an opaque draw fills its box, and a pass clears first") {
    Target t(4, 2);
    prMemFill(t.bytes.data(), 7, t.bytes.count());
    Plan p({4, 2});
    p.drawPass(0);
    p.fill(PrIRect{1, 0, 3, 2}, kRed);
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 0 0");
    CHECK(pixel(t, 1, 0) == "255 0 0 255");
    CHECK(pixel(t, 2, 1) == "255 0 0 255");
    CHECK(pixel(t, 3, 1) == "0 0 0 0");
}

TEST_CASE("draws composite in order, by their operators and blend modes") {
    Target t(3, 1, PrPixelFormat_Bgra8);
    Plan p({3, 1}, PrPixelFormat_Bgra8);
    p.drawPass(0);
    p.fill(PrIRect{0, 0, 3, 1}, kRed);
    p.fill(PrIRect{0, 0, 1, 1}, PrColor{0, 0, 1, 0.5f});
    p.draw(PrIRect{1, 0, 2, 1}, PrDrawCoverage_Solid, nullptr,
        p.ink(PrColor{0, 1, 0, 1}, PrDrawComposite_DestinationOut));
    p.draw(PrIRect{2, 0, 3, 1}, PrDrawCoverage_Solid, nullptr,
        p.ink(kWhite, PrDrawComposite_SourceOver, PrDrawBlendMode_Difference));
    run(p.finish(), t);
    // Bgra8: blue, green, red, alpha.
    CHECK(pixel(t, 0, 0) == "128 0 127 255");
    CHECK(pixel(t, 1, 0) == "0 0 0 0");
    CHECK(pixel(t, 2, 0) == "255 255 0 255");
}

TEST_CASE("a rect covers the area of each pixel that it holds") {
    Target t(4, 2);
    Plan p({4, 2});
    p.drawPass(0);
    CHECK(p.draw(PrIRect{0, 0, 3, 2}, PrDrawCoverage_Rect, quad(PrRect{0.5f, 0, 2.5f, 1.5f}), p.ink(kBlack)));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 0 128");
    CHECK(pixel(t, 1, 0) == "0 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 0 0 128");
    CHECK(pixel(t, 1, 1) == "0 0 0 128");
    CHECK(pixel(t, 0, 1) == "0 0 0 64");
}

TEST_CASE("an aliased rect covers the pixels whose centers it holds") {
    Target t(4, 1);
    Plan p({4, 1});
    p.drawPass(0);
    CHECK(p.draw(PrIRect{0, 0, 4, 1}, PrDrawCoverage_Rect, quad(PrRect{0.4f, 0, 2.6f, 1}), p.ink(kBlack), true));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 0 0 255");
    CHECK(pixel(t, 3, 0) == "0 0 0 0");
}

TEST_CASE("a turned rect and a corner rect cover their areas") {
    Target t(40, 40);
    Plan p({40, 40});
    p.drawPass(0);
    // A circle of radius 10 at (12, 12), and a square of side 8 turned a quarter of a half turn about (30, 30).
    const PrDrawPlanShapeRecord circle{quad(PrRect{2, 2, 22, 22}), cornerRect(PrRect{2, 2, 22, 22}, 10)};
    CHECK(p.draw(PrIRect{0, 0, 24, 24}, PrDrawCoverage_CornerRect, circle, p.ink(kBlack)));
    const float c = prF32Cos(0.7853981f);
    const PrAffine2 turn{c, c, -c, c, 30, 30};
    const PrDrawPlanShapeRecord square{quad(PrRect{-4, -4, 4, 4}, turn), cornerRect(PrRect{-4, -4, 4, 4})};
    CHECK(p.draw(PrIRect{24, 24, 40, 40}, PrDrawCoverage_CornerRect, square, p.ink(kBlack)));
    run(p.finish(), t);
    CHECK(alphaArea(t) == doctest::Approx(314.16 + 64).epsilon(0.01));
    CHECK(pixel(t, 12, 12) == "0 0 0 255");
    CHECK(pixel(t, 30, 30) == "0 0 0 255");
    CHECK(pixel(t, 37, 30) == "0 0 0 0");
}

TEST_CASE("a ring covers between its contours, and a wedge keeps the side of its quarter's line") {
    const PrDrawPlanRingRecord ring{
        quad(PrRect{0, 0, 20, 20}), cornerRect(PrRect{0, 0, 20, 20}), cornerRect(PrRect{5, 5, 15, 15}),
    };
    Target t(20, 20);
    Plan p({20, 20});
    p.drawPass(0);
    CHECK(p.draw(PrIRect{0, 0, 20, 20}, PrDrawCoverage_Ring, ring, p.ink(kBlack)));
    run(p.finish(), t);
    CHECK(alphaArea(t) == doctest::Approx(300));
    CHECK(pixel(t, 10, 10) == "0 0 0 0");

    // Red where y < 10.5 and blue elsewhere, as two draws of the ring, each under a wedge whose every quarter keeps one
    // side of a horizontal line between two rows' centers. The red wedge, drawn first, reaches across the line.
    Target sided(20, 20);
    Plan q({20, 20});
    q.drawPass(0);
    const DrawStreamClip open = q.clip;
    for (uint32_t half = 0; half < 2; ++half) {
        PrDrawPlanWedge wedge{.split = PrVec2{10, 10}, .reaching = half == 0 ? 0xfu : 0u};
        const float sign = half == 0 ? -1.0f : 1.0f;
        for (uint32_t k = 0; k < 4; ++k) {
            wedge.lines[k][1] = sign;
            wedge.lines[k][2] = -sign * 10.5f;
        }
        q.clip = open;
        q.clipWedge(wedge, kIdentity);
        CHECK(q.draw(PrIRect{0, 0, 20, 20}, PrDrawCoverage_Ring, ring, q.ink(half == 0 ? kRed : PrColor{0, 0, 1, 1})));
    }
    run(q.finish(), sided);
    CHECK(pixel(sided, 1, 1) == "255 0 0 255");
    CHECK(pixel(sided, 1, 18) == "0 0 255 255");
    // The line halves the pixels of row 10, which red covers whole and blue half of, over it: nothing under the ring
    // shows on the line.
    CHECK(sided.at(1, 10)[2] == 128);
    CHECK(sided.at(1, 10)[0] == 127);
    CHECK(sided.at(1, 10)[3] == 255);
    CHECK(pixel(sided, 1, 9) == "255 0 0 255");
}

TEST_CASE("a path fills by its rule") {
    const PrVec2 whole[] = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    const PrVec2 left[] = {{0, 0}, {5, 0}, {5, 10}, {0, 10}};
    TestPolyline polyline;
    polyline.contour(whole).contour(left);
    Target t(10, 10);
    Plan p({10, 10});
    p.drawPass(0);
    p.path(polyline.polyline, PrPathFillRule_EvenOdd, p.ink(kBlack));
    run(p.finish(), t);
    CHECK(alphaArea(t) == doctest::Approx(50));
    CHECK(pixel(t, 2, 2) == "0 0 0 0");
    CHECK(pixel(t, 7, 2) == "0 0 0 255");
}

TEST_CASE("a clip multiplies its rect's area, its shapes and its mask") {
    Target t(10, 10);
    Plan p({10, 10});
    // The mask covers the left half.
    const uint32_t mask = p.surface(PrIRect{0, 0, 10, 10}, PrDrawSurfaceFormat_Coverage8);
    p.drawPass(mask);
    p.fill(PrIRect{0, 0, 5, 10}, kBlack);
    const uint32_t maskView = p.view(mask);
    p.drawPass(0);
    // The rect lets half of row 0 through; the shape, inverted, leaves out the square (0, 0, 2, 2).
    p.clipRect(PrRect{0, 0.5f, 10, 10});
    p.clipShape(cornerRect(PrRect{0, 0, 2, 2}), kIdentity, true);
    p.clipMask(p.slot(maskView));
    p.fill(PrIRect{0, 0, 10, 10}, kBlack);
    run(p.finish(), t);
    CHECK(pixel(t, 1, 1) == "0 0 0 0");
    CHECK(pixel(t, 3, 0) == "0 0 0 128");
    CHECK(pixel(t, 3, 3) == "0 0 0 255");
    CHECK(pixel(t, 7, 3) == "0 0 0 0");
    CHECK(alphaArea(t) == doctest::Approx(50 - 4 - 1.5).epsilon(0.01));
}

TEST_CASE("draws that share a clip of shapes read it alike") {
    // A circle of radius 6 at (6, 2) clips three draws over different columns, and one draw over them all.
    auto drawn = [](bool split) {
        Target t(12, 4);
        Plan p({12, 4});
        p.drawPass(0);
        p.clipShape(cornerRect(PrRect{0, -4, 12, 8}, 6), kIdentity);
        if (split) {
            p.fill(PrIRect{0, 0, 4, 4}, kBlack);
            p.fill(PrIRect{4, 0, 8, 4}, kBlack);
            p.fill(PrIRect{8, 0, 12, 4}, kBlack);
        } else {
            p.fill(PrIRect{0, 0, 12, 4}, kBlack);
        }
        run(p.finish(), t);
        return t;
    };
    Target t = drawn(true);
    Target once = drawn(false);
    CHECK(prMemEquals(t.bytes.data(), once.bytes.data(), t.bytes.count()));
    CHECK(pixel(t, 6, 2) == "0 0 0 255");
    CHECK(t.at(0, 0)[3] < 255);
}

TEST_CASE("a gradient paints its ramp through its brush") {
    PrDrawColorStop stops[2] = {{.offset = 0, .color = PR_COLOR16(0, 0, 0, 1)}, {.offset = 1, .color = PR_COLOR16(1, 1, 1, 1)}};
    const PrDrawBrush brush = prDrawBrushLinear(PrVec2{0.5f, 0}, PrVec2{4.5f, 0}, stops, 2);
    Target t(5, 1);
    Plan p({5, 1});
    p.drawPass(0);
    p.draw(PrIRect{0, 0, 5, 1}, PrDrawCoverage_Solid, nullptr, p.gradient(brush));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 0 255");
    CHECK(pixel(t, 2, 0) == "128 128 128 255");
    CHECK(pixel(t, 4, 0) == "255 255 255 255");
}

TEST_CASE("a gradient's hard stop stays exact however wide the gradient") {
    // Red to a hard stop at 0.3, then blue, over 4096 pixels: the stop falls within a step of the ramp's table, and
    // each pixel on either side of it takes its own side's color.
    PrDrawColorStop stops[4] = {
        {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
        {.offset = 0.3f, .color = PR_COLOR16(1, 0, 0, 1)},
        {.offset = 0.3f, .color = PR_COLOR16(0, 0, 1, 1)},
        {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
    };
    const PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{4096, 0}, stops, 4);
    Target t(4096, 1);
    Plan p({4096, 1});
    p.drawPass(0);
    p.draw(PrIRect{0, 0, 4096, 1}, PrDrawCoverage_Solid, nullptr, p.gradient(brush));
    run(p.finish(), t);
    // The stop lies at 1228.8: the pixel whose center is 1228.5 is red, and the next blue.
    CHECK(pixel(t, 1228, 0) == "255 0 0 255");
    CHECK(pixel(t, 1229, 0) == "0 0 255 255");
}

TEST_CASE("an image paint samples its texture and repeats its tile") {
    const uint8_t texels[8] = {255, 0, 0, 255, 0, 255, 0, 255};
    PrGpuTexture texture = textureOf(PrGpuFormat_Rgba8, {2, 1}, texels);
    Target t(6, 1);
    Plan p({6, 1});
    p.drawPass(0);
    const DrawStreamInk ink = p.image(planImage(texture, PrGpuFormat_Rgba8, {2, 1}), PrRect{0, 0, 2, 1},
        PrRect{1, 0, 3, 1}, PrDrawExtend_Repeat, PrDrawExtend_Pad, PrDrawSampling_Nearest);
    p.draw(PrIRect{0, 0, 6, 1}, PrDrawCoverage_Solid, nullptr, ink);
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 255 0 255");
    CHECK(pixel(t, 1, 0) == "255 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 255 0 255");
    CHECK(pixel(t, 5, 0) == "255 0 0 255");
    prGpuTextureRelease(memoryDevice(), texture);
}

TEST_CASE("a view composites a surface's pixels by its color") {
    Target t(4, 1);
    Plan p({4, 1});
    const uint32_t layer = p.surface(PrIRect{0, 0, 2, 1});
    p.drawPass(layer);
    p.fill(PrIRect{0, 0, 2, 1}, kRed);
    const uint32_t view = p.view(layer);
    p.drawPass(0);
    const uint32_t slot = p.slot(view);
    p.view(slot, PrIRect{0, 0, 1, 1}, prColor16FromColor(PrColor{0.5f, 0.5f, 0.5f, 0.5f}), p.ink(kWhite));
    p.view(slot, PrIRect{1, 0, 3, 1}, prColor16FromColor(kWhite), p.ink(kWhite));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "128 0 0 128");
    CHECK(pixel(t, 1, 0) == "255 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 0 0 0");
}

TEST_CASE("an unbounded operator changes what its view leaves transparent") {
    Target t(4, 1);
    Plan p({4, 1});
    const uint32_t layer = p.surface(PrIRect{0, 0, 2, 1});
    p.drawPass(layer);
    p.fill(PrIRect{0, 0, 2, 1}, kRed);
    const uint32_t view = p.view(layer);
    p.drawPass(0);
    p.fill(PrIRect{0, 0, 4, 1}, PrColor{0, 0, 1, 1});
    p.view(p.slot(view), PrIRect{0, 0, 3, 1}, prColor16FromColor(kWhite), p.ink(kWhite, PrDrawComposite_Copy));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "255 0 0 255");
    CHECK(pixel(t, 2, 0) == "0 0 0 0");
    CHECK(pixel(t, 3, 0) == "0 0 255 255");
}

TEST_CASE("a view reads its surface over what lies under it, within its box") {
    Target t(2, 1);
    Plan p({2, 1});
    const uint32_t top = p.surface(PrIRect{0, 0, 1, 1});
    p.drawPass(top);
    p.fill(PrIRect{0, 0, 1, 1}, PrColor{1, 0, 0, 0.5f});
    p.views.push(PrDrawPlanView{.color = PR_COLOR16(0, 0, 1, 1)});
    const uint32_t view = p.view(top, p.views.count());
    p.drawPass(0);
    p.view(p.slot(view), PrIRect{0, 0, 2, 1}, prColor16FromColor(kWhite), p.ink(kWhite));
    run(p.finish(), t);
    // A view draws within its surface's box, and nothing past it.
    CHECK(pixel(t, 0, 0) == "128 0 127 255");
    CHECK(pixel(t, 1, 0) == "0 0 0 0");
}

TEST_CASE("atlas entries cover by their page's texels") {
    const uint8_t page[8] = {0, 255, 128, 0, 255, 255, 64, 0};
    const PrDrawPlanAtlasEntry entries[] = {
        {.texel = {0, 0}, .extent = {2, 2}, .origin = {0, 0}, .page = 0},
        {.texel = {2, 0}, .extent = {2, 2}, .origin = {4, 0}, .page = 0},
    };
    Target t(6, 2);
    Plan p({6, 2});
    p.pages.push(PrDrawPlanPage{.texels = PrPixelView{page, 4, {4, 2}}, .id = 1});
    p.drawPass(0);
    p.atlas(entries, p.ink(kBlack));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 0 0");
    CHECK(pixel(t, 1, 0) == "0 0 0 255");
    CHECK(pixel(t, 0, 1) == "0 0 0 255");
    CHECK(pixel(t, 4, 0) == "0 0 0 128");
    CHECK(pixel(t, 4, 1) == "0 0 0 64");
    CHECK(pixel(t, 2, 0) == "0 0 0 0");
}

TEST_CASE("a shadow covers its shape blurred, less its caster") {
    PrDrawPlanShadowRecord record{};
    record.quad = quad(PrRect{0, 0, 40, 40});
    record.shape = cornerRect(PrRect{10, 10, 30, 30});
    record.caster = cornerRect(PrRect{15, 15, 25, 25});
    record.sigma = 2;
    Target t(40, 40);
    Plan p({40, 40});
    p.drawPass(0);
    CHECK(p.draw(PrIRect{0, 0, 40, 40}, PrDrawCoverage_Shadow, record, p.ink(kBlack)));
    run(p.finish(), t);
    CHECK(pixel(t, 20, 20) == "0 0 0 0");
    CHECK(t.at(12, 20)[3] > 200);
    CHECK(t.at(10, 20)[3] > 100);
    CHECK(t.at(10, 20)[3] < 155);
    CHECK(t.at(2, 20)[3] == 0);
    CHECK(t.at(31, 20)[3] > 40);
    CHECK(t.at(37, 20)[3] == 0);
}

TEST_CASE("a shadow's coverage is the Gaussian's integral over its shape") {
    // A rounded square with corners of radius 2, blurred by sigma 3, whose blur is symmetric about the square, drawn
    // twice: at the top of the target, and 32 rows lower.
    const float sigma = 3;
    const PrRect squares[] = {{8, 8, 24, 24}, {8, 40, 24, 56}};
    Target t(32, 64);
    Plan p({32, 64});
    p.drawPass(0);
    for (const PrRect& square : squares) {
        PrDrawPlanShadowRecord record{};
        record.quad = quad(PrRect{square.left - 8, square.top - 8, square.right + 8, square.bottom + 8});
        record.shape = cornerRect(square, 2);
        record.sigma = sigma;
        CHECK(p.draw(prIRectRoundOut(record.quad.rect), PrDrawCoverage_Shadow, record, p.ink(kBlack)));
    }
    run(p.finish(), t);
    // The integral at a pixel's center, by the midpoint rule over steps of a sixteenth of a pixel.
    auto integral = [&](PrRect square, PrVec2 at) {
        const float step = 1.0f / 16;
        auto inside = [&](float x, float y) {
            float cx = prF32Clamp(x, square.left + 2, square.right - 2);
            float cy = prF32Clamp(y, square.top + 2, square.bottom - 2);
            return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 4;
        };
        double sum = 0;
        for (float y = square.top + step / 2; y < square.bottom; y += step) {
            float gy = prF32Exp(-(y - at.y) * (y - at.y) / (2 * sigma * sigma));
            for (float x = square.left + step / 2; x < square.right; x += step) {
                if (inside(x, y))
                    sum += double(gy * prF32Exp(-(x - at.x) * (x - at.x) / (2 * sigma * sigma)));
            }
        }
        return float(sum * double(step * step) / double(2 * kPrF32Pi * sigma * sigma));
    };
    const PrIVec2 pixels[] = {{9, 9}, {16, 16}, {8, 16}, {23, 16}, {5, 16}, {26, 16}, {16, 4}, {16, 27}, {3, 3}};
    for (uint32_t k = 0; k < 2; ++k) {
        for (PrIVec2 at : pixels) {
            int32_t y = at.y + int32_t(k) * 32;
            CAPTURE(at.x);
            CAPTURE(y);
            float expected = integral(squares[k], PrVec2{float(at.x) + 0.5f, float(y) + 0.5f});
            // The closed form, exact along x and integrated along y near the corners, is within a hundredth.
            float drawn = float(t.at(uint32_t(at.x), uint32_t(y))[3]) / 255;
            CHECK(prF32Abs(drawn - expected) < 0.01f);
            PrDrawPlanShadowRecord record{};
            record.shape = cornerRect(squares[k], 2);
            record.sigma = sigma;
            float defined = prDrawPlanShadowCoverage(&record, PrVec2{float(at.x) + 0.5f, float(y) + 0.5f},
                PrVec2{1, 0}, PrVec2{0, 1});
            CHECK(prF32Abs(defined - expected) < 0.005f);
        }
    }
}

TEST_CASE("shadows draw the plan's definition of their coverage, upright and turned, drop and inner") {
    // Rounded rects of one radius and of mixed elliptic radii, blurred by small and large sigmas, under upright and
    // turned maps; the drawn coverage against prDrawPlanShadowCoverage at each pixel's center. A shape of one radius at
    // every corner draws as a box shadow (drawBoxShadowOf), and one of several radii blurs each corner as an ellipse of
    // its radii (drawRoundedShadowOf), each an approximation of the definition, closest where the blur is wide.
    const float c = prF32Cos(0.5f);
    const float sn = prF32Sin(0.5f);
    const PrAffine2 maps[2] = {PrAffine2{1, 0, 0, 1, 32, 32}, PrAffine2{c, sn, -sn, c, 32, 32}};
    const float sigmas[3] = {0, 1.5f, 6};
    for (uint32_t mixed = 0; mixed < 2; ++mixed) {
        for (const PrAffine2& toSurface : maps) {
            for (float sigma : sigmas) {
                for (uint32_t inner = 0; inner < 2; ++inner) {
                    CAPTURE(mixed);
                    CAPTURE(sigma);
                    CAPTURE(inner);
                    PrDrawPlanShadowRecord record{};
                    record.quad = quad(PrRect{-32, -32, 32, 32}, toSurface);
                    record.shape = cornerRect(PrRect{-14, -10, 16, 12}, 6);
                    if (mixed != 0)
                        record.shape.radii[1] = PrVec2{10, 4};
                    record.caster = cornerRect(PrRect{-8, -6, 8, 6}, 3);
                    record.sigma = sigma;
                    record.inner = inner;
                    Target t(64, 64);
                    Plan p({64, 64});
                    p.drawPass(0);
                    CHECK(p.draw(PrIRect{0, 0, 64, 64}, PrDrawCoverage_Shadow, record, p.ink(kBlack)));
                    run(p.finish(), t);
                    PrAffine2 fromSurface{};
                    REQUIRE(prAffine2Invert(toSurface, &fromSurface));
                    const PrVec2 dx{fromSurface.a, fromSurface.b};
                    const PrVec2 dy{fromSurface.c, fromSurface.d};
                    float worst = 0;
                    for (uint32_t y = 0; y < 64; ++y) {
                        for (uint32_t x = 0; x < 64; ++x) {
                            PrVec2 at = prAffine2MapPoint(fromSurface, PrVec2{float(x) + 0.5f, float(y) + 0.5f});
                            float expected = prDrawPlanShadowCoverage(&record, at, dx, dy);
                            worst = prF32Max(worst, prF32Abs(float(t.at(x, y)[3]) / 255 - expected));
                        }
                    }
                    CHECK(worst < (mixed != 0 ? 0.06f : 0.03f));
                }
            }
        }
    }
}

TEST_CASE("a wide shadow is its rect's Gaussian, and one far wider than its box a faint wash") {
    // A rect blurred by sigma 40, whose blur is the product of the Gaussian's mass between its sides and between its
    // top and bottom.
    const float sigma = 40;
    const PrRect rect{100, 100, 200, 160};
    PrDrawPlanShadowRecord record{};
    record.quad = quad(PrRect{0, 0, 300, 260});
    record.shape = cornerRect(rect);
    record.sigma = sigma;
    Target t(300, 260);
    Plan p({300, 260});
    p.drawPass(0);
    CHECK(p.draw(PrIRect{0, 0, 300, 260}, PrDrawCoverage_Shadow, record, p.ink(kBlack)));
    run(p.finish(), t);
    auto mass = [&](float from, float to, float at) {
        return 0.5 * (prF64Erf(double(to - at) / (double(sigma) * 1.4142135623730951)) -
            prF64Erf(double(from - at) / (double(sigma) * 1.4142135623730951)));
    };
    int worst = 0;
    for (uint32_t y = 0; y < 260; ++y) {
        for (uint32_t x = 0; x < 300; ++x) {
            double expected = mass(rect.left, rect.right, float(x) + 0.5f) * mass(rect.top, rect.bottom, float(y) + 0.5f);
            int difference = int(t.at(x, y)[3]) - int(expected * 255 + 0.5);
            worst = difference > worst ? difference : -difference > worst ? -difference : worst;
        }
    }
    CHECK(worst <= 1);

    Target wash(64, 64);
    record.quad = quad(PrRect{0, 0, 64, 64});
    record.shape = cornerRect(PrRect{0, 0, 64, 64});
    record.sigma = 1e6f;
    Plan q({64, 64});
    q.drawPass(0);
    CHECK(q.draw(PrIRect{0, 0, 64, 64}, PrDrawCoverage_Shadow, record, q.ink(kBlack)));
    run(q.finish(), wash);
    CHECK(wash.at(0, 0)[3] <= 1);
    CHECK(wash.at(32, 32)[3] <= 1);
}

TEST_CASE("blur steps convolve by their kernels, and reduce and expand change resolution") {
    Target t(8, 1, PrPixelFormat_RgbaF16);
    Plan p({8, 1}, PrPixelFormat_RgbaF16);
    const uint32_t source = p.surface(PrIRect{0, 0, 8, 1}, PrDrawSurfaceFormat_ColorF16);
    p.drawPass(source);
    p.fill(PrIRect{4, 0, 5, 1}, kWhite);
    const uint32_t blurred = p.surface(PrIRect{0, 0, 8, 1}, PrDrawSurfaceFormat_ColorF16);
    PrDrawPlanStep blur{.box = PrIRect{0, 0, 8, 1}, .op = PrDrawStepOp_BlurX};
    blur.inputs[0] = p.view(source);
    blur.values[2] = 8;
    blur.values[3] = 1;
    const float kernel[3] = {1, 0.5f, 0.25f};
    p.stepPass(blurred, blur, kernel);
    const uint32_t reduced = p.surface(PrIRect{0, 0, 4, 1}, PrDrawSurfaceFormat_ColorF16);
    PrDrawPlanStep reduce{.box = PrIRect{0, 0, 4, 1}, .op = PrDrawStepOp_Reduce};
    reduce.inputs[0] = p.view(blurred);
    reduce.values[0] = 1;
    reduce.values[4] = 8;
    reduce.values[5] = 1;
    p.stepPass(reduced, reduce);
    PrDrawPlanStep expand{.box = PrIRect{0, 0, 8, 1}, .op = PrDrawStepOp_Expand};
    expand.inputs[0] = p.view(reduced);
    expand.values[0] = 2;
    expand.values[1] = 1;
    p.stepPass(0, expand);
    // The blur leaves 0.25, 0.5 and 0.25 at 3, 4 and 5; the reduction weighs them into 0.15625 at 1 and 0.3125 at 2,
    // between which the expansion interpolates.
    run(p.finish(), t);
    CHECK(alphaAt(t, 3) == doctest::Approx(0.15625f * 0.75f + 0.3125f * 0.25f).epsilon(0.01));
    CHECK(alphaAt(t, 4) == doctest::Approx(0.15625f * 0.25f + 0.3125f * 0.75f).epsilon(0.01));
    CHECK(alphaAt(t, 0) < 0.01f);
}

TEST_CASE("pad steps extend a rectangle of their input by each edge mode") {
    // A ramp of alphas over 2 to 5 of a row of 10, extended beyond it: the pixel that each mode reads at 0 to 9.
    const int32_t expected[4][10] = {
        {-1, -1, 2, 3, 4, 5, -1, -1, -1, -1},
        {2, 2, 2, 3, 4, 5, 5, 5, 5, 5},
        {4, 5, 2, 3, 4, 5, 2, 3, 4, 5},
        {3, 2, 2, 3, 4, 5, 5, 4, 3, 2},
    };
    for (uint32_t mode = 0; mode < 4; ++mode) {
        CAPTURE(mode);
        Target t(10, 1, PrPixelFormat_RgbaF16);
        Plan p({10, 1}, PrPixelFormat_RgbaF16);
        const uint32_t source = p.surface(PrIRect{0, 0, 10, 1}, PrDrawSurfaceFormat_ColorF16);
        p.drawPass(source);
        for (int32_t x = 0; x < 10; ++x)
            p.fill(PrIRect{x, 0, x + 1, 1}, PrColor{0, 0, 0, float(x + 1) / 16});
        PrDrawPlanStep pad{.box = PrIRect{0, 0, 10, 1}, .op = PrDrawStepOp_Pad};
        pad.inputs[0] = p.view(source);
        pad.values[0] = 2;
        pad.values[2] = 6;
        pad.values[3] = 1;
        pad.values[4] = float(mode);
        p.stepPass(0, pad);
        run(p.finish(), t);
        for (uint32_t x = 0; x < 10; ++x) {
            CAPTURE(x);
            const int32_t from = expected[mode][x];
            CHECK(alphaAt(t, x) == doctest::Approx(from < 0 ? 0.0f : float(from + 1) / 16).epsilon(0.001));
        }
    }
}

TEST_CASE("a reduce step reads its input by its edge mode as a pad step before it would extend it") {
    // A ramp of alphas over 2 to 5 of a row of 12, halved over 0 to 5 of the halved side: by the edge mode in one step,
    // and through a pad of the input over what the halving reads.
    for (uint32_t mode = 0; mode < 4; ++mode) {
        CAPTURE(mode);
        auto halved = [&](bool padded) {
            Target t(6, 1, PrPixelFormat_RgbaF16);
            Plan p({6, 1}, PrPixelFormat_RgbaF16);
            const uint32_t source = p.surface(PrIRect{0, 0, 12, 1}, PrDrawSurfaceFormat_ColorF16);
            p.drawPass(source);
            for (int32_t x = 0; x < 12; ++x)
                p.fill(PrIRect{x, 0, x + 1, 1}, PrColor{0, 0, 0, float(x + 1) / 16});
            uint32_t input = p.view(source);
            PrDrawPlanStep reduce{.box = PrIRect{0, 0, 6, 1}, .op = PrDrawStepOp_Reduce};
            reduce.values[0] = 1;
            reduce.values[2] = 2;
            reduce.values[4] = 6;
            reduce.values[5] = 1;
            reduce.values[6] = float(mode);
            if (padded) {
                const PrIRect reach{-1, 0, 13, 1};
                const uint32_t pad = p.surface(reach, PrDrawSurfaceFormat_ColorF16);
                PrDrawPlanStep extend{.box = reach, .op = PrDrawStepOp_Pad};
                extend.inputs[0] = input;
                extend.values[0] = 2;
                extend.values[2] = 6;
                extend.values[3] = 1;
                extend.values[4] = float(mode);
                p.stepPass(pad, extend);
                input = p.view(pad);
                reduce.values[2] = -1;
                reduce.values[4] = 13;
                reduce.values[6] = float(PrImageEdgeMode_None);
            }
            reduce.inputs[0] = input;
            p.stepPass(0, reduce);
            run(p.finish(), t);
            Array<float> alphas;
            for (uint32_t x = 0; x < 6; ++x)
                alphas.push(alphaAt(t, x));
            return alphas;
        };
        Array<float> edged = halved(false);
        Array<float> padded = halved(true);
        for (uint32_t x = 0; x < 6; ++x) {
            CAPTURE(x);
            CHECK(edged[x] == doctest::Approx(padded[x]).epsilon(0.001));
        }
    }
}

TEST_CASE("morphology steps take each channel's extreme over their radius, at any radius") {
    // A row of alphas that rise and fall, dilated and eroded along x, against the extreme over each window.
    constexpr uint32_t kWidth = 300;
    const uint32_t radii[] = {0, 1, 4, 16, 64, 256};
    auto alphaOf = [](uint32_t x) { return float((x * 37) % 101) / 100; };
    for (uint32_t radius : radii) {
        for (uint32_t op = 0; op < 2; ++op) {
            CAPTURE(radius);
            CAPTURE(op);
            Target t(kWidth, 1, PrPixelFormat_RgbaF16);
            Plan p({kWidth, 1}, PrPixelFormat_RgbaF16);
            const uint32_t source = p.surface(PrIRect{0, 0, int32_t(kWidth), 1}, PrDrawSurfaceFormat_ColorF16);
            p.drawPass(source);
            for (uint32_t x = 20; x < kWidth - 20; ++x)
                p.fill(PrIRect{int32_t(x), 0, int32_t(x) + 1, 1}, PrColor{0, 0, 0, alphaOf(x)});
            PrDrawPlanStep step{.box = PrIRect{0, 0, int32_t(kWidth), 1}, .op = PrDrawStepOp_MorphologyX};
            step.inputs[0] = p.view(source);
            step.values[0] = float(radius);
            step.values[1] = op == 0 ? PrDrawMorphologyOp_Dilate : PrDrawMorphologyOp_Erode;
            p.stepPass(0, step);
            run(p.finish(), t);
            float worst = 0;
            for (int32_t x = 0; x < int32_t(kWidth); ++x) {
                float expected = op == 0 ? 0.0f : 1.0f;
                for (int32_t k = x - int32_t(radius); k <= x + int32_t(radius); ++k) {
                    float a = k >= 20 && k < int32_t(kWidth) - 20 ? alphaOf(uint32_t(k)) : 0;
                    expected = op == 0 ? prF32Max(expected, a) : prF32Min(expected, a);
                }
                worst = prF32Max(worst, prF32Abs(alphaAt(t, uint32_t(x)) - expected));
            }
            CHECK(worst < 0.002f);
        }
    }
}

TEST_CASE("point steps flood, tint and convert into linear light and back") {
    Target t(4, 1);
    Plan p({4, 1});
    const uint32_t flood = p.surface(PrIRect{0, 0, 4, 1}, PrDrawSurfaceFormat_ColorF16);
    PrDrawPlanStep fill{.box = PrIRect{0, 0, 2, 1}, .op = PrDrawStepOp_Flood};
    fill.values[0] = 0.5f;
    fill.values[3] = 0.5f;
    p.stepPass(flood, fill);
    const uint32_t tinted = p.surface(PrIRect{0, 0, 4, 1}, PrDrawSurfaceFormat_ColorF16);
    // Green with the flood's alpha.
    PrDrawPlanStep colorize{.box = PrIRect{0, 0, 4, 1}, .op = PrDrawStepOp_ColorMatrix};
    colorize.inputs[0] = p.view(flood);
    const float green[20] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0};
    p.stepPass(tinted, colorize, green);
    PrDrawPlanStep matrix{.box = PrIRect{0, 0, 4, 1}, .op = PrDrawStepOp_ColorMatrix};
    matrix.inputs[0] = p.view(tinted);
    // Green to blue, alpha kept.
    const float greenToBlue[20] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0};
    p.stepPass(0, matrix, greenToBlue);
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 128 128");
    CHECK(pixel(t, 2, 0) == "0 0 0 0");

    // Decoding, then encoding, gives back the color.
    Target linear(1, 1);
    Plan q({1, 1});
    const uint32_t from = q.surface(PrIRect{0, 0, 1, 1});
    q.drawPass(from);
    q.fill(PrIRect{0, 0, 1, 1}, PrColor{0.5f, 0.25f, 0, 1});
    const uint32_t decoded = q.surface(PrIRect{0, 0, 1, 1}, PrDrawSurfaceFormat_ColorF16);
    PrDrawPlanStep decode{.box = PrIRect{0, 0, 1, 1}, .op = PrDrawStepOp_Convert};
    decode.values[0] = 1;
    decode.inputs[0] = q.view(from);
    q.stepPass(decoded, decode);
    PrDrawPlanStep encode{.box = PrIRect{0, 0, 1, 1}, .op = PrDrawStepOp_Convert};
    encode.inputs[0] = q.view(decoded);
    q.stepPass(0, encode);
    run(q.finish(), linear);
    CHECK(pixel(linear, 0, 0) == "128 64 0 255");
}

TEST_CASE("an RgbaF16 target keeps colors past one") {
    Target t(1, 1, PrPixelFormat_RgbaF16);
    Plan p({1, 1}, PrPixelFormat_RgbaF16);
    p.drawPass(0);
    p.fill(PrIRect{0, 0, 1, 1}, PrColor{2, 0.5f, 0, 1});
    run(p.finish(), t);
    const PrColor c = halfAt(t, 0, 0);
    CHECK(c.r == 2);
    CHECK(c.g == 0.5f);
}

TEST_CASE("a knockout draw composites over transparent") {
    Target t(1, 1);
    Plan p({1, 1});
    p.drawPass(0);
    p.fill(PrIRect{0, 0, 1, 1}, kRed);
    p.draw(PrIRect{0, 0, 1, 1}, PrDrawCoverage_Solid, nullptr,
        p.ink(PrColor{0, 0, 1, 0.5f}, PrDrawComposite_SourceOver, PrDrawBlendMode_Normal, false, true));
    run(p.finish(), t);
    CHECK(pixel(t, 0, 0) == "0 0 128 128");
}

TEST_CASE("a kept surface keeps its pixels for later plans until a plan releases it") {
    // A plan that reads the Kept surface of key 42 over the target, and draws it first if `draws`.
    auto reader = [](Plan& p, bool draws) {
        const uint32_t kept = p.surface(PrIRect{0, 0, 2, 1}, PrDrawSurfaceFormat_Color8, PrDrawSurfaceKind_Kept, 42,
            draws ? PrDrawSurfaceFlag_Drawn : 0);
        if (draws) {
            p.drawPass(kept);
            p.fill(PrIRect{0, 0, 1, 1}, kRed);
        }
        p.drawPass(0);
        p.view(p.slot(p.view(kept)), PrIRect{0, 0, 2, 1}, prColor16FromColor(kWhite), p.ink(kWhite));
        return p.finish();
    };
    Executor e;
    Target first(2, 1);
    Plan p({2, 1});
    run(e, reader(p, true), first);
    CHECK(pixel(first, 0, 0) == "255 0 0 255");

    // The next plan reads the kept surface without drawing it.
    Target second(2, 1);
    Plan q({2, 1});
    run(e, reader(q, false), second);
    CHECK(pixel(second, 0, 0) == "255 0 0 255");

    // Once released, the key holds nothing, also when the commands of the prepare that releases it are cancelled.
    Plan r({2, 1});
    r.releases.push(42);
    PrDrawStats held{};
    e.frame->statsFn(e.frame, &held);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(memoryDevice(), nullptr, &commands));
    PrDrawTarget target{.extent = {2, 1}, .format = PrPixelFormat_Rgba8, .commands = commands};
    REQUIRE(e.frame->prepareFn(e.frame, r.finish(), &target) == PrStatus_Ok);
    prGpuCommandsCancel(commands);
    PrDrawStats freed{};
    e.frame->statsFn(e.frame, &freed);
    CHECK(freed.surfaceBytes < held.surfaceBytes);
    Target third(2, 1);
    Plan again({2, 1});
    run(e, reader(again, false), third);
    CHECK(pixel(third, 0, 0) == "0 0 0 0");
}

TEST_CASE("bands drawn on several threads draw what one thread draws") {
    constexpr uint32_t kWidth = 120;
    constexpr uint32_t kHeight = 300;
    Plan p({kWidth, kHeight});
    p.drawPass(0);
    for (uint32_t i = 0; i < 40; ++i) {
        const float x = float(i * 7 % 100);
        const float y = float(i * 37 % 280);
        const PrRect rect{x, y, x + 25.5f, y + 41.25f};
        const PrDrawPlanShapeRecord r{quad(rect), cornerRect(rect, 6)};
        CHECK(p.draw(PrIRect{int32_t(x), int32_t(y), int32_t(x) + 27, int32_t(y) + 43}, PrDrawCoverage_CornerRect, r,
            p.ink(PrColor{float(i % 3) / 2, 0.5f, float(i % 5) / 4, 0.75f})));
    }
    const PrDrawPlan* plan = p.finish();
    Target alone(kWidth, kHeight);
    run(plan, alone);
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 4);
    REQUIRE(pool != nullptr);
    {
        Executor threaded(pool);
        Target spread(kWidth, kHeight);
        run(threaded, plan, spread);
        CHECK(prMemEquals(alone.bytes.data(), spread.bytes.data(), alone.bytes.count()));
    }
    prTaskPoolDestroy(pool);
    CHECK(alphaArea(alone) > 1000);
}

TEST_CASE("a frame renders its plan through a pass of a memory device") {
    PrGpuDevice* device = memoryDevice();
    Target t(3, 1);
    PrGpuFormat format = prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8);
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {t.pixels, format}};
    PrGpuTextureDesc described = prGpuTextureDesc2d(format, t.pixels.extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(device, &native, &described, nullptr, nullptr, &texture) == PrStatus_Ok);
    PrGpuCommands* commands = nullptr;
    REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
    Plan p({2, 1});
    p.drawPass(0, 0);
    p.fill(PrIRect{1, 0, 2, 1}, kRed);
    const PrDrawPlan* plan = p.finish();
    Executor e;
    PrDrawTarget target{.extent = {2, 1}, .format = PrPixelFormat_Rgba8, .commands = commands};
    REQUIRE(e.frame->prepareFn(e.frame, plan, &target) == PrStatus_Ok);
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Keep, PrColor{});
    PrGpuPass* pass = prGpuPassBegin(commands, &desc);
    e.frame->renderFn(e.frame, plan, pass, PrIVec2{1, 0});
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    prGpuDeviceWait(device, prGpuCommandsSubmit(commands));
    prGpuTextureRelease(device, texture);
    CHECK(pixel(t, 0, 0) == "0 0 0 0");
    CHECK(pixel(t, 1, 0) == "0 0 0 0");
    CHECK(pixel(t, 2, 0) == "255 0 0 255");
}

TEST_CASE("the memory device holds exactly the formats that the CPU executor samples") {
    const PrGpuFormat sampled[] = {
        PrGpuFormat_R8, PrGpuFormat_Rgba8, PrGpuFormat_Rgba8Srgb, PrGpuFormat_Bgra8, PrGpuFormat_Bgra8Srgb,
        PrGpuFormat_Rgba16F, PrGpuFormat_Gbr8Biplanar420, PrGpuFormat_Gbr10Biplanar420, PrGpuFormat_Gbr16Biplanar420,
        PrGpuFormat_Gbr8Triplanar420,
    };
    for (PrGpuFormat format : sampled)
        CHECK(prGpuDeviceSupportsFormat(memoryDevice(), format, PrGpuTextureUsageFlag_Sampled));
    const PrGpuFormat others[] = {
        PrGpuFormat_Rg8, PrGpuFormat_R16F, PrGpuFormat_Rg16F, PrGpuFormat_R32F, PrGpuFormat_Rgba32F, PrGpuFormat_R16,
    };
    for (PrGpuFormat format : others)
        CHECK(!prGpuDeviceSupportsFormat(memoryDevice(), format, PrGpuTextureUsageFlag_Sampled));
    // A planar texture is only sampled.
    CHECK(!prGpuDeviceSupportsFormat(memoryDevice(), PrGpuFormat_Gbr8Biplanar420,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget));
}

TEST_CASE("span samplers read 8-bit texels in place, by their order and their alpha") {
    // Red, and blue at half alpha.
    const uint8_t rgba[8] = {255, 0, 0, 255, 0, 0, 128, 128};
    const uint8_t bgra[8] = {0, 0, 255, 255, 128, 0, 0, 128};
    const uint8_t straight[8] = {255, 0, 0, 255, 0, 0, 255, 128};
    const uint8_t alpha[2] = {255, 64};
    const PrPixelFormat targets[] = {PrPixelFormat_Rgba8, PrPixelFormat_RgbaF16};
    for (PrPixelFormat format : targets) {
        CAPTURE(format);
        auto check = [&](const Target& t, uint32_t x, PrColor expected) {
            if (format == PrPixelFormat_Rgba8) {
                const uint8_t* p = t.at(x, 0);
                CHECK(p[0] == uint8_t(expected.r * 255 + 0.5f));
                CHECK(p[1] == uint8_t(expected.g * 255 + 0.5f));
                CHECK(p[2] == uint8_t(expected.b * 255 + 0.5f));
                CHECK(p[3] == uint8_t(expected.a * 255 + 0.5f));
            } else {
                PrColor c = halfAt(t, x, 0);
                CHECK(c.r == doctest::Approx(expected.r).epsilon(0.005));
                CHECK(c.g == doctest::Approx(expected.g).epsilon(0.005));
                CHECK(c.b == doctest::Approx(expected.b).epsilon(0.005));
                CHECK(c.a == doctest::Approx(expected.a).epsilon(0.005));
            }
        };
        const PrColor red{1, 0, 0, 1};
        const PrColor blue{0, 0, 128.0f / 255, 128.0f / 255};
        PrGpuTexture texture = textureOf(PrGpuFormat_Rgba8, {2, 1}, rgba);
        Target t = drawImage(planImage(texture, PrGpuFormat_Rgba8, {2, 1}), {2, 1}, format, PrDrawSampling_Nearest);
        check(t, 0, red);
        check(t, 1, blue);
        prGpuTextureRelease(memoryDevice(), texture);

        texture = textureOf(PrGpuFormat_Bgra8, {2, 1}, bgra);
        t = drawImage(planImage(texture, PrGpuFormat_Bgra8, {2, 1}), {2, 1}, format, PrDrawSampling_Nearest);
        check(t, 0, red);
        check(t, 1, blue);
        prGpuTextureRelease(memoryDevice(), texture);

        // Straight texels are premultiplied as they are read, and an opaque texture's alpha is one.
        texture = textureOf(PrGpuFormat_Rgba8, {2, 1}, straight);
        t = drawImage(planImage(texture, PrGpuFormat_Rgba8, {2, 1}, PrTextureAlpha_Straight), {2, 1}, format,
            PrDrawSampling_Nearest);
        check(t, 1, blue);
        t = drawImage(planImage(texture, PrGpuFormat_Rgba8, {2, 1}, PrTextureAlpha_None), {2, 1}, format,
            PrDrawSampling_Nearest);
        check(t, 1, PrColor{0, 0, 1, 1});
        prGpuTextureRelease(memoryDevice(), texture);

        // R8 is black with its alpha.
        texture = textureOf(PrGpuFormat_R8, {2, 1}, alpha);
        t = drawImage(planImage(texture, PrGpuFormat_R8, {2, 1}), {2, 1}, format, PrDrawSampling_Nearest);
        check(t, 0, PrColor{0, 0, 0, 1});
        check(t, 1, PrColor{0, 0, 0, 64.0f / 255});
        prGpuTextureRelease(memoryDevice(), texture);
    }
}

TEST_CASE("a linear span sampler weighs the taps around each pixel's center") {
    // Black and white, stretched over eight pixels: the centers of pixels 2 to 5 lie between the texels' centers.
    const uint8_t texels[8] = {0, 0, 0, 255, 255, 255, 255, 255};
    PrGpuTexture texture = textureOf(PrGpuFormat_Rgba8, {2, 1}, texels);
    Target t = drawImage(planImage(texture, PrGpuFormat_Rgba8, {2, 1}), {8, 1}, PrPixelFormat_Rgba8,
        PrDrawSampling_Linear);
    Target f = drawImage(planImage(texture, PrGpuFormat_Rgba8, {2, 1}), {8, 1}, PrPixelFormat_RgbaF16,
        PrDrawSampling_Linear);
    const float expected[8] = {0, 0, 0.125f, 0.375f, 0.625f, 0.875f, 1, 1};
    for (uint32_t x = 0; x < 8; ++x) {
        CAPTURE(x);
        // Lowp weighs taps in 256ths, within a 255th of the float result.
        CHECK(prF32Abs(float(t.at(x, 0)[0]) - expected[x] * 255) <= 1);
        CHECK(t.at(x, 0)[3] == 255);
        CHECK(halfAt(f, x, 0).r == doctest::Approx(expected[x]).epsilon(0.002));
    }
    prGpuTextureRelease(memoryDevice(), texture);
}

TEST_CASE("Mipmap sampling reads a near-uniform scale in one tap, and a stretched footprint in taps along it") {
    PrGpuTexture texture = stripedLevels(memoryDevice());
    PrDrawPlanImage image = planImage(texture, PrGpuFormat_Rgba8, kStripedExtent);
    image.levelCount = kStripedLevels;
    // 4 texels a pixel down, and across a 10000th more, as rounding can leave a uniform scale's axes.
    const float across = 4 * 1.0001f;
    const PrRect nearUniform{0, 0, float(kStripedExtent.x) / across, float(kStripedExtent.y) / 4};
    // 4 texels a pixel across and 8 down.
    const PrRect stretched{0, 0, float(kStripedExtent.x) / 4, float(kStripedExtent.y) / 8};
    Target uniform = drawImage(image, {8, 8}, nearUniform, PrPixelFormat_Rgba8, PrDrawSampling_Mipmap);
    Target taps = drawImage(image, {8, 4}, stretched, PrPixelFormat_Rgba8, PrDrawSampling_Mipmap);
    for (uint32_t x = 0; x < 8; ++x) {
        CAPTURE(x);
        const char* column = x % 2 == 0 ? "255 255 255 255" : "0 0 0 255";
        CHECK(pixel(uniform, x, 3) == column);
        CHECK(pixel(taps, x, 1) == column);
    }

    prGpuTextureRelease(memoryDevice(), texture);
}

TEST_CASE("a half-float texture clips to [0, 1] as an 8-bit target reads it, and keeps its range in a half-float one") {
    const PrFloat16 texels[4] = {
        prFloat16FromFloat(2), prFloat16FromFloat(0.5f), prFloat16FromFloat(0), prFloat16FromFloat(1),
    };
    PrGpuTexture texture = textureOf(PrGpuFormat_Rgba16F, {1, 1}, texels);
    PrDrawPlanImage image = planImage(texture, PrGpuFormat_Rgba16F, {1, 1});
    // The draw's color halves the texel that the target read: clipped first in 8 bits.
    const PrColor half{0.5f, 0.5f, 0.5f, 0.5f};
    Target narrow = drawImage(image, {2, 1}, PrPixelFormat_Rgba8, PrDrawSampling_Linear, half);
    CHECK(pixel(narrow, 0, 0) == "128 64 0 128");
    Target wide = drawImage(image, {2, 1}, PrPixelFormat_RgbaF16, PrDrawSampling_Linear, half);
    PrColor c = halfAt(wide, 1, 0);
    CHECK(c.r == doctest::Approx(1));
    CHECK(c.g == doctest::Approx(0.25f));
    CHECK(c.a == doctest::Approx(0.5f));
    prGpuTextureRelease(memoryDevice(), texture);
}

TEST_CASE("a picture of Y'CbCr samples its planes in place and converts them, in 8 bits and in 16") {
    // A 4 by 4 picture of one color, full range BT.601, in each planar format.
    PrColorYcbcr ycbcr{
        .kr = 0.299f,
        .kb = 0.114f,
        .kind = PrColorYcbcrKind_Ycbcr,
        .fullRange = true,
        .bitDepth = 8,
        .siting = PrColorChromaSiting_Center,
        .subsamplingX = 1,
        .subsamplingY = 1,
    };
    const float y = 0.6f;
    const float cb = 0.4f;
    const float cr = 0.7f;
    const PrGpuFormat formats[] = {
        PrGpuFormat_Gbr8Biplanar420, PrGpuFormat_Gbr8Triplanar420, PrGpuFormat_Gbr10Biplanar420,
    };
    for (PrGpuFormat format : formats) {
        CAPTURE(format);
        bool deep = format == PrGpuFormat_Gbr10Biplanar420;
        PrColorYcbcr picture = ycbcr;
        picture.bitDepth = deep ? 10 : 8;
        // A sample as a sampler reads it: ten bits in the high bits of 16 read as their value over 2^16 - 1.
        auto read = [&](float v) {
            return deep ? float(uint32_t(v * 1023 + 0.5f) << 6) / 65535 : float(uint32_t(v * 255 + 0.5f)) / 255;
        };
        float matrix[12];
        prTextureYcbcrMatrix(&picture, matrix);
        float expected[3];
        for (uint32_t row = 0; row < 3; ++row) {
            const float* m = matrix + row * 4;
            expected[row] = prF32Clamp(m[0] * read(y) + m[1] * read(cb) + m[2] * read(cr) + m[3], 0, 1);
        }
        PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(memoryDevice(), &desc, &texture) == PrStatus_Ok);
        uint32_t planes = prGpuFormatPlaneCount(format);
        for (uint32_t k = 0; k < planes; ++k) {
            PrUVec2 extent = k == 0 ? PrUVec2{4, 4} : PrUVec2{2, 2};
            uint32_t channels = k == 1 && planes == 2 ? 2 : 1;
            float values[2] = {k == 0 ? y : k == 1 ? cb : cr, cr};
            uint16_t samples[32] = {};
            uint8_t bytes[32] = {};
            uint32_t count = extent.x * extent.y * channels;
            for (uint32_t i = 0; i < count; ++i) {
                float v = values[i % channels];
                samples[i] = uint16_t(uint32_t(v * 1023 + 0.5f) << 6);
                bytes[i] = uint8_t(v * 255 + 0.5f);
            }
            uint32_t sampleBytes = deep ? 2 : 1;
            PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, extent);
            region.plane = uint8_t(k);
            uint32_t row = extent.x * channels * sampleBytes;
            prGpuTextureUpload(memoryDevice(), texture, &region, deep ? static_cast<const void*>(samples) : bytes, row,
                row * extent.y);
        }
        PrDrawPlanImage image{
            .texture = texture,
            .format = format,
            .alpha = PrTextureAlpha_None,
            .extent = {4, 4},
            .levelCount = 1,
            .ycbcr = picture,
        };
        const PrPixelFormat targets[] = {PrPixelFormat_Rgba8, PrPixelFormat_RgbaF16};
        for (PrPixelFormat target : targets) {
            Target t = drawImage(image, {8, 8}, target, PrDrawSampling_Linear);
            for (uint32_t c = 0; c < 3; ++c) {
                PrColor half = halfAt(t, 3, 3);
                float wide[3] = {half.r, half.g, half.b};
                float drawn = target == PrPixelFormat_Rgba8 ? float(t.at(3, 3)[c]) / 255 : wide[c];
                CHECK(prF32Abs(drawn - expected[c]) < 0.01f);
            }
            float a = target == PrPixelFormat_Rgba8 ? float(t.at(3, 3)[3]) / 255 : halfAt(t, 3, 3).a;
            CHECK(a == 1);
        }
        prGpuTextureRelease(memoryDevice(), texture);
    }
}

TEST_CASE("a half-float target composites through floats, keeping colors past one") {
    Target t(4, 1, PrPixelFormat_RgbaF16);
    Plan p({4, 1}, PrPixelFormat_RgbaF16);
    p.drawPass(0);
    p.fill(PrIRect{0, 0, 4, 1}, PrColor{2, 1, 0.5f, 1});
    // Half of pixel 1 covered by blue, source-over; pixel 2 added to by lighter; pixel 3 kept where green is.
    CHECK(p.draw(PrIRect{1, 0, 2, 1}, PrDrawCoverage_Rect, quad(PrRect{1, 0, 1.5f, 1}), p.ink(PrColor{0, 0, 1, 1})));
    p.draw(PrIRect{2, 0, 3, 1}, PrDrawCoverage_Solid, nullptr, p.ink(PrColor{1, 1, 1, 0.5f}, PrDrawComposite_Lighter));
    p.draw(PrIRect{3, 0, 4, 1}, PrDrawCoverage_Solid, nullptr,
        p.ink(PrColor{0, 1, 0, 0.5f}, PrDrawComposite_DestinationIn));
    run(p.finish(), t);
    const PrColor kept = halfAt(t, 0, 0);
    CHECK(kept.r == 2);
    const PrColor over = halfAt(t, 1, 0);
    CHECK(over.r == doctest::Approx(1).epsilon(0.01));
    CHECK(over.b == doctest::Approx(0.75f).epsilon(0.01));
    CHECK(over.a == doctest::Approx(1).epsilon(0.01));
    const PrColor added = halfAt(t, 2, 0);
    CHECK(added.r == doctest::Approx(2.5f).epsilon(0.01));
    CHECK(added.a == doctest::Approx(1.5f).epsilon(0.01));
    const PrColor in = halfAt(t, 3, 0);
    CHECK(in.r == doctest::Approx(1).epsilon(0.01));
    CHECK(in.a == doctest::Approx(0.5f).epsilon(0.01));
}

TEST_CASE("half floats convert in lanes as one at a time") {
    // Every half to a float, NaN to NaN.
    for (uint32_t h = 0; h < 0x10000; h += 8) {
        uint16_t halves[8];
        for (uint32_t i = 0; i < 8; ++i)
            halves[i] = uint16_t(h + i);
        float floats[8];
        drawCpuFromHalves(U16x8::load(halves)).store(floats);
        for (uint32_t i = 0; i < 8; ++i) {
            PrFloat16 half{};
            prMemCopy(&half, &halves[i], 2);
            float expected = prFloat16ToFloat(half);
            CAPTURE(halves[i]);
            CHECK((prF32IsNan(expected) ? prF32IsNan(floats[i]) : floats[i] == expected));
        }
    }
    // Floats to halves, across every exponent, at and between the halves' steps.
    for (int32_t e = -30; e <= 18; ++e) {
        for (uint32_t m = 0; m < 64; ++m) {
            float base = prF32Pow(2, float(e)) * (1 + float(m) / 64 + 1.0f / 4096);
            float floats[8] = {base, -base, base * 1.0001f, base * 0.9999f, 0, -0.0f, kPrF32Infinity, 70000};
            uint16_t halves[8];
            drawCpuToHalves(F32x8::load(floats)).store(halves);
            for (uint32_t i = 0; i < 8; ++i) {
                PrFloat16 expected = prFloat16FromFloat(floats[i]);
                uint16_t bits = 0;
                prMemCopy(&bits, &expected, 2);
                CAPTURE(floats[i]);
                CHECK(halves[i] == bits);
            }
        }
    }
}

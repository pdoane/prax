// The context's state, its drawing and its pixels, rendered on the CPU, and on the platform's GPU where a test runs
// there.

#include "pr/canvas.h"
#include "pr/draw_cpu.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_select.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/string.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_textures.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestCanvasCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// Returns the CPU renderer on `device`, which keeps its texels in memory.
PrDrawRenderer* cpuRenderer(PrGpuDevice* device) {
    PrDrawExecutor* executor = nullptr;
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
    REQUIRE(prDrawRendererCreate(executor, nullptr, &renderer) == PrStatus_Ok);
    return renderer;
}

// A context on a device: a memory device unless the test names another. Its pixels read as straight-alpha sRGB bytes. A
// context on a GPU device draws its pixels in memory with the CPU renderer on the memory device that tests share.
struct TestCanvas {
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;   // the renderer on `device`, which presents the context
    PrTextureCache* textures = nullptr;   // the cache on `device` that realizes the images that the context draws
    PrDrawRenderer* rasterizer = nullptr; // the CPU renderer that draws the pixels of a context on a GPU device
    PrCanvas* handle = nullptr;

    explicit TestCanvas(uint32_t width = 100, uint32_t height = 50,
            PrCanvasSettings settings = prCanvasSettingsDefault(), PrGpuBackend backend = PrGpuBackend_Memory) {
        REQUIRE(gpuDeviceCreate(backend, nullptr, &device) == PrStatus_Ok);
        textures = harnessTextureCacheCreate(device);
        bool memory = backend == PrGpuBackend_Memory;
        if (memory) {
            renderer = cpuRenderer(device);
        } else {
            REQUIRE(prDrawRendererCreateForDevice(device, nullptr, &renderer) == PrStatus_Ok);
            rasterizer = cpuRenderer(harnessMemoryDevice());
        }
        PrCanvasDesc desc{
            .extent = PrUVec2{width, height},
            .settings = settings,
            .renderer = renderer,
            .textures = textures,
            .rasterizer = rasterizer,
            .rasterizerTextures = memory ? nullptr : harnessMemoryTextures(),
        };
        handle = prCanvasCreate(&desc);
    }
    ~TestCanvas() {
        prCanvasDestroy(handle);
        prDrawRendererDestroy(rasterizer);
        prDrawRendererDestroy(renderer);
        prTextureCacheDestroy(textures);
        prGpuDeviceDestroy(device);
    }

    // Returns the pixel at (x, y) as "r,g,b,a".
    String pixel(int32_t x, int32_t y) {
        uint8_t bytes[4];
        PrCanvasImageData data{
            .extent = PrUVec2{1, 1},
            .format = PrCanvasPixelFormat_RgbaUnorm8,
            .colorSpace = PrColorSpace_Srgb,
        };
        prCanvasGetImageData(handle, PrIVec2{x, y}, &data, bytes);
        return format("{},{},{},{}", bytes[0], bytes[1], bytes[2], bytes[3]);
    }

    // Returns true if each channel of the pixel at (x, y) is within `tolerance` of r, g, b, a.
    bool near(int32_t x, int32_t y, int r, int g, int b, int a, int tolerance = 2) {
        uint8_t bytes[4];
        PrCanvasImageData data{
            .extent = PrUVec2{1, 1},
            .format = PrCanvasPixelFormat_RgbaUnorm8,
            .colorSpace = PrColorSpace_Srgb,
        };
        prCanvasGetImageData(handle, PrIVec2{x, y}, &data, bytes);
        const int expected[] = {r, g, b, a};
        for (uint32_t i = 0; i < 4; ++i) {
            int difference = int(bytes[i]) - expected[i];
            if (difference > tolerance || difference < -tolerance)
                return false;
        }
        return true;
    }

    // Presents the context, and returns the pixel at (x, y) of the texture that it presents, premultiplied, as
    // "r,g,b,a".
    String shown(int32_t x, int32_t y) {
        PrCanvasPresentation presentation = prCanvasPresent(handle);
        REQUIRE(presentation.texture != nullptr);
        PrTextureView view{};
        prTextureView(presentation.texture, &view);
        uint8_t bytes[4] = {};
        gpuTextureRead(device, view.texture, PrGpuAccessFlag_ShaderRead, PrIVec2{x, y}, PrPixels{bytes, 4, {1, 1}});
        prTextureRelease(presentation.texture);
        return format("{},{},{},{}", bytes[0], bytes[1], bytes[2], bytes[3]);
    }

    String fillStyle() { return String(prCanvasStyle(handle, PrCanvasStyleRole_Fill).color); }
};

// A context on a memory device.
struct MemoryCanvas : TestCanvas {
    using TestCanvas::TestCanvas;
};

// A context on the platform's GPU device.
struct DeviceCanvas : TestCanvas {
    explicit DeviceCanvas(uint32_t width = 8, uint32_t height = 8,
            PrCanvasSettings settings = prCanvasSettingsDefault()) :
            TestCanvas(width, height, settings, PrGpuBackend_Default) {}
};

// Returns true if the build has lib/draw's GPU executor, and the run tests on the platform's GPU (harness::gpuTests).
bool deviceRenderers() {
#if defined(PR_CANVAS_TESTS_DRAW_GPU)
    return gpuTests();
#else
    return false;
#endif
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestCanvasCApi() == 0);
}

TEST_CASE("a new bitmap is transparent black, or opaque black without alpha") {
    MemoryCanvas canvas;
    CHECK(canvas.pixel(0, 0) == "0,0,0,0");
    PrCanvasSettings opaque = prCanvasSettingsDefault();
    opaque.alpha = false;
    MemoryCanvas solid(10, 10, opaque);
    CHECK(solid.pixel(5, 5) == "0,0,0,255");
}

TEST_CASE("fillRect paints the fill style within the rectangle") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 50, 50);
    CHECK(canvas.pixel(25, 25) == "0,255,0,255");
    CHECK(canvas.pixel(75, 25) == "0,0,0,0");
}

TEST_CASE("a color style reads back in its HTML-compatible serialization, and an invalid color is ignored") {
    MemoryCanvas canvas;
    CHECK(canvas.fillStyle() == "#000000");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "rgb(255, 0, 255)");
    CHECK(canvas.fillStyle() == "#ff00ff");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#ff00ffed");
    CHECK(canvas.fillStyle() == "rgba(255, 0, 255, 0.93)");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "hsl(120, 100%, 50%)");
    CHECK(canvas.fillStyle() == "#00ff00");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "color(srgb 0 1 0)");
    CHECK(canvas.fillStyle() == "color(srgb 0 1 0)");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "not a color");
    CHECK(canvas.fillStyle() == "color(srgb 0 1 0)");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "transparent");
    CHECK(canvas.fillStyle() == "rgba(0, 0, 0, 0)");
    // contrast-color() is white or black, and light-dark() its color for the scheme, a light one here.
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "contrast-color(white)");
    CHECK(canvas.fillStyle() == "#000000");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "light-dark(red, color(srgb 0 0 1))");
    CHECK(canvas.fillStyle() == "#ff0000");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "light-dark(color(srgb 0 0 1), red)");
    CHECK(canvas.fillStyle() == "color(srgb 0 0 1)");
    // A legacy color with a missing component is still legacy, its missing components zero.
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "rgb(300 none 400)");
    CHECK(canvas.fillStyle() == "#ff00ff");
}

TEST_CASE("restore returns the state that save pushed, and does nothing with no saved state") {
    MemoryCanvas canvas;
    prCanvasRestore(canvas.handle);
    prCanvasSave(canvas.handle);
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "red");
    prCanvasTranslate(canvas.handle, 10, 20);
    prCanvasSetLineWidth(canvas.handle, 4);
    prCanvasRestore(canvas.handle);
    CHECK(canvas.fillStyle() == "#000000");
    PrDAffine2 transform = prCanvasGetTransform(canvas.handle);
    CHECK(transform.e == 0);
    CHECK(transform.f == 0);
    CHECK(prCanvasLineWidth(canvas.handle) == 1);
}

TEST_CASE("the transform maps what is drawn") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#00f");
    prCanvasTranslate(canvas.handle, 50, 0);
    prCanvasScale(canvas.handle, 2, 1);
    prCanvasFillRect(canvas.handle, 0, 0, 10, 10);
    CHECK(canvas.pixel(65, 5) == "0,0,255,255");
    CHECK(canvas.pixel(75, 5) == "0,0,0,0");
    CHECK(canvas.pixel(45, 5) == "0,0,0,0");
}

TEST_CASE("clearRect clears within the clipping region") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    prCanvasRect(canvas.handle, 0, 0, 50, 50);
    prCanvasClip(canvas.handle, nullptr, PrPathFillRule_NonZero);
    prCanvasClearRect(canvas.handle, 0, 0, 100, 50);
    CHECK(canvas.pixel(25, 25) == "0,0,0,0");
    CHECK(canvas.pixel(75, 25) == "0,255,0,255");
}

TEST_CASE("a clip lasts until the state that it was made in is restored") {
    MemoryCanvas canvas;
    prCanvasSave(canvas.handle);
    prCanvasRect(canvas.handle, 0, 0, 10, 10);
    prCanvasClip(canvas.handle, nullptr, PrPathFillRule_NonZero);
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#f00");
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    prCanvasRestore(canvas.handle);
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#00f");
    prCanvasFillRect(canvas.handle, 50, 0, 50, 50);
    CHECK(canvas.pixel(5, 5) == "255,0,0,255");
    CHECK(canvas.pixel(30, 30) == "0,0,0,0");
    CHECK(canvas.pixel(75, 25) == "0,0,255,255");
}

TEST_CASE("the global alpha multiplies what is drawn") {
    MemoryCanvas canvas;
    prCanvasSetGlobalAlpha(canvas.handle, 0.5);
    prCanvasSetGlobalAlpha(canvas.handle, 2);
    CHECK(prCanvasGlobalAlpha(canvas.handle) == 0.5);
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    CHECK(canvas.near(50, 25, 0, 255, 0, 128));
}

TEST_CASE("copy replaces what lies beneath across the clipping region, even where the source is transparent") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    prCanvasSetGlobalCompositeOperation(canvas.handle, "copy");
    CHECK(prCanvasGlobalCompositeOperation(canvas.handle) == "copy");
    prCanvasSetGlobalCompositeOperation(canvas.handle, "Copy");
    CHECK(prCanvasGlobalCompositeOperation(canvas.handle) == "copy");
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#00f");
    prCanvasFillRect(canvas.handle, 0, 0, 50, 50);
    CHECK(canvas.pixel(25, 25) == "0,0,255,255");
    CHECK(canvas.pixel(75, 25) == "0,0,0,0");
}

TEST_CASE("clear clears only what the draw covers") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    prCanvasSetGlobalCompositeOperation(canvas.handle, "clear");
    prCanvasFillRect(canvas.handle, 0, 0, 50, 50);
    CHECK(canvas.pixel(25, 25) == "0,0,0,0");
    CHECK(canvas.pixel(75, 25) == "0,255,0,255");
}

TEST_CASE("a stroke is centered on its path at the line width") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Stroke, "#0f0");
    prCanvasSetLineWidth(canvas.handle, 10);
    prCanvasMoveTo(canvas.handle, 0, 25);
    prCanvasLineTo(canvas.handle, 100, 25);
    prCanvasStroke(canvas.handle, nullptr);
    CHECK(canvas.pixel(50, 21) == "0,255,0,255");
    CHECK(canvas.pixel(50, 28) == "0,255,0,255");
    CHECK(canvas.pixel(50, 31) == "0,0,0,0");
}

TEST_CASE("a stroke of the current default path takes its width from the transform at the time it strokes") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Stroke, "#0f0");
    prCanvasMoveTo(canvas.handle, 0, 25);
    prCanvasLineTo(canvas.handle, 100, 25);
    prCanvasScale(canvas.handle, 1, 10);
    prCanvasStroke(canvas.handle, nullptr);
    CHECK(canvas.pixel(50, 22) == "0,255,0,255");
    CHECK(canvas.pixel(50, 28) == "0,255,0,255");
}

TEST_CASE("setLineDash ignores a negative or non-finite segment, and repeats an odd list") {
    MemoryCanvas canvas;
    const double odd[] = {1, 2, 3};
    prCanvasSetLineDash(canvas.handle, odd, 3);
    REQUIRE(prCanvasLineDashCount(canvas.handle) == 6);
    CHECK(prCanvasGetLineDash(canvas.handle)[3] == 1);
    const double bad[] = {1, -1};
    prCanvasSetLineDash(canvas.handle, bad, 2);
    CHECK(prCanvasLineDashCount(canvas.handle) == 6);
}

TEST_CASE("a shadow is drawn offset and in its color, beneath the shape") {
    MemoryCanvas canvas;
    prCanvasSetShadowColor(canvas.handle, "#0f0");
    CHECK(prCanvasShadowColor(canvas.handle) == "#00ff00");
    prCanvasSetShadowOffset(canvas.handle, PrDVec2{50, 0});
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#f00");
    prCanvasFillRect(canvas.handle, 0, 0, 50, 50);
    CHECK(canvas.pixel(25, 25) == "255,0,0,255");
    CHECK(canvas.pixel(75, 25) == "0,255,0,255");
}

TEST_CASE("a linear gradient interpolates its stops along its line") {
    MemoryCanvas canvas;
    PrCanvasGradient* gradient = prCanvasGradientCreateLinear(0, 0, 100, 0);
    CHECK(prCanvasGradientAddColorStop(gradient, 0, "#f00") == PrStatus_Ok);
    CHECK(prCanvasGradientAddColorStop(gradient, 1, "#00f") == PrStatus_Ok);
    CHECK(prCanvasGradientAddColorStop(gradient, 1.5, "#00f") == PrStatus_OutOfRange);
    CHECK(prCanvasGradientAddColorStop(gradient, 0.5, "bogus") == PrStatus_Syntax);
    prCanvasSetStyleGradient(canvas.handle, PrCanvasStyleRole_Fill, gradient);
    prCanvasGradientRelease(gradient);
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    CHECK(canvas.near(0, 25, 255, 0, 0, 255, 4));
    CHECK(canvas.near(50, 25, 127, 0, 128, 255, 4));
    CHECK(canvas.near(99, 25, 0, 0, 255, 255, 4));
}

TEST_CASE("putImageData replaces pixels, and getImageData reads them back") {
    MemoryCanvas canvas;
    uint8_t pixels[2 * 2 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 10, 20, 30, 255};
    PrCanvasImageData data{
        .extent = PrUVec2{2, 2},
        .format = PrCanvasPixelFormat_RgbaUnorm8,
        .colorSpace = PrColorSpace_Srgb,
    };
    prCanvasPutImageData(canvas.handle, &data, pixels, PrIVec2{10, 10}, 0, 0, 2, 2);
    CHECK(canvas.pixel(10, 10) == "255,0,0,255");
    CHECK(canvas.pixel(11, 11) == "10,20,30,255");
    CHECK(canvas.pixel(-1, 0) == "0,0,0,0");
    // The dirty rectangle limits what is written.
    prCanvasPutImageData(canvas.handle, &data, pixels, PrIVec2{20, 20}, 1, 1, -1, -1);
    CHECK(canvas.pixel(20, 20) == "255,0,0,255");
    CHECK(canvas.pixel(21, 21) == "0,0,0,0");
}

TEST_CASE("drawImage draws a source rectangle into a destination rectangle") {
    MemoryCanvas source(10, 10);
    prCanvasSetStyleColor(source.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(source.handle, 0, 0, 5, 10);
    const PrTextureSource* image = prCanvasSnapshot(source.handle);
    REQUIRE(image != nullptr);
    MemoryCanvas canvas;
    prCanvasSetImageSmoothingEnabled(canvas.handle, false);
    PrCanvasImageSource from{.image = image, .extent = PrVec2{10, 10}, .originClean = true};
    prCanvasDrawImage(canvas.handle, &from, 0, 0, 10, 10, 0, 0, 100, 50);
    CHECK(canvas.pixel(25, 25) == "0,255,0,255");
    CHECK(canvas.pixel(75, 25) == "0,0,0,0");
    CHECK(prCanvasIsOriginClean(canvas.handle));
    PrCanvasImageSource tainted{.image = image, .extent = PrVec2{10, 10}, .originClean = false};
    prCanvasDrawImage(canvas.handle, &tainted, 0, 0, 10, 10, 0, 0, 10, 10);
    CHECK(!prCanvasIsOriginClean(canvas.handle));
    prTextureSourceRelease(image);
}

TEST_CASE("a pattern of an image with a transposing orientation repeats along the axes of the displayed image") {
    // The stored texels are 4 by 2: a red row over a blue row. Transposed, the image displays as 2 by 4, with a red
    // column to the left of a blue column.
    uint8_t texels[4 * 2 * 4] = {};
    for (uint32_t i = 0; i < 8; ++i) {
        texels[i * 4] = i < 4 ? 255 : 0;
        texels[i * 4 + 2] = i < 4 ? 0 : 255;
        texels[i * 4 + 3] = 255;
    }
    PrTextureDesc desc = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 2}, PrTextureAlpha_None);
    desc.orientation = PrTextureOrientationFlag_Transpose;
    const PrTextureSource* image = prTextureSourceCreatePixels(&desc, PrPixelView{texels, 4 * 4, {4, 2}});
    MemoryCanvas canvas;
    prCanvasSetImageSmoothingEnabled(canvas.handle, false);
    PrCanvasImageSource from{.image = image, .extent = PrVec2{2, 4}, .originClean = true};
    PrCanvasPattern* pattern = prCanvasPatternCreate(&from, PrCanvasRepetition_RepeatX);
    // The pattern's transform makes each displayed texel ten pixels wide and tall.
    prCanvasPatternSetTransform(pattern, PrDAffine2{10, 0, 0, 10, 0, 0});
    prCanvasSetStylePattern(canvas.handle, PrCanvasStyleRole_Fill, pattern);
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    CHECK(canvas.pixel(5, 20) == "255,0,0,255");
    CHECK(canvas.pixel(15, 20) == "0,0,255,255");
    // The image repeats horizontally every twenty pixels. It does not repeat vertically, so it ends at forty pixels.
    CHECK(canvas.pixel(25, 20) == "255,0,0,255");
    CHECK(canvas.pixel(35, 20) == "0,0,255,255");
    CHECK(canvas.pixel(5, 45) == "0,0,0,0");
    prCanvasPatternRelease(pattern);
    prTextureSourceRelease(image);
}

TEST_CASE("setting the extent clears the bitmap and resets the state") {
    MemoryCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 100, 50);
    uint64_t version = prCanvasVersion(canvas.handle);
    prCanvasSetExtent(canvas.handle, PrUVec2{100, 50});
    CHECK(prCanvasVersion(canvas.handle) != version);
    CHECK(canvas.pixel(50, 25) == "0,0,0,0");
    CHECK(canvas.fillStyle() == "#000000");
}

TEST_CASE("isPointInPath counts points on the path's edge as inside") {
    MemoryCanvas canvas;
    prCanvasRect(canvas.handle, 0, 0, 20, 20);
    CHECK(prCanvasIsPointInPath(canvas.handle, nullptr, 0, 0, PrPathFillRule_NonZero));
    CHECK(prCanvasIsPointInPath(canvas.handle, nullptr, 20, 10, PrPathFillRule_NonZero));
    CHECK(prCanvasIsPointInPath(canvas.handle, nullptr, 10, 10, PrPathFillRule_NonZero));
    CHECK(!prCanvasIsPointInPath(canvas.handle, nullptr, 21, 10, PrPathFillRule_NonZero));
    CHECK(!prCanvasIsPointInPath(canvas.handle, nullptr, kPrF64Nan, 10, PrPathFillRule_NonZero));
}

TEST_CASE("isPointInStroke tests the stroke at the line width") {
    MemoryCanvas canvas;
    prCanvasSetLineWidth(canvas.handle, 10);
    prCanvasMoveTo(canvas.handle, 0, 25);
    prCanvasLineTo(canvas.handle, 100, 25);
    CHECK(prCanvasIsPointInStroke(canvas.handle, nullptr, 50, 29));
    CHECK(!prCanvasIsPointInStroke(canvas.handle, nullptr, 50, 31));
}

TEST_CASE("a bitmap on a device is drawn there by the renderer that presents it, and a read replays its drawing" *
        doctest::skip(!deviceRenderers())) {
    DeviceCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#f00");
    prCanvasFillRect(canvas.handle, 0, 0, 4, 8);
    CHECK(canvas.shown(1, 1) == "255,0,0,255");
    CHECK(canvas.shown(6, 1) == "0,0,0,0");
    CHECK(canvas.pixel(1, 1) == "255,0,0,255");
    CHECK(canvas.pixel(6, 1) == "0,0,0,0");
}

TEST_CASE("an image that a bitmap on a device draws is drawn there and in memory, each from its own device's texture" *
        doctest::skip(!deviceRenderers())) {
    // A 2 by 1 image: green, then blue.
    uint8_t texels[] = {0, 255, 0, 255, 0, 0, 255, 255};
    PrTextureDesc desc = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{2, 1}, PrTextureAlpha_None);
    const PrTextureSource* image = prTextureSourceCreatePixels(&desc, PrPixelView{texels, 8, {2, 1}});
    DeviceCanvas canvas;
    prCanvasSetImageSmoothingEnabled(canvas.handle, false);
    PrCanvasImageSource from{.image = image, .extent = PrVec2{2, 1}, .originClean = true};
    prCanvasDrawImage(canvas.handle, &from, 0, 0, 2, 1, 0, 0, 8, 4);
    CHECK(canvas.shown(1, 1) == "0,255,0,255");
    CHECK(canvas.shown(6, 1) == "0,0,255,255");
    CHECK(canvas.pixel(1, 1) == "0,255,0,255");
    CHECK(canvas.pixel(6, 1) == "0,0,255,255");
    // The image draws again on both devices after a read.
    prCanvasDrawImage(canvas.handle, &from, 0, 0, 2, 1, 0, 4, 8, 4);
    CHECK(canvas.pixel(1, 5) == "0,255,0,255");
    CHECK(canvas.shown(6, 5) == "0,0,255,255");
    prTextureSourceRelease(image);
}

TEST_CASE("a bitmap on a device draws each recording once, whether a read or a presentation comes first" *
        doctest::skip(!deviceRenderers())) {
    DeviceCanvas canvas;
    auto halfOpaque = [](const String& pixel) { return pixel == "0,0,128,128" || pixel == "0,0,127,127"; };
    // A half-opaque fill, which would be more opaque if it drew twice.
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "rgba(0, 0, 255, 0.5)");
    prCanvasFillRect(canvas.handle, 0, 0, 8, 8);
    CHECK(canvas.near(1, 1, 0, 0, 255, 128));
    CHECK(halfOpaque(canvas.shown(1, 1)));
    CHECK(halfOpaque(canvas.shown(1, 1)));
    CHECK(canvas.near(1, 1, 0, 0, 255, 128));

    // A write follows the drawing before it.
    prCanvasFillRect(canvas.handle, 0, 0, 8, 8);
    PrCanvasImageData data{
        .extent = PrUVec2{1, 1},
        .format = PrCanvasPixelFormat_RgbaUnorm8,
        .colorSpace = PrColorSpace_Srgb,
    };
    uint8_t red[4] = {255, 0, 0, 255};
    prCanvasPutImageData(canvas.handle, &data, red, PrIVec2{2, 2}, 0, 0, 1, 1);
    CHECK(canvas.pixel(2, 2) == "255,0,0,255");
    CHECK(canvas.near(1, 1, 0, 0, 255, 191));
    CHECK(canvas.shown(2, 2) == "255,0,0,255");
}

TEST_CASE("a bitmap on a device that keeps more drawing than a read should replay draws in memory, and shows it" *
        doctest::skip(!deviceRenderers())) {
    DeviceCanvas canvas;
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#00f");
    // Each presentation makes a segment, and none covers the bitmap, so each is kept for a read until there are too
    // many, and the context then draws in memory.
    for (uint32_t i = 0; i < 300; ++i) {
        prCanvasFillRect(canvas.handle, 0, 0, 1, 1);
        prTextureRelease(prCanvasPresent(canvas.handle).texture);
    }
    prCanvasFillRect(canvas.handle, 4, 4, 2, 2);
    CHECK(canvas.shown(4, 4) == "0,0,255,255");
    CHECK(canvas.shown(0, 0) == "0,0,255,255");
    CHECK(canvas.pixel(4, 4) == "0,0,255,255");
    CHECK(canvas.pixel(2, 2) == "0,0,0,0");
}

TEST_CASE("a context to be read frequently draws in memory, and shows what it drew" * doctest::skip(!deviceRenderers())) {
    PrCanvasSettings settings = prCanvasSettingsDefault();
    settings.willReadFrequently = true;
    DeviceCanvas canvas(8, 8, settings);
    prCanvasSetStyleColor(canvas.handle, PrCanvasStyleRole_Fill, "#0f0");
    prCanvasFillRect(canvas.handle, 0, 0, 4, 8);
    CHECK(canvas.pixel(1, 1) == "0,255,0,255");
    CHECK(canvas.shown(1, 1) == "0,255,0,255");
    CHECK(canvas.shown(6, 1) == "0,0,0,0");
}

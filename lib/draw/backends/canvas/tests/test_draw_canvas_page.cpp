// The Canvas 2D executor's rendering, in a browser: each picture renders through the browser's 2D context and through
// the CPU executor, on the same Canvas 2D device, and the two must agree within the differences of their rasterizers.

#include "pr/array.h"
#include "pr/draw_canvas.h"
#include "pr/draw_cpu.h"
#include "pr/draw_filter.h"
#include "pr/draw_picture.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_select.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/path.h"
#include "pr/string.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

// How a picture's two renders differ.
struct Difference {
    double canvasInk;       // the sum of the canvas render's alpha, in pixels
    double cpuInk;          // the same of the CPU render
    double differing;       // the fraction of pixels whose premultiplied channels differ by more than the tolerance
    uint64_t uploaded;      // the bytes of texels that the canvas render uploaded: what it rasterized
};

// A Canvas 2D device, a cache of its textures, and the Canvas 2D and CPU renderers on it.
struct Renderers {
    PrGpuDevice* device = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawRenderer* canvas = nullptr;
    PrDrawRenderer* cpu = nullptr;
    PrDrawStats stats{};           // of the last render

    Renderers() {
        REQUIRE(gpuDeviceCreate(PrGpuBackend_Canvas2d, nullptr, &device) == PrStatus_Ok);
        PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
        textures = prTextureCacheCreate(&desc);
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        // The canvas executor rasterizes with a CPU renderer of its own.
        PrDrawExecutor* executor = nullptr;
        PrDrawRenderer* rasterizer = nullptr;
        REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, &options, &rasterizer) == PrStatus_Ok);
        REQUIRE(prDrawCanvasCreate(device, rasterizer, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, &options, &canvas) == PrStatus_Ok);
        REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, &options, &cpu) == PrStatus_Ok);
    }

    ~Renderers() {
        prDrawRendererDestroy(cpu);
        prDrawRendererDestroy(canvas);
        prTextureCacheDestroy(textures);
        prGpuDeviceDestroy(device);
    }

    Renderers(const Renderers&) = delete;
    Renderers& operator=(const Renderers&) = delete;

    // Renders the play with `renderer` over a transparent texture of `extent`, and reads the texture back.
    Array<uint8_t> render(PrDrawRenderer* renderer, const PrDrawPlay& play, PrUVec2 extent) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrGpuTexture texture{};
        REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
        REQUIRE(prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok);
        PrGpuSubresources all{};
        prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
        PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
        prGpuPassEnd(encoder);
        prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
        gpuSubmitAndWait(commands);
        stats = prDrawFrameStats(frame);
        Array<uint8_t> pixels(size_t(extent.x) * extent.y * 4);
        gpuTextureRead(device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{pixels.data(), size_t(extent.x) * 4, extent});
        prDrawFrameDestroy(frame);
        prGpuTextureRelease(device, texture);
        return pixels;
    }

    // Renders the play with both renderers and measures how they differ, counting a pixel as different if a channel
    // differs by more than `tolerance`.
    Difference compare(const PrDrawPlay& play, PrUVec2 extent, int tolerance) {
        Array<uint8_t> drawn = render(canvas, play, extent);
        Difference d{.uploaded = stats.uploadBytes};
        Array<uint8_t> expected = render(cpu, play, extent);
        uint64_t differing = 0;
        for (uint32_t i = 0; i < drawn.count(); i += 4) {
            d.canvasInk += drawn[i + 3] / 255.0;
            d.cpuInk += expected[i + 3] / 255.0;
            for (uint32_t k = 0; k < 4; ++k) {
                int difference = int(drawn[i + k]) - int(expected[i + k]);
                if (max(difference, -difference) > tolerance) {
                    ++differing;
                    break;
                }
            }
        }
        d.differing = double(differing) / (double(extent.x) * extent.y);
        return d;
    }

    Difference compare(const PrDrawPicture* picture, PrUVec2 extent, int tolerance) {
        return compare(PrDrawPlay{.picture = picture}, extent, tolerance);
    }
};

// Whether the canvas render rasterizes some of what it draws.
enum {
    Drawn_Native,
    Drawn_Rasterized,
};
typedef uint8_t Drawn;

// Checks that a picture's renders agree: their ink within `inkEpsilon` of each other, as a fraction, and at most
// `differing` of the pixels differing. Both draw something, and the canvas render rasterizes as `drawn` says.
void agree(const Difference& d, double inkEpsilon, double differing, Drawn drawn = Drawn_Native) {
    CHECK(d.cpuInk > 0);
    CHECK((d.uploaded != 0) == (drawn == Drawn_Rasterized));
    CHECK(d.canvasInk == doctest::Approx(d.cpuInk).epsilon(inkEpsilon));
    CHECK(d.differing <= differing);
}

// A recording, released with its recorder.
struct Recording {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    const PrDrawPicture* picture = nullptr;

    Recording() { prDrawRecorderBegin(recorder); }
    ~Recording() {
        prDrawPictureRelease(picture);
        prDrawRecorderDestroy(recorder);
    }
    Recording(const Recording&) = delete;
    Recording& operator=(const Recording&) = delete;

    const PrDrawPicture* finish() {
        picture = prDrawRecorderFinish(recorder);
        return picture;
    }
};

void shape(PrDrawRecorder* recorder, PrDrawGeometry g, PrDrawPaint paint) {
    prDrawShape(recorder, g, paint);
}

void rect(PrDrawRecorder* recorder, PrRect r, PrDrawPaint paint) {
    shape(recorder, prDrawGeometryRect(r), paint);
}

PrColor16 color(float r, float g, float b, float a) {
    return prColor16FromColor(PrColor{r, g, b, a});
}

// The page packages the font under /fonts (pr_page_tests).
const PrFont* load(const char* name) {
    String path = format("/fonts/{}", name);
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// The colors of a hue wheel, as seven stops from red back to red.
void wheelStops(PrDrawColorStop (&out)[7]) {
    for (uint32_t i = 0; i < 7; ++i) {
        float hue = float(i % 6) / 6;
        auto clamp = [](float v) { return v < 0 ? 0 : v > 1 ? 1 : v; };
        out[i] = PrDrawColorStop{
            .offset = float(i) / 6,
            .color = color(clamp(prF32Abs(hue * 6 - 3) - 1), clamp(2 - prF32Abs(hue * 6 - 2)),
                clamp(2 - prF32Abs(hue * 6 - 4)), 1),
        };
    }
}

// The texels of a checkerboard of 4 by 4: opaque red and half-transparent blue, premultiplied.
void checkerTexels(uint8_t (&texels)[64]) {
    for (uint32_t i = 0; i < 16; ++i) {
        bool red = ((i % 4) + (i / 4)) % 2 == 0;
        uint8_t* t = texels + i * 4;
        t[0] = red ? 255 : 0;
        t[1] = 0;
        t[2] = red ? 0 : 128;
        t[3] = red ? 255 : 128;
    }
}

// Returns a filter of one node over the layer's bounds.
const PrDrawFilter* filterOf(const PrDrawFilterNode& node, PrRect region = PrRect{}) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    if (!prRectIsEmpty(region))
        prDrawFilterBuilderSetRegion(builder, region);
    prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the canvas executor fills shapes as the cpu executor does") {
    Renderers r;
    Recording g;
    rect(g.recorder, PrRect{4.25f, 6.5f, 40.75f, 30}, PrDrawPaint{.color = color(1, 0, 0, 1)});
    prDrawPushTransform(g.recorder, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{70, 32}))),
    });
    shape(g.recorder, prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{22, 14}), PrDrawPaint{.color = color(0, 0, 1, 0.8f)});
    prDrawPop(g.recorder);
    shape(g.recorder, prDrawGeometryCornerRect(prCornerRectRound(PrRect{6, 36, 44, 60}, 8)),
        PrDrawPaint{.color = color(0, 0.5f, 0, 1)});
    PrDrawStroke capsule = prDrawStrokeDefault();
    capsule.shape.width = 12;
    capsule.shape.startCap = capsule.shape.endCap = PrPathCap_Round;
    shape(g.recorder, prDrawGeometryLine(PrVec2{100, 10}, PrVec2{120, 54}),
        PrDrawPaint{.color = color(0.5f, 0, 0.5f, 1), .stroke = &capsule});
    agree(r.compare(g.finish(), PrUVec2{128, 64}, 32), 0.01, 0.01);
}

TEST_CASE("the canvas executor fills a path by its rule") {
    Renderers r;
    PrPath* path = prPathCreate();
    prPathAddRect(path, PrRect{8, 8, 56, 56});
    prPathAddEllipse(path, PrVec2{32, 32}, PrVec2{12, 12}, 0);
    prPathMoveTo(path, PrVec2{70, 10});
    prPathCubicTo(path, PrVec2{130, 0}, PrVec2{60, 70}, PrVec2{120, 56});
    prPathClose(path);
    const PrPathFillRule rules[] = {PrPathFillRule_EvenOdd, PrPathFillRule_NonZero};
    for (PrPathFillRule rule : rules) {
        CAPTURE(int(rule));
        Recording g;
        shape(g.recorder, prDrawGeometryPath(path, rule), PrDrawPaint{.color = color(0, 0, 0, 1)});
        agree(r.compare(g.finish(), PrUVec2{128, 64}, 32), 0.01, 0.01);
    }
    prPathDestroy(path);
}

TEST_CASE("the canvas executor strokes with each join, cap and dash, and lowers what it does not stroke") {
    Renderers r;
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{10, 50});
    prPathLineTo(path, PrVec2{30, 10});
    prPathLineTo(path, PrVec2{50, 50});
    prPathCubicTo(path, PrVec2{70, 0}, PrVec2{100, 70}, PrVec2{118, 20});
    const float dashes[2] = {9, 4};
    const PrPathJoin joins[3] = {PrPathJoin_Miter, PrPathJoin_Round, PrPathJoin_Bevel};
    const PrPathCap caps[3] = {PrPathCap_Butt, PrPathCap_Round, PrPathCap_Square};
    PrDrawColorStop stops[2] = {{.offset = 0, .color = color(1, 0, 0, 1)}, {.offset = 1, .color = color(0, 0, 1, 1)}};
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{128, 0}, stops, 2);
    for (uint32_t i = 0; i < 6; ++i) {
        CAPTURE(i);
        Recording g;
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 6;
        stroke.shape.join = joins[i % 3];
        stroke.shape.startCap = caps[i % 3];
        stroke.shape.endCap = caps[i % 3];
        if (i == 3) {
            stroke.shape.dashes = dashes;
            stroke.shape.dashCount = 2;
        }
        // A triangle cap and a stroke painted with a brush lower into their outlines.
        if (i == 4)
            stroke.shape.startCap = stroke.shape.endCap = PrPathCap_Triangle;
        PrDrawPaint paint{.color = color(0, 0, 0, 1), .stroke = &stroke};
        if (i == 5)
            paint.brush = &brush;
        shape(g.recorder, prDrawGeometryPath(path, PrPathFillRule_NonZero), paint);
        agree(r.compare(g.finish(), PrUVec2{128, 64}, 48), 0.02, 0.02);
    }
    prPathDestroy(path);
}

TEST_CASE("the canvas executor paints each kind of gradient as the cpu executor does") {
    PrDrawColorStop wheel[7];
    wheelStops(wheel);
    PrDrawColorStop hard[4] = {
        {.offset = 0, .color = color(1, 0, 0, 1)},
        {.offset = 0.5f, .color = color(1, 0, 0, 1)},
        {.offset = 0.5f, .color = color(0, 0, 1, 1)},
        {.offset = 1, .color = color(0, 0, 1, 1)},
    };
    PrDrawColorStop fade[2] = {{.offset = 0, .color = color(1, 0, 0, 1)}, {.offset = 1, .color = color(0, 0, 1, 0)}};
    struct Case {
        PrDrawBrushKind kind;
        PrDrawExtend extend;
        const PrDrawColorStop* stops;
        uint32_t count;
        PrColorSpace space;
    };
    const Case cases[] = {
        {PrDrawBrushKind_Linear, PrDrawExtend_Pad, fade, 2, PrColorSpace_Srgb},
        {PrDrawBrushKind_Linear, PrDrawExtend_Repeat, wheel, 7, PrColorSpace_Srgb},
        {PrDrawBrushKind_Linear, PrDrawExtend_Reflect, hard, 4, PrColorSpace_Srgb},
        {PrDrawBrushKind_Linear, PrDrawExtend_Pad, fade, 2, PrColorSpace_Oklab},
        {PrDrawBrushKind_Radial, PrDrawExtend_Repeat, wheel, 7, PrColorSpace_Srgb},
        {PrDrawBrushKind_Conic, PrDrawExtend_Pad, wheel, 7, PrColorSpace_Srgb},
        {PrDrawBrushKind_Diamond, PrDrawExtend_Reflect, wheel, 7, PrColorSpace_Srgb},
    };
    Renderers r;
    for (const Case& k : cases) {
        CAPTURE(int(k.kind));
        CAPTURE(int(k.extend));
        CAPTURE(int(k.space));
        Recording g;
        PrDrawBrush brush = prDrawBrushDefault(k.kind);
        brush.extend = k.extend;
        brush.interpolationSpace = k.space;
        brush.transform = prAffine2Rotate(0.3f);
        brush.stops = k.stops;
        brush.stopCount = k.count;
        brush.linear.start = PrVec2{10, 10};
        brush.linear.end = PrVec2{40, 20};
        if (k.kind == PrDrawBrushKind_Radial)
            brush.radial = {PrVec2{50, 20}, 0, PrVec2{50, 20}, 30};
        if (k.kind == PrDrawBrushKind_Conic)
            brush.conic = {PrVec2{50, 20}, 0.4f};
        if (k.kind == PrDrawBrushKind_Diamond)
            brush.diamond = {PrVec2{50, 20}, PrVec2{25, 15}};
        shape(g.recorder, prDrawGeometryEllipse(PrVec2{50, 50}, PrVec2{45, 40}),
            PrDrawPaint{.color = color(1, 1, 1, 1), .brush = &brush});
        // A ramp whose alpha changes mixes unpremultiplied in the context, through stops that come close to the
        // premultiplied mix, so its ink differs a little.
        Drawn drawn = k.kind == PrDrawBrushKind_Diamond ? Drawn_Rasterized : Drawn_Native;
        agree(r.compare(g.finish(), PrUVec2{100, 100}, 16), 0.02, 0.03, drawn);
    }
}

TEST_CASE("the canvas executor draws textures, the cache's textures and pictures as images and brushes") {
    Renderers r;
    uint8_t texels[64];
    checkerTexels(texels);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(r.device, &desc, &texture) == PrStatus_Ok);
    prGpuTextureWrite(r.device, texture, PrIVec2{0, 0}, PrPixelView{texels, 16, {4, 4}});
    PrTextureView view = prTextureViewWhole(r.device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(r.device, &view, 0);
    const PrTextureSource* checker =
        prTextureSourceCreateCopy(PrPixelView{texels, 16, {4, 4}}, PrPixelFormat_Rgba8, PrTextureAlpha_Premultiplied);
    const PrTexture* cached = nullptr;
    prTextureCacheRealize(r.textures, checker, prTextureCacheAskEncoded(0), &cached);
    REQUIRE(cached != nullptr);
    PrTextureView cachedView{};
    prTextureView(cached, &cachedView);
    Recording inner;
    prDrawPushTransform(inner.recorder, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.5f), prAffine2Translate(PrVec2{8, 8}))),
    });
    shape(inner.recorder, prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{7, 5}), PrDrawPaint{.color = color(0, 0.6f, 0.2f, 1)});
    prDrawPop(inner.recorder);
    const PrDrawSource sources[3] = {
        prDrawSourceTexture(handle, PrRect{0, 0, 4, 4}, 0),
        prDrawSourceTexture(cached, PrRect{0, 0, 4, 4}, 0),
        prDrawSourcePicture(inner.finish(), PrRect{0, 0, 16, 16}),
    };
    const PrDrawSampling samplings[] = {PrDrawSampling_Nearest, PrDrawSampling_Linear};
    for (uint32_t s = 0; s < 3; ++s) {
        for (PrDrawSampling sampling : samplings) {
            CAPTURE(s);
            CAPTURE(int(sampling));
            Recording g;
            // The source over one tile, as a brush and as an image, then repeated across a turned rectangle.
            PrDrawBrush brush = prDrawBrushImage(sources[s], PrRect{8, 8, 40, 40}, sampling);
            rect(g.recorder, PrRect{8, 8, 40, 40}, PrDrawPaint{.color = color(1, 1, 1, 1), .brush = &brush});
            PrDrawImageDraw draw{.source = sources[s], .destination = PrRect{8, 44, 24, 60}, .sampling = sampling};
            prDrawImage(g.recorder, &draw, PrDrawPaint{.color = color(1, 1, 1, 0.8f)});
            brush.image.tiles.x = PrDrawExtend_Repeat;
            brush.image.tiles.y = PrDrawExtend_Repeat;
            brush.transform = prAffine2Rotate(0.2f);
            rect(g.recorder, PrRect{48, 4, 124, 60}, PrDrawPaint{.color = color(1, 1, 1, 1), .brush = &brush});
            // A texture of premultiplied texels is native, and anything else rasterizes.
            bool native = s == 0 || (s == 1 && cachedView.alpha == PrTextureAlpha_Premultiplied);
            agree(r.compare(g.finish(), PrUVec2{128, 64}, 48), 0.02, 0.04, native ? Drawn_Native : Drawn_Rasterized);
        }
    }
    prTextureRelease(cached);
    prTextureSourceRelease(checker);
    prTextureRelease(handle);
    prGpuTextureRelease(r.device, texture);
}

TEST_CASE("the canvas executor clips to rects and paths, nested") {
    Renderers r;
    Recording g;
    // An ellipse, and inside it a rect in a rotated space.
    PrDrawClip ellipse{.geometry = prDrawGeometryEllipse(PrVec2{48, 32}, PrVec2{30, 20})};
    prDrawPushClip(g.recorder, ellipse);
    PrDrawTransform turned{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.4f), prAffine2Translate(PrVec2{40, 4}))),
    };
    prDrawPushTransform(g.recorder, turned);
    PrDrawClip box{.geometry = prDrawGeometryRect(PrRect{0, 0, 40, 30})};
    prDrawPushClip(g.recorder, box);
    rect(g.recorder, PrRect{-100, -100, 128, 64}, PrDrawPaint{.color = color(0, 0, 0, 1)});
    prDrawPop(g.recorder);
    prDrawPop(g.recorder);
    prDrawPop(g.recorder);
    PrDrawClip round{.geometry = prDrawGeometryCornerRect(prCornerRectRound(PrRect{90, 8, 124, 56}, 10))};
    prDrawPushClip(g.recorder, round);
    rect(g.recorder, PrRect{0, 0, 128, 64}, PrDrawPaint{.color = color(0.8f, 0.2f, 0, 1)});
    prDrawPop(g.recorder);
    agree(r.compare(g.finish(), PrUVec2{128, 64}, 48), 0.02, 0.02);
}

TEST_CASE("the canvas executor composites layers with opacity, blend modes and operators") {
    Renderers r;
    Recording g;
    rect(g.recorder, PrRect{0, 0, 128, 32}, PrDrawPaint{.color = color(0.9f, 0.7f, 0.1f, 1)});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.6f;
    prDrawPushLayer(g.recorder, &layer);
    rect(g.recorder, PrRect{8, 8, 48, 56}, PrDrawPaint{.color = color(0, 0, 1, 1)});
    rect(g.recorder, PrRect{28, 16, 68, 48}, PrDrawPaint{.color = color(1, 0, 0, 1)});
    prDrawPop(g.recorder);
    layer = prDrawLayerDefault();
    layer.blendMode = PrDrawBlendMode_Multiply;
    prDrawPushLayer(g.recorder, &layer);
    shape(g.recorder, prDrawGeometryEllipse(PrVec2{100, 32}, PrVec2{22, 22}), PrDrawPaint{.color = color(0.2f, 0.6f, 1, 1)});
    prDrawPop(g.recorder);
    rect(g.recorder, PrRect{80, 40, 124, 60},
        PrDrawPaint{.color = color(0, 1, 0, 0.7f), .blendMode = PrDrawBlendMode_Screen});
    // An operator that the context has, and one that it would apply past the draw, which rasterizes.
    rect(g.recorder, PrRect{4, 4, 20, 20}, PrDrawPaint{.color = color(0, 0, 0, 1), .composite = PrDrawComposite_Xor});
    rect(g.recorder, PrRect{50, 2, 70, 12},
        PrDrawPaint{.color = color(0, 0.5f, 0, 1), .composite = PrDrawComposite_SourceIn});
    agree(r.compare(g.finish(), PrUVec2{128, 64}, 32), 0.01, 0.01, Drawn_Rasterized);
}

TEST_CASE("the canvas executor filters a layer with blurs and drop shadows, and rasterizes other filters") {
    Renderers r;
    PrDrawFilterNode blur{.kind = PrDrawFilterKind_Blur, .inputs = {PrDrawFilterInput_Source, 0}};
    blur.blur.sigma = PrVec2{3, 3};
    PrDrawFilterNode shadow{.kind = PrDrawFilterKind_Shadow, .inputs = {PrDrawFilterInput_Source, 0}};
    shadow.shadow = PrDrawFilterShadow{.offset = PrVec2{4, 5}, .sigma = PrVec2{3, 3}, .color = color(0, 0, 0, 0.6f)};
    PrDrawFilterNode saturate{.kind = PrDrawFilterKind_ColorMatrix, .inputs = {PrDrawFilterInput_Source, 0}};
    saturate.matrix = prDrawColorMatrixSaturate(0.2f);
    const PrDrawFilterNode* nodes[] = {&blur, &shadow, &saturate};
    for (const PrDrawFilterNode* node : nodes) {
        CAPTURE(int(node->kind));
        const PrDrawFilter* filter = filterOf(*node);
        Recording g;
        PrDrawLayer layer = prDrawLayerDefault();
        layer.bounds = PrRect{0, 0, 128, 64};
        layer.filter = filter;
        prDrawPushLayer(g.recorder, &layer);
        shape(g.recorder, prDrawGeometryCornerRect(prCornerRectRound(PrRect{20, 14, 70, 44}, 6)),
            PrDrawPaint{.color = color(0.1f, 0.4f, 0.9f, 1)});
        prDrawPop(g.recorder);
        Drawn drawn = node == &saturate ? Drawn_Rasterized : Drawn_Native;
        agree(r.compare(g.finish(), PrUVec2{128, 64}, 16), 0.03, 0.05, drawn);
        prDrawFilterRelease(filter);
    }
}

TEST_CASE("the canvas executor reads a backdrop through an isolated layer that is not a backdrop root") {
    Renderers r;
    PrDrawFilterNode blur{.kind = PrDrawFilterKind_Blur, .inputs = {PrDrawFilterInput_Backdrop, 0}};
    blur.blur.sigma = PrVec2{3, 3};
    // A backdrop draws over its filter's region, which is the inner layer's box.
    const PrDrawFilter* filter = filterOf(blur, PrRect{24, 4, 120, 60});
    // The backdrop reads the square beneath the layer through the isolated layer, unless that is a backdrop root.
    const bool roots[] = {false, true};
    for (bool root : roots) {
        CAPTURE(root);
        Recording g;
        rect(g.recorder, PrRect{8, 8, 56, 56}, PrDrawPaint{.color = color(0.8f, 0.1f, 0.1f, 1)});
        PrDrawLayer isolated = prDrawLayerDefault();
        isolated.isolated = true;
        isolated.backdropRoot = root;
        prDrawPushLayer(g.recorder, &isolated);
        rect(g.recorder, PrRect{40, 16, 100, 48}, PrDrawPaint{.color = color(0.1f, 0.5f, 0.9f, 1)});
        PrDrawLayer inner = prDrawLayerDefault();
        inner.bounds = PrRect{24, 4, 120, 60};
        inner.backdrop = filter;
        prDrawPushLayer(g.recorder, &inner);
        rect(g.recorder, PrRect{24, 4, 120, 60}, PrDrawPaint{.color = color(1, 1, 1, 0.2f)});
        prDrawPop(g.recorder);
        prDrawPop(g.recorder);
        agree(r.compare(g.finish(), PrUVec2{128, 64}, 16), 0.03, 0.05);
    }
    prDrawFilterRelease(filter);
}

TEST_CASE("the canvas executor casts drop and inner shadows") {
    Renderers r;
    Recording g;
    PrDrawShadow drop{.shape = prCornerRectRound(PrRect{10, 10, 54, 50}, 8), .offset = PrVec2{3, 4}, .sigma = 4};
    prDrawShadow(g.recorder, &drop, PrDrawPaint{.color = color(0, 0, 0, 0.7f)});
    PrDrawShadow inner{
        .kind = PrDrawShadowKind_Inner,
        .shape = prCornerRectRound(PrRect{72, 10, 118, 50}, 8),
        .offset = PrVec2{2, 3},
        .sigma = 3,
        .spread = 1,
    };
    prDrawShadow(g.recorder, &inner, PrDrawPaint{.color = color(0.5f, 0, 0, 0.8f)});
    // The context blurs with its own approximation of a Gaussian, so the ink differs by a few percent while few pixels
    // differ much.
    agree(r.compare(g.finish(), PrUVec2{128, 64}, 16), 0.1, 0.02);
}

TEST_CASE("the canvas executor masks a layer by alpha and by luminance, with a brush or a picture") {
    Renderers r;
    PrDrawColorStop stops[2] = {{.offset = 0, .color = color(1, 1, 1, 1)}, {.offset = 1, .color = color(0, 0, 0, 0)}};
    PrDrawBrush fade = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{128, 0}, stops, 2);
    PrRect area{0, 0, 128, 64};
    Recording masking;
    shape(masking.recorder, prDrawGeometryEllipse(PrVec2{64, 32}, PrVec2{56, 26}),
        PrDrawPaint{.color = color(1, 1, 1, 1), .brush = &fade});
    // The context paints the gradient itself, and draws the picture as the CPU executor rasterizes it.
    const PrDrawBrush brushes[] = {
        fade,
        prDrawBrushImage(prDrawSourcePicture(masking.finish(), area), area, PrDrawSampling_Linear),
    };
    const PrDrawMaskMode modes[] = {PrDrawMaskMode_Alpha, PrDrawMaskMode_Luminance};
    const bool inverts[] = {false, true};
    for (uint32_t b = 0; b < 2; ++b) {
        for (PrDrawMaskMode mode : modes) {
            for (bool invert : inverts) {
                CAPTURE(b);
                CAPTURE(int(mode));
                CAPTURE(invert);
                PrDrawMask mask{.brush = brushes[b], .mode = mode, .space = PrColorSpace_Srgb, .invert = invert};
                Recording g;
                PrDrawLayer layer = prDrawLayerDefault();
                layer.bounds = area;
                layer.mask = &mask;
                prDrawPushLayer(g.recorder, &layer);
                rect(g.recorder, area, PrDrawPaint{.color = color(0.2f, 0.3f, 0.9f, 1)});
                prDrawPop(g.recorder);
                Drawn drawn = b == 0 ? Drawn_Native : Drawn_Rasterized;
                agree(r.compare(g.finish(), PrUVec2{128, 64}, 16), 0.02, 0.03, drawn);
            }
        }
    }
}

TEST_CASE("the canvas executor draws glyphs, filled and stroked") {
    Renderers r;
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 1.5f;
    const PrDrawStroke* outlines[2] = {nullptr, &stroke};
    for (const PrDrawStroke* outline : outlines) {
        CAPTURE(outline != nullptr);
        Array<PrFontGlyph> glyphs;
        PrVec2 pen{6, 46};
        for (const char* c = "Hxg&Q"; *c != 0; ++c) {
            uint16_t id = prFontCodePointGlyph(font, uint32_t(*c));
            glyphs.push(PrFontGlyph{id, pen});
            pen.x += prFontGlyphAdvance(font, id, 0) * 32;
        }
        PrFontGlyphRun run{};
        run.font = font;
        run.size = 32;
        run.glyphs = glyphs.data();
        run.glyphCount = glyphs.count();
        // The second play draws the outlines that the first cached.
        for (uint32_t play = 0; play < 2; ++play) {
            Recording g;
            prDrawGlyphs(g.recorder, &run, PrVec2{}, PrDrawPaint{.color = color(0, 0, 0, 1), .stroke = outline});
            agree(r.compare(g.finish(), PrUVec2{128, 64}, 64), 0.03, 0.04);
        }
    }
    prFontRelease(font);
}

TEST_CASE("the canvas executor rasterizes a projected layer, which it cannot place") {
    Renderers r;
    Recording g;
    PrMatrix4 projection = prMatrix4Identity();
    projection.m[0][3] = 0.004f;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.projection = &projection;
    layer.bounds = PrRect{10, 10, 110, 54};
    prDrawPushLayer(g.recorder, &layer);
    rect(g.recorder, PrRect{10, 10, 110, 54}, PrDrawPaint{.color = color(0.3f, 0.6f, 0.1f, 1)});
    prDrawPop(g.recorder);
    agree(r.compare(g.finish(), PrUVec2{128, 64}, 8), 0.01, 0.01, Drawn_Rasterized);
}

TEST_CASE("the canvas executor draws what it rasterized again, while it holds still, without rasterizing it") {
    Renderers r;
    Recording g;
    PrMatrix4 projection = prMatrix4Identity();
    projection.m[0][3] = 0.004f;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.projection = &projection;
    layer.bounds = PrRect{10, 10, 110, 54};
    prDrawPushLayer(g.recorder, &layer);
    rect(g.recorder, PrRect{10, 10, 110, 54}, PrDrawPaint{.color = color(0.3f, 0.6f, 0.1f, 1)});
    prDrawPop(g.recorder);
    PrDrawPlay play{.picture = g.finish()};
    Array<uint8_t> first = r.render(r.canvas, play, PrUVec2{128, 64});
    uint64_t uploaded = r.stats.uploadBytes;
    Array<uint8_t> again = r.render(r.canvas, play, PrUVec2{128, 64});
    CHECK(uploaded != 0);
    CHECK(r.stats.uploadBytes == 0);
    CHECK(prMemEquals(first.data(), again.data(), first.count()));
}

TEST_CASE("the canvas executor draws a play's keyed layers with their values") {
    Renderers r;
    Recording g;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.key = 5;
    prDrawPushLayer(g.recorder, &layer);
    shape(g.recorder, prDrawGeometryCornerRect(prCornerRectRound(PrRect{0, 0, 40, 30}, 6)),
        PrDrawPaint{.color = color(0.7f, 0.2f, 0.2f, 1)});
    prDrawPop(g.recorder);
    const PrDrawPicture* picture = g.finish();
    PrDrawValue moved{
        .key = 5,
        .flags = PrDrawValueFlag_Transform | PrDrawValueFlag_Opacity,
        .opacity = 0.5f,
        .transform = {.affine = prDAffine2Translate(50, 20)},
    };
    agree(r.compare(PrDrawPlay{.picture = picture, .values = &moved, .valueCount = 1}, PrUVec2{128, 64}, 16), 0.01, 0.01);
}

TEST_CASE("the selector creates the canvas executor on a canvas device, with a rasterizer") {
    Renderers r;
    PrDrawRenderer* renderer = nullptr;
    REQUIRE(prDrawRendererCreateForDevice(r.device, nullptr, &renderer) == PrStatus_Ok);
    CHECK(prDrawRendererName(renderer) == "canvas");
    Recording g;
    PrDrawFilterNode saturate{.kind = PrDrawFilterKind_ColorMatrix, .inputs = {PrDrawFilterInput_Source, 0}};
    saturate.matrix = prDrawColorMatrixSaturate(0.2f);
    const PrDrawFilter* filter = filterOf(saturate);
    PrDrawLayer layer = prDrawLayerDefault();
    layer.filter = filter;
    prDrawPushLayer(g.recorder, &layer);
    rect(g.recorder, PrRect{4, 4, 28, 28}, PrDrawPaint{.color = color(0.2f, 0.6f, 0.9f, 1)});
    prDrawPop(g.recorder);
    PrDrawPlay play{.picture = g.finish()};
    // The layer's filter rasterizes, as the CPU executor renders it.
    Array<uint8_t> drawn = r.render(renderer, play, PrUVec2{32, 32});
    CHECK(r.stats.uploadBytes != 0);
    Array<uint8_t> expected = r.render(r.cpu, play, PrUVec2{32, 32});
    CHECK(prMemEquals(drawn.data(), expected.data(), drawn.count()));
    prDrawFilterRelease(filter);
    prDrawRendererDestroy(renderer);
}

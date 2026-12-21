#include "pr/array.h"
#include "pr/compress.h"
#include "pr/compress_select.h"
#include "pr/draw_filter.h"
#include "pr/draw_writer_svg.h"
#include "pr/font.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "draw_writer/tests/draw_writer_test.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

extern "C" int prTestDrawWriterSvgCApi(void);

namespace pr_impl {

namespace {

using namespace draw_writer_test;
using namespace harness;
using namespace pr;

// Appends the bytes to the string of their output, by page.
void collect(void* PR_NULLABLE context, uint32_t output, PrByteView bytes) {
    Array<String>& outputs = *static_cast<Array<String>*>(context);
    if (output >= outputs.count())
        outputs.resize(output + 1);
    outputs[output].append(prStringFromBytes(bytes));
}

// Writes the pages as SVG, with a PNG encoder for images, and returns each page's document.
Array<String> writePages(const PrDrawWriterPage* pages, uint32_t count, PrStringView title = {}) {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.images = images;
    options.rasterizer = rasterizer();
    PrDrawWriter* writer = prDrawWriterSvgCreate(&options);
    Array<String> outputs;
    PrDrawWriterDocumentDesc desc{.write = collect, .context = &outputs, .title = title};
    prDrawWriterWrite(writer, &desc, pages, count);
    prDrawWriterDestroy(writer);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    return outputs;
}

// Writes the picture as a page of `extent` and returns its document.
String write(const Picture& picture, PrVec2 extent) {
    PrDrawWriterPage page = picture.page(extent);
    Array<String> outputs = writePages(&page, 1);
    REQUIRE(outputs.count() == 1);
    return outputs[0];
}

bool contains(PrStringView text, PrStringView part) {
    return prStringContains(text, part);
}

// The number of places that `part` starts in `text`.
uint32_t occurrences(PrStringView text, PrStringView part) {
    uint32_t found = 0;
    for (size_t at = prStringFind(text, part); at != text.size; ++found) {
        size_t next = at + 1;
        PrStringView rest = prStringSlice(text, next, text.size - next);
        size_t within = prStringFind(rest, part);
        at = within == rest.size ? text.size : next + within;
    }
    return found;
}

PrDrawBrush linearRedToBlue(PrVec2 end, PrDrawColorStop (&stops)[2]) {
    stops[0] = {.offset = 0, .color = PrColor{1, 0, 0, 1}};
    stops[1] = {.offset = 1, .color = PrColor{0, 0, 1, 1}};
    return prDrawBrushLinear(PrVec2{0, 0}, end, stops, 2);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the SVG writer's header compiles as C") {
    CHECK(prTestDrawWriterSvgCApi() == 0);
}

TEST_CASE("shapes and strokes are SVG paths with their paint") {
    Picture picture([](PrDrawRecorder* r) {
        rect(r, PrRect{10, 10, 30, 20}, PrColor{1, 0, 0, 1});
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 2;
        stroke.shape.join = PrPathJoin_Round;
        PrDrawTransform moved{.affine = prDAffine2Translate(5, 0)};
        prDrawPushTransform(r, moved);
        PrDrawGeometry line{.kind = PrDrawGeometryKind_Line};
        line.line.start = PrVec2{0, 0};
        line.line.end = PrVec2{10, 10};
        prDrawShape(r, line, PrDrawPaint{.color = PrColor{0, 0, 1, 0.5f}, .stroke = &stroke});
        prDrawPop(r);
    });
    CHECK(write(picture, PrVec2{40, 30}) == "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"30\" viewBox=\"0 0 40 30\">\n"
        "<path d=\"M10 10L30 10L30 20L10 20Z\" fill=\"#FF0000\"/>\n"
        "<g transform=\"translate(5 0)\">\n"
        "<path d=\"M0 0L10 10\" fill=\"none\" stroke=\"#0000FF\" stroke-opacity=\"0.5\" stroke-width=\"2\" "
        "stroke-linejoin=\"round\"/>\n"
        "</g>\n"
        "</svg>\n");
}

TEST_CASE("clips and plain layers are SVG's own") {
    Picture picture([](PrDrawRecorder* r) {
        PrDrawClip clip{.geometry = prDrawGeometryRect(PrRect{0, 0, 8, 8})};
        prDrawPushClip(r, clip);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.25f;
        layer.blendMode = PrDrawBlendMode_Multiply;
        prDrawPushLayer(r, &layer);
        rect(r, PrRect{0, 0, 16, 16}, PrColor{0, 1, 0, 1});
        prDrawPop(r);
        prDrawPop(r);
    });
    String svg = write(picture, PrVec2{16, 16});
    CHECK(contains(svg, "<clipPath id=\"c1\"><path d=\"M0 0L8 0L8 8L0 8Z\"/></clipPath>"));
    CHECK(contains(svg, "<g clip-path=\"url(#c1)\">\n<g opacity=\"0.25\" style=\"mix-blend-mode:multiply;\">\n"));
    CHECK(!contains(svg, "<image"));
}

TEST_CASE("gradients are SVG gradients in the draw's space") {
    PrDrawColorStop stops[2];
    PrDrawBrush brush = linearRedToBlue(PrVec2{20, 0}, stops);
    Picture picture([&](PrDrawRecorder* r) {
        PrDrawGeometry g = prDrawGeometryRect(PrRect{0, 0, 20, 10});
        prDrawShape(r, g, PrDrawPaint{.brush = &brush});
    });
    String svg = write(picture, PrVec2{20, 10});
    CHECK(contains(svg, "<linearGradient id=\"g1\" x1=\"0\" y1=\"0\" x2=\"20\" y2=\"0\" gradientUnits=\"userSpaceOnUse\">"
        "<stop offset=\"0\" stop-color=\"#FF0000\"/><stop offset=\"1\" stop-color=\"#0000FF\"/></linearGradient>"));
    CHECK(contains(svg, "fill=\"url(#g1)\""));
}

TEST_CASE("what SVG cannot draw is rasterized into an image where it lies") {
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush conic = prDrawBrushConic(PrVec2{8, 8}, 0, stops, 2);
    Picture picture([&](PrDrawRecorder* r) {
        PrDrawGeometry g = prDrawGeometryRect(PrRect{4, 4, 12, 12});
        prDrawShape(r, g, PrDrawPaint{.brush = &conic});
    });
    String svg = write(picture, PrVec2{16, 16});
    CHECK(contains(svg, "<image width=\""));
    CHECK(contains(svg, "href=\"data:image/png;base64,"));
    CHECK(!contains(svg, "<path"));
}

TEST_CASE("box shadows are blurred paths cut to their caster") {
    Picture picture([](PrDrawRecorder* r) {
        PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
        prDrawShadow(r, &shadow, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    String svg = write(picture, PrVec2{16, 16});
    CHECK(contains(svg, "<feGaussianBlur stdDeviation=\"2\"/>"));
    CHECK(contains(svg, "clip-rule=\"evenodd\""));
    CHECK(!contains(svg, "<image"));
}

TEST_CASE("masks and filters are SVG's own, and text under them stays text") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    uint16_t a = prFontCodePointGlyph(font, 'a');
    PrFontGlyph glyphs[1] = {{a, PrVec2{0, 0}}};
    PrFontGlyphRun run{.font = font, .size = 16, .glyphs = glyphs, .glyphCount = 1, .text = "a"};
    PrDrawColorStop stops[2];
    PrDrawMask mask{.brush = linearRedToBlue(PrVec2{20, 0}, stops), .mode = PrDrawMaskMode_Luminance, .invert = true};
    PrDrawFilterNode blur{.kind = PrDrawFilterKind_Blur, .inputs = {PrDrawFilterInput_Source, 0}};
    blur.blur.sigma = PrVec2{1, 2};
    PrDrawFilterNode shadow{.kind = PrDrawFilterKind_Shadow, .inputs = {0, 0}};
    shadow.shadow = PrDrawFilterShadow{.offset = {1, 1}, .sigma = {1, 1}, .color = PR_COLOR16(0, 0, 0, 0.5f)};
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &blur);
    prDrawFilterBuilderAdd(builder, &shadow);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    Picture picture([&](PrDrawRecorder* r) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.bounds = PrRect{0, 0, 20, 20};
        layer.mask = &mask;
        layer.filter = filter;
        prDrawPushLayer(r, &layer);
        prDrawGlyphs(r, &run, PrVec2{2, 15}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
        prDrawPop(r);
    });
    String svg = write(picture, PrVec2{20, 20});
    CHECK(contains(svg, "<feGaussianBlur in=\"SourceGraphic\" stdDeviation=\"1 2\" edgeMode=\"none\""));
    CHECK(contains(svg, "<feMerge") == false);
    CHECK(contains(svg, "<feComposite in=\"SourceGraphic\"") == false);
    CHECK(contains(svg, "operator=\"over\""));
    CHECK(contains(svg, " mask-type=\"alpha\">"));
    CHECK(contains(svg, "type=\"luminanceToAlpha\""));
    CHECK(contains(svg, "filter=\"url(#x"));
    CHECK(contains(svg, "mask=\"url(#m"));
    CHECK(contains(svg, "aria-label=\"a\""));
    CHECK(!contains(svg, "<image"));
    prDrawFilterRelease(filter);
    prFontRelease(font);
}

TEST_CASE("a glyph run's gradient paints in the run's space, through its glyphs as a clip") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    uint16_t a = prFontCodePointGlyph(font, 'a');
    PrFontGlyph glyphs[2] = {{a, PrVec2{0, 0}}, {a, PrVec2{10, 0}}};
    PrFontGlyphRun run{.font = font, .size = 16, .glyphs = glyphs, .glyphCount = 2};
    PrDrawColorStop stops[2];
    PrDrawBrush brush = linearRedToBlue(PrVec2{20, 0}, stops);
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{0, 15}, PrDrawPaint{.brush = &brush});
    });
    String svg = write(picture, PrVec2{20, 20});
    CHECK(contains(svg, "<clipPath id=\"c1\" transform=\"matrix(0.016 0 0 0.016 0 15)\"><use href=\"#f0\"/>"
        "<use href=\"#f0\" x=\"625\"/></clipPath>"));
    CHECK(contains(svg, "<rect "));
    CHECK(contains(svg, "fill=\"url(#g"));
    CHECK(contains(svg, "clip-path=\"url(#c1)\""));
    prFontRelease(font);
}

TEST_CASE("an image of a texture is defined once, and each draw uses it") {
    uint8_t texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    PrGpuDevice* device = prDrawRendererDevice(rasterizer());
    PrGpuFormat format = prGpuFormatFromPixelFormat(PrPixelFormat_Rgba8);
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {{texels, 8, {2, 2}}, format}};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, PrUVec2{2, 2}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureAdopt(device, &native, &desc, nullptr, nullptr, &texture) == PrStatus_Ok);
    PrTextureView view = prTextureViewWhole(device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(device, &view, 0);
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(handle, PrRect{0, 0, 2, 2}, 0),
        .destination = PrRect{0, 0, 10, 10},
        .sampling = PrDrawSampling_Nearest,
    };
    PrDrawNineSlice slices{.slices = {1, 1, 1, 1}, .widths = {3, 3, 3, 3}, .center = true};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawImage(r, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
        PrDrawImageDraw sliced = image;
        sliced.destination = PrRect{10, 0, 20, 10};
        sliced.slices = &slices;
        prDrawImage(r, &sliced, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    });
    String svg = write(picture, PrVec2{20, 10});
    CHECK(occurrences(svg, "<image") == 1);
    CHECK(occurrences(svg, "<use href=\"#i") == 5);
    CHECK(contains(svg, "image-rendering=\"pixelated\""));
    prTextureRelease(handle);
    prGpuTextureRelease(device, texture);
}

TEST_CASE("each page is a document of its own, with its own definitions") {
    PrDrawColorStop stops[2];
    PrDrawBrush brush = linearRedToBlue(PrVec2{10, 0}, stops);
    Picture first([&](PrDrawRecorder* r) {
        PrDrawGeometry g = prDrawGeometryRect(PrRect{0, 0, 10, 10});
        prDrawShape(r, g, PrDrawPaint{.brush = &brush});
    });
    Picture second([&](PrDrawRecorder* r) {
        PrDrawGeometry g = prDrawGeometryRect(PrRect{0, 0, 5, 5});
        prDrawShape(r, g, PrDrawPaint{.brush = &brush});
    });
    PrDrawWriterPage pages[2] = {first.page(PrVec2{10, 20}), second.page(PrVec2{30, 15})};
    Array<String> svgs = writePages(pages, 2, "Two & more");
    REQUIRE(svgs.count() == 2);
    CHECK(contains(svgs[0], "width=\"10\" height=\"20\" viewBox=\"0 0 10 20\""));
    CHECK(contains(svgs[1], "width=\"30\" height=\"15\" viewBox=\"0 0 30 15\""));
    for (const String& svg : svgs) {
        CHECK(prStringStartsWith(svg, "<?xml"));
        CHECK(contains(svg, "<title>Two &amp; more</title>"));
        CHECK(contains(svg, "<linearGradient id=\"g1\""));
        CHECK(contains(svg, "fill=\"url(#g1)\""));
    }
}

TEST_CASE("glyphs are outlines defined once, and the run's text labels them") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    uint16_t a = prFontCodePointGlyph(font, 'a');
    PrFontGlyph glyphs[3] = {{a, PrVec2{0, 0}}, {a, PrVec2{10, 0}}, {a, PrVec2{20, 0}}};
    uint32_t clusters[3] = {0, 1, 2};
    PrFontGlyphRun run{.font = font, .size = 16, .glyphs = glyphs, .glyphCount = 3, .text = "aaa", .clusters = clusters};
    Picture picture([&](PrDrawRecorder* r) {
        prDrawGlyphs(r, &run, PrVec2{0, 20}, PrDrawPaint{.color = PrColor{0, 0, 0, 1}});
    });
    String svg = write(picture, PrVec2{40, 30});
    CHECK(contains(svg, "<path id=\"f0\" d=\"M"));
    CHECK(occurrences(svg, "<path id=") <= 1);
    // The run's em scales thousandths of an em from its first glyph's origin, which places each glyph by its position.
    CHECK(contains(svg, "<g transform=\"matrix(0.016 0 0 0.016 0 20)\" fill=\"#000000\" aria-label=\"aaa\">"
        "<use href=\"#f0\"/><use href=\"#f0\" x=\"625\"/><use href=\"#f0\" x=\"1250\"/></g>"));
    prFontRelease(font);
}

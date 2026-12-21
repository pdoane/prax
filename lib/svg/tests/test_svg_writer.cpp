// lib/draw's SVG writer read back by lib/svg: a picture written as SVG and drawn again renders as the picture does.

#include "pr/array.h"
#include "pr/draw_filter.h"
#include "pr/draw_writer_svg.h"
#include "pr/font.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/string.h"

#include "svg/tests/svg_fixture.h"
#include "tools/harness/harness_draw.h"
#include "tools/harness/test_files.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr uint32_t kSide = 64;

void collect(void* PR_NULLABLE context, uint32_t output, PrByteView bytes) {
    CHECK(output == 0);
    static_cast<String*>(context)->append(prStringFromBytes(bytes));
}

String writeSvg(const PrDrawPicture* picture) {
    PrDrawRenderer* rasterizer = harnessCpuRenderer();
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.rasterizer = rasterizer;
    PrDrawWriter* writer = prDrawWriterSvgCreate(&options);
    String out;
    PrDrawWriterDocumentDesc desc{.write = collect, .context = &out};
    PrDrawWriterPage page{.play = PrDrawPlay{.picture = picture}, .extent = PrVec2{float(kSide), float(kSide)}};
    prDrawWriterWrite(writer, &desc, &page, 1);
    prDrawWriterDestroy(writer);
    prDrawRendererDestroy(rasterizer);
    return out;
}

// Renders the picture on the CPU over white.
Array<uint8_t> render(const PrDrawPicture* picture) {
    Array<uint8_t> bytes(kSide * kSide * 4);
    prMemFill(bytes.data(), 255, bytes.count());
    harnessRenderPicture(picture, PrPixels{bytes.data(), size_t(kSide) * 4, {kSide, kSide}});
    return bytes;
}

// Returns the largest difference of a channel between what `record` records and its SVG drawn again.
template <typename Record>
int roundTrip(Record record) {
    const PrDrawPicture* picture = recordPicture(record);
    String svg = writeSvg(picture);
    Drawing drawing(svg, PrVec2{float(kSide), float(kSide)});
    Array<uint8_t> direct = render(picture);
    Array<uint8_t> again = render(drawing.picture);
    prDrawPictureRelease(picture);
    int largest = 0;
    for (uint32_t i = 0; i < direct.count(); ++i) {
        int difference = int(direct[i]) - int(again[i]);
        largest = max(largest, difference < 0 ? -difference : difference);
    }
    if (largest > 2)
        MESSAGE(svg);
    return largest;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("shapes, strokes and transforms read back as they were drawn") {
    // An ellipse and a stroked line render from their equations, and their outlines in the SVG as paths, whose edges
    // differ by a few levels, and by a few more about the line's round caps, a pixel and a half across, whose paths
    // stray from their circles.
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 3;
    stroke.shape.join = PrPathJoin_Round;
    stroke.shape.startCap = stroke.shape.endCap = stroke.shape.dashCap = PrPathCap_Round;
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        prDrawShape(recorder, prDrawGeometryRect(PrRect{4, 4, 30, 20}), {.color = PrColor{1, 0, 0, 1}});
        prDrawPushTransform(recorder, PrDrawTransform{
            .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{40, 40}))),
        });
        prDrawShape(recorder, prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{12, 8}), {.color = PrColor{0, 0.5f, 1, 0.75f}});
        prDrawPop(recorder);
        prDrawPushTransform(recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(PrAffine2{1, 0.2f, -0.1f, 1, 6, 30})});
        prDrawShape(recorder, prDrawGeometryLine(PrVec2{0, 0}, PrVec2{40, 20}),
            {.color = PrColor{0, 0, 0, 1}, .stroke = &stroke});
        prDrawPop(recorder);
    }) <= 10);
}

TEST_CASE("clips, groups and gradients read back as they were drawn") {
    PrDrawColorStop stops[3] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 0.5f, .color = PrColor{0, 1, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush linear = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{64, 0}, stops, 3);
    PrPath* circle = prPathCreate();
    prPathAddEllipse(circle, PrVec2{32, 32}, PrVec2{28, 28}, 0);
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryPath(circle, PrPathFillRule_NonZero)});
        prDrawShape(recorder, prDrawGeometryRect(PrRect{0, 0, 64, 64}), {.brush = &linear});
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        prDrawPushLayer(recorder, &layer);
        prDrawShape(recorder, prDrawGeometryRect(PrRect{10, 10, 40, 40}), {.color = PrColor{0, 0, 0, 1}});
        prDrawShape(recorder, prDrawGeometryRect(PrRect{20, 20, 50, 50}), {.color = PrColor{1, 1, 1, 1}});
        prDrawPop(recorder);
        prDrawPop(recorder);
    }) <= 2);
    prPathDestroy(circle);
}

TEST_CASE("glyph outlines read back as the glyphs drew") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    PrFontGlyph glyphs[3] = {
        {prFontCodePointGlyph(font, 'S'), PrVec2{0, 0}},
        {prFontCodePointGlyph(font, 'v'), PrVec2{14, 0}},
        {prFontCodePointGlyph(font, 'g'), PrVec2{28, 0}},
    };
    PrFontGlyphRun run{.font = font, .size = 24, .glyphs = glyphs, .glyphCount = 3};
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        prDrawGlyphs(recorder, &run, PrVec2{6, 40}, {.color = PrColor{0, 0, 0, 1}});
    }) <= 2);
    prFontRelease(font);
}

TEST_CASE("a glyph run's gradient and stroke read back in the run's space") {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    PrFontGlyph glyphs[3] = {
        {prFontCodePointGlyph(font, 'M'), PrVec2{0, 0}},
        {prFontCodePointGlyph(font, 'W'), PrVec2{20, 0}},
        {prFontCodePointGlyph(font, 'M'), PrVec2{40, 0}},
    };
    PrFontGlyphRun run{.font = font, .size = 24, .glyphs = glyphs, .glyphCount = 3};
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 0, 0, 1}},
        {.offset = 1, .color = PrColor{0, 0, 1, 1}},
    };
    PrDrawBrush linear = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{60, 0}, stops, 2);
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 1.5f;
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        prDrawGlyphs(recorder, &run, PrVec2{2, 28}, {.brush = &linear});
    }) <= 2);
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        prDrawGlyphs(recorder, &run, PrVec2{2, 58}, {.color = PrColor{0, 0.5f, 0, 1}, .stroke = &stroke});
    }) <= 8);
    prFontRelease(font);
}

TEST_CASE("masks and filters read back as they were drawn") {
    PrDrawColorStop stops[2] = {
        {.offset = 0, .color = PrColor{1, 1, 1, 1}},
        {.offset = 1, .color = PrColor{0, 0, 0, 0.5f}},
    };
    const PrDrawMaskMode modes[2] = {PrDrawMaskMode_Alpha, PrDrawMaskMode_Luminance};
    for (PrDrawMaskMode mode : modes) {
        for (uint32_t inverted = 0; inverted < 2; ++inverted) {
            bool invert = inverted != 0;
            PrDrawMask mask{
                .brush = prDrawBrushLinear(PrVec2{8, 0}, PrVec2{56, 0}, stops, 2),
                .mode = mode,
                .invert = invert,
            };
            CHECK(roundTrip([&](PrDrawRecorder* recorder) {
                PrDrawLayer layer = prDrawLayerDefault();
                layer.bounds = PrRect{4, 4, 60, 60};
                layer.mask = &mask;
                prDrawPushLayer(recorder, &layer);
                prDrawShape(recorder, prDrawGeometryRect(PrRect{4, 4, 60, 60}), {.color = PrColor{0.2f, 0.4f, 0.8f, 1}});
                prDrawPop(recorder);
            }) <= 3);
        }
    }
    PrDrawFilterNode blur{.kind = PrDrawFilterKind_Blur, .inputs = {PrDrawFilterInput_Source, 0}};
    blur.blur.sigma = PrVec2{2, 1};
    PrDrawFilterNode shadow{.kind = PrDrawFilterKind_Shadow, .inputs = {0, 0}};
    shadow.shadow = PrDrawFilterShadow{.offset = {3, 2}, .sigma = {2, 2}, .spread = 1, .color = PR_COLOR16(0, 0, 0, 0.5f)};
    PrDrawFilterNode matrix{.kind = PrDrawFilterKind_ColorMatrix, .inputs = {1, 0}};
    matrix.matrix = prDrawColorMatrixSaturate(0.3f);
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &blur);
    prDrawFilterBuilderAdd(builder, &shadow);
    prDrawFilterBuilderAdd(builder, &matrix);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.filter = filter;
        prDrawPushTransform(recorder, PrDrawTransform{.affine = PrDAffine2{1.5, 0, 0, 1.5, 4, 4}});
        prDrawPushLayer(recorder, &layer);
        prDrawShape(recorder, prDrawGeometryRect(PrRect{6, 6, 26, 26}), {.color = PrColor{1, 0.5f, 0, 1}});
        prDrawPop(recorder);
        prDrawPop(recorder);
    }) <= 8);
    prDrawFilterRelease(filter);
}

TEST_CASE("box shadows read back as they were drawn") {
    CHECK(roundTrip([&](PrDrawRecorder* recorder) {
        PrDrawShadow drop{.shape = {.rect = PrRect{12, 12, 40, 36}}, .offset = PrVec2{3, 3}, .sigma = 3};
        prDrawShadow(recorder, &drop, {.color = PrColor{0, 0, 0, 0.6f}});
        PrDrawShadow inner{
            .kind = PrDrawShadowKind_Inner,
            .shape = {.rect = PrRect{30, 30, 58, 58}},
            .offset = PrVec2{2, 2},
            .sigma = 2,
        };
        prDrawShadow(recorder, &inner, {.color = PrColor{0, 0, 1, 0.8f}});
    }) <= 16);
}

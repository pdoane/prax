// Glyphs that paint themselves: color layers recorded as pictures, a decoder's pictures, and the planner playing them
// at their glyphs' positions, rendered by the CPU executor.

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/compress_select.h"
#include "pr/draw.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_backend.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/draw_plan.h"
#include "pr/draw_renderer.h"
#include "pr/format.h"
#include "pr/gpu_memory.h"
#include "pr/image_select.h"
#include "pr/image_texture_source.h"
#include "pr/mem.h"
#include "pr/string.h"
#include "pr/texture_cache.h"

#include "draw/src/draw_glyph_cache.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

constexpr PrColor kBlack{0, 0, 0, 1};

const PrFont* load(const char* name) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, name)), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

PrDrawPicture* recordLayers(PrDrawRecorder* recorder, const PrFont* font, uint16_t glyph) {
    prDrawRecorderBegin(recorder);
    if (!drawGlyphLayers(font, glyph, nullptr, kBlack, recorder))
        return nullptr;
    return prDrawRecorderFinish(recorder);
}

// Calls `visit` with each leaf of the items and the transform from its space to the items' space.
template <typename Visit>
void eachLeaf(PrDrawItems items, PrAffine2 toOuter, const Visit& visit) {
    for (PrDrawItem item : items) {
        if (prDrawItemKind(item) == PrDrawItemKind_Transform) {
            PrAffine2 inner = prAffine2FromDAffine2(prDrawItemTransform(item)->affine);
            eachLeaf(prDrawItemChildren(item), prAffine2Concat(inner, toOuter), visit);
        } else if (prDrawItemIsScope(item)) {
            eachLeaf(prDrawItemChildren(item), toOuter, visit);
        } else {
            visit(item, toOuter);
        }
    }
}

// A decoder of the images in bitmap strikes (prFontGlyphImage), as lib/draw's glyph_bitmap backend decodes them, which
// counts its decodes.
struct ImageDecoder : PrDrawGlyphDecoder {
    const PrImageCodecSet* codec;
    PrTextureCache* textures;
    uint32_t decodes;
};

bool decodeImage(PrDrawGlyphDecoder* decoder, const PrFont* font, uint16_t glyph, float pixelsPerEm,
        const PrFontPalette* PR_NULLABLE palette, PrColor foreground, PrDrawRecorder* recorder) {
    (void)palette;
    (void)foreground;
    ImageDecoder& d = *static_cast<ImageDecoder*>(decoder);
    ++d.decodes;
    PrFontGlyphImage image{};
    if (!prFontGlyphImage(font, glyph, pixelsPerEm, &image))
        return false;
    const PrTextureSource* source = nullptr;
    if (prImageTextureSourceOpenBytes(image.bytes, d.codec, nullptr, PrImageTextureColor_Srgb, &source) != PrStatus_Ok)
        return false;
    PrUVec2 extent = prTextureDescDisplayedExtent(prTextureSourceDesc(source));
    // A glyph is drawn at many sizes, so its texture has every mip level.
    const PrTexture* texture = nullptr;
    prTextureCacheRealize(d.textures, source, prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &texture);
    prTextureSourceRelease(source);
    if (texture == nullptr)
        return false;
    PrDrawImageDraw draw{
        .source = prDrawSourceTexture(texture, PrRect{0, 0, float(extent.x), float(extent.y)}, 0),
        .destination = image.bounds,
        .sampling = PrDrawSampling_Mipmap,
    };
    // A mirrored image reflects about the vertical line through the middle of its bounds.
    PrDrawTransform mirror{.affine = {-1, 0, 0, 1, double(image.bounds.left + image.bounds.right), 0}};
    if (image.mirrored)
        prDrawPushTransform(recorder, mirror);
    prDrawImage(recorder, &draw, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    if (image.mirrored)
        prDrawPop(recorder);
    prTextureRelease(texture);
    return true;
}

// Codecs, a texture cache that realizes as it is asked, and a CPU renderer on a memory device, with a decoder of images
// if it is asked for.
struct Renderer {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrTextureCache* textures = nullptr;
    ImageDecoder decoder{};
    PrDrawGlyphDecoderSet* decoders = nullptr;
    PrDrawRenderer* renderer = nullptr;

    explicit Renderer(bool decodes) {
        PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
        textures = prTextureCacheCreate(&desc);
        decoder.decodeFn = decodeImage;
        decoder.codec = images;
        decoder.textures = textures;
        // The set frees nothing of the decoder, which has no destroyFn.
        PrDrawGlyphDecoder* owned = &decoder;
        decoders = decodes ? prDrawGlyphDecoderSetCreate(&owned, 1) : nullptr;
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoders = decoders;
        PrDrawExecutor* executor = nullptr;
        REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, &options, &renderer) == PrStatus_Ok);
    }

    ~Renderer() {
        prDrawRendererDestroy(renderer);
        prDrawGlyphDecoderSetDestroy(decoders);
        prTextureCacheDestroy(textures);
        prGpuDeviceDestroy(device);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
    }

    // Renders the picture onto `size` by `size` transparent RGBA pixels.
    Array<uint8_t> render(const PrDrawPicture* picture, uint32_t size) {
        Array<uint8_t> bytes(size_t(size) * size * 4);
        for (uint8_t& byte : bytes)
            byte = 0;
        PrPixels pixels{bytes.data(), size_t(size) * 4, {size, size}};
        PrDrawPlay play{.picture = picture};
        REQUIRE(prDrawRendererRenderPixels(renderer, &play, pixels, PrPixelFormat_Rgba8) == PrStatus_Ok);
        return bytes;
    }

    // Returns the number of surfaces besides the target that the picture's plan draws into, those of `cause` alone if
    // it is given, and those of any other cause than the color atlas's pages otherwise.
    uint32_t surfaces(const PrDrawPicture* picture, uint32_t size, PrDrawSurfaceCause cause = PrDrawSurfaceCause_Count) {
        PrDrawFrame* frame = prDrawFrameCreate(renderer);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(device, nullptr, &commands));
        PrDrawTarget target{.extent = {size, size}, .format = PrPixelFormat_Rgba8, .commands = commands};
        PrDrawPlay play{.picture = picture};
        REQUIRE(prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok);
        const PrDrawPlan* plan = prDrawFramePlan(frame);
        uint32_t count = 0;
        for (uint32_t i = 1; i < plan->surfaceCount; ++i) {
            PrDrawSurfaceCause made = plan->surfaces[i].cause;
            count += (cause == PrDrawSurfaceCause_Count ? made != PrDrawSurfaceCause_Glyphs : made == cause) ? 1 : 0;
        }
        prGpuCommandsCancel(commands);
        prDrawFrameDestroy(frame);
        return count;
    }
};

// Records a run of one glyph of `size` at `at`.
const PrDrawPicture* recordGlyph(const PrFont* font, uint16_t id, float size, PrVec2 at, PrDrawPaint paint) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrFontGlyph glyph{id, at};
    PrFontGlyphRun run{.font = font, .size = size, .glyphs = &glyph, .glyphCount = 1};
    prDrawGlyphs(recorder, &run, PrVec2{0, 0}, paint);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    return picture;
}

String pixel(const Array<uint8_t>& bytes, uint32_t size, uint32_t x, uint32_t y) {
    const uint8_t* p = bytes.data() + (size_t(y) * size + x) * 4;
    return format("{} {} {} {}", p[0], p[1], p[2], p[3]);
}

uint8_t most(const Array<uint8_t>& bytes, uint32_t channel) {
    uint8_t m = 0;
    for (uint32_t i = channel; i < bytes.count(); i += 4)
        m = bytes[i] > m ? bytes[i] : m;
    return m;
}

void put16(Array<uint8_t>& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

void put32(Array<uint8_t>& out, uint32_t value) {
    put16(out, value >> 16);
    put16(out, value & 0xffff);
}

// Returns a big-endian TIFF of one strip of opaque RGB pixels, `size` on a side, all of one color.
Array<uint8_t> solidTiff(uint32_t size, uint8_t r, uint8_t g, uint8_t b) {
    Array<uint8_t> out({'M', 'M', 0, 42});
    uint32_t pixels = size * size * 3;
    put32(out, 8 + pixels);
    for (uint32_t i = 0; i < size * size; ++i) {
        out.push(r);
        out.push(g);
        out.push(b);
    }
    const uint32_t entries[][3] = {
        {256, 4, size}, {257, 4, size}, {259, 3, 1}, {262, 3, 2},
        {273, 4, 8}, {277, 3, 3}, {278, 4, size}, {279, 4, pixels},
    };
    put16(out, 8);
    for (const uint32_t* entry : entries) {
        put16(out, entry[0]);
        put16(out, entry[1]);
        put32(out, 1);
        if (entry[1] == 3) {
            put16(out, entry[2]);
            put16(out, 0);
        } else {
            put32(out, entry[2]);
        }
    }
    put32(out, 0);
    return out;
}

// Returns the font file with its sbix table replaced by one strike of `ppem` pixels per em. In that strike, glyph
// `glyph` is `image`, of the sbix graphic type `type`, with its bottom left corner at the origin.
Array<uint8_t> withSbixImage(Array<uint8_t> font, uint16_t glyph, uint16_t glyphCount, uint32_t type,
        const Array<uint8_t>& image, uint16_t ppem) {
    Array<uint8_t> sbix;
    put16(sbix, 1);
    put16(sbix, 1);
    put32(sbix, 1);
    put32(sbix, 12);
    uint32_t data = 4 + (uint32_t(glyphCount) + 1) * 4;
    put16(sbix, ppem);
    put16(sbix, 72);
    for (uint32_t g = 0; g <= glyphCount; ++g)
        put32(sbix, g <= glyph ? data : data + 8 + image.count());
    put16(sbix, 0);
    put16(sbix, 0);
    put32(sbix, type);
    sbix.append(image.span());
    while (font.count() % 4 != 0)
        font.push(0);
    uint32_t offset = font.count();
    font.append(sbix.span());
    uint32_t tables = uint32_t(font[4]) << 8 | font[5];
    for (uint32_t i = 0; i < tables; ++i) {
        uint8_t* record = font.data() + 12 + i * 16;
        if (PrStringView{reinterpret_cast<const char*>(record), 4} != "sbix")
            continue;
        for (uint32_t k = 0; k < 4; ++k) {
            record[8 + k] = uint8_t(offset >> (24 - 8 * k));
            record[12 + k] = uint8_t(sbix.count() >> (24 - 8 * k));
        }
    }
    return font;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a sweep turns counterclockwise from +x over the whole turn") {
    // The test font's sweep from 0 to 360 degrees, padded outside its stops at a quarter and three quarters of the
    // turn: linen, blue, red, dark slate gray.
    const PrFont* font = load("ColrTestGlyphs.ttf");
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    PrDrawPicture* drawn = recordLayers(recorder, font, 12);
    REQUIRE(drawn != nullptr);
    const PrDrawBrush* brush = nullptr;
    eachLeaf(prDrawPictureItems(drawn), prAffine2Identity(), [&](PrDrawItem item, PrAffine2) {
        brush = brush != nullptr ? brush : prDrawItemBrush(item);
    });
    REQUIRE(brush != nullptr);
    CHECK(brush->kind == PrDrawBrushKind_Conic);
    CHECK(brush->conic.angle == 0.0f);
    // The brush is mirrored about its center, so that its clockwise turn becomes counterclockwise.
    CHECK(brush->transform.d == -1.0f);
    const float offsets[] = {0, 0.25f, 5.0f / 12, 7.0f / 12, 0.75f, 1};
    REQUIRE(brush->stopCount == 6);
    for (uint32_t i = 0; i < 6; ++i)
        CHECK(brush->stops[i].offset == doctest::Approx(offsets[i]).epsilon(1e-3));
    CHECK(prColorFromColor16(brush->stops[2].color).b == 1.0f);
    CHECK(prColorFromColor16(brush->stops[3].color).r == 1.0f);
    prDrawPictureRelease(drawn);
    // A glyph with no color layers has none.
    CHECK(recordLayers(recorder, font, 0) == nullptr);
    prDrawRecorderDestroy(recorder);
    prFontRelease(font);
}

TEST_CASE("a color glyph's fill under a transform covers the em box, mapped through the transform") {
    const PrFont* font = load("ColrTestGlyphs.ttf");
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    uint32_t checked = 0;
    for (uint32_t g = 200; g < 230; ++g) {
        PrDrawPicture* drawn = recordLayers(recorder, font, uint16_t(g));
        if (drawn == nullptr)
            continue;
        eachLeaf(prDrawPictureItems(drawn), prAffine2Identity(), [&](PrDrawItem item, PrAffine2 toEms) {
            if (prDrawItemKind(item) != PrDrawItemKind_Shape || prAffine2IsIdentity(toEms))
                return;
            PrDrawGeometry geometry = prDrawItemGeometry(item);
            if (geometry.kind != PrDrawGeometryKind_Rect)
                return;
            PrRect ems = prAffine2MapRect(toEms, geometry.rect);
            CHECK(ems.left <= -15.99f);
            CHECK(ems.top <= -15.99f);
            CHECK(ems.right >= 15.99f);
            CHECK(ems.bottom >= 15.99f);
            ++checked;
        });
        prDrawPictureRelease(drawn);
    }
    CHECK(checked > 0);
    prDrawRecorderDestroy(recorder);
    prFontRelease(font);
}

TEST_CASE("a glyph without a picture fills its outline") {
    const PrFont* font = load("NotoSans[wdth,wght].ttf");
    uint16_t h = prFontCodePointGlyph(font, 'H');
    PrRect bounds = prFontGlyphBounds(font, h);
    const PrDrawPicture* picture = recordGlyph(font, h, 100, PrVec2{10, 90}, PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
    Renderer r(true);
    Array<uint8_t> pixels = r.render(picture, 100);
    // A pixel inside the left stem, and a pixel in the counter between the stems above the bar.
    uint32_t stem = uint32_t(10 + bounds.left * 100 + 4);
    CHECK(pixel(pixels, 100, stem, 40) == "0 0 255 255");
    CHECK(pixel(pixels, 100, uint32_t(10 + (bounds.left + bounds.right) * 50), 40) == "0 0 0 0");
    CHECK(r.decoder.decodes == 0);
    prDrawPictureRelease(picture);
    prFontRelease(font);
}

TEST_CASE("a color glyph paints its own colors, times the paint's alpha, from a page of the color atlas") {
    // The test font's sweep: linen from 0 to 90 degrees, counterclockwise, and dark slate gray from 270 to 360, around
    // (0.5, -0.6) ems.
    const PrFont* font = load("ColrTestGlyphs.ttf");
    Renderer r(false);
    const PrDrawPicture* opaque = recordGlyph(font, 12, 100, PrVec2{0, 100}, PrDrawPaint{.color = kBlack});
    Array<uint8_t> pixels = r.render(opaque, 100);
    CHECK(pixel(pixels, 100, 70, 20) == "250 240 230 255");
    CHECK(pixel(pixels, 100, 70, 60) == "47 79 79 255");
    // The glyph's layers draw once into a page, which the plan reads.
    CHECK(r.surfaces(opaque, 100) == 0);
    CHECK(r.surfaces(opaque, 100, PrDrawSurfaceCause_Glyphs) == 1);
    const PrDrawPicture* faded = recordGlyph(font, 12, 100, PrVec2{0, 100}, PrDrawPaint{.color = PrColor{0, 0, 0, 0.5f}});
    pixels = r.render(faded, 100);
    CHECK(pixel(pixels, 100, 70, 60) == "24 40 40 128");
    // The page's texels composite at half their alpha, with no surface of their own.
    CHECK(r.surfaces(faded, 100) == 0);
    // A blend mode composites the glyph as one, over what lies beneath.
    const PrDrawPicture* blended = recordGlyph(font, 12, 100, PrVec2{0, 100},
        PrDrawPaint{.color = kBlack, .blendMode = PrDrawBlendMode_Multiply});
    CHECK(r.surfaces(blended, 100) == 0);
    pixels = r.render(blended, 100);
    CHECK(pixel(pixels, 100, 70, 60) == "47 79 79 255");
    prDrawPictureRelease(blended);
    prDrawPictureRelease(faded);
    prDrawPictureRelease(opaque);
    prFontRelease(font);
}

TEST_CASE("glyphs that paint themselves draw from pages that a frame draws once and keeps") {
    const PrFont* colr = load("ColrTestGlyphs.ttf");
    const PrFont* sbix = load("TwemojiSmileySbix.ttf");
    // Runs of color layers and of an image at quarter pixels, some at the same phase as others, and a glyph too large
    // for a page, which plays its picture.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrFontGlyph layered[6];
    for (uint32_t i = 0; i < 6; ++i)
        layered[i] = PrFontGlyph{uint16_t(10 + i % 3), {4.25f * float(i) + 20 * float(i), 30.5f}};
    PrFontGlyphRun colrRun{.font = colr, .size = 18, .glyphs = layered, .glyphCount = 6};
    prDrawGlyphs(recorder, &colrRun, PrVec2{0, 0}, PrDrawPaint{.color = kBlack});
    PrFontGlyph smiley[2] = {{2, {10.1f, 70}}, {2, {60.6f, 70}}};
    PrFontGlyphRun sbixRun{.font = sbix, .size = 32, .glyphs = smiley, .glyphCount = 2};
    prDrawGlyphs(recorder, &sbixRun, PrVec2{0, 0}, PrDrawPaint{.color = PrColor{0, 0, 0, 0.75f}});
    PrFontGlyph large{12, {0, 300}};
    PrFontGlyphRun largeRun{.font = colr, .size = 600, .glyphs = &large, .glyphCount = 1};
    prDrawGlyphs(recorder, &largeRun, PrVec2{0, 0}, PrDrawPaint{.color = kBlack});
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    Renderer r(true);
    const PrUVec2 extent{160, 160};
    // The first prepare draws the pages, and the next reads them without drawing.
    PrDrawFrame* frame = prDrawFrameCreate(r.renderer);
    auto prepare = [&] {
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(r.device, nullptr, &commands));
        PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
        PrDrawPlay play{.picture = picture};
        REQUIRE(prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok);
        prGpuCommandsSubmit(commands);
        return prDrawFrameStats(frame).plan;
    };
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Replan);
    PrDrawPlanCounts first = prepare();
    CHECK(first.keptSurfacesDrawn >= 1);
    CHECK(first.surfaceCauses[PrDrawSurfaceCause_Glyphs].count == first.keptSurfacesDrawn);
    PrDrawPlanCounts second = prepare();
    CHECK(second.keptSurfacesDrawn == 0);
    CHECK(second.keptSurfaces >= 1);
    prDrawRendererSetReference(r.renderer, 0);
    prDrawFrameDestroy(frame);
    // The atlas draws what each glyph's picture draws where the glyph lands.
    Array<uint8_t> atlas = r.render(picture, extent.x);
    prDrawRendererSetReference(r.renderer, PrDrawPlanReferenceFlag_Paths);
    Array<uint8_t> pictures = r.render(picture, extent.x);
    uint32_t worst = 0;
    uint32_t inked = 0;
    for (uint32_t i = 0; i < atlas.count(); ++i) {
        uint32_t difference = atlas[i] > pictures[i] ? atlas[i] - pictures[i] : pictures[i] - atlas[i];
        worst = difference > worst ? difference : worst;
        inked += atlas[i] != 0 ? 1 : 0;
    }
    CHECK(inked > 1000);
    CHECK(worst <= 2);
    prDrawPictureRelease(picture);
    prFontRelease(sbix);
    prFontRelease(colr);
}

TEST_CASE("a bitmap glyph draws its strike's image, and nothing without a decoder") {
    struct Case {
        const char* font;
        uint32_t codePoint;
    } cases[] = {{"TwemojiSmileySbix.ttf", 0}, {"NotoColorEmoji.subset.multiple_size_tables.ttf", '9'}};
    for (const Case& c : cases) {
        CAPTURE(c.font);
        const PrFont* font = load(c.font);
        uint16_t id = c.codePoint != 0 ? prFontCodePointGlyph(font, c.codePoint) : 2;
        PrFontGlyphImage image{};
        REQUIRE(prFontGlyphImage(font, id, 64, &image));
        // The glyph at 64 pixels per em, with its image's center at the target's center.
        PrVec2 at{40 - (image.bounds.left + image.bounds.right) * 32, 40 - (image.bounds.top + image.bounds.bottom) * 32};
        const PrDrawPicture* picture = recordGlyph(font, id, 64, at, PrDrawPaint{.color = kBlack});
        // The glyph is opaque somewhere, and is drawn in its own colors instead of the black paint.
        Renderer decoding(true);
        Array<uint8_t> drawn = decoding.render(picture, 80);
        CHECK(most(drawn, 3) == 255);
        CHECK(most(drawn, 0) > 200);
        Renderer plain(false);
        Array<uint8_t> none = plain.render(picture, 80);
        CHECK(most(none, 3) == 0);
        prDrawPictureRelease(picture);
        prFontRelease(font);
    }
}

TEST_CASE("a glyph's picture is decoded once for the plans that draw it alike") {
    const PrFont* font = load("TwemojiSmileySbix.ttf");
    PrFontGlyphImage image{};
    REQUIRE(prFontGlyphImage(font, 2, 64, &image));
    // Two glyphs of a run, and sizes whose strike is the same.
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    PrFontGlyph glyphs[] = {{2, {0, 60}}, {2, {60, 60}}};
    PrFontGlyphRun run{.font = font, .size = 60, .glyphs = glyphs, .glyphCount = 2};
    prDrawGlyphs(recorder, &run, PrVec2{0, 0}, PrDrawPaint{.color = kBlack});
    run.size = 61;
    prDrawGlyphs(recorder, &run, PrVec2{0, 70}, PrDrawPaint{.color = kBlack});
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    Renderer r(true);
    Array<uint8_t> first = r.render(picture, 128);
    CHECK(r.decoder.decodes == 1);
    Array<uint8_t> second = r.render(picture, 128);
    CHECK(r.decoder.decodes == 1);
    CHECK(prMemEquals(first.data(), second.data(), first.count()));
    prDrawPictureRelease(picture);
    prFontRelease(font);
}

TEST_CASE("a color glyph's picture is kept by the text color only if its layers take it") {
    const PrFont* font = load("ColrTestGlyphs.ttf");
    DrawGlyphCache* cache = drawGlyphCacheCreate(nullptr);
    drawGlyphCacheBegin(cache);
    DrawGlyphPalette palette = drawGlyphPaletteOf(nullptr);
    uint32_t taking = 0;
    uint32_t other = 0;
    for (uint16_t g = 0; g < prFontGlyphCount(font); ++g) {
        if (!prFontGlyphHasColor(font, g))
            continue;
        const PrDrawPicture* red = drawGlyphCachePicture(cache, font, g, 20, palette, PrColor{1, 0, 0, 1});
        const PrDrawPicture* blue = drawGlyphCachePicture(cache, font, g, 20, palette, PrColor{0, 0, 1, 1});
        if (red == nullptr)
            continue;
        CAPTURE(g);
        bool takes = prFontGlyphUsesForeground(font, g);
        CHECK((red == blue) == !takes);
        CHECK(drawGlyphCachePicture(cache, font, g, 20, palette, PrColor{1, 0, 0, 1}) == red);
        ++(takes ? taking : other);
    }
    CHECK(taking > 0);
    CHECK(other > 0);
    drawGlyphCacheDestroy(cache);
    prFontRelease(font);
}

TEST_CASE("a TIFF image in an sbix strike draws at its glyph's position") {
    Array<uint8_t> file = readFile(format("{}/TwemojiSmileySbix.ttf", PR_FONTS_DIR));
    const PrFont* original = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(file)), 0, nullptr, &original) == PrStatus_Ok);
    uint16_t glyphs = uint16_t(prFontGlyphCount(original));
    prFontRelease(original);
    Array<uint8_t> bytes = withSbixImage(file, 2, glyphs, 0x74696666, solidTiff(32, 0, 0, 255), 32);
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(bytes)), 0, nullptr, &font) == PrStatus_Ok);
    // The image's 32 pixels at 32 pixels per em fill an em above the baseline: 40 to 72 across, 8 to 40 down.
    const PrDrawPicture* picture = recordGlyph(font, 2, 32, PrVec2{40, 40}, PrDrawPaint{.color = kBlack});
    Renderer r(true);
    Array<uint8_t> pixels = r.render(picture, 80);
    CHECK(pixel(pixels, 80, 56, 24) == "0 0 255 255");
    CHECK(pixel(pixels, 80, 20, 60) == "0 0 0 0");
    prDrawPictureRelease(picture);
    prFontRelease(font);
}

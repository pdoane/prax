// Tests the glyph decoder of bitmap strikes, drawn by lib/draw's CPU renderer.

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/compress_select.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_picture.h"
#include "pr/file.h"
#include "pr/image_select.h"
#include "pr/image_texture_source.h"
#include "pr/string.h"
#include "pr/vec.h"

#include "tools/harness/harness_draw.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

using namespace pr;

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

const PrFont* load(const char* name) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(format("{}/{}", PR_FONTS_DIR, name)), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// Renders what `record` records onto `size` by `size` transparent RGBA pixels with a CPU renderer whose decoder of
// bitmap glyphs, if the codec is given, reads glyphs' images with it.
template <typename Record>
Array<uint8_t> render(uint32_t size, PrImageCodecSet* PR_NULLABLE imageCodec, Record record) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    record(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    PrDrawGlyphDecoderSet* decoders = nullptr;
    if (imageCodec != nullptr) {
        PrDrawGlyphDecoder* decoder = prDrawGlyphBitmapCreate(imageCodec, harnessMemoryTextures());
        decoders = prDrawGlyphDecoderSetCreate(&decoder, 1);
    }
    PrDrawRenderer* renderer = harnessCpuRenderer(decoders);
    Array<uint8_t> bytes(size_t(size) * size * 4);
    PrDrawPlay play{.picture = picture};
    REQUIRE(prDrawRendererRenderPixels(renderer, &play, PrPixels{bytes.data(), size_t(size) * 4, {size, size}},
        PrPixelFormat_Rgba8) == PrStatus_Ok);
    prDrawRendererDestroy(renderer);
    prDrawGlyphDecoderSetDestroy(decoders);
    prDrawPictureRelease(picture);
    return bytes;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a TIFF image in an sbix strike draws through the image codec") {
    Array<uint8_t> file = readFile(format("{}/TwemojiSmileySbix.ttf", PR_FONTS_DIR));
    const PrFont* original = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(file)), 0, nullptr, &original) == PrStatus_Ok);
    uint16_t glyphs = uint16_t(prFontGlyphCount(original));
    prFontRelease(original);
    Array<uint8_t> bytes = withSbixImage(file, 2, glyphs, 0x74696666, solidTiff(32, 0, 0, 255), 32);
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(bytes)), 0, nullptr, &font) == PrStatus_Ok);

    PrCompressCodecSet* compressCodec = prCompressCodecSetCreateDefault();
    PrImageCodecSet* imageCodec = prImageCodecSetCreateDefault(compressCodec);
    // The image's 32 pixels at 32 pixels per em fill an em above the baseline: 40 to 72 across, 8 to 40 down.
    PrFontGlyph glyph{2, PrVec2{40, 40}};
    PrFontGlyphRun run{};
    run.font = font;
    run.size = 32;
    run.glyphs = &glyph;
    run.glyphCount = 1;
    Array<uint8_t> pixels = render(80, imageCodec, [&](PrDrawRecorder* recorder) {
        prDrawGlyphs(recorder, &run, PrVec2{}, {.color = PrColor{0, 0, 0, 1}});
    });
    const uint8_t* inside = pixels.data() + (size_t(24) * 80 + 56) * 4;
    CHECK(inside[2] == 255);
    CHECK(inside[3] == 255);
    const uint8_t* outside = pixels.data() + (size_t(60) * 80 + 20) * 4;
    CHECK(outside[3] == 0);
    prImageCodecSetDestroy(imageCodec);
    prCompressCodecSetDestroy(compressCodec);
    prFontRelease(font);
}

TEST_CASE("a bitmap glyph draws its strike's image, and nothing without a codec") {
    PrCompressCodecSet* compressCodec = prCompressCodecSetCreateDefault();
    PrImageCodecSet* imageCodec = prImageCodecSetCreateDefault(compressCodec);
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
        PrFontGlyph glyph{
            id, {
                40 - (image.bounds.left + image.bounds.right) * 32,
                40 - (image.bounds.top + image.bounds.bottom) * 32,
            },
        };
        PrFontGlyphRun run{};
        run.font = font;
        run.size = 64;
        run.glyphs = &glyph;
        run.glyphCount = 1;
        auto glyphs = [&](PrDrawRecorder* recorder) {
            prDrawGlyphs(recorder, &run, PrVec2{}, {.color = PrColor{0, 0, 0, 1}});
        };
        // The glyph is opaque somewhere, and is drawn in its own colors instead of the black tint.
        auto most = [](const Array<uint8_t>& bytes, uint32_t channel) {
            uint8_t m = 0;
            for (uint32_t i = channel; i < bytes.count(); i += 4)
                m = bytes[i] > m ? bytes[i] : m;
            return m;
        };
        Array<uint8_t> drawn = render(80, imageCodec, glyphs);
        CHECK(most(drawn, 3) == 255);
        CHECK(most(drawn, 0) > 200);
        Array<uint8_t> none = render(80, nullptr, glyphs);
        CHECK(most(none, 3) == 0);
        prFontRelease(font);
    }
    prImageCodecSetDestroy(imageCodec);
    prCompressCodecSetDestroy(compressCodec);
}

TEST_CASE("a bitmap glyph that mirrors another glyph's image draws it reflected") {
    // Apple Color Emoji mirrors the images of some glyphs for others. It is the system's, and a machine may lack it.
    BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), "/System/Library/Fonts/Apple Color Emoji.ttc"));
    if (file.get() == nullptr) {
        MESSAGE("skipped: this machine has no Apple Color Emoji");
        return;
    }
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(file, 0, nullptr, &font) == PrStatus_Ok);
    PrFontGlyphImage image{};
    uint16_t glyph = 0;
    while (glyph < prFontGlyphCount(font) && !(prFontGlyphImage(font, glyph, 64, &image) && image.mirrored))
        ++glyph;
    REQUIRE(glyph < prFontGlyphCount(font));
    PrCompressCodecSet* compressCodec = prCompressCodecSetCreateDefault();
    PrImageCodecSet* imageCodec = prImageCodecSetCreateDefault(compressCodec);
    const PrTextureSource* decoded = nullptr;
    REQUIRE(prImageTextureSourceOpenBytes(image.bytes, imageCodec, nullptr, PrImageTextureColor_Srgb, &decoded) ==
        PrStatus_Ok);
    // The glyph at its strike's size, a pixel of the image to a pixel of the target, with the image at the origin.
    const uint32_t width = image.extent.x;
    const uint32_t height = image.extent.y;
    PrDrawGlyphDecoder* decoder = prDrawGlyphBitmapCreate(imageCodec, harnessMemoryTextures());
    const uint32_t size = width > height ? width : height;
    const Array<uint8_t> drawn = render(size, nullptr, [&](PrDrawRecorder* recorder) {
        double scale = double(image.pixelsPerEm);
        PrDrawTransform placed{
            .affine = PrDAffine2{
                scale, 0, 0, scale, -double(image.bounds.left) * scale,
                -double(image.bounds.top) * scale,
            },
        };
        prDrawPushTransform(recorder, placed);
        REQUIRE(prDrawGlyphDecoderDecode(decoder, font, glyph, 64, nullptr, PrColor{0, 0, 0, 1}, recorder));
        prDrawPop(recorder);
    });
    prDrawGlyphDecoderDestroy(decoder);
    const PrRect whole{0, 0, float(width), float(height)};
    const Array<uint8_t> unmirrored = render(size, nullptr, [&](PrDrawRecorder* recorder) {
        PrDrawBrush brush = prDrawBrushImage(harnessMemoryTexture(decoded, whole, PrTextureCacheFlag_Levels), whole,
            PrDrawSampling_Mipmap);
        prDrawShape(recorder, prDrawGeometryRect(whole), {.brush = &brush});
    });
    // Each pixel is that of the image across the vertical line through its middle.
    uint32_t differing = 0;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t* a = drawn.data() + (size_t(y) * size + x) * 4;
            const uint8_t* b = unmirrored.data() + (size_t(y) * size + (width - 1 - x)) * 4;
            for (uint32_t k = 0; k < 4; ++k)
                differing += (a[k] > b[k] ? a[k] - b[k] : b[k] - a[k]) > 2 ? 1 : 0;
        }
    }
    CHECK(differing == 0);
    prTextureSourceRelease(decoded);
    prImageCodecSetDestroy(imageCodec);
    prCompressCodecSetDestroy(compressCodec);
    prFontRelease(font);
}

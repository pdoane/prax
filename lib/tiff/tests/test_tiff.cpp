#include "pr/array.h"
#include "pr/deflate.h"
#include "pr/mem.h"
#include "pr/tiff.h"

#include "tools/harness/test.h"

extern "C" int prTestTiffCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Appends a little-endian 16- or 32-bit value.
void put16(Array<uint8_t>& out, uint32_t value) {
    out.push(uint8_t(value));
    out.push(uint8_t(value >> 8));
}

void put32(Array<uint8_t>& out, uint32_t value) {
    put16(out, value & 0xffff);
    put16(out, value >> 16);
}

// Appends a directory entry of one SHORT or LONG value.
void entry(Array<uint8_t>& out, uint32_t tag, uint32_t type, uint32_t value) {
    put16(out, tag);
    put16(out, type);
    put32(out, 1);
    put32(out, value);
}

// A little-endian TIFF of `width` by `height` RGB pixels, uncompressed in one strip, whose bytes count up from one.
Array<uint8_t> rgbFile(uint32_t width, uint32_t height) {
    Array<uint8_t> out;
    out.push('I');
    out.push('I');
    put16(out, 42);
    put32(out, 8);
    constexpr uint32_t kEntries = 8;
    const uint32_t pixels = 8 + 2 + kEntries * 12 + 4;
    put16(out, kEntries);
    entry(out, 256, 4, width);              // ImageWidth
    entry(out, 257, 4, height);             // ImageLength
    entry(out, 259, 3, 1);                  // Compression: none
    entry(out, 262, 3, 2);                  // PhotometricInterpretation: RGB
    entry(out, 273, 4, pixels);             // StripOffsets
    entry(out, 277, 3, 3);                  // SamplesPerPixel
    entry(out, 278, 4, height);             // RowsPerStrip
    entry(out, 279, 4, width * height * 3); // StripByteCounts
    put32(out, 0);
    for (uint32_t i = 0; i < width * height * 3; ++i)
        out.push(uint8_t(i + 1));
    return out;
}

// A field of a directory: its tag and its SHORT values.
struct Field {
    uint32_t tag;
    uint32_t count;
    uint32_t values[3];
};

// A little-endian TIFF of one directory with `fields`, whose strips are `strips`, stored after the directory. The
// directory's StripOffsets and StripByteCounts are LONGs that the builder adds.
Array<uint8_t> tiffFile(const Array<Field>& fields, const Array<Array<uint8_t>>& strips) {
    uint32_t entries = uint32_t(fields.count()) + 2;
    uint32_t data = 8 + 2 + entries * 12 + 4;
    // The values that do not fit in an entry, then the strips' offsets and counts, then the strips.
    Array<uint8_t> extra;
    Array<uint32_t> extraAt;
    for (const Field& field : fields) {
        extraAt.push(data + uint32_t(extra.count()));
        for (uint32_t i = 0; i < field.count && field.count > 2; ++i)
            put16(extra, field.values[i]);
    }
    uint32_t offsetsAt = data + uint32_t(extra.count());
    uint32_t countsAt = offsetsAt + uint32_t(strips.count()) * 4;
    uint32_t stripAt = countsAt + uint32_t(strips.count()) * 4;
    for (const Array<uint8_t>& strip : strips) {
        put32(extra, stripAt);
        stripAt += uint32_t(strip.count());
    }
    for (const Array<uint8_t>& strip : strips)
        put32(extra, uint32_t(strip.count()));
    for (const Array<uint8_t>& strip : strips) {
        for (uint8_t byte : strip)
            extra.push(byte);
    }
    Array<uint8_t> out;
    out.push('I');
    out.push('I');
    put16(out, 42);
    put32(out, 8);
    put16(out, entries);
    bool stripsWritten = false;
    auto stripEntries = [&]() {
        bool one = strips.count() == 1;
        put16(out, 273);
        put16(out, 4);
        put32(out, uint32_t(strips.count()));
        put32(out, one ? offsetsAt + uint32_t(strips.count()) * 8 : offsetsAt);
        stripsWritten = true;
    };
    for (uint32_t i = 0; i < fields.count(); ++i) {
        const Field& field = fields[i];
        if (field.tag > 273 && !stripsWritten)
            stripEntries();
        put16(out, field.tag);
        put16(out, 3);
        put32(out, field.count);
        if (field.count > 2) {
            put32(out, extraAt[i]);
        } else {
            put16(out, field.values[0]);
            put16(out, field.count == 2 ? field.values[1] : 0);
        }
        if (field.tag == 278) {
            put16(out, 279);
            put16(out, 4);
            put32(out, uint32_t(strips.count()));
            put32(out, strips.count() == 1 ? uint32_t(strips[0].count()) : countsAt);
        }
    }
    put32(out, 0);
    for (uint8_t byte : extra)
        out.push(byte);
    return out;
}

// Encodes `bytes` as TIFF's LZW: a clear code, the codes of the longest strings that the table holds, and the end code,
// with the width growing one code early as TIFF writes it.
Array<uint8_t> lzwEncode(const Array<uint8_t>& bytes) {
    // The strings that the table adds, from code 258: the code of each string's prefix, and its last byte.
    Array<uint32_t> prefixes;
    Array<uint8_t> suffixes;
    Array<uint8_t> out;
    uint32_t buffer = 0;
    uint32_t count = 0;
    uint32_t width = 9;
    auto emit = [&](uint32_t code) {
        buffer = (buffer << width) | code;
        count += width;
        while (count >= 8) {
            out.push(uint8_t(buffer >> (count - 8)));
            count -= 8;
        }
    };
    emit(256);
    uint32_t current = bytes[0];
    for (uint32_t i = 1; i < bytes.count(); ++i) {
        uint32_t found = 0;
        for (uint32_t k = 0; k < prefixes.count() && found == 0; ++k) {
            if (prefixes[k] == current && suffixes[k] == bytes[i])
                found = 258 + k;
        }
        if (found != 0) {
            current = found;
            continue;
        }
        emit(current);
        prefixes.push(current);
        suffixes.push(bytes[i]);
        if (258 + prefixes.count() == (1u << width) - 1)
            ++width;
        current = bytes[i];
    }
    emit(current);
    emit(257);
    if (count != 0)
        out.push(uint8_t(buffer << (8 - count)));
    return out;
}

// Decodes a file into `out`, which has room for its pixels, and returns its info.
PrTiffInfo decode(const Array<uint8_t>& file, uint8_t* out, size_t stride) {
    PrTiffDecoder* decoder = nullptr;
    REQUIRE(prTiffDecoderCreate(file, nullptr, file.count(), &decoder) == PrStatus_Ok);
    PrTiffInfo info = *prTiffDecoderInfo(decoder);
    CHECK(prTiffDecoderRead(decoder, PrPixels{.data = out, .stride = stride, .extent = info.extent}) == PrStatus_Ok);
    prTiffDecoderDestroy(decoder);
    return info;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an LZW strip with horizontal differencing decodes to its samples") {
    // Rows of a gradient, which differencing turns into runs, so the encoder's strings grow long and the code's width
    // passes 9 and 10 bits.
    constexpr uint32_t kWidth = 64;
    constexpr uint32_t kHeight = 40;
    Array<uint8_t> samples;
    Array<uint8_t> differenced;
    for (uint32_t y = 0; y < kHeight; ++y) {
        for (uint32_t x = 0; x < kWidth; ++x) {
            samples.push(uint8_t(x * 3 + y));
            differenced.push(uint8_t(x == 0 ? y : 3));
        }
    }
    Array<Array<uint8_t>> strips;
    strips.push(lzwEncode(differenced));
    Array<Field> fields;
    fields.push(Field{256, 1, {kWidth}});
    fields.push(Field{257, 1, {kHeight}});
    fields.push(Field{258, 1, {8}});
    fields.push(Field{259, 1, {5}});           // Compression: LZW
    fields.push(Field{262, 1, {1}});           // PhotometricInterpretation: black is zero
    fields.push(Field{278, 1, {kHeight}});
    fields.push(Field{317, 1, {2}});           // Predictor: horizontal differencing
    Array<uint8_t> file = tiffFile(fields, strips);
    uint8_t out[kWidth * kHeight] = {};
    PrTiffInfo info = decode(file, out, kWidth);
    CHECK(info.gray);
    CHECK(info.channels == 1);
    for (uint32_t i = 0; i < kWidth * kHeight; ++i)
        REQUIRE(out[i] == samples[i]);
}

TEST_CASE("an LZW strip of strings that repeat their own first byte decodes") {
    // A run of one byte makes the encoder emit each new code just as it adds it.
    Array<uint8_t> samples;
    for (uint32_t i = 0; i < 300; ++i)
        samples.push(i < 200 ? 7 : uint8_t(i));
    Array<Array<uint8_t>> strips;
    strips.push(lzwEncode(samples));
    Array<Field> fields;
    fields.push(Field{256, 1, {300}});
    fields.push(Field{257, 1, {1}});
    fields.push(Field{259, 1, {5}});
    fields.push(Field{262, 1, {1}});
    fields.push(Field{278, 1, {1}});
    uint8_t out[300] = {};
    decode(tiffFile(fields, strips), out, 300);
    for (uint32_t i = 0; i < 300; ++i)
        REQUIRE(out[i] == samples[i]);
}

TEST_CASE("Deflate and PackBits strips decode, one strip of rows each") {
    // Two strips of RGB rows: the first Deflate in a zlib frame, the second PackBits.
    const uint8_t rows[2][6] = {{1, 2, 3, 4, 5, 6}, {9, 9, 9, 9, 9, 8}};
    Array<uint8_t> raw;
    for (uint8_t byte : rows[0])
        raw.push(byte);
    Array<uint8_t> compressed;
    compressed.push(0x78);
    compressed.push(0x01);
    uint8_t deflated[64] = {};
    size_t size = prDeflateEncode(PrDeflateLevel_Default, PrByteView{raw.begin(), raw.count()}, deflated);
    for (size_t i = 0; i < size; ++i)
        compressed.push(deflated[i]);
    for (uint32_t i = 0; i < 4; ++i)
        compressed.push(0);                 // the checksum, which the decoder does not read
    Array<uint8_t> packed;
    packed.push(uint8_t(-4));               // 9 five times
    packed.push(9);
    packed.push(0);                         // 8 once, as a literal
    packed.push(8);
    const uint32_t deflates[] = {8, 32946};
    for (uint32_t compression : deflates) {
        Array<Array<uint8_t>> strips;
        strips.push(compressed);
        strips.push(packed);
        Array<Field> fields;
        fields.push(Field{256, 1, {2}});
        fields.push(Field{257, 1, {2}});
        fields.push(Field{258, 3, {8, 8, 8}});
        fields.push(Field{259, 1, {compression}});
        fields.push(Field{262, 1, {2}});
        fields.push(Field{277, 1, {3}});
        fields.push(Field{278, 1, {1}});
        // PackBits is a compression of its own, so the second strip is read as Deflate and refused.
        Array<uint8_t> file = tiffFile(fields, strips);
        PrTiffDecoder* decoder = nullptr;
        REQUIRE(prTiffDecoderCreate(file, nullptr, file.count(), &decoder) == PrStatus_Ok);
        uint8_t out[12] = {};
        CHECK(prTiffDecoderRead(decoder, PrPixels{.data = out, .stride = 6, .extent = PrUVec2{2, 2}}) ==
            PrStatus_InvalidData);
        prTiffDecoderDestroy(decoder);
    }
    Array<Array<uint8_t>> strips;
    strips.push(compressed);
    Array<Field> fields;
    fields.push(Field{256, 1, {2}});
    fields.push(Field{257, 1, {1}});
    fields.push(Field{258, 3, {8, 8, 8}});
    fields.push(Field{259, 1, {8}});
    fields.push(Field{262, 1, {2}});
    fields.push(Field{277, 1, {3}});
    fields.push(Field{278, 1, {1}});
    uint8_t out[6] = {};
    decode(tiffFile(fields, strips), out, 6);
    for (uint32_t i = 0; i < 6; ++i)
        CHECK(out[i] == rows[0][i]);
    strips[0] = packed;
    fields[1] = Field{257, 1, {1}};
    fields[3] = Field{259, 1, {32773}};
    decode(tiffFile(fields, strips), out, 6);
    for (uint32_t i = 0; i < 6; ++i)
        CHECK(out[i] == rows[1][i]);
}

TEST_CASE("16-bit samples are rounded to 8 bits, and planes are interleaved") {
    // Two pixels of gray and alpha in two planes of 16-bit samples, the second plane differenced.
    Array<Array<uint8_t>> strips;
    Array<uint8_t> gray;
    put16(gray, 0xffff);
    put16(gray, 0x8080);
    Array<uint8_t> alpha;
    put16(alpha, 0x0101);
    put16(alpha, 0x0101);                   // differenced: 0x0202
    strips.push(gray);
    strips.push(alpha);
    Array<Field> fields;
    fields.push(Field{256, 1, {2}});
    fields.push(Field{257, 1, {1}});
    fields.push(Field{258, 2, {16, 16}});
    fields.push(Field{262, 1, {1}});
    fields.push(Field{277, 1, {2}});
    fields.push(Field{278, 1, {1}});
    fields.push(Field{284, 1, {2}});           // PlanarConfiguration: planes
    fields.push(Field{317, 1, {2}});
    fields.push(Field{338, 1, {2}});           // ExtraSamples: unassociated alpha
    uint8_t out[4] = {};
    PrTiffInfo info = decode(tiffFile(fields, strips), out, 4);
    CHECK(info.channels == 2);
    CHECK(info.alpha == PrTiffAlpha_Unassociated);
    // The gray plane is differenced too: 0xffff, then 0xffff + 0x8080.
    CHECK(out[0] == 255);
    CHECK(out[1] == 1);
    CHECK(out[2] == uint8_t((uint32_t(uint16_t(0xffff + 0x8080)) * 255 + 32767) / 65535));
    CHECK(out[3] == 2);
}

TEST_CASE("samples of floats and floating-point differencing are not read") {
    Array<Array<uint8_t>> strips;
    const uint8_t zeros[] = {0, 0, 0, 0};
    strips.push(Array<uint8_t>(zeros));
    Array<Field> fields;
    fields.push(Field{256, 1, {1}});
    fields.push(Field{257, 1, {1}});
    fields.push(Field{258, 1, {16}});
    fields.push(Field{262, 1, {1}});
    fields.push(Field{278, 1, {1}});
    fields.push(Field{339, 1, {3}});           // SampleFormat: floating point
    Array<uint8_t> file = tiffFile(fields, strips);
    PrTiffDecoder* decoder = nullptr;
    CHECK(prTiffDecoderCreate(file, nullptr, file.count(), &decoder) == PrStatus_NotSupported);
    fields[5] = Field{317, 1, {3}};            // Predictor: floating point
    file = tiffFile(fields, strips);
    CHECK(prTiffDecoderCreate(file, nullptr, file.count(), &decoder) == PrStatus_NotSupported);
}

TEST_CASE("an uncompressed RGB image decodes to its strip's samples") {
    Array<uint8_t> file = rgbFile(3, 2);
    CHECK(prTiffHasSignature(file));
    PrTiffDecoder* decoder = nullptr;
    REQUIRE(prTiffDecoderCreate(file, nullptr, file.count(), &decoder) == PrStatus_Ok);
    const PrTiffInfo* info = prTiffDecoderInfo(decoder);
    CHECK(info->extent.x == 3);
    CHECK(info->extent.y == 2);
    CHECK(info->channels == 3);
    CHECK_FALSE(info->gray);
    CHECK(info->alpha == PrTiffAlpha_None);
    uint8_t out[12 * 2] = {};
    REQUIRE(prTiffDecoderRead(decoder, PrPixels{.data = out, .stride = 12, .extent = PrUVec2{3, 2}}) == PrStatus_Ok);
    for (uint32_t row = 0; row < 2; ++row) {
        for (uint32_t i = 0; i < 9; ++i)
            CHECK(out[row * 12 + i] == uint8_t(row * 9 + i + 1));
    }
    prTiffDecoderDestroy(decoder);
}

TEST_CASE("bytes without a header are not a TIFF, and an image past the limits is refused") {
    PrTiffDecoder* decoder = nullptr;
    const uint8_t text[] = {'I', 'I', 0, 0};
    CHECK(prTiffDecoderCreate(text, nullptr, sizeof(text), &decoder) == PrStatus_NotSupported);
    Array<uint8_t> file = rgbFile(3, 2);
    PrTiffLimits limits = prTiffLimitsDefault();
    limits.pixels = 5;
    CHECK(prTiffDecoderCreate(file, &limits, file.count(), &decoder) == PrStatus_Limit);
    CHECK(decoder == nullptr);
}

TEST_CASE("the public header compiles as C") {
    CHECK(prTestTiffCApi() == 0);
}

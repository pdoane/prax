#include "pr/jbig2.h"
#include "pr/raw_array.h"

#include "tools/harness/test.h"

extern "C" int prTestJbig2CApi(void);

namespace pr_impl {

namespace {

// Bytes that a test strings together into segments.
struct Bytes {
    RawArray<uint8_t> data;

    ~Bytes() { data.reset(); }

    Bytes& byte(uint32_t value) {
        data.push(uint8_t(value));
        return *this;
    }

    Bytes& word(uint32_t value) {
        return byte(value >> 24).byte(value >> 16).byte(value >> 8).byte(value);
    }

    Bytes& append(const uint8_t* bytes, size_t count) {
        for (size_t i = 0; i < count; ++i)
            data.push(bytes[i]);
        return *this;
    }

    PrByteView view() const { return PrByteView(data.data, data.count); }
};

// Appends a segment of `type` for `page`, which refers to the segment `reference` if it is not -1, with `body`.
void segment(Bytes& out, uint32_t number, uint32_t type, uint32_t page, int32_t reference, const Bytes& body) {
    out.word(number).byte(type);
    if (reference < 0)
        out.byte(0x00);
    else
        out.byte(0x20).byte(uint32_t(reference));
    out.byte(page).word(body.data.count).append(body.data.data, body.data.count);
}

// Appends a page information segment, of a page of `width` × `height`.
void pageInformation(Bytes& out, uint32_t number, uint32_t width, uint32_t height) {
    Bytes body;
    body.word(width).word(height).word(0).word(0).byte(0).byte(0).byte(0);
    segment(out, number, 48, 1, -1, body);
}

// Appends a region segment's information: a region of `width` × `height` at the page's top left, combined by OR.
void regionInformation(Bytes& body, uint32_t width, uint32_t height) {
    body.word(width).word(height).word(0).word(0).byte(0);
}

// A symbol dictionary of one symbol of 3 × 2, coded with the standard Huffman tables and as an uncompressed bitmap: its
// height class of height 2 ("10" in B.4), the symbol's width 3 ("1110000" in B.2), the class's end ("111111"), its
// bitmap's size 0, for uncompressed ("00000" in B.1), the rows 101 and 010, and the export flags, a run of none not
// exported and a run of one exported ("00000" and "00001" in B.1).
void symbolDictionary(Bytes& out, uint32_t number) {
    Bytes body;
    body.byte(0x00).byte(0x01).word(1).word(1);
    const uint8_t coded[] = {0xB8, 0x7E, 0x00, 0xA0, 0x40, 0x00, 0x40};
    body.append(coded, sizeof(coded));
    segment(out, number, 0, 0, -1, body);
}

// An immediate text region of 8 × 4 that places the dictionary's symbol twice, coded with the standard Huffman tables:
// the symbol ID table, where the symbol's code is "0", and then the initial strip T of -1 ("0" in B.11), the strip's T
// of 1 ("100"), the first S of 1 ("000000001" in B.6), the symbol, the next S, 2 past it ("11010" in B.8), the symbol,
// and the strip's end ("01").
void textRegion(Bytes& out, uint32_t number, int32_t dictionary) {
    Bytes body;
    regionInformation(body, 8, 4);
    body.byte(0x00).byte(0x11).byte(0x00).byte(0x00).word(2);
    // The run codes' lengths, of which only run code 1's is not zero, and the symbol's run code, "0".
    body.byte(0x01);
    for (uint32_t i = 0; i < 17; ++i)
        body.byte(0x00);
    const uint8_t coded[] = {0x40, 0x0B, 0x44};
    body.append(coded, sizeof(coded));
    segment(out, number, 6, 1, dictionary, body);
}

// An immediate generic region of 16 × 2, coded with MMR: a row of 8 black pixels and 8 white, and a white row.
void mmrRegion(Bytes& out, uint32_t number) {
    Bytes body;
    regionInformation(body, 16, 2);
    body.byte(0x01);
    const uint8_t coded[] = {0x26, 0xA2, 0xC6};
    body.append(coded, sizeof(coded));
    segment(out, number, 38, 1, -1, body);
}

// The file header of the sequential organization, with one page.
void fileHeader(Bytes& out) {
    const uint8_t signature[] = {0x97, 0x4A, 0x42, 0x32, 0x0D, 0x0A, 0x1A, 0x0A};
    out.append(signature, sizeof(signature)).byte(0x01).word(1);
}

// Returns the row `y` of `page` as a number, first byte highest.
uint32_t row(const PrJbig2PageBitmap& page, uint32_t y) {
    uint32_t value = 0;
    for (size_t i = 0; i < page.stride; ++i)
        value = value << 8 | page.bytes[y * page.stride + i];
    return value;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("jbig2 embedded text region of a global symbol dictionary") {
    Bytes globals;
    symbolDictionary(globals, 0);
    Bytes segments;
    pageInformation(segments, 1, 8, 4);
    textRegion(segments, 2, 0);
    segment(segments, 3, 49, 1, -1, Bytes());
    PrJbig2Decoder* decoder = nullptr;
    REQUIRE(prJbig2DecoderCreateEmbedded(globals.view(), segments.view(), nullptr, &decoder) == PrStatus_Ok);
    REQUIRE(prJbig2DecoderPageCount(decoder) == 1);
    const PrJbig2Page page = prJbig2DecoderPage(decoder, 0);
    CHECK(page.extent.x == 8);
    CHECK(page.extent.y == 4);
    CHECK(page.number == 1);
    PrJbig2PageBitmap bitmap{};
    REQUIRE(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Ok);
    REQUIRE(bitmap.extent.x == 8);
    REQUIRE(bitmap.extent.y == 4);
    CHECK(row(bitmap, 0) == 0x00);
    CHECK(row(bitmap, 1) == 0x55);
    CHECK(row(bitmap, 2) == 0x22);
    CHECK(row(bitmap, 3) == 0x00);
    // A page decodes again the same.
    REQUIRE(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Ok);
    CHECK(row(bitmap, 1) == 0x55);
    prJbig2DecoderDestroy(decoder);
}

TEST_CASE("jbig2 text region without its dictionary") {
    Bytes segments;
    pageInformation(segments, 1, 8, 4);
    textRegion(segments, 2, -1);
    PrJbig2Decoder* decoder = nullptr;
    REQUIRE(prJbig2DecoderCreateEmbedded(PrByteView(), segments.view(), nullptr, &decoder) == PrStatus_Ok);
    PrJbig2PageBitmap bitmap{};
    CHECK(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_InvalidData);
    CHECK(bitmap.extent.x == 8);
    CHECK(row(bitmap, 1) == 0x00);
    prJbig2DecoderDestroy(decoder);
}

TEST_CASE("jbig2 file of an MMR generic region") {
    Bytes file;
    CHECK(!prJbig2HasSignature(file.view()));
    fileHeader(file);
    CHECK(prJbig2HasSignature(file.view()));
    pageInformation(file, 0, 16, 2);
    mmrRegion(file, 1);
    segment(file, 2, 49, 1, -1, Bytes());
    segment(file, 3, 51, 0, -1, Bytes());
    PrJbig2Decoder* decoder = nullptr;
    REQUIRE(prJbig2DecoderCreate(file.view(), nullptr, &decoder) == PrStatus_Ok);
    REQUIRE(prJbig2DecoderPageCount(decoder) == 1);
    PrJbig2PageBitmap bitmap{};
    REQUIRE(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Ok);
    CHECK(bitmap.stride == 2);
    CHECK(row(bitmap, 0) == 0xFF00);
    CHECK(row(bitmap, 1) == 0x0000);
    prJbig2DecoderDestroy(decoder);

    // Without its identification string, the bytes are not a file.
    CHECK(prJbig2DecoderCreate(PrByteView(file.data.data + 1, file.data.count - 1), nullptr, &decoder) ==
        PrStatus_NotSupported);
    CHECK(decoder == nullptr);
}

TEST_CASE("jbig2 truncated segments") {
    Bytes segments;
    pageInformation(segments, 1, 16, 2);
    mmrRegion(segments, 2);
    // The region's data ends a byte early, and the page holds what decoded of it.
    PrJbig2Decoder* decoder = nullptr;
    REQUIRE(prJbig2DecoderCreateEmbedded(PrByteView(), PrByteView(segments.data.data, segments.data.count - 1),
        nullptr, &decoder) == PrStatus_Truncated);
    PrJbig2PageBitmap bitmap{};
    CHECK(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Truncated);
    CHECK(bitmap.extent.x == 16);
    prJbig2DecoderDestroy(decoder);

    // A segment header that ends early leaves the segments before it.
    REQUIRE(prJbig2DecoderCreateEmbedded(PrByteView(), PrByteView(segments.data.data, 32), nullptr, &decoder) ==
        PrStatus_Truncated);
    CHECK(prJbig2DecoderPageCount(decoder) == 1);
    CHECK(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Ok);
    CHECK(row(bitmap, 0) == 0x0000);
    prJbig2DecoderDestroy(decoder);
}

TEST_CASE("jbig2 limits") {
    Bytes segments;
    pageInformation(segments, 1, 16, 2);
    mmrRegion(segments, 2);
    PrJbig2Limits limits = prJbig2LimitsDefault();
    limits.pixels = 31;
    PrJbig2Decoder* decoder = nullptr;
    REQUIRE(prJbig2DecoderCreateEmbedded(PrByteView(), segments.view(), &limits, &decoder) == PrStatus_Ok);
    PrJbig2PageBitmap bitmap{};
    CHECK(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Limit);
    CHECK(bitmap.bytes == nullptr);
    prJbig2DecoderDestroy(decoder);

    limits = prJbig2LimitsDefault();
    limits.work = 16;
    REQUIRE(prJbig2DecoderCreateEmbedded(PrByteView(), segments.view(), &limits, &decoder) == PrStatus_Ok);
    CHECK(prJbig2DecoderReadPage(decoder, 0, &bitmap) == PrStatus_Limit);
    prJbig2DecoderDestroy(decoder);
}

TEST_CASE("jbig2 C API") {
    CHECK(prTestJbig2CApi() == 0);
}

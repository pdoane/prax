#include "pr/align.h"
#include "pr/ccitt.h"
#include "pr/checksum.h"
#include "pr/raw_array.h"

#include "ccitt/tests/ccitt_vectors.h"

#include "tools/harness/test.h"

extern "C" int prTestCcittCApi(void);

namespace pr_impl {

namespace {

// Decodes `rows` rows of `bytes` with `options`, black as 1 bits, and returns the status of the last read.
PrStatus decodeRows(PrByteView bytes, const PrCcittOptions& options, uint32_t rows, RawArray<uint8_t>& out,
        uint32_t* decoded = nullptr) {
    PrCcittDecoder* decoder = nullptr;
    PrStatus status = prCcittDecoderCreate(bytes, &options, &decoder);
    if (status != PrStatus_Ok)
        return status;
    const size_t stride = prCcittRowBytes(options.columns);
    out.resizeZeroed(uint32_t(stride * rows));
    uint32_t row = 0;
    for (; row < rows; ++row) {
        status = prCcittDecoderReadRow(decoder, out.data + stride * row);
        if (status != PrStatus_Ok)
            break;
    }
    if (decoded != nullptr)
        *decoded = row;
    prCcittDecoderDestroy(decoder);
    return status;
}

// The bits of a T.4 or T.6 code, written as binary digits, which a test strings together into coded data.
struct BitWriter {
    RawArray<uint8_t> bytes;
    uint32_t bits = 0;

    void put(const char* code) {
        for (const char* at = code; *at != 0; ++at) {
            if (bits % 8 == 0)
                bytes.push(0);
            if (*at == '1')
                bytes.data[bytes.count - 1] |= uint8_t(0x80 >> (bits % 8));
            ++bits;
        }
    }

    void align() {
        bits = alignUp(bits, 8u);
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("each coding of libtiff's decodes to the image that it codes") {
    for (const CcittVector& vector : kCcittVectors) {
        CAPTURE(vector.name);
        PrCcittOptions options = vector.options;
        options.blackIs1 = true;
        RawArray<uint8_t> rows;
        CHECK(decodeRows(vector.bytes, options, options.rows, rows) == PrStatus_Ok);
        CHECK(prCrc32Update(0, PrByteView(rows.data, rows.count)) == vector.crc);
        rows.reset();
    }
}

TEST_CASE("black is 0 bits by default, and the bits past the columns are 0") {
    const CcittVector& vector = kCcittVectors[0];
    RawArray<uint8_t> black;
    RawArray<uint8_t> white;
    PrCcittOptions options = vector.options;
    options.blackIs1 = true;
    CHECK(decodeRows(vector.bytes, options, options.rows, black) == PrStatus_Ok);
    options.blackIs1 = false;
    CHECK(decodeRows(vector.bytes, options, options.rows, white) == PrStatus_Ok);
    const size_t stride = prCcittRowBytes(options.columns);
    const uint8_t pad = uint8_t(0xFF >> (options.columns % 8));
    for (uint32_t i = 0; i < black.count; ++i) {
        const bool last = i % stride == stride - 1;
        CHECK(white.data[i] == uint8_t(~black.data[i] & (last ? ~pad : 0xFF)));
    }
    black.reset();
    white.reset();
}

TEST_CASE("a two-dimensional coding ends at its end-of-block code") {
    // T.6: a row of V0 against the white reference, which is white, then EOFB.
    BitWriter writer;
    writer.put("1");
    writer.put("000000000001000000000001");
    PrCcittOptions options = prCcittOptionsDefault();
    options.coding = PrCcittCoding_TwoDimensional;
    options.columns = 16;
    PrCcittDecoder* decoder = nullptr;
    REQUIRE(prCcittDecoderCreate(PrByteView(writer.bytes.data, writer.bytes.count), &options, &decoder) == PrStatus_Ok);
    uint8_t row[2] = {};
    CHECK(prCcittDecoderReadRow(decoder, row) == PrStatus_Ok);
    CHECK(row[0] == 0xFF);
    CHECK(row[1] == 0xFF);
    CHECK(prCcittDecoderReadRow(decoder, row) == PrStatus_NotFound);
    prCcittDecoderDestroy(decoder);

    // The end-of-block code is read where the rows end, and the bytes after it are not.
    writer.put("1");
    REQUIRE(prCcittDecoderCreate(PrByteView(writer.bytes.data, writer.bytes.count), &options, &decoder) == PrStatus_Ok);
    CHECK(prCcittDecoderReadRow(decoder, row) == PrStatus_Ok);
    CHECK(prCcittDecoderReadEnd(decoder) == 4);
    CHECK(prCcittDecoderReadRow(decoder, row) == PrStatus_NotFound);
    prCcittDecoderDestroy(decoder);
    writer.bytes.reset();
}

TEST_CASE("a one-dimensional row codes its runs, and two end-of-line codes end the block") {
    // 3 white, 5 black, 8 white; then 16 black: a white run of 0 first.
    BitWriter writer;
    writer.put("000000000001");
    writer.put("1000");
    writer.put("0011");
    writer.put("10011");
    writer.put("000000000001");
    writer.put("00110101");
    writer.put("0000010111");
    writer.put("000000000001000000000001");
    PrCcittOptions options = prCcittOptionsDefault();
    options.columns = 16;
    options.endOfLine = true;
    options.blackIs1 = true;
    RawArray<uint8_t> rows;
    uint32_t decoded = 0;
    CHECK(decodeRows(PrByteView(writer.bytes.data, writer.bytes.count), options, 3, rows, &decoded) ==
        PrStatus_NotFound);
    CHECK(decoded == 2);
    CHECK(rows.data[0] == 0x1F);
    CHECK(rows.data[1] == 0x00);
    CHECK(rows.data[2] == 0xFF);
    CHECK(rows.data[3] == 0xFF);
    rows.reset();
    writer.bytes.reset();
}

TEST_CASE("a two-dimensional row passes, codes vertically and horizontally against the row above") {
    // Row 1, one-dimensional: 4 white, 4 black, 8 white. Row 2: VR1 and VL1 against it, so black is 5 and 6, then V0 to
    // the end. Row 3: two horizontal modes, 0 white and 2 black, then 14 white and 0 black.
    BitWriter writer;
    writer.put("000000000001");
    writer.put("1");
    writer.put("1011");
    writer.put("011");
    writer.put("10011");
    writer.put("000000000001");
    writer.put("0");
    writer.put("011");
    writer.put("010");
    writer.put("1");
    writer.put("000000000001");
    writer.put("0");
    writer.put("001");
    writer.put("00110101");
    writer.put("11");
    writer.put("001");
    writer.put("110100");
    writer.put("0000110111");
    PrCcittOptions options = prCcittOptionsDefault();
    options.coding = PrCcittCoding_Mixed;
    options.columns = 16;
    options.rows = 3;
    options.endOfLine = true;
    options.endOfBlock = false;
    options.blackIs1 = true;
    RawArray<uint8_t> rows;
    CHECK(decodeRows(PrByteView(writer.bytes.data, writer.bytes.count), options, 3, rows) == PrStatus_Ok);
    CHECK(rows.data[0] == 0x0F);
    CHECK(rows.data[1] == 0x00);
    CHECK(rows.data[2] == 0x06);
    CHECK(rows.data[3] == 0x00);
    CHECK(rows.data[4] == 0xC0);
    CHECK(rows.data[5] == 0x00);
    rows.reset();
    writer.bytes.reset();
}

TEST_CASE("each row of a two-dimensional coding may begin on a byte") {
    BitWriter writer;
    for (uint32_t i = 0; i < 3; ++i) {
        writer.put("001");
        writer.put("0111");
        writer.put("0011");
        writer.put("1");
        writer.align();
    }
    PrCcittOptions options = prCcittOptionsDefault();
    options.coding = PrCcittCoding_TwoDimensional;
    options.columns = 12;
    options.byteAlign = true;
    options.blackIs1 = true;
    RawArray<uint8_t> rows;
    uint32_t decoded = 0;
    CHECK(decodeRows(PrByteView(writer.bytes.data, writer.bytes.count), options, 4, rows, &decoded) ==
        PrStatus_NotFound);
    CHECK(decoded == 3);
    for (uint32_t row = 0; row < 3; ++row) {
        CHECK(rows.data[row * 2] == 0x3E);
        CHECK(rows.data[row * 2 + 1] == 0x00);
    }
    rows.reset();
    writer.bytes.reset();
}

TEST_CASE("a damaged row is replaced by the row above until the options' count") {
    // A good row, a damaged one and a good one, each after an end-of-line code.
    BitWriter writer;
    writer.put("000000000001");
    writer.put("0111");
    writer.put("11");
    writer.put("1011");
    writer.put("000000000001");
    writer.put("00000000111");
    writer.put("000000000001");
    writer.put("00110101");
    writer.put("000101");
    writer.put("000000000001");
    PrCcittOptions options = prCcittOptionsDefault();
    options.columns = 8;
    options.rows = 3;
    options.endOfLine = true;
    options.blackIs1 = true;
    options.damagedRowsBeforeError = 1;
    RawArray<uint8_t> rows;
    CHECK(decodeRows(PrByteView(writer.bytes.data, writer.bytes.count), options, 3, rows) == PrStatus_Ok);
    CHECK(rows.data[0] == 0x30);
    CHECK(rows.data[1] == 0x30);
    CHECK(rows.data[2] == 0xFF);
    rows.reset();

    options.damagedRowsBeforeError = 0;
    uint32_t decoded = 0;
    CHECK(decodeRows(PrByteView(writer.bytes.data, writer.bytes.count), options, 3, rows, &decoded) ==
        PrStatus_InvalidData);
    CHECK(decoded == 1);
    rows.reset();
    writer.bytes.reset();
}

TEST_CASE("a row that the data ends inside is truncated, and white past its last code") {
    const CcittVector& vector = kCcittVectors[14];
    PrCcittOptions options = vector.options;
    options.blackIs1 = true;
    RawArray<uint8_t> rows;
    uint32_t decoded = 0;
    const PrStatus status = decodeRows(PrByteView(vector.bytes.data, vector.bytes.size / 2), options, options.rows,
        rows, &decoded);
    CHECK(status == PrStatus_Truncated);
    CHECK(decoded > 0);
    CHECK(decoded < options.rows);
    rows.reset();
}

TEST_CASE("every prefix of every vector decodes without reading past it") {
    for (const CcittVector& vector : kCcittVectors) {
        CAPTURE(vector.name);
        for (size_t size = 0; size < vector.bytes.size; size += 1 + vector.bytes.size / 61) {
            // The decoder's copy of the bytes ends where the prefix does, so a read past it is caught by the
            // sanitizers.
            RawArray<uint8_t> prefix;
            prefix.resize(uint32_t(size));
            for (size_t i = 0; i < size; ++i)
                prefix.data[i] = vector.bytes.data[i];
            RawArray<uint8_t> rows;
            decodeRows(PrByteView(prefix.data, prefix.count), vector.options, vector.options.rows, rows);
            rows.reset();
            prefix.reset();
        }
    }
}

TEST_CASE("options with no columns, or too many, are refused") {
    PrCcittOptions options = prCcittOptionsDefault();
    options.columns = 0;
    PrCcittDecoder* decoder = nullptr;
    CHECK(prCcittDecoderCreate(PrByteView(nullptr, 0), &options, &decoder) == PrStatus_InvalidData);
    CHECK(decoder == nullptr);
    options.columns = kPrCcittMaxColumns + 1;
    CHECK(prCcittDecoderCreate(PrByteView(nullptr, 0), &options, &decoder) == PrStatus_InvalidData);
}

TEST_CASE("the public header compiles as C") {
    CHECK(prTestCcittCApi() == 0);
}

#include "pr/blob.h"
#include "pr/compress.h"
#include "pr/compress_deflate.h"
#include "pr/mem.h"
#include "pr/pdf_filter.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

constexpr uint64_t kNoLimit = UINT64_MAX;

struct Compress {
    PrCompressCodecSet* set;

    Compress() {
        PrCompressCodec* deflate = prCompressDeflateCreate();
        set = prCompressCodecSetCreate(&deflate, 1);
    }
    ~Compress() { prCompressCodecSetDestroy(set); }
};

// What a filter decodes `input` to, and its status.
struct Decoded {
    PrStatus status;
    Array<uint8_t> bytes;
};

Decoded decode(PrPdfFilter filter, PrByteView input, const PrPdfFilterParameters* parameters = nullptr,
        uint64_t limit = kNoLimit) {
    Compress compress;
    const PrBlob* out = nullptr;
    Decoded decoded{};
    decoded.status = prPdfFilterDecode(filter, parameters, input, compress.set, limit, &out);
    if (out != nullptr) {
        PrByteView bytes = prBlobBytes(out);
        decoded.bytes.append(bytes.data, uint32_t(bytes.size));
        prBlobRelease(out);
    }
    return decoded;
}

Decoded decode(PrPdfFilter filter, PrStringView input, const PrPdfFilterParameters* parameters = nullptr,
        uint64_t limit = kNoLimit) {
    return decode(filter, prStringBytes(input), parameters, limit);
}

PrByteView view(const Array<uint8_t>& bytes) {
    return PrByteView{bytes.data(), bytes.count()};
}

// The bytes of an array, for a braced list of them.
template <size_t N>
PrByteView view(const uint8_t (&bytes)[N]) {
    return PrByteView{bytes, N};
}

// Decodes `rows` through Flate with `parameters`, after compressing them.
template <size_t N>
Decoded predicted(const uint8_t (&rows)[N], const PrPdfFilterParameters& parameters) {
    Compress compress;
    Array<uint8_t> encoded(uint32_t(prCompressCodecSetEncodeBound(compress.set, PrCompressFormat_Zlib, N)));
    size_t written = 0;
    CHECK(prCompressCodecSetEncode(compress.set, PrCompressFormat_Zlib, PrCompressLevel_Default, PrByteView{rows, N},
        encoded.data(), &written) == PrStatus_Ok);
    return decode(PrPdfFilter_Flate, PrByteView{encoded.data(), written}, &parameters);
}

// Encodes `input` as LZW does (ISO 32000-2, 7.4.4), with codes that grow a code early if `early`, and a clear-table
// code after `clearAfter` codes.
Array<uint8_t> lzwEncode(PrByteView input, bool early, uint32_t clearAfter = UINT32_MAX) {
    Array<uint8_t> out;
    uint64_t buffer = 0;
    uint32_t bits = 0;
    uint32_t width = 9;
    auto put = [&](uint32_t code) {
        buffer = buffer << width | code;
        bits += width;
        while (bits >= 8) {
            out.push(uint8_t(buffer >> (bits - 8)));
            bits -= 8;
        }
    };
    // Each entry of the table past 257 is a code that it extends, and a byte.
    Array<uint64_t> table;
    uint32_t next = 258;
    auto widen = [&] {
        uint32_t sum = next + (early ? 1 : 0);
        width = sum > 2048 ? 12 : sum > 1024 ? 11 : sum > 512 ? 10 : 9;
    };
    put(256);
    int64_t current = -1;
    uint32_t emitted = 0;
    for (size_t i = 0; i < input.size; ++i) {
        uint8_t byte = input.data[i];
        if (current < 0) {
            current = byte;
            continue;
        }
        uint64_t key = uint64_t(current) << 8 | byte;
        int64_t found = -1;
        for (uint32_t k = 0; k < table.count() && found < 0; ++k) {
            if (table[k] == key)
                found = 258 + k;
        }
        if (found >= 0) {
            current = found;
            continue;
        }
        put(uint32_t(current));
        if (next < 4096) {
            table.push(key);
            ++next;
            widen();
        }
        current = byte;
        if (++emitted == clearAfter || next == 4096) {
            put(256);
            table.clear();
            next = 258;
            width = 9;
            emitted = 0;
        }
    }
    if (current >= 0) {
        put(uint32_t(current));
        if (next < 4096) {
            ++next;
            widen();
        }
    }
    put(257);
    if (bits != 0)
        out.push(uint8_t(buffer << (8 - bits)));
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf filter: names map to filters, and their abbreviations too") {
    CHECK(prPdfFilterFromName("FlateDecode") == PrPdfFilter_Flate);
    CHECK(prPdfFilterFromName("Fl") == PrPdfFilter_Flate);
    CHECK(prPdfFilterFromName("AHx") == PrPdfFilter_AsciiHex);
    CHECK(prPdfFilterFromName("A85") == PrPdfFilter_Ascii85);
    CHECK(prPdfFilterFromName("LZW") == PrPdfFilter_Lzw);
    CHECK(prPdfFilterFromName("RL") == PrPdfFilter_RunLength);
    CHECK(prPdfFilterFromName("CCF") == PrPdfFilter_CcittFax);
    CHECK(prPdfFilterFromName("DCT") == PrPdfFilter_Dct);
    CHECK(prPdfFilterFromName("JPXDecode") == PrPdfFilter_Jpx);
    CHECK(prPdfFilterFromName("JBIG2Decode") == PrPdfFilter_Jbig2);
    CHECK(prPdfFilterFromName("Crypt") == PrPdfFilter_Crypt);
    CHECK(prPdfFilterFromName("Bogus") == PrPdfFilter_None);
    for (uint32_t f = PrPdfFilter_None + 1; f < PrPdfFilter_Count; ++f)
        CHECK(prPdfFilterFromName(prPdfFilterName(PrPdfFilter(f))) == PrPdfFilter(f));
    CHECK(prPdfFilterIsImageCodec(PrPdfFilter_Dct));
    CHECK(!prPdfFilterIsImageCodec(PrPdfFilter_Flate));
}

TEST_CASE("pdf filter: ASCIIHexDecode ignores white space and ends at >") {
    Decoded hello = decode(PrPdfFilter_AsciiHex, "48 65 6c\n6C 6F>trailing");
    CHECK(hello.status == PrStatus_Ok);
    CHECK(view(hello.bytes) == prStringBytes("Hello"));
    // An odd last digit is followed by 0, and a missing > is forgiven.
    CHECK(view(decode(PrPdfFilter_AsciiHex, "414>").bytes) == view({0x41, 0x40}));
    CHECK(view(decode(PrPdfFilter_AsciiHex, "4142").bytes) == prStringBytes("AB"));
    Decoded damaged = decode(PrPdfFilter_AsciiHex, "41G42>");
    CHECK(damaged.status == PrStatus_Truncated);
    CHECK(view(damaged.bytes) == prStringBytes("A"));
}

TEST_CASE("pdf filter: ASCII85Decode decodes groups of five, z, and a short last group") {
    Decoded world = decode(PrPdfFilter_Ascii85, "87cURD]i,\"Ebo80~>");
    CHECK(world.status == PrStatus_Ok);
    CHECK(view(world.bytes) == prStringBytes("Hello World!"));
    CHECK(view(decode(PrPdfFilter_Ascii85, "z~>").bytes) == view({0, 0, 0, 0}));
    CHECK(view(decode(PrPdfFilter_Ascii85, "87cU\nRD]i ,\"Ebo80").bytes) == prStringBytes("Hello World!"));
    CHECK(view(decode(PrPdfFilter_Ascii85, "<~87cURD]i,\"Ebo80~>").bytes) == prStringBytes("Hello World!"));
    CHECK(decode(PrPdfFilter_Ascii85, "87c{URD~>").status == PrStatus_Truncated);
    // A group past 2^32 is damage.
    CHECK(decode(PrPdfFilter_Ascii85, "uuuuu~>").status == PrStatus_Truncated);
}

TEST_CASE("pdf filter: RunLengthDecode copies literal runs and repeats bytes") {
    const uint8_t input[] = {2, 'a', 'b', 'c', 254, 'x', 0, 'y', 128, 'z'};
    Decoded decoded = decode(PrPdfFilter_RunLength, PrByteView{input, sizeof(input)});
    CHECK(decoded.status == PrStatus_Ok);
    CHECK(view(decoded.bytes) == prStringBytes("abcxxxy"));
    const uint8_t cut[] = {4, 'a', 'b'};
    Decoded truncated = decode(PrPdfFilter_RunLength, PrByteView{cut, sizeof(cut)});
    CHECK(truncated.status == PrStatus_Truncated);
    CHECK(view(truncated.bytes) == prStringBytes("ab"));
}

TEST_CASE("pdf filter: LZWDecode decodes the standard's example, with and without an early change") {
    // ISO 32000-2, 7.4.4.2, Example 2.
    Decoded example = decode(PrPdfFilter_Lzw, view({0x80, 0x0B, 0x60, 0x50, 0x22, 0x0C, 0x0C, 0x85, 0x01}));
    CHECK(example.status == PrStatus_Ok);
    CHECK(view(example.bytes) == view({45, 45, 45, 45, 45, 65, 45, 45, 45, 66}));

    // Enough distinct pairs that the codes grow through every width, and the table fills and clears.
    Array<uint8_t> input;
    uint32_t state = 1;
    for (uint32_t i = 0; i < 40000; ++i) {
        state = state * 1103515245 + 12345;
        input.push(uint8_t((state >> 16) % 40 + (i % 7 == 0 ? 0 : 'A')));
    }
    PrPdfFilterParameters parameters = prPdfFilterParametersDefault();
    const bool earlyChanges[] = {true, false};
    for (bool early : earlyChanges) {
        CAPTURE(early);
        parameters.earlyChange = early;
        Array<uint8_t> encoded = lzwEncode(view(input), early);
        Decoded decoded = decode(PrPdfFilter_Lzw, view(encoded), &parameters);
        CHECK(decoded.status == PrStatus_Ok);
        CHECK(view(decoded.bytes) == view(input));
        Array<uint8_t> cleared = lzwEncode(view(input), early, 100);
        CHECK(view(decode(PrPdfFilter_Lzw, view(cleared), &parameters).bytes) == view(input));
    }
    // A code past the table is damage.
    Decoded damaged = decode(PrPdfFilter_Lzw, view({0x80, 0x20, 0x3F, 0xF0}));
    CHECK(damaged.status == PrStatus_Truncated);
}

TEST_CASE("pdf filter: FlateDecode reads zlib, and bare Deflate") {
    const uint8_t zlib[] = {0x78, 0x9C, 0xCB, 0x48, 0xCD, 0xC9, 0xC9, 0x07, 0x00, 0x06, 0x2C, 0x02, 0x15};
    Decoded decoded = decode(PrPdfFilter_Flate, PrByteView{zlib, sizeof(zlib)});
    CHECK(decoded.status == PrStatus_Ok);
    CHECK(view(decoded.bytes) == prStringBytes("hello"));
    Decoded bare = decode(PrPdfFilter_Flate, PrByteView{zlib + 2, sizeof(zlib) - 6});
    CHECK(bare.status == PrStatus_Ok);
    CHECK(view(bare.bytes) == prStringBytes("hello"));
    // Data cut short keeps what decoded.
    Decoded cut = decode(PrPdfFilter_Flate, PrByteView{zlib, 6});
    CHECK(cut.status == PrStatus_Truncated);
    CHECK(decode(PrPdfFilter_Flate, PrByteView{zlib, sizeof(zlib)}, nullptr, 3).status == PrStatus_Limit);
}

TEST_CASE("pdf filter: PNG predictors unfilter each row by the type that it names") {
    PrPdfFilterParameters parameters = prPdfFilterParametersDefault();
    parameters.predictor = 12;
    parameters.columns = 3;
    // None, Sub, Up, Average and Paeth, in rows of three bytes.
    Decoded decoded = predicted({0, 1, 2, 3, 1, 1, 1, 1, 2, 1, 1, 1, 3, 2, 2, 2, 4, 1, 0, 0}, parameters);
    CHECK(decoded.status == PrStatus_Ok);
    CHECK(view(decoded.bytes) == view({1, 2, 3, 1, 2, 3, 2, 3, 4, 3, 5, 6, 4, 5, 6}));
    // Two colors of 16 bits: a pixel's bytes are four, so Sub reaches back four.
    parameters.colors = 2;
    parameters.bitsPerComponent = 16;
    parameters.columns = 2;
    CHECK(view(predicted({1, 1, 2, 3, 4, 1, 1, 1, 1}, parameters).bytes) == view({1, 2, 3, 4, 2, 3, 4, 5}));
    // An unknown row type is damage, and a last row cut short is kept.
    parameters = prPdfFilterParametersDefault();
    parameters.predictor = 10;
    parameters.columns = 2;
    Decoded bad = predicted({0, 1, 2, 9, 1, 1}, parameters);
    CHECK(bad.status == PrStatus_Truncated);
    CHECK(view(bad.bytes) == view({1, 2}));
    CHECK(view(predicted({0, 1, 2, 2, 1}, parameters).bytes) == view({1, 2, 2}));
    // A predictor applies to LZW as it does to Flate.
    Array<uint8_t> lzw = lzwEncode(view({2, 1, 2, 2, 1, 1}), true);
    CHECK(view(decode(PrPdfFilter_Lzw, view(lzw), &parameters).bytes) == view({1, 2, 2, 3}));
}

TEST_CASE("pdf filter: the TIFF predictor adds each sample to the one before it in the row") {
    PrPdfFilterParameters parameters = prPdfFilterParametersDefault();
    parameters.predictor = 2;
    parameters.columns = 3;
    CHECK(view(predicted({1, 1, 1, 5, 1, 1}, parameters).bytes) == view({1, 2, 3, 5, 6, 7}));
    // Three colors: each sample adds to the same color of the pixel before.
    parameters.colors = 3;
    parameters.columns = 2;
    CHECK(view(predicted({10, 20, 30, 1, 2, 3}, parameters).bytes) == view({10, 20, 30, 11, 22, 33}));
    // Samples smaller than a byte wrap within their bits.
    parameters.colors = 1;
    parameters.bitsPerComponent = 4;
    parameters.columns = 4;
    CHECK(view(predicted({0x11, 0xF1}, parameters).bytes) == view({0x12, 0x12}));
    parameters.bitsPerComponent = 1;
    parameters.columns = 8;
    CHECK(view(predicted({0x80}, parameters).bytes) == view({0xFF}));
    parameters.bitsPerComponent = 16;
    parameters.columns = 2;
    CHECK(view(predicted({0x00, 0xFF, 0x00, 0x01}, parameters).bytes) == view({0x00, 0xFF, 0x01, 0x00}));
}

TEST_CASE("pdf filter: parameters that no filter defines, and image codecs, do not decode") {
    PrPdfFilterParameters parameters = prPdfFilterParametersDefault();
    parameters.predictor = 7;
    CHECK(decode(PrPdfFilter_Flate, "", &parameters).status == PrStatus_InvalidData);
    parameters = prPdfFilterParametersDefault();
    parameters.predictor = 12;
    parameters.bitsPerComponent = 3;
    CHECK(decode(PrPdfFilter_Flate, "", &parameters).status == PrStatus_InvalidData);
    parameters.bitsPerComponent = 8;
    parameters.columns = 0;
    CHECK(decode(PrPdfFilter_Flate, "", &parameters).status == PrStatus_InvalidData);
    CHECK(decode(PrPdfFilter_Dct, "abc").status == PrStatus_NotSupported);
    CHECK(decode(PrPdfFilter_None, "abc").status == PrStatus_NotSupported);
    CHECK(decode(PrPdfFilter_AsciiHex, "41424344>", nullptr, 2).status == PrStatus_Limit);
}

TEST_CASE("pdf filter: parameters read from a dictionary") {
    PrPdfEntry entries[] = {
        {"Predictor", prPdfValueFromInteger(15)},
        {"Columns", prPdfValueFromInteger(100)},
        {"Colors", prPdfValueFromReal(3)},
        {"EarlyChange", prPdfValueFromInteger(0)},
    };
    PrPdfValue dictionary = prPdfValueFromEntries(entries, 4);
    PrPdfFilterParameters parameters = prPdfFilterParametersFromValue(&dictionary);
    CHECK(parameters.predictor == 15);
    CHECK(parameters.columns == 100);
    CHECK(parameters.colors == 1);
    CHECK(parameters.bitsPerComponent == 8);
    CHECK(!parameters.earlyChange);
    CHECK(prPdfFilterParametersFromValue(nullptr).predictor == 1);
}

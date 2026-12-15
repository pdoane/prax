// The decoding of PDF's standard filters that are not an image codec's.

#include "pdf/src/pdf_decode.h"

#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/png.h"

#include "pdf/src/pdf_syntax.h"

namespace pr_impl {

namespace {

// The bytes that a decode first makes room for, and the least that it adds when it grows.
constexpr uint32_t kGrowthBytes = 4096;

// The most bytes that an array holds.
constexpr uint64_t kArrayMaxBytes = 0xffffffffu;

// Appends `byte`, or returns false if `out` already holds `limit` bytes.
bool put(RawArray<uint8_t>& out, uint64_t limit, uint8_t byte) {
    if (out.count >= limit)
        return false;
    out.push(byte);
    return true;
}

// ASCIIHexDecode (ISO 32000-2, 7.4.2): pairs of hexadecimal digits up to '>'. White space is ignored, and an odd last
// digit is followed by 0.
PrStatus decodeAsciiHex(PrByteView input, uint64_t limit, RawArray<uint8_t>& out) {
    int32_t high = -1;
    PrStatus status = PrStatus_Ok;
    for (size_t at = 0; at < input.size; ++at) {
        uint8_t c = input.data[at];
        if (c == '>')
            break;
        if (pdfIsWhitespace(c))
            continue;
        int32_t digit = pdfHexDigit(c);
        if (digit < 0) {
            status = PrStatus_Truncated;
            break;
        }
        if (high < 0) {
            high = digit;
            continue;
        }
        if (!put(out, limit, uint8_t(high << 4 | digit)))
            return PrStatus_Limit;
        high = -1;
    }
    if (high >= 0 && !put(out, limit, uint8_t(high << 4)))
        return PrStatus_Limit;
    return status;
}

// ASCII85Decode (ISO 32000-2, 7.4.3): groups of five characters from '!' to 'u' that make four bytes, 'z' for four
// zeros, and '~>' at the end. White space is ignored. A last group of n characters makes n - 1 bytes.
PrStatus decodeAscii85(PrByteView input, uint64_t limit, RawArray<uint8_t>& out) {
    uint32_t group[5];
    uint32_t count = 0;
    PrStatus status = PrStatus_Ok;
    // PostScript's opening "<~" is not PDF's, but writers put it there.
    size_t start = 0;
    while (start < input.size && pdfIsWhitespace(input.data[start]))
        ++start;
    if (start + 1 < input.size && input.data[start] == '<' && input.data[start + 1] == '~')
        start += 2;
    for (size_t at = start; at < input.size; ++at) {
        uint8_t c = input.data[at];
        if (pdfIsWhitespace(c))
            continue;
        if (c == '~')
            break;
        if (c == 'z' && count == 0) {
            for (uint32_t i = 0; i < 4; ++i) {
                if (!put(out, limit, 0))
                    return PrStatus_Limit;
            }
            continue;
        }
        if (c < '!' || c > 'u') {
            status = PrStatus_Truncated;
            break;
        }
        group[count++] = uint32_t(c - '!');
        if (count < 5)
            continue;
        uint64_t value = 0;
        for (uint32_t i = 0; i < 5; ++i)
            value = value * 85 + group[i];
        if (value > 0xffffffffu) {
            status = PrStatus_Truncated;
            count = 0;
            break;
        }
        for (uint32_t i = 0; i < 4; ++i) {
            if (!put(out, limit, uint8_t(value >> (24 - 8 * i))))
                return PrStatus_Limit;
        }
        count = 0;
    }
    if (count == 1) {
        status = PrStatus_Truncated;
    } else if (count > 1) {
        // The missing characters count as 'u', the largest digit, so that the bytes kept round as written.
        uint64_t value = 0;
        for (uint32_t i = 0; i < 5; ++i)
            value = value * 85 + (i < count ? group[i] : 84);
        for (uint32_t i = 0; i + 1 < count; ++i) {
            if (!put(out, limit, uint8_t(value >> (24 - 8 * i))))
                return PrStatus_Limit;
        }
    }
    return status;
}

// RunLengthDecode (ISO 32000-2, 7.4.5): a length byte, then 1 to 128 bytes to copy, or one byte to repeat 2 to 128
// times. Length 128 ends the data.
PrStatus decodeRunLength(PrByteView input, uint64_t limit, RawArray<uint8_t>& out) {
    size_t at = 0;
    while (at < input.size) {
        uint32_t length = input.data[at++];
        if (length == 128)
            return PrStatus_Ok;
        if (length < 128) {
            size_t count = length + 1;
            bool whole = input.size - at >= count;
            if (!whole)
                count = input.size - at;
            if (out.count + count > limit)
                return PrStatus_Limit;
            out.append(input.data + at, uint32_t(count));
            at += count;
            if (!whole)
                return PrStatus_Truncated;
            continue;
        }
        if (at == input.size)
            return PrStatus_Truncated;
        uint32_t count = 257 - length;
        if (out.count + count > limit)
            return PrStatus_Limit;
        uint8_t byte = input.data[at++];
        for (uint32_t i = 0; i < count; ++i)
            out.push(byte);
    }
    return PrStatus_Ok;
}

// The codes of LZW (ISO 32000-2, 7.4.4.2).
constexpr uint32_t kLzwClear = 256;
constexpr uint32_t kLzwEnd = 257;
constexpr uint32_t kLzwFirst = 258;
constexpr uint32_t kLzwCodes = 4096;

// LZWDecode: codes of 9 to 12 bits, high bit first. With an early change, the code length grows one code before the
// table needs it to. A table that is full stops growing until a clear.
PrStatus decodeLzw(PrByteView input, bool earlyChange, uint64_t limit, RawArray<uint8_t>& out) {
    // Each code's string is its prefix's string and one byte. Its length and first byte are kept so that it is written
    // back to front without walking the chain twice.
    RawArray<uint16_t> prefix;
    RawArray<uint8_t> last;
    RawArray<uint8_t> first;
    RawArray<uint16_t> length;
    prefix.resize(kLzwCodes);
    last.resize(kLzwCodes);
    first.resize(kLzwCodes);
    length.resize(kLzwCodes);
    for (uint32_t code = 0; code < 256; ++code) {
        prefix.data[code] = 0;
        last.data[code] = uint8_t(code);
        first.data[code] = uint8_t(code);
        length.data[code] = 1;
    }
    PrStatus status = PrStatus_Ok;
    uint32_t next = kLzwFirst;
    uint32_t bits = 9;
    uint32_t previous = kLzwCodes;     // none since the last clear
    uint64_t buffer = 0;
    uint32_t buffered = 0;
    size_t at = 0;
    uint32_t early = earlyChange ? 1 : 0;
    for (;;) {
        while (buffered < bits && at < input.size) {
            buffer = buffer << 8 | input.data[at++];
            buffered += 8;
        }
        if (buffered < bits)
            break;
        uint32_t code = uint32_t(buffer >> (buffered - bits)) & ((1u << bits) - 1);
        buffered -= bits;
        if (code == kLzwClear) {
            next = kLzwFirst;
            bits = 9;
            previous = kLzwCodes;
            continue;
        }
        if (code == kLzwEnd)
            break;
        uint32_t written = code;
        if (previous == kLzwCodes) {
            if (code >= 256) {
                status = PrStatus_Truncated;
                break;
            }
        } else if (code > next || (code == next && next == kLzwCodes)) {
            status = PrStatus_Truncated;
            break;
        } else if (next < kLzwCodes) {
            // The new code is the previous string and the first byte of this one, which for a code not yet in the table
            // is the first byte of the previous string.
            prefix.data[next] = uint16_t(previous);
            first.data[next] = first.data[previous];
            last.data[next] = code == next ? first.data[previous] : first.data[code];
            length.data[next] = uint16_t(length.data[previous] + 1);
            ++next;
            if (next + early >= (1u << bits) && bits < 12)
                ++bits;
        }
        uint32_t size = length.data[written];
        if (out.count + size > limit)
            return PrStatus_Limit;
        out.resize(out.count + size);
        uint8_t* end = out.data + out.count;
        for (uint32_t walk = written, i = 0; i < size; ++i) {
            *--end = last.data[walk];
            walk = prefix.data[walk];
        }
        previous = code;
    }
    prefix.reset();
    last.reset();
    first.reset();
    length.reset();
    return status;
}

// Returns true if `input` starts with a zlib header (rfc 1950, 2.2): Deflate's method and a check that divides by 31.
bool hasZlibHeader(PrByteView input) {
    if (input.size < 2)
        return false;
    uint32_t header = uint32_t(input.data[0]) << 8 | input.data[1];
    return (input.data[0] & 0x0f) == 8 && header % 31 == 0;
}

// FlateDecode (ISO 32000-2, 7.4.4): a zlib stream, or bare Deflate if the data lacks the zlib header. A stream whose
// checksum does not match, or that ends early, is damaged, and keeps what it decoded.
PrStatus decodeFlate(PrByteView input, const PrCompressCodecSet* compress, uint64_t limit, RawArray<uint8_t>& out) {
    PrCompressFormat format = hasZlibHeader(input) ? PrCompressFormat_Zlib : PrCompressFormat_Deflate;
    PrCompressDecoder* decoder = nullptr;
    if (prCompressDecoderCreate(compress, format, &decoder) != PrStatus_Ok)
        return PrStatus_NotSupported;
    size_t consumed = 0;
    PrStatus status = PrStatus_Ok;
    for (;;) {
        if (out.capacity - out.count < kGrowthBytes) {
            uint64_t wanted = uint64_t(out.capacity) * 2 + kGrowthBytes;
            uint64_t bound = limit + 1 < kArrayMaxBytes ? limit + 1 : kArrayMaxBytes;
            out.reserve(uint32_t(wanted < bound ? wanted : bound));
        }
        PrCompressRead read{};
        PrStatus result = prCompressDecoderRead(decoder, PrByteView{input.data + consumed, input.size - consumed}, true,
            out.data + out.count, out.capacity - out.count, &read);
        consumed += read.consumed;
        out.count += uint32_t(read.written);
        if (out.count > limit) {
            status = PrStatus_Limit;
            break;
        }
        if (result != PrStatus_Ok || read.progress == PrCompressProgress_Input) {
            status = PrStatus_Truncated;
            break;
        }
        if (read.progress == PrCompressProgress_Done)
            break;
        if (out.capacity == out.count && out.count >= limit) {
            status = PrStatus_Limit;
            break;
        }
    }
    prCompressDecoderDestroy(decoder);
    return status;
}

// Reverses PNG's filters (ISO 32000-2, 7.4.4.4): each row starts with the type of its filter. A row that the data ends
// inside is unfiltered as far as it goes.
PrStatus unpredictPng(const RawArray<uint8_t>& in, size_t rowBytes, size_t pixelBytes, RawArray<uint8_t>& out) {
    PrStatus status = PrStatus_Ok;
    size_t at = 0;
    uint32_t aboveAt = 0;
    bool hasAbove = false;
    while (at < in.count) {
        uint8_t type = in.data[at++];
        size_t size = in.count - at < rowBytes ? in.count - at : rowBytes;
        uint32_t rowAt = out.count;
        out.append(in.data + at, uint32_t(size));
        at += size;
        const uint8_t* above = hasAbove ? out.data + aboveAt : nullptr;
        if (!prPngRowUnfilter(type, out.data + rowAt, above, size, pixelBytes)) {
            out.count = rowAt;
            status = PrStatus_Truncated;
            break;
        }
        if (size < rowBytes) {
            status = PrStatus_Truncated;
            break;
        }
        aboveAt = rowAt;
        hasAbove = true;
    }
    return status;
}

// Reverses TIFF's Predictor 2 (ISO 32000-2, 7.4.4.4): each sample after the first of a row is the difference from the
// sample of the same color before it.
void unpredictTiff(uint8_t* bytes, size_t count, size_t rowBytes, const PrPdfFilterParameters& p) {
    uint32_t bits = p.bitsPerComponent;
    for (size_t row = 0; row < count; row += rowBytes) {
        uint8_t* data = bytes + row;
        size_t size = count - row < rowBytes ? count - row : rowBytes;
        if (bits == 8) {
            for (size_t at = p.colors; at < size; ++at)
                data[at] = uint8_t(data[at] + data[at - p.colors]);
            continue;
        }
        if (bits == 16) {
            for (size_t at = size_t(p.colors) * 2; at + 1 < size; at += 2) {
                uint32_t sum = (uint32_t(data[at]) << 8 | data[at + 1]) +
                    (uint32_t(data[at - p.colors * 2]) << 8 | data[at - p.colors * 2 + 1]);
                data[at] = uint8_t(sum >> 8);
                data[at + 1] = uint8_t(sum);
            }
            continue;
        }
        // Samples of 1, 2 or 4 bits, high bits first.
        uint32_t mask = (1u << bits) - 1;
        size_t samples = size * 8 / bits;
        if (samples > size_t(p.columns) * p.colors)
            samples = size_t(p.columns) * p.colors;
        for (size_t index = p.colors; index < samples; ++index) {
            size_t bit = index * bits;
            size_t from = (index - p.colors) * bits;
            uint32_t shift = 8 - bits - uint32_t(bit % 8);
            uint32_t value = (data[bit / 8] >> shift) & mask;
            uint32_t left = (data[from / 8] >> (8 - bits - uint32_t(from % 8))) & mask;
            value = (value + left) & mask;
            data[bit / 8] = uint8_t((data[bit / 8] & ~(mask << shift)) | value << shift);
        }
    }
}

// Applies the predictor of `p` to the decoded bytes in `bytes`, from `start`.
PrStatus unpredict(const PrPdfFilterParameters& p, uint32_t start, RawArray<uint8_t>& bytes) {
    if (p.predictor == 1)
        return PrStatus_Ok;
    bool png = p.predictor >= 10 && p.predictor <= 15;
    bool bitsValid = p.bitsPerComponent == 1 || p.bitsPerComponent == 2 || p.bitsPerComponent == 4 ||
        p.bitsPerComponent == 8 || p.bitsPerComponent == 16;
    if ((!png && p.predictor != 2) || !bitsValid || p.colors == 0 || p.columns == 0)
        return PrStatus_InvalidData;
    uint64_t rowBits = uint64_t(p.colors) * p.bitsPerComponent * p.columns;
    if (rowBits > kArrayMaxBytes)
        return PrStatus_InvalidData;
    size_t rowBytes = size_t((rowBits + 7) / 8);
    if (!png) {
        unpredictTiff(bytes.data + start, bytes.count - start, rowBytes, p);
        return PrStatus_Ok;
    }
    // A pixel of fewer than eight bits counts as one byte.
    size_t pixelBytes = size_t((uint64_t(p.colors) * p.bitsPerComponent + 7) / 8);
    RawArray<uint8_t> in;
    in.append(bytes.data + start, bytes.count - start);
    bytes.count = start;
    PrStatus status = unpredictPng(in, rowBytes, pixelBytes, bytes);
    in.reset();
    return status;
}

void releaseArray(void* PR_NULLABLE context, PrByteView bytes) {
    (void)bytes;
    prMemoryFree(context);
}

} // namespace

PrStatus pdfDecode(PrPdfFilter filter, const PrPdfFilterParameters& parameters, PrByteView input,
        const PrCompressCodecSet* compress, uint64_t limit, RawArray<uint8_t>& out) {
    if (limit > kArrayMaxBytes)
        limit = kArrayMaxBytes;
    uint32_t start = out.count;
    switch (filter) {
        case PrPdfFilter_AsciiHex:
            return decodeAsciiHex(input, limit, out);
        case PrPdfFilter_Ascii85:
            return decodeAscii85(input, limit, out);
        case PrPdfFilter_RunLength:
            return decodeRunLength(input, limit, out);
        case PrPdfFilter_Lzw:
        case PrPdfFilter_Flate: {
            PrStatus status = PrStatus_Ok;
            if (filter == PrPdfFilter_Lzw)
                status = decodeLzw(input, parameters.earlyChange, limit, out);
            else
                status = decodeFlate(input, compress, limit, out);
            if (status != PrStatus_Ok && status != PrStatus_Truncated)
                return status;
            PrStatus predicted = unpredict(parameters, start, out);
            return predicted != PrStatus_Ok ? predicted : status;
        }
        default:
            return PrStatus_NotSupported;
    }
}

const PrBlob* pdfBlobFromArray(RawArray<uint8_t>& bytes) {
    if (bytes.data == nullptr)
        return prBlobCopy(PrByteView{nullptr, 0});
    const PrBlob* blob = prBlobCreate(PrByteView{bytes.data, bytes.count}, releaseArray, bytes.data);
    bytes.data = nullptr;
    bytes.count = 0;
    bytes.capacity = 0;
    return blob;
}

} // namespace pr_impl

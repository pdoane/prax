// TIFF decoding.
//
// TIFF 6.0 - https://www.itu.int/itudoc/itu-t/com16/tiff-fx/docs/tiff6.pdf Deflate compression - TIFF Technical Note 2
// and Adobe Photoshop TIFF Technical Notes (Compression 8 and 32946)

#include "pr/tiff.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/deflate.h"
#include "pr/mem.h"
#include "pr/memory.h"

namespace pr_impl {

namespace {

// How a strip's bytes are compressed (TIFF 6.0 section 8, "Compression").
enum {
    TiffCompression_None = 1,
    TiffCompression_Lzw = 5,
    TiffCompression_Deflate = 8,
    TiffCompression_PackBits = 32773,
    TiffCompression_DeflateObsolete = 32946,
};
typedef uint32_t TiffCompression;

// The first image of a file, as its tags describe it. Its strips refer to `bytes`.
struct TiffImage {
    PrByteView bytes;
    uint32_t width;
    uint32_t height;
    uint32_t samples;               // per pixel: the color channels, then alpha if there is one
    uint32_t bytesPerSample;        // 1 or 2
    uint32_t rowsPerStrip;
    uint32_t stripCount;
    uint32_t stripOffsets;          // the file offset of the strip offsets, or the one offset itself
    uint32_t stripCounts;           // the file offset of the strip byte counts, or the one count itself
    uint16_t offsetType;            // the field type of `stripOffsets`, SHORT or LONG
    uint16_t countType;             // the field type of `stripCounts`, SHORT or LONG
    TiffCompression compression;
    PrTiffAlpha alpha;
    bool gray;
    bool whiteIsZero;
    bool bigEndian;
    bool planar;                    // each sample in strips of its own (PlanarConfiguration 2)
    bool differenced;               // each sample less the one before it in the row (Predictor 2)
};

enum {
    TiffTag_ImageWidth = 256,
    TiffTag_ImageLength = 257,
    TiffTag_BitsPerSample = 258,
    TiffTag_Compression = 259,
    TiffTag_Photometric = 262,
    TiffTag_StripOffsets = 273,
    TiffTag_SamplesPerPixel = 277,
    TiffTag_RowsPerStrip = 278,
    TiffTag_StripByteCounts = 279,
    TiffTag_PlanarConfiguration = 284,
    TiffTag_Predictor = 317,
    TiffTag_ExtraSamples = 338,
    TiffTag_SampleFormat = 339,
};
typedef uint16_t TiffTag;

enum {
    TiffType_Short = 3,
    TiffType_Long = 4,
};
typedef uint16_t TiffType;

constexpr uint32_t kEntrySize = 12;

uint16_t read16(const TiffImage& image, uint32_t at) {
    if (image.bytes.data == nullptr || at > image.bytes.size || image.bytes.size - at < 2)
        return 0;
    return image.bigEndian ? prMemReadBeU16(image.bytes.data + at) : prMemReadLeU16(image.bytes.data + at);
}

uint32_t read32(const TiffImage& image, uint32_t at) {
    if (image.bytes.data == nullptr || at > image.bytes.size || image.bytes.size - at < 4)
        return 0;
    return image.bigEndian ? prMemReadBeU32(image.bytes.data + at) : prMemReadLeU32(image.bytes.data + at);
}

uint32_t typeSize(TiffType type) {
    return type == TiffType_Short ? 2 : type == TiffType_Long ? 4 : 0;
}

// Returns the location of the values of an entry: inside the entry if they fit in four bytes, and otherwise at the
// offset that the entry holds. Returns zero for a type that this codec does not read.
uint32_t valuesAt(const TiffImage& image, uint32_t entry, TiffType type, uint32_t count) {
    uint32_t size = typeSize(type);
    if (size == 0 || count > 0xffffffffu / size)
        return 0;
    return size * count <= 4 ? entry + 8 : read32(image, entry + 8);
}

// Returns the value at `index` among the values of `type` at `at`.
uint32_t valueAt(const TiffImage& image, uint32_t at, TiffType type, uint32_t index) {
    return type == TiffType_Short ? read16(image, at + index * 2) : read32(image, at + index * 4);
}

bool hasSignature(PrByteView bytes) {
    if (bytes.data == nullptr || bytes.size < 4)
        return false;
    const uint8_t* b = bytes.data;
    bool little = b[0] == 'I' && b[1] == 'I' && b[2] == 42 && b[3] == 0;
    bool big = b[0] == 'M' && b[1] == 'M' && b[2] == 0 && b[3] == 42;
    return little || big;
}

bool isCompressionRead(uint32_t compression) {
    return compression == TiffCompression_None || compression == TiffCompression_Lzw ||
        compression == TiffCompression_Deflate || compression == TiffCompression_PackBits ||
        compression == TiffCompression_DeflateObsolete;
}

PrStatus readImage(PrByteView bytes, TiffImage* out) {
    *out = TiffImage{};
    if (!hasSignature(bytes) || bytes.size < 8)
        return PrStatus_InvalidData;
    TiffImage& image = *out;
    image.bytes = bytes;
    image.bigEndian = bytes.data[0] == 'M';
    image.samples = 1;
    image.bytesPerSample = 1;
    image.rowsPerStrip = 0xffffffffu;
    image.compression = TiffCompression_None;
    uint32_t ifd = read32(image, 4);
    uint32_t entries = read16(image, ifd);
    if (ifd < 8 || ifd > bytes.size || (bytes.size - ifd - 2) / kEntrySize < entries)
        return PrStatus_InvalidData;
    uint32_t photometric = 0xffffffffu;
    uint32_t extra = 0;
    uint32_t extraKind = 0;
    bool offsets = false;
    bool counts = false;
    uint32_t bitsAt = 0;
    uint32_t bitsCount = 0;
    TiffType bitsType = 0;
    for (uint32_t i = 0; i < entries; ++i) {
        uint32_t entry = ifd + 2 + i * kEntrySize;
        TiffTag tag = read16(image, entry);
        TiffType type = read16(image, entry + 2);
        uint32_t count = read32(image, entry + 4);
        uint32_t at = valuesAt(image, entry, type, count);
        uint32_t value = count != 0 && at != 0 ? valueAt(image, at, type, 0) : 0;
        switch (tag) {
            case TiffTag_ImageWidth:
                image.width = value;
                break;
            case TiffTag_ImageLength:
                image.height = value;
                break;
            case TiffTag_BitsPerSample:
                bitsAt = at;
                bitsCount = count;
                bitsType = type;
                break;
            case TiffTag_Compression:
                if (!isCompressionRead(value))
                    return PrStatus_NotSupported;
                image.compression = value;
                break;
            case TiffTag_Photometric:
                photometric = value;
                break;
            case TiffTag_StripOffsets:
                image.stripOffsets = count == 1 ? value : at;
                image.offsetType = type;
                image.stripCount = count;
                offsets = at != 0;
                break;
            case TiffTag_SamplesPerPixel:
                image.samples = value;
                break;
            case TiffTag_RowsPerStrip:
                image.rowsPerStrip = value;
                break;
            case TiffTag_StripByteCounts:
                image.stripCounts = count == 1 ? value : at;
                image.countType = type;
                counts = at != 0 && count == image.stripCount;
                break;
            case TiffTag_PlanarConfiguration:
                if (value != 1 && value != 2)
                    return PrStatus_NotSupported;
                image.planar = value == 2;
                break;
            case TiffTag_Predictor:
                // Floating-point differencing (Predictor 3) is for samples of floats, which the decoder does not read.
                if (value != 1 && value != 2)
                    return PrStatus_NotSupported;
                image.differenced = value == 2;
                break;
            case TiffTag_ExtraSamples:
                extra = count;
                extraKind = value;
                break;
            case TiffTag_SampleFormat:
                // Unsigned integers are the format's default. Signed integers and floats are not read.
                for (uint32_t s = 0; s < count && at != 0; ++s) {
                    if (valueAt(image, at, type, s) != 1)
                        return PrStatus_NotSupported;
                }
                break;
            default:
                break;
        }
    }
    if (image.width == 0 || image.height == 0 || image.rowsPerStrip == 0 || !offsets || !counts)
        return PrStatus_InvalidData;
    if (photometric > 2 || extra > 1)
        return PrStatus_NotSupported;
    image.gray = photometric != 2;
    image.whiteIsZero = photometric == 0;
    if (image.samples != (image.gray ? 1u : 3u) + extra)
        return PrStatus_NotSupported;
    if (bitsCount != 0 && bitsCount != image.samples)
        return PrStatus_InvalidData;
    for (uint32_t i = 0; i < bitsCount; ++i) {
        uint32_t bits = valueAt(image, bitsAt, bitsType, i);
        if (bits != 8 && bits != 16)
            return PrStatus_NotSupported;
        if (i != 0 && bits != image.bytesPerSample * 8)
            return PrStatus_NotSupported;
        image.bytesPerSample = bits / 8;
    }
    // A strip count of zero, or one that does not cover the rows of each plane, cannot hold the image.
    uint32_t strips = (image.height - 1) / image.rowsPerStrip + 1;
    if (image.stripCount / (image.planar ? image.samples : 1) < strips)
        return PrStatus_InvalidData;
    if (extra == 0)
        image.alpha = PrTiffAlpha_None;
    else if (extraKind == 1)
        image.alpha = PrTiffAlpha_Associated;
    else if (extraKind == 2)
        image.alpha = PrTiffAlpha_Unassociated;
    else
        image.alpha = PrTiffAlpha_Unspecified;
    return PrStatus_Ok;
}

// Reads codes of LZW, most significant bit first (TIFF 6.0 section 13).
struct LzwBits {
    PrByteView input;
    size_t at;
    uint32_t buffer;
    uint32_t count;
};

// Reads a code of `width` bits. Returns false at the end of the input.
bool lzwRead(LzwBits& bits, uint32_t width, uint32_t* code) {
    while (bits.count < width) {
        if (bits.at == bits.input.size)
            return false;
        bits.buffer = (bits.buffer << 8) | bits.input.data[bits.at++];
        bits.count += 8;
    }
    bits.count -= width;
    *code = (bits.buffer >> bits.count) & ((1u << width) - 1);
    return true;
}

// The codes of LZW that are not strings of the table, the first string that the table adds, and the table's size.
constexpr uint32_t kLzwClear = 256;
constexpr uint32_t kLzwEnd = 257;
constexpr uint32_t kLzwFirst = 258;
constexpr uint32_t kLzwCodes = 4096;

// Decodes a strip of LZW (TIFF 6.0 section 13) into exactly `size` bytes at `out`. Each string of the table is a run of
// the output: the string that a code adds is the previous code's string and the byte after it, which follow each other
// in the output. A code's width grows one code before the table fills its range, as TIFF writes it. Returns false for a
// code that the table does not hold yet, and for a strip of another size.
bool lzwDecode(PrByteView input, uint8_t* out, size_t size, uint32_t* offsets, uint32_t* lengths) {
    LzwBits bits{.input = input};
    size_t written = 0;
    uint32_t width = 9;
    uint32_t next = kLzwFirst;
    size_t previous = 0;            // the output offset of the previous code's string
    uint32_t previousLength = 0;    // and its length, zero after a clear
    uint32_t code = 0;
    while (lzwRead(bits, width, &code) && code != kLzwEnd) {
        if (code == kLzwClear) {
            width = 9;
            next = kLzwFirst;
            previousLength = 0;
            continue;
        }
        size_t from = 0;
        uint32_t length = 0;
        if (code < 256) {
            length = 1;
        } else if (code < next) {
            from = offsets[code];
            length = lengths[code];
        } else if (code == next && previousLength != 0) {
            // The string that this code adds: the previous string and its own first byte.
            from = previous;
            length = previousLength + 1;
        } else {
            return false;
        }
        if (size - written < length)
            return false;
        if (code < 256) {
            out[written] = uint8_t(code);
        } else {
            // The source ends before the destination begins, except for the string that this code adds, whose last byte
            // is its first.
            for (uint32_t i = 0; i < length; ++i)
                out[written + i] = out[from + i];
        }
        if (previousLength != 0 && next < kLzwCodes) {
            offsets[next] = uint32_t(previous);
            lengths[next] = previousLength + 1;
            ++next;
            if (next == (1u << width) - 1 && width < 12)
                ++width;
        }
        previous = written;
        previousLength = length;
        written += length;
    }
    return written == size;
}

// Decodes a strip of PackBits (TIFF 6.0 section 9) into exactly `size` bytes at `out`.
bool packBitsDecode(PrByteView input, uint8_t* out, size_t size) {
    size_t written = 0;
    size_t at = 0;
    while (at < input.size && written < size) {
        int8_t header = int8_t(input.data[at++]);
        if (header >= 0) {
            size_t length = size_t(header) + 1;
            if (input.size - at < length || size - written < length)
                return false;
            prMemCopy(out + written, input.data + at, length);
            at += length;
            written += length;
        } else if (header != -128) {
            size_t length = size_t(1 - header);
            if (at == input.size || size - written < length)
                return false;
            prMemFill(out + written, input.data[at++], length);
            written += length;
        }
    }
    return written == size;
}

// Decodes a strip of Deflate, framed as zlib (rfc 1950), into exactly `size` bytes at `out`. The checksum is not read.
bool deflateDecode(PrDeflateDecoder* decoder, PrByteView input, uint8_t* out, size_t size) {
    if (input.size < 2 || (input.data[0] & 0x0f) != 8 || (input.data[0] * 256u + input.data[1]) % 31 != 0 ||
            (input.data[1] & 0x20) != 0)
        return false;
    prDeflateDecoderReset(decoder);
    PrDeflateRead read{};
    PrByteView stream{input.data + 2, input.size - 2};
    PrStatus status = prDeflateDecoderRead(decoder, stream, true, out, size, &read);
    return status == PrStatus_Ok && read.written == size;
}

// Adds to each sample of a row the sample `stride` samples before it, which undoes the horizontal differencing of
// Predictor 2 (TIFF 6.0 section 14). Samples of 16 bits are in the file's byte order.
void undifference(const TiffImage& image, uint8_t* row, uint32_t samplesInRow, uint32_t stride) {
    if (image.bytesPerSample == 1) {
        for (uint32_t i = stride; i < samplesInRow; ++i)
            row[i] = uint8_t(row[i] + row[i - stride]);
        return;
    }
    for (uint32_t i = stride; i < samplesInRow; ++i) {
        uint8_t* at = row + size_t(i) * 2;
        uint8_t* before = at - size_t(stride) * 2;
        uint16_t value = image.bigEndian ? prMemReadBeU16(at) : prMemReadLeU16(at);
        uint16_t left = image.bigEndian ? prMemReadBeU16(before) : prMemReadLeU16(before);
        value = uint16_t(value + left);
        at[image.bigEndian ? 1 : 0] = uint8_t(value);
        at[image.bigEndian ? 0 : 1] = uint8_t(value >> 8);
    }
}

// Returns a sample as 8 bits: an 8-bit sample as it is, and a 16-bit one in the file's byte order, rounded to the
// nearest of 8 bits.
uint8_t sampleAt(const TiffImage& image, const uint8_t* samples, size_t index) {
    if (image.bytesPerSample == 1)
        return samples[index];
    const uint8_t* at = samples + index * 2;
    uint32_t value = image.bigEndian ? prMemReadBeU16(at) : prMemReadLeU16(at);
    return uint8_t((value * 255 + 32767) / 65535);
}

// What a decode holds: a strip's samples as the file stores them, and the decoders' state.
struct TiffStrips {
    uint8_t* strip;
    size_t stripBytes;              // the bytes of the largest strip
    uint32_t* lzwOffsets;           // by LZW code
    uint32_t* lzwLengths;           // by LZW code
    PrDeflateDecoder* deflate;
};

// Returns the bytes that one strip of the image holds at most, as the file stores them.
size_t stripBytesOf(const TiffImage& image) {
    uint32_t rows = image.height < image.rowsPerStrip ? image.height : image.rowsPerStrip;
    size_t samplesInRow = size_t(image.width) * (image.planar ? 1 : image.samples);
    return samplesInRow * image.bytesPerSample * rows;
}

// Decodes strip `index`, of `size` bytes, into the strip buffer.
bool decodeStrip(const TiffImage& image, TiffStrips& strips, uint32_t index, size_t size) {
    uint32_t offset = image.stripCount == 1 ? image.stripOffsets : valueAt(image, image.stripOffsets, image.offsetType, index);
    uint32_t count = image.stripCount == 1 ? image.stripCounts : valueAt(image, image.stripCounts, image.countType, index);
    if (offset > image.bytes.size || image.bytes.size - offset < count)
        return false;
    PrByteView input{image.bytes.data + offset, count};
    switch (image.compression) {
        case TiffCompression_None:
            if (count < size)
                return false;
            prMemCopy(strips.strip, input.data, size);
            return true;
        case TiffCompression_Lzw:
            if (strips.lzwOffsets == nullptr) {
                strips.lzwOffsets = static_cast<uint32_t*>(prMemoryAlloc(kLzwCodes * sizeof(uint32_t)));
                strips.lzwLengths = static_cast<uint32_t*>(prMemoryAlloc(kLzwCodes * sizeof(uint32_t)));
            }
            return lzwDecode(input, strips.strip, size, strips.lzwOffsets, strips.lzwLengths);
        case TiffCompression_PackBits:
            return packBitsDecode(input, strips.strip, size);
        default:
            if (strips.deflate == nullptr)
                strips.deflate = prDeflateDecoderCreate();
            return deflateDecode(strips.deflate, input, strips.strip, size);
    }
}

// Decodes the image into `pixels`, 8-bit samples interleaved, `pixelsSize` bytes.
bool decodeImage(const TiffImage& image, uint8_t* pixels, size_t pixelsSize) {
    size_t rowBytes = size_t(image.width) * image.samples;
    if (pixelsSize != rowBytes * image.height)
        return false;
    TiffStrips strips{.stripBytes = stripBytesOf(image)};
    strips.strip = static_cast<uint8_t*>(prMemoryAlloc(strips.stripBytes));
    uint32_t stripsInPlane = (image.height - 1) / image.rowsPerStrip + 1;
    uint32_t planes = image.planar ? image.samples : 1;
    uint32_t samplesInRow = image.width * (image.planar ? 1 : image.samples);
    uint32_t stride = image.planar ? 1 : image.samples;
    size_t fileRowBytes = size_t(samplesInRow) * image.bytesPerSample;
    bool ok = true;
    for (uint32_t plane = 0; plane < planes && ok; ++plane) {
        for (uint32_t strip = 0; strip < stripsInPlane && ok; ++strip) {
            uint32_t row = strip * image.rowsPerStrip;
            uint32_t rows = image.height - row < image.rowsPerStrip ? image.height - row : image.rowsPerStrip;
            ok = decodeStrip(image, strips, plane * stripsInPlane + strip, fileRowBytes * rows);
            for (uint32_t r = 0; r < rows && ok; ++r) {
                uint8_t* source = strips.strip + fileRowBytes * r;
                if (image.differenced)
                    undifference(image, source, samplesInRow, stride);
                uint8_t* target = pixels + rowBytes * (row + r);
                if (!image.planar && image.bytesPerSample == 1) {
                    prMemCopy(target, source, rowBytes);
                    continue;
                }
                for (uint32_t x = 0; x < samplesInRow; ++x) {
                    size_t to = image.planar ? size_t(x) * image.samples + plane : x;
                    target[to] = sampleAt(image, source, x);
                }
            }
        }
    }
    prMemoryFree(strips.strip);
    prMemoryFree(strips.lzwOffsets);
    prMemoryFree(strips.lzwLengths);
    prDeflateDecoderDestroy(strips.deflate);
    if (!ok)
        return false;
    if (image.whiteIsZero) {
        for (size_t i = 0; i < pixelsSize; i += image.samples)
            pixels[i] = uint8_t(255 - pixels[i]);
    }
    return true;
}

} // namespace

// A TIFF image open for reading. The scratch pixels hold the decoded image, tightly packed, before it is copied out.
struct TiffDecoder {
    PrTiffInfo info;
    TiffImage image;
    uint8_t* scratch;
    size_t rowBytes;
    size_t pixelsSize;
};

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrTiffDecoder : TiffDecoder {};

bool prTiffHasSignature(PrByteView bytes) {
    return hasSignature(bytes);
}

PrTiffLimits prTiffLimitsDefault(void) {
    return PrTiffLimits{
        .pixels = 64u * 1024u * 1024u,
        .workingBytes = 512u * 1024u * 1024u,
        .outputBytes = 512u * 1024u * 1024u,
        .work = 1000000000u,
    };
}

PrStatus prTiffDecoderCreate(PrByteView bytes, const PrTiffLimits* PR_NULLABLE limits, uint64_t held,
        PrTiffDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PR_ASSERT(bytes.data != nullptr || bytes.size == 0);
    PR_ASSERT(held >= bytes.size);
    const PrTiffLimits budget = limits != nullptr ? *limits : prTiffLimitsDefault();
    if (!hasSignature(bytes))
        return PrStatus_NotSupported;
    if (budget.work == 0)
        return PrStatus_Limit;
    TiffImage image{};
    PrStatus status = readImage(bytes, &image);
    if (status != PrStatus_Ok)
        return status;
    const uint64_t pixels = uint64_t(image.width) * image.height;
    const uint64_t output = pixels * image.samples;
    // The decoder holds the pixels, one strip as the file stores it, and the table of LZW.
    const uint64_t strip = uint64_t(image.width) * image.samples * image.bytesPerSample *
        (image.height < image.rowsPerStrip ? image.height : image.rowsPerStrip);
    const uint64_t working = held + sizeof(PrTiffDecoder) + output + strip + 2 * kLzwCodes * sizeof(uint32_t);
    if (pixels > budget.pixels || pixels > budget.work || output > budget.outputBytes || working > budget.workingBytes)
        return PrStatus_Limit;
    PrTiffDecoder* decoder = allocZeroed<PrTiffDecoder>();
    decoder->info = PrTiffInfo{
        .extent = PrUVec2{image.width, image.height},
        .channels = image.samples,
        .gray = image.gray,
        .alpha = image.alpha,
        .workingBytes = working,
    };
    decoder->image = image;
    decoder->rowBytes = size_t(image.width) * image.samples;
    decoder->pixelsSize = decoder->rowBytes * image.height;
    decoder->scratch = static_cast<uint8_t*>(prMemoryAlloc(decoder->pixelsSize));
    *out = decoder;
    return PrStatus_Ok;
}

void prTiffDecoderDestroy(PrTiffDecoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    prMemoryFree(decoder->scratch);
    prMemoryFree(decoder);
}

const PrTiffInfo* prTiffDecoderInfo(const PrTiffDecoder* decoder) {
    return &decoder->info;
}

PrStatus prTiffDecoderRead(PrTiffDecoder* decoder, PrPixels output) {
    PR_ASSERT(output.extent.x == decoder->info.extent.x && output.extent.y == decoder->info.extent.y);
    PR_ASSERT(output.stride >= decoder->rowBytes);
    if (!decodeImage(decoder->image, decoder->scratch, decoder->pixelsSize))
        return PrStatus_InvalidData;
    for (uint32_t row = 0; row < output.extent.y; ++row) {
        prMemCopy(output.data + size_t(row) * output.stride, decoder->scratch + size_t(row) * decoder->rowBytes,
            decoder->rowBytes);
    }
    return PrStatus_Ok;
}

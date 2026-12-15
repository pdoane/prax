#include "tools/suite/av1/av1_case.h"

#include "pr/file.h"
#include "pr/mem.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"

using namespace harness;

namespace av1_case {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// MD5 (RFC 1321)

// An MD5 digest in progress: its state, the bytes given so far, and the block that they fill.
struct Md5 {
    uint32_t state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    uint64_t length = 0;            // in bytes
    uint8_t block[64] = {};
};

constexpr uint32_t kMd5Shifts[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15,
    21,
};

// The integer part of 2^32 times the absolute value of the sine of each index, from one, in radians (RFC 1321, 3.4).
constexpr uint32_t kMd5Sines[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8,
    0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
    0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87,
    0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039,
    0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
    0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb,
    0xeb86d391,
};

void md5Block(Md5* md5) {
    uint32_t words[16];
    for (uint32_t i = 0; i < 16; ++i) {
        const uint8_t* bytes = md5->block + i * 4;
        words[i] = uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
    }
    uint32_t a = md5->state[0];
    uint32_t b = md5->state[1];
    uint32_t c = md5->state[2];
    uint32_t d = md5->state[3];
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t f = 0;
        uint32_t g = 0;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) % 16;
        }
        const uint32_t sum = a + f + kMd5Sines[i] + words[g];
        a = d;
        d = c;
        c = b;
        b += sum << kMd5Shifts[i] | sum >> (32 - kMd5Shifts[i]);
    }
    md5->state[0] += a;
    md5->state[1] += b;
    md5->state[2] += c;
    md5->state[3] += d;
}

void md5Add(Md5* md5, const uint8_t* bytes, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        md5->block[md5->length % 64] = bytes[i];
        md5->length += 1;
        if (md5->length % 64 == 0)
            md5Block(md5);
    }
}

// Appends the digest of what `md5` was given, in lowercase hexadecimal, to `out`.
void md5Finish(Md5* md5, PrTextBuffer* out) {
    const uint64_t bits = md5->length * 8;
    const uint8_t pad = 0x80;
    md5Add(md5, &pad, 1);
    const uint8_t zero = 0;
    while (md5->length % 64 != 56)
        md5Add(md5, &zero, 1);
    for (uint32_t i = 0; i < 8; ++i) {
        const uint8_t byte = uint8_t(bits >> (8 * i));
        md5Add(md5, &byte, 1);
    }
    for (uint32_t i = 0; i < 16; ++i)
        harnessAppendFormat(out, "%02x", (md5->state[i / 4] >> (8 * (i % 4))) & 0xff);
}

// The types of the OBUs that a case reads (AV1 6.2.2).
constexpr uint32_t kObuSequenceHeader = 1;

// Returns the sequence header OBU of `unit`, a temporal unit in the low overhead bitstream format (AV1 5.2), or an
// empty view if it has none or its OBUs do not parse.
PrByteView sequenceHeaderOf(PrByteView unit) {
    size_t at = 0;
    while (at < unit.size) {
        const size_t start = at;
        const uint8_t header = unit.data[at++];
        const uint32_t type = (header >> 3) & 0xf;
        const bool extension = (header & 0x4) != 0;
        const bool hasSize = (header & 0x2) != 0;
        at += extension ? 1 : 0;
        uint64_t size = unit.size - (at < unit.size ? at : unit.size);
        if (hasSize) {
            size = 0;
            for (uint32_t i = 0; i < 8; ++i) {
                if (at >= unit.size)
                    return {};
                const uint8_t byte = unit.data[at++];
                size |= uint64_t(byte & 0x7f) << (7 * i);
                if ((byte & 0x80) == 0)
                    break;
            }
        }
        if (at > unit.size || size > unit.size - at)
            return {};
        at += size;
        if (type == kObuSequenceHeader)
            return {unit.data + start, at - start};
    }
    return {};
}

void pictureFromPrax(const PrAv1Picture& from, Picture* out) {
    out->extent = from.extent;
    out->bitDepth = from.color.bitDepth;
    out->monochrome = from.color.monochrome;
    out->subsampling = {from.color.subsamplingX, from.color.subsamplingY};
    out->planeCount = from.color.planeCount;
    for (uint32_t p = 0; p < out->planeCount; ++p) {
        const PrAv1Plane& plane = from.planes[p];
        out->extents[p] = plane.extent;
        out->planes[p].resize(plane.extent.x * plane.extent.y);
        for (uint32_t y = 0; y < plane.extent.y; ++y) {
            const uint8_t* row = plane.bytes + y * plane.stride;
            uint16_t* to = out->planes[p].data() + size_t(y) * plane.extent.x;
            if (from.sampleBytes == 1) {
                for (uint32_t x = 0; x < plane.extent.x; ++x)
                    to[x] = row[x];
            } else {
                prMemCopy(to, row, plane.extent.x * sizeof(uint16_t));
            }
        }
    }
}

bool isIvf(PrStringView path) {
    return path.size >= 4 && PrStringView(path.data + path.size - 4, 4) == ".ivf";
}

uint32_t readLe32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}

// Reads the frames of an IVF file: a 32-byte header that gives its own size, then each frame's size and timestamp in 12
// bytes before its bytes. Returns false if the file is not IVF or ends inside a frame.
bool ivfFrames(PrByteView file, Array<PrByteView>* out) {
    if (file.size < 32 || PrStringView(reinterpret_cast<const char*>(file.data), 4) != "DKIF")
        return false;
    size_t at = uint32_t(file.data[6]) | uint32_t(file.data[7]) << 8;
    while (at < file.size) {
        if (file.size - at < 12)
            return false;
        const uint32_t size = readLe32(file.data + at);
        at += 12;
        if (size > file.size - at)
            return false;
        out->push({file.data + at, size});
        at += size;
    }
    return true;
}

// Returns true if image `index` of the HEIF is coded in AV1.
bool isAv1Image(const PrHeif* heif, uint32_t index) {
    return prHeifImage(heif, index)->type == PR_ISOBMFF_TYPE("av01");
}

// Reads the file at `path`, and appends the IDs of its cases to `ids`.
PrStatus readIds(const char* path, Array<uint32_t>* ids) {
    Source source;
    PrStatus status = PrStatus_Ok;
    if (!harnessReadFile(&source.bytes, path)) {
        status = PrStatus_Io;
    } else if (isIvf(path)) {
        if (!ivfFrames(PrByteView{reinterpret_cast<const uint8_t*>(source.bytes.data), source.bytes.size},
                &source.units))
            status = PrStatus_InvalidData;
        for (uint32_t i = 0; i < source.units.count(); ++i)
            ids->push(i);
    } else {
        const PrBlob* file = prBlobCopy({reinterpret_cast<const uint8_t*>(source.bytes.data), source.bytes.size});
        status = prHeifCreate(file, nullptr, &source.heif);
        prBlobRelease(file);
        for (uint32_t i = 0; status == PrStatus_Ok && i < prHeifImageCount(source.heif); ++i) {
            if (isAv1Image(source.heif, i))
                ids->push(prHeifImage(source.heif, i)->item);
        }
    }
    sourceReset(&source);
    return status;
}

} // namespace

const char* PR_NONNULL const kPlaneNames[3] = {"Y", "U", "V"};

// The extent of a chroma plane of a luma plane of `extent`, subsampled by `subsampling` (AV1 7.2), which rounds up.
PrUVec2 chromaExtent(PrUVec2 extent, PrUVec2 subsampling) {
    return {(extent.x + subsampling.x) >> subsampling.x, (extent.y + subsampling.y) >> subsampling.y};
}

void appendMd5(const Picture& picture, PrTextBuffer* out) {
    Md5 md5;
    const uint32_t bytesPerSample = picture.bitDepth > 8 ? 2 : 1;
    for (uint32_t p = 0; p < 3; ++p) {
        const PrUVec2 extent = p < picture.planeCount ? picture.extents[p] : chromaExtent(picture.extent, {1, 1});
        const uint16_t middle = uint16_t(1u << (picture.bitDepth - 1));
        for (uint32_t y = 0; y < extent.y; ++y) {
            for (uint32_t x = 0; x < extent.x; ++x) {
                const uint16_t sample = p < picture.planeCount ? picture.planes[p][y * extent.x + x] : middle;
                const uint8_t bytes[2] = {uint8_t(sample), uint8_t(sample >> 8)};
                md5Add(&md5, bytes, bytesPerSample);
            }
        }
    }
    md5Finish(&md5, out);
}

bool dumpPlanes(const Picture& picture, PrStringView directory, const char* decoder, PrTextBuffer* out) {
    for (uint32_t p = 0; p < picture.planeCount; ++p) {
        PrTextBuffer path = {};
        harnessAppendFormat(&path, "%.*s/%s.%s.pgm", int(directory.size), directory.data, decoder, kPlaneNames[p]);
        // A PGM file of more than 8 bits holds each sample in two bytes, the most significant first (Netpbm, pgm(5)).
        const PrUVec2 extent = picture.extents[p];
        PrTextBuffer file = {};
        harnessAppendFormat(&file, "P5\n%u %u\n%u\n", extent.x, extent.y, (1u << picture.bitDepth) - 1);
        for (uint32_t i = 0; i < picture.planes[p].count(); ++i) {
            const uint16_t sample = picture.planes[p][i];
            if (picture.bitDepth > 8)
                prTextBufferAppendChar(&file, char(sample >> 8));
            prTextBufferAppendChar(&file, char(sample));
        }
        const bool written = prFileWrite(systemFiles(), prTextBufferView(&path),
            PrByteView{reinterpret_cast<const uint8_t*>(file.data), file.size});
        if (written) {
            if (out->size > 0)
                prTextBufferAppend(out, ", ");
            harnessWriteString(out, prTextBufferView(&path));
        }
        prTextBufferReset(&file);
        prTextBufferReset(&path);
        if (!written)
            return false;
    }
    return true;
}

void sourceReset(Source* source) {
    prBlobRelease(source->data);
    prHeifDestroy(source->heif);
    prTextBufferReset(&source->bytes);
    *source = Source{};
}

PrStatus sourceRead(const char* path, uint32_t id, Source* out) {
    if (!harnessReadFile(&out->bytes, path))
        return PrStatus_Io;
    const PrByteView file = {reinterpret_cast<const uint8_t*>(out->bytes.data), out->bytes.size};
    if (isIvf(path)) {
        out->vector = true;
        Array<PrByteView> frames;
        if (!ivfFrames(file, &frames))
            return PrStatus_InvalidData;
        if (id >= frames.count())
            return PrStatus_NotFound;
        for (uint32_t i = 0; i <= id; ++i)
            out->units.push(frames[i]);
        if (sequenceHeaderOf(frames[id]).size == 0)
            out->config = sequenceHeaderOf(frames[0]);
        return PrStatus_Ok;
    }
    const PrBlob* blob = prBlobCopy(file);
    const PrStatus status = prHeifCreate(blob, nullptr, &out->heif);
    prBlobRelease(blob);
    if (status != PrStatus_Ok)
        return status;
    for (uint32_t i = 0; i < prHeifImageCount(out->heif); ++i) {
        const PrHeifImage* image = prHeifImage(out->heif, i);
        if (image->item != id || !isAv1Image(out->heif, i))
            continue;
        PrAv1Config config = {};
        if (image->configType == PR_ISOBMFF_TYPE("av1C") && prAv1ConfigRead(image->config, &config))
            out->config = config.obus;
        const PrStatus read = prHeifImageData(out->heif, i, &out->data);
        if (read != PrStatus_Ok)
            return read;
        out->units.push(prBlobBytes(out->data));
        return PrStatus_Ok;
    }
    return PrStatus_NotFound;
}

PrStatus decode(const Source& source, Picture* out) {
    PrAv1Decoder* decoder = prAv1DecoderCreate(nullptr);
    PrAv1Picture picture = {};
    const PrStatus status = prAv1DecoderDecode(decoder, source.config, source.units.last(), 0, &picture);
    if (status == PrStatus_Ok)
        pictureFromPrax(picture, out);
    prAv1DecoderDestroy(decoder);
    return status;
}

void writeIds(int count, char** paths) {
    for (int i = 0; i < count; ++i) {
        PrTextBuffer line = {};
        Array<uint32_t> ids;
        const PrStatus status = readIds(paths[i], &ids);
        if (status != PrStatus_Ok) {
            prTextBufferAppend(&line, "{\"error\": ");
            harnessWriteString(&line, prStatusName(status));
        } else {
            prTextBufferAppend(&line, "{\"ids\": [");
            for (uint32_t j = 0; j < ids.count(); ++j)
                harnessAppendFormat(&line, "%s%u", j > 0 ? ", " : "", ids[j]);
            prTextBufferAppend(&line, "]");
        }
        prTextBufferAppend(&line, "}");
        harnessWriteLine(prTextBufferView(&line));
        prTextBufferReset(&line);
    }
}

uint32_t parseId(const char* text) {
    uint32_t value = 0;
    for (const char* c = text; *c >= '0' && *c <= '9'; ++c)
        value = value * 10 + uint32_t(*c - '0');
    return value;
}

} // namespace av1_case

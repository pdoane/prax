// The av1 harness, which tools/suite/av1.py drives: lib/av1's decoder beside dav1d, over the AV1 images of AVIF files
// and the frames of AV1 test vectors in IVF files.
//
// A case is a file and an ID: an AV1 image item's ID in an AVIF file, or a frame's index, from zero, in an IVF file.
//
// `av1_compare --list <path>...` writes a line of JSON for each file: {"ids": [the IDs of its cases]}, or {"error": the
// status that reading it failed with}.
//
// `av1_compare <path> <id> [<path> <id>...]` decodes each case with both decoders and writes a line of JSON for each:
//
//   {"status": the name of lib/av1's status, or empty for Ok, "reference": whether dav1d decodes the case, "frame":
//    the frame type that dav1d decodes, "extent": dav1d's extent, "differs": the first way in which the two pictures
//    differ, or empty, "compared": the samples compared, "differ": those that differ, "largest": the largest
//    difference of one, and for a frame of a test vector, "md5" and "referenceMd5": the MD5 of each decoder's picture,
//    as libaom's tests compute it, or empty if the decoder refuses the frame}
//
// `av1_compare --dump <directory> <path> <id>` writes each plane that each decoder decodes for the case to the
// directory as a PGM file, named for the decoder and the plane, as prax.Y.pgm or dav1d.U.pgm, and writes the case's
// line.
//
// lib/av1 decodes the temporal unit of the case alone, with the configuration OBUs that the file carries beside it: an
// AVIF image's av1C, or the sequence header of a vector's first temporal unit if the frame's unit has none. dav1d
// decodes an AVIF image's item data alone, which holds its sequence header as an AV1 sync sample does (AV1 Image File
// Format, 2.1), and every temporal unit of a vector up to the case's, as a player does. It decodes operating point 0 on
// one thread, applies film grain, and outputs every spatial layer, of which the case's picture is the first that its
// unit shows, as lib/av1's is.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/heif.h"
#include "pr/mem.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "dav1d/dav1d.h"
#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;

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

// ---------------------------------------------------------------------------------------------------------------------
// Pictures

const char* const kPlaneNames[3] = {"Y", "U", "V"};

// A decoded picture, in the form that both decoders' pictures are compared in: planes of packed rows of samples.
struct Picture {
    PrUVec2 extent = {};            // of the luma plane
    uint8_t bitDepth = 0;
    bool monochrome = false;
    PrUVec2 subsampling = {};
    uint32_t planeCount = 0;
    PrUVec2 extents[3] = {};
    Array<uint16_t> planes[3];
    const char* frame = "";         // dav1d's frame type
};

void pictureFromPrax(const PrAv1Picture& from, Picture* out) {
    out->extent = from.extent;
    out->bitDepth = from.bitDepth;
    out->monochrome = from.monochrome;
    out->subsampling = from.subsampling;
    out->planeCount = from.monochrome ? 1 : 3;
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

// The extent of a chroma plane of a luma plane of `extent`, subsampled by `subsampling` (AV1 7.2), which rounds up.
PrUVec2 chromaExtent(PrUVec2 extent, PrUVec2 subsampling) {
    return {(extent.x + subsampling.x) >> subsampling.x, (extent.y + subsampling.y) >> subsampling.y};
}

const char* frameTypeName(Dav1dFrameType type) {
    switch (type) {
        case DAV1D_FRAME_TYPE_KEY:
            return "key";
        case DAV1D_FRAME_TYPE_INTER:
            return "inter";
        case DAV1D_FRAME_TYPE_INTRA:
            return "intra";
        case DAV1D_FRAME_TYPE_SWITCH:
            return "switch";
    }
    return "";
}

void pictureFromDav1d(const Dav1dPicture& from, Picture* out) {
    out->extent = {uint32_t(from.p.w), uint32_t(from.p.h)};
    out->bitDepth = uint8_t(from.p.bpc);
    out->monochrome = from.p.layout == DAV1D_PIXEL_LAYOUT_I400;
    // A monochrome sequence's subsampling is 1 by 1 (AV1 6.4.2).
    const bool horizontal = from.p.layout != DAV1D_PIXEL_LAYOUT_I444;
    const bool vertical = from.p.layout == DAV1D_PIXEL_LAYOUT_I420 || from.p.layout == DAV1D_PIXEL_LAYOUT_I400;
    out->subsampling = {horizontal ? 1u : 0u, vertical ? 1u : 0u};
    out->planeCount = out->monochrome ? 1 : 3;
    out->frame = from.frame_hdr != nullptr ? frameTypeName(from.frame_hdr->frame_type) : "";
    for (uint32_t p = 0; p < out->planeCount; ++p) {
        const PrUVec2 extent = p == 0 ? out->extent : chromaExtent(out->extent, out->subsampling);
        out->extents[p] = extent;
        out->planes[p].resize(extent.x * extent.y);
        const uint8_t* rows = static_cast<const uint8_t*>(from.data[p]);
        const ptrdiff_t stride = from.stride[p == 0 ? 0 : 1];
        for (uint32_t y = 0; y < extent.y; ++y) {
            const uint8_t* row = rows + ptrdiff_t(y) * stride;
            uint16_t* samples = out->planes[p].data() + size_t(y) * extent.x;
            if (out->bitDepth == 8) {
                for (uint32_t x = 0; x < extent.x; ++x)
                    samples[x] = row[x];
            } else {
                prMemCopy(samples, row, extent.x * sizeof(uint16_t));
            }
        }
    }
}

// Appends the MD5 of the picture to `out`, as libaom's tests compute a frame's (test/md5_helper.h): the rows of Y, U
// and V at the shown extent, each sample one byte at 8 bits and two, little-endian, above. libaom gives a monochrome
// frame chroma planes of the middle value, at the extent of 4:2:0, and hashes them too.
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

// How two pictures differ. `differs` describes the first difference, or is empty if there is none. The counts are of
// the samples of the planes, which are compared if the pictures' shapes agree.
struct Comparison {
    PrTextBuffer differs = {};
    uint64_t compared = 0;
    uint64_t differ = 0;
    uint32_t largest = 0;
};

void compare(const Picture& prax, const Picture& reference, Comparison* out) {
    if (prax.extent.x != reference.extent.x || prax.extent.y != reference.extent.y) {
        harnessAppendFormat(&out->differs, "extent %ux%u, dav1d's %ux%u", prax.extent.x, prax.extent.y,
            reference.extent.x, reference.extent.y);
        return;
    }
    if (prax.bitDepth != reference.bitDepth) {
        harnessAppendFormat(&out->differs, "bit depth %u, dav1d's %u", prax.bitDepth, reference.bitDepth);
        return;
    }
    if (prax.monochrome != reference.monochrome || prax.subsampling.x != reference.subsampling.x ||
            prax.subsampling.y != reference.subsampling.y) {
        harnessAppendFormat(&out->differs, "%s subsampling %u,%u, dav1d's %s %u,%u",
            prax.monochrome ? "monochrome" : "color", prax.subsampling.x, prax.subsampling.y,
            reference.monochrome ? "monochrome" : "color", reference.subsampling.x, reference.subsampling.y);
        return;
    }
    for (uint32_t p = 0; p < prax.planeCount; ++p) {
        if (prax.extents[p].x != reference.extents[p].x || prax.extents[p].y != reference.extents[p].y) {
            harnessAppendFormat(&out->differs, "plane %s extent %ux%u, dav1d's %ux%u", kPlaneNames[p],
                prax.extents[p].x, prax.extents[p].y, reference.extents[p].x, reference.extents[p].y);
            return;
        }
    }
    for (uint32_t p = 0; p < prax.planeCount; ++p) {
        const uint32_t width = prax.extents[p].x;
        for (uint32_t i = 0; i < prax.planes[p].count(); ++i) {
            const uint32_t a = prax.planes[p][i];
            const uint32_t b = reference.planes[p][i];
            const uint32_t delta = a > b ? a - b : b - a;
            out->compared += 1;
            if (delta == 0)
                continue;
            if (out->differ == 0)
                harnessAppendFormat(&out->differs, "plane %s at (%u, %u): %u, dav1d's %u", kPlaneNames[p],
                    i % width, i / width, a, b);
            out->differ += 1;
            out->largest = delta > out->largest ? delta : out->largest;
        }
    }
}

// Writes the planes of the picture to `directory` as PGM files named for `decoder`, and appends each path to `out`.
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
        const bool written = prFileWrite(prTextBufferView(&path),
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

// ---------------------------------------------------------------------------------------------------------------------
// Sources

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

// What a case decodes: the temporal units that dav1d decodes in order, the last of which lib/av1 decodes with the
// configuration OBUs. The views are of the file's bytes, or of the HEIF that it holds.
struct Source {
    PrTextBuffer bytes = {};
    PrHeif* heif = nullptr;
    const PrBlob* data = nullptr;
    Array<PrByteView> units;
    PrByteView config = {};
    bool vector = false;
};

void sourceReset(Source* source) {
    prBlobRelease(source->data);
    prHeifDestroy(source->heif);
    prTextBufferReset(&source->bytes);
    *source = Source{};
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

// Reads case `id` of the file at `path` into `out`.
PrStatus readSource(const char* path, uint32_t id, Source* out) {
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

// ---------------------------------------------------------------------------------------------------------------------
// Decoding

PrStatus praxDecode(const Source& source, Picture* out) {
    PrAv1Decoder* decoder = prAv1DecoderCreate(nullptr);
    PrAv1Picture picture = {};
    const PrStatus status = prAv1DecoderDecode(decoder, source.config, source.units.last(), 0, &picture);
    if (status == PrStatus_Ok)
        pictureFromPrax(picture, out);
    prAv1DecoderDestroy(decoder);
    return status;
}

// Decodes the source's units in order with dav1d, and writes the first picture that the last one shows. Returns false
// if dav1d refuses a unit or the last shows no picture.
bool referenceDecode(const Source& source, Picture* out) {
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = 1;
    settings.max_frame_delay = 1;
    settings.apply_grain = 1;
    settings.operating_point = 0;
    settings.all_layers = 1;
    Dav1dContext* context = nullptr;
    if (dav1d_open(&context, &settings) != 0)
        return false;
    bool decoded = false;
    bool failed = false;
    for (uint32_t i = 0; i < source.units.count() && !failed; ++i) {
        const PrByteView unit = source.units[i];
        Dav1dData data = {};
        uint8_t* bytes = dav1d_data_create(&data, unit.size);
        if (bytes == nullptr)
            break;
        prMemCopy(bytes, unit.data, unit.size);
        const bool last = i + 1 == source.units.count();
        // dav1d takes the unit in pieces, and asks for its pictures to be taken before it takes more. Every picture of
        // the unit is taken, so that the next unit's pictures follow.
        while (!failed) {
            if (data.sz > 0) {
                const int sent = dav1d_send_data(context, &data);
                failed = sent != 0 && sent != DAV1D_ERR(EAGAIN);
                if (failed)
                    break;
            }
            Dav1dPicture picture = {};
            const int taken = dav1d_get_picture(context, &picture);
            if (taken == 0) {
                if (last && !decoded) {
                    pictureFromDav1d(picture, out);
                    decoded = true;
                }
                dav1d_picture_unref(&picture);
            } else if (taken != DAV1D_ERR(EAGAIN)) {
                failed = true;
            } else if (data.sz == 0) {
                break;
            }
        }
        dav1d_data_unref(&data);
    }
    dav1d_close(&context);
    return decoded;
}

// Decodes case `id` of the file at `path` with both decoders and writes its line. With a `dump` directory, also writes
// each decoder's planes there.
void run(const char* path, uint32_t id, PrStringView dump) {
    PrTextBuffer line = {};
    Source source;
    const PrStatus read = readSource(path, id, &source);
    Picture prax;
    Picture reference;
    PrStatus status = read;
    bool decoded = false;
    if (read == PrStatus_Ok) {
        status = praxDecode(source, &prax);
        decoded = referenceDecode(source, &reference);
    }
    Comparison comparison;
    if (status == PrStatus_Ok && decoded)
        compare(prax, reference, &comparison);
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, status == PrStatus_Ok ? PrStringView("") : prStatusName(status));
    harnessAppendFormat(&line, ", \"reference\": %s, \"frame\": \"%s\", \"extent\": \"%ux%u\", \"differs\": ",
        decoded ? "true" : "false", reference.frame, reference.extent.x, reference.extent.y);
    harnessWriteString(&line, prTextBufferView(&comparison.differs));
    harnessAppendFormat(&line, ", \"compared\": %llu, \"differ\": %llu, \"largest\": %u",
        static_cast<unsigned long long>(comparison.compared), static_cast<unsigned long long>(comparison.differ),
        comparison.largest);
    if (source.vector) {
        prTextBufferAppend(&line, ", \"md5\": \"");
        if (status == PrStatus_Ok)
            appendMd5(prax, &line);
        prTextBufferAppend(&line, "\", \"referenceMd5\": \"");
        if (decoded)
            appendMd5(reference, &line);
        prTextBufferAppend(&line, "\"");
    }
    if (dump.size > 0) {
        PrTextBuffer written = {};
        prFileCreateDirectory(dump);
        if (status == PrStatus_Ok)
            dumpPlanes(prax, dump, "prax", &written);
        if (decoded)
            dumpPlanes(reference, dump, "dav1d", &written);
        prTextBufferAppend(&line, ", \"dumped\": [");
        prTextBufferAppend(&line, prTextBufferView(&written));
        prTextBufferAppend(&line, "]");
        prTextBufferReset(&written);
    }
    prTextBufferAppend(&line, "}");
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&comparison.differs);
    prTextBufferReset(&line);
    sourceReset(&source);
}

// Writes the line of the IDs of each file's cases.
void list(int count, char** paths) {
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

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && PrStringView(argv[1]) == "--list") {
        list(argc - 2, argv + 2);
        return 0;
    }
    if (argc == 5 && PrStringView(argv[1]) == "--dump") {
        run(argv[3], parseId(argv[4]), argv[2]);
        return 0;
    }
    for (int i = 1; i + 1 < argc; i += 2)
        run(argv[i], parseId(argv[i + 1]), "");
    return 0;
}

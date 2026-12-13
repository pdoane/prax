// avif_compare: lib/image's AVIF codec (tools/suite/avif/avif_image.h) beside libavif over AVIF files, which the avif
// comparison drives (compare/av1.py).
//
// `avif_compare <path>...` decodes the primary image of each file with both and writes a line of JSON for each:
//
//   {"status": the name of lib/image's status, or empty for Ok, "reference": libavif's error, or empty if it decodes
//    the image, "extent": and "referenceExtent": the stored extent that each gives, after the clean aperture, "depth":
//    the bits of lib/image's samples, 8 or 16, "referenceDepth": the bit depth of libavif's image, "alpha": and
//    "referenceAlpha": none, straight or premultiplied,
//    "orientation": and "referenceOrientation": the orientation that each gives the stored image, as PrImageOrientation
//    numbers it, "differs": the first way in which the two images differ, or empty, "compared": the samples compared,
//    "over": those that differ by more than one step, "largest": the largest difference of one, in steps of the
//    images' samples, "previews": the previews that lib/image reads, "digest": the digest of lib/image's image
//    (avif_image::digest) in hexadecimal, or empty if it refuses the file}
//
// `avif_compare --dump <directory> <path>` writes each decoder's image to the directory as a PAM file of RGBA, named
// for the decoder, as prax.pam and libavif.pam, and writes the file's line.
//
// libavif decodes the primary item on one thread, with its default strictness, and converts its YUV to RGBA with its
// own bilinear upsampling of chroma, without libyuv, at 8 bits for an 8-bit image and at 16 for a deeper one, as the
// codec's formats are. libavif reports the clean aperture and does not apply it, so the harness crops libavif's image
// to it. libavif's orientation composes its irot and its imir, after the crop, as MIAF orders them. Its image is
// compared as RGBA, as lib/image's is kept.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/image.h"
#include "pr/image_avif.h"
#include "pr/mem.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "avif/avif.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"
#include "tools/suite/avif/avif_image.h"

using namespace avif_image;
using namespace harness;
using namespace pr;

namespace {

// Returns the orientation, as PrImageOrientation numbers them, that maps a stored image to the one that rotating it
// counterclockwise by `turns` quarter turns, and then mirroring it if `mirror` is not negative, shows. A mirror's axis
// is vertical if `mirror` is 0, which reverses the columns, and horizontal if it is 1. The harness finds it by moving a
// stored image of distinct pixels and comparing the result with each orientation's.
uint32_t orientationOf(uint32_t turns, int32_t mirror) {
    constexpr uint32_t kWidth = 3;
    constexpr uint32_t kHeight = 2;
    uint32_t moved[kWidth * kHeight];
    uint32_t width = kWidth;
    uint32_t height = kHeight;
    for (uint32_t i = 0; i < kWidth * kHeight; ++i)
        moved[i] = i;
    for (uint32_t turn = 0; turn < turns; ++turn) {
        // A quarter turn counterclockwise: the last column becomes the first row.
        uint32_t turned[kWidth * kHeight];
        for (uint32_t y = 0; y < width; ++y) {
            for (uint32_t x = 0; x < height; ++x)
                turned[y * height + x] = moved[x * width + (width - 1 - y)];
        }
        prMemCopy(moved, turned, sizeof(moved));
        const uint32_t swap = width;
        width = height;
        height = swap;
    }
    if (mirror >= 0) {
        uint32_t mirrored[kWidth * kHeight];
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t from = mirror == 0 ? y * width + (width - 1 - x) : (height - 1 - y) * width + x;
                mirrored[y * width + x] = moved[from];
            }
        }
        prMemCopy(moved, mirrored, sizeof(moved));
    }
    uint32_t stored[kWidth * kHeight];
    for (uint32_t i = 0; i < kWidth * kHeight; ++i)
        stored[i] = i;
    for (uint32_t orientation = 0; orientation < 8; ++orientation) {
        const PrImageOrientation candidate = PrImageOrientation(orientation);
        const bool swaps = prImageOrientationSwapsAxes(candidate);
        const PrUVec2 extent = swaps ? PrUVec2{kHeight, kWidth} : PrUVec2{kWidth, kHeight};
        if (extent.x != width || extent.y != height)
            continue;
        uint32_t shown[kWidth * kHeight];
        prImageOrient(PrPixelView{reinterpret_cast<const uint8_t*>(stored), kWidth * 4, {kWidth, kHeight}}, 4,
            candidate, PrPixels{reinterpret_cast<uint8_t*>(shown), extent.x * 4, extent});
        if (prMemEquals(shown, moved, sizeof(shown)))
            return orientation;
    }
    return 0;
}

// Decodes `file` with libavif into `*out`, and writes libavif's error to `error`, or nothing if it decodes the image.
void referenceDecode(PrByteView file, Image* out, PrTextBuffer* error) {
    avifDecoder* decoder = avifDecoderCreate();
    decoder->maxThreads = 1;
    decoder->codecChoice = AVIF_CODEC_CHOICE_DAV1D;
    decoder->requestedSource = AVIF_DECODER_SOURCE_PRIMARY_ITEM;
    avifResult result = avifDecoderSetIOMemory(decoder, file.data, file.size);
    if (result == AVIF_RESULT_OK)
        result = avifDecoderParse(decoder);
    if (result == AVIF_RESULT_OK)
        result = avifDecoderNextImage(decoder);
    avifRGBImage rgb = {};
    avifCropRect crop = {};
    const avifImage* image = decoder->image;
    if (result == AVIF_RESULT_OK) {
        crop = avifCropRect{0, 0, image->width, image->height};
        avifDiagnostics diagnostics = {};
        if ((image->transformFlags & AVIF_TRANSFORM_CLAP) != 0 &&
                !avifCropRectFromCleanApertureBox(&crop, &image->clap, image->width, image->height, &diagnostics))
            result = AVIF_RESULT_INVALID_ARGUMENT;
    }
    if (result == AVIF_RESULT_OK) {
        avifRGBImageSetDefaults(&rgb, image);
        rgb.format = AVIF_RGB_FORMAT_RGBA;
        rgb.depth = image->depth == 8 ? 8 : 16;
        rgb.chromaUpsampling = AVIF_CHROMA_UPSAMPLING_BILINEAR;
        rgb.avoidLibYUV = AVIF_TRUE;
        rgb.alphaPremultiplied = image->alphaPremultiplied;
        result = avifRGBImageAllocatePixels(&rgb);
        if (result == AVIF_RESULT_OK)
            result = avifImageYUVToRGB(image, &rgb);
    }
    if (result != AVIF_RESULT_OK) {
        prTextBufferAppend(error, avifResultToString(result));
        if (decoder->diag.error[0] != 0)
            harnessAppendFormat(error, ": %s", decoder->diag.error);
        avifRGBImageFreePixels(&rgb);
        avifDecoderDestroy(decoder);
        return;
    }
    out->extent = {crop.width, crop.height};
    out->depth = image->depth;
    out->sampleBits = rgb.depth;
    out->alpha = image->alphaPlane == nullptr ? "none" : image->alphaPremultiplied ? "premultiplied" : "straight";
    const uint32_t turns = (image->transformFlags & AVIF_TRANSFORM_IROT) != 0 ? image->irot.angle & 3 : 0;
    const int32_t mirror = (image->transformFlags & AVIF_TRANSFORM_IMIR) != 0 ? int32_t(image->imir.axis & 1) : -1;
    out->orientation = orientationOf(turns, mirror);
    out->rgba.resize(crop.width * crop.height * 4);
    for (uint32_t y = 0; y < crop.height; ++y) {
        const uint8_t* row = rgb.pixels + size_t(crop.y + y) * rgb.rowBytes;
        for (uint32_t x = 0; x < crop.width * 4; ++x) {
            const size_t at = size_t(crop.x) * 4 + x;
            uint16_t value = row[at];
            if (rgb.depth > 8)
                prMemCopy(&value, row + at * 2, 2);
            out->rgba[y * crop.width * 4 + x] = value;
        }
    }
    avifRGBImageFreePixels(&rgb);
    avifDecoderDestroy(decoder);
}

// How the two images differ: the first difference, or empty, and the samples compared, those that differ by more than
// one step and the largest difference.
struct Comparison {
    PrTextBuffer differs = {};
    uint64_t compared = 0;
    uint64_t over = 0;
    uint32_t largest = 0;
};

const char* const kChannels[4] = {"red", "green", "blue", "alpha"};

void compare(const Image& prax, const Image& reference, Comparison* out) {
    if (prax.extent != reference.extent) {
        harnessAppendFormat(&out->differs, "extent %ux%u, libavif's %ux%u", prax.extent.x, prax.extent.y,
            reference.extent.x, reference.extent.y);
        return;
    }
    if (prax.sampleBits != reference.sampleBits) {
        harnessAppendFormat(&out->differs, "%u-bit samples, libavif's %u", prax.sampleBits, reference.sampleBits);
        return;
    }
    if (PrStringView(prax.alpha) != reference.alpha) {
        harnessAppendFormat(&out->differs, "alpha %s, libavif's %s", prax.alpha, reference.alpha);
        return;
    }
    if (prax.orientation != reference.orientation) {
        harnessAppendFormat(&out->differs, "orientation %u, libavif's %u", prax.orientation, reference.orientation);
        return;
    }
    for (uint32_t i = 0; i < prax.rgba.count(); ++i) {
        const uint32_t a = prax.rgba[i];
        const uint32_t b = reference.rgba[i];
        const uint32_t delta = a > b ? a - b : b - a;
        out->compared += 1;
        out->largest = delta > out->largest ? delta : out->largest;
        if (delta <= 1)
            continue;
        if (out->over == 0) {
            const uint32_t pixel = i / 4;
            harnessAppendFormat(&out->differs, "%s at (%u, %u): %u, libavif's %u", kChannels[i % 4],
                pixel % prax.extent.x, pixel / prax.extent.x, a, b);
        }
        out->over += 1;
    }
}

// Appends the path of `image`, written to `directory` as `name`.pam, to `out`.
void dump(const Image& image, PrStringView directory, const char* name, PrTextBuffer* out) {
    PrTextBuffer path = {};
    harnessAppendFormat(&path, "%.*s/%s.pam", int(directory.size), directory.data, name);
    if (writePam(image, path)) {
        if (out->size > 0)
            prTextBufferAppend(out, ", ");
        harnessWriteString(out, prTextBufferView(&path));
    }
    prTextBufferReset(&path);
}

// Decodes the file at `path` with both decoders and writes its line. With a `directory`, also writes each decoder's
// image there.
void run(const char* path, PrStringView directory) {
    PrTextBuffer bytes = {};
    PrTextBuffer line = {};
    PrTextBuffer error = {};
    Image prax;
    Image reference;
    PrStatus status = PrStatus_Io;
    if (harnessReadFile(&bytes, path)) {
        const PrByteView file = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
        status = decode(file, &prax);
        referenceDecode(file, &reference, &error);
    } else {
        prTextBufferAppend(&error, "the file does not read");
    }
    const bool decoded = error.size == 0;
    Comparison comparison;
    if (status == PrStatus_Ok && decoded)
        compare(prax, reference, &comparison);
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, status == PrStatus_Ok ? PrStringView("") : prStatusName(status));
    prTextBufferAppend(&line, ", \"reference\": ");
    harnessWriteString(&line, prTextBufferView(&error));
    harnessAppendFormat(&line, ", \"extent\": \"%ux%u\", \"referenceExtent\": \"%ux%u\", \"depth\": %u, "
        "\"referenceDepth\": %u, \"alpha\": \"%s\", \"referenceAlpha\": \"%s\", \"orientation\": %u, "
        "\"referenceOrientation\": %u, \"differs\": ", prax.extent.x, prax.extent.y, reference.extent.x,
        reference.extent.y, prax.depth, reference.depth, prax.alpha, reference.alpha, prax.orientation,
        reference.orientation);
    harnessWriteString(&line, prTextBufferView(&comparison.differs));
    harnessAppendFormat(&line, ", \"compared\": %llu, \"over\": %llu, \"largest\": %u, \"previews\": %u",
        static_cast<unsigned long long>(comparison.compared), static_cast<unsigned long long>(comparison.over),
        comparison.largest, prax.previews);
    prTextBufferAppend(&line, ", \"digest\": \"");
    if (status == PrStatus_Ok)
        harnessAppendFormat(&line, "%016llx", static_cast<unsigned long long>(digest(prax)));
    prTextBufferAppend(&line, "\"");
    if (directory.size > 0) {
        PrTextBuffer written = {};
        prFileDirectoryCreate(systemFiles(), directory, PrFileDirectoryMode_Shared);
        if (status == PrStatus_Ok)
            dump(prax, directory, "prax", &written);
        if (decoded)
            dump(reference, directory, "libavif", &written);
        prTextBufferAppend(&line, ", \"dumped\": [");
        prTextBufferAppend(&line, prTextBufferView(&written));
        prTextBufferAppend(&line, "]");
        prTextBufferReset(&written);
    }
    prTextBufferAppend(&line, "}");
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&comparison.differs);
    prTextBufferReset(&error);
    prTextBufferReset(&line);
    prTextBufferReset(&bytes);
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && PrStringView(argv[1]) == "--dump") {
        run(argv[3], argv[2]);
        return 0;
    }
    for (int i = 1; i < argc; ++i)
        run(argv[i], "");
    return 0;
}

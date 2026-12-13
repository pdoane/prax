#include "tools/suite/avif/avif_image.h"

#include "pr/blob.h"
#include "pr/file.h"
#include "pr/image.h"
#include "pr/image_avif.h"
#include "pr/mem.h"
#include "pr/string_view.h"
#include "pr/xxh64.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"

using namespace harness;

namespace avif_image {

namespace {

const char* alphaName(PrImageAlpha alpha) {
    switch (alpha) {
        case PrImageAlpha_Straight: return "straight";
        case PrImageAlpha_Premultiplied: return "premultiplied";
        default: return "none";
    }
}

// The bytes that a decoder takes from the working limit for itself, which are more than it holds.
constexpr uint64_t kDecoderBytes = 4096;

} // namespace

PrStatus decode(PrByteView file, Image* out) {
    PrImageCodec* codec = prImageAvifCreate();
    PrImageCodecSet* set = prImageCodecSetCreate(&codec, 1);
    PrImageDecoder* decoder = prImageDecoderCreate(set);
    const PrBlob* blob = prBlobCopy(file);
    const PrBlobSource* source = prBlobSourceCreateBlob(blob);
    PrStatus status = prImageDecoderOpen(decoder, source, nullptr);
    // The image opens again within the working bytes that it reports, besides the decoder's own, so that its reads show
    // whether the report bounds what they allocate.
    if (status == PrStatus_Ok) {
        PrImageLimits limits = prImageLimitsDefault();
        limits.workingBytes = prImageDecoderInfo(decoder)->workingBytes + kDecoderBytes;
        status = prImageDecoderOpen(decoder, source, &limits);
    }
    if (status == PrStatus_Ok) {
        const PrImageInfo& info = *prImageDecoderInfo(decoder);
        const PrImageFormat& format = info.format;
        const uint32_t pixelSize = prImageFormatSize(&format);
        const size_t stride = size_t(info.extent.x) * pixelSize;
        Array<uint8_t> pixels;
        pixels.resize(uint32_t(stride * info.extent.y));
        status = prImageDecoderRead(decoder, 0, PrPixels{pixels.data(), stride, info.extent});
        // Each preview reads, in the image's format.
        for (uint32_t preview = 0; preview < info.previewCount && status == PrStatus_Ok; ++preview) {
            const PrUVec2 extent = prImageDecoderPreviewExtent(decoder, preview);
            Array<uint8_t> previewPixels;
            previewPixels.resize(uint32_t(size_t(extent.x) * pixelSize * extent.y));
            status = prImageDecoderReadPreview(decoder, preview,
                PrPixels{previewPixels.data(), size_t(extent.x) * pixelSize, extent});
            out->previews += status == PrStatus_Ok ? 1 : 0;
        }
        if (status == PrStatus_Ok) {
            const bool wide = format.sample == PrImageSample_U16;
            const uint32_t channels = format.model == PrColorModel_Gray ? 1 : 3;
            const bool hasAlpha = format.alpha != PrImageAlpha_None;
            out->extent = info.extent;
            out->sampleBits = wide ? 16 : 8;
            out->depth = wide ? 16 : 8;
            out->alpha = alphaName(format.alpha);
            out->orientation = info.orientation;
            out->rgba.resize(info.extent.x * info.extent.y * 4);
            const uint16_t opaque = wide ? 0xffff : 0xff;
            for (uint32_t y = 0; y < info.extent.y; ++y) {
                for (uint32_t x = 0; x < info.extent.x; ++x) {
                    const uint8_t* pixel = pixels.data() + y * stride + x * pixelSize;
                    uint16_t values[4] = {0, 0, 0, opaque};
                    for (uint32_t c = 0; c < channels + (hasAlpha ? 1 : 0); ++c) {
                        uint16_t value = pixel[c];
                        if (wide)
                            prMemCopy(&value, pixel + c * 2, 2);
                        values[c == channels ? 3 : c] = value;
                    }
                    if (channels == 1)
                        values[1] = values[2] = values[0];
                    prMemCopy(out->rgba.data() + (size_t(y) * info.extent.x + x) * 4, values, sizeof(values));
                }
            }
        }
    }
    prBlobSourceRelease(source);
    prBlobRelease(blob);
    prImageDecoderDestroy(decoder);
    prImageCodecSetDestroy(set);
    return status;
}

uint64_t digest(const Image& image) {
    PrXxh64 hash = prXxh64Start(0);
    const uint32_t fields[] = {image.extent.x, image.extent.y, image.sampleBits, image.orientation, image.previews};
    prXxh64Update(&hash, {reinterpret_cast<const uint8_t*>(fields), sizeof(fields)});
    const PrStringView alpha = image.alpha;
    prXxh64Update(&hash, {reinterpret_cast<const uint8_t*>(alpha.data), alpha.size});
    prXxh64Update(&hash, {reinterpret_cast<const uint8_t*>(image.rgba.data()), image.rgba.count() * sizeof(uint16_t)});
    return prXxh64Digest(&hash);
}

bool writePam(const Image& image, const PrTextBuffer& path) {
    PrTextBuffer file = {};
    harnessAppendFormat(&file, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL %u\nTUPLTYPE RGB_ALPHA\nENDHDR\n",
        image.extent.x, image.extent.y, (1u << image.sampleBits) - 1);
    for (uint32_t i = 0; i < image.rgba.count(); ++i) {
        if (image.sampleBits > 8)
            prTextBufferAppendChar(&file, char(image.rgba[i] >> 8));
        prTextBufferAppendChar(&file, char(image.rgba[i]));
    }
    const bool written = prFileWrite(systemFiles(), prTextBufferView(&path),
        PrByteView{reinterpret_cast<const uint8_t*>(file.data), file.size});
    prTextBufferReset(&file);
    return written;
}

} // namespace avif_image

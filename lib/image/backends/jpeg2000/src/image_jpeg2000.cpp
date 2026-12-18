// The JPEG 2000 codec: lib/jpeg2000's codestreams and files as the image interface describes them.

#include "pr/image_jpeg2000.h"

#include "pr/alloc.h"
#include "pr/image_backend.h"
#include "pr/jpeg2000.h"
#include "pr/mem.h"
#include "pr/memory.h"

#include "image/backends/shared/src/image_shared.h"

namespace pr_impl {

namespace {

// An open image: the decoder, the bytes that it reads, and the channels that the image has of the decoder's.
struct Jpeg2000Reader : PrImageReader {
    const PrBlob* bytes;
    PrJpeg2000Decoder* jpeg2000;
    uint32_t channels;
    bool wide;                      // 16 bits a sample
};

void close(PrImageReader* reader) {
    Jpeg2000Reader* jpeg2000 = static_cast<Jpeg2000Reader*>(reader);
    prJpeg2000DecoderDestroy(jpeg2000->jpeg2000);
    prBlobRelease(jpeg2000->bytes);
    prMemoryFree(jpeg2000);
}

PrStatus frameInfo(PrImageReader*, uint32_t, PrImageFrameInfo* info) {
    info->durationMs = 0;
    return PrStatus_Ok;
}

// Reads the image's channels, and scales each from its precision to the output's 8 or 16 bits.
PrStatus read(PrImageReader* reader, uint32_t, uint32_t, PrPixels output) {
    Jpeg2000Reader* jpeg2000 = static_cast<Jpeg2000Reader*>(reader);
    const PrJpeg2000Info& info = *prJpeg2000DecoderInfo(jpeg2000->jpeg2000);
    const uint32_t stride = info.channelCount * output.extent.x;
    uint16_t* samples = static_cast<uint16_t*>(prMemoryAlloc(size_t(stride) * output.extent.y * sizeof(uint16_t)));
    const PrStatus status = prJpeg2000DecoderRead(jpeg2000->jpeg2000, 0, samples, stride);
    if (status == PrStatus_Ok || status == PrStatus_Truncated || status == PrStatus_InvalidData) {
        const uint32_t most = jpeg2000->wide ? 65535 : 255;
        for (uint32_t y = 0; y < output.extent.y; ++y) {
            const uint16_t* from = samples + size_t(y) * stride;
            uint8_t* row = output.data + size_t(y) * output.stride;
            for (uint32_t x = 0; x < output.extent.x; ++x) {
                for (uint32_t c = 0; c < jpeg2000->channels; ++c) {
                    const uint32_t range = (1u << info.channelPrecision[c]) - 1;
                    const uint32_t value = (uint32_t(from[x * info.channelCount + c]) * most + range / 2) / range;
                    const size_t at = size_t(x) * jpeg2000->channels + c;
                    if (jpeg2000->wide) {
                        const uint16_t wide = uint16_t(value);
                        prMemCopy(row + at * 2, &wide, 2);
                    } else {
                        row[at] = uint8_t(value);
                    }
                }
            }
        }
    }
    prMemoryFree(samples);
    return status;
}

bool supportsType(const PrImageCodec*, PrStringView type) {
    return type == "image/jp2";
}

PrImageRecognition recognize(const PrImageCodec*, PrByteView prefix, bool complete, uint64_t* needed) {
    return imageRecognizeSignature(prefix, complete, kPrJpeg2000SignatureBytes, prJpeg2000HasSignature, needed);
}

PrStatus open(const PrImageCodec*, const PrImageCodecSet*, const PrBlob* blob, bool, const PrImageLimits* limits,
        PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info) {
    *out = nullptr;
    PrStatus status = imageCheckBytes(blob, *limits, sizeof(Jpeg2000Reader));
    if (status != PrStatus_Ok)
        return status;
    const PrJpeg2000Limits jpeg2000Limits{
        .pixels = limits->pixels,
        .workingBytes = limits->workingBytes,
        .work = limits->work,
    };
    PrJpeg2000Decoder* jpeg2000 = nullptr;
    status = prJpeg2000DecoderCreate(prBlobBytes(blob), &jpeg2000Limits, &jpeg2000);
    if (status != PrStatus_Ok)
        return status;
    const PrJpeg2000Info& image = *prJpeg2000DecoderInfo(jpeg2000);
    // The model of the color channels, and whether a channel after them is alpha.
    PrColorModel model = PrColorModel_Gray;
    uint32_t colors = 1;
    bool alpha = image.alpha != PrJpeg2000Alpha_None;
    if (!image.isFile) {
        colors = image.channelCount >= 3 ? 3 : 1;
        alpha = image.channelCount == 2 || image.channelCount >= 4;
    } else if (image.colorChannels == 4 && (image.color == PrJpeg2000Color_Cmyk || image.color == PrJpeg2000Color_Icc)) {
        colors = 4;
    } else if (image.colorChannels >= 3) {
        colors = 3;
    }
    model = colors == 4 ? PrColorModel_Cmyk : colors == 3 ? PrColorModel_Rgb : PrColorModel_Gray;
    const uint32_t channels = colors + (alpha ? 1 : 0);
    bool wide = false;
    for (uint32_t c = 0; c < channels; ++c)
        wide = wide || image.channelPrecision[c] > 8;
    PrImageColor color{.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb};
    if (image.color == PrJpeg2000Color_Icc)
        color = PrImageColor{.encoding = PrImageColorEncoding_Icc, .profile = image.profile};
    else if (model == PrColorModel_Cmyk)
        color = PrImageColor{.encoding = PrImageColorEncoding_Unknown};
    PrImageAlpha imageAlpha = PrImageAlpha_None;
    if (alpha)
        imageAlpha = image.alpha == PrJpeg2000Alpha_Premultiplied ? PrImageAlpha_Premultiplied : PrImageAlpha_Straight;
    const uint64_t pixels = uint64_t(image.extent.x) * image.extent.y;
    *info = PrImageInfo{
        .extent = image.extent,
        .format = PrImageFormat{
            .model = model,
            .sample = PrImageSample(wide ? PrImageSample_U16 : PrImageSample_U8),
            .alpha = imageAlpha,
            .color = color,
        },
        .pixelsPerMeter = image.pixelsPerMeter,
        .frameCount = 1,
        .playCount = 1,
        // The channels that a read writes, and a tile's samples and coefficients, as wide as the image at most.
        .workingBytes = prBlobBytes(blob).size + pixels * image.channelCount * 2 + pixels * image.componentCount * 8,
    };
    Jpeg2000Reader* reader = allocZeroed<Jpeg2000Reader>();
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    reader->bytes = blob;
    prBlobRetain(blob);
    reader->jpeg2000 = jpeg2000;
    reader->channels = channels;
    reader->wide = wide;
    *out = reader;
    return PrStatus_Ok;
}

// The codec has no state, so one serves every call and nothing is destroyed.
PrImageCodec gCodec = {.supportsTypeFn = supportsType, .recognizeFn = recognize, .decoderOpenFn = open};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrImageCodec* prImageJpeg2000Create(void) {
    return &gCodec;
}

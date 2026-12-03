// The QOI codec: lib/qoi's images as the image interface describes them.

#include "pr/image_qoi.h"

#include "pr/alloc.h"
#include "pr/image_backend.h"
#include "pr/qoi.h"

#include "image/backends/shared/src/image_shared.h"

namespace pr_impl {

namespace {

// An open image: the decoder, and the bytes of the file that it reads.
struct QoiReader : PrImageReader {
    const PrBlob* bytes;
    PrQoiDecoder* qoi;
};

void close(PrImageReader* reader) {
    QoiReader* qoi = static_cast<QoiReader*>(reader);
    prQoiDecoderDestroy(qoi->qoi);
    prBlobRelease(qoi->bytes);
    prMemoryFree(qoi);
}

PrStatus frameInfo(PrImageReader*, uint32_t, PrImageFrameInfo* info) {
    info->durationMs = 0;
    return PrStatus_Ok;
}

PrStatus read(PrImageReader* reader, uint32_t, uint32_t, PrPixels output) {
    return prQoiDecoderRead(static_cast<QoiReader*>(reader)->qoi, output);
}

bool supportsType(const PrImageCodec*, PrStringView type) {
    return type == "image/qoi";
}

PrImageRecognition recognize(const PrImageCodec*, PrByteView prefix, bool complete, uint64_t* needed) {
    return imageRecognizeSignature(prefix, complete, kPrQoiHeaderBytes, prQoiHasSignature, needed);
}

PrStatus open(const PrImageCodec*, const PrImageCodecSet*, const PrBlob* blob, bool, const PrImageLimits* limits,
        PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info) {
    *out = nullptr;
    const uint8_t* bytes = prBlobBytes(blob).data;
    size_t size = prBlobBytes(blob).size;
    PrStatus status = imageCheckBytes(blob, *limits, sizeof(QoiReader));
    if (status != PrStatus_Ok)
        return status;
    const PrQoiLimits qoiLimits{
        .pixels = limits->pixels,
        .workingBytes = limits->workingBytes,
        .outputBytes = limits->outputBytes,
        .work = limits->work,
    };
    PrQoiDecoder* qoi = nullptr;
    status = prQoiDecoderCreate(PrByteView{bytes, size}, &qoiLimits, size + sizeof(QoiReader), &qoi);
    if (qoi == nullptr) {
        return status;
    }
    const PrQoiInfo& qoiInfo = *prQoiDecoderInfo(qoi);
    // The colorspace field says that the color is sRGB, with linear alpha, or that every channel is linear.
    const PrColorSpace space =
        qoiInfo.colorspace == PrQoiColorspace_Linear ? PrColorSpace_SrgbLinear : PrColorSpace_Srgb;
    *info = PrImageInfo{
        .extent = qoiInfo.extent,
        .format = PrImageFormat{
            .model = PrColorModel_Rgb,
            .sample = PrImageSample_U8,
            .alpha = PrImageAlpha(qoiInfo.channels == 4 ? PrImageAlpha_Straight : PrImageAlpha_None),
            .color = PrImageColor{.encoding = PrImageColorEncoding_Named, .space = space},
        },
        .frameCount = 1,
        .playCount = 1,
        .workingBytes = qoiInfo.workingBytes,
    };
    QoiReader* reader = allocZeroed<QoiReader>();
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    reader->bytes = blob;
    prBlobRetain(blob);
    reader->qoi = qoi;
    *out = reader;
    return PrStatus_Ok;
}

// The codec has no state, so one serves every call and nothing is destroyed.
PrImageCodec gCodec = {.supportsTypeFn = supportsType, .recognizeFn = recognize, .decoderOpenFn = open};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrImageCodec* prImageQoiCreate(void) {
    return &gCodec;
}

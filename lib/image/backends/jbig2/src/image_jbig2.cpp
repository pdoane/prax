// The JBIG2 codec: lib/jbig2's files as the image interface describes them.

#include "pr/image_jbig2.h"

#include "pr/alloc.h"
#include "pr/image_backend.h"
#include "pr/jbig2.h"
#include "pr/mem.h"

#include "image/backends/shared/src/image_shared.h"

namespace pr_impl {

namespace {

// An open image: the decoder, and the bytes of the file that it reads.
struct Jbig2Reader : PrImageReader {
    const PrBlob* bytes;
    PrJbig2Decoder* jbig2;
};

void close(PrImageReader* reader) {
    Jbig2Reader* jbig2 = static_cast<Jbig2Reader*>(reader);
    prJbig2DecoderDestroy(jbig2->jbig2);
    prBlobRelease(jbig2->bytes);
    prMemoryFree(jbig2);
}

PrStatus frameInfo(PrImageReader*, uint32_t, PrImageFrameInfo* info) {
    info->durationMs = 0;
    return PrStatus_Ok;
}

// Writes the first page as gray. A page whose stripes end short of its height is white below them.
PrStatus read(PrImageReader* reader, uint32_t, uint32_t, PrPixels output) {
    PrJbig2PageBitmap page{};
    const PrStatus status = prJbig2DecoderReadPage(static_cast<Jbig2Reader*>(reader)->jbig2, 0, &page);
    if (status != PrStatus_Ok && status != PrStatus_Truncated && status != PrStatus_InvalidData)
        return status;
    for (uint32_t y = 0; y < output.extent.y; ++y) {
        uint8_t* row = output.data + y * output.stride;
        if (y >= page.extent.y) {
            prMemFill(row, 0xFF, output.extent.x);
            continue;
        }
        const uint8_t* bits = page.bytes + y * page.stride;
        for (uint32_t x = 0; x < output.extent.x; ++x) {
            const bool black = x < page.extent.x && ((bits[x >> 3] >> (7 - (x & 7))) & 1) != 0;
            row[x] = black ? 0x00 : 0xFF;
        }
    }
    return status;
}

bool supportsType(const PrImageCodec*, PrStringView type) {
    return type == "image/x-jbig2";
}

PrImageRecognition recognize(const PrImageCodec*, PrByteView prefix, bool complete, uint64_t* needed) {
    return imageRecognizeSignature(prefix, complete, kPrJbig2SignatureBytes, prJbig2HasSignature, needed);
}

PrStatus open(const PrImageCodec*, const PrImageCodecSet*, const PrBlob* blob, bool, const PrImageLimits* limits,
        PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info) {
    *out = nullptr;
    PrStatus status = imageCheckBytes(blob, *limits, sizeof(Jbig2Reader));
    if (status != PrStatus_Ok)
        return status;
    const PrJbig2Limits jbig2Limits{
        .pixels = limits->pixels,
        .workingBytes = limits->workingBytes,
        .work = limits->work,
    };
    PrJbig2Decoder* jbig2 = nullptr;
    status = prJbig2DecoderCreate(prBlobBytes(blob), &jbig2Limits, &jbig2);
    if (jbig2 == nullptr)
        return status;
    if (prJbig2DecoderPageCount(jbig2) == 0) {
        prJbig2DecoderDestroy(jbig2);
        return status == PrStatus_Ok ? PrStatus_InvalidData : status;
    }
    const PrJbig2Page page = prJbig2DecoderPage(jbig2, 0);
    if (page.extent.x == 0 || page.extent.y == 0 || uint64_t(page.extent.x) * page.extent.y > limits->pixels) {
        prJbig2DecoderDestroy(jbig2);
        return page.extent.x == 0 || page.extent.y == 0 ? PrStatus_InvalidData : PrStatus_Limit;
    }
    *info = PrImageInfo{
        .extent = page.extent,
        .format = PrImageFormat{
            .model = PrColorModel_Gray,
            .sample = PrImageSample_U8,
            .alpha = PrImageAlpha_None,
            .color = PrImageColor{.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb},
        },
        .pixelsPerMeter = page.pixelsPerMeter,
        .frameCount = 1,
        .playCount = 1,
        // The page's bitmap, and as much again for the regions and dictionaries that build it.
        .workingBytes = prBlobBytes(blob).size + 2 * (uint64_t(page.extent.x + 7) / 8) * page.extent.y,
    };
    Jbig2Reader* reader = allocZeroed<Jbig2Reader>();
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    reader->bytes = blob;
    prBlobRetain(blob);
    reader->jbig2 = jbig2;
    *out = reader;
    return PrStatus_Ok;
}

// The codec has no state, so one serves every call and nothing is destroyed.
PrImageCodec gCodec = {.supportsTypeFn = supportsType, .recognizeFn = recognize, .decoderOpenFn = open};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrImageCodec* prImageJbig2Create(void) {
    return &gCodec;
}

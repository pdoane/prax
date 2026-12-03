// The GIF codec: lib/gif's images as the image interface describes them.

#include "pr/image_gif.h"

#include "pr/alloc.h"
#include "pr/gif.h"
#include "pr/image_backend.h"

#include "image/backends/shared/src/image_shared.h"

namespace pr_impl {

namespace {

// An open GIF: the decoder, and the bytes of the file that it reads.
struct GifReader : PrImageReader {
    const PrBlob* bytes;
    PrGifDecoder* gif;
    PrStatus openStatus;    // Ok, or Truncated for a file that ends early
    bool hasFrames;         // false for a file cut before its first frame, which the interface counts as one
};

void close(PrImageReader* reader) {
    GifReader* gif = static_cast<GifReader*>(reader);
    prGifDecoderDestroy(gif->gif);
    prBlobRelease(gif->bytes);
    prMemoryFree(gif);
}

PrStatus frameInfo(PrImageReader* reader, uint32_t frame, PrImageFrameInfo* info) {
    GifReader* gif = static_cast<GifReader*>(reader);
    if (!gif->hasFrames)
        return PrStatus_InvalidData;
    info->durationMs = prGifDecoderFrameDuration(gif->gif, frame);
    return PrStatus_Ok;
}

PrStatus read(PrImageReader* reader, uint32_t frame, uint32_t, PrPixels output) {
    GifReader* gif = static_cast<GifReader*>(reader);
    if (!gif->hasFrames)
        return PrStatus_InvalidData;
    PrStatus status = prGifDecoderRead(gif->gif, frame, output);
    return status == PrStatus_Ok ? gif->openStatus : status;
}

bool supportsType(const PrImageCodec*, PrStringView type) {
    return type == "image/gif";
}

PrImageRecognition recognize(const PrImageCodec*, PrByteView prefix, bool complete, uint64_t* needed) {
    return imageRecognizeSignature(prefix, complete, kPrGifSignatureBytes, prGifHasSignature, needed);
}

// Returns the image interface's info of the GIF of `gifInfo`.
PrImageInfo infoOf(const PrGifInfo& gifInfo) {
    return PrImageInfo{
        .extent = gifInfo.extent,
        .format = PrImageFormat{
            .model = PrColorModel_Rgb,
            .sample = PrImageSample_U8,
            .alpha = PrImageAlpha_Straight,
            .color = PrImageColor{.encoding = PrImageColorEncoding_Named, .space = PrColorSpace_Srgb},
        },
        .frameCount = gifInfo.frameCount != 0 ? gifInfo.frameCount : 1,
        .playCount = gifInfo.playCount,
        .workingBytes = gifInfo.workingBytes,
    };
}

PrStatus append(PrImageReader* reader, PrByteView bytes, bool, PrImageInfo* info) {
    GifReader* gif = static_cast<GifReader*>(reader);
    PrStatus status = prGifDecoderAppend(gif->gif, bytes);
    const PrGifInfo& gifInfo = *prGifDecoderInfo(gif->gif);
    gif->hasFrames = gifInfo.frameCount != 0;
    if (gifInfo.extent.x != 0 && gif->hasFrames)
        *info = infoOf(gifInfo);
    if (status == PrStatus_Ok)
        gif->openStatus = PrStatus_Ok;
    return status;
}

uint64_t work(const PrImageReader* reader) {
    return prGifDecoderWork(static_cast<const GifReader*>(reader)->gif);
}

// Opens a reader of the incomplete bytes in `blob`, which decodes them and the bytes that arrive after them.
PrStatus openArriving(const PrBlob* blob, const PrImageLimits* limits, PrImageReader* PR_NULLABLE* PR_NONNULL out,
        PrImageInfo* info) {
    const PrGifLimits gifLimits{
        .pixels = limits->pixels,
        .workingBytes = limits->workingBytes,
        .outputBytes = limits->outputBytes,
        .work = limits->work,
        .frames = limits->frames,
        .metadataBytes = limits->metadataBytes,
    };
    PrGifDecoder* gif = nullptr;
    PrStatus status = prGifDecoderCreateStream(&gifLimits, sizeof(GifReader), &gif);
    if (status != PrStatus_Ok)
        return status;
    GifReader* reader = allocZeroed<GifReader>();
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    reader->appendFn = append;
    reader->workFn = work;
    reader->gif = gif;
    reader->openStatus = PrStatus_Truncated;
    status = append(reader, prBlobBytes(blob), false, info);
    if (status != PrStatus_Ok && status != PrStatus_Truncated) {
        close(reader);
        return status;
    }
    *out = reader;
    return status;
}

PrStatus open(const PrImageCodec*, const PrImageCodecSet*, const PrBlob* blob, bool complete, const PrImageLimits* limits,
        PrImageReader* PR_NULLABLE* PR_NONNULL out, PrImageInfo* info) {
    *out = nullptr;
    if (!complete)
        return openArriving(blob, limits, out, info);
    const uint8_t* bytes = prBlobBytes(blob).data;
    size_t size = prBlobBytes(blob).size;
    PrStatus status = imageCheckBytes(blob, *limits, sizeof(GifReader));
    if (status != PrStatus_Ok)
        return status;
    const PrGifLimits gifLimits{
        .pixels = limits->pixels,
        .workingBytes = limits->workingBytes,
        .outputBytes = limits->outputBytes,
        .work = limits->work,
        .frames = limits->frames,
        .metadataBytes = limits->metadataBytes,
    };
    PrGifDecoder* gif = nullptr;
    status = prGifDecoderCreate(PrByteView{bytes, size}, &gifLimits, size + sizeof(GifReader), &gif);
    if (gif == nullptr) {
        return status;
    }
    const PrGifInfo& gifInfo = *prGifDecoderInfo(gif);
    *info = infoOf(gifInfo);
    GifReader* reader = allocZeroed<GifReader>();
    reader->closeFn = close;
    reader->frameInfoFn = frameInfo;
    reader->readFn = read;
    reader->bytes = blob;
    prBlobRetain(blob);
    reader->gif = gif;
    reader->openStatus = status;
    reader->hasFrames = gifInfo.frameCount != 0;
    *out = reader;
    return status;
}

// The codec has no state, so one serves every call and nothing is destroyed.
PrImageCodec gCodec = {
    .supportsTypeFn = supportsType,
    .recognizeFn = recognize,
    .decoderOpenFn = open,
    .streams = true,
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrImageCodec* prImageGifCreate(void) {
    return &gCodec;
}

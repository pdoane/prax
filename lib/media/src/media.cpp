// Media: reading audio and video resources, and decoding their audio and the frames of their video.

#include "pr/media.h"

#include "pr/assert.h"
#include "pr/media_backend.h"

#include "media/src/media_source_decoder.h"

using namespace pr_impl;

void prMediaCodecDestroy(PrMediaCodec* PR_NULLABLE codec) {
    if (codec != nullptr && codec->destroyFn != nullptr)
        codec->destroyFn(codec);
}

PrMediaSupport prMediaCodecSupportsType(PrMediaCodec* codec, PrStringView type) {
    return codec->supportsTypeFn(codec, type);
}

PrMediaSupport prMediaCodecSupportsSourceType(PrMediaCodec* codec, PrStringView type) {
    if (codec->supportsSourceTypeFn != nullptr)
        return codec->supportsSourceTypeFn(codec, type);
    return codec->supportsTypeFn(codec, type);
}

PrStatus prMediaDecoderCreate(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out,
        PrMediaInfo* info) {
    *out = nullptr;
    *info = PrMediaInfo{};
    PrStatus status = codec->decoderCreateFn(codec, blob, out, info);
    PR_ASSERT((status == PrStatus_Ok) == (*out != nullptr));
    return status;
}

PrStatus prMediaDecoderCreateFromSource(PrMediaCodec* codec, PrMediaSourceBuffer* PR_NONNULL const* PR_NONNULL buffers,
        uint32_t count, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    *info = PrMediaInfo{};
    return mediaSourceDecoderCreate(codec, buffers, count, out, info);
}

void prMediaDecoderSetSourceEnded(PrMediaDecoder* decoder, bool ended) {
    mediaSourceDecoderSetEnded(decoder, ended);
}

void prMediaDecoderDestroy(PrMediaDecoder* PR_NULLABLE decoder) {
    if (decoder != nullptr)
        decoder->destroyFn(decoder);
}

bool prMediaDecoderHasFrames(const PrMediaDecoder* decoder) {
    return decoder->frameFn != nullptr;
}

bool prMediaDecoderFrame(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out) {
    *out = PrMediaFrame{};
    if (decoder->frameFn == nullptr) {
        out->current = true;
        return false;
    }
    if (!decoder->frameFn(decoder, seconds, out))
        return false;
    PR_ASSERT(out->image != nullptr);
    return true;
}

PrStatus prMediaFrameTexture(PrMediaDecoder* decoder, const PrMediaFrame* frame, PrGpuDevice* device, PrGpuTexture* texture) {
    PR_ASSERT(decoder->frameTextureFn != nullptr && frame->image != nullptr);
    return decoder->frameTextureFn(decoder, frame, device, texture);
}

bool prMediaDecoderAudioStart(PrMediaDecoder* decoder, uint32_t sampleRate, uint32_t channels, double seconds) {
    return decoder->audioStartFn != nullptr && decoder->audioStartFn(decoder, sampleRate, channels, seconds);
}

void prMediaDecoderAudioSeek(PrMediaDecoder* decoder, double seconds) {
    decoder->audioSeekFn(decoder, seconds);
}

PrMediaAudioChunk prMediaDecoderAudioRead(PrMediaDecoder* decoder, float* samples, uint32_t frames) {
    return decoder->audioReadFn(decoder, samples, frames);
}

void prMediaDecoderAudioWait(PrMediaDecoder* decoder, uint32_t frames) {
    if (decoder->audioWaitFn != nullptr)
        decoder->audioWaitFn(decoder, frames);
}

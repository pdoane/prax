// Media: reading audio and video resources, and decoding their audio and the frames of their video.

#include "pr/media.h"

#include "pr/assert.h"
#include "pr/media_backend.h"
#include "pr/media_movie.h"

#include "media/src/media_frames_decoder.h"

namespace pr_impl {

namespace {

// Decodes a resource of the ISO base media file format as a movie of frames (pr/media_movie.h), with a decoder of each
// track's samples: the device's video API's for its video where the device has one, and the codec's. Returns false, and
// makes no decoder, for a resource that is no movie, or whose tracks that `decodes` names have no decoder, which the
// codec's own decoder of resources then decodes.
bool decodeMovie(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    const PrBlobSource* source = prBlobSourceCreateBlob(blob);
    PrMediaMovie* movie = prMediaMovieCreate(source);
    prBlobSourceRelease(source);
    PrMediaDecoder* decoder = nullptr;
    PrMediaFrameSource frames = prMediaMovieFrames(movie);
    if (prMediaMovieStatus(movie) != PrStatus_Ok ||
            mediaFramesDecoderCreate(codec, &frames, 1, decodes, device, &decoder, info) != PrStatus_Ok) {
        prMediaMovieDestroy(movie);
        return false;
    }
    bool video = !info->hasVideo || (decodes & PrMediaDecodeFlag_Frames) == 0 || decoder->frameFn != nullptr;
    bool audio = !info->hasAudio || (decodes & PrMediaDecodeFlag_Audio) == 0 || decoder->audioStartFn != nullptr;
    if (!video || !audio) {
        decoder->destroyFn(decoder);
        prMediaMovieDestroy(movie);
        return false;
    }
    // A movie's frames are all there from the start.
    mediaFramesDecoderOwn(decoder, movie);
    mediaFramesDecoderSetEnded(decoder, true);
    info->duration = prMediaMovieDuration(movie);
    *out = decoder;
    return true;
}

} // namespace

} // namespace pr_impl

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

PrStatus prMediaDecoderCreate(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecodeFlags decodes,
        PrGpuDevice* PR_NULLABLE device, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    *out = nullptr;
    *info = PrMediaInfo{};
    if (decodeMovie(codec, blob, decodes, device, out, info))
        return PrStatus_Ok;
    *info = PrMediaInfo{};
    PrStatus status = codec->decoderCreateFn(codec, blob, decodes, device, out, info);
    PR_ASSERT((status == PrStatus_Ok) == (*out != nullptr));
    return status;
}

PrStatus prMediaDecoderCreateFromFrames(PrMediaCodec* codec, const PrMediaFrameSource* sources,
        uint32_t count, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    *info = PrMediaInfo{};
    return mediaFramesDecoderCreate(codec, sources, count, decodes, device, out, info);
}

void prMediaDecoderSetSourceEnded(PrMediaDecoder* decoder, bool ended) {
    mediaFramesDecoderSetEnded(decoder, ended);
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
    PR_ASSERT(out->picture != nullptr && out->serial != 0);
    return true;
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

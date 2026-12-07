// The decoder of a media source: it reads the coded frames of track buffers as they arrive, and decodes them with a
// codec's sample decoders.

#pragma once

#include "pr/media.h"
#include "pr/media_movie.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// prMediaDecoderCreateFromFrames, after `info` is zeroed.
PrStatus mediaFramesDecoderCreate(PrMediaCodec* codec, const PrMediaFrameSource* sources,
    uint32_t count, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE device,
    PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info);

// prMediaDecoderSetSourceEnded.
void mediaFramesDecoderSetEnded(PrMediaDecoder* decoder, bool ended);

// Makes a decoder of frames free `movie`, the source of its frames, after its threads stop.
void mediaFramesDecoderOwn(PrMediaDecoder* decoder, PrMediaMovie* movie);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// The H.264 decoder of Direct3D 12 Video (prMediaGpuVideoDecoderCreate).

#pragma once

#include "pr/gpu.h"
#include "pr/media_backend.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates a decoder of a video track's coded frames on `device`. Returns NotSupported where the device lacks the API or
// the track's codec.
PrStatus mediaD3d12VideoDecoderCreate(const PrMediaTrackInfo* track, PrGpuDevice* device,
    PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

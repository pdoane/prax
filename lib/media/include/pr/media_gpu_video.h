// The sample decoders of a device's video API (pr/gpu_video.h): Vulkan Video, and Direct3D 12 Video. A codec backend
// creates one for a track where the device decodes it, ahead of a decoder of its platform's.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/media_backend.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a decoder of a video track's coded frames that decodes on `device` with the device's own video API. Its
// pictures are textures of `device` of a planar format, which it provides to reads on `device` without a copy. Returns
// NotSupported if the device has no video API, or does not decode the track's codec, profile or extent.
PrStatus prMediaSampleDecoderCreateGpu(const PrMediaTrackInfo* track, PrGpuDevice* device,
    PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

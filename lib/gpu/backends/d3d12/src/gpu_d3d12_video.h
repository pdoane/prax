// The Direct3D 12 backend's video decoding (pr/gpu_video.h).

#pragma once

#include "pr/gpu_backend.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates a decoder on a Direct3D 12 device (PrGpuDevice::videoDecoderCreateFn).
PrStatus d3d12VideoDecoderCreate(PrGpuDevice* device, const PrGpuVideoDecoderDesc* desc,
    PrGpuVideoDecoder* PR_NULLABLE* PR_NONNULL out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

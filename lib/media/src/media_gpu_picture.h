// The pictures of the decoders of a GPU's own video API (prMediaSampleDecoderCreateGpu).

#pragma once

#include "pr/color_ycbcr.h"
#include "pr/gpu.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the source of a picture that a GPU decoded: `texture`, a texture of a planar format on `device`, whose
// reference the picture takes, and whose top left `extent` texels hold the picture. The picture provides the texture
// itself to a read on `device`. It reads the planes back once for any other: into a texture of their own on a device
// that holds the format, and converted to BGRA for a need that samples no planar format.
const PrTextureSource* mediaGpuPictureCreate(PrGpuDevice* device, PrGpuTexture texture, PrUVec2 extent,
    const PrColorYcbcr& ycbcr);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

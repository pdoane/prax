// The pictures of decoded frames of a planar format (PrMediaFrame::picture), which decoders give: textures that a GPU
// decoded, and planes in memory. Each reads its planes into a texture of their own on a device that holds the format,
// and converts them to BGRA for a need that samples no planar format.

#pragma once

#include "pr/base.h"
#include "pr/color_ycbcr.h"
#include "pr/gpu.h"
#include "pr/pixels.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns a new picture of `texture`, a texture of a planar format on `device` that a GPU decoded, whose reference the
// picture takes, and whose top left `extent` texels hold the picture. The picture provides the texture itself to a read
// on `device`, and reads the planes back once for any other.
const PrTextureSource* prMediaGpuPicture(PrGpuDevice* device, PrGpuTexture texture, PrUVec2 extent, const PrColorYcbcr* ycbcr);

// Returns a new picture of `planes`, the two planes of `format`, a biplanar format, at `extent`, which the picture
// copies.
const PrTextureSource* prMediaPlanarPicture(PrGpuFormat format, PrUVec2 extent, const PrColorYcbcr* ycbcr,
    const PrPixelView planes[PR_NONNULL 2]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

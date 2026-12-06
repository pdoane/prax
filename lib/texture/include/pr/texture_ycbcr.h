// Textures of Y'CbCr: the conversion of their planes, and their resolve into RGB textures.
//
// A decoder of video or of images such as AVIF produces a texture of a planar format (PrGpuFormatFamily_Planar), whose
// Y'CbCr its description gives (PrTextureView::ycbcr), and a shader converts its planes to RGB as it samples them. A
// device holds such textures only if it samples them, as GPU devices do. Whoever keeps a picture decides whether it
// stays in planes, which take less memory, or is resolved into RGB once (prTextureYcbcrResolve), which samples faster
// and can have mip levels, as mip levels are made once for a texture.

#pragma once

#include "pr/base.h"
#include "pr/color_ycbcr.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes the affine map from the planes' samples, as a sampler reads them, to R'G'B' (prColorYcbcrMatrix). The planes
// of a bit depth of 8 hold samples of 8 bits, and those of a deeper one samples of 16 bits whose values lie in the high
// bits, as the planar formats store them.
void prTextureYcbcrMatrix(const PrColorYcbcr* ycbcr, float out[PR_NONNULL 12]);

// Converts textures of Y'CbCr into RGB textures on one GPU device, with shaders and pipelines that it keeps. It is used
// by one thread at a time.
typedef struct PrTextureYcbcrResolver PrTextureYcbcrResolver;

// Creates a resolver for `device`, which outlives it. Its shaders load on its first resolve.
PrTextureYcbcrResolver* prTextureYcbcrResolverCreate(PrGpuDevice* device);

// Frees the resolver.
void prTextureYcbcrResolverDestroy(PrTextureYcbcrResolver* PR_NULLABLE resolver);

// Records, as device work (prGpuCommandsBeginDeviceWork), the conversion of `texture`, of a planar format, into the
// first level of `target`: a 2D texture of `texture`'s extent, which renders, in a format of four channels. Each texel
// holds the texture's R'G'B', clamped to [0, 1], and an alpha of one. Chroma is filtered linearly at the positions that
// the texture's siting gives it. Both rest in the accesses of PrGpuAccessFlag_ShaderRead. Returns NotSupported if the
// device takes none of the shaders or renders to no such target, and Lost if the device is lost.
PrStatus prTextureYcbcrResolve(PrTextureYcbcrResolver* resolver, const PrTextureView* texture, PrGpuTexture target);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

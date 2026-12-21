// Textures that image paints sample, read in place, and the one sampler that reads them into the working form of colors
// (draw_cpu_lanes.h), a chunk of pixels at a time.
//
// A texture is a device's texels as they are, or a surface of the executor's: its levels, the format of its texels and
// how they hold alpha, or the planes of a picture of Y'CbCr. The sampler reads any of them by one rule: the levels and
// anisotropic taps of each pixel's footprint (pr/draw.h), the texel that each tap reads along each axis as its tile's
// extend mode and clamping place it, and each texel decoded and premultiplied before it is weighed. Pixels whose
// centers map along a row onto a row of texels read each texel that their taps span once.

#pragma once

#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/draw_plan.h"
#include "pr/geom.h"
#include "pr/pixels.h"
#include "pr/texture.h"
#include "pr/vec.h"

#include "draw/backends/cpu/src/draw_cpu_lanes.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most levels that a texture holds.
constexpr uint32_t kDrawCpuMaxLevels = 16;

// One level of a texture or of a plane: rows `stride` bytes apart.
struct DrawCpuLevel {
    const uint8_t* PR_NULLABLE data;
    size_t stride;
    uint32_t width;
    uint32_t height;
};

// A texture that paints sample: texels of `format` (Rgba8, Bgra8, R8 or RgbaF16) in levels, or a picture of Y'CbCr in
// planes, which reads as sRGB encoded and opaque.
struct DrawCpuTexture {
    PrPixelFormat format;
    PrTextureAlpha alpha;                   // how its texels hold alpha: premultiplied, straight, or opaque
    uint32_t levelCount;
    DrawCpuLevel levels[kDrawCpuMaxLevels]; // of planes, the luma plane alone

    // Planes: the chroma planes, Cb and Cr interleaved in one or each in its own; the bytes of a sample, 1 or 2, which
    // a 16-bit sample holds in its high bits; the map from samples to R'G'B' (prTextureYcbcrMatrix); and where chroma
    // lies, in its texels per luma texel and moved by `chromaShift` chroma texels.
    bool planar;
    uint32_t chromaCount;
    uint32_t sampleBytes;
    DrawCpuLevel chroma[2];
    float matrix[12];
    PrVec2 chromaScale;
    PrVec2 chromaShift;
};

// A pixel's footprint: the steps from its center to the centers of its neighbors to the right and below.
struct DrawCpuFootprint {
    PrVec2 across;
    PrVec2 down;
};

// What an image paint samples, in texels of the texture's first level: `texels` shows one tile of `tile` in brush
// space, repeated along the axes as `tileX` and `tileY` say.
struct DrawCpuImageSource {
    const DrawCpuTexture* texture;
    PrRect texels;
    PrRect tile;
    PrDrawExtend tileX;
    PrDrawExtend tileY;
    PrDrawTileFlags tileFlags;
    PrDrawSampling sampling;               // the kind alone
};

// A texture sampled for one draw, whose pixels' centers map to brush space by `toBrush` if `affine`, or else each by a
// point of its own (drawCpuImageSpan).
struct DrawCpuImage {
    DrawCpuImageSource source;
    bool affine;
    PrAffine2 toBrush;
};

// Prepares the sampling of `source` for a draw. Returns false if it samples nothing.
bool drawCpuImagePrepare(DrawCpuImage& out, const DrawCpuImageSource& source, const PrAffine2* PR_NULLABLE toBrush);

// Writes the image's colors at `count` pixels of row `y` from `x`, at most kDrawCpuSpan, in a form, premultiplied. An
// affine image maps the pixels' centers itself; any other reads `points`, each pixel's center in brush space,
// transparent where x is NaN, and `footprints`, each one's footprint there, or null for samplings that read the first
// level alone.
template <typename L>
void drawCpuImageSpan(const DrawCpuImage& image, int32_t x, int32_t y, const PrVec2* PR_NULLABLE points,
    const DrawCpuFootprint* PR_NULLABLE footprints, uint32_t count, DrawCpuColors<L>& out);

// Adds every level below the texture's last down to one texel, into `storage`, which keeps them. The texture holds one
// level of Rgba8 or RgbaF16.
void drawCpuTextureMips(DrawCpuTexture& texture, uint8_t* PR_NULLABLE (&storage)[kDrawCpuMaxLevels]);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

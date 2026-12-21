// Textures for lib/draw's tests.

#pragma once

#include "pr/gpu.h"
#include "pr/texture.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns a texture that holds the whole of the GPU texture `id`, of `extent` texels and `alpha`, on no device, as a
// host makes one. The caller releases it.
inline PrTexture* hostTexture(uint32_t id, PrUVec2 extent, PrTextureAlpha alpha = PrTextureAlpha_None) {
    PrTextureView view{
        .texture = PrGpuTexture{id},
        .alpha = alpha,
        .extent = extent,
        .levelCount = 1,
        .rect = PrRect{0, 0, float(extent.x), float(extent.y)},
    };
    return prTextureCreate(nullptr, &view, 0);
}

// Makes `texture` hold what it holds afresh, with `flags`, as its owner does once it changes the texels in place.
inline void textureChanged(PrTexture* texture, PrTextureFlags flags = 0) {
    PrTextureView view;
    prTextureView(texture, &view);
    prTextureSet(texture, nullptr, &view, flags);
}

// The extent and levels of stripedLevels' texture.
constexpr PrUVec2 kStripedExtent{32, 32};
constexpr uint32_t kStripedLevels = 4;

// Returns a texture of the device, opaque Rgba8 of kStripedExtent and kStripedLevels levels, that tells how Mipmap
// sampling read it. Its levels down to 2 are columns of white and black, four texels wide in the first and one in level
// 2, and level 3 is gray. A pixel centered on a texel of level 2 reads it white or black in one tap of a footprint 4
// texels across and down, or in taps down a column of a footprint 4 texels across and 8 down. A read that mixes columns
// or levels is neither.
inline PrGpuTexture stripedLevels(PrGpuDevice* device) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, kStripedExtent, PrGpuTextureUsageFlag_Sampled);
    desc.levels = uint8_t(kStripedLevels);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok);
    uint8_t texels[kStripedExtent.x * kStripedExtent.y * 4];
    for (uint32_t level = 0; level < kStripedLevels; ++level) {
        uint32_t size = kStripedExtent.x >> level;
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t x = 0; x < size; ++x) {
                uint8_t value = level == 3 ? 128 : ((x << level) / 4) % 2 == 0 ? 255 : 0;
                uint8_t* texel = texels + (y * size + x) * 4;
                texel[0] = texel[1] = texel[2] = value;
                texel[3] = 255;
            }
        }
        PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{size, size});
        region.level = uint8_t(level);
        prGpuTextureUpload(device, texture, &region, texels, size * 4, 0);
    }
    return texture;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

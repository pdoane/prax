// The textures that tests draw images with. The tests that render in memory share one memory device. The caches hold
// lib/draw's colors (PrTextureValues_Encoded) and realize in the call that asks, so that the list of a test draws its
// images at once.

#pragma once

#include "pr/draw.h"
#include "pr/draw_cpu.h"
#include "pr/gpu_memory.h"
#include "pr/texture_cache.h"

#include "tools/harness/texture_await.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// Returns a cache on `device` of lib/draw's colors. The cache realizes in the call that asks. The caller destroys the
// cache before the device.
inline PrTextureCache* harnessTextureCacheCreate(PrGpuDevice* device) {
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    return prTextureCacheCreate(&desc);
}

// Returns the memory device that the tests that render in memory share. The first use makes the device, and it is kept
// for the process.
inline PrGpuDevice* harnessMemoryDevice() {
    static PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    return device;
}

// Returns the cache on the shared memory device.
inline PrTextureCache* harnessMemoryTextures() {
    static PrTextureCache* textures = harnessTextureCacheCreate(harnessMemoryDevice());
    return textures;
}

// Returns a Texture source of `rect` of the image's texels, realized in `textures`. The source has every mip level if
// `flags` has PrTextureCacheFlag_Levels. Returns a source that draws nothing if the image does not realize. The cache
// holds the source's texture until its next trim, and a list that records the source holds it from then on.
inline PrDrawSource harnessImageSource(PrTextureCache* textures, const PrTextureSource* image, PrRect rect,
        PrTextureCacheFlags flags = 0) {
    PrTextureView view{};
    PrTextureCacheAsk ask = prTextureCacheAskEncoded(flags);
    if (textureCacheAwait(textures, image, ask, &view) != PrTextureCacheState_Ready)
        return PrDrawSource{};
    const PrTexture* texture = nullptr;
    prTextureCacheRealize(textures, image, ask, &texture);
    PrDrawSource source = prDrawSourceTexture(texture, rect, 0);
    prTextureRelease(texture);
    return source;
}

// Returns a texture (PrTexture) that holds the whole of `texture`, a texture of `device` that a test made, with `alpha`
// and `flags`, and a reference for the caller. The texture holds a reference to the GPU texture.
inline PrTexture* harnessTexture(PrGpuDevice* device, PrGpuTexture texture, PrTextureAlpha alpha, PrTextureFlags flags = 0) {
    PrTextureView view = prTextureViewWhole(device, texture, alpha);
    return prTextureCreate(device, &view, flags);
}

// Returns a cpu renderer on the shared memory device, without a glyph decoder. The caller destroys the renderer.
inline PrDrawRenderer* harnessMemoryRenderer() {
    PrDrawCpuOptions options = prDrawCpuOptionsDefault();
    return prDrawCpuCreate(harnessMemoryDevice(), &options);
}

// Returns a CPU renderer on the shared memory device, which lives as long as the process, for writers to rasterize with
// (PrDrawWriterOptions::rasterizer).
inline PrDrawRenderer* harnessRasterizer() {
    static PrDrawRenderer* renderer = harnessMemoryRenderer();
    return renderer;
}

// Returns a source of the image's texels in the cache of the shared memory device. See harnessImageSource.
inline PrDrawSource harnessMemoryImage(const PrTextureSource* image, PrRect rect, PrTextureCacheFlags flags = 0) {
    return harnessImageSource(harnessMemoryTextures(), image, rect, flags);
}

} // namespace harness

PR_ASSUME_NONNULL_END

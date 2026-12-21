// The textures that tests draw images with. The tests that render in memory share one memory device. The caches hold
// lib/draw's colors (PrTextureValues_Encoded) and realize in the call that asks, so that the picture of a test draws
// its images at once.

#pragma once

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

// Returns a texture (PrTexture) that holds the whole of `texture`, a texture of `device` that a test made, with `alpha`
// and `flags`, and a reference for the caller. The texture holds a reference to the GPU texture.
inline PrTexture* harnessTexture(PrGpuDevice* device, PrGpuTexture texture, PrTextureAlpha alpha, PrTextureFlags flags = 0) {
    PrTextureView view = prTextureViewWhole(device, texture, alpha);
    return prTextureCreate(device, &view, flags);
}

} // namespace harness

PR_ASSUME_NONNULL_END

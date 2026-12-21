// Plays rendered by a renderer of lib/draw on the platform's GPU device, and read back.

#pragma once

#include "pr/compress.h"
#include "pr/draw_renderer.h"
#include "pr/image.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace shell {

// A device, a renderer on it, the texture cache of the device, and the decoders of the renderer's bitmap and SVG
// glyphs.
struct DeviceRender;

// Creates the renderer that lib/draw's selector creates for the system's default device, on that device. The renderer's
// glyph decoders decode bitmap glyphs with `images`, and SVG glyphs with `compress`, which must outlive the
// DeviceRender. Returns null if the platform has no device, or the build no renderer for it.
DeviceRender* PR_NULLABLE deviceRenderCreate(const PrImageCodecSet* images, const PrCompressCodecSet* compress);

// Destroys the renderers, the glyph decoder, the cache and the device. Every page that realizes its images in the cache
// must be gone.
void deviceRenderDestroy(DeviceRender* PR_NULLABLE render);

// Returns the texture cache on the renderer's device. A play that the renderer draws realizes its images in this cache.
// The cache realizes each image in the call that first asks for it.
PrTextureCache* deviceRenderTextures(DeviceRender* render);

// Returns the renderer.
PrDrawRenderer* deviceRenderRenderer(DeviceRender* render);

// Renders `play` into a texture of `extent` cleared to transparent, as the cpu renderer starts from transparent pixels,
// and reads it back into `rgba`, `extent` of 8-bit RGBA. Returns false if the render fails.
bool deviceRenderPixels(DeviceRender* render, const PrDrawPlay* play, PrUVec2 extent, uint8_t* rgba);

// Renders `play` as deviceRenderPixels does, with a new renderer on the device, made for this render alone, with the
// same glyph decoders: what a fresh plan of the same play draws, with nothing kept from earlier frames, to check the
// frames of the renderer against. Returns false if the render fails.
bool deviceRenderFresh(DeviceRender* render, const PrDrawPlay* play, PrUVec2 extent, uint8_t* rgba);

// Returns the plan that the frame of the last render of deviceRenderPixels drew (prDrawFramePlan), or null.
const PrDrawPlan* PR_NULLABLE deviceRenderPlan(const DeviceRender* render);

// Returns the counts of the work that the renderer prepared for the last render of deviceRenderPixels
// (prDrawFrameStats).
PrDrawStats deviceRenderStats(const DeviceRender* render);

// Returns the seconds that the device spent on the command buffer of the last render of deviceRenderPixels, which
// prepares and draws its frame, or zero if the device does not time its work (PrGpuFeatureFlag_Timestamps).
double deviceRenderGpuSeconds(const DeviceRender* render);

// Returns the seconds that the CPU spent preparing the frame of the last render of deviceRenderPixels
// (prDrawFramePrepare).
double deviceRenderPrepareSeconds(const DeviceRender* render);

} // namespace shell

PR_ASSUME_NONNULL_END

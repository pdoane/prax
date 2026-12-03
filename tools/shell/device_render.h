// Draw lists rendered by a renderer of lib/draw on the platform's GPU device, and read back.

#pragma once

#include "pr/compress.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/image.h"
#include "pr/texture_cache.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace shell {

// A device, a renderer on it, the texture cache of the device, and the decoder of the renderer's SVG and bitmap glyphs.
struct DeviceRender;

// Creates the renderer of `backend`, which renders on a device, on the system's default device. The renderer's glyph
// decoder decodes SVG and bitmap glyphs with `images` and `compress`, which must outlive the DeviceRender. Returns null
// if the platform has no device that the renderer runs on.
DeviceRender* PR_NULLABLE deviceRenderCreate(PrDrawRendererBackend backend, const PrImageCodecSet* images,
    const PrCompressCodecSet* compress);

// Destroys the renderer, the glyph decoder, the cache and the device. Every page that realizes its images in the cache
// must be gone.
void deviceRenderDestroy(DeviceRender* PR_NULLABLE render);

// Returns the texture cache on the renderer's device. A list that the renderer draws realizes its images in this cache.
// The cache realizes each image in the call that first asks for it.
PrTextureCache* deviceRenderTextures(DeviceRender* render);

// Returns the renderer. A page that the renderer draws makes its canvas bitmaps on the renderer's device, and draws
// into them with it.
PrDrawRenderer* deviceRenderRenderer(DeviceRender* render);

// Renders `list` into a texture of `extent` cleared to transparent, as the cpu renderer starts from transparent pixels,
// and reads it back into `rgba`, `extent` of 8-bit RGBA. Returns false if the render fails.
bool deviceRenderPixels(DeviceRender* render, const PrDrawList* list, PrUVec2 extent, uint8_t* rgba);

// Returns the counts of the work that the renderer prepared for the last render (prDrawFrameStats).
PrDrawStats deviceRenderStats(const DeviceRender* render);

// Returns the seconds that the device spent on the command buffer of the last render, which prepares and draws its
// frame, or zero if the device does not time its work (PrGpuFeatureFlag_Timestamps).
double deviceRenderGpuSeconds(const DeviceRender* render);

// Returns the seconds that the CPU spent preparing the frame of the last render (prDrawFramePrepare).
double deviceRenderPrepareSeconds(const DeviceRender* render);

} // namespace shell

PR_ASSUME_NONNULL_END

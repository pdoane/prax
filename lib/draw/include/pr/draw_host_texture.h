// Host textures: images that the host uploads to the device itself and draws through draw lists, such as a video or
// animation frame.
//
// A texture source suits an image that is drawn repeatedly, because the texture cache renders it once, at its displayed
// size, and evicts it later. A host texture suits an image that is shown briefly and never needed again: the host makes
// each new image, draws it, and releases it.
//
// A host texture is reference-counted. The host holds a reference while the image is shown, and each draw list that
// draws it holds one until the list is cleared or freed. The device must outlive its host textures: the host releases
// them, and clears the lists that draw them, before destroying the device.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_list.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/texture.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A reference-counted image on a device.
typedef struct PrDrawHostTexture PrDrawHostTexture;

// Makes the texture for a host texture's new image on `device`, as prMediaFrameTexture does for a video frame.
// `*texture` is zero or the texture of the previous image, which the function may write into, or release and replace.
// Returns Ok, or the status of a failure, in which case `*texture` is unchanged.
typedef PrStatus (*PrDrawHostTextureMakeFn)(void* PR_NULLABLE context, PrGpuDevice* device, PrGpuTexture* texture);

// Makes a new image with `make` on `device`, as a host texture whose texels have alpha `alpha`, and writes the host
// texture to `*texture` with a reference for the caller.
//
// `*texture` is null or the host texture of a previous image, and the call takes over the caller's reference to it. If
// no one else holds that host texture and it is on `device`, the call reuses it and passes its texture to `make`.
// Otherwise the call releases it and creates a new host texture, passing zero to `make`, so that draw lists that still
// draw the previous image keep it intact.
//
// On failure, `*texture` is unchanged and the call returns the status that `make` returned.
PrStatus prDrawHostTextureUpdate(PrGpuDevice* device, PrTextureAlpha alpha, PrDrawHostTextureMakeFn make,
    void* PR_NULLABLE context, PrDrawHostTexture* PR_NULLABLE* PR_NONNULL texture);

// Adds or drops a reference. The last release frees the texture on its device.
void prDrawHostTextureRetain(PrDrawHostTexture* texture);
void prDrawHostTextureRelease(PrDrawHostTexture* PR_NULLABLE texture);

// Returns the extent of the texture in texels, and the device that it is on.
PrUVec2 prDrawHostTextureExtent(const PrDrawHostTexture* texture);
PrGpuDevice* prDrawHostTextureDevice(const PrDrawHostTexture* texture);

// Returns a source of the whole texture for `list` to draw, and makes the list hold the texture.
PrDrawSource prDrawSourceHostTexture(PrDrawList* list, PrDrawHostTexture* texture);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

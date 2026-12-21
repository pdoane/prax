// Sizing the surfaces of layers, and what of a fill or a mask renders for the pixels that show.

#pragma once

#include "pr/draw.h"
#include "pr/geom.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The maximum distance, in pixels, that a layer's filters reach beyond the layer at full resolution.
constexpr uint32_t kDrawFilterMaxReach = 1024;

// Returns the resolution of a layer, as a fraction of the target's resolution. It is one if `reach`, in target pixels,
// is within kDrawFilterMaxReach. Otherwise it is the resolution that reduces the reach to that limit. A layer whose
// resolution is below one draws at that resolution, and is resampled as it composites.
float drawLayerResolution(float reach);

// Returns the extent in texels of the surface that an area of `extent` renders into, if a unit of the area covers
// `scale` target pixels along each axis. A surface wider or taller than `limit` keeps its aspect ratio at the largest
// extent that fits, and sampling stretches it. Returns zero by zero for an extent or scale with no area, which has no
// surface.
PrUVec2 drawLayerExtent(PrVec2 extent, PrVec2 scale, uint32_t limit);

// Returns the image fill, read only over `visible`, the target pixels where it can show, which `toPixels` maps its
// brush space onto. A fill of a picture keeps, along each axis, only the part of its tile over those pixels and the
// pixels that its filter reads around them, if one copy of its tile holds them all there: the tile itself for tiles
// that do not repeat, of which the part outside the tile is transparent, or that extend by Pad, and any copy for tiles
// that repeat, but a mirrored one. The kept part draws once, so no more of the picture renders than can show, however
// large the tile is. Its edges lie whole texels from its copy's corner, at the largest scale from brush space to the
// pixels, at which a picture renders, so that the picture renders onto the texels that the whole tile would if the tile
// is a whole number of them, and onto texels a fraction of one apart otherwise. The mip levels of a kept part hold less
// of the picture near its edges than the whole tile's. Any other fill, of another source or whose tile shows whole, is
// returned as it is. Over `visible`, the result paints what the fill paints, filtered from those texels.
PrDrawImageFill drawImageFillWithin(const PrDrawImageFill* image, PrAffine2 toPixels, PrIRect visible);

// Returns the mask, read only over `visible`, the pixels of the layer where its result can show, which `toPixels` maps
// the layer's space onto, as drawImageFillWithin keeps an image brush in user space. Any other mask is returned as it
// is.
PrDrawMask drawMaskWithin(const PrDrawMask* mask, PrAffine2 toPixels, PrIRect visible);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

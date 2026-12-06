// What the fragment builder keeps from build to build: the layers of the areas of settled lists that paints sample, and
// the records of embedded lists.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/geom.h"

#include "draw/backends/fragment/src/draw_fragment_walk.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Kept layers
//
// A kept layer is a layer of the build that draws it (FragmentLayer::kept), which its frame keeps (FragmentKeptLayer).
// A later build of the frame reads it by its texture number, as it reads an atlas page: the build has no layer and no
// pass for it.

// Returns the index in the frame's kept layers of the layer of `key`, or kArrayMissing.
uint32_t fragmentFindKept(const FragmentFrameStorage* b, const FragmentKeptKey& key);

// Returns the index in the frame's kept layers of the layer whose texture number is `texture`, or kArrayMissing.
uint32_t fragmentFindKeptTexture(const FragmentFrameStorage* b, uint32_t texture);

// Notes that the build reads the frame's kept layer at `index`. The frame's statistics count a read only of a layer
// that the build did not draw.
void fragmentReadKept(FragmentWalk& w, uint32_t index);

// Keeps the layer that the build drew for `key`, whose texture is `texture`, in the frame.
void fragmentAddKept(FragmentWalk& w, const FragmentKeptKey& key, uint32_t texture);

// Drops the frame's kept layers that its last build drew, whose command buffer was cancelled, and releases their
// textures with the build in progress.
void fragmentDropDrawnKept(FragmentFrameStorage* b);

// Evicts the frame's kept layers that the build did not use: those that no build of the frame has used for
// kKeptIdleBuilds builds, and then, while the frame's kept layers hold more texels than the budget, the least recently
// used. The frame releases their textures.
void fragmentEvictKept(FragmentWalk& w);

// ---------------------------------------------------------------------------------------------------------------------
// List sources

// The maximum number of texels along a side of a list rendered as a source.
constexpr uint32_t kFragmentListTextureMaxSize = 8192;

// A source as a texture: the texture's size, and the source's rectangle of its texels.
struct FragmentSourceTexture {
    uint32_t texture;
    PrGpuTexture hostTexture;                  // the host's texture, instead of `texture`, or zero

    // The host's texture of Y'CbCr, instead of `texture`, as its index in the build's pictures (FragmentYcbcr) plus
    // one, or zero. The driver resolves it into a texture as it prepares the frame.
    uint32_t ycbcr;

    float width;
    float height;
    PrRect texels;
    FragmentAlpha alpha;
};

// Gets the source as a texture: the host's texture, the host's texture of Y'CbCr resolved into one, or a list's area
// rendered into a layer the size of `tile` at `scale` pixels per unit along each axis. A list sampled by Mipmap gets
// every mip level. A host texture has the levels that the host gave it. The layer of a settled list is kept, and a
// later build that renders the same area into a layer of the same extent and precision reads the kept layer instead.
// Returns false if the source has no texture.
bool fragmentSourceTexture(FragmentWalk& w, const PrDrawSource& source, PrRect tile, PrVec2 scale, PrDrawSampling sampling,
    FragmentSourceTexture* out);

// ---------------------------------------------------------------------------------------------------------------------
// Embedded lists

// Frees the kept records of every list, and makes the table `count` entries, a power of two.
void fragmentResizePrepared(Fragment* f, uint32_t count);

// Plays an embedded list, from the records that an earlier build kept for it if they hold, and keeps its records for
// later builds where it can.
void fragmentEmbed(FragmentWalk& w, const PrDrawList* list);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// The fragment draw renderer, which turns a list into instances whose coverage, clips and paint a fragment shader
// evaluates for each pixel, on a GPU device.
//
// It runs on devices of either binding tier of pr/gpu.h, and renders alike on both. Its shaders filter images with the
// hardware's samplers where that is exact, and by reading texels otherwise. With PrGpuFeatureFlag_Bindless, they reach
// the frame's textures and samplers by handle. On a device of slots alone, each kind of texture that an instance reads
// has a slot of its own, and an image's slot holds its sampler, so a run of instances takes a new draw where an
// instance reads a texture or a sampler other than the one in its slot. Such a device needs a Buffer slot and eight
// Texture slots.

#pragma once

#include "pr/base.h"
#include "pr/draw_glyph.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How the coverage of a path is prepared when the path is antialiased, no analytic shape describes it, and its paint is
// not mapped along a stroke. Other paths are tessellated.
enum {
    PrDrawFragmentPaths_Tessellate,     // triangles with a fringe of vertex coverage
    PrDrawFragmentPaths_Strips,         // Bytes coverage where edges pass, and Solid between
    PrDrawFragmentPaths_Tiles,          // Tiles coverage where edges pass, and Solid between
};
typedef uint8_t PrDrawFragmentPaths;

// The smallest side length of a glyph atlas page, in texels. A smaller `atlasSize` is raised to it.
enum { kPrDrawFragmentAtlasMinSize = 64 };

// How the backend draws. A test that compares the backend's optimizations with the paths that they replace creates the
// backend with those paths (pr/draw_fragment_reference.h).
typedef struct PrDrawFragmentOptions {
    PrDrawGlyphDecoder* PR_NULLABLE glyphDecoder;   // draws the glyphs that are pictures; without it, they draw nothing
    PrDrawFragmentPaths paths;

    // The side length of the glyph atlas pages, in texels. A full atlas empties a page that holds no glyph or path that
    // the frame draws, so a host that draws many glyphs in one frame takes larger pages, and a host short of device
    // memory smaller ones.
    uint32_t atlasSize;

    // The texels, over every mip level, that the kept layers of list sources of each frame may hold. A frame keeps the
    // layers that it draws for its own later builds, so two frames that sample one source each keep a layer of it. A
    // layer larger than the budget is not kept. A build that leaves its frame's kept layers past the budget frees those
    // that it did not read, least recently used first, so the layers that one build reads may hold more. A host short
    // of device memory lowers the budget, and pays for it by rendering the sources that it samples again.
    uint64_t sourceBudget;
} PrDrawFragmentOptions;

// Returns options with no glyph decoder, Tiles paths, atlas pages of 1024 texels on a side, and list sources kept
// within a budget of 8M texels.
PrDrawFragmentOptions prDrawFragmentOptionsDefault(void);

// Creates a renderer that renders on `device` into textures. Null options mean the defaults. Returns NotSupported if
// the device cannot run the renderer's shaders, and Lost if the device is lost. On failure, `*out` is null.
PrStatus prDrawFragmentCreate(PrGpuDevice* device, const PrDrawFragmentOptions* PR_NULLABLE options,
    PrDrawRenderer* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

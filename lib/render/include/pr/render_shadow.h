// The shadow map of a directional light, as every frame renderer fits it: the box of the light's space that holds what
// casts shadows, and the view of the map that covers it.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_records.h"
#include "pr/render_scene.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A content's state for one frame (pr/render_content.h).
typedef struct PrRenderContentFrame PrRenderContentFrame;

// The bounds of what casts a light's shadows, as a box of the light's space. In that space, x and y run across the
// light's direction and z runs along it, away from the light. The box holds nothing until a sphere is added to it.
typedef struct PrRenderShadowBounds {
    PrVec3 low;
    PrVec3 high;
    bool any;
} PrRenderShadowBounds;

// Widens the bounds so that they hold a sphere of the world. `toLight` is the light's view matrix, which maps the world
// to the light's space.
void prRenderShadowBoundsAddSphere(PrRenderShadowBounds* bounds, const PrMatrix4* toLight, PrVec3 center, float radius);

// Returns the shadow of a directional light (PrRenderShadowRecord): the view of a shadow map of `mapSize` texels a
// side, which a renderer draws the map in and shades with. Writes the matrix from the world to the clip space of that
// view to `worldToLight`. The caller sets the record's map and light.
//
// The view is a box of the light's space. It holds the sphere that the light names (PrRenderLightDesc::shadowBounds),
// or else every part of `contents` that casts shadows (prRenderContentBounds). The box is square across the light, so
// that each texel is square. Its half width is rounded up to a step between powers of two, and its middle to a whole
// texel. While the bounds move or change a little, as an animation's do, the texels then stay where they were in the
// world, and a shadow's edge does not crawl.
PrRenderShadowRecord prRenderShadowFit(const PrRenderLightDesc* light,
    PrRenderContentFrame* PR_NONNULL const* PR_NULLABLE contents,
    uint32_t contentCount, uint32_t mapSize, PrMatrix4* worldToLight);

// Adds the work that finds the ranges of the depths of `map`, a shadow map of `mapSize` texels a side that the graph
// draws before it, and returns their buffer (pr/render_shadow_ranges.slang), whose handle a renderer gives the shadow's
// record (PrRenderShadowRecord::ranges). A pass that reads the record's map reads the buffer too. A filter of the map
// then learns from a few blocks where all of a disc of the map is nearer to the light than a point, or none of it is,
// and answers as its taps would without them. Adds nothing and returns none on a device without bindless, whose filter
// takes every tap.
PrGpuGraphBuffer prRenderShadowRangesAdd(PrRender* render, PrGpuGraph* graph, PrGpuGraphTexture map, uint32_t mapSize);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

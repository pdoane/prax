// The render features' terrain: a kind of content of the example's own (pr/render_content.h), which every frame
// renderer draws without knowing it. It is a height field over a square of patches (features_terrain_shape.h) whose
// geometry its shader computes (features_terrain.slang). The application creates it once. Prepared for a frame
// (prRenderContentPrepare), it chooses each patch's finest level for the frame's areas of interest, which are the
// frame's views and the volume of its light's shadow, and each view of a renderer selects the patches that it sees, at
// the level that its own pixels ask for, each no finer than the frame prepared.
//
// The terrain draws with one material of the example's shader set, on every device: it reads no buffer, and binds its
// material's textures through slots on a device without bindless as lib/render's mesh content does.

#pragma once

#include "pr/array.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_resource.h"
#include "pr/span.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace render_features {

using namespace pr;

// The terrain of a renderer whose shader set is the example's (RenderFeaturesShaders.h): a content.
struct Terrain;

// Creates the terrain, drawn with `material`, which outlives it, in `render`. It is freed as every content is
// (prRenderContentDestroy), through terrainContent.
Terrain* terrainCreate(PrRender* render, PrRenderMaterial material);

// Returns the terrain as a content.
PrRenderContent* terrainContent(Terrain* terrain);

// Returns the terrain's height at a point of its square in x and z, in meters, as its shader computes it.
float terrainHeight(PrVec2 point);

// What a view selected of the terrain: its patches, and their triangles.
struct TerrainSelection {
    uint32_t patches;
    uint32_t triangles;
};

// Returns what each view selected of the terrain since it was last prepared for a frame, in the order of the
// selections.
Span<const TerrainSelection> terrainSelections(const Terrain* terrain);

} // namespace render_features

PR_ASSUME_NONNULL_END

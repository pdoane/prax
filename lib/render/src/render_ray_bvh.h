// The trees of a ray scene that a device without ray queries traverses in the shader (pr/render_ray_records.h), built
// on the CPU: a mesh's bottom level, from lib/mesh's hierarchy over its triangles (pr/mesh_bvh.h), and a top level over
// the boxes of instances.

#pragma once

#include "pr/raw_array.h"
#include "pr/render_ray_records.h"
#include "pr/render_resource.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A mesh's bottom level: its nodes in preorder, its triangles in the order of its leaves, and the first triangle and
// the number of triangles of each node's subtree, two words for each node, which a refit of deformed vertices reads.
// Each part of the mesh is a geometry of the level, numbered as the mesh's parts are.
struct RenderRayMesh {
    RawArray<PrRenderRayNode> nodes;
    RawArray<PrRenderRayTriangle> triangles;
    RawArray<uint32_t> ranges;                  // by node, two words
};

// Builds the bottom level of a mesh's data. Takes time proportional to the triangles times the depth of lib/mesh's
// tree. Runs on any thread.
RenderRayMesh* renderRayMeshCreate(const PrRenderMeshData& data);

// Frees a bottom level. Null is ignored.
void renderRayMeshDestroy(RenderRayMesh* PR_NULLABLE mesh);

// A box of the world, of an instance of a bottom level.
struct RenderRayBox {
    float min[3];
    float max[3];
};

// Builds a top level over `count` boxes into `nodes`, which it empties first: in preorder, with one box in each leaf,
// whose word names the box by its index. Splits each node at the median of its boxes' centers along the axis on which
// they spread most. Takes time proportional to n log² n for n boxes.
void renderRayTopBuild(const RenderRayBox* boxes, uint32_t count, RawArray<PrRenderRayNode>* nodes);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

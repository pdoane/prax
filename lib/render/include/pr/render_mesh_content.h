// lib/render's mesh content (pr/render_content.h): a scene's instances of meshes, which every frame renderer draws. The
// application creates a scene's content once, and prepares it once in a frame for each graph (prRenderContentPrepare),
// which deforms the scene's instances whose vertices are behind their pose. The scene's records stay on the device
// between frames, and the content reads them as of the frame. For each view of a renderer, the content culls the
// scene's draws on the device and orders its blended draws from the farthest to the nearest. It draws each draw with
// the mesh geometry of its material's layout of attributes (pr/render_mesh.slang), on every device.

#pragma once

#include "pr/base.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_scene.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the content of a scene's instances of meshes, which the application frees (prRenderContentDestroy) before the
// renderer. The content holds the scene's id, not the scene: a scene that does not exist, or no longer does, has a
// frame of no draws. A scene may have several contents, as a scene drawn in two windows' graphs may.
PrRenderContent* prRenderMeshContentCreate(PrRender* render, PrRenderScene scene);

// The vertices that a scene's deforming instances draw, in a graph.
typedef struct PrRenderDeformedBuffers {
    // PrRenderGeometryRecord records, as the deformation writes them. A part of a deforming instance names its range of
    // them (PrRenderPartRecord).
    PrGpuGraphBuffer vertices;

    // Where each of those vertices was one frame earlier, as three floats at the vertex's own index
    // (PrRenderInstanceRecord).
    PrGpuGraphBuffer previousPositions;
} PrRenderDeformedBuffers;

// Returns the vertices that the frame's deformation of a mesh content writes (prRenderContentPrepare), or none for a
// scene in which nothing deforms. A pass of the application's that reads them declares them.
PrRenderDeformedBuffers prRenderMeshContentDeformed(const PrRenderContentFrame* frame);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

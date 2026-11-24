// Clustered lights: the lights of a light set (PrRenderFrameLights) binned into the clusters of a camera's view, so
// that a renderer shades each point by the few lights that reach its cluster instead of every light of the set. A frame
// renderer adds the clusters of each view that it shades (prRenderClustersAdd), and its shaders read a point's lights
// from them (RenderClusterLights, pr/render_lights.slang): by the handles of their buffers on a device with bindless,
// and through the slots that the renderer binds them to on one without it, at the numbers of its pipelines.
//
// Every call is made on the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/camera.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_frame.h"
#include "pr/render_records.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a view's lights are binned into clusters (prRenderClustersAdd): the tiles of the view's target, across and down,
// and the slices of its depth, which are spaced exponentially from `nearDepth` to `farDepth` ahead of the view, the
// first reaching from the eye and the last past `farDepth` to any depth. A cluster lists at most `capacity` lights, and
// drops those past them. A light without a range reaches as far as its intensity gives `cutoff` lux, a positive cutoff,
// which a scene of many such lights sets so that each reaches a few clusters. A cutoff of zero puts such a light in
// every cluster, so that the clusters change no picture.
typedef struct PrRenderClusterOptions {
    PrUVec2 tiles;
    uint32_t slices;
    uint32_t capacity;
    float nearDepth;
    float farDepth;
    float cutoff;
} PrRenderClusterOptions;

// Returns 16 by 9 tiles and 24 slices from 0.1 to 1000 meters, of at most 256 lights each, and a cutoff of zero.
PrRenderClusterOptions prRenderClusterOptionsDefault(void);

// A view's clusters in a graph: the buffer of their lists, the light set's buffer, and the record that the shaders read
// them by (PrRenderClusterRecord), whose handles are zero until the graph records (prRenderClustersRecord). A view of
// an empty light set has no clusters: its `cells` is none.
typedef struct PrRenderClusters {
    PrGpuGraphBuffer cells;
    PrGpuGraphBuffer lights;
    PrRenderClusterRecord record;
} PrRenderClusters;

// Adds the work that bins the point and spot lights of a light set into the clusters of a camera's view, and returns
// the clusters. A light's bounds are its range's sphere, or the sphere about a spot's cone, and a directional light is
// in every cluster. A cluster lists every light whose bounds meet its box, in the set's order, so a point of the view
// is lit by its cluster as by the whole set, as long as no cluster is full. A pass that reads the clusters declares
// `cells` and `lights` (prGpuGraphUseBuffer). Null `options` means the defaults.
PrRenderClusters prRenderClustersAdd(PrRender* render, PrGpuGraph* graph, const PrRenderFrameLights* lights,
    const PrCamera* camera, const PrRenderClusterOptions* PR_NULLABLE options);

// Returns the clusters' record with the handles of their buffers, while the graph records the pass that reads them.
PrRenderClusterRecord prRenderClustersRecord(const PrRenderClusters* clusters, PrGpuGraph* graph);

// Returns the index of the cluster of a record that holds a point of the world, as the shaders find it
// (pr/render_lights.slang).
uint32_t prRenderClusterIndex(const PrRenderClusterRecord* record, PrVec3 point);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

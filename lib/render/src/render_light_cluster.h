// The uniforms of the clustering of a view's lights (render_light_cluster.slang), which C++ fills. C++ and Slang
// compile this file and read the structure as it is written here (pr/render_records.h).

#pragma once

#include "pr/render_records.h"

// The clustering's slots on a device without bindless: the light set's records, a Buffer slot of
// pr/render_lights.slang, and the clusters' lists that it writes, an RwBuffer slot.
#define PR_RENDER_SLOT_LIGHTS 0
#define RENDER_LIGHT_CLUSTER_SLOT_CLUSTERS 0

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// What the clustering reads: the view's clusters, whose `cells` it writes through `cellsWrite`, the three rows of the
// matrix that maps the world to the view's space, the four of the one that maps clip space back to the view's space,
// the depths at which the first and the last slice begin, and the illuminance below which a light without a range is
// taken not to reach a point, or zero for none.
struct RenderLightClusterUniforms {
    PrRenderClusterRecord clusters;
    PrRenderVec4 worldToView[3];
    PrRenderVec4 clipToView[4];
    float nearDepth;
    float farDepth;
    float cutoff;
    uint32_t cellsWrite;
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif

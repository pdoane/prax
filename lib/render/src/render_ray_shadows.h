// What the passes of traced shadows and of motion share (pr/render_ray_shadows.h, prRenderViewFrameMotion).

#pragma once

#include "pr/render_clusters.h"
#include "pr/render_view.h"
#include "pr/span.h"

#include "render/src/render.h"
#include "render/src/render_ray_shadow_uniforms.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns what the passes read of a view's frame.
RenderShadowView renderShadowView(const PrRenderViewFrame* frame);

// Returns a pipeline of traced shadows or of motion, which the call makes if the renderer has not tried to, or zero if
// the device makes none.
PrGpuPipeline renderShadowPipeline(Render* render, RenderShadowPipeline pipeline);

// A texture of the graph that a pass reads or writes, and where the pass's uniforms hold its handle: the sampled
// texture's id, or its storage handle if the pass writes it.
struct RenderShadowBinding {
    PrGpuGraphTexture texture;
    uint32_t offset;            // in bytes, from the start of the uniforms
    bool writes;
};

// Adds a compute pass that runs `pipeline` over `extent` in groups of 8 by 8, with `uniforms` of `size` bytes, which
// the call copies, and the handles of `bindings` written into them while the graph records the pass. With `clusters`,
// the record of the clusters at `clustersOffset` is filled too. Declares the pass's uses of the textures and of the
// clusters, and returns the pass.
PrGpuGraphPass renderShadowPass(Render* render, PrGpuGraph* graph, PrStringView name, PrGpuPipeline pipeline,
    const void* uniforms, uint32_t size, PrUVec2 extent, Span<const RenderShadowBinding> bindings,
    const PrRenderClusters* PR_NULLABLE clusters, uint32_t clustersOffset);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

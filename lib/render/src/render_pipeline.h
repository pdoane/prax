// The pipelines of a renderer's own draws: the display's and the meter's. The renderer makes each one when a draw first
// needs it.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

#include "render/src/render.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The format of a view's color, which a meter's grid shares.
constexpr PrGpuFormat kRenderColorFormat = PrGpuFormat_Rgba16F;

// Returns the pipeline for `key`, which the call makes if the renderer has none. Returns zero if the device makes no
// such pipeline. Any thread calls it.
PrGpuPipeline renderPipelineFor(Render* render, const RenderPipelineKey& key);

// Frees the pipelines.
void renderPipelinesReset(Render* render);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

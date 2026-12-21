// The CPU executor: runs plans (pr/draw_plan.h) on the CPU, into pixels in memory.

#pragma once

#include "pr/draw_cpu.h"
#include "pr/draw_renderer_backend.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates the executor. Images and the target's beneath texture are textures of `device`, which keeps its texels in
// memory; without a device, a plan's images draw nothing.
PrDrawExecutor* drawCpuExecutorCreate(PrGpuDevice* PR_NULLABLE device, const PrDrawCpuOptions& options);

// Frees the texels of the Kept surfaces that the plan releases. A prepare frees them, whether or not its passes run.
void drawCpuFrameRelease(PrDrawExecutorFrame* executorFrame, const PrDrawPlan* plan);

// Runs every pass of the plan in order, once its releases are freed (drawCpuFrameRelease), the Render passes into
// `target`, pixels of the plan's format and extent. `beneath` is what lies beneath the target, or null for transparent.
void drawCpuFrameRun(PrDrawExecutorFrame* executorFrame, const PrDrawPlan* plan, PrPixels target,
    const PrDrawBeneath* PR_NULLABLE beneath);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

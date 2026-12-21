// The interface that executors implement.
//
// lib/draw implements the renderer (pr/draw_renderer.h): its frames, its planner, the surfaces and segments that it
// keeps and what a cancelled command buffer undoes. An executor implements only the running of plans. A backend's
// constructor creates its executor, which a host passes to prDrawRendererCreate, which owns it from then on. Executors
// implement this header; a host uses only the executor's handle.
//
// An executor may instead translate plays into the calls of another API, such as a Canvas 2D context, through the walk
// that translators share (pr/draw_translate.h). Such an executor runs no plan: preparing a frame hands it the play, and
// the renderer plans nothing.

#pragma once

#include "pr/base.h"
#include "pr/draw_plan.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Runs plans on one device.
typedef struct PrDrawExecutor PrDrawExecutor;

// An executor's state for one frame object, at the start of its state. It keeps what it derives from the plans that it
// runs, such as instance records of segments and textures of surfaces, and frees what the frame's latest plan no longer
// references.
//
// `prepareFn` runs the plan's passes that are not Render passes, recording into `target->commands` outside any pass,
// and frees the textures of the plan's releases first. It keeps the texture of each Kept surface that the plan draws
// under the surface's key, and finds under its key each such surface that the plan only reads. `renderFn` runs the
// Render passes into the caller's pass, with the target's pixel (0, 0) at `origin`. A null `statsFn` counts nothing.
// The prepares of all the renderer's frames reach `prepareFn` in the order in which they were planned, which is the
// order in which the executor runs them (pr/draw_plan.h).
//
// The host submits or cancels the commands of a prepare (pr/draw_renderer.h). What an executor keeps for later
// prepares, such as its releases and records of segments, it applies as the prepare runs, or as uploads or device work
// (prGpuCommandsBeginDeviceWork), which run whether the commands are submitted or cancelled, ahead of every command
// buffer submitted after the prepare. Only the Kept surfaces that the prepare draws depend on its commands: when they
// are cancelled, the renderer releases those surfaces in its next plan, and the plan otherwise serves again.
//
// `prepareFn` returns Pending, and records nothing into `target->commands`, while a pipeline that the plan draws with
// compiles and nothing ready stands in for it, unless `waits` is true and the device can wait for it
// (PrGpuFeatureFlag_PipelineWait). What it applied of the plan before that, such as uploads, stays applied: the
// renderer prepares the frame again, and undoes only that the prepare drew no Kept surface.
//
// A translating executor's frame sets `translateFn` in place of `prepareFn`. It receives the play to prepare, which
// stays alive and unchanged as prDrawFramePrepare says, and `renderFn` then receives no plan.
typedef struct PrDrawExecutorFrame {
    void (*destroyFn)(struct PrDrawExecutorFrame* frame);
    PrStatus (*PR_NULLABLE prepareFn)(struct PrDrawExecutorFrame* frame, const PrDrawPlan* plan, const PrDrawTarget* target);
    PrStatus (*PR_NULLABLE translateFn)(struct PrDrawExecutorFrame* frame, const PrDrawPlay* play, const PrDrawTarget* target);
    void (*renderFn)(struct PrDrawExecutorFrame* frame, const PrDrawPlan* PR_NULLABLE plan, PrGpuPass* pass, PrIVec2 origin);
    void (*PR_NULLABLE statsFn)(const struct PrDrawExecutorFrame* frame, PrDrawStats* out);
    bool waits;                     // set by the renderer: its frame waits for pipelines (prDrawFrameSetWaits)
} PrDrawExecutorFrame;

// An executor, at the start of its state. `capabilities` are what the planner plans for. A null `destroyFn` means that
// there is nothing to free.
struct PrDrawExecutor {
    void (*PR_NULLABLE destroyFn)(PrDrawExecutor* executor);
    PrStringView name;
    PrDrawCapabilities capabilities;
    PrGpuDevice* device;
    PrDrawExecutorFrame* PR_NONNULL (*PR_NONNULL frameCreateFn)(PrDrawExecutor* executor);
};

// Creates a renderer that plans for `executor` and runs its plans there, and takes ownership of the executor: the
// renderer destroys it, also on failure. Null options mean the defaults.
PrStatus prDrawRendererCreate(PrDrawExecutor* executor, const PrDrawRendererOptions* PR_NULLABLE options,
    PrDrawRenderer* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

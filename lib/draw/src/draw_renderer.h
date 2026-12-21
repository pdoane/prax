// Renderers' internals: the state of a renderer and of its frames, which the renderer's functions and the executors'
// constructor of a renderer (prDrawRendererCreate) share.

#pragma once

#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/raw_array.h"

#include "draw/src/draw_planner.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DrawFrame;

// A renderer: its planner, which its frames share, and its executor.
struct DrawRenderer {
    PrDrawExecutor* executor;
    PrDrawRendererOptions options;
    DrawPlanner planner;
    RawArray<DrawFrame*> frames;    // the renderer's frames, whose plans' atlas pages stay as they are
    uint64_t nextPlan;              // the id of the next plan
    RawArray<uint8_t> signature;    // scratch: the signature of the play being prepared
};

// A frame: its plan, the Kept surfaces that it keeps, and its executor's frame.
struct DrawFrame {
    DrawRenderer* renderer;
    PrDrawExecutorFrame* executor;
    DrawPlanStorage storage;
    DrawKeptTable kept;
    DrawEnded* PR_NULLABLE ended;  // how the commands of the last prepare end
    bool prepared;
    bool planned;                   // the storage holds a plan, which a steady prepare may use again
    bool waits;                     // prepares wait for pipelines (prDrawFrameSetWaits)

    // What the plan was planned for, which a prepare compares to use the plan again: the play's signature
    // (appendSignature in draw_renderer.cpp), empty for a part.
    RawArray<uint8_t> play;
    PrUVec2 extent;
    PrPixelFormat format;
    PrDrawBeneath beneath;         // what of the target's beneath the plan holds (plannedBeneath)
};

// Creates the renderer's state for an executor, with `options` filled.
DrawRenderer* drawRendererCreate(PrDrawExecutor* executor, const PrDrawRendererOptions& options);

// Prepares a part of a picture as prDrawFramePrepare prepares a play, and returns what it returns.
PrStatus drawFramePreparePart(PrDrawFrame* frame, const DrawPart* part, const PrDrawTarget* target);

// A texture that a render read, with a reference, and its count of changes when the render read it.
struct DrawReadTexture {
    const PrTexture* texture;
    uint64_t changes;
};

// Renders a part of a picture over the caller's pixels, as prDrawRendererRenderPixels renders a play, and returns what
// it returns: a translator rasterizes what its format cannot draw this way. Appends the textures that the render read
// to `read`, if it is not null, each with a reference for the caller.
PrStatus drawRendererRenderPartPixels(PrDrawRenderer* renderer, const DrawPart* part, PrPixels pixels,
    PrPixelFormat format, RawArray<DrawReadTexture>* PR_NULLABLE read);

} // namespace pr_impl

// C opaque types
struct PrDrawRenderer : pr_impl::DrawRenderer {};
struct PrDrawFrame : pr_impl::DrawFrame {};

PR_ASSUME_NONNULL_END

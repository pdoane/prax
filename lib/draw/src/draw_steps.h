// Filters as steps: the planner's evaluation of a layer's filter graph (pr/draw_filter.h) into the plan's steps
// (pr/draw_plan.h), at the resolution that its blurs' reach chooses.

#pragma once

#include "pr/draw_filter.h"
#include "pr/draw_plan.h"
#include "pr/geom.h"

#include "draw/src/draw_planner.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Where a filter's steps go: the plan's storage, into which they add their surfaces, views and steps, and the walk,
// which orders the plan's passes. `passFn` adds a pass of steps after every pass that draws what it reads, the surfaces
// `reads`. `fillFn` draws `brush`, times its opacity, over `area` of the space that `toPixels` maps to the pixels of
// `surface`, transient half floats that nothing has drawn into, in a pass of its own: an Image or a ProgressiveBlur
// node's brush.
struct DrawStepsHost {
    DrawPlanner* planner;
    DrawPlanStorage* storage;
    void* context;
    void (*passFn)(void* context, const PrDrawPlanPass& pass, const uint32_t* reads, uint32_t readCount);
    void (*fillFn)(void* context, uint32_t surface, PrAffine2 toPixels, const PrDrawBrush& brush, PrRect area);
};

// How a filter's last node folds into its layer's composite: a color matrix applied as the result composites over
// `region`, in place of a step.
struct DrawFilterFold {
    bool folded;
    PrAffine4 matrix;
    PrIRect region;
};

// What a filter runs over: its inputs as views plus one (zero for transparent), within `box` of a surface's pixels,
// which `toPixels` maps the layer's space to. Its last node computes only within `shown`. The steps' surfaces name
// `cause`.
struct DrawFilterInputs {
    const PrDrawFilter* filter;
    uint32_t source;
    uint32_t backdrop;
    PrIRect box;
    PrIRect shown;
    PrAffine2 toPixels;
    PrDrawSurfaceCause cause;
};

// Returns how far a filter's steps read beyond what they produce on each side, in the pixels that `toPixels` maps the
// layer's space to: its outset (DrawFilter::outset), and what reduced blurs read past their reach along each of its
// paths, plus a pixel. Each side is at least a pixel.
PrIRect drawFilterReads(const PrDrawFilter* filter, PrAffine2 toPixels);

// Returns the farthest side of drawFilterReads.
int32_t drawFilterReach(const PrDrawFilter* filter, PrAffine2 toPixels);

// Returns `box` widened by what a filter's steps read on each side (drawFilterReads).
PrIRect drawFilterOutsetBox(PrIRect box, const PrDrawFilter* filter, PrAffine2 toPixels);

// Adds the steps of the filter graph through the host `w` and returns the view of its result, plus one, or zero if it
// is transparent. A graph of no nodes returns its source. With `fold`, a last ColorMatrix in sRGB is left to the
// composite, which `fold` describes.
uint32_t drawFilterRun(DrawStepsHost& w, const DrawFilterInputs& inputs, DrawFilterFold* PR_NULLABLE fold);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

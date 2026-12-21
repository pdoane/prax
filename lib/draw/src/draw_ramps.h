// The planner's cache of gradient ramps: what a stream holds of each ramp that it paints (DrawStreamRamp), built once
// for every ramp that a renderer's plans paint. Each stream that paints a ramp copies its pieces and colors, and holds
// a reference to its table, which the plan lists once (PrDrawPlan::ramps). A ramp is a pure function of the inputs that
// drawGradientRampHash names: a gradient's stops, how they mix, and the color it multiplies.

#pragma once

#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/draw_plan.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A ramp as a stream holds it: its pieces, whose colors (PrDrawRampPiece::first) index `colors`, premultiplied with
// alpha in [0, 1], and its table (prDrawPlanRampTable), whose key names it (drawGradientRampHash).
struct DrawRamp {
    const PrDrawRampTable* table;
    const PrDrawRampPiece* pieces;
    uint32_t pieceCount;
    uint32_t colorCount;
    const PrColor* colors;
};

// A renderer's ramps, which keeps each while a stream holds its table, and for a few plans after the last plan that
// painted it. One thread uses it and the streams' references at a time.
struct DrawRamps;

// Creates an empty cache, or frees one.
DrawRamps* drawRampsCreate();
void drawRampsDestroy(DrawRamps* PR_NULLABLE ramps);

// Begins a plan: drops the ramps that no stream holds and no plan painted over the last few plans.
void drawRampsBegin(DrawRamps* ramps);

// Adds a stream's reference to a ramp's table, or releases one. A table outlives its cache while a stream holds it.
void drawRampRetain(const PrDrawRampTable* table);
void drawRampRelease(const PrDrawRampTable* table);

// Returns the ramp of the gradient `brush` times `color` (straight alpha) in sRGB, built the first time a plan paints
// it. It stays valid until the next plan begins.
const DrawRamp& drawRampOf(DrawRamps* ramps, const PrDrawBrush* brush, PrColor color);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

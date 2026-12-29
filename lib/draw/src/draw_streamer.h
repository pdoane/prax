// The streamer: one walk of a play that writes what each pass draws as a stream (draw_stream.h), with no plan of draws
// between the play and the instances that the executor draws.
//
// The walk keeps what it is in as plain values, the space, the clips and the opacity, and gives each leaf's draw to the
// pass's stream as it lowers it. What it keeps of a frame for the next are the stream's fragments, the caches of
// coverage that every frame shares, the atlas and the glyphs', and the frame's Kept surfaces: the color atlas's pages.

#pragma once

#include "draw/src/draw_planner.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Plans the play of `desc`, or its part, into `storage` as passes of streams and of steps, reading and updating the
// frame's Kept surfaces `kept`. A desc of neither plans the target's pass alone.
void drawPlan(DrawPlanner* planner, DrawPlanStorage* storage, DrawKeptTable* kept, const DrawPlanDesc& desc);

// What a plan reads again of its textures for a later prepare of the same play (drawPlanRefresh).
enum {
    DrawPlanRefresh_Same,     // each holds what the plan read, which serves as it is
    DrawPlanRefresh_Resolved, // the images of those that changed sample what they hold now, a plan of its own
    DrawPlanRefresh_Stale,    // pixels that the plan keeps show what one held, which a plan made again draws
};
typedef uint8_t DrawPlanRefresh;

// Reads again what each texture of the storage's plan holds where it changed or animates, and resolves the images that
// sample it, so that the plan draws what they hold with no walk of the play. A pass that samples such an image takes a
// new id, which an executor draws as a pass of its own. Changes nothing if it returns Stale.
DrawPlanRefresh drawPlanRefresh(DrawPlanner* planner, DrawPlanStorage* storage);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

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

} // namespace pr_impl

PR_ASSUME_NONNULL_END

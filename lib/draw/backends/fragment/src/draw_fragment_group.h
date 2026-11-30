// Groups in the fragment builder's walk: the layers that groups with effects draw into, what lies beneath a group for
// its backdrop and its filter, and how a group's layer composites when the group pops, through a projection for a
// projected group and from the host's texture for a group that draws into one.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"

#include "draw/backends/fragment/src/draw_fragment_walk.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Pushes the group that `push` opens, whose contents and pop lie in the `count` commands from `push`. `c` is that
// command as the walk draws it, snapped.
void fragmentPushGroup(FragmentWalk& w, const PrDrawCommand& c, const PrDrawCommand* push, uint32_t count);

// Pops the innermost group. A group that draws into a layer composites the layer, filtered and masked, with its
// operator, blend mode and opacity.
void fragmentPopGroup(FragmentWalk& w);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

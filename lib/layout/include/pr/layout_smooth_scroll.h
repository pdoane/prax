// Smooth scrolls: scroll containers' offsets animated toward their targets (cssom-view-1/#concept-smooth-scroll).
//
// A smooth scroll takes √d / 60 seconds over a distance of d px along its longer axis, at most
// kPrLayoutSmoothScrollMaxTime, eased as CSS's `ease`. A longer scroll takes longer, but less than in proportion, so
// that a short one is quick and a long one is still followed. A scroll that starts while another of the same container
// runs starts from where that one is, toward its own target, over the time of its own distance.
//
// cssom-view-1 leaves the timing to the user agent. Growing with the square root of the distance keeps a long scroll
// short enough to wait for and a short one long enough to follow.

#pragma once

#include "pr/base.h"
#include "pr/layout_tree.h"
#include "pr/layout_unit.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The longest that a smooth scroll takes, in seconds.
PR_CONSTANT double kPrLayoutSmoothScrollMaxTime = 1.5;

// Returns the time, in seconds, that a smooth scroll from `from` to `to` takes.
double prLayoutSmoothScrollTime(PrLayoutVec from, PrLayoutVec to);

// The smooth scrolls of a tree's scroll containers, each by its node, or kPrLayoutNodeNone for the viewport. Times are
// in seconds, on any clock that the caller keeps to.
typedef struct PrLayoutSmoothScrolls PrLayoutSmoothScrolls;

// Creates a set of smooth scrolls with none running, or destroys one.
PrLayoutSmoothScrolls* prLayoutSmoothScrollsCreate(void);
void prLayoutSmoothScrollsDestroy(PrLayoutSmoothScrolls* scrolls);

// Starts a smooth scroll of `node` at `time` from `from`, its offset then, to `to`, in place of one that runs.
void prLayoutSmoothScrollsStart(PrLayoutSmoothScrolls* scrolls, PrLayoutNode node, PrLayoutVec from, PrLayoutVec to,
    double time);

// Writes the target of the smooth scroll of `node` that runs to `out`, and returns true, or returns false if none runs.
bool prLayoutSmoothScrollsTarget(const PrLayoutSmoothScrolls* scrolls, PrLayoutNode node, PrLayoutVec* out);

// Stops the smooth scroll of `node`, if one runs, where it is, as a user's scroll of the container does
// (cssom-view-1/#smooth-scroll-aborted).
void prLayoutSmoothScrollsCancel(PrLayoutSmoothScrolls* scrolls, PrLayoutNode node);

// Gives each smooth scroll's offset at `time` to `apply`, with `arrived` true for one that reaches its target then,
// which no longer runs. Returns true if any still runs, so that the caller plays another frame.
typedef void (*PrLayoutSmoothScrollFn)(void* PR_NULLABLE context, PrLayoutNode node, PrLayoutVec offset, bool arrived);
bool prLayoutSmoothScrollsStep(PrLayoutSmoothScrolls* scrolls, double time, PrLayoutSmoothScrollFn apply,
    void* PR_NULLABLE context);

// Returns true if any smooth scroll runs.
bool prLayoutSmoothScrollsRunning(const PrLayoutSmoothScrolls* scrolls);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

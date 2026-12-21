// Paths: the storage of a path's verbs and points, which its clones share.

#pragma once

#include "pr/atomic.h"
#include "pr/geom.h"
#include "pr/path.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Whether a store's tight bounds are known (PathStore::tight).
enum : uint32_t {
    TightBounds_Unknown,
    TightBounds_Measuring,          // a reader measures them, and the others measure them for themselves meanwhile
    TightBounds_Known,
};
typedef uint32_t TightBounds;

// The verbs and points. Clones share them until one of the clones changes.
struct PathStore {
    Atomic<uint32_t> references;
    Atomic<uint64_t> id;            // the id of the contents, assigned when first requested; zero until then
    Atomic<uint32_t> tightState;    // whether `tight` holds the contents' tight bounds (TightBounds)
    PrRect tight;
    RawArray<PrPathVerb> verbs;
    RawArray<PrVec2> points;
};

// A path: its storage, and where the contour that it builds stands.
struct Path {
    PathStore* store;
    uint32_t contourStart;   // the index of the point at which the last contour started
    bool open;               // true if a contour is open for new segments
};

// Returns true if a clone shares the path's verbs and points (prPathClone). A result of false holds until the path is
// cloned, though a clone that shared them may be destroyed on another thread.
bool pathIsShared(const PrPath* path);

} // namespace pr_impl

// C opaque types
struct PrPath : pr_impl::Path {};

PR_ASSUME_NONNULL_END

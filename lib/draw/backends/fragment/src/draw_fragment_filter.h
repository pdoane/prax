// Filters in the fragment builder: a group's filter graph, evaluated as steps that each draw into a precise layer over
// the group's box. A wide blur halves its input to lower resolutions and expands its result back.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_transform.h"
#include "pr/geom.h"

#include "draw/backends/fragment/src/draw_fragment_walk.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A filter's last node, which a group applies as its layer composites instead of in a step (fragmentRunFilter): a
// transform of straight color in sRGB, over its region.
struct FragmentFilterFold {
    bool folded;
    PrAffine4 matrix;
    PrIRect region;
};

// Evaluates the filter over the layer that `source` names, and returns the layer of its result. `transform` maps the
// group's space to target pixels. A filter without a region computes over the box. The filter is the group's own if
// `cause` is Filter, and its backdrop's if it is Backdrop. The result shows only within `shown`, such as the clip that
// it composites through, so the last node computes nothing outside it, while the nodes before it compute what the last
// one reads.
//
// With `fold`, a last node that transforms straight color in sRGB is not evaluated: the result is its input, and `fold`
// receives the transform and the region where the node produces output, for the composite to apply.
uint32_t fragmentRunFilter(FragmentWalk& w, const PrDrawFilter* filter, uint32_t source, uint32_t backdrop, PrIRect box,
    const PrDrawTransform& transform, PrDrawLayerCause cause, PrIRect shown, FragmentFilterFold* PR_NULLABLE fold = nullptr);

// Returns how far, in target pixels, the filter may move what it reads, under the transform.
int32_t fragmentFilterReach(const PrDrawFilter* filter, const PrDrawTransform& transform);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

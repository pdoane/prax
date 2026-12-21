// The definition of a shadow's coverage in a plan, which prDrawPlanShadowCoverage gives.

#pragma once

#include "pr/draw_plan.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns a shadow's coverage at a point of its quad's local space, as prDrawPlanShadowCoverage defines it.
float drawShadowCoverage(const PrDrawPlanShadowRecord* record, PrVec2 point, PrVec2 dx, PrVec2 dy);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

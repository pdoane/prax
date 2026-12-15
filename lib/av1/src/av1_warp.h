// AV1's warps (AV1 7.11.3): the affine models of motion that global motion and warped motion predict blocks with.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The shears that a warp factors into for its filters (AV1 7.11.3.6, setup_shear), reduced to the precision that the
// filters take, and whether the warp is valid: a warp that shears too far is not used.
struct Av1Shear {
    int32_t alpha;
    int32_t beta;
    int32_t gamma;
    int32_t delta;
    bool valid;                     // warpValid
};

// Returns the shears of the warp `params`, its six parameters, whose parameters 2 and 5 hold 1 << WARPEDMODEL_PREC_BITS
// for the identity. A warp whose parameter 2 is not positive is not valid.
Av1Shear av1SetupShear(const int32_t* params);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

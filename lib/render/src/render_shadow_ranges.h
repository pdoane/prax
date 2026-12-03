// The uniforms of the ranges of a shadow map's depths (render_shadow_ranges.slang), which C++ fills. C++ and Slang
// compile this file and read the structure as it is written here (pr/render_records.h).

#pragma once

#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// What a dispatch reads: the map of `size` texels a side, the ranges' buffer, which it reads by `ranges` and writes
// through `rangesWrite`, and the level that it fills from the one before, or from the map for the first level.
struct RenderShadowRangesUniforms {
    uint32_t map;
    uint32_t ranges;
    uint32_t rangesWrite;
    uint32_t size;
    uint32_t level;
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif

// The engines that lay the flex benchmark's trees out beside lib/layout.

#pragma once

#include "tools/bench/flex_bench/flex_engine.h"

PR_ASSUME_NONNULL_BEGIN

namespace flex_bench {

// The engines beside lib/layout: none in Prax's benchmark (flex_others.cpp), and Yoga and, where the build has Cargo,
// Taffy in the comparison (compare/flex/flex_others.cpp).
std::vector<std::unique_ptr<Engine>> otherEngines();

} // namespace flex_bench

PR_ASSUME_NONNULL_END

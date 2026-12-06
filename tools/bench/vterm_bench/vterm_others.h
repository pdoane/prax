// The engines that the vterm benchmark's workloads are written to beside lib/vterm.

#pragma once

#include "tools/bench/vterm_bench/vterm_engine.h"

#include <memory>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace vterm_bench {

// The engines beside lib/vterm: none in Prax's benchmark (vterm_others.cpp), and libvterm in the comparison
// (compare/vterm/vterm_others.cpp).
std::vector<std::unique_ptr<Engine>> otherEngines();

} // namespace vterm_bench

PR_ASSUME_NONNULL_END

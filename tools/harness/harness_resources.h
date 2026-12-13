// The resources of the tests and the tools.

#pragma once

#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// The program's resources, which the first call creates (pr/resource_select.h) and which live as long as the process.
// Fatal if the build has none.
PrResources* programResources();

} // namespace harness

PR_ASSUME_NONNULL_END

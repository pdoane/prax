// The resources of a program on Windows, beside its executable.

#pragma once

#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the program's resources, <executable>.resources beside its executable, each mapped with a file mapping
// object. Returns null if the system does not name the executable.
PrResources* PR_NULLABLE prResourceWindowsCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

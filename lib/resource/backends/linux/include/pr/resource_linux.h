// The resources of a program on Linux and Android, beside its executable.

#pragma once

#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the program's resources, <executable>.resources beside its executable, each mapped with mmap. Returns null if
// the system does not name the executable (/proc/self/exe).
PrResources* PR_NULLABLE prResourceLinuxCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

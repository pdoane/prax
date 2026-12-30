// The resources of an Android application, in its package.

#pragma once

#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the program's resources, its package's assets (cmake/android_package.cmake), each mapped from the package
// where it is stored without compression. Returns null in a process that no activity started, whose resources are
// beside its executable (pr/resource_linux.h).
PrResources* PR_NULLABLE prResourceAndroidCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// The resources of a program on Apple's platforms, in its bundle.

#pragma once

#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the program's resources: on macOS its application bundle's resources directory, and for a program of UIKit's
// platforms, or one outside an application bundle, such as a tool or a test, <executable>.resources beside its
// executable. Each is mapped with mmap. Returns null if Core Foundation gives the program no main bundle.
PrResources* PR_NULLABLE prResourceAppleCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

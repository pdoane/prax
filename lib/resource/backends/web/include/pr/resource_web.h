// The resources of a program on the web, in Emscripten's file system.

#pragma once

#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates the program's resources: /resources of the file system on a page, which the page fills before the program
// starts, and <script>.resources beside the script under Node.js. Each is mapped with mmap.
PrResources* PR_NULLABLE prResourceWebCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

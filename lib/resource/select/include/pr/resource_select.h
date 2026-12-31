// The selector for lib/resource's backends: it reports which the build includes, and creates the program's resources
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/resource.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The backends of resources. Default uses the backend that the PR_BACKEND_RESOURCE environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend of the build that finds the program's
// resources: an Android application's are in its package, and an Android program's that the shell runs beside it.
enum {
    PrResourceBackend_Default,
    PrResourceBackend_Apple,
    PrResourceBackend_Linux,
    PrResourceBackend_Web,
    PrResourceBackend_Windows,
    PrResourceBackend_Android,
    PrResourceBackend_Count,
};
typedef uint8_t PrResourceBackend;

// Returns the descriptor of the backends of resources (pr/backend.h), which names them and says which the build
// includes.
const PrBackendInterface* prResourceSelectInterface(void);

// Creates the program's resources with `backend`. Returns null if the build does not include the backend, or if the
// backend cannot find where the program is.
PrResources* PR_NULLABLE prResourcesCreate(PrResourceBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

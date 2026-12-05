// The selector for lib/process's backends: it reports which process backends the build includes, and creates a launcher
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/process.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The process backends. Default uses the backend that the PR_BACKEND_PROCESS environment variable names (pr/backend.h),
// or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrProcessBackend_Default,
    PrProcessBackend_Posix,
    PrProcessBackend_Windows,
    PrProcessBackend_Count,
};
typedef uint8_t PrProcessBackend;

// Returns the descriptor of the process backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prProcessSelectInterface(void);

// Creates a launcher with `backend`. Returns null if the build does not include the backend.
PrProcessLauncher* PR_NULLABLE prProcessLauncherCreate(PrProcessBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

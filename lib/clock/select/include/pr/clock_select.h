// The selector for lib/clock's backends: it reports which the build includes, and creates the system's clock with a
// chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/clock.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The backends of the system's clock. Default uses the backend that the PR_BACKEND_CLOCK environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrClockBackend_Default,
    PrClockBackend_Apple,
    PrClockBackend_Posix,
    PrClockBackend_Windows,
    PrClockBackend_Count,
};
typedef uint8_t PrClockBackend;

// Returns the descriptor of the clock backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prClockSelectInterface(void);

// Creates the system's clock with `backend`. Returns null if the build does not include the backend.
PrClock* PR_NULLABLE prClockCreate(PrClockBackend backend);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

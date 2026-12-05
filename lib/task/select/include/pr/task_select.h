// The selector for lib/task's backends: it reports which pool backends the build includes, and creates a pool with a
// chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/task.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The pool backends. Default uses the backend that the PR_BACKEND_TASK environment variable names (pr/backend.h), or,
// if the variable is unset or empty, the first backend that the build includes.
enum {
    PrTaskPoolBackend_Default,
    PrTaskPoolBackend_Builtin,
    PrTaskPoolBackend_Count,
};
typedef uint8_t PrTaskPoolBackend;

// Returns the descriptor of the pool backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prTaskPoolSelectInterface(void);

// Creates a pool of `threads` worker threads with `backend`. `threads` may be zero. A loop runs on at most `threads +
// 1` threads, counting the caller's. Returns null if the build does not include the backend.
PrTaskPool* PR_NULLABLE prTaskPoolCreate(PrTaskPoolBackend backend, uint32_t threads);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// The selector for lib/net's backends: it reports which network backends the build includes, and creates a network with
// a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/clock.h"
#include "pr/net.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The network backends. Default uses the backend that the PR_BACKEND_NET environment variable names (pr/backend.h), or,
// if the variable is unset or empty, the first backend that the build includes.
enum {
    PrNetBackend_Default,
    PrNetBackend_Sockets,
    PrNetBackend_Null,
    PrNetBackend_Count,
};
typedef uint8_t PrNetBackend;

// Returns the descriptor of the network backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prNetSelectInterface(void);

// Creates a network with `backend`, whose timers count by `clock`, which must outlive it. Each backend's header
// documents what its loop is. Returns null if the build does not include the backend.
PrNet* PR_NULLABLE prNetCreate(PrNetBackend backend, PrClock* clock);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

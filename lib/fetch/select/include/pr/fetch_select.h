// The selector for lib/fetch's backends: it reports which fetch backends the build includes, and creates a fetch
// network with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/fetch.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The fetch backends. Default uses the backend that the PR_BACKEND_FETCH environment variable names (pr/backend.h), or,
// if the variable is unset or empty, the first backend that the build includes.
enum {
    PrFetchNetworkBackend_Default,
    PrFetchNetworkBackend_Builtin,
    PrFetchNetworkBackend_Count,
};
typedef uint8_t PrFetchNetworkBackend;

// Returns the descriptor of the fetch backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prFetchNetworkSelectInterface(void);

// Creates a fetch network with `backend`, as `desc` describes. Each backend's header documents what it can fetch.
// Returns null if the build does not include the backend, or, for Default, if PR_BACKEND_FETCH names a backend that is
// unknown or not built (prBackendFromEnvironment). The HTTP client, codec set and cache store in `desc` must outlive
// the network.
PrFetchNetwork* PR_NULLABLE prFetchNetworkCreate(PrFetchNetworkBackend backend, const PrFetchNetworkDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

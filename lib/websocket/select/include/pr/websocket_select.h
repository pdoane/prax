// The selector for lib/websocket's backends: it reports which WebSocket backends the build includes, and creates a
// WebSocket network with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/websocket.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The WebSocket backends. Default uses the backend that the PR_BACKEND_WEBSOCKET environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrWebSocketNetworkBackend_Default,
    PrWebSocketNetworkBackend_Builtin,
    PrWebSocketNetworkBackend_Count,
};
typedef uint8_t PrWebSocketNetworkBackend;

// Returns the descriptor of the WebSocket backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prWebSocketNetworkSelectInterface(void);

// Creates a WebSocket network with `backend`, as `desc` describes. Each backend's header documents how it connects.
// Returns null if the build does not include the backend. The network and TLS provider in `desc` must outlive it.
PrWebSocketNetwork* PR_NULLABLE prWebSocketNetworkCreate(PrWebSocketNetworkBackend backend,
    const PrWebSocketNetworkDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

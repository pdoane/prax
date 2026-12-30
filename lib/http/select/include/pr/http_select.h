// The selector for lib/http's backends: it reports which HTTP backends the build includes, and creates an HTTP client
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/http.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The HTTP backends. Default uses the backend that the PR_BACKEND_HTTP environment variable names (pr/backend.h), or,
// if the variable is unset or empty, the first backend that the build includes.
enum {
    PrHttpBackend_Default,
    PrHttpBackend_Builtin,
    PrHttpBackend_Android,      // the system's HttpsURLConnection, in Java
    PrHttpBackend_Count,
};
typedef uint8_t PrHttpBackend;

// Returns the descriptor of the HTTP backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prHttpSelectInterface(void);

// Creates an HTTP client with `backend`, as `desc` describes. Each backend's header documents how it connects. Returns
// null if the build does not include the backend, or if it cannot run in this process or connect as `desc` describes.
// The network and TLS provider in `desc` must outlive the client.
PrHttp* PR_NULLABLE prHttpCreate(PrHttpBackend backend, const PrHttpDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

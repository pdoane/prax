// The selector for lib/tls's backends: it reports which TLS backends the build includes, and creates a TLS provider
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/tls.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The TLS backends. Default uses the backend that the PR_BACKEND_TLS environment variable names (pr/backend.h), or, if
// the variable is unset or empty, the first backend that the build includes.
enum {
    PrTlsBackend_Default,
    PrTlsBackend_Apple,         // Network.framework
    PrTlsBackend_Schannel,
    PrTlsBackend_Openssl,
    PrTlsBackend_Android,       // the system's SSLEngine, in Java
    PrTlsBackend_Count,
};
typedef uint8_t PrTlsBackend;

// Returns the descriptor of the TLS backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prTlsSelectInterface(void);

// Creates a TLS provider, which makes sessions over `net`, with `backend`. Each backend's header documents what its
// sessions do. Returns null if the build does not include the backend, or if it cannot run in this process. `net` must
// outlive the provider.
PrTls* PR_NULLABLE prTlsCreate(PrTlsBackend backend, PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

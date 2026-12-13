// The selector for lib/credential's backends: it reports which secret stores the build includes, and creates a store
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/credential.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The secret stores. Default uses the backend that the PR_BACKEND_CREDENTIAL environment variable names (pr/backend.h),
// or, if the variable is unset or empty, the platform's store. A build without a platform store has no Default: the
// memory store is never chosen implicitly, because it would lose the secrets that the program means to keep.
enum {
    PrCredentialBackend_Default,
    PrCredentialBackend_Keychain,   // the Keychain of Apple's platforms
    PrCredentialBackend_Windows,    // the Credential Manager of Windows
    PrCredentialBackend_Memory,     // the program's memory, which it loses when it exits
    PrCredentialBackend_Count,
};
typedef uint8_t PrCredentialBackend;

// Returns the descriptor of the secret stores (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prCredentialSelectInterface(void);

// Creates a store for the secrets of `service` with `backend`. Returns null if the build does not include the backend.
// For Default, it also returns null if the build has no platform store, or if PR_BACKEND_CREDENTIAL names a backend
// that is unknown or not built (prBackendFromEnvironment).
PrCredentialStore* PR_NULLABLE prCredentialStoreCreate(PrCredentialBackend backend, PrStringView service);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

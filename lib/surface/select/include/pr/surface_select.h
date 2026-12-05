// The selector for lib/surface's backends: it reports which session backends the build includes, and creates a session
// with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/status.h"
#include "pr/surface.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The session backends. Default uses the backend that the PR_BACKEND_SURFACE environment variable names (pr/backend.h),
// or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrSurfaceSessionBackend_Default,
    PrSurfaceSessionBackend_CompositorServices,
    PrSurfaceSessionBackend_Count,
};
typedef uint8_t PrSurfaceSessionBackend;

// Returns the descriptor of the session backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prSurfaceSessionSelectInterface(void);

// Creates a session with `backend` over the native objects in `desc`. Returns NotSupported if the build does not
// include the backend or the system has no immersive display that the backend can drive, and InvalidData if `desc`
// lacks a native object that the backend needs. For Default, it also fails as prBackendFromEnvironment does.
PrStatus prSurfaceSessionCreate(PrSurfaceSessionBackend backend, const PrSurfaceSessionDesc* desc,
    PrSurfaceSession* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

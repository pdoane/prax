// The selector for lib/app's backends: it reports which application backends the build includes, and creates an
// application with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/app_application.h"
#include "pr/backend.h"
#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The application backends. Default uses the backend that the PR_BACKEND_APP environment variable names (pr/backend.h),
// or, if the variable is unset or empty, the platform's backend: on Linux, Wayland's where a compositor answers, and
// otherwise X11's. A program can also supply its own backend (pr/app_backend.h).
enum {
    PrAppBackend_Default,
    PrAppBackend_AppKit,
    PrAppBackend_UiKit,
    PrAppBackend_Win32,
    PrAppBackend_Web,
    PrAppBackend_Wayland,
    PrAppBackend_X11,
    PrAppBackend_Android,
    PrAppBackend_Count,
};
typedef uint8_t PrAppBackend;

// Returns the descriptor of the application backends (pr/backend.h), which names them and says which the build
// includes.
const PrBackendInterface* prAppSelectInterface(void);

// Creates an application with `backend`. Null options mean the defaults. The environment variable PR_APP_WINDOW_MODEL,
// if it names a window model (prAppWindowModelName, as in "Multiple"), is the most that the application has, whatever
// the options ask for. At Multiple, the application's popups and dialogs draw in the frames of its windows, where its
// screenshots see them. Returns null if the build does not include the backend, or if the backend cannot run in the
// current environment, as the web backend cannot outside a web page. For Default, it also returns null if
// PR_BACKEND_APP names a backend that is unknown or not built (prBackendFromEnvironment).
PrApp* PR_NULLABLE prAppCreate(PrAppBackend backend, const PrAppOptions* PR_NULLABLE options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

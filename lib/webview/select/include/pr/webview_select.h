// The selector for lib/webview's backends: it reports which web view backends the build includes, and creates a web
// view with a chosen backend. Only programs link it, because a library never creates a backend.

#pragma once

#include "pr/backend.h"
#include "pr/base.h"
#include "pr/webview.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The web view backends. Default uses the backend that the PR_BACKEND_WEBVIEW environment variable names
// (pr/backend.h), or, if the variable is unset or empty, the first backend that the build includes.
enum {
    PrWebViewBackend_Default,
    PrWebViewBackend_WebKit,
    PrWebViewBackend_WebView2,
    PrWebViewBackend_Count,
};
typedef uint8_t PrWebViewBackend;

// Returns the descriptor of the web view backends (pr/backend.h), which names them and says which the build includes.
const PrBackendInterface* prWebViewSelectInterface(void);

// Creates a web view with `backend`, as `desc` describes. The view is empty until a page loads. Its pages keep no data
// after the view is destroyed, and render at full speed whether or not they are visible. Returns NotSupported if the
// build does not include the backend or the system lacks the backend's engine. On failure, `*out` is null.
PrStatus prWebViewCreate(PrWebViewBackend backend, const PrWebViewDesc* desc, PrWebView* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

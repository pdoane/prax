// The selector for lib/webview's backends.

#include "pr/webview_select.h"

#include "pr/assert.h"

#if defined(PR_WEBVIEW_HAS_WEBKIT)
#include "pr/webview_webkit.h"
#endif
#if defined(PR_WEBVIEW_HAS_WEBVIEW2)
#include "pr/webview_webview2.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrWebViewBackend_Count] = {"default", "webkit", "webview2"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrWebViewBackend kBuilt[] = {
#if defined(PR_WEBVIEW_HAS_WEBKIT)
    PrWebViewBackend_WebKit,
#endif
#if defined(PR_WEBVIEW_HAS_WEBVIEW2)
    PrWebViewBackend_WebView2,
#endif
    PrWebViewBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrWebViewBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "webview",
    .names = kBackendNames,
    .count = PrWebViewBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prWebViewSelectInterface(void) {
    return &kInterface;
}

PrStatus prWebViewCreate(PrWebViewBackend backend, const PrWebViewDesc* desc, PrWebView* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PR_ASSERT(desc->pixelRatio >= 0);
    PrStatus status = PrStatus_NotSupported;
    if (backend == PrWebViewBackend_Default) {
        uint32_t environment = 0;
        PrStatus chosen = prBackendFromEnvironment(&kInterface, &environment, nullptr);
        if (chosen != PrStatus_Ok)
            return chosen;
        backend = environment != PrWebViewBackend_Default ? PrWebViewBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_WEBVIEW_HAS_WEBKIT)
        case PrWebViewBackend_WebKit: status = prWebViewWebKitCreate(desc, out); break;
#endif
#if defined(PR_WEBVIEW_HAS_WEBVIEW2)
        case PrWebViewBackend_WebView2: status = prWebViewWebView2Create(desc, out); break;
#endif
        default:
            (void)desc;
            break;
    }
    PR_ASSERT((status == PrStatus_Ok) == (*out != nullptr));
    return status;
}

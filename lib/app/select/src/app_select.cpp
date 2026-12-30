// The selector for lib/app's backends.

#include "pr/app_select.h"

#include "pr/environment.h"

#if defined(PR_APP_HAS_APPKIT)
#include "pr/app_appkit.h"
#endif
#if defined(PR_APP_HAS_UIKIT)
#include "pr/app_uikit.h"
#endif
#if defined(PR_APP_HAS_ANDROID)
#include "pr/app_android.h"
#endif
#if defined(PR_APP_HAS_WIN32)
#include "pr/app_win32.h"
#endif
#if defined(PR_APP_HAS_WEB)
#include "pr/app_web.h"
#endif
#if defined(PR_APP_HAS_WAYLAND)
#include "pr/app_wayland.h"
#endif
#if defined(PR_APP_HAS_X11)
#include "pr/app_x11.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrAppBackend_Count] = {
    "default", "appkit", "uikit", "win32", "web", "wayland", "x11", "android",
};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first that
// runs in the environment.
constexpr PrAppBackend kBuilt[] = {
#if defined(PR_APP_HAS_APPKIT)
    PrAppBackend_AppKit,
#endif
#if defined(PR_APP_HAS_UIKIT)
    PrAppBackend_UiKit,
#endif
#if defined(PR_APP_HAS_ANDROID)
    PrAppBackend_Android,
#endif
#if defined(PR_APP_HAS_WIN32)
    PrAppBackend_Win32,
#endif
#if defined(PR_APP_HAS_WEB)
    PrAppBackend_Web,
#endif
#if defined(PR_APP_HAS_WAYLAND)
    PrAppBackend_Wayland,
#endif
#if defined(PR_APP_HAS_X11)
    PrAppBackend_X11,
#endif
    PrAppBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrAppBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "app",
    .names = kBackendNames,
    .count = PrAppBackend_Count,
    .built = builtMask(),
};

// Returns `asked`, at most the window model that PR_APP_WINDOW_MODEL names. A value that names no model caps nothing.
PrAppWindowModel cappedWindowModel(PrAppWindowModel asked) {
    PrRawString named = prEnvironmentVariable("PR_APP_WINDOW_MODEL");
    PrAppWindowModel model = asked;
    for (uint32_t cap = PrAppWindowModel_Single; cap < asked; ++cap) {
        if (prRawStringView(&named) == prAppWindowModelName(PrAppWindowModel(cap)))
            model = PrAppWindowModel(cap);
    }
    prRawStringReset(&named);
    return model;
}

// Creates an application with `backend`, or returns null if the build lacks it or it does not run here.
PrApp* PR_NULLABLE createApp(PrAppBackend backend, const PrAppOptions& chosen) {
    // A build without a backend has no use for the options.
    (void)chosen;
    switch (backend) {
#if defined(PR_APP_HAS_APPKIT)
        case PrAppBackend_AppKit: return prAppAppKitCreate(&chosen);
#endif
#if defined(PR_APP_HAS_UIKIT)
        case PrAppBackend_UiKit: return prAppUiKitCreate(&chosen);
#endif
#if defined(PR_APP_HAS_ANDROID)
        case PrAppBackend_Android: return prAppAndroidCreate(&chosen);
#endif
#if defined(PR_APP_HAS_WIN32)
        case PrAppBackend_Win32: return prAppWin32Create(&chosen);
#endif
#if defined(PR_APP_HAS_WEB)
        case PrAppBackend_Web: return prAppWebCreate(&chosen, nullptr);
#endif
#if defined(PR_APP_HAS_WAYLAND)
        case PrAppBackend_Wayland: return prAppWaylandCreate(&chosen);
#endif
#if defined(PR_APP_HAS_X11)
        case PrAppBackend_X11: return prAppX11Create(&chosen);
#endif
        default: return nullptr;
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prAppSelectInterface(void) {
    return &kInterface;
}

PrApp* PR_NULLABLE prAppCreate(PrAppBackend backend, const PrAppOptions* PR_NULLABLE options) {
    PrAppOptions chosen = options != nullptr ? *options : prAppOptionsDefault();
    chosen.windowModel = cappedWindowModel(chosen.windowModel);
    if (backend == PrAppBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = PrAppBackend(environment);
    }
    if (backend != PrAppBackend_Default)
        return createApp(backend, chosen);
    for (PrAppBackend built : kBuilt) {
        if (PrApp* app = createApp(built, chosen))
            return app;
    }
    return nullptr;
}

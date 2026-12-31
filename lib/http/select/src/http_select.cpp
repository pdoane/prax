// The selector for lib/http's backends.

#include "pr/http_select.h"

#if defined(PR_HTTP_HAS_ANDROID)
#include "pr/http_android.h"
#endif
#if defined(PR_HTTP_HAS_BUILTIN)
#include "pr/http_builtin.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrHttpBackend_Count] = {"default", "builtin", "android"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrHttpBackend kBuilt[] = {
#if defined(PR_HTTP_HAS_BUILTIN)
    PrHttpBackend_Builtin,
#endif
#if defined(PR_HTTP_HAS_ANDROID)
    PrHttpBackend_Android,
#endif
    PrHttpBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrHttpBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "http",
    .names = kBackendNames,
    .count = PrHttpBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prHttpSelectInterface(void) {
    return &kInterface;
}

PrHttp* PR_NULLABLE prHttpCreate(PrHttpBackend backend, const PrHttpDesc* desc) {
    if (backend == PrHttpBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrHttpBackend_Default ? PrHttpBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_HTTP_HAS_BUILTIN)
        case PrHttpBackend_Builtin: return prHttpBuiltinCreate(desc);
#endif
#if defined(PR_HTTP_HAS_ANDROID)
        case PrHttpBackend_Android: return prHttpAndroidCreate(desc);
#endif
        default: return nullptr;
    }
}

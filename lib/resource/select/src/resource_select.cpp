// The selector for lib/resource's backends.

#include "pr/resource_select.h"

#if defined(PR_RESOURCE_HAS_APPLE)
#include "pr/resource_apple.h"
#endif
#if defined(PR_RESOURCE_HAS_LINUX)
#include "pr/resource_linux.h"
#endif
#if defined(PR_RESOURCE_HAS_WEB)
#include "pr/resource_web.h"
#endif
#if defined(PR_RESOURCE_HAS_WINDOWS)
#include "pr/resource_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrResourceBackend_Count] = {"default", "apple", "linux", "web", "windows"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrResourceBackend kBuilt[] = {
#if defined(PR_RESOURCE_HAS_APPLE)
    PrResourceBackend_Apple,
#endif
#if defined(PR_RESOURCE_HAS_LINUX)
    PrResourceBackend_Linux,
#endif
#if defined(PR_RESOURCE_HAS_WEB)
    PrResourceBackend_Web,
#endif
#if defined(PR_RESOURCE_HAS_WINDOWS)
    PrResourceBackend_Windows,
#endif
    PrResourceBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrResourceBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "resource",
    .names = kBackendNames,
    .count = PrResourceBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prResourceSelectInterface(void) {
    return &kInterface;
}

PrResources* PR_NULLABLE prResourcesCreate(PrResourceBackend backend) {
    if (backend == PrResourceBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrResourceBackend_Default ? PrResourceBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_RESOURCE_HAS_APPLE)
        case PrResourceBackend_Apple: return prResourceAppleCreate();
#endif
#if defined(PR_RESOURCE_HAS_LINUX)
        case PrResourceBackend_Linux: return prResourceLinuxCreate();
#endif
#if defined(PR_RESOURCE_HAS_WEB)
        case PrResourceBackend_Web: return prResourceWebCreate();
#endif
#if defined(PR_RESOURCE_HAS_WINDOWS)
        case PrResourceBackend_Windows: return prResourceWindowsCreate();
#endif
        default: return nullptr;
    }
}

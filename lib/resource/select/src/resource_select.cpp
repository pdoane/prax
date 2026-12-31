// The selector for lib/resource's backends.

#include "pr/resource_select.h"

#if defined(PR_RESOURCE_HAS_ANDROID)
#include "pr/resource_android.h"
#endif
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

constexpr PrStringView kBackendNames[PrResourceBackend_Count] = {"default", "apple", "linux", "web", "windows", "android"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first that
// finds the program's resources, so in a build without backends it creates nothing.
constexpr PrResourceBackend kBuilt[] = {
#if defined(PR_RESOURCE_HAS_ANDROID)
    PrResourceBackend_Android,
#endif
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

// Creates the resources with `backend`, or returns null if the build lacks it or it finds none.
PrResources* PR_NULLABLE createResources(PrResourceBackend backend) {
    switch (backend) {
#if defined(PR_RESOURCE_HAS_ANDROID)
        case PrResourceBackend_Android: return prResourceAndroidCreate();
#endif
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
        backend = PrResourceBackend(environment);
    }
    if (backend != PrResourceBackend_Default)
        return createResources(backend);
    for (PrResourceBackend built : kBuilt) {
        if (PrResources* resources = createResources(built))
            return resources;
    }
    return nullptr;
}

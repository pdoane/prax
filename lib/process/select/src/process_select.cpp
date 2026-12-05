// The selector for lib/process's backends.

#include "pr/process_select.h"

#if defined(PR_PROCESS_HAS_POSIX)
#include "pr/process_posix.h"
#endif
#if defined(PR_PROCESS_HAS_WINDOWS)
#include "pr/process_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrProcessBackend_Count] = {"default", "posix", "windows"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrProcessBackend kBuilt[] = {
#if defined(PR_PROCESS_HAS_POSIX)
    PrProcessBackend_Posix,
#endif
#if defined(PR_PROCESS_HAS_WINDOWS)
    PrProcessBackend_Windows,
#endif
    PrProcessBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrProcessBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "process",
    .names = kBackendNames,
    .count = PrProcessBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prProcessSelectInterface(void) {
    return &kInterface;
}

PrProcessLauncher* PR_NULLABLE prProcessLauncherCreate(PrProcessBackend backend) {
    if (backend == PrProcessBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrProcessBackend_Default ? PrProcessBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_PROCESS_HAS_POSIX)
        case PrProcessBackend_Posix: return prProcessPosixCreate();
#endif
#if defined(PR_PROCESS_HAS_WINDOWS)
        case PrProcessBackend_Windows: return prProcessWindowsCreate();
#endif
        default: return nullptr;
    }
}

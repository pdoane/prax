// The selector for lib/clock's backends.

#include "pr/clock_select.h"

#if defined(PR_CLOCK_HAS_APPLE)
#include "pr/clock_apple.h"
#endif
#if defined(PR_CLOCK_HAS_POSIX)
#include "pr/clock_posix.h"
#endif
#if defined(PR_CLOCK_HAS_WINDOWS)
#include "pr/clock_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrClockBackend_Count] = {"default", "apple", "posix", "windows"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrClockBackend kBuilt[] = {
#if defined(PR_CLOCK_HAS_APPLE)
    PrClockBackend_Apple,
#endif
#if defined(PR_CLOCK_HAS_POSIX)
    PrClockBackend_Posix,
#endif
#if defined(PR_CLOCK_HAS_WINDOWS)
    PrClockBackend_Windows,
#endif
    PrClockBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrClockBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "clock",
    .names = kBackendNames,
    .count = PrClockBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prClockSelectInterface(void) {
    return &kInterface;
}

PrClock* PR_NULLABLE prClockCreate(PrClockBackend backend) {
    if (backend == PrClockBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrClockBackend_Default ? PrClockBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_CLOCK_HAS_APPLE)
        case PrClockBackend_Apple: return prClockAppleCreate();
#endif
#if defined(PR_CLOCK_HAS_POSIX)
        case PrClockBackend_Posix: return prClockPosixCreate();
#endif
#if defined(PR_CLOCK_HAS_WINDOWS)
        case PrClockBackend_Windows: return prClockWindowsCreate();
#endif
        default: return nullptr;
    }
}

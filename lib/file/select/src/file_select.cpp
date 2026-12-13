// The selector for lib/file's backends.

#include "pr/file_select.h"

#if defined(PR_FILE_HAS_POSIX)
#include "pr/file_posix.h"
#endif
#if defined(PR_FILE_HAS_WINDOWS)
#include "pr/file_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrFileBackend_Count] = {"default", "posix", "windows"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrFileBackend kBuilt[] = {
#if defined(PR_FILE_HAS_POSIX)
    PrFileBackend_Posix,
#endif
#if defined(PR_FILE_HAS_WINDOWS)
    PrFileBackend_Windows,
#endif
    PrFileBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrFileBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "file",
    .names = kBackendNames,
    .count = PrFileBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prFileSelectInterface(void) {
    return &kInterface;
}

PrFileSystem* PR_NULLABLE prFileSystemCreate(PrFileBackend backend) {
    if (backend == PrFileBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrFileBackend_Default ? PrFileBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_FILE_HAS_POSIX)
        case PrFileBackend_Posix: return prFilePosixCreate();
#endif
#if defined(PR_FILE_HAS_WINDOWS)
        case PrFileBackend_Windows: return prFileWindowsCreate();
#endif
        default: return nullptr;
    }
}

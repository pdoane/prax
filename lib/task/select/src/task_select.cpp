// The selector for lib/task's backends.

#include "pr/task_select.h"

#if defined(PR_TASK_HAS_BUILTIN)
#include "pr/task_builtin.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrTaskPoolBackend_Count] = {"default", "builtin"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrTaskPoolBackend kBuilt[] = {
#if defined(PR_TASK_HAS_BUILTIN)
    PrTaskPoolBackend_Builtin,
#endif
    PrTaskPoolBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrTaskPoolBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "task",
    .names = kBackendNames,
    .count = PrTaskPoolBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prTaskPoolSelectInterface(void) {
    return &kInterface;
}

PrTaskPool* PR_NULLABLE prTaskPoolCreate(PrTaskPoolBackend backend, uint32_t threads) {
    if (backend == PrTaskPoolBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrTaskPoolBackend_Default ? PrTaskPoolBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_TASK_HAS_BUILTIN)
        case PrTaskPoolBackend_Builtin: return prTaskBuiltinCreate(threads);
#endif
        default: (void)threads; return nullptr;
    }
}

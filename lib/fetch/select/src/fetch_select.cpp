// The selector for lib/fetch's backends.

#include "pr/fetch_select.h"

#if defined(PR_FETCH_HAS_BUILTIN)
#include "pr/fetch_builtin.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrFetchNetworkBackend_Count] = {"default", "builtin"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrFetchNetworkBackend kBuilt[] = {
#if defined(PR_FETCH_HAS_BUILTIN)
    PrFetchNetworkBackend_Builtin,
#endif
    PrFetchNetworkBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrFetchNetworkBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "fetch",
    .names = kBackendNames,
    .count = PrFetchNetworkBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prFetchNetworkSelectInterface(void) {
    return &kInterface;
}

PrFetchNetwork* PR_NULLABLE prFetchNetworkCreate(PrFetchNetworkBackend backend, const PrFetchNetworkDesc* desc) {
    // A build without a backend has no use for the description.
    (void)desc;
    if (backend == PrFetchNetworkBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrFetchNetworkBackend_Default ? PrFetchNetworkBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_FETCH_HAS_BUILTIN)
        case PrFetchNetworkBackend_Builtin: return prFetchBuiltinCreate(desc);
#endif
        default: return nullptr;
    }
}

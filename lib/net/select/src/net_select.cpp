// The selector for lib/net's backends.

#include "pr/net_select.h"

#if defined(PR_NET_HAS_SOCKETS)
#include "pr/net_sockets.h"
#endif
#if defined(PR_NET_HAS_NULL)
#include "pr/net_null.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrNetBackend_Count] = {"default", "sockets", "null"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrNetBackend kBuilt[] = {
#if defined(PR_NET_HAS_SOCKETS)
    PrNetBackend_Sockets,
#endif
#if defined(PR_NET_HAS_NULL)
    PrNetBackend_Null,
#endif
    PrNetBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrNetBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "net",
    .names = kBackendNames,
    .count = PrNetBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prNetSelectInterface(void) {
    return &kInterface;
}

PrNet* PR_NULLABLE prNetCreate(PrNetBackend backend, PrClock* clock) {
    if (backend == PrNetBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrNetBackend_Default ? PrNetBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_NET_HAS_SOCKETS)
        case PrNetBackend_Sockets: return prNetSocketsCreate(clock);
#endif
#if defined(PR_NET_HAS_NULL)
        case PrNetBackend_Null: return prNetNullCreate(clock);
#endif
        default: return nullptr;
    }
}

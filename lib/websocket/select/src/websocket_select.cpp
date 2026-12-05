// The selector for lib/websocket's backends.

#include "pr/websocket_select.h"

#if defined(PR_WEBSOCKET_HAS_BUILTIN)
#include "pr/websocket_builtin.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrWebSocketNetworkBackend_Count] = {"default", "builtin"};

// The backends that the build includes, in order of preference, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrWebSocketNetworkBackend kBuilt[] = {
#if defined(PR_WEBSOCKET_HAS_BUILTIN)
    PrWebSocketNetworkBackend_Builtin,
#endif
    PrWebSocketNetworkBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrWebSocketNetworkBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "websocket",
    .names = kBackendNames,
    .count = PrWebSocketNetworkBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prWebSocketNetworkSelectInterface(void) {
    return &kInterface;
}

PrWebSocketNetwork* PR_NULLABLE prWebSocketNetworkCreate(PrWebSocketNetworkBackend backend,
        const PrWebSocketNetworkDesc* desc) {
    if (backend == PrWebSocketNetworkBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrWebSocketNetworkBackend_Default ? PrWebSocketNetworkBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_WEBSOCKET_HAS_BUILTIN)
        case PrWebSocketNetworkBackend_Builtin: return prWebSocketBuiltinCreate(desc);
#endif
        default:
            (void)desc;
            return nullptr;
    }
}

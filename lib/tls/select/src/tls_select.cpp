// The selector for lib/tls's backends.

#include "pr/tls_select.h"

#if defined(PR_TLS_HAS_ANDROID)
#include "pr/tls_android.h"
#endif
#if defined(PR_TLS_HAS_APPLE)
#include "pr/tls_apple.h"
#endif
#if defined(PR_TLS_HAS_SCHANNEL)
#include "pr/tls_schannel.h"
#endif
#if defined(PR_TLS_HAS_OPENSSL)
#include "pr/tls_openssl.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrTlsBackend_Count] = {"default", "apple", "schannel", "openssl", "android"};

// The backends that the build includes, the platform's own first, followed by Default. Default creates the first entry,
// so in a build without backends it creates nothing.
constexpr PrTlsBackend kBuilt[] = {
#if defined(PR_TLS_HAS_ANDROID)
    PrTlsBackend_Android,
#endif
#if defined(PR_TLS_HAS_APPLE)
    PrTlsBackend_Apple,
#endif
#if defined(PR_TLS_HAS_SCHANNEL)
    PrTlsBackend_Schannel,
#endif
#if defined(PR_TLS_HAS_OPENSSL)
    PrTlsBackend_Openssl,
#endif
    PrTlsBackend_Default,
};

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
    for (PrTlsBackend backend : kBuilt)
        mask |= uint64_t(1) << backend;
    return mask & ~uint64_t(1);
}

constexpr PrBackendInterface kInterface{
    .name = "tls",
    .names = kBackendNames,
    .count = PrTlsBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prTlsSelectInterface(void) {
    return &kInterface;
}

PrTls* PR_NULLABLE prTlsCreate(PrTlsBackend backend, PrNet* net) {
    // A build without a backend has no use for the network.
    (void)net;
    if (backend == PrTlsBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrTlsBackend_Default ? PrTlsBackend(environment) : kBuilt[0];
    }
    switch (backend) {
#if defined(PR_TLS_HAS_APPLE)
        case PrTlsBackend_Apple: return prTlsAppleCreate(net);
#endif
#if defined(PR_TLS_HAS_SCHANNEL)
        case PrTlsBackend_Schannel: return prTlsSchannelCreate(net);
#endif
#if defined(PR_TLS_HAS_OPENSSL)
        case PrTlsBackend_Openssl: return prTlsOpensslCreate(net);
#endif
#if defined(PR_TLS_HAS_ANDROID)
        case PrTlsBackend_Android: return prTlsAndroidCreate(net);
#endif
        default: return nullptr;
    }
}

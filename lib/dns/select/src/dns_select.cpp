// The selector for lib/dns's backends.

#include "pr/dns_select.h"

#if defined(PR_DNS_HAS_ANDROID)
#include "pr/dns_android.h"
#endif
#if defined(PR_DNS_HAS_APPLE)
#include "pr/dns_apple.h"
#endif
#if defined(PR_DNS_HAS_HTTPS)
#include "pr/dns_https.h"
#endif
#if defined(PR_DNS_HAS_POSIX)
#include "pr/dns_posix.h"
#endif
#if defined(PR_DNS_HAS_WINDOWS)
#include "pr/dns_windows.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrDnsResolverBackend_Count] = {
    "default", "apple", "windows", "posix", "android",
    "https",
};

// The platform's resolver, which Default creates. If the build has none, this is Default itself, which creates nothing.
#if defined(PR_DNS_HAS_APPLE)
constexpr PrDnsResolverBackend kPlatform = PrDnsResolverBackend_Apple;
#elif defined(PR_DNS_HAS_WINDOWS)
constexpr PrDnsResolverBackend kPlatform = PrDnsResolverBackend_Windows;
#elif defined(PR_DNS_HAS_ANDROID)
constexpr PrDnsResolverBackend kPlatform = PrDnsResolverBackend_Android;
#elif defined(PR_DNS_HAS_POSIX)
constexpr PrDnsResolverBackend kPlatform = PrDnsResolverBackend_Posix;
#else
constexpr PrDnsResolverBackend kPlatform = PrDnsResolverBackend_Default;
#endif

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
#if defined(PR_DNS_HAS_APPLE)
    mask |= uint64_t(1) << PrDnsResolverBackend_Apple;
#endif
#if defined(PR_DNS_HAS_WINDOWS)
    mask |= uint64_t(1) << PrDnsResolverBackend_Windows;
#endif
#if defined(PR_DNS_HAS_POSIX)
    mask |= uint64_t(1) << PrDnsResolverBackend_Posix;
#endif
#if defined(PR_DNS_HAS_ANDROID)
    mask |= uint64_t(1) << PrDnsResolverBackend_Android;
#endif
#if defined(PR_DNS_HAS_HTTPS)
    mask |= uint64_t(1) << PrDnsResolverBackend_Https;
#endif
    return mask;
}

constexpr PrBackendInterface kInterface{
    .name = "dns",
    .names = kBackendNames,
    .count = PrDnsResolverBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prDnsResolverSelectInterface(void) {
    return &kInterface;
}

PrDnsResolver* PR_NULLABLE prDnsResolverCreate(PrDnsResolverBackend backend, const PrDnsResolverDesc* desc) {
    if (backend == PrDnsResolverBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrDnsResolverBackend_Default ? PrDnsResolverBackend(environment) : kPlatform;
    }
    switch (backend) {
#if defined(PR_DNS_HAS_APPLE)
        case PrDnsResolverBackend_Apple: return prDnsAppleCreate(desc->net);
#endif
#if defined(PR_DNS_HAS_WINDOWS)
        case PrDnsResolverBackend_Windows: return prDnsWindowsCreate(desc->net);
#endif
#if defined(PR_DNS_HAS_POSIX)
        case PrDnsResolverBackend_Posix: return prDnsPosixCreate(desc->net);
#endif
#if defined(PR_DNS_HAS_ANDROID)
        case PrDnsResolverBackend_Android: return prDnsAndroidCreate(desc->net);
#endif
#if defined(PR_DNS_HAS_HTTPS)
        case PrDnsResolverBackend_Https: {
            if (desc->http == nullptr || desc->url.size == 0)
                return nullptr;
            PrDnsHttpsDesc https{.http = desc->http, .url = desc->url};
            return prDnsHttpsCreate(&https);
        }
#endif
        default:
            (void)desc;
            return nullptr;
    }
}

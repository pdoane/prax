// The selector for lib/credential's backends.

#include "pr/credential_select.h"

#if defined(PR_CREDENTIAL_HAS_KEYCHAIN)
#include "pr/credential_keychain.h"
#endif
#if defined(PR_CREDENTIAL_HAS_WINDOWS)
#include "pr/credential_windows.h"
#endif
#if defined(PR_CREDENTIAL_HAS_MEMORY)
#include "pr/credential_memory.h"
#endif

namespace pr_impl {

namespace {

constexpr PrStringView kBackendNames[PrCredentialBackend_Count] = {"default", "keychain", "windows", "memory"};

// The platform's store, which Default creates. If the build has none, it is Default itself, which creates nothing.
#if defined(PR_CREDENTIAL_HAS_KEYCHAIN)
constexpr PrCredentialBackend kPlatform = PrCredentialBackend_Keychain;
#elif defined(PR_CREDENTIAL_HAS_WINDOWS)
constexpr PrCredentialBackend kPlatform = PrCredentialBackend_Windows;
#else
constexpr PrCredentialBackend kPlatform = PrCredentialBackend_Default;
#endif

constexpr uint64_t builtMask() {
    uint64_t mask = 0;
#if defined(PR_CREDENTIAL_HAS_KEYCHAIN)
    mask |= uint64_t(1) << PrCredentialBackend_Keychain;
#endif
#if defined(PR_CREDENTIAL_HAS_WINDOWS)
    mask |= uint64_t(1) << PrCredentialBackend_Windows;
#endif
#if defined(PR_CREDENTIAL_HAS_MEMORY)
    mask |= uint64_t(1) << PrCredentialBackend_Memory;
#endif
    return mask;
}

constexpr PrBackendInterface kInterface{
    .name = "credential",
    .names = kBackendNames,
    .count = PrCredentialBackend_Count,
    .built = builtMask(),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrBackendInterface* prCredentialSelectInterface(void) {
    return &kInterface;
}

PrCredentialStore* PR_NULLABLE prCredentialStoreCreate(PrCredentialBackend backend, PrStringView service) {
    // A build without a backend has no use for the service.
    (void)service;
    if (backend == PrCredentialBackend_Default) {
        uint32_t environment = 0;
        if (prBackendFromEnvironment(&kInterface, &environment, nullptr) != PrStatus_Ok)
            return nullptr;
        backend = environment != PrCredentialBackend_Default ? PrCredentialBackend(environment) : kPlatform;
    }
    switch (backend) {
#if defined(PR_CREDENTIAL_HAS_KEYCHAIN)
        case PrCredentialBackend_Keychain: return prCredentialKeychainCreate(service);
#endif
#if defined(PR_CREDENTIAL_HAS_WINDOWS)
        case PrCredentialBackend_Windows: return prCredentialWindowsCreate(service);
#endif
#if defined(PR_CREDENTIAL_HAS_MEMORY)
        case PrCredentialBackend_Memory: return prCredentialMemoryCreate();
#endif
        default: return nullptr;
    }
}

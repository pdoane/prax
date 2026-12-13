// The Keychain secret store: generic password items through Security.framework's item API.

#include "pr/credential_keychain.h"

#include "pr/alloc.h"
#include "pr/apple_string.h"
#include "pr/credential_backend.h"

#include <Security/Security.h>

namespace pr_impl {

namespace {

struct KeychainStore : PrCredentialStore {
    CFStringRef service;
};

PrStatus statusOf(OSStatus status) {
    switch (status) {
        case errSecSuccess:
            return PrStatus_Ok;
        case errSecItemNotFound:
            return PrStatus_NotFound;
        case errSecAuthFailed:
        case errSecUserCanceled:
        case errSecInteractionNotAllowed:
        case errSecNoAccessForItem:
            return PrStatus_NotAllowed;
        default:
            return PrStatus_Io;
    }
}

// Returns a new query for the store's generic password item for `account`, with room for keys that the caller adds, or
// null if `account` is not valid UTF-8.
CFMutableDictionaryRef PR_NULLABLE createQuery(const KeychainStore* store, PrStringView account) {
    CFStringRef name = prAppleStringCreate(account);
    if (name == nullptr)
        return nullptr;
    CFMutableDictionaryRef query =
        CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, store->service);
    CFDictionarySetValue(query, kSecAttrAccount, name);
    CFRelease(name);
    return query;
}

// Returns data over `bytes`, which must outlive it, without a copy.
CFDataRef createData(PrStringView bytes) {
    return CFDataCreateWithBytesNoCopy(nullptr, reinterpret_cast<const UInt8*>(bytes.data), CFIndex(bytes.size),
        kCFAllocatorNull);
}

void destroyKeychain(PrCredentialStore* base) {
    KeychainStore* store = static_cast<KeychainStore*>(base);
    CFRelease(store->service);
    prMemoryFree(store);
}

PrStatus readKeychain(PrCredentialStore* base, PrStringView account, PrTextBuffer* out) {
    CFMutableDictionaryRef query = createQuery(static_cast<KeychainStore*>(base), account);
    if (query == nullptr)
        return PrStatus_NotFound;
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef result = nullptr;
    OSStatus status = SecItemCopyMatching(query, &result);
    CFRelease(query);
    if (status != errSecSuccess)
        return statusOf(status);
    if (result == nullptr || CFGetTypeID(result) != CFDataGetTypeID()) {
        if (result != nullptr)
            CFRelease(result);
        return PrStatus_Io;
    }
    CFDataRef data = static_cast<CFDataRef>(result);
    prTextBufferAppend(out, PrStringView(reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
        size_t(CFDataGetLength(data))));
    CFRelease(data);
    return PrStatus_Ok;
}

PrStatus writeKeychain(PrCredentialStore* base, PrStringView account, PrStringView secret) {
    CFMutableDictionaryRef query = createQuery(static_cast<KeychainStore*>(base), account);
    if (query == nullptr)
        return PrStatus_Io;
    CFDataRef data = createData(secret);
    // Update the existing item with the new secret, or add one if there is none.
    CFMutableDictionaryRef update =
        CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(update, kSecValueData, data);
    OSStatus status = SecItemUpdate(query, update);
    // Another program may add the item between the update that finds none and the add, which then finds one: the update
    // goes again, once.
    if (status == errSecItemNotFound) {
        CFMutableDictionaryRef added = CFDictionaryCreateMutableCopy(nullptr, 0, query);
        CFDictionarySetValue(added, kSecValueData, data);
        status = SecItemAdd(added, nullptr);
        CFRelease(added);
        if (status == errSecDuplicateItem)
            status = SecItemUpdate(query, update);
    }
    CFRelease(update);
    CFRelease(data);
    CFRelease(query);
    return statusOf(status);
}

PrStatus removeKeychain(PrCredentialStore* base, PrStringView account) {
    CFMutableDictionaryRef query = createQuery(static_cast<KeychainStore*>(base), account);
    if (query == nullptr)
        return PrStatus_NotFound;
    OSStatus status = SecItemDelete(query);
    CFRelease(query);
    return statusOf(status);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrCredentialStore* prCredentialKeychainCreate(PrStringView service) {
    KeychainStore* store = allocZeroed<KeychainStore>();
    store->destroyFn = destroyKeychain;
    store->readFn = readKeychain;
    store->writeFn = writeKeychain;
    store->removeFn = removeKeychain;
    // A service that is not UTF-8 would name no item that the program means.
    CFStringRef name = prAppleStringCreate(service);
    if (name == nullptr) {
        prMemoryFree(store);
        return nullptr;
    }
    store->service = name;
    return store;
}

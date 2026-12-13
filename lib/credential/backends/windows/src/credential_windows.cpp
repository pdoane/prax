// The Credential Manager secret store: generic credentials through the Credential Manager's functions of advapi32.

#include "pr/credential_windows.h"

#include "pr/alloc.h"
#include "pr/credential_backend.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"
#include "pr/windows_string.h"

#include <windows.h>
#include <wincred.h>

static_assert(kPrCredentialWindowsMaxSecret == CRED_MAX_CREDENTIAL_BLOB_SIZE);

namespace pr_impl {

namespace {

using namespace pr;

struct WindowsStore : PrCredentialStore {
    wchar_t* prefix;        // the service and a slash, which begin the target name of each of its credentials
    uint32_t prefixCount;   // the units of `prefix`, which ends in a NUL after them
};

// The wide names of an account's credential, which the caller resets.
struct Names {
    RawArray<wchar_t> target;   // the target name: the store's prefix, then the account
    RawArray<wchar_t> user;     // the user name: the account

    void reset() {
        target.reset();
        user.reset();
    }
};

PrStatus statusOf(DWORD error) {
    switch (error) {
        case ERROR_SUCCESS:
            return PrStatus_Ok;
        case ERROR_NOT_FOUND:
            return PrStatus_NotFound;
        case ERROR_ACCESS_DENIED:
            return PrStatus_NotAllowed;
        default:
            return PrStatus_Io;
    }
}

// Writes the names of `account`'s credential to `names`, NUL-terminated. Returns false if `account` is not UTF-8.
bool namesOf(const WindowsStore* store, PrStringView account, Names& names) {
    if (!windowsWiden(account, names.user))
        return false;
    uint32_t count = names.user.count - 1;
    names.target.resize(store->prefixCount + count + 1);
    prMemCopy(names.target.data, store->prefix, store->prefixCount * sizeof(wchar_t));
    prMemCopy(names.target.data + store->prefixCount, names.user.data, (count + 1) * sizeof(wchar_t));
    return true;
}

void destroyWindows(PrCredentialStore* base) {
    WindowsStore* store = static_cast<WindowsStore*>(base);
    prMemoryFree(store->prefix);
    prMemoryFree(store);
}

PrStatus readWindows(PrCredentialStore* base, PrStringView account, PrTextBuffer* out) {
    Names names;
    if (!namesOf(static_cast<WindowsStore*>(base), account, names)) {
        names.reset();
        return PrStatus_NotFound;
    }
    CREDENTIALW* credential = nullptr;
    BOOL read = CredReadW(names.target.data, CRED_TYPE_GENERIC, 0, &credential);
    DWORD error = read ? ERROR_SUCCESS : GetLastError();
    names.reset();
    if (!read)
        return statusOf(error);
    prTextBufferAppend(out, PrStringView(reinterpret_cast<const char*>(credential->CredentialBlob),
        credential->CredentialBlobSize));
    CredFree(credential);
    return PrStatus_Ok;
}

PrStatus writeWindows(PrCredentialStore* base, PrStringView account, PrStringView secret) {
    if (secret.size > kPrCredentialWindowsMaxSecret)
        return PrStatus_Io;
    Names names;
    if (!namesOf(static_cast<WindowsStore*>(base), account, names)) {
        names.reset();
        return PrStatus_Io;
    }
    // CredWriteW replaces the credential of the same target name and type, if there is one, in one step.
    CREDENTIALW credential{
        .Type = CRED_TYPE_GENERIC,
        .TargetName = names.target.data,
        .CredentialBlobSize = DWORD(secret.size),
        .CredentialBlob = reinterpret_cast<BYTE*>(const_cast<char*>(secret.data)),
        .Persist = CRED_PERSIST_LOCAL_MACHINE,
        // The user name only labels the credential, which the Credential Manager shows: one too long to keep is left
        // out.
        .UserName = names.user.count - 1 <= CRED_MAX_USERNAME_LENGTH ? names.user.data : nullptr,
    };
    DWORD error = CredWriteW(&credential, 0) ? ERROR_SUCCESS : GetLastError();
    names.reset();
    return statusOf(error);
}

PrStatus removeWindows(PrCredentialStore* base, PrStringView account) {
    Names names;
    if (!namesOf(static_cast<WindowsStore*>(base), account, names)) {
        names.reset();
        return PrStatus_NotFound;
    }
    DWORD error = CredDeleteW(names.target.data, CRED_TYPE_GENERIC, 0) ? ERROR_SUCCESS : GetLastError();
    names.reset();
    return statusOf(error);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrCredentialStore* prCredentialWindowsCreate(PrStringView service) {
    // A service that is not UTF-8 would name no credential that the program means.
    uint32_t count = 0;
    wchar_t* name = prWindowsWidenCopy(service, &count);
    if (name == nullptr)
        return nullptr;
    WindowsStore* store = allocZeroed<WindowsStore>();
    store->destroyFn = destroyWindows;
    store->readFn = readWindows;
    store->writeFn = writeWindows;
    store->removeFn = removeWindows;
    store->prefix = static_cast<wchar_t*>(prMemoryAlloc((size_t(count) + 2) * sizeof(wchar_t)));
    prMemCopy(store->prefix, name, count * sizeof(wchar_t));
    store->prefix[count] = L'/';
    store->prefix[count + 1] = 0;
    store->prefixCount = count + 1;
    prMemoryFree(name);
    return store;
}

// Credentials: secrets that an application keeps for its accounts, such as the password of a mail account. If the
// platform has a credential store, such as the Keychain or the Credential Manager of Windows, the secrets persist after
// the program exits.
//
// A store holds the secrets of one service, which names the application or what it signs in to, keyed by account. A
// secret is a byte string; a password is stored as UTF-8. Use a store from one thread at a time.

#pragma once

#include "pr/base.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A credential store, created by prCredentialStoreCreate (pr/credential_select.h) or by a backend's constructor.
typedef struct PrCredentialStore PrCredentialStore;

// Frees the store. Secrets that the platform keeps are not affected.
void prCredentialStoreDestroy(PrCredentialStore* PR_NULLABLE store);

// Appends the secret of `account` to `out`. Returns NotFound if there is none, NotAllowed if the user or the system
// denied access, and Io for any other failure of the store. On failure, `out` is unchanged.
PrStatus prCredentialStoreRead(PrCredentialStore* store, PrStringView account, PrTextBuffer* out);

// Stores `secret` as the secret of `account`, replacing any previous one. Returns NotAllowed if the user or the system
// denied access, and Io for any other failure of the store.
PrStatus prCredentialStoreWrite(PrCredentialStore* store, PrStringView account, PrStringView secret);

// Removes the secret of `account`. Returns NotFound if there is none, NotAllowed if the user or the system denied
// access, and Io for any other failure of the store.
PrStatus prCredentialStoreRemove(PrCredentialStore* store, PrStringView account);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

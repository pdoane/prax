// A store of secrets in the Keychain of Apple's platforms.

#pragma once

#include "pr/base.h"
#include "pr/credential.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a store over the Keychain's generic passwords of `service`, each of which is an item whose service attribute
// is `service` and whose account attribute is its account. The items outlive the store and the program, and other
// programs that the user allows see them, as the Keychain Access application does. The system may ask the user to allow
// a program that did not write an item to read it. Returns null if `service` is not UTF-8.
PrCredentialStore* PR_NULLABLE prCredentialKeychainCreate(PrStringView service);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

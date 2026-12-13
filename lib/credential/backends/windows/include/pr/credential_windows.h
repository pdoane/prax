// A store of secrets in the Credential Manager of Windows.

#pragma once

#include "pr/base.h"
#include "pr/credential.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The most bytes a secret holds in the Credential Manager. A write of a longer secret fails with Io.
enum { kPrCredentialWindowsMaxSecret = 2560 };

// Creates a store over the Credential Manager's generic credentials of `service`, each of which is the user's
// credential whose target name is `service`, a slash, and its account. The credentials outlive the store and the
// program, persist on this computer across the user's sessions, and are seen by the user's other programs, as the
// Credential Manager of the Control Panel does. Returns null if `service` is not UTF-8.
PrCredentialStore* PR_NULLABLE prCredentialWindowsCreate(PrStringView service);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

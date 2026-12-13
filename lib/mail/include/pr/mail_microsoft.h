// Microsoft 365 mail: the OAuth 2.0 endpoints of the Microsoft identity platform that its accounts sign in with
// (PrMailSignIn_Token). Its servers are a provider's (pr/mail_provider.h). Signing in needs two values from the
// account's organization: the client ID of an application that the organization registered with Microsoft, and the
// tenant, which is the ID or domain of the organization's directory, "organizations" to accept any organization's
// accounts, "consumers" to accept only personal Microsoft accounts (outlook.com, hotmail.com, live.com, msn.com), or
// "common" to accept both.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The space-separated scopes to request: IMAP and SMTP access for the signed-in user, and a refresh token
// (offline_access).
PR_CONSTANT char kPrMailMicrosoftScope[] =
    "https://outlook.office.com/IMAP.AccessAsUser.All https://outlook.office.com/SMTP.Send offline_access";

// Appends the OAuth endpoints of `tenant`: the device authorization endpoint (RFC 8628 section 3.1) to `device`, and
// the token endpoint (RFC 6749 section 3.2) to `token`.
void prMailMicrosoftEndpoints(PrStringView tenant, PrTextBuffer* device, PrTextBuffer* token);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

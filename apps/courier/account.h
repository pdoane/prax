// How Courier's accounts sign in, and where their secrets are: in the platform's credential store (lib/credential),
// under the service kCredentialService and each account's credential name (profile.h). The secret is a password, or,
// for an account that signs in with OAuth, a refresh token.
//
// An account signs in with a password, or with Microsoft's OAuth 2.0, with the application that the user's organization
// registered with Microsoft (its client ID) and the organization (its tenant, as an ID or a domain).

#pragma once

#include "pr/mail_session.h"
#include "pr/oauth.h"
#include "pr/string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace pr;

// The credential store service name for Courier's secrets.
constexpr PrStringView kCredentialService = "Courier";

// Returns the value that the credential store keeps for an account's secret: the kind of sign-in that the secret is
// for, as `password:` or `token:`, and then the secret. An account signs in only with a secret of its own kind
// (secretFor), so a secret that a save left in place of another kind, before it could change the account, is never sent
// where the other belongs.
String storedSecret(PrMailSignIn by, PrStringView secret);

// Writes the secret in `stored`, a storedSecret, to `*secret`, and returns true if it is for sign-in `by`.
bool secretFor(PrStringView stored, PrMailSignIn by, PrStringView* secret);

// An account's sign-in method.
struct SignIn {
    PrMailSignIn by = PrMailSignIn_Password;  // Token for Microsoft's OAuth 2.0
    String clientId;
    String tenant;
};

// The Microsoft OAuth 2.0 provider for an account that signs in with it (pr/mail_microsoft.h).
struct MicrosoftProvider {
    String deviceEndpoint;
    String tokenEndpoint;
    String clientId;
    String scope;

    // Returns the provider in lib/oauth's form. Its views remain valid as long as this object.
    PrOauthProvider provider() const;
};

// Returns the Microsoft OAuth 2.0 provider for `signIn`.
MicrosoftProvider microsoftProvider(const SignIn& signIn);

} // namespace courier

PR_ASSUME_NONNULL_END

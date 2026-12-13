// OAuth 2.0 for native applications, which cannot keep a client secret (RFC 8252). Signing in uses the device
// authorization grant (RFC 8628): the user enters a code on the provider's page in any browser. Access tokens are
// renewed with a refresh token (RFC 6749 section 6).
//
// An exchange runs over an HTTP source (pr/http.h) and follows its network's threading: use the exchange on the
// network's loop, where its callbacks run. While a sign-in waits for the user, the exchange asks the provider whether
// the user has signed in, at the interval that the provider gives, on a timer of the network's (pr/net.h).
//
// rfc6749 - https://www.rfc-editor.org/rfc/rfc6749
// rfc8628 - https://www.rfc-editor.org/rfc/rfc8628

#pragma once

#include "pr/base.h"
#include "pr/http.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An OAuth provider, and the application registered with it as `clientId`.
typedef struct PrOauthProvider {
    PrStringView deviceEndpoint;    // the device authorization endpoint (RFC 8628 section 3.1)
    PrStringView tokenEndpoint;     // the token endpoint (RFC 6749 section 3.2)
    PrStringView clientId;
    PrStringView scope;             // the space-separated scopes to request
} PrOauthProvider;

// The kinds of exchange event.
enum {
    PrOauthEventKind_Code,          // the caller shows `userCode` and `verificationUri` for the user to enter
    PrOauthEventKind_Tokens,        // the provider issued `accessToken`, and `refreshToken` if it issued a new one
    PrOauthEventKind_Failed,        // the exchange failed and ended; `error` and `description` say why
};
typedef uint8_t PrOauthEventKind;

// An event of an exchange. Its views are valid only during the callback.
typedef struct PrOauthEvent {
    PrOauthEventKind kind;

    // Code: the code to enter and where to enter it, an https URL, the provider's full message if it sends one, and how
    // long the code is valid, in seconds.
    PrStringView userCode;
    PrStringView verificationUri;
    PrStringView message;

    // Tokens: the access token and how long it is valid, in seconds, and the refresh token. If the provider issued no
    // new refresh token, it is the null view and the caller's existing refresh token remains valid.
    PrStringView accessToken;
    PrStringView refreshToken;
    uint32_t expiresIn;

    // Failed: the provider's error code (RFC 6749 section 5.2), such as "invalid_grant", or empty if the failure came
    // from elsewhere, and a description of the failure.
    PrStringView error;
    PrStringView description;
} PrOauthEvent;

// Called on the network's loop with each event of an exchange.
typedef void (*PrOauthFn)(void* PR_NULLABLE context, const PrOauthEvent* event);

// An exchange: a sign-in or a token refresh.
typedef struct PrOauthExchange PrOauthExchange;

// Starts signing in to `provider` with the device grant over `http`, and writes the exchange to `*out`. The exchange
// copies `provider`. It requests a code and reports it. Then it asks the provider whether the user has entered the
// code, at the provider's interval, which grows when the provider asks the client to slow down (RFC 8628 section 3.5),
// until it reports tokens or fails. A poll that does not reach the provider, or that the provider fails to answer, is
// made again at twice the interval, up to a minute, while the code lasts (RFC 8628 section 3.5); an interval that is
// longer already stays. The first event arrives after this call returns. Each endpoint must be an https URL: returns
// NotAllowed for an http one, which would send the client's secrets in plaintext, InvalidData for one that does not
// parse, and NotSupported for one of another scheme.
PrStatus prOauthExchangeBeginSignIn(PrHttp* http, const PrOauthProvider* provider, PrOauthFn event, void* PR_NULLABLE context,
    PrOauthExchange* PR_NULLABLE* PR_NONNULL out);

// Starts exchanging `refreshToken` for a new access token from `provider`, and writes the exchange to `*out`. The
// exchange reports the tokens, or fails, for example if the provider no longer accepts the refresh token. The token
// endpoint must be an https URL, as for prOauthExchangeBeginSignIn.
PrStatus prOauthExchangeBeginRefresh(PrHttp* http, const PrOauthProvider* provider, PrStringView refreshToken, PrOauthFn event,
    void* PR_NULLABLE context, PrOauthExchange* PR_NULLABLE* PR_NONNULL out);

// Ends and frees the exchange. Its callback is not called again. An exchange may be destroyed during its own callback.
void prOauthExchangeDestroy(PrOauthExchange* PR_NULLABLE exchange);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

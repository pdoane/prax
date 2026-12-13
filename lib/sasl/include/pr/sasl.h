// SASL (RFC 4422): the client side of the mechanisms that protocols such as IMAP and SMTP use to authenticate the user.
// SCRAM also authenticates the server.
//
// A client's messages are the mechanism's raw bytes. The protocol carries them, base64-encoded if it requires, and
// passes each of the server's challenges to the client decoded. Use a client from one thread at a time.
//
// rfc4422 - https://www.rfc-editor.org/rfc/rfc4422
// rfc5802 - https://www.rfc-editor.org/rfc/rfc5802
// rfc7677 - https://www.rfc-editor.org/rfc/rfc7677
// rfc4616 - https://www.rfc-editor.org/rfc/rfc4616

#pragma once

#include "pr/base.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The mechanisms that the client supports, strongest first.
enum {
    // SCRAM-SHA-256 (RFC 7677): the password is never sent, and the server proves that it knows it. The client does not
    // bind the exchange to the TLS channel.
    PrSaslMechanism_ScramSha256,
    PrSaslMechanism_Plain,          // PLAIN (RFC 4616): sends the password itself, so use it only over TLS

    // XOAUTH2, as Google's and Microsoft's servers implement it: the user name and an OAuth 2.0 bearer token (RFC
    // 6750), which the client's `password` holds. A server that refuses the token sends a challenge that explains why,
    // and the exchange fails. Use it for accounts that sign in with OAuth. It is never chosen from what a server
    // offers.
    PrSaslMechanism_XOauth2,
    PrSaslMechanism_Count,
};
typedef uint8_t PrSaslMechanism;

// Returns the mechanism with the name `name`, as a server advertises it, ignoring case, or Count if the client does not
// support it.
PrSaslMechanism prSaslMechanismFromName(PrStringView name);

// Returns the name of a mechanism as protocols spell it, such as "SCRAM-SHA-256".
PrStringView prSaslMechanismName(PrSaslMechanism mechanism);

// Returns the strongest password mechanism that the client supports among the `count` names in `offered`, or Count if
// none is supported.
PrSaslMechanism prSaslMechanismChoose(const PrStringView* PR_NULLABLE offered, uint32_t count);

// An authentication exchange with one mechanism.
typedef struct PrSaslClient PrSaslClient;

// The credentials that a client authenticates with. The strings are UTF-8 and are used unchanged: the client does not
// apply SASLprep (RFC 4013), which would leave ASCII unchanged anyway.
typedef struct PrSaslClientDesc {
    PrSaslMechanism mechanism;
    PrStringView username;
    PrStringView password;
    PrStringView authorization;     // the identity to act as, or empty to act as the user

    // SCRAM's client nonce, in printable ASCII without `,`, or empty to use 24 random bytes in base64. Only tests that
    // replay a recorded exchange set it.
    PrStringView nonce;
} PrSaslClientDesc;

// Creates a client for the exchange that `desc` describes. The client copies what it needs from `desc`.
PrSaslClient* prSaslClientCreate(const PrSaslClientDesc* desc);

// Frees the client.
void prSaslClientDestroy(PrSaslClient* PR_NULLABLE client);

// Appends the client's first message to `out`. A protocol sends it with its command if it can, as an initial response.
// Call this once, before the first challenge.
void prSaslClientStart(PrSaslClient* client, PrTextBuffer* out);

// Reads the server's challenge and appends the client's response to `out`. A SCRAM client answers the server-first
// message with its proof. It answers the server-final message with an empty response, after verifying the server's
// signature. An XOAUTH2 client answers the error challenge of a server that refuses its token with an empty response,
// so that the server completes the command with its refusal, and the exchange fails (prSaslClientFinish). Returns
// InvalidData if the mechanism does not expect the challenge or cannot parse it, and NotAllowed if a server-final
// message reports an error or has a wrong signature. On failure, `out` is unchanged and the protocol should cancel the
// exchange.
PrStatus prSaslClientStep(PrSaslClient* client, PrStringView challenge, PrTextBuffer* out);

// Reads the server's report of success, with any additional data that the protocol carried with it (or the null view),
// and returns whether the exchange completed. A SCRAM client needs the server-final message, either as an earlier
// challenge or as the additional data here, and returns NotAllowed if it has not verified the server. PLAIN returns Ok.
PrStatus prSaslClientFinish(PrSaslClient* client, PrStringView additional);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

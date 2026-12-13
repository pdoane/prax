// HMAC-SHA-256 (RFC 2104): message authentication codes keyed by a secret, as used by SCRAM authentication.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/digest_sha256.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An incremental code: the SHA-256 state over the keyed inner pad and the message so far, and the SHA-256 state over
// the keyed outer pad. A copy of a state that has been keyed but has no message yet continues independently, so a key
// can be processed once for many messages, as PBKDF2 does.
typedef struct PrDigestHmacSha256 {
    PrDigestSha256 inner;
    PrDigestSha256 outer;
} PrDigestHmacSha256;

// Initializes a code keyed by `key`, which may have any length.
void prDigestHmacSha256Begin(PrDigestHmacSha256* hmac, PrByteView key);

// Adds `bytes` to the message.
void prDigestHmacSha256Update(PrDigestHmacSha256* hmac, PrByteView bytes);

// Writes the message's code to `out`. Call prDigestHmacSha256Begin again before reusing the state.
void prDigestHmacSha256End(PrDigestHmacSha256* hmac, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]);

// Writes the HMAC-SHA-256 code of `message` keyed by `key` to `out`.
void prDigestHmacSha256(PrByteView key, PrByteView message, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

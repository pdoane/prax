// PBKDF2 (RFC 8018 section 5.2): derives keys from passwords by iterating HMAC-SHA-256, as SCRAM authentication does
// for its salted password.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Derives a key of `size` bytes from `password` and `salt` with PBKDF2-HMAC-SHA-256 over `iterations` rounds, and
// writes it to `out`. `iterations` and `size` must be at least 1.
void prDigestPbkdf2HmacSha256(PrByteView password, PrByteView salt, uint32_t iterations, uint8_t* out, size_t size);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// SHA-256 digests, computed in one call or incrementally over bytes that arrive in pieces.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The size in bytes of a SHA-256 digest, and of the blocks that it processes.
enum { kPrDigestSha256Bytes = 32, kPrDigestSha256BlockBytes = 64 };

// An incremental digest: the state after the complete blocks so far, and the bytes of the partial block.
// prDigestSha256Begin initializes it, prDigestSha256Update adds bytes, and prDigestSha256End finishes it. A copy
// continues independently of the original, which HMAC uses to reuse a keyed state.
typedef struct PrDigestSha256 {
    uint32_t state[8];
    uint64_t length;                            // total bytes added
    uint8_t block[kPrDigestSha256BlockBytes];   // the partial block, in its first length % kPrDigestSha256BlockBytes
} PrDigestSha256;

// Initializes an empty digest.
void prDigestSha256Begin(PrDigestSha256* sha);

// Adds `bytes` to the digest.
void prDigestSha256Update(PrDigestSha256* sha, PrByteView bytes);

// Writes the digest of the bytes added (FIPS 180-4) to `out`. Call prDigestSha256Begin again before reusing the state.
void prDigestSha256End(PrDigestSha256* sha, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]);

// Writes the SHA-256 digest of `bytes` to `out`.
void prDigestSha256(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

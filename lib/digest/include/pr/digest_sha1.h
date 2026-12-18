// SHA-1 digests, computed in one call or incrementally over bytes that arrive in pieces. SHA-1 is not collision
// resistant, so use it only where a protocol requires it, such as the WebSocket handshake.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The size in bytes of a SHA-1 digest, and of the blocks that it processes.
enum { kPrDigestSha1Bytes = 20, kPrDigestSha1BlockBytes = 64 };

// An incremental digest: the state after the complete blocks so far, and the bytes of the partial block.
// prDigestSha1Begin initializes it, prDigestSha1Update adds bytes, and prDigestSha1End finishes it. A copy continues
// independently of the original.
typedef struct PrDigestSha1 {
    uint32_t state[5];
    uint64_t length;                            // total bytes added
    uint8_t block[kPrDigestSha1BlockBytes];     // the partial block, in its first length % kPrDigestSha1BlockBytes
} PrDigestSha1;

// Initializes an empty digest.
void prDigestSha1Begin(PrDigestSha1* sha);

// Adds `bytes` to the digest.
void prDigestSha1Update(PrDigestSha1* sha, PrByteView bytes);

// Writes the digest of the bytes added (RFC 3174) to `out`. Call prDigestSha1Begin again before reusing the state.
void prDigestSha1End(PrDigestSha1* sha, uint8_t out[PR_NONNULL kPrDigestSha1Bytes]);

// Writes the SHA-1 digest of `bytes` to `out`.
void prDigestSha1(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha1Bytes]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

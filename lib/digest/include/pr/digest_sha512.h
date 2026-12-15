// SHA-512 and SHA-384 digests, computed in one call or incrementally over bytes that arrive in pieces. SHA-384 is
// SHA-512 from other initial values, truncated, so the two share a state.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The sizes in bytes of a SHA-512 and a SHA-384 digest, and of the blocks that both process.
enum { kPrDigestSha512Bytes = 64, kPrDigestSha384Bytes = 48, kPrDigestSha512BlockBytes = 128 };

// An incremental digest: the state after the complete blocks so far, and the bytes of the partial block. Begin
// initializes it, Update adds bytes, and End finishes it, each by the functions of one of the two digests. A copy
// continues independently of the original.
typedef struct PrDigestSha512 {
    uint64_t state[8];
    uint64_t length;                            // total bytes added
    uint8_t block[kPrDigestSha512BlockBytes];   // the partial block, in its first length % kPrDigestSha512BlockBytes
} PrDigestSha512;

// SHA-384 is SHA-512 with other initial values, cut to 48 bytes, so its state is SHA-512's.
typedef PrDigestSha512 PrDigestSha384;

// Initializes an empty digest.
void prDigestSha512Begin(PrDigestSha512* sha);
void prDigestSha384Begin(PrDigestSha384* sha);

// Adds `bytes` to the digest.
void prDigestSha512Update(PrDigestSha512* sha, PrByteView bytes);
void prDigestSha384Update(PrDigestSha384* sha, PrByteView bytes);

// Writes the digest of the bytes added (FIPS 180-4) to `out`. Call Begin again before reusing the state.
void prDigestSha512End(PrDigestSha512* sha, uint8_t out[PR_NONNULL kPrDigestSha512Bytes]);
void prDigestSha384End(PrDigestSha384* sha, uint8_t out[PR_NONNULL kPrDigestSha384Bytes]);

// Write the digest of `bytes` to `out`.
void prDigestSha512(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha512Bytes]);
void prDigestSha384(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha384Bytes]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

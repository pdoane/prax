// MD5 digests, computed in one call or incrementally over bytes that arrive in pieces. MD5 is not collision resistant,
// so use it only where a format or protocol requires it.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The size in bytes of an MD5 digest, and of the blocks that it processes.
enum { kPrDigestMd5Bytes = 16, kPrDigestMd5BlockBytes = 64 };

// An incremental digest: the state after the complete blocks so far, and the bytes of the partial block.
// prDigestMd5Begin initializes it, prDigestMd5Update adds bytes, and prDigestMd5End finishes it. A copy continues
// independently of the original.
typedef struct PrDigestMd5 {
    uint32_t state[4];
    uint64_t length;                            // total bytes added
    uint8_t block[kPrDigestMd5BlockBytes];      // the partial block, in its first length % kPrDigestMd5BlockBytes
} PrDigestMd5;

// Initializes an empty digest.
void prDigestMd5Begin(PrDigestMd5* md5);

// Adds `bytes` to the digest.
void prDigestMd5Update(PrDigestMd5* md5, PrByteView bytes);

// Writes the digest of the bytes added (RFC 1321) to `out`. Call prDigestMd5Begin again before reusing the state.
void prDigestMd5End(PrDigestMd5* md5, uint8_t out[PR_NONNULL kPrDigestMd5Bytes]);

// Writes the MD5 digest of `bytes` to `out`.
void prDigestMd5(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestMd5Bytes]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

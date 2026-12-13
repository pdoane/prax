// HMAC-SHA-256 (RFC 2104 section 2).

#include "pr/digest_hmac.h"

#include "pr/mem.h"

void prDigestHmacSha256Begin(PrDigestHmacSha256* hmac, PrByteView key) {
    // A key longer than a block is replaced by its digest, and the key is zero-padded to a full block.
    uint8_t block[kPrDigestSha256BlockBytes] = {};
    if (key.size > kPrDigestSha256BlockBytes)
        prDigestSha256(key, block);
    else if (key.size != 0)
        prMemCopy(block, key.data, key.size);
    uint8_t masked[kPrDigestSha256BlockBytes];
    for (uint32_t i = 0; i < kPrDigestSha256BlockBytes; ++i)
        masked[i] = block[i] ^ 0x36;
    prDigestSha256Begin(&hmac->inner);
    prDigestSha256Update(&hmac->inner, masked);
    for (uint32_t i = 0; i < kPrDigestSha256BlockBytes; ++i)
        masked[i] = block[i] ^ 0x5c;
    prDigestSha256Begin(&hmac->outer);
    prDigestSha256Update(&hmac->outer, masked);
}

void prDigestHmacSha256Update(PrDigestHmacSha256* hmac, PrByteView bytes) {
    prDigestSha256Update(&hmac->inner, bytes);
}

void prDigestHmacSha256End(PrDigestHmacSha256* hmac, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]) {
    uint8_t inner[kPrDigestSha256Bytes];
    prDigestSha256End(&hmac->inner, inner);
    prDigestSha256Update(&hmac->outer, inner);
    prDigestSha256End(&hmac->outer, out);
}

void prDigestHmacSha256(PrByteView key, PrByteView message, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]) {
    PrDigestHmacSha256 hmac;
    prDigestHmacSha256Begin(&hmac, key);
    prDigestHmacSha256Update(&hmac, message);
    prDigestHmacSha256End(&hmac, out);
}

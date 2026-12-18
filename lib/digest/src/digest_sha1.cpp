// SHA-1 digests (RFC 3174 section 6.1).

#include "pr/digest_sha1.h"

#include "pr/mem.h"

#include "digest/src/digest_block.h"

namespace pr_impl {

namespace {

constexpr uint32_t rotateLeft(uint32_t value, uint32_t count) {
    return value << count | value >> (32 - count);
}

// Folds one block into the state.
void compress(uint32_t (&state)[5], const uint8_t* block) {
    uint32_t words[80];
    for (uint32_t i = 0; i < 16; ++i)
        words[i] = prMemReadBeU32(block + 4 * i);
    for (uint32_t i = 16; i < 80; ++i)
        words[i] = rotateLeft(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (uint32_t i = 0; i < 80; ++i) {
        uint32_t f = 0;
        uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6u;
        }
        uint32_t next = rotateLeft(a, 5) + f + e + k + words[i];
        e = d;
        d = c;
        c = rotateLeft(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

// The initial state (RFC 3174 section 6.1).
constexpr uint32_t kInitial[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prDigestSha1Begin(PrDigestSha1* sha) {
    prMemCopy(sha->state, kInitial, sizeof(kInitial));
    sha->length = 0;
}

void prDigestSha1Update(PrDigestSha1* sha, PrByteView bytes) {
    digestBlockUpdate<kPrDigestSha1BlockBytes>(sha->state, sha->length, sha->block, bytes, compress);
}

void prDigestSha1End(PrDigestSha1* sha, uint8_t out[PR_NONNULL kPrDigestSha1Bytes]) {
    digestBlockEnd<kPrDigestSha1BlockBytes>(sha->state, sha->length, sha->block, DigestLengthOrder_Big, compress);
    for (uint32_t i = 0; i < 5; ++i)
        prMemWriteBeU32(out + 4 * i, sha->state[i]);
}

void prDigestSha1(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha1Bytes]) {
    PrDigestSha1 sha;
    prDigestSha1Begin(&sha);
    prDigestSha1Update(&sha, bytes);
    prDigestSha1End(&sha, out);
}

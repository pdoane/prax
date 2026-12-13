// SHA-256 digests (FIPS 180-4 section 6.2).

#include "pr/digest_sha256.h"

#include "pr/mem.h"

#include "digest/src/digest_block.h"

namespace pr_impl {

namespace {

static_assert(kPrDigestSha256BlockBytes == kDigestBlockBytes);

// The round constants (FIPS 180-4 section 4.2.2).
constexpr uint32_t kRound[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

// The initial hash value (FIPS 180-4 section 5.3.3).
constexpr uint32_t kInitial[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
};

constexpr uint32_t rotateRight(uint32_t value, uint32_t count) {
    return value >> count | value << (32 - count);
}

// Folds one block into the state.
void compress(uint32_t (&state)[8], const uint8_t* block) {
    uint32_t words[64];
    for (uint32_t i = 0; i < 16; ++i)
        words[i] = prMemReadBeU32(block + 4 * i);
    for (uint32_t i = 16; i < 64; ++i) {
        uint32_t s0 = rotateRight(words[i - 15], 7) ^ rotateRight(words[i - 15], 18) ^ words[i - 15] >> 3;
        uint32_t s1 = rotateRight(words[i - 2], 17) ^ rotateRight(words[i - 2], 19) ^ words[i - 2] >> 10;
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t sum1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
        uint32_t choose = (e & f) ^ (~e & g);
        uint32_t t1 = h + sum1 + choose + kRound[i] + words[i];
        uint32_t sum0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
        uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + sum0 + majority;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prDigestSha256Begin(PrDigestSha256* sha) {
    prMemCopy(sha->state, kInitial, sizeof(kInitial));
    sha->length = 0;
}

void prDigestSha256Update(PrDigestSha256* sha, PrByteView bytes) {
    digestBlockUpdate(sha->state, sha->length, sha->block, bytes, compress);
}

void prDigestSha256End(PrDigestSha256* sha, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]) {
    digestBlockEnd(sha->state, sha->length, sha->block, DigestLengthOrder_Big, compress);
    for (uint32_t i = 0; i < 8; ++i)
        prMemWriteBeU32(out + 4 * i, sha->state[i]);
}

void prDigestSha256(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha256Bytes]) {
    PrDigestSha256 sha;
    prDigestSha256Begin(&sha);
    prDigestSha256Update(&sha, bytes);
    prDigestSha256End(&sha, out);
}

// SHA-512 and SHA-384 digests (FIPS 180-4 sections 6.4 and 6.5).

#include "pr/digest_sha512.h"

#include "pr/mem.h"

#include "digest/src/digest_block.h"

namespace pr_impl {

namespace {

// The round constants (FIPS 180-4 section 4.2.3).
constexpr uint64_t kRound[80] = {
    0x428a2f98d728ae22u, 0x7137449123ef65cdu, 0xb5c0fbcfec4d3b2fu, 0xe9b5dba58189dbbcu, 0x3956c25bf348b538u,
    0x59f111f1b605d019u, 0x923f82a4af194f9bu, 0xab1c5ed5da6d8118u, 0xd807aa98a3030242u, 0x12835b0145706fbeu,
    0x243185be4ee4b28cu, 0x550c7dc3d5ffb4e2u, 0x72be5d74f27b896fu, 0x80deb1fe3b1696b1u, 0x9bdc06a725c71235u,
    0xc19bf174cf692694u, 0xe49b69c19ef14ad2u, 0xefbe4786384f25e3u, 0x0fc19dc68b8cd5b5u, 0x240ca1cc77ac9c65u,
    0x2de92c6f592b0275u, 0x4a7484aa6ea6e483u, 0x5cb0a9dcbd41fbd4u, 0x76f988da831153b5u, 0x983e5152ee66dfabu,
    0xa831c66d2db43210u, 0xb00327c898fb213fu, 0xbf597fc7beef0ee4u, 0xc6e00bf33da88fc2u, 0xd5a79147930aa725u,
    0x06ca6351e003826fu, 0x142929670a0e6e70u, 0x27b70a8546d22ffcu, 0x2e1b21385c26c926u, 0x4d2c6dfc5ac42aedu,
    0x53380d139d95b3dfu, 0x650a73548baf63deu, 0x766a0abb3c77b2a8u, 0x81c2c92e47edaee6u, 0x92722c851482353bu,
    0xa2bfe8a14cf10364u, 0xa81a664bbc423001u, 0xc24b8b70d0f89791u, 0xc76c51a30654be30u, 0xd192e819d6ef5218u,
    0xd69906245565a910u, 0xf40e35855771202au, 0x106aa07032bbd1b8u, 0x19a4c116b8d2d0c8u, 0x1e376c085141ab53u,
    0x2748774cdf8eeb99u, 0x34b0bcb5e19b48a8u, 0x391c0cb3c5c95a63u, 0x4ed8aa4ae3418acbu, 0x5b9cca4f7763e373u,
    0x682e6ff3d6b2b8a3u, 0x748f82ee5defb2fcu, 0x78a5636f43172f60u, 0x84c87814a1f0ab72u, 0x8cc702081a6439ecu,
    0x90befffa23631e28u, 0xa4506cebde82bde9u, 0xbef9a3f7b2c67915u, 0xc67178f2e372532bu, 0xca273eceea26619cu,
    0xd186b8c721c0c207u, 0xeada7dd6cde0eb1eu, 0xf57d4f7fee6ed178u, 0x06f067aa72176fbau, 0x0a637dc5a2c898a6u,
    0x113f9804bef90daeu, 0x1b710b35131c471bu, 0x28db77f523047d84u, 0x32caab7b40c72493u, 0x3c9ebe0a15c9bebcu,
    0x431d67c49c100d4cu, 0x4cc5d4becb3e42b6u, 0x597f299cfc657e2au, 0x5fcb6fab3ad6faecu, 0x6c44198c4a475817u,
};

// The initial hash values (FIPS 180-4 sections 5.3.4 and 5.3.5).
constexpr uint64_t kInitial512[8] = {
    0x6a09e667f3bcc908u, 0xbb67ae8584caa73bu, 0x3c6ef372fe94f82bu, 0xa54ff53a5f1d36f1u,
    0x510e527fade682d1u, 0x9b05688c2b3e6c1fu, 0x1f83d9abfb41bd6bu, 0x5be0cd19137e2179u,
};
constexpr uint64_t kInitial384[8] = {
    0xcbbb9d5dc1059ed8u, 0x629a292a367cd507u, 0x9159015a3070dd17u, 0x152fecd8f70e5939u,
    0x67332667ffc00b31u, 0x8eb44a8768581511u, 0xdb0c2e0d64f98fa7u, 0x47b5481dbefa4fa4u,
};

constexpr uint64_t rotateRight(uint64_t value, uint32_t count) {
    return value >> count | value << (64 - count);
}

// Folds one block into the state.
void compress(uint64_t (&state)[8], const uint8_t* block) {
    uint64_t words[80];
    for (uint32_t i = 0; i < 16; ++i)
        words[i] = prMemReadBeU64(block + 8 * i);
    for (uint32_t i = 16; i < 80; ++i) {
        uint64_t s0 = rotateRight(words[i - 15], 1) ^ rotateRight(words[i - 15], 8) ^ words[i - 15] >> 7;
        uint64_t s1 = rotateRight(words[i - 2], 19) ^ rotateRight(words[i - 2], 61) ^ words[i - 2] >> 6;
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }
    uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint64_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (uint32_t i = 0; i < 80; ++i) {
        uint64_t sum1 = rotateRight(e, 14) ^ rotateRight(e, 18) ^ rotateRight(e, 41);
        uint64_t choose = (e & f) ^ (~e & g);
        uint64_t t1 = h + sum1 + choose + kRound[i] + words[i];
        uint64_t sum0 = rotateRight(a, 28) ^ rotateRight(a, 34) ^ rotateRight(a, 39);
        uint64_t majority = (a & b) ^ (a & c) ^ (b & c);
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

void begin(PrDigestSha512* sha, const uint64_t (&initial)[8]) {
    prMemCopy(sha->state, initial, sizeof(initial));
    sha->length = 0;
}

void update(PrDigestSha512* sha, PrByteView bytes) {
    digestBlockUpdate<kPrDigestSha512BlockBytes>(sha->state, sha->length, sha->block, bytes, compress);
}

// Finishes the digest and writes its first `words` words.
void end(PrDigestSha512* sha, uint8_t* out, uint32_t words) {
    digestBlockEnd<kPrDigestSha512BlockBytes>(sha->state, sha->length, sha->block, DigestLengthOrder_Big, compress);
    for (uint32_t i = 0; i < words; ++i)
        prMemWriteBeU64(out + 8 * i, sha->state[i]);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prDigestSha512Begin(PrDigestSha512* sha) {
    begin(sha, kInitial512);
}

void prDigestSha384Begin(PrDigestSha384* sha) {
    begin(sha, kInitial384);
}

void prDigestSha512Update(PrDigestSha512* sha, PrByteView bytes) {
    update(sha, bytes);
}

void prDigestSha384Update(PrDigestSha384* sha, PrByteView bytes) {
    update(sha, bytes);
}

void prDigestSha512End(PrDigestSha512* sha, uint8_t out[PR_NONNULL kPrDigestSha512Bytes]) {
    end(sha, out, kPrDigestSha512Bytes / 8);
}

void prDigestSha384End(PrDigestSha384* sha, uint8_t out[PR_NONNULL kPrDigestSha384Bytes]) {
    end(sha, out, kPrDigestSha384Bytes / 8);
}

void prDigestSha512(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha512Bytes]) {
    PrDigestSha512 sha;
    prDigestSha512Begin(&sha);
    update(&sha, bytes);
    prDigestSha512End(&sha, out);
}

void prDigestSha384(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestSha384Bytes]) {
    PrDigestSha384 sha;
    prDigestSha384Begin(&sha);
    update(&sha, bytes);
    prDigestSha384End(&sha, out);
}

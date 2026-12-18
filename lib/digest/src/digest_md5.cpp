// MD5 digests (RFC 1321 section 3).

#include "pr/digest_md5.h"

#include "pr/mem.h"

#include "digest/src/digest_block.h"

namespace pr_impl {

namespace {

// The constants of the 64 steps: the integer part of 2^32 * abs(sin(i + 1)) (RFC 1321 section 3.4).
constexpr uint32_t kSine[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
};

// Each step's rotation amount, which repeats every four steps within a round.
constexpr uint32_t kShift[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};

constexpr uint32_t rotateLeft(uint32_t value, uint32_t count) {
    return value << count | value >> (32 - count);
}

// Folds one block into the state.
void compress(uint32_t (&state)[4], const uint8_t* block) {
    uint32_t words[16];
    for (uint32_t i = 0; i < 16; ++i)
        words[i] = prMemReadLeU32(block + 4 * i);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t round = i / 16;
        uint32_t mixed = 0;
        uint32_t word = 0;
        if (round == 0) {
            mixed = (b & c) | (~b & d);
            word = i;
        } else if (round == 1) {
            mixed = (d & b) | (~d & c);
            word = (5 * i + 1) % 16;
        } else if (round == 2) {
            mixed = b ^ c ^ d;
            word = (3 * i + 5) % 16;
        } else {
            mixed = c ^ (b | ~d);
            word = (7 * i) % 16;
        }
        uint32_t next = b + rotateLeft(a + mixed + kSine[i] + words[word], kShift[round][i % 4]);
        a = d;
        d = c;
        c = b;
        b = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

// The initial state (RFC 1321 section 3.3).
constexpr uint32_t kInitial[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prDigestMd5Begin(PrDigestMd5* md5) {
    prMemCopy(md5->state, kInitial, sizeof(kInitial));
    md5->length = 0;
}

void prDigestMd5Update(PrDigestMd5* md5, PrByteView bytes) {
    digestBlockUpdate<kPrDigestMd5BlockBytes>(md5->state, md5->length, md5->block, bytes, compress);
}

void prDigestMd5End(PrDigestMd5* md5, uint8_t out[PR_NONNULL kPrDigestMd5Bytes]) {
    digestBlockEnd<kPrDigestMd5BlockBytes>(md5->state, md5->length, md5->block, DigestLengthOrder_Little, compress);
    for (uint32_t i = 0; i < 4; ++i)
        prMemWriteLeU32(out + 4 * i, md5->state[i]);
}

void prDigestMd5(PrByteView bytes, uint8_t out[PR_NONNULL kPrDigestMd5Bytes]) {
    PrDigestMd5 md5;
    prDigestMd5Begin(&md5);
    prDigestMd5Update(&md5, bytes);
    prDigestMd5End(&md5, out);
}

// The Merkle-Damgard construction that MD5, SHA-1 and SHA-256 share: bytes are buffered into 64-byte blocks, which a
// compression function folds into the state, and the message is padded with a 1 bit, zeros, and its length in bits.

#pragma once

#include "pr/assert.h"
#include "pr/byte_view.h"
#include "pr/mem.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The block size in bytes of MD5, SHA-1 and SHA-256.
constexpr size_t kDigestBlockBytes = 64;

// Adds `bytes` to a digest that has consumed `length` bytes so far, whose partial block is the first length %
// kDigestBlockBytes bytes of `block`. Each complete block is folded into `state` with `compress(state, block)`.
template <typename State, typename Compress>
void digestBlockUpdate(State& state, uint64_t& length, uint8_t* block, PrByteView bytes, Compress compress) {
    PR_ASSERT(bytes.data != nullptr || bytes.size == 0);
    if (bytes.size == 0)
        return;
    size_t used = size_t(length % kDigestBlockBytes);
    length += bytes.size;
    const uint8_t* next = bytes.data;
    size_t left = bytes.size;
    if (used != 0) {
        size_t taken = left < kDigestBlockBytes - used ? left : kDigestBlockBytes - used;
        prMemCopy(block + used, next, taken);
        next += taken;
        left -= taken;
        if (used + taken < kDigestBlockBytes)
            return;
        compress(state, block);
    }
    for (; left >= kDigestBlockBytes; next += kDigestBlockBytes, left -= kDigestBlockBytes)
        compress(state, next);
    if (left != 0)
        prMemCopy(block, next, left);
}

// The byte order in which a digest writes the message's bit length into its last block: MD5's little-endian, or the SHA
// family's big-endian.
enum {
    DigestLengthOrder_Little,
    DigestLengthOrder_Big,
};
typedef uint8_t DigestLengthOrder;

// Pads the message and folds its last blocks into `state`, with the message's bit length in `order`.
template <typename State, typename Compress>
void digestBlockEnd(State& state, uint64_t length, uint8_t* block, DigestLengthOrder order, Compress compress) {
    size_t used = size_t(length % kDigestBlockBytes);
    block[used++] = 0x80;
    if (used > kDigestBlockBytes - 8) {
        prMemZero(block + used, kDigestBlockBytes - used);
        compress(state, block);
        used = 0;
    }
    prMemZero(block + used, kDigestBlockBytes - 8 - used);
    if (order == DigestLengthOrder_Big)
        prMemWriteBeU64(block + kDigestBlockBytes - 8, length * 8);
    else
        prMemWriteLeU64(block + kDigestBlockBytes - 8, length * 8);
    compress(state, block);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

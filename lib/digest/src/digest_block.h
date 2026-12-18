// The Merkle-Damgard construction that MD5 and the SHA family share: bytes are buffered into blocks, which a
// compression function folds into the state, and the message is padded with a 1 bit, zeros, and its length in bits.
// MD5, SHA-1 and SHA-256 take 64-byte blocks and end with an 8-byte length; SHA-384 and SHA-512 take 128-byte blocks
// and end with a 16-byte length.

#pragma once

#include "pr/assert.h"
#include "pr/byte_view.h"
#include "pr/mem.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Adds `bytes` to a digest of `Block`-byte blocks that has consumed `length` bytes so far, whose partial block is the
// first length % Block bytes of `block`. Each complete block is folded into `state` with `compress(state, block)`.
template <size_t Block, typename State, typename Compress>
void digestBlockUpdate(State& state, uint64_t& length, uint8_t* block, PrByteView bytes, Compress compress) {
    PR_ASSERT(bytes.data != nullptr || bytes.size == 0);
    if (bytes.size == 0)
        return;
    size_t used = size_t(length % Block);
    length += bytes.size;
    const uint8_t* next = bytes.data;
    size_t left = bytes.size;
    if (used != 0) {
        size_t taken = left < Block - used ? left : Block - used;
        prMemCopy(block + used, next, taken);
        next += taken;
        left -= taken;
        if (used + taken < Block)
            return;
        compress(state, block);
    }
    for (; left >= Block; next += Block, left -= Block)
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

// Pads the message and folds its last blocks into `state`, with the message's bit length in `order` in the last eighth
// of the block: 8 bytes for 64-byte blocks, and 16 for 128-byte blocks, whose high half is zero since `length` counts
// bytes in 64 bits.
template <size_t Block, typename State, typename Compress>
void digestBlockEnd(State& state, uint64_t length, uint8_t* block, DigestLengthOrder order, Compress compress) {
    constexpr size_t kLengthBytes = Block / 8;
    size_t used = size_t(length % Block);
    block[used++] = 0x80;
    if (used > Block - kLengthBytes) {
        prMemZero(block + used, Block - used);
        compress(state, block);
        used = 0;
    }
    prMemZero(block + used, Block - 8 - used);
    // The bit length is length * 8, of which the bits shifted out of 64 belong to the high half of a 16-byte field.
    if (order == DigestLengthOrder_Big) {
        if constexpr (kLengthBytes == 16)
            prMemWriteBeU64(block + Block - 16, length >> 61);
        prMemWriteBeU64(block + Block - 8, length * 8);
    } else {
        prMemWriteLeU64(block + Block - 8, length * 8);
    }
    compress(state, block);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

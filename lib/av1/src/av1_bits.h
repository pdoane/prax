// The bit reader of AV1's headers: the descriptors that read bits directly from the bitstream (AV1 4.10, 8.1).

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A position in a span of bytes, in bits from its first byte's most significant bit. A read past the end reads zeros
// and sets `overrun`, so that a parser checks once, after a run of reads, that its syntax fit its bytes.
struct Av1BitReader {
    const uint8_t* PR_NULLABLE data;
    size_t size;            // in bytes
    uint64_t position;      // in bits
    bool overrun;
};

// Returns a reader at the start of `bytes`.
Av1BitReader av1BitReaderCreate(PrByteView bytes);

// Reads f(n), an unsigned number of `bits` bits, most significant first. `bits` is at most 32.
uint32_t av1BitsRead(Av1BitReader& reader, uint32_t bits);

// Reads f(1) as a flag.
bool av1BitsReadFlag(Av1BitReader& reader);

// Reads uvlc(), an unsigned number of variable length. A number of 32 or more leading zeros reads as 2^32 - 1.
uint32_t av1BitsReadUvlc(Av1BitReader& reader);

// Reads le(n), an unsigned little-endian number of `bytes` bytes, at most 4. The reader is at a byte.
uint32_t av1BitsReadLe(Av1BitReader& reader, uint32_t bytes);

// Reads leb128(), an unsigned number of up to 8 bytes of 7 bits each. The reader is at a byte. Returns a value past 32
// bits as it is, which a conforming bitstream does not hold.
uint64_t av1BitsReadLeb128(Av1BitReader& reader);

// Reads su(n), a signed number in `bits` bits of two's complement. `bits` is at least 1 and at most 32.
int32_t av1BitsReadSigned(Av1BitReader& reader, uint32_t bits);

// Reads ns(n), an unsigned number below `count`, which codes its smaller values in one bit fewer. `count` is at least
// 1.
uint32_t av1BitsReadNonSymmetric(Av1BitReader& reader, uint32_t count);

// Reads byte_alignment() (AV1 5.3.5). Returns false if a bit that it reads is not zero.
bool av1BitsByteAlign(Av1BitReader& reader);

// Reads trailing_bits() (AV1 5.3.4) to the end of the reader's bytes: a one, then zeros. Returns false if the bits are
// not that pattern, or if the reader is already past them.
bool av1BitsTrailing(Av1BitReader& reader);

// The bytes from the reader's position to its end. The reader is at a byte.
PrByteView av1BitsRest(const Av1BitReader& reader);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// The bit reader of AV1's headers.

#include "av1/src/av1_bits.h"

#include "pr/assert.h"
#include "pr/min_max.h"

namespace pr_impl {

Av1BitReader av1BitReaderCreate(PrByteView bytes) {
    return Av1BitReader{.data = bytes.data, .size = bytes.size};
}

uint32_t av1BitsRead(Av1BitReader& reader, uint32_t bits) {
    PR_ASSERT(bits <= 32);
    const uint64_t end = uint64_t(reader.size) * 8;
    uint64_t value = 0;
    for (uint32_t i = 0; i < bits; ++i) {
        uint32_t bit = 0;
        if (reader.position < end) {
            const uint8_t byte = reader.data[reader.position >> 3];
            bit = (byte >> (7 - (reader.position & 7))) & 1;
        } else {
            reader.overrun = true;
        }
        value = (value << 1) | bit;
        ++reader.position;
    }
    return uint32_t(value);
}

bool av1BitsReadFlag(Av1BitReader& reader) {
    return av1BitsRead(reader, 1) != 0;
}

uint32_t av1BitsReadUvlc(Av1BitReader& reader) {
    uint32_t leadingZeros = 0;
    while (!av1BitsReadFlag(reader)) {
        // A reader past its end reads zeros forever, so the overrun ends the count.
        if (reader.overrun)
            return 0;
        ++leadingZeros;
    }
    if (leadingZeros >= 32)
        return 0xFFFFFFFFu;
    const uint64_t value = av1BitsRead(reader, leadingZeros);
    return uint32_t(value + (uint64_t(1) << leadingZeros) - 1);
}

uint32_t av1BitsReadLe(Av1BitReader& reader, uint32_t bytes) {
    PR_ASSERT(bytes <= 4 && (reader.position & 7) == 0);
    uint32_t value = 0;
    for (uint32_t i = 0; i < bytes; ++i)
        value |= av1BitsRead(reader, 8) << (i * 8);
    return value;
}

uint64_t av1BitsReadLeb128(Av1BitReader& reader) {
    PR_ASSERT((reader.position & 7) == 0);
    uint64_t value = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t byte = av1BitsRead(reader, 8);
        value |= uint64_t(byte & 0x7F) << (i * 7);
        if ((byte & 0x80) == 0)
            break;
    }
    return value;
}

int32_t av1BitsReadSigned(Av1BitReader& reader, uint32_t bits) {
    PR_ASSERT(bits >= 1 && bits <= 32);
    const int64_t value = av1BitsRead(reader, bits);
    const int64_t signMask = int64_t(1) << (bits - 1);
    return int32_t((value & signMask) != 0 ? value - 2 * signMask : value);
}

uint32_t av1BitsReadNonSymmetric(Av1BitReader& reader, uint32_t count) {
    PR_ASSERT(count >= 1);
    uint32_t w = 0;
    for (uint32_t x = count; x != 0; x >>= 1)
        ++w;
    const uint32_t m = uint32_t((uint64_t(1) << w) - count);
    const uint32_t v = av1BitsRead(reader, w - 1);
    if (v < m)
        return v;
    const uint32_t extraBit = av1BitsRead(reader, 1);
    return (v << 1) - m + extraBit;
}

bool av1BitsByteAlign(Av1BitReader& reader) {
    bool zero = true;
    while ((reader.position & 7) != 0)
        zero &= !av1BitsReadFlag(reader);
    return zero;
}

bool av1BitsTrailing(Av1BitReader& reader) {
    const uint64_t end = uint64_t(reader.size) * 8;
    if (reader.overrun || reader.position >= end || !av1BitsReadFlag(reader))
        return false;
    while (reader.position < end) {
        if (av1BitsReadFlag(reader))
            return false;
    }
    return true;
}

PrByteView av1BitsRest(const Av1BitReader& reader) {
    PR_ASSERT((reader.position & 7) == 0);
    const size_t at = min(size_t(reader.position >> 3), reader.size);
    return PrByteView{reader.data + at, reader.size - at};
}

} // namespace pr_impl

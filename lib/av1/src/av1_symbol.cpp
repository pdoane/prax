// AV1's symbol decoder.

#include "av1/src/av1_symbol.h"

#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/min_max.h"

#include "av1/src/av1_tables.h"

namespace pr_impl {

namespace {

// Returns the bit of the decoder's bytes at `position`.
uint32_t bitAt(const Av1SymbolDecoder& decoder, uint64_t position) {
    return (uint32_t(decoder.data[position >> 3]) >> (7 - (position & 7))) & 1;
}

} // namespace

Av1SymbolDecoder av1SymbolDecoderCreate(PrByteView bytes, bool disableCdfUpdate) {
    PR_ASSERT(bytes.size > 0);
    Av1SymbolDecoder decoder = {
        .data = bytes.data,
        .next = bytes.data,
        .end = bytes.data + bytes.size,
        .window = 0,
        .count = 1 - kAv1SymbolValueBits,
        .range = 1u << 15,
        .pastEndBits = 0,
        .disableCdfUpdate = disableCdfUpdate,
    };
    // SymbolValue starts as the first 15 bits, inverted, below a zero (AV1 8.2.2): the window's top bit is that zero,
    // and the data fills it from the next.
    av1SymbolRefill(decoder);
    return decoder;
}

void av1SymbolRefill(Av1SymbolDecoder& decoder) {
    int32_t shift = 64 - kAv1SymbolValueBits - decoder.count - 8;
    uint64_t window = decoder.window;
    while (shift >= 0) {
        if (decoder.next == decoder.end) {
            // Padding zeros, inverted, to the window's end.
            window |= ~(~uint64_t(0) << (shift + 8));
            decoder.pastEndBits += shift + 8;
            decoder.count = 64 - kAv1SymbolValueBits;
            decoder.window = window;
            return;
        }
        window |= uint64_t(uint8_t(~*decoder.next++)) << shift;
        shift -= 8;
    }
    decoder.window = window;
    decoder.count = 64 - kAv1SymbolValueBits - 8 - shift;
}

uint32_t av1SymbolRead(Av1SymbolDecoder& decoder, uint16_t* cdf, uint32_t symbolCount) {
    return av1SymbolReadInline(decoder, cdf, symbolCount);
}

uint32_t av1SymbolReadLiteral(Av1SymbolDecoder& decoder, uint32_t bits) {
    PR_ASSERT(bits <= 32);
    uint32_t x = 0;
    for (uint32_t i = 0; i < bits; ++i)
        x = (x << 1) | uint32_t(av1SymbolReadBool(decoder));
    return x;
}

uint32_t av1SymbolReadNonSymmetric(Av1SymbolDecoder& decoder, uint32_t count) {
    PR_ASSERT(count >= 1);
    const uint32_t w = prU64HighestBit(count) + 1;
    const uint32_t m = (1u << w) - count;
    const uint32_t v = av1SymbolReadLiteral(decoder, w - 1);
    if (v < m)
        return v;
    return (v << 1) - m + uint32_t(av1SymbolReadBool(decoder));
}

bool av1SymbolDecoderExit(const Av1SymbolDecoder& decoder) {
    if (av1SymbolDecoderIsPastEnd(decoder))
        return false;
    // The trailing one bit follows the last bit that the symbols use, which is 15 bits before the last that the decoder
    // has read, counting the padding past the end. Zeros follow it to the end of the bytes.
    const int64_t maxBits = av1SymbolMaxBits(decoder);
    const uint64_t end = uint64_t(decoder.end - decoder.data) * 8;
    const uint64_t read = end - uint64_t(max(maxBits, int64_t(0)));
    const uint64_t trailing = read - uint64_t(min(int64_t(15), maxBits + 15));
    if (bitAt(decoder, trailing) != 1)
        return false;
    for (uint64_t position = trailing + 1; position < end; ++position) {
        if (bitAt(decoder, position) != 0)
            return false;
    }
    return true;
}

} // namespace pr_impl

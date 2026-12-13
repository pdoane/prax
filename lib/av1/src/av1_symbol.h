// AV1's symbol decoder (AV1 8.2): the arithmetic decoder that reads a tile's symbols, and the adaptation of the CDF
// that codes each symbol.

#pragma once

#include "pr/assert.h"
#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/integer.h"
#include "pr/min_max.h"
#include "pr/simd.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The state of the symbol decoder over one tile's bytes. The decoder keeps SymbolValue in the top 16 bits of a window
// of 64, followed by the bits of the data that renormalization shifts into it next, inverted as it XORs them in, so
// that a renormalization is a shift. It refills the window a byte at a time, and past the end of the data with the ones
// of inverted padding zeros.
struct Av1SymbolDecoder {
    const uint8_t* PR_NULLABLE data;
    const uint8_t* PR_NULLABLE next;    // the next byte to refill from
    const uint8_t* PR_NULLABLE end;
    uint64_t window;
    int32_t count;                      // the bits of the window below SymbolValue that hold data or padding
    uint32_t range;                     // SymbolRange
    int64_t pastEndBits;                // the padding bits that refills have shifted into the window past the data
    bool disableCdfUpdate;              // disable_cdf_update: symbols leave their CDFs as they are
};

// Starts decoding `bytes`, which holds at least one byte (AV1 8.2.2, init_symbol).
Av1SymbolDecoder av1SymbolDecoderCreate(PrByteView bytes, bool disableCdfUpdate);

// The bits of the window that SymbolValue takes.
constexpr int32_t kAv1SymbolValueBits = 16;

// Fills the window below SymbolValue with whole bytes of data, inverted, or of padding.
void av1SymbolRefill(Av1SymbolDecoder& decoder);

// Returns SymbolMaxBits: the bits of the data left to read, or, below zero, the number of padding zeros that the
// decoder has read past its end. The bits that it has read are those that it has refilled less those still in the
// window.
inline int64_t av1SymbolMaxBits(const Av1SymbolDecoder& decoder) {
    return int64_t(decoder.end - decoder.next) * 8 + decoder.count - decoder.pastEndBits;
}

// Returns SymbolValue.
inline uint32_t av1SymbolValue(const Av1SymbolDecoder& decoder) {
    return uint32_t(decoder.window >> (64 - kAv1SymbolValueBits));
}

// Renormalizes after a symbol that leaves `range` (AV1 8.2.6), shifting in the bits that the range gains. A
// renormalization shifts in at most 15 bits, since SymbolRange is at least 1 before it and 2^15 after, so the window is
// refilled once it holds fewer.
inline void av1SymbolRenormalize(Av1SymbolDecoder& decoder, uint32_t range) {
    const uint32_t bits = 15 - prU64HighestBit(range);
    decoder.range = range << bits;
    decoder.window <<= bits;
    decoder.count -= int32_t(bits);
    if (decoder.count < 15)
        av1SymbolRefill(decoder);
}

// Whether a symbol's read adapts its CDF: as the decoder's disable_cdf_update says, or, where the caller has read that
// once for many symbols, always or never.
enum {
    Av1CdfUpdate_AsDecoder,
    Av1CdfUpdate_Always,
    Av1CdfUpdate_Never,
};
typedef uint8_t Av1CdfUpdate;

// Adapts `cdf`, of `symbolCount` values, to `symbol` unless Update or the decoder disables updates (AV1 8.2.6). The
// adaptation rate slows as the CDF codes more symbols, up to 32 of them. The probabilities of the values before the
// symbol move toward 0, and the rest toward 1.
template <Av1CdfUpdate Update = Av1CdfUpdate_AsDecoder>
PR_FORCE_INLINE void av1SymbolAdapt(const Av1SymbolDecoder& decoder, uint16_t* cdf, uint32_t symbolCount, uint32_t symbol) {
    PR_ASSERT(Update == Av1CdfUpdate_AsDecoder || decoder.disableCdfUpdate == (Update == Av1CdfUpdate_Never));
    if constexpr (Update == Av1CdfUpdate_Never)
        return;
    if constexpr (Update == Av1CdfUpdate_AsDecoder) {
        if (decoder.disableCdfUpdate)
            return;
    }
    const uint32_t count = cdf[symbolCount];
    const uint32_t rate = 3 + uint32_t(count > 15) + uint32_t(count > 31) + min(prU64HighestBit(symbolCount), 2u);
    for (uint32_t i = 0; i < symbolCount - 1; ++i) {
        const uint32_t p = cdf[i];
        const uint32_t down = p - (p >> rate);
        const uint32_t up = p + (((1u << 15) - p) >> rate);
        cdf[i] = uint16_t(i < symbol ? down : up);
    }
    cdf[symbolCount] = uint16_t(count + uint32_t(count < 32));
}

// Returns the bound of value `symbol` of `cdf`, of `symbolCount` values, below which SymbolValue decodes a later value,
// for SymbolRange >> 8 of `scaled` (AV1 8.2.6). The bounds decrease from one value to the next, and the last is 0.
PR_FORCE_INLINE uint32_t av1SymbolBound(const uint16_t* cdf, uint32_t symbolCount, uint32_t symbol, uint32_t scaled) {
    const uint32_t f = (1u << 15) - cdf[symbol];
    return ((scaled * (f >> kAv1EcProbShift)) >> (7 - kAv1EcProbShift)) +
        uint32_t(kAv1EcMinProb) * (symbolCount - symbol - 1);
}

// Reads a symbol as av1SymbolRead does, inlined into its caller, searching its values in order.
PR_FORCE_INLINE uint32_t av1SymbolReadInline(Av1SymbolDecoder& decoder, uint16_t* cdf, uint32_t symbolCount) {
    const uint32_t value = av1SymbolValue(decoder);
    const uint32_t scaled = decoder.range >> 8;
    uint32_t cur = decoder.range;
    uint32_t prev = 0;
    uint32_t symbol = 0;
    for (;; ++symbol) {
        prev = cur;
        cur = av1SymbolBound(cdf, symbolCount, symbol, scaled);
        if (value >= cur)
            break;
    }
    decoder.window -= uint64_t(cur) << (64 - kAv1SymbolValueBits);
    av1SymbolRenormalize(decoder, prev - cur);
    av1SymbolAdapt(decoder, cdf, symbolCount, symbol);
    return symbol;
}

// Reads a symbol of SymbolCount values, 5 to 16, as av1SymbolReadOf does, with its bounds and its CDF's adaptation in
// vectors of eight entries, each half of which loads four consecutive entries: the CDF's first eight, or four, and the
// eight, or four, up to its last bound, which may repeat some of the first and lie within the CDF. A bound, (f >> 6) *
// (SymbolRange >> 8) of at most 512 * 255, takes 32 bits, and lies above SymbolValue where SymbolValue less the bound
// is negative. The symbol counts the bounds above SymbolValue, each once; its own bounds read from the bounds stored
// after SymbolRange.
template <uint32_t SymbolCount, Av1CdfUpdate Update>
PR_FORCE_INLINE uint32_t av1SymbolReadVector(Av1SymbolDecoder& decoder, uint16_t* cdf) {
    static_assert(SymbolCount >= 5 && SymbolCount <= 16, "one or two vectors of eight cover the bounds");
    static constexpr uint32_t kVectors = SymbolCount <= 8 ? 1 : 2;
    // The last bounds' first entry, and the entry of each lane: the first vector's first half holds the first four
    // entries, and the last vector's second half the last four bounds.
    static constexpr uint32_t kLast = kVectors == 1 ? SymbolCount - 5 : SymbolCount - 9;
    constexpr auto kLanes = []() {
        struct {
            uint32_t halves[kVectors][2];               // each half's first entry
            int32_t minimums[kVectors][8];              // the bounds' added minimum probabilities
            int32_t counted[kVectors][8];               // INT32_MAX where the lane counts, and 0 where it repeats
            int16_t entries[kVectors][8];
        } out = {};
        bool seen[16] = {};
        for (uint32_t v = 0; v < kVectors; ++v) {
            out.halves[v][0] = v == 0 ? 0 : kLast;
            out.halves[v][1] = kVectors == 1 ? kLast : (v == 0 ? 4 : kLast + 4);
            for (uint32_t j = 0; j < 8; ++j) {
                const uint32_t entry = out.halves[v][j / 4] + j % 4;
                out.minimums[v][j] = kAv1EcMinProb * int32_t(SymbolCount - 1 - entry);
                out.counted[v][j] = seen[entry] ? 0 : INT32_MAX;
                out.entries[v][j] = int16_t(entry);
                seen[entry] = true;
            }
        }
        return out;
    }();
    const int32_t value = int32_t(av1SymbolValue(decoder));
    const int16_t scaled = int16_t(decoder.range >> 8);
    const U16x8 one = U16x8::splat(uint16_t(1u << 15));
    const I16x8 zero = I16x8::splat(0);
    const I32x4 values = I32x4::splat(value);
    U16x8 entries[kVectors];
    I32x4 bounds[kVectors][2];
    I32x4 above = I32x4::splat(0);
    for (uint32_t v = 0; v < kVectors; ++v) {
        entries[v] = U16x8::loadHalves(cdf + kLanes.halves[v][0], cdf + kLanes.halves[v][1]);
        const I16x8 f = asSigned(shiftRight(one - entries[v], uint32_t(kAv1EcProbShift)));
        bounds[v][0] =
            shiftRight<7 - kAv1EcProbShift>(multiplyAddLow(f, scaled, zero, 0)) + I32x4::load(kLanes.minimums[v]);
        bounds[v][1] =
            shiftRight<7 - kAv1EcProbShift>(multiplyAddHigh(f, scaled, zero, 0)) + I32x4::load(kLanes.minimums[v] + 4);
        for (uint32_t h = 0; h < 2; ++h)
            above = above + shiftRight<31>(values - min(bounds[v][h], I32x4::load(kLanes.counted[v] + 4 * h)));
    }
    const uint32_t symbol = uint32_t(-laneSum(above));
    // SymbolRange, the bounds, and 0: the symbol's bounds are its entry and the next.
    int32_t all[SymbolCount + 1];
    all[0] = int32_t(decoder.range);
    for (uint32_t v = 0; v < kVectors; ++v) {
        for (uint32_t h = 0; h < 2; ++h)
            bounds[v][h].store(all + 1 + kLanes.halves[v][h]);
    }
    all[SymbolCount] = 0;
    const uint32_t prev = uint32_t(all[symbol]);
    const uint32_t cur = uint32_t(all[symbol + 1]);
    decoder.window -= uint64_t(cur) << (64 - kAv1SymbolValueBits);
    av1SymbolRenormalize(decoder, prev - cur);
    if constexpr (Update == Av1CdfUpdate_Never)
        return symbol;
    if constexpr (Update == Av1CdfUpdate_AsDecoder) {
        if (decoder.disableCdfUpdate)
            return symbol;
    }
    // The entries before the symbol move toward 0, and the rest toward 1. Repeated entries adapt alike.
    const uint32_t count = cdf[SymbolCount];
    const uint32_t rate = 5 + uint32_t(count > 15) + uint32_t(count > 31);
    const I16x8 symbols = I16x8::splat(int16_t(symbol));
    U16x8 adapted[kVectors];
    for (uint32_t v = 0; v < kVectors; ++v) {
        const U16x8 down = entries[v] - shiftRight(entries[v], rate);
        const U16x8 up = entries[v] + shiftRight(one - entries[v], rate);
        const I16x8 before = lessThan(I16x8::load(kLanes.entries[v]), symbols);
        adapted[v] = asUnsigned(select(before, asSigned(down), asSigned(up)));
    }
    for (uint32_t v = 0; v < kVectors; ++v)
        adapted[v].storeHalves(cdf + kLanes.halves[v][0], cdf + kLanes.halves[v][1]);
    cdf[SymbolCount] = uint16_t(count + uint32_t(count < 32));
    return symbol;
}

// Reads a symbol of SymbolCount values as av1SymbolRead does, inlined into its caller. The symbol is the number of
// bounds above SymbolValue, since the bounds decrease, so the decoder computes every bound and counts them without a
// branch, where a search would mispredict where it stops. Update says whether the read adapts the CDF.
template <uint32_t SymbolCount, Av1CdfUpdate Update = Av1CdfUpdate_AsDecoder>
PR_FORCE_INLINE uint32_t av1SymbolReadOf(Av1SymbolDecoder& decoder, uint16_t* cdf) {
    if constexpr (SymbolCount >= 5)
        return av1SymbolReadVector<SymbolCount, Update>(decoder, cdf);
    const uint32_t value = av1SymbolValue(decoder);
    const uint32_t scaled = decoder.range >> 8;
    // The symbol's bounds are the bounds about SymbolValue: the largest at most it, or 0, and the smallest above it, or
    // SymbolRange. The bounds decrease, so SymbolValue lies below every bound before the symbol's and none from it on:
    // from the last bound to the first, each that SymbolValue does not lie below is the nearer, and replaces both with
    // one select each, without a branch or an index. The comparisons run ahead of the selects, in parallel.
    uint32_t bounds[SymbolCount - 1];
    for (uint32_t k = 0; k + 1 < SymbolCount; ++k)
        bounds[k] = av1SymbolBound(cdf, SymbolCount, k, scaled);
    uint32_t symbol = 0;
    uint32_t cur = 0;
    uint32_t prev = bounds[SymbolCount - 2];
    for (uint32_t k = SymbolCount - 1; k-- > 0;) {
        const bool above = value < bounds[k];
        symbol += uint32_t(above);
        cur = above ? cur : bounds[k];
        prev = above ? prev : (k > 0 ? bounds[k - 1] : decoder.range);
    }
    decoder.window -= uint64_t(cur) << (64 - kAv1SymbolValueBits);
    av1SymbolRenormalize(decoder, prev - cur);
    av1SymbolAdapt<Update>(decoder, cdf, SymbolCount, symbol);
    return symbol;
}

// Reads a symbol of `symbolCount` values, at least 2, with `cdf`, and adapts the CDF to it unless the decoder disables
// updates (AV1 8.2.6, read_symbol). `cdf` holds the cumulative probabilities of each value in 1/32768ths, ending with
// 32768, and then the count of the symbols that it has coded.
uint32_t av1SymbolRead(Av1SymbolDecoder& decoder, uint16_t* cdf, uint32_t symbolCount);

// Reads a symbol with a CDF of the specification's layout, whose last entry is its count, inlined with its count.
template <size_t N>
PR_FORCE_INLINE uint32_t av1SymbolRead(Av1SymbolDecoder& decoder, uint16_t (&cdf)[N]) {
    static_assert(N >= 3, "a CDF codes at least two values");
    return av1SymbolReadOf<uint32_t(N - 1)>(decoder, cdf);
}

// Reads a bit of equal probability (AV1 8.2.3, read_bool).
PR_FORCE_INLINE bool av1SymbolReadBool(Av1SymbolDecoder& decoder) {
    // The symbol of a CDF of one half: its first value's bound is half the range, in the decoder's precision.
    const uint32_t bound = ((decoder.range >> 8) << 7) + uint32_t(kAv1EcMinProb);
    // The bit is as likely either way, so its value selects the new range and the window without a branch.
    const bool bit = av1SymbolValue(decoder) < bound;
    decoder.window -= bit ? 0 : uint64_t(bound) << (64 - kAv1SymbolValueBits);
    av1SymbolRenormalize(decoder, bit ? bound : decoder.range - bound);
    return bit;
}

// Reads L(n), an unsigned number of `bits` bits, most significant first, each of equal probability (AV1 8.2.5). `bits`
// is at most 32.
uint32_t av1SymbolReadLiteral(Av1SymbolDecoder& decoder, uint32_t bits);

// Reads NS(n), an unsigned number below `count` coded as ns(n) is, in bits of equal probability (AV1 4.10.10). `count`
// is at least 1.
uint32_t av1SymbolReadNonSymmetric(Av1SymbolDecoder& decoder, uint32_t count);

// Returns true if the decoder's symbols ended where its bytes do (AV1 8.2.4, exit_symbol): at most 14 padding zeros
// past the end, then a one bit and only zeros to the end of the bytes.
bool av1SymbolDecoderExit(const Av1SymbolDecoder& decoder);

// Returns true if the decoder has read more padding past the end of its bytes than a conforming tile may (AV1 8.2.4).
// The tile's symbols then need bytes that its data does not hold.
inline bool av1SymbolDecoderIsPastEnd(const Av1SymbolDecoder& decoder) {
    return av1SymbolMaxBits(decoder) < -14;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

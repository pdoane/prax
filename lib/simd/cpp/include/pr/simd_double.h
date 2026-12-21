// The doubled instruction sets of pr/simd.h: SimdDouble<Isa>, whose vectors are two of Isa's side by side, its blocks
// and then as many more, and whose primitives apply Isa's to each. It is the wide instruction set of a target that has
// no wider vectors of its own, and the reference that one that has them matches (simd_avx2.h). Its primitives are those
// of SimdScalar, in the same order, but for those that a vector of one block alone has (pr/simd.h).

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The doubled instruction set of Isa: its native vectors, pairs of Isa's, and the primitive operations of pr/simd.h on
// them.
template <typename Isa>
struct SimdDouble {
    // The blocks of 128 bits of a vector, twice Isa's, and the instruction set of a vector of half of them.
    static constexpr uint32_t kBlocks = 2 * Isa::kBlocks;
    using Narrow = Isa;

    // A vector: Isa's of its low blocks, then Isa's of its high blocks.
    template <typename Half>
    struct Pair {
        Half low;
        Half high;
    };
    using V8 = Pair<typename Isa::V8>;
    using V16 = Pair<typename Isa::V16>;
    using V32 = Pair<typename Isa::V32>;
    using VF32 = Pair<typename Isa::VF32>;

    // The bytes that each half of a vector loads and stores.
    static constexpr uint32_t kHalfBytes = 16 * Isa::kBlocks;

// A primitive of one vector, of two, or of a vector and a count, that Isa's applies to each half.
#define PR_SIMD_DOUBLE_UNARY(R, name, A)                                                                                \
    static PR_FORCE_INLINE R name(A a) { return {Isa::name(a.low), Isa::name(a.high)}; }
#define PR_SIMD_DOUBLE_BINARY(R, name, A, B)                                                                           \
    static PR_FORCE_INLINE R name(A a, B b) { return {Isa::name(a.low, b.low), Isa::name(a.high, b.high)}; }
#define PR_SIMD_DOUBLE_COUNT(R, name, A)                                                                                \
    static PR_FORCE_INLINE R name(A a, uint32_t count) {                                                               \
        return {Isa::name(a.low, count), Isa::name(a.high, count)};                                                    \
    }
#define PR_SIMD_DOUBLE_CONSTANT(R, name, A)                                                                             \
    template <int32_t N>                                                                                               \
    static PR_FORCE_INLINE R name(A a) {                                                                               \
        return {Isa::template name<N>(a.low), Isa::template name<N>(a.high)};                                          \
    }
#define PR_SIMD_DOUBLE_CONSTANT_BINARY(R, name, A, B)                                                                  \
    template <int32_t N>                                                                                               \
    static PR_FORCE_INLINE R name(A a, B b) {                                                                          \
        return {Isa::template name<N>(a.low, b.low), Isa::template name<N>(a.high, b.high)};                           \
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Construction and memory

    static PR_FORCE_INLINE V8 splat8(uint8_t value) { return {Isa::splat8(value), Isa::splat8(value)}; }
    static PR_FORCE_INLINE V16 splat16(int16_t value) { return {Isa::splat16(value), Isa::splat16(value)}; }
    static PR_FORCE_INLINE V32 splat32(int32_t value) { return {Isa::splat32(value), Isa::splat32(value)}; }
    static PR_FORCE_INLINE VF32 splatF32(float value) { return {Isa::splatF32(value), Isa::splatF32(value)}; }

    static PR_FORCE_INLINE V8 load(const void* PR_NONNULL p) {
        return {Isa::load(p), Isa::load(static_cast<const uint8_t*>(p) + kHalfBytes)};
    }

    static PR_FORCE_INLINE void store(void* PR_NONNULL p, V8 v) {
        Isa::store(p, v.low);
        Isa::store(static_cast<uint8_t*>(p) + kHalfBytes, v.high);
    }

    // A vector of the halves `low` and `high`, and each half of a vector.
    static PR_FORCE_INLINE V8 combineBlocks(typename Isa::V8 low, typename Isa::V8 high) { return {low, high}; }
    static PR_FORCE_INLINE typename Isa::V8 lowBlock(V8 v) { return v.low; }
    static PR_FORCE_INLINE typename Isa::V8 highBlock(V8 v) { return v.high; }

    static PR_FORCE_INLINE V8 loadBlocks(const void* PR_NONNULL low, const void* PR_NONNULL high) {
        return {Isa::load(low), Isa::load(high)};
    }

    static PR_FORCE_INLINE void storeBlocks(void* PR_NONNULL low, void* PR_NONNULL high, V8 v) {
        Isa::store(low, v.low);
        Isa::store(high, v.high);
    }

    // Loads sixteen bytes as the sixteen 16-bit lanes of a vector of two blocks, in order, each widened without its
    // sign, and stores the sixteen signed 16-bit lanes as bytes, in order, each saturated to an unsigned byte: the
    // halves of one of Isa's vectors of bytes.
    static PR_FORCE_INLINE V16 loadWidenU8(const void* PR_NONNULL p) requires(Isa::kBlocks == 1)
    {
        const typename Isa::V8 bytes = Isa::load(p);
        return {Isa::widenLowU8(bytes), Isa::widenHighU8(bytes)};
    }
    static PR_FORCE_INLINE V32 loadWidenU16(const void* PR_NONNULL p) requires(Isa::kBlocks == 1)
    {
        const typename Isa::V16 words = bitCast<typename Isa::V16>(Isa::load(p));
        return {Isa::widenLowU16(words), Isa::widenHighU16(words)};
    }
    static PR_FORCE_INLINE V32 loadWidenI16(const void* PR_NONNULL p) requires(Isa::kBlocks == 1)
    {
        const typename Isa::V16 words = bitCast<typename Isa::V16>(Isa::load(p));
        return {Isa::widenLowI16(words), Isa::widenHighI16(words)};
    }

    static PR_FORCE_INLINE void storeNarrowSatU8(void* PR_NONNULL p, V16 v) requires(Isa::kBlocks == 1)
    {
        Isa::store(p, Isa::narrowSatI16ToU8(v.low, v.high));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lane moves

    PR_SIMD_DOUBLE_CONSTANT_BINARY(V8, alignBytes, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipLow8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipHigh8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipLow16, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipHigh16, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipLow32, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipHigh32, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipLow64, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, zipHigh64, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, unzipEven8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, unzipOdd8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, unzipEven16, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, unzipOdd16, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, unzipEven32, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, unzipOdd32, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, lookup8, V8, V8)

    static PR_FORCE_INLINE V16 gather16(const int16_t* PR_NONNULL table, V16 indices) {
        return {Isa::gather16(table, indices.low), Isa::gather16(table, indices.high)};
    }

    static PR_FORCE_INLINE V32 gather32(const int32_t* PR_NONNULL table, V32 indices) {
        return {Isa::gather32(table, indices.low), Isa::gather32(table, indices.high)};
    }

    // Each half's rows transpose on their own.
    template <typename V, uint32_t Count, typename Transpose>
    static PR_FORCE_INLINE void halves(Pair<V> (&rows)[Count], Transpose transpose) {
        V low[Count];
        V high[Count];
        for (uint32_t i = 0; i < Count; ++i) {
            low[i] = rows[i].low;
            high[i] = rows[i].high;
        }
        transpose(low);
        transpose(high);
        for (uint32_t i = 0; i < Count; ++i)
            rows[i] = {low[i], high[i]};
    }

    static PR_FORCE_INLINE void transpose16(V16 (&rows)[8]) {
        halves(rows, [](typename Isa::V16 (&half)[8]) PR_FORCE_INLINE_LAMBDA { Isa::transpose16(half); });
    }

    static PR_FORCE_INLINE void transpose32(V32 (&rows)[4]) {
        halves(rows, [](typename Isa::V32 (&half)[4]) PR_FORCE_INLINE_LAMBDA { Isa::transpose32(half); });
    }

    static PR_FORCE_INLINE void transposeHalves8(V8 (&rows)[8]) {
        halves(rows, [](typename Isa::V8 (&half)[8]) PR_FORCE_INLINE_LAMBDA { Isa::transposeHalves8(half); });
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Integer arithmetic

    PR_SIMD_DOUBLE_BINARY(V8, add8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, add16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, add32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V8, sub8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, sub16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, sub32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V16, mul16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, mul32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V16, mulHighI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, mulHighU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, mulRoundHighI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, addSatI8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, addSatU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, addSatI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, addSatU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, subSatI8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, subSatU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, subSatI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, subSatU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, minI8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, minU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, minI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, minU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, minI32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V32, minU32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V8, maxI8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, maxU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, maxI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, maxU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, maxI32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V32, maxU32, V32, V32)
    PR_SIMD_DOUBLE_UNARY(V8, absI8, V8)
    PR_SIMD_DOUBLE_UNARY(V16, absI16, V16)
    PR_SIMD_DOUBLE_UNARY(V32, absI32, V32)
    PR_SIMD_DOUBLE_BINARY(V8, absDiffU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, absDiffU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, averageU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, averageU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, halvingAddU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, halvingAddU16, V16, V16)

    // -----------------------------------------------------------------------------------------------------------------
    // Bits and shifts

    PR_SIMD_DOUBLE_BINARY(V8, and8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, or8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, xor8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, andNot8, V8, V8)
    PR_SIMD_DOUBLE_CONSTANT(V8, shiftLeft8, V8)
    PR_SIMD_DOUBLE_CONSTANT(V16, shiftLeft16, V16)
    PR_SIMD_DOUBLE_CONSTANT(V32, shiftLeft32, V32)
    PR_SIMD_DOUBLE_CONSTANT(V8, shiftRightI8, V8)
    PR_SIMD_DOUBLE_CONSTANT(V8, shiftRightU8, V8)
    PR_SIMD_DOUBLE_CONSTANT(V16, shiftRightI16, V16)
    PR_SIMD_DOUBLE_CONSTANT(V16, shiftRightU16, V16)
    PR_SIMD_DOUBLE_CONSTANT(V32, shiftRightI32, V32)
    PR_SIMD_DOUBLE_CONSTANT(V32, shiftRightU32, V32)
    PR_SIMD_DOUBLE_COUNT(V16, shiftLeftBy16, V16)
    PR_SIMD_DOUBLE_COUNT(V32, shiftLeftBy32, V32)
    PR_SIMD_DOUBLE_COUNT(V8, shiftRightByU8, V8)
    PR_SIMD_DOUBLE_COUNT(V16, shiftRightByI16, V16)
    PR_SIMD_DOUBLE_COUNT(V16, shiftRightByU16, V16)
    PR_SIMD_DOUBLE_COUNT(V32, shiftRightByI32, V32)
    PR_SIMD_DOUBLE_COUNT(V32, shiftRightByU32, V32)
    PR_SIMD_DOUBLE_CONSTANT(V16, shiftRightRoundI16, V16)
    PR_SIMD_DOUBLE_CONSTANT(V16, shiftRightRoundU16, V16)
    PR_SIMD_DOUBLE_CONSTANT(V32, shiftRightRoundI32, V32)
    PR_SIMD_DOUBLE_COUNT(V16, shiftRightRoundByI16, V16)
    PR_SIMD_DOUBLE_COUNT(V32, shiftRightRoundByI32, V32)

    // -----------------------------------------------------------------------------------------------------------------
    // Widening and narrowing

    PR_SIMD_DOUBLE_UNARY(V16, widenLowU8, V8)
    PR_SIMD_DOUBLE_UNARY(V16, widenHighU8, V8)
    PR_SIMD_DOUBLE_UNARY(V16, widenLowI8, V8)
    PR_SIMD_DOUBLE_UNARY(V16, widenHighI8, V8)
    PR_SIMD_DOUBLE_UNARY(V32, widenLowU16, V16)
    PR_SIMD_DOUBLE_UNARY(V32, widenHighU16, V16)
    PR_SIMD_DOUBLE_UNARY(V32, widenLowI16, V16)
    PR_SIMD_DOUBLE_UNARY(V32, widenHighI16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, narrowSatI16ToU8, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V8, narrowSatI16ToI8, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, narrowSatI32ToI16, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V16, narrowSatI32ToU16, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V8, narrowTrunc16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, narrowTrunc32, V32, V32)
    PR_SIMD_DOUBLE_CONSTANT_BINARY(V16, narrowRoundI32ToI16, V32, V32)
    PR_SIMD_DOUBLE_CONSTANT_BINARY(V16, narrowRoundInRangeI32ToI16, V32, V32)
    PR_SIMD_DOUBLE_CONSTANT_BINARY(V8, narrowRoundI16ToU8, V16, V16)
    PR_SIMD_DOUBLE_UNARY(V16, pairSumsU8, V8)
    PR_SIMD_DOUBLE_UNARY(V32, pairSumsI16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, dotI16, V16, V16)

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, V16 c, V16 b, V16 d) {
        return {Isa::multiplyAddLowI16(a.low, c.low, b.low, d.low), Isa::multiplyAddLowI16(a.high, c.high, b.high, d.high)};
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, V16 c, V16 b, V16 d) {
        return {
            Isa::multiplyAddHighI16(a.low, c.low, b.low, d.low),
            Isa::multiplyAddHighI16(a.high, c.high, b.high, d.high),
        };
    }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, int16_t c, V16 b, int16_t d) {
        return {Isa::multiplyAddLowI16(a.low, c, b.low, d), Isa::multiplyAddLowI16(a.high, c, b.high, d)};
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, int16_t c, V16 b, int16_t d) {
        return {Isa::multiplyAddHighI16(a.low, c, b.low, d), Isa::multiplyAddHighI16(a.high, c, b.high, d)};
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateLowI16(V32 acc, V16 a, V16 b) {
        return {
            Isa::multiplyAccumulateLowI16(acc.low, a.low, b.low),
            Isa::multiplyAccumulateLowI16(acc.high, a.high, b.high),
        };
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateHighI16(V32 acc, V16 a, V16 b) {
        return {
            Isa::multiplyAccumulateHighI16(acc.low, a.low, b.low),
            Isa::multiplyAccumulateHighI16(acc.high, a.high, b.high),
        };
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Comparisons, masks and sums

    PR_SIMD_DOUBLE_BINARY(V8, equal8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, equal16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, equal32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V8, lessThanI8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V8, lessThanU8, V8, V8)
    PR_SIMD_DOUBLE_BINARY(V16, lessThanI16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V16, lessThanU16, V16, V16)
    PR_SIMD_DOUBLE_BINARY(V32, lessThanI32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V32, lessThanU32, V32, V32)
    PR_SIMD_DOUBLE_BINARY(V32, equalF32, VF32, VF32)
    PR_SIMD_DOUBLE_BINARY(V32, lessThanF32, VF32, VF32)

    static PR_FORCE_INLINE V8 select8(V8 mask, V8 a, V8 b) {
        return {Isa::select8(mask.low, a.low, b.low), Isa::select8(mask.high, a.high, b.high)};
    }

    static PR_FORCE_INLINE bool any8(V8 a) { return Isa::any8(a.low) || Isa::any8(a.high); }
    static PR_FORCE_INLINE bool all8(V8 a) { return Isa::all8(a.low) && Isa::all8(a.high); }

    // The low half's lanes are the low bits.
    static PR_FORCE_INLINE uint32_t bitMask8(V8 a) requires(kHalfBytes <= 16)
    {
        return Isa::bitMask8(a.low) | Isa::bitMask8(a.high) << kHalfBytes;
    }

    // The halves' sums add.
    static PR_FORCE_INLINE uint32_t sumU8(V8 a) { return Isa::sumU8(a.low) + Isa::sumU8(a.high); }
    static PR_FORCE_INLINE int32_t sumI16(V16 a) { return Isa::sumI16(a.low) + Isa::sumI16(a.high); }
    static PR_FORCE_INLINE int32_t sum32(V32 a) { return int32_t(uint32_t(Isa::sum32(a.low)) +
        uint32_t(Isa::sum32(a.high))); }
    static PR_FORCE_INLINE float sumF32(VF32 a) { return Isa::sumF32(a.low) + Isa::sumF32(a.high); }

    // -----------------------------------------------------------------------------------------------------------------
    // Floats

    PR_SIMD_DOUBLE_BINARY(VF32, addF32, VF32, VF32)
    PR_SIMD_DOUBLE_BINARY(VF32, subF32, VF32, VF32)
    PR_SIMD_DOUBLE_BINARY(VF32, mulF32, VF32, VF32)
    PR_SIMD_DOUBLE_BINARY(VF32, divF32, VF32, VF32)
    PR_SIMD_DOUBLE_BINARY(VF32, minF32, VF32, VF32)
    PR_SIMD_DOUBLE_BINARY(VF32, maxF32, VF32, VF32)
    PR_SIMD_DOUBLE_UNARY(VF32, sqrtF32, VF32)
    PR_SIMD_DOUBLE_UNARY(VF32, floorF32, VF32)
    PR_SIMD_DOUBLE_UNARY(VF32, convertI32ToF32, V32)
    PR_SIMD_DOUBLE_UNARY(V32, truncateF32ToI32, VF32)
    PR_SIMD_DOUBLE_UNARY(V32, roundF32ToI32, VF32)

#undef PR_SIMD_DOUBLE_UNARY
#undef PR_SIMD_DOUBLE_BINARY
#undef PR_SIMD_DOUBLE_COUNT
#undef PR_SIMD_DOUBLE_CONSTANT
#undef PR_SIMD_DOUBLE_CONSTANT_BINARY
};

} // namespace pr

PR_ASSUME_NONNULL_END

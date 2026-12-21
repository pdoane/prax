// The wide x86-64 instruction set of pr/simd.h: the 256-bit forms of AVX2, at x86-64-v3, the level that an x86-64 build
// targets. A vector is two blocks of 128 bits, on each of which AVX2's shuffles, packs and unpacks act on their own, as
// pr/simd.h's operations do. Its primitives are those of SimdDouble<SimdX86>, which it matches lane for lane, in the
// same order.

#pragma once

#include "pr/base.h"
#include "pr/simd_x86.h"

#include <immintrin.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The wide x86-64-v3 instruction set: its native vectors and the primitive operations of pr/simd.h on them.
struct SimdAvx2 {
    // The blocks of 128 bits of a vector, and the instruction set of a vector of one of them.
    static constexpr uint32_t kBlocks = 2;
    using Narrow = SimdX86;

    // The native vectors of 256 bits: thirty-two lanes of 8 bits, sixteen of 16, eight of 32, and eight floats. An
    // integer vector's lanes are signed or unsigned as each operation reads them.
    using V8 = __m256i;
    using V16 = __m256i;
    using V32 = __m256i;
    using VF32 = __m256;

    // A vector's low block and its high block, and the vector of two blocks.
    static PR_FORCE_INLINE __m128i low(__m256i v) { return _mm256_castsi256_si128(v); }
    static PR_FORCE_INLINE __m128i high(__m256i v) { return _mm256_extracti128_si256(v, 1); }

    static PR_FORCE_INLINE __m256i of(__m128i low, __m128i high) {
        return _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
    }

    // Flips the sign bit of each lane, which orders unsigned lanes as signed ones.
    static PR_FORCE_INLINE __m256i flip8(__m256i v) { return _mm256_xor_si256(v, _mm256_set1_epi8(int8_t(0x80))); }
    static PR_FORCE_INLINE __m256i flip16(__m256i v) { return _mm256_xor_si256(v, _mm256_set1_epi16(int16_t(0x8000))); }

    static PR_FORCE_INLINE __m256i flip32(__m256i v) {
        return _mm256_xor_si256(v, _mm256_set1_epi32(int32_t(0x80000000u)));
    }

    // A byte shuffle of each block by a constant table of 16 indices, of which those of 0x80 or more give zero.
    static PR_FORCE_INLINE __m256i shuffleBytes(__m256i v, const int8_t (&indices)[16]) {
        return _mm256_shuffle_epi8(v,
            _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(indices))));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Construction and memory

    static PR_FORCE_INLINE V8 splat8(uint8_t value) { return _mm256_set1_epi8(int8_t(value)); }
    static PR_FORCE_INLINE V16 splat16(int16_t value) { return _mm256_set1_epi16(value); }
    static PR_FORCE_INLINE V32 splat32(int32_t value) { return _mm256_set1_epi32(value); }
    static PR_FORCE_INLINE VF32 splatF32(float value) { return _mm256_set1_ps(value); }
    static PR_FORCE_INLINE V8 load(const void* PR_NONNULL p) {
        return _mm256_loadu_si256(static_cast<const __m256i*>(p));
    }

    static PR_FORCE_INLINE void store(void* PR_NONNULL p, V8 v) { _mm256_storeu_si256(static_cast<__m256i*>(p), v); }

    // A vector of the two blocks `low` and `high`, and each block of a vector.
    static PR_FORCE_INLINE V8 combineBlocks(__m128i lowBlock, __m128i highBlock) { return of(lowBlock, highBlock); }
    static PR_FORCE_INLINE __m128i lowBlock(V8 v) { return low(v); }
    static PR_FORCE_INLINE __m128i highBlock(V8 v) { return high(v); }

    static PR_FORCE_INLINE V8 loadBlocks(const void* PR_NONNULL low, const void* PR_NONNULL high) {
        return of(_mm_loadu_si128(static_cast<const __m128i*>(low)),
            _mm_loadu_si128(static_cast<const __m128i*>(high)));
    }

    static PR_FORCE_INLINE void storeBlocks(void* PR_NONNULL lowAt, void* PR_NONNULL highAt, V8 v) {
        _mm_storeu_si128(static_cast<__m128i*>(lowAt), low(v));
        _mm_storeu_si128(static_cast<__m128i*>(highAt), high(v));
    }

    // Loads sixteen bytes as the sixteen 16-bit lanes of a vector, in order, each widened without its sign, and stores
    // the sixteen signed 16-bit lanes of a vector as bytes, in order, each saturated to an unsigned byte.
    static PR_FORCE_INLINE V16 loadWidenU8(const void* PR_NONNULL p) {
        return _mm256_cvtepu8_epi16(_mm_loadu_si128(static_cast<const __m128i*>(p)));
    }
    static PR_FORCE_INLINE V32 loadWidenU16(const void* PR_NONNULL p) {
        return _mm256_cvtepu16_epi32(_mm_loadu_si128(static_cast<const __m128i*>(p)));
    }
    static PR_FORCE_INLINE V32 loadWidenI16(const void* PR_NONNULL p) {
        return _mm256_cvtepi16_epi32(_mm_loadu_si128(static_cast<const __m128i*>(p)));
    }

    static PR_FORCE_INLINE void storeNarrowSatU8(void* PR_NONNULL p, V16 v) {
        _mm_storeu_si128(static_cast<__m128i*>(p), _mm_packus_epi16(low(v), high(v)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lane moves

    template <int32_t N>
    static PR_FORCE_INLINE V8 alignBytes(V8 a, V8 b) {
        if constexpr (N == 16)
            return b;
        else
            return _mm256_alignr_epi8(b, a, N);
    }

    static PR_FORCE_INLINE V8 zipLow8(V8 a, V8 b) { return _mm256_unpacklo_epi8(a, b); }
    static PR_FORCE_INLINE V8 zipHigh8(V8 a, V8 b) { return _mm256_unpackhi_epi8(a, b); }
    static PR_FORCE_INLINE V8 zipLow16(V8 a, V8 b) { return _mm256_unpacklo_epi16(a, b); }
    static PR_FORCE_INLINE V8 zipHigh16(V8 a, V8 b) { return _mm256_unpackhi_epi16(a, b); }
    static PR_FORCE_INLINE V8 zipLow32(V8 a, V8 b) { return _mm256_unpacklo_epi32(a, b); }
    static PR_FORCE_INLINE V8 zipHigh32(V8 a, V8 b) { return _mm256_unpackhi_epi32(a, b); }
    static PR_FORCE_INLINE V8 zipLow64(V8 a, V8 b) { return _mm256_unpacklo_epi64(a, b); }
    static PR_FORCE_INLINE V8 zipHigh64(V8 a, V8 b) { return _mm256_unpackhi_epi64(a, b); }

    // Each block's even or odd lanes gather into its low half, and the halves combine.
    static PR_FORCE_INLINE V8 unzipEven8(V8 a, V8 b) {
        static constexpr int8_t kEven[16] = {0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm256_unpacklo_epi64(shuffleBytes(a, kEven), shuffleBytes(b, kEven));
    }

    static PR_FORCE_INLINE V8 unzipOdd8(V8 a, V8 b) {
        static constexpr int8_t kOdd[16] = {1, 3, 5, 7, 9, 11, 13, 15, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm256_unpacklo_epi64(shuffleBytes(a, kOdd), shuffleBytes(b, kOdd));
    }

    static PR_FORCE_INLINE V8 unzipEven16(V8 a, V8 b) {
        static constexpr int8_t kEven[16] = {0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm256_unpacklo_epi64(shuffleBytes(a, kEven), shuffleBytes(b, kEven));
    }

    static PR_FORCE_INLINE V8 unzipOdd16(V8 a, V8 b) {
        static constexpr int8_t kOdd[16] = {2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm256_unpacklo_epi64(shuffleBytes(a, kOdd), shuffleBytes(b, kOdd));
    }

    static PR_FORCE_INLINE V8 unzipEven32(V8 a, V8 b) {
        return _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(a), _mm256_castsi256_ps(b), _MM_SHUFFLE(2, 0, 2, 0)));
    }

    static PR_FORCE_INLINE V8 unzipOdd32(V8 a, V8 b) {
        return _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(a), _mm256_castsi256_ps(b), _MM_SHUFFLE(3, 1, 3, 1)));
    }

    // A byte shuffle reads only an index's low four bits below 0x80, so an index past the block saturates past 0x7F,
    // which gives zero, and one within it keeps its low bits.
    static PR_FORCE_INLINE V8 lookup8(V8 table, V8 indices) {
        return _mm256_shuffle_epi8(table, _mm256_adds_epu8(indices, _mm256_set1_epi8(0x70)));
    }

    // Each block gathers as SimdX86's does.
    static PR_FORCE_INLINE V16 gather16(const int16_t* PR_NONNULL table, V16 indices) {
        return of(SimdX86::gather16(table, low(indices)), SimdX86::gather16(table, high(indices)));
    }

    static PR_FORCE_INLINE V32 gather32(const int32_t* PR_NONNULL table, V32 indices) {
        return _mm256_i32gather_epi32(table, indices, 4);
    }

    // Lanes interleave in pairs, then pairs of lanes, then halves, in each block.
    static PR_FORCE_INLINE void transpose16(V16 (&rows)[8]) {
        const __m256i a = _mm256_unpacklo_epi16(rows[0], rows[1]);
        const __m256i b = _mm256_unpackhi_epi16(rows[0], rows[1]);
        const __m256i c = _mm256_unpacklo_epi16(rows[2], rows[3]);
        const __m256i d = _mm256_unpackhi_epi16(rows[2], rows[3]);
        const __m256i e = _mm256_unpacklo_epi16(rows[4], rows[5]);
        const __m256i f = _mm256_unpackhi_epi16(rows[4], rows[5]);
        const __m256i g = _mm256_unpacklo_epi16(rows[6], rows[7]);
        const __m256i h = _mm256_unpackhi_epi16(rows[6], rows[7]);
        const __m256i ac0 = _mm256_unpacklo_epi32(a, c);
        const __m256i ac1 = _mm256_unpackhi_epi32(a, c);
        const __m256i bd0 = _mm256_unpacklo_epi32(b, d);
        const __m256i bd1 = _mm256_unpackhi_epi32(b, d);
        const __m256i eg0 = _mm256_unpacklo_epi32(e, g);
        const __m256i eg1 = _mm256_unpackhi_epi32(e, g);
        const __m256i fh0 = _mm256_unpacklo_epi32(f, h);
        const __m256i fh1 = _mm256_unpackhi_epi32(f, h);
        rows[0] = _mm256_unpacklo_epi64(ac0, eg0);
        rows[1] = _mm256_unpackhi_epi64(ac0, eg0);
        rows[2] = _mm256_unpacklo_epi64(ac1, eg1);
        rows[3] = _mm256_unpackhi_epi64(ac1, eg1);
        rows[4] = _mm256_unpacklo_epi64(bd0, fh0);
        rows[5] = _mm256_unpackhi_epi64(bd0, fh0);
        rows[6] = _mm256_unpacklo_epi64(bd1, fh1);
        rows[7] = _mm256_unpackhi_epi64(bd1, fh1);
    }

    // Pairs of lanes interleave, and then pairs of pairs, in each block.
    static PR_FORCE_INLINE void transpose32(V32 (&rows)[4]) {
        const __m256i ab0 = _mm256_unpacklo_epi32(rows[0], rows[1]);
        const __m256i cd0 = _mm256_unpacklo_epi32(rows[2], rows[3]);
        const __m256i ab1 = _mm256_unpackhi_epi32(rows[0], rows[1]);
        const __m256i cd1 = _mm256_unpackhi_epi32(rows[2], rows[3]);
        rows[0] = _mm256_unpacklo_epi64(ab0, cd0);
        rows[1] = _mm256_unpackhi_epi64(ab0, cd0);
        rows[2] = _mm256_unpacklo_epi64(ab1, cd1);
        rows[3] = _mm256_unpackhi_epi64(ab1, cd1);
    }

    // The interleaves of SimdX86's, in each block.
    static PR_FORCE_INLINE void transposeHalves8(V8 (&rows)[8]) {
        __m256i bytes[8];
        for (uint32_t i = 0; i < 4; ++i) {
            bytes[i] = _mm256_unpacklo_epi8(rows[2 * i], rows[2 * i + 1]);
            bytes[i + 4] = _mm256_unpackhi_epi8(rows[2 * i], rows[2 * i + 1]);
        }
        __m256i pairs[8];
        for (uint32_t h = 0; h < 8; h += 4) {
            for (uint32_t i = 0; i < 2; ++i) {
                pairs[h + i] = _mm256_unpacklo_epi16(bytes[h + 2 * i], bytes[h + 2 * i + 1]);
                pairs[h + i + 2] = _mm256_unpackhi_epi16(bytes[h + 2 * i], bytes[h + 2 * i + 1]);
            }
        }
        __m256i quads[8];
        for (uint32_t h = 0; h < 8; h += 4) {
            for (uint32_t i = 0; i < 2; ++i) {
                quads[h + 2 * i] = _mm256_unpacklo_epi32(pairs[h + 2 * i], pairs[h + 2 * i + 1]);
                quads[h + 2 * i + 1] = _mm256_unpackhi_epi32(pairs[h + 2 * i], pairs[h + 2 * i + 1]);
            }
        }
        for (uint32_t k = 0; k < 4; ++k) {
            rows[2 * k] = _mm256_unpacklo_epi64(quads[k], quads[k + 4]);
            rows[2 * k + 1] = _mm256_unpackhi_epi64(quads[k], quads[k + 4]);
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Integer arithmetic

    static PR_FORCE_INLINE V8 add8(V8 a, V8 b) { return _mm256_add_epi8(a, b); }
    static PR_FORCE_INLINE V16 add16(V16 a, V16 b) { return _mm256_add_epi16(a, b); }
    static PR_FORCE_INLINE V32 add32(V32 a, V32 b) { return _mm256_add_epi32(a, b); }
    static PR_FORCE_INLINE V8 sub8(V8 a, V8 b) { return _mm256_sub_epi8(a, b); }
    static PR_FORCE_INLINE V16 sub16(V16 a, V16 b) { return _mm256_sub_epi16(a, b); }
    static PR_FORCE_INLINE V32 sub32(V32 a, V32 b) { return _mm256_sub_epi32(a, b); }
    static PR_FORCE_INLINE V16 mul16(V16 a, V16 b) { return _mm256_mullo_epi16(a, b); }
    static PR_FORCE_INLINE V32 mul32(V32 a, V32 b) { return _mm256_mullo_epi32(a, b); }
    static PR_FORCE_INLINE V16 mulHighI16(V16 a, V16 b) { return _mm256_mulhi_epi16(a, b); }
    static PR_FORCE_INLINE V16 mulHighU16(V16 a, V16 b) { return _mm256_mulhi_epu16(a, b); }

    // The one product that overflows, of -32768 by itself, saturates to 32767, as in SimdX86.
    static PR_FORCE_INLINE V16 mulRoundHighI16(V16 a, V16 b) {
        const __m256i product = _mm256_mulhrs_epi16(a, b);
        return _mm256_xor_si256(product, _mm256_cmpeq_epi16(product, _mm256_set1_epi16(INT16_MIN)));
    }

    static PR_FORCE_INLINE V8 addSatI8(V8 a, V8 b) { return _mm256_adds_epi8(a, b); }
    static PR_FORCE_INLINE V8 addSatU8(V8 a, V8 b) { return _mm256_adds_epu8(a, b); }
    static PR_FORCE_INLINE V16 addSatI16(V16 a, V16 b) { return _mm256_adds_epi16(a, b); }
    static PR_FORCE_INLINE V16 addSatU16(V16 a, V16 b) { return _mm256_adds_epu16(a, b); }
    static PR_FORCE_INLINE V8 subSatI8(V8 a, V8 b) { return _mm256_subs_epi8(a, b); }
    static PR_FORCE_INLINE V8 subSatU8(V8 a, V8 b) { return _mm256_subs_epu8(a, b); }
    static PR_FORCE_INLINE V16 subSatI16(V16 a, V16 b) { return _mm256_subs_epi16(a, b); }
    static PR_FORCE_INLINE V16 subSatU16(V16 a, V16 b) { return _mm256_subs_epu16(a, b); }
    static PR_FORCE_INLINE V8 minI8(V8 a, V8 b) { return _mm256_min_epi8(a, b); }
    static PR_FORCE_INLINE V8 minU8(V8 a, V8 b) { return _mm256_min_epu8(a, b); }
    static PR_FORCE_INLINE V16 minI16(V16 a, V16 b) { return _mm256_min_epi16(a, b); }
    static PR_FORCE_INLINE V16 minU16(V16 a, V16 b) { return _mm256_min_epu16(a, b); }
    static PR_FORCE_INLINE V32 minI32(V32 a, V32 b) { return _mm256_min_epi32(a, b); }
    static PR_FORCE_INLINE V32 minU32(V32 a, V32 b) { return _mm256_min_epu32(a, b); }
    static PR_FORCE_INLINE V8 maxI8(V8 a, V8 b) { return _mm256_max_epi8(a, b); }
    static PR_FORCE_INLINE V8 maxU8(V8 a, V8 b) { return _mm256_max_epu8(a, b); }
    static PR_FORCE_INLINE V16 maxI16(V16 a, V16 b) { return _mm256_max_epi16(a, b); }
    static PR_FORCE_INLINE V16 maxU16(V16 a, V16 b) { return _mm256_max_epu16(a, b); }
    static PR_FORCE_INLINE V32 maxI32(V32 a, V32 b) { return _mm256_max_epi32(a, b); }
    static PR_FORCE_INLINE V32 maxU32(V32 a, V32 b) { return _mm256_max_epu32(a, b); }
    static PR_FORCE_INLINE V8 absI8(V8 a) { return _mm256_abs_epi8(a); }
    static PR_FORCE_INLINE V16 absI16(V16 a) { return _mm256_abs_epi16(a); }
    static PR_FORCE_INLINE V32 absI32(V32 a) { return _mm256_abs_epi32(a); }
    static PR_FORCE_INLINE V8 absDiffU8(V8 a, V8 b) { return _mm256_or_si256(_mm256_subs_epu8(a, b), _mm256_subs_epu8(b, a)); }

    static PR_FORCE_INLINE V16 absDiffU16(V16 a, V16 b) {
        return _mm256_or_si256(_mm256_subs_epu16(a, b), _mm256_subs_epu16(b, a));
    }

    static PR_FORCE_INLINE V8 averageU8(V8 a, V8 b) { return _mm256_avg_epu8(a, b); }
    static PR_FORCE_INLINE V16 averageU16(V16 a, V16 b) { return _mm256_avg_epu16(a, b); }

    // The rounded average less the half that it rounded up, which an odd sum has.
    static PR_FORCE_INLINE V8 halvingAddU8(V8 a, V8 b) {
        return _mm256_sub_epi8(_mm256_avg_epu8(a, b), _mm256_and_si256(_mm256_xor_si256(a, b), _mm256_set1_epi8(1)));
    }

    static PR_FORCE_INLINE V16 halvingAddU16(V16 a, V16 b) {
        return _mm256_sub_epi16(_mm256_avg_epu16(a, b), _mm256_and_si256(_mm256_xor_si256(a, b), _mm256_set1_epi16(1)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Bits and shifts

    static PR_FORCE_INLINE V8 and8(V8 a, V8 b) { return _mm256_and_si256(a, b); }
    static PR_FORCE_INLINE V8 or8(V8 a, V8 b) { return _mm256_or_si256(a, b); }
    static PR_FORCE_INLINE V8 xor8(V8 a, V8 b) { return _mm256_xor_si256(a, b); }
    static PR_FORCE_INLINE V8 andNot8(V8 a, V8 b) { return _mm256_andnot_si256(b, a); }

    // As in SimdX86: a byte's shift clears the bits that it takes from its neighbor, and an arithmetic byte shift
    // doubles each byte into a lane.
    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftLeft8(V8 a) {
        return _mm256_and_si256(_mm256_slli_epi16(a, N), _mm256_set1_epi8(int8_t(uint8_t(0xFF << N))));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftLeft16(V16 a) {
        return _mm256_slli_epi16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftLeft32(V32 a) {
        return _mm256_slli_epi32(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightI8(V8 a) {
        const __m256i low = _mm256_srai_epi16(_mm256_unpacklo_epi8(a, a), 8 + N);
        const __m256i high = _mm256_srai_epi16(_mm256_unpackhi_epi8(a, a), 8 + N);
        return _mm256_packs_epi16(low, high);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightU8(V8 a) {
        return _mm256_and_si256(_mm256_srli_epi16(a, N), _mm256_set1_epi8(int8_t(0xFF >> N)));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightI16(V16 a) {
        return _mm256_srai_epi16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightU16(V16 a) {
        return _mm256_srli_epi16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightI32(V32 a) {
        return _mm256_srai_epi32(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightU32(V32 a) {
        return _mm256_srli_epi32(a, N);
    }

    static PR_FORCE_INLINE __m128i countOf(uint32_t count) { return _mm_cvtsi32_si128(int32_t(count)); }
    static PR_FORCE_INLINE V16 shiftLeftBy16(V16 a, uint32_t count) { return _mm256_sll_epi16(a, countOf(count)); }
    static PR_FORCE_INLINE V32 shiftLeftBy32(V32 a, uint32_t count) { return _mm256_sll_epi32(a, countOf(count)); }

    static PR_FORCE_INLINE V8 shiftRightByU8(V8 a, uint32_t count) {
        return _mm256_and_si256(_mm256_srl_epi16(a, countOf(count)), _mm256_set1_epi8(int8_t(0xFF >> count)));
    }

    static PR_FORCE_INLINE V16 shiftRightByI16(V16 a, uint32_t count) { return _mm256_sra_epi16(a, countOf(count)); }
    static PR_FORCE_INLINE V16 shiftRightByU16(V16 a, uint32_t count) { return _mm256_srl_epi16(a, countOf(count)); }
    static PR_FORCE_INLINE V32 shiftRightByI32(V32 a, uint32_t count) { return _mm256_sra_epi32(a, countOf(count)); }
    static PR_FORCE_INLINE V32 shiftRightByU32(V32 a, uint32_t count) { return _mm256_srl_epi32(a, countOf(count)); }

    // The rounding shifts of SimdX86, whose reasons apply as they are.
    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundI16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return _mm256_mulhrs_epi16(a, _mm256_set1_epi16(int16_t(1 << (15 - N))));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundU16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return _mm256_avg_epu16(_mm256_srli_epi16(a, N - 1), _mm256_setzero_si256());
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightRoundI32(V32 a) {
        if constexpr (N == 0)
            return a;
        else if constexpr (N == 1)
            return _mm256_add_epi32(_mm256_srai_epi32(a, 1), _mm256_and_si256(a, _mm256_set1_epi32(1)));
        else
            return _mm256_srai_epi32(_mm256_add_epi32(_mm256_srai_epi32(a, N - 1), _mm256_set1_epi32(1)), 1);
    }

    static PR_FORCE_INLINE V16 shiftRightRoundByI16(V16 a, uint32_t count) {
        if (count == 0)
            return a;
        return _mm256_mulhrs_epi16(a, _mm256_set1_epi16(int16_t(1 << (15 - count))));
    }

    static PR_FORCE_INLINE V32 shiftRightRoundByI32(V32 a, uint32_t count) {
        if (count == 0)
            return a;
        const __m256i half = _mm256_and_si256(_mm256_sra_epi32(a, countOf(count - 1)), _mm256_set1_epi32(1));
        return _mm256_add_epi32(_mm256_sra_epi32(a, countOf(count)), half);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Widening and narrowing

    // Each block's half interleaves with zeros, or with itself and shifts back with its sign.
    static PR_FORCE_INLINE V16 widenLowU8(V8 a) { return _mm256_unpacklo_epi8(a, _mm256_setzero_si256()); }
    static PR_FORCE_INLINE V16 widenHighU8(V8 a) { return _mm256_unpackhi_epi8(a, _mm256_setzero_si256()); }
    static PR_FORCE_INLINE V16 widenLowI8(V8 a) { return _mm256_srai_epi16(_mm256_unpacklo_epi8(a, a), 8); }
    static PR_FORCE_INLINE V16 widenHighI8(V8 a) { return _mm256_srai_epi16(_mm256_unpackhi_epi8(a, a), 8); }
    static PR_FORCE_INLINE V32 widenLowU16(V16 a) { return _mm256_unpacklo_epi16(a, _mm256_setzero_si256()); }
    static PR_FORCE_INLINE V32 widenHighU16(V16 a) { return _mm256_unpackhi_epi16(a, _mm256_setzero_si256()); }
    static PR_FORCE_INLINE V32 widenLowI16(V16 a) { return _mm256_srai_epi32(_mm256_unpacklo_epi16(a, a), 16); }
    static PR_FORCE_INLINE V32 widenHighI16(V16 a) { return _mm256_srai_epi32(_mm256_unpackhi_epi16(a, a), 16); }
    static PR_FORCE_INLINE V8 narrowSatI16ToU8(V16 low, V16 high) { return _mm256_packus_epi16(low, high); }
    static PR_FORCE_INLINE V8 narrowSatI16ToI8(V16 low, V16 high) { return _mm256_packs_epi16(low, high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToI16(V32 low, V32 high) { return _mm256_packs_epi32(low, high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToU16(V32 low, V32 high) { return _mm256_packus_epi32(low, high); }
    static PR_FORCE_INLINE V8 narrowTrunc16(V16 low, V16 high) { return unzipEven8(low, high); }
    static PR_FORCE_INLINE V16 narrowTrunc32(V32 low, V32 high) { return unzipEven16(low, high); }

    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundI32ToI16(V32 low, V32 high) {
        return _mm256_packs_epi32(shiftRightRoundI32<N>(low), shiftRightRoundI32<N>(high));
    }

    // The half that rounds adds without overflow, by the operation's terms, before one shift.
    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundInRangeI32ToI16(V32 low, V32 high) {
        const __m256i half = _mm256_set1_epi32(1 << (N - 1));
        return _mm256_packs_epi32(_mm256_srai_epi32(_mm256_add_epi32(low, half), N),
            _mm256_srai_epi32(_mm256_add_epi32(high, half), N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 narrowRoundI16ToU8(V16 low, V16 high) {
        return _mm256_packus_epi16(shiftRightRoundI16<N>(low), shiftRightRoundI16<N>(high));
    }

    static PR_FORCE_INLINE V16 pairSumsU8(V8 a) { return _mm256_maddubs_epi16(a, _mm256_set1_epi8(1)); }
    static PR_FORCE_INLINE V32 pairSumsI16(V16 a) { return _mm256_madd_epi16(a, _mm256_set1_epi16(1)); }
    static PR_FORCE_INLINE V32 dotI16(V16 a, V16 b) { return _mm256_madd_epi16(a, b); }

    // The lanes of a and b interleave, and each pair multiplies by c and d and adds.
    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, V16 c, V16 b, V16 d) {
        return _mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), _mm256_unpacklo_epi16(c, d));
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, V16 c, V16 b, V16 d) {
        return _mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), _mm256_unpackhi_epi16(c, d));
    }

    static PR_FORCE_INLINE __m256i coefficients(int16_t c, int16_t d) {
        return _mm256_set1_epi32(int32_t((uint32_t(uint16_t(d)) << 16) | uint16_t(c)));
    }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, int16_t c, V16 b, int16_t d) {
        return _mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), coefficients(c, d));
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, int16_t c, V16 b, int16_t d) {
        return _mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), coefficients(c, d));
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateLowI16(V32 acc, V16 a, V16 b) {
        return _mm256_add_epi32(acc, _mm256_mullo_epi32(widenLowI16(a), widenLowI16(b)));
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateHighI16(V32 acc, V16 a, V16 b) {
        return _mm256_add_epi32(acc, _mm256_mullo_epi32(widenHighI16(a), widenHighI16(b)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Comparisons, masks and sums

    static PR_FORCE_INLINE V8 equal8(V8 a, V8 b) { return _mm256_cmpeq_epi8(a, b); }
    static PR_FORCE_INLINE V16 equal16(V16 a, V16 b) { return _mm256_cmpeq_epi16(a, b); }
    static PR_FORCE_INLINE V32 equal32(V32 a, V32 b) { return _mm256_cmpeq_epi32(a, b); }
    static PR_FORCE_INLINE V8 lessThanI8(V8 a, V8 b) { return _mm256_cmpgt_epi8(b, a); }
    static PR_FORCE_INLINE V8 lessThanU8(V8 a, V8 b) { return _mm256_cmpgt_epi8(flip8(b), flip8(a)); }
    static PR_FORCE_INLINE V16 lessThanI16(V16 a, V16 b) { return _mm256_cmpgt_epi16(b, a); }
    static PR_FORCE_INLINE V16 lessThanU16(V16 a, V16 b) { return _mm256_cmpgt_epi16(flip16(b), flip16(a)); }
    static PR_FORCE_INLINE V32 lessThanI32(V32 a, V32 b) { return _mm256_cmpgt_epi32(b, a); }
    static PR_FORCE_INLINE V32 lessThanU32(V32 a, V32 b) { return _mm256_cmpgt_epi32(flip32(b), flip32(a)); }
    static PR_FORCE_INLINE V32 equalF32(VF32 a, VF32 b) { return _mm256_castps_si256(_mm256_cmp_ps(a, b, _CMP_EQ_OQ)); }
    static PR_FORCE_INLINE V32 lessThanF32(VF32 a,
            VF32 b) { return _mm256_castps_si256(_mm256_cmp_ps(a, b, _CMP_LT_OQ)); }

    // A blend by each byte's top bit, which a mask's bytes share with the rest of their bits.
    static PR_FORCE_INLINE V8 select8(V8 mask, V8 a, V8 b) { return _mm256_blendv_epi8(b, a, mask); }
    static PR_FORCE_INLINE bool any8(V8 a) { return _mm256_testz_si256(a, a) == 0; }
    static PR_FORCE_INLINE bool all8(V8 a) { return _mm256_movemask_epi8(_mm256_cmpeq_epi8(a, _mm256_setzero_si256())) == 0; }
    static PR_FORCE_INLINE uint32_t bitMask8(V8 a) { return uint32_t(_mm256_movemask_epi8(a)); }

    // The blocks' sums add, as SimdDouble's do.
    static PR_FORCE_INLINE uint32_t sumU8(V8 a) { return SimdX86::sumU8(low(a)) + SimdX86::sumU8(high(a)); }
    static PR_FORCE_INLINE int32_t sumI16(V16 a) { return sum32(_mm256_madd_epi16(a, _mm256_set1_epi16(1))); }
    static PR_FORCE_INLINE int32_t sum32(V32 a) { return SimdX86::sum32(_mm_add_epi32(low(a), high(a))); }

    static PR_FORCE_INLINE float sumF32(VF32 a) {
        return SimdX86::sumF32(_mm256_castps256_ps128(a)) + SimdX86::sumF32(_mm256_extractf128_ps(a, 1));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Floats

    static PR_FORCE_INLINE VF32 addF32(VF32 a, VF32 b) { return _mm256_add_ps(a, b); }
    static PR_FORCE_INLINE VF32 subF32(VF32 a, VF32 b) { return _mm256_sub_ps(a, b); }
    static PR_FORCE_INLINE VF32 mulF32(VF32 a, VF32 b) { return _mm256_mul_ps(a, b); }
    static PR_FORCE_INLINE VF32 divF32(VF32 a, VF32 b) { return _mm256_div_ps(a, b); }
    static PR_FORCE_INLINE VF32 minF32(VF32 a, VF32 b) { return _mm256_min_ps(a, b); }
    static PR_FORCE_INLINE VF32 maxF32(VF32 a, VF32 b) { return _mm256_max_ps(a, b); }
    static PR_FORCE_INLINE VF32 sqrtF32(VF32 a) { return _mm256_sqrt_ps(a); }
    static PR_FORCE_INLINE VF32 floorF32(VF32 a) { return _mm256_floor_ps(a); }
    static PR_FORCE_INLINE VF32 convertI32ToF32(V32 a) { return _mm256_cvtepi32_ps(a); }
    static PR_FORCE_INLINE V32 truncateF32ToI32(VF32 a) { return _mm256_cvttps_epi32(a); }
    static PR_FORCE_INLINE V32 roundF32ToI32(VF32 a) { return _mm256_cvtps_epi32(a); }
};

} // namespace pr

PR_ASSUME_NONNULL_END

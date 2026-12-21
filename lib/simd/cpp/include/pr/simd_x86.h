// The x86-64 instruction set of pr/simd.h, at x86-64-v3, the level that an x86-64 build targets: SSE4.2, SSSE3 and the
// 128-bit forms of AVX2. Its primitives are those of SimdScalar, in the same order.

#pragma once

#include "pr/base.h"
#include "pr/mem.h"

#include <immintrin.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The x86-64-v3 instruction set: its native vectors and the primitive operations of pr/simd.h on them.
struct SimdX86 {
    // The blocks of 128 bits of a vector, and the instruction set of a vector of one of them: this one.
    static constexpr uint32_t kBlocks = 1;
    using Narrow = SimdX86;

    // The native vectors of 128 bits: sixteen lanes of 8 bits, eight of 16, four of 32, and four floats. An integer
    // vector's lanes are signed or unsigned as each operation reads them.
    using V8 = __m128i;
    using V16 = __m128i;
    using V32 = __m128i;
    using VF32 = __m128;

    // Flips the sign bit of each lane, which orders unsigned lanes as signed ones.
    static PR_FORCE_INLINE __m128i flip8(__m128i v) { return _mm_xor_si128(v, _mm_set1_epi8(int8_t(0x80))); }
    static PR_FORCE_INLINE __m128i flip16(__m128i v) { return _mm_xor_si128(v, _mm_set1_epi16(int16_t(0x8000))); }
    static PR_FORCE_INLINE __m128i flip32(__m128i v) { return _mm_xor_si128(v, _mm_set1_epi32(int32_t(0x80000000u))); }

    // A byte shuffle by a constant table of 16 indices, of which those of 0x80 or more give zero.
    static PR_FORCE_INLINE __m128i shuffleBytes(__m128i v, const int8_t (&indices)[16]) {
        return _mm_shuffle_epi8(v, _mm_loadu_si128(reinterpret_cast<const __m128i*>(indices)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Construction and memory

    static PR_FORCE_INLINE V8 splat8(uint8_t value) { return _mm_set1_epi8(int8_t(value)); }
    static PR_FORCE_INLINE V16 splat16(int16_t value) { return _mm_set1_epi16(value); }
    static PR_FORCE_INLINE V32 splat32(int32_t value) { return _mm_set1_epi32(value); }
    static PR_FORCE_INLINE VF32 splatF32(float value) { return _mm_set1_ps(value); }
    static PR_FORCE_INLINE V8 load(const void* PR_NONNULL p) { return _mm_loadu_si128(static_cast<const __m128i*>(p)); }
    static PR_FORCE_INLINE void store(void* PR_NONNULL p, V8 v) { _mm_storeu_si128(static_cast<__m128i*>(p), v); }
    static PR_FORCE_INLINE V8 loadLow(const void* PR_NONNULL p) {
        return _mm_loadl_epi64(static_cast<const __m128i*>(p));
    }
    static PR_FORCE_INLINE void storeLow(void* PR_NONNULL p, V8 v) { _mm_storel_epi64(static_cast<__m128i*>(p), v); }
    static PR_FORCE_INLINE V8 loadQuarter(const void* PR_NONNULL p) {
        return _mm_cvtsi32_si128(int32_t(prMemReadU32(p)));
    }

    static PR_FORCE_INLINE void storeQuarter(void* PR_NONNULL p, V8 v) {
        const int32_t bits = _mm_cvtsi128_si32(v);
        prMemCopy(p, &bits, 4);
    }

    template <int32_t N>
    static PR_FORCE_INLINE uint8_t extract8(V8 v) {
        return uint8_t(_mm_extract_epi8(v, N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE int16_t extract16(V16 v) {
        return int16_t(_mm_extract_epi16(v, N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE int32_t extract32(V32 v) {
        return _mm_extract_epi32(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE float extractF32(VF32 v) {
        return _mm_cvtss_f32(_mm_shuffle_ps(v, v, N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 splatLane8(V8 v) {
        return _mm_shuffle_epi8(v, _mm_set1_epi8(int8_t(N)));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 splatLane16(V16 v) {
        return _mm_shuffle_epi8(v, _mm_set1_epi16(int16_t(0x0101 * 2 * N + 0x0100)));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 splatLane32(V32 v) {
        return _mm_shuffle_epi32(v, N * 0x55);
    }

    template <int32_t N>
    static PR_FORCE_INLINE VF32 splatLaneF32(VF32 v) {
        return _mm_shuffle_ps(v, v, N * 0x55);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lane moves

    template <int32_t N>
    static PR_FORCE_INLINE V8 alignBytes(V8 a, V8 b) {
        if constexpr (N == 16)
            return b;
        else
            return _mm_alignr_epi8(b, a, N);
    }

    static PR_FORCE_INLINE V8 zipLow8(V8 a, V8 b) { return _mm_unpacklo_epi8(a, b); }
    static PR_FORCE_INLINE V8 zipHigh8(V8 a, V8 b) { return _mm_unpackhi_epi8(a, b); }
    static PR_FORCE_INLINE V8 zipLow16(V8 a, V8 b) { return _mm_unpacklo_epi16(a, b); }
    static PR_FORCE_INLINE V8 zipHigh16(V8 a, V8 b) { return _mm_unpackhi_epi16(a, b); }
    static PR_FORCE_INLINE V8 zipLow32(V8 a, V8 b) { return _mm_unpacklo_epi32(a, b); }
    static PR_FORCE_INLINE V8 zipHigh32(V8 a, V8 b) { return _mm_unpackhi_epi32(a, b); }
    static PR_FORCE_INLINE V8 zipLow64(V8 a, V8 b) { return _mm_unpacklo_epi64(a, b); }
    static PR_FORCE_INLINE V8 zipHigh64(V8 a, V8 b) { return _mm_unpackhi_epi64(a, b); }

    // Each vector's even or odd lanes gather into its low half, and the halves combine.
    static PR_FORCE_INLINE V8 unzipEven8(V8 a, V8 b) {
        static constexpr int8_t kEven[16] = {0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm_unpacklo_epi64(shuffleBytes(a, kEven), shuffleBytes(b, kEven));
    }

    static PR_FORCE_INLINE V8 unzipOdd8(V8 a, V8 b) {
        static constexpr int8_t kOdd[16] = {1, 3, 5, 7, 9, 11, 13, 15, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm_unpacklo_epi64(shuffleBytes(a, kOdd), shuffleBytes(b, kOdd));
    }

    static PR_FORCE_INLINE V8 unzipEven16(V8 a, V8 b) {
        static constexpr int8_t kEven[16] = {0, 1, 4, 5, 8, 9, 12, 13, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm_unpacklo_epi64(shuffleBytes(a, kEven), shuffleBytes(b, kEven));
    }

    static PR_FORCE_INLINE V8 unzipOdd16(V8 a, V8 b) {
        static constexpr int8_t kOdd[16] = {2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1};
        return _mm_unpacklo_epi64(shuffleBytes(a, kOdd), shuffleBytes(b, kOdd));
    }

    static PR_FORCE_INLINE V8 unzipEven32(V8 a, V8 b) {
        return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b), _MM_SHUFFLE(2, 0, 2, 0)));
    }

    static PR_FORCE_INLINE V8 unzipOdd32(V8 a, V8 b) {
        return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a), _mm_castsi128_ps(b), _MM_SHUFFLE(3, 1, 3, 1)));
    }

    // A byte shuffle reads only an index's low four bits below 0x80, so an index past the table saturates past 0x7F,
    // which gives zero, and one within it keeps its low bits.
    static PR_FORCE_INLINE V8 lookup8(V8 table, V8 indices) {
        return _mm_shuffle_epi8(table, _mm_adds_epu8(indices, _mm_set1_epi8(0x70)));
    }

    template <int32_t Lane>
    static PR_FORCE_INLINE V16 gatherFrom(const int16_t* PR_NONNULL table, V16 indices, V16 out) {
        if constexpr (Lane == 8) {
            return out;
        } else {
            out = _mm_insert_epi16(out, table[_mm_extract_epi16(indices, Lane)], Lane);
            return gatherFrom<Lane + 1>(table, indices, out);
        }
    }

    static PR_FORCE_INLINE V16 gather16(const int16_t* PR_NONNULL table, V16 indices) {
        return gatherFrom<0>(table, indices, _mm_setzero_si128());
    }

    static PR_FORCE_INLINE V32 gather32(const int32_t* PR_NONNULL table, V32 indices) {
        return _mm_i32gather_epi32(table, indices, 4);
    }

    // Lanes interleave in pairs, then pairs of lanes, then halves.
    static PR_FORCE_INLINE void transpose16(V16 (&rows)[8]) {
        const __m128i a = _mm_unpacklo_epi16(rows[0], rows[1]);
        const __m128i b = _mm_unpackhi_epi16(rows[0], rows[1]);
        const __m128i c = _mm_unpacklo_epi16(rows[2], rows[3]);
        const __m128i d = _mm_unpackhi_epi16(rows[2], rows[3]);
        const __m128i e = _mm_unpacklo_epi16(rows[4], rows[5]);
        const __m128i f = _mm_unpackhi_epi16(rows[4], rows[5]);
        const __m128i g = _mm_unpacklo_epi16(rows[6], rows[7]);
        const __m128i h = _mm_unpackhi_epi16(rows[6], rows[7]);
        const __m128i ac0 = _mm_unpacklo_epi32(a, c);
        const __m128i ac1 = _mm_unpackhi_epi32(a, c);
        const __m128i bd0 = _mm_unpacklo_epi32(b, d);
        const __m128i bd1 = _mm_unpackhi_epi32(b, d);
        const __m128i eg0 = _mm_unpacklo_epi32(e, g);
        const __m128i eg1 = _mm_unpackhi_epi32(e, g);
        const __m128i fh0 = _mm_unpacklo_epi32(f, h);
        const __m128i fh1 = _mm_unpackhi_epi32(f, h);
        rows[0] = _mm_unpacklo_epi64(ac0, eg0);
        rows[1] = _mm_unpackhi_epi64(ac0, eg0);
        rows[2] = _mm_unpacklo_epi64(ac1, eg1);
        rows[3] = _mm_unpackhi_epi64(ac1, eg1);
        rows[4] = _mm_unpacklo_epi64(bd0, fh0);
        rows[5] = _mm_unpackhi_epi64(bd0, fh0);
        rows[6] = _mm_unpacklo_epi64(bd1, fh1);
        rows[7] = _mm_unpackhi_epi64(bd1, fh1);
    }

    // Pairs of lanes interleave, and then pairs of pairs.
    static PR_FORCE_INLINE void transpose32(V32 (&rows)[4]) {
        const __m128i ab0 = _mm_unpacklo_epi32(rows[0], rows[1]);
        const __m128i cd0 = _mm_unpacklo_epi32(rows[2], rows[3]);
        const __m128i ab1 = _mm_unpackhi_epi32(rows[0], rows[1]);
        const __m128i cd1 = _mm_unpackhi_epi32(rows[2], rows[3]);
        rows[0] = _mm_unpacklo_epi64(ab0, cd0);
        rows[1] = _mm_unpackhi_epi64(ab0, cd0);
        rows[2] = _mm_unpacklo_epi64(ab1, cd1);
        rows[3] = _mm_unpackhi_epi64(ab1, cd1);
    }

    // Three rounds of interleaves, of bytes, of 16-bit pairs and of 32-bit quads, transpose the low halves into the low
    // halves of eight vectors and the high halves into the high halves of eight others, which the 64-bit halves of each
    // pair then trade.
    static PR_FORCE_INLINE void transposeHalves8(V8 (&rows)[8]) {
        __m128i bytes[8];
        for (uint32_t i = 0; i < 4; ++i) {
            bytes[i] = _mm_unpacklo_epi8(rows[2 * i], rows[2 * i + 1]);
            bytes[i + 4] = _mm_unpackhi_epi8(rows[2 * i], rows[2 * i + 1]);
        }
        __m128i pairs[8];
        for (uint32_t h = 0; h < 8; h += 4) {
            for (uint32_t i = 0; i < 2; ++i) {
                pairs[h + i] = _mm_unpacklo_epi16(bytes[h + 2 * i], bytes[h + 2 * i + 1]);
                pairs[h + i + 2] = _mm_unpackhi_epi16(bytes[h + 2 * i], bytes[h + 2 * i + 1]);
            }
        }
        __m128i quads[8];
        for (uint32_t h = 0; h < 8; h += 4) {
            for (uint32_t i = 0; i < 2; ++i) {
                quads[h + 2 * i] = _mm_unpacklo_epi32(pairs[h + 2 * i], pairs[h + 2 * i + 1]);
                quads[h + 2 * i + 1] = _mm_unpackhi_epi32(pairs[h + 2 * i], pairs[h + 2 * i + 1]);
            }
        }
        // quads[k] holds columns 2k and 2k + 1 of the low halves' matrix, and quads[k + 4] of the high halves'.
        for (uint32_t k = 0; k < 4; ++k) {
            rows[2 * k] = _mm_unpacklo_epi64(quads[k], quads[k + 4]);
            rows[2 * k + 1] = _mm_unpackhi_epi64(quads[k], quads[k + 4]);
        }
    }

    // The byte shuffles that move bytes between three interleaved vectors and three separate ones: entry [k][m] moves
    // the bytes of separate vector k that interleaved vector m holds, or the reverse, and zeros the rest.
    struct Interleave3 {
        int8_t separate[3][3][16];      // from interleaved vector m to separate vector k
        int8_t interleaved[3][3][16];   // from separate vector k to interleaved vector m
    };

    static constexpr Interleave3 interleave3() {
        Interleave3 out = {};
        for (uint32_t k = 0; k < 3; ++k) {
            for (uint32_t m = 0; m < 3; ++m) {
                for (uint32_t i = 0; i < 16; ++i) {
                    const uint32_t at = 3 * i + k;
                    out.separate[k][m][i] = int8_t(at / 16 == m ? at % 16 : 0x80);
                    const uint32_t from = 16 * m + i;
                    out.interleaved[k][m][i] = int8_t(from % 3 == k ? from / 3 : 0x80);
                }
            }
        }
        return out;
    }

    // Two and four vectors unzip and zip their bytes in rounds; three shuffle the bytes of each vector into place and
    // combine them.
    template <uint32_t Count>
    static PR_FORCE_INLINE void loadInterleaved8(const uint8_t* PR_NONNULL p, V8 (&out)[Count]) {
        static_assert(Count >= 2 && Count <= 4, "two to four vectors interleave");
        if constexpr (Count == 2) {
            const __m128i a = load(p);
            const __m128i b = load(p + 16);
            out[0] = unzipEven8(a, b);
            out[1] = unzipOdd8(a, b);
        } else if constexpr (Count == 3) {
            static constexpr Interleave3 kShuffles = interleave3();
            const __m128i v[3] = {load(p), load(p + 16), load(p + 32)};
            for (uint32_t k = 0; k < 3; ++k) {
                out[k] = _mm_or_si128(_mm_or_si128(shuffleBytes(v[0], kShuffles.separate[k][0]),
                    shuffleBytes(v[1], kShuffles.separate[k][1])), shuffleBytes(v[2], kShuffles.separate[k][2]));
            }
        } else {
            const __m128i even0 = unzipEven8(load(p), load(p + 16));
            const __m128i odd0 = unzipOdd8(load(p), load(p + 16));
            const __m128i even1 = unzipEven8(load(p + 32), load(p + 48));
            const __m128i odd1 = unzipOdd8(load(p + 32), load(p + 48));
            out[0] = unzipEven8(even0, even1);
            out[1] = unzipEven8(odd0, odd1);
            out[2] = unzipOdd8(even0, even1);
            out[3] = unzipOdd8(odd0, odd1);
        }
    }

    template <uint32_t Count>
    static PR_FORCE_INLINE void storeInterleaved8(uint8_t* PR_NONNULL p, const V8 (&in)[Count]) {
        static_assert(Count >= 2 && Count <= 4, "two to four vectors interleave");
        if constexpr (Count == 2) {
            store(p, _mm_unpacklo_epi8(in[0], in[1]));
            store(p + 16, _mm_unpackhi_epi8(in[0], in[1]));
        } else if constexpr (Count == 3) {
            static constexpr Interleave3 kShuffles = interleave3();
            for (uint32_t m = 0; m < 3; ++m) {
                const __m128i bytes = _mm_or_si128(_mm_or_si128(shuffleBytes(in[0], kShuffles.interleaved[0][m]),
                    shuffleBytes(in[1], kShuffles.interleaved[1][m])),
                    shuffleBytes(in[2], kShuffles.interleaved[2][m]));
                store(p + 16 * m, bytes);
            }
        } else {
            const __m128i low01 = _mm_unpacklo_epi8(in[0], in[1]);
            const __m128i high01 = _mm_unpackhi_epi8(in[0], in[1]);
            const __m128i low23 = _mm_unpacklo_epi8(in[2], in[3]);
            const __m128i high23 = _mm_unpackhi_epi8(in[2], in[3]);
            store(p, _mm_unpacklo_epi16(low01, low23));
            store(p + 16, _mm_unpackhi_epi16(low01, low23));
            store(p + 32, _mm_unpacklo_epi16(high01, high23));
            store(p + 48, _mm_unpackhi_epi16(high01, high23));
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Integer arithmetic

    static PR_FORCE_INLINE V8 add8(V8 a, V8 b) { return _mm_add_epi8(a, b); }
    static PR_FORCE_INLINE V16 add16(V16 a, V16 b) { return _mm_add_epi16(a, b); }
    static PR_FORCE_INLINE V32 add32(V32 a, V32 b) { return _mm_add_epi32(a, b); }
    static PR_FORCE_INLINE V8 sub8(V8 a, V8 b) { return _mm_sub_epi8(a, b); }
    static PR_FORCE_INLINE V16 sub16(V16 a, V16 b) { return _mm_sub_epi16(a, b); }
    static PR_FORCE_INLINE V32 sub32(V32 a, V32 b) { return _mm_sub_epi32(a, b); }
    static PR_FORCE_INLINE V16 mul16(V16 a, V16 b) { return _mm_mullo_epi16(a, b); }
    static PR_FORCE_INLINE V32 mul32(V32 a, V32 b) { return _mm_mullo_epi32(a, b); }
    static PR_FORCE_INLINE V16 mulHighI16(V16 a, V16 b) { return _mm_mulhi_epi16(a, b); }
    static PR_FORCE_INLINE V16 mulHighU16(V16 a, V16 b) { return _mm_mulhi_epu16(a, b); }

    // The one product that overflows, of -32768 by itself, gives -32768, which no other pair gives; it saturates to
    // 32767, as the others' instructions do.
    static PR_FORCE_INLINE V16 mulRoundHighI16(V16 a, V16 b) {
        const __m128i product = _mm_mulhrs_epi16(a, b);
        return _mm_xor_si128(product, _mm_cmpeq_epi16(product, _mm_set1_epi16(INT16_MIN)));
    }

    static PR_FORCE_INLINE V8 addSatI8(V8 a, V8 b) { return _mm_adds_epi8(a, b); }
    static PR_FORCE_INLINE V8 addSatU8(V8 a, V8 b) { return _mm_adds_epu8(a, b); }
    static PR_FORCE_INLINE V16 addSatI16(V16 a, V16 b) { return _mm_adds_epi16(a, b); }
    static PR_FORCE_INLINE V16 addSatU16(V16 a, V16 b) { return _mm_adds_epu16(a, b); }
    static PR_FORCE_INLINE V8 subSatI8(V8 a, V8 b) { return _mm_subs_epi8(a, b); }
    static PR_FORCE_INLINE V8 subSatU8(V8 a, V8 b) { return _mm_subs_epu8(a, b); }
    static PR_FORCE_INLINE V16 subSatI16(V16 a, V16 b) { return _mm_subs_epi16(a, b); }
    static PR_FORCE_INLINE V16 subSatU16(V16 a, V16 b) { return _mm_subs_epu16(a, b); }
    static PR_FORCE_INLINE V8 minI8(V8 a, V8 b) { return _mm_min_epi8(a, b); }
    static PR_FORCE_INLINE V8 minU8(V8 a, V8 b) { return _mm_min_epu8(a, b); }
    static PR_FORCE_INLINE V16 minI16(V16 a, V16 b) { return _mm_min_epi16(a, b); }
    static PR_FORCE_INLINE V16 minU16(V16 a, V16 b) { return _mm_min_epu16(a, b); }
    static PR_FORCE_INLINE V32 minI32(V32 a, V32 b) { return _mm_min_epi32(a, b); }
    static PR_FORCE_INLINE V32 minU32(V32 a, V32 b) { return _mm_min_epu32(a, b); }
    static PR_FORCE_INLINE V8 maxI8(V8 a, V8 b) { return _mm_max_epi8(a, b); }
    static PR_FORCE_INLINE V8 maxU8(V8 a, V8 b) { return _mm_max_epu8(a, b); }
    static PR_FORCE_INLINE V16 maxI16(V16 a, V16 b) { return _mm_max_epi16(a, b); }
    static PR_FORCE_INLINE V16 maxU16(V16 a, V16 b) { return _mm_max_epu16(a, b); }
    static PR_FORCE_INLINE V32 maxI32(V32 a, V32 b) { return _mm_max_epi32(a, b); }
    static PR_FORCE_INLINE V32 maxU32(V32 a, V32 b) { return _mm_max_epu32(a, b); }
    static PR_FORCE_INLINE V8 absI8(V8 a) { return _mm_abs_epi8(a); }
    static PR_FORCE_INLINE V16 absI16(V16 a) { return _mm_abs_epi16(a); }
    static PR_FORCE_INLINE V32 absI32(V32 a) { return _mm_abs_epi32(a); }
    static PR_FORCE_INLINE V8 absDiffU8(V8 a, V8 b) { return _mm_or_si128(_mm_subs_epu8(a, b), _mm_subs_epu8(b, a)); }
    static PR_FORCE_INLINE V16 absDiffU16(V16 a, V16 b) {
        return _mm_or_si128(_mm_subs_epu16(a, b), _mm_subs_epu16(b, a));
    }
    static PR_FORCE_INLINE V8 averageU8(V8 a, V8 b) { return _mm_avg_epu8(a, b); }
    static PR_FORCE_INLINE V16 averageU16(V16 a, V16 b) { return _mm_avg_epu16(a, b); }

    // The rounded average less the half that it rounded up, which an odd sum has.
    static PR_FORCE_INLINE V8 halvingAddU8(V8 a, V8 b) {
        return _mm_sub_epi8(_mm_avg_epu8(a, b), _mm_and_si128(_mm_xor_si128(a, b), _mm_set1_epi8(1)));
    }

    static PR_FORCE_INLINE V16 halvingAddU16(V16 a, V16 b) {
        return _mm_sub_epi16(_mm_avg_epu16(a, b), _mm_and_si128(_mm_xor_si128(a, b), _mm_set1_epi16(1)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Bits and shifts

    static PR_FORCE_INLINE V8 and8(V8 a, V8 b) { return _mm_and_si128(a, b); }
    static PR_FORCE_INLINE V8 or8(V8 a, V8 b) { return _mm_or_si128(a, b); }
    static PR_FORCE_INLINE V8 xor8(V8 a, V8 b) { return _mm_xor_si128(a, b); }
    static PR_FORCE_INLINE V8 andNot8(V8 a, V8 b) { return _mm_andnot_si128(b, a); }

    // x86 shifts 16-bit lanes at the least, so a byte's shift clears the bits that it takes from its neighbor; an
    // arithmetic byte shift doubles each byte into a lane, whose shift by 8 more extends its sign.
    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftLeft8(V8 a) {
        return _mm_and_si128(_mm_slli_epi16(a, N), _mm_set1_epi8(int8_t(uint8_t(0xFF << N))));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftLeft16(V16 a) {
        return _mm_slli_epi16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftLeft32(V32 a) {
        return _mm_slli_epi32(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightI8(V8 a) {
        const __m128i low = _mm_srai_epi16(_mm_unpacklo_epi8(a, a), 8 + N);
        const __m128i high = _mm_srai_epi16(_mm_unpackhi_epi8(a, a), 8 + N);
        return _mm_packs_epi16(low, high);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightU8(V8 a) {
        return _mm_and_si128(_mm_srli_epi16(a, N), _mm_set1_epi8(int8_t(0xFF >> N)));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightI16(V16 a) {
        return _mm_srai_epi16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightU16(V16 a) {
        return _mm_srli_epi16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightI32(V32 a) {
        return _mm_srai_epi32(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightU32(V32 a) {
        return _mm_srli_epi32(a, N);
    }

    static PR_FORCE_INLINE __m128i countOf(uint32_t count) { return _mm_cvtsi32_si128(int32_t(count)); }
    static PR_FORCE_INLINE V16 shiftLeftBy16(V16 a, uint32_t count) { return _mm_sll_epi16(a, countOf(count)); }
    static PR_FORCE_INLINE V32 shiftLeftBy32(V32 a, uint32_t count) { return _mm_sll_epi32(a, countOf(count)); }

    static PR_FORCE_INLINE V8 shiftRightByU8(V8 a, uint32_t count) {
        return _mm_and_si128(_mm_srl_epi16(a, countOf(count)), _mm_set1_epi8(int8_t(0xFF >> count)));
    }

    static PR_FORCE_INLINE V16 shiftRightByI16(V16 a, uint32_t count) { return _mm_sra_epi16(a, countOf(count)); }
    static PR_FORCE_INLINE V16 shiftRightByU16(V16 a, uint32_t count) { return _mm_srl_epi16(a, countOf(count)); }
    static PR_FORCE_INLINE V32 shiftRightByI32(V32 a, uint32_t count) { return _mm_sra_epi32(a, countOf(count)); }
    static PR_FORCE_INLINE V32 shiftRightByU32(V32 a, uint32_t count) { return _mm_srl_epi32(a, countOf(count)); }

    // floor(a / 2^N) and the bit below it, which rounds a half up without the overflow of adding it first. A signed
    // 16-bit lane's rounding multiply by 2^(15 - N) keeps its product in 32 bits, and is (a + 2^(N - 1)) >> N. An
    // unsigned lane shifts by N - 1 and averages with zero, which adds the bit below and halves. A 32-bit lane shifted
    // by N - 1 has room for the one that rounds it, but at N of 1, where floor(a / 2^N) and the bit below it add
    // instead.
    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundI16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return _mm_mulhrs_epi16(a, _mm_set1_epi16(int16_t(1 << (15 - N))));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundU16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return _mm_avg_epu16(_mm_srli_epi16(a, N - 1), _mm_setzero_si128());
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightRoundI32(V32 a) {
        if constexpr (N == 0)
            return a;
        else if constexpr (N == 1)
            return _mm_add_epi32(_mm_srai_epi32(a, 1), _mm_and_si128(a, _mm_set1_epi32(1)));
        else
            return _mm_srai_epi32(_mm_add_epi32(_mm_srai_epi32(a, N - 1), _mm_set1_epi32(1)), 1);
    }

    static PR_FORCE_INLINE V16 shiftRightRoundByI16(V16 a, uint32_t count) {
        if (count == 0)
            return a;
        return _mm_mulhrs_epi16(a, _mm_set1_epi16(int16_t(1 << (15 - count))));
    }

    static PR_FORCE_INLINE V32 shiftRightRoundByI32(V32 a, uint32_t count) {
        if (count == 0)
            return a;
        const __m128i half = _mm_and_si128(_mm_sra_epi32(a, countOf(count - 1)), _mm_set1_epi32(1));
        return _mm_add_epi32(_mm_sra_epi32(a, countOf(count)), half);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Widening and narrowing

    // A high half moves down before it widens.
    static PR_FORCE_INLINE V16 widenLowU8(V8 a) { return _mm_cvtepu8_epi16(a); }
    static PR_FORCE_INLINE V16 widenHighU8(V8 a) { return _mm_cvtepu8_epi16(_mm_srli_si128(a, 8)); }
    static PR_FORCE_INLINE V16 widenLowI8(V8 a) { return _mm_cvtepi8_epi16(a); }
    static PR_FORCE_INLINE V16 widenHighI8(V8 a) { return _mm_cvtepi8_epi16(_mm_srli_si128(a, 8)); }
    static PR_FORCE_INLINE V32 widenLowU16(V16 a) { return _mm_cvtepu16_epi32(a); }
    static PR_FORCE_INLINE V32 widenHighU16(V16 a) { return _mm_cvtepu16_epi32(_mm_srli_si128(a, 8)); }
    static PR_FORCE_INLINE V32 widenLowI16(V16 a) { return _mm_cvtepi16_epi32(a); }
    static PR_FORCE_INLINE V32 widenHighI16(V16 a) { return _mm_cvtepi16_epi32(_mm_srli_si128(a, 8)); }
    static PR_FORCE_INLINE V8 narrowSatI16ToU8(V16 low, V16 high) { return _mm_packus_epi16(low, high); }
    static PR_FORCE_INLINE V8 narrowSatI16ToI8(V16 low, V16 high) { return _mm_packs_epi16(low, high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToI16(V32 low, V32 high) { return _mm_packs_epi32(low, high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToU16(V32 low, V32 high) { return _mm_packus_epi32(low, high); }
    static PR_FORCE_INLINE V8 narrowTrunc16(V16 low, V16 high) { return unzipEven8(low, high); }
    static PR_FORCE_INLINE V16 narrowTrunc32(V32 low, V32 high) { return unzipEven16(low, high); }

    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundI32ToI16(V32 low, V32 high) {
        return _mm_packs_epi32(shiftRightRoundI32<N>(low), shiftRightRoundI32<N>(high));
    }

    // The half that rounds adds without overflow, by the operation's terms, before one shift.
    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundInRangeI32ToI16(V32 low, V32 high) {
        const __m128i half = _mm_set1_epi32(1 << (N - 1));
        return _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(low, half), N), _mm_srai_epi32(_mm_add_epi32(high, half), N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 narrowRoundI16ToU8(V16 low, V16 high) {
        return _mm_packus_epi16(shiftRightRoundI16<N>(low), shiftRightRoundI16<N>(high));
    }

    // Unsigned bytes multiply by signed ones of 1 and add in pairs, which 16 bits hold without saturating.
    static PR_FORCE_INLINE V16 pairSumsU8(V8 a) { return _mm_maddubs_epi16(a, _mm_set1_epi8(1)); }
    static PR_FORCE_INLINE V32 pairSumsI16(V16 a) { return _mm_madd_epi16(a, _mm_set1_epi16(1)); }
    static PR_FORCE_INLINE V32 dotI16(V16 a, V16 b) { return _mm_madd_epi16(a, b); }

    // The lanes of a and b interleave, and each pair multiplies by c and d and adds.
    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, V16 c, V16 b, V16 d) {
        return _mm_madd_epi16(_mm_unpacklo_epi16(a, b), _mm_unpacklo_epi16(c, d));
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, V16 c, V16 b, V16 d) {
        return _mm_madd_epi16(_mm_unpackhi_epi16(a, b), _mm_unpackhi_epi16(c, d));
    }

    static PR_FORCE_INLINE __m128i coefficients(int16_t c, int16_t d) {
        return _mm_set1_epi32(int32_t((uint32_t(uint16_t(d)) << 16) | uint16_t(c)));
    }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, int16_t c, V16 b, int16_t d) {
        return _mm_madd_epi16(_mm_unpacklo_epi16(a, b), coefficients(c, d));
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, int16_t c, V16 b, int16_t d) {
        return _mm_madd_epi16(_mm_unpackhi_epi16(a, b), coefficients(c, d));
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateLowI16(V32 acc, V16 a, V16 b) {
        return _mm_add_epi32(acc, _mm_mullo_epi32(_mm_cvtepi16_epi32(a), _mm_cvtepi16_epi32(b)));
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateHighI16(V32 acc, V16 a, V16 b) {
        return _mm_add_epi32(acc, _mm_mullo_epi32(widenHighI16(a), widenHighI16(b)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Comparisons, masks and sums

    static PR_FORCE_INLINE V8 equal8(V8 a, V8 b) { return _mm_cmpeq_epi8(a, b); }
    static PR_FORCE_INLINE V16 equal16(V16 a, V16 b) { return _mm_cmpeq_epi16(a, b); }
    static PR_FORCE_INLINE V32 equal32(V32 a, V32 b) { return _mm_cmpeq_epi32(a, b); }
    static PR_FORCE_INLINE V8 lessThanI8(V8 a, V8 b) { return _mm_cmplt_epi8(a, b); }
    static PR_FORCE_INLINE V8 lessThanU8(V8 a, V8 b) { return _mm_cmplt_epi8(flip8(a), flip8(b)); }
    static PR_FORCE_INLINE V16 lessThanI16(V16 a, V16 b) { return _mm_cmplt_epi16(a, b); }
    static PR_FORCE_INLINE V16 lessThanU16(V16 a, V16 b) { return _mm_cmplt_epi16(flip16(a), flip16(b)); }
    static PR_FORCE_INLINE V32 lessThanI32(V32 a, V32 b) { return _mm_cmplt_epi32(a, b); }
    static PR_FORCE_INLINE V32 lessThanU32(V32 a, V32 b) { return _mm_cmplt_epi32(flip32(a), flip32(b)); }
    static PR_FORCE_INLINE V32 equalF32(VF32 a, VF32 b) { return _mm_castps_si128(_mm_cmpeq_ps(a, b)); }
    static PR_FORCE_INLINE V32 lessThanF32(VF32 a, VF32 b) { return _mm_castps_si128(_mm_cmplt_ps(a, b)); }

    // A blend by each byte's top bit, which a mask's bytes share with the rest of their bits.
    static PR_FORCE_INLINE V8 select8(V8 mask, V8 a, V8 b) { return _mm_blendv_epi8(b, a, mask); }
    static PR_FORCE_INLINE bool any8(V8 a) { return _mm_testz_si128(a, a) == 0; }
    static PR_FORCE_INLINE bool all8(V8 a) { return _mm_movemask_epi8(_mm_cmpeq_epi8(a, _mm_setzero_si128())) == 0; }
    static PR_FORCE_INLINE uint32_t bitMask8(V8 a) { return uint32_t(_mm_movemask_epi8(a)); }

    // The sums of absolute differences from zero, one for each half.
    static PR_FORCE_INLINE uint32_t sumU8(V8 a) {
        const __m128i sums = _mm_sad_epu8(a, _mm_setzero_si128());
        return uint32_t(_mm_cvtsi128_si32(sums) + _mm_extract_epi32(sums, 2));
    }

    static PR_FORCE_INLINE int32_t sumI16(V16 a) { return sum32(_mm_madd_epi16(a, _mm_set1_epi16(1))); }

    static PR_FORCE_INLINE int32_t sum32(V32 a) {
        __m128i sums = _mm_add_epi32(a, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 0, 3, 2)));
        sums = _mm_add_epi32(sums, _mm_shuffle_epi32(sums, _MM_SHUFFLE(2, 3, 0, 1)));
        return _mm_cvtsi128_si32(sums);
    }

    // The halves add, and then the two sums.
    static PR_FORCE_INLINE float sumF32(VF32 a) {
        const __m128 halves = _mm_add_ps(a, _mm_movehl_ps(a, a));
        return _mm_cvtss_f32(_mm_add_ss(halves, _mm_shuffle_ps(halves, halves, 1)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Floats

    static PR_FORCE_INLINE VF32 addF32(VF32 a, VF32 b) { return _mm_add_ps(a, b); }
    static PR_FORCE_INLINE VF32 subF32(VF32 a, VF32 b) { return _mm_sub_ps(a, b); }
    static PR_FORCE_INLINE VF32 mulF32(VF32 a, VF32 b) { return _mm_mul_ps(a, b); }
    static PR_FORCE_INLINE VF32 divF32(VF32 a, VF32 b) { return _mm_div_ps(a, b); }
    static PR_FORCE_INLINE VF32 minF32(VF32 a, VF32 b) { return _mm_min_ps(a, b); }
    static PR_FORCE_INLINE VF32 maxF32(VF32 a, VF32 b) { return _mm_max_ps(a, b); }
    static PR_FORCE_INLINE VF32 sqrtF32(VF32 a) { return _mm_sqrt_ps(a); }
    static PR_FORCE_INLINE VF32 floorF32(VF32 a) { return _mm_floor_ps(a); }
    static PR_FORCE_INLINE VF32 convertI32ToF32(V32 a) { return _mm_cvtepi32_ps(a); }
    static PR_FORCE_INLINE V32 truncateF32ToI32(VF32 a) { return _mm_cvttps_epi32(a); }
    static PR_FORCE_INLINE V32 roundF32ToI32(VF32 a) { return _mm_cvtps_epi32(a); }
};

} // namespace pr

PR_ASSUME_NONNULL_END

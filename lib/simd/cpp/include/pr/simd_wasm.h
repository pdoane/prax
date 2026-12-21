// The 128-bit SIMD instruction set of pr/simd.h on WebAssembly. Its primitives are those of SimdScalar, in the same
// order.

#pragma once

#include "pr/base.h"
#include "pr/mem.h"

#include <wasm_simd128.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// WebAssembly's SIMD instruction set: its native vectors and the primitive operations of pr/simd.h on them.
struct SimdWasm {
    // The blocks of 128 bits of a vector, and the instruction set of a vector of one of them: this one.
    static constexpr uint32_t kBlocks = 1;
    using Narrow = SimdWasm;

    // The native vectors of 128 bits: sixteen lanes of 8 bits, eight of 16, four of 32, and four floats, which share
    // one type. An integer vector's lanes are signed or unsigned as each operation reads them.
    using V8 = v128_t;
    using V16 = v128_t;
    using V32 = v128_t;
    using VF32 = v128_t;

    // -----------------------------------------------------------------------------------------------------------------
    // Construction and memory

    static PR_FORCE_INLINE V8 splat8(uint8_t value) { return wasm_u8x16_splat(value); }
    static PR_FORCE_INLINE V16 splat16(int16_t value) { return wasm_i16x8_splat(value); }
    static PR_FORCE_INLINE V32 splat32(int32_t value) { return wasm_i32x4_splat(value); }
    static PR_FORCE_INLINE VF32 splatF32(float value) { return wasm_f32x4_splat(value); }
    static PR_FORCE_INLINE V8 load(const void* PR_NONNULL p) { return wasm_v128_load(p); }
    static PR_FORCE_INLINE void store(void* PR_NONNULL p, V8 v) { wasm_v128_store(p, v); }
    static PR_FORCE_INLINE V8 loadLow(const void* PR_NONNULL p) { return wasm_v128_load64_zero(p); }
    static PR_FORCE_INLINE void storeLow(void* PR_NONNULL p, V8 v) { wasm_v128_store64_lane(p, v, 0); }
    static PR_FORCE_INLINE V8 loadQuarter(const void* PR_NONNULL p) { return wasm_v128_load32_zero(p); }
    static PR_FORCE_INLINE void storeQuarter(void* PR_NONNULL p, V8 v) { wasm_v128_store32_lane(p, v, 0); }

    template <int32_t N>
    static PR_FORCE_INLINE uint8_t extract8(V8 v) {
        return wasm_u8x16_extract_lane(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE int16_t extract16(V16 v) {
        return wasm_i16x8_extract_lane(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE int32_t extract32(V32 v) {
        return wasm_i32x4_extract_lane(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE float extractF32(VF32 v) {
        return wasm_f32x4_extract_lane(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 splatLane8(V8 v) {
        return wasm_i8x16_shuffle(v, v, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 splatLane16(V16 v) {
        return wasm_i16x8_shuffle(v, v, N, N, N, N, N, N, N, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 splatLane32(V32 v) {
        return wasm_i32x4_shuffle(v, v, N, N, N, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE VF32 splatLaneF32(VF32 v) {
        return wasm_i32x4_shuffle(v, v, N, N, N, N);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lane moves

    template <int32_t N>
    static PR_FORCE_INLINE V8 alignBytes(V8 a, V8 b) {
        if constexpr (N == 16) {
            return b;
        } else {
            return wasm_i8x16_shuffle(a, b, N, N + 1, N + 2, N + 3, N + 4, N + 5, N + 6, N + 7, N + 8, N + 9, N + 10,
                N + 11, N + 12, N + 13, N + 14, N + 15);
        }
    }

    static PR_FORCE_INLINE V8 zipLow8(V8 a, V8 b) {
        return wasm_i8x16_shuffle(a, b, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
    }

    static PR_FORCE_INLINE V8 zipHigh8(V8 a, V8 b) {
        return wasm_i8x16_shuffle(a, b, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
    }

    static PR_FORCE_INLINE V8 zipLow16(V8 a, V8 b) { return wasm_i16x8_shuffle(a, b, 0, 8, 1, 9, 2, 10, 3, 11); }
    static PR_FORCE_INLINE V8 zipHigh16(V8 a, V8 b) { return wasm_i16x8_shuffle(a, b, 4, 12, 5, 13, 6, 14, 7, 15); }
    static PR_FORCE_INLINE V8 zipLow32(V8 a, V8 b) { return wasm_i32x4_shuffle(a, b, 0, 4, 1, 5); }
    static PR_FORCE_INLINE V8 zipHigh32(V8 a, V8 b) { return wasm_i32x4_shuffle(a, b, 2, 6, 3, 7); }
    static PR_FORCE_INLINE V8 zipLow64(V8 a, V8 b) { return wasm_i64x2_shuffle(a, b, 0, 2); }
    static PR_FORCE_INLINE V8 zipHigh64(V8 a, V8 b) { return wasm_i64x2_shuffle(a, b, 1, 3); }

    static PR_FORCE_INLINE V8 unzipEven8(V8 a, V8 b) {
        return wasm_i8x16_shuffle(a, b, 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
    }

    static PR_FORCE_INLINE V8 unzipOdd8(V8 a, V8 b) {
        return wasm_i8x16_shuffle(a, b, 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31);
    }

    static PR_FORCE_INLINE V8 unzipEven16(V8 a, V8 b) { return wasm_i16x8_shuffle(a, b, 0, 2, 4, 6, 8, 10, 12, 14); }
    static PR_FORCE_INLINE V8 unzipOdd16(V8 a, V8 b) { return wasm_i16x8_shuffle(a, b, 1, 3, 5, 7, 9, 11, 13, 15); }
    static PR_FORCE_INLINE V8 unzipEven32(V8 a, V8 b) { return wasm_i32x4_shuffle(a, b, 0, 2, 4, 6); }
    static PR_FORCE_INLINE V8 unzipOdd32(V8 a, V8 b) { return wasm_i32x4_shuffle(a, b, 1, 3, 5, 7); }

    // A swizzle gives zero for an index past the table.
    static PR_FORCE_INLINE V8 lookup8(V8 table, V8 indices) { return wasm_i8x16_swizzle(table, indices); }

    template <int32_t Lane>
    static PR_FORCE_INLINE V16 gatherFrom(const int16_t* PR_NONNULL table, V16 indices, V16 out) {
        if constexpr (Lane == 8) {
            return out;
        } else {
            out = wasm_i16x8_replace_lane(out, Lane, table[wasm_u16x8_extract_lane(indices, Lane)]);
            return gatherFrom<Lane + 1>(table, indices, out);
        }
    }

    static PR_FORCE_INLINE V16 gather16(const int16_t* PR_NONNULL table, V16 indices) {
        return gatherFrom<0>(table, indices, wasm_i16x8_splat(0));
    }

    static PR_FORCE_INLINE V32 gather32(const int32_t* PR_NONNULL table, V32 indices) {
        return wasm_i32x4_make(table[wasm_i32x4_extract_lane(indices, 0)], table[wasm_i32x4_extract_lane(indices, 1)],
            table[wasm_i32x4_extract_lane(indices, 2)], table[wasm_i32x4_extract_lane(indices, 3)]);
    }

    // Lanes interleave in pairs, then pairs of lanes, then halves.
    static PR_FORCE_INLINE void transpose16(V16 (&rows)[8]) {
        const v128_t a = zipLow16(rows[0], rows[1]);
        const v128_t b = zipHigh16(rows[0], rows[1]);
        const v128_t c = zipLow16(rows[2], rows[3]);
        const v128_t d = zipHigh16(rows[2], rows[3]);
        const v128_t e = zipLow16(rows[4], rows[5]);
        const v128_t f = zipHigh16(rows[4], rows[5]);
        const v128_t g = zipLow16(rows[6], rows[7]);
        const v128_t h = zipHigh16(rows[6], rows[7]);
        const v128_t ac0 = zipLow32(a, c);
        const v128_t ac1 = zipHigh32(a, c);
        const v128_t bd0 = zipLow32(b, d);
        const v128_t bd1 = zipHigh32(b, d);
        const v128_t eg0 = zipLow32(e, g);
        const v128_t eg1 = zipHigh32(e, g);
        const v128_t fh0 = zipLow32(f, h);
        const v128_t fh1 = zipHigh32(f, h);
        rows[0] = zipLow64(ac0, eg0);
        rows[1] = zipHigh64(ac0, eg0);
        rows[2] = zipLow64(ac1, eg1);
        rows[3] = zipHigh64(ac1, eg1);
        rows[4] = zipLow64(bd0, fh0);
        rows[5] = zipHigh64(bd0, fh0);
        rows[6] = zipLow64(bd1, fh1);
        rows[7] = zipHigh64(bd1, fh1);
    }

    // Pairs of lanes interleave, and then pairs of pairs.
    static PR_FORCE_INLINE void transpose32(V32 (&rows)[4]) {
        const v128_t ab0 = zipLow32(rows[0], rows[1]);
        const v128_t cd0 = zipLow32(rows[2], rows[3]);
        const v128_t ab1 = zipHigh32(rows[0], rows[1]);
        const v128_t cd1 = zipHigh32(rows[2], rows[3]);
        rows[0] = zipLow64(ab0, cd0);
        rows[1] = zipHigh64(ab0, cd0);
        rows[2] = zipLow64(ab1, cd1);
        rows[3] = zipHigh64(ab1, cd1);
    }

    // Three rounds of interleaves, of bytes, of 16-bit pairs and of 32-bit quads, transpose the low halves into the low
    // halves of eight vectors and the high halves into the high halves of eight others, which the 64-bit halves of each
    // pair then trade.
    static PR_FORCE_INLINE void transposeHalves8(V8 (&rows)[8]) {
        v128_t bytes[8];
        for (uint32_t i = 0; i < 4; ++i) {
            bytes[i] = zipLow8(rows[2 * i], rows[2 * i + 1]);
            bytes[i + 4] = zipHigh8(rows[2 * i], rows[2 * i + 1]);
        }
        v128_t pairs[8];
        for (uint32_t h = 0; h < 8; h += 4) {
            for (uint32_t i = 0; i < 2; ++i) {
                pairs[h + i] = zipLow16(bytes[h + 2 * i], bytes[h + 2 * i + 1]);
                pairs[h + i + 2] = zipHigh16(bytes[h + 2 * i], bytes[h + 2 * i + 1]);
            }
        }
        v128_t quads[8];
        for (uint32_t h = 0; h < 8; h += 4) {
            for (uint32_t i = 0; i < 2; ++i) {
                quads[h + 2 * i] = zipLow32(pairs[h + 2 * i], pairs[h + 2 * i + 1]);
                quads[h + 2 * i + 1] = zipHigh32(pairs[h + 2 * i], pairs[h + 2 * i + 1]);
            }
        }
        for (uint32_t k = 0; k < 4; ++k) {
            rows[2 * k] = zipLow64(quads[k], quads[k + 4]);
            rows[2 * k + 1] = zipHigh64(quads[k], quads[k + 4]);
        }
    }

    // Two and four vectors unzip and zip their bytes in rounds; three, whose bytes no round of pairs separates, move
    // one byte at a time, through memory.
    template <uint32_t Count>
    static PR_FORCE_INLINE void loadInterleaved8(const uint8_t* PR_NONNULL p, V8 (&out)[Count]) {
        static_assert(Count >= 2 && Count <= 4, "two to four vectors interleave");
        if constexpr (Count == 2) {
            const v128_t a = load(p);
            const v128_t b = load(p + 16);
            out[0] = unzipEven8(a, b);
            out[1] = unzipOdd8(a, b);
        } else if constexpr (Count == 3) {
            uint8_t lanes[3][16];
            for (uint32_t k = 0; k < 3; ++k) {
                for (uint32_t i = 0; i < 16; ++i)
                    lanes[k][i] = p[3 * i + k];
                out[k] = load(lanes[k]);
            }
        } else {
            const v128_t even0 = unzipEven8(load(p), load(p + 16));
            const v128_t odd0 = unzipOdd8(load(p), load(p + 16));
            const v128_t even1 = unzipEven8(load(p + 32), load(p + 48));
            const v128_t odd1 = unzipOdd8(load(p + 32), load(p + 48));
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
            store(p, zipLow8(in[0], in[1]));
            store(p + 16, zipHigh8(in[0], in[1]));
        } else if constexpr (Count == 3) {
            uint8_t lanes[3][16];
            for (uint32_t k = 0; k < 3; ++k) {
                store(lanes[k], in[k]);
                for (uint32_t i = 0; i < 16; ++i)
                    p[3 * i + k] = lanes[k][i];
            }
        } else {
            const v128_t low01 = zipLow8(in[0], in[1]);
            const v128_t high01 = zipHigh8(in[0], in[1]);
            const v128_t low23 = zipLow8(in[2], in[3]);
            const v128_t high23 = zipHigh8(in[2], in[3]);
            store(p, zipLow16(low01, low23));
            store(p + 16, zipHigh16(low01, low23));
            store(p + 32, zipLow16(high01, high23));
            store(p + 48, zipHigh16(high01, high23));
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Integer arithmetic

    static PR_FORCE_INLINE V8 add8(V8 a, V8 b) { return wasm_i8x16_add(a, b); }
    static PR_FORCE_INLINE V16 add16(V16 a, V16 b) { return wasm_i16x8_add(a, b); }
    static PR_FORCE_INLINE V32 add32(V32 a, V32 b) { return wasm_i32x4_add(a, b); }
    static PR_FORCE_INLINE V8 sub8(V8 a, V8 b) { return wasm_i8x16_sub(a, b); }
    static PR_FORCE_INLINE V16 sub16(V16 a, V16 b) { return wasm_i16x8_sub(a, b); }
    static PR_FORCE_INLINE V32 sub32(V32 a, V32 b) { return wasm_i32x4_sub(a, b); }
    static PR_FORCE_INLINE V16 mul16(V16 a, V16 b) { return wasm_i16x8_mul(a, b); }
    static PR_FORCE_INLINE V32 mul32(V32 a, V32 b) { return wasm_i32x4_mul(a, b); }

    // The high halves of the 32-bit products, which their odd 16-bit lanes hold.
    static PR_FORCE_INLINE V16 mulHighI16(V16 a, V16 b) {
        return unzipOdd16(wasm_i32x4_extmul_low_i16x8(a, b), wasm_i32x4_extmul_high_i16x8(a, b));
    }

    static PR_FORCE_INLINE V16 mulHighU16(V16 a, V16 b) {
        return unzipOdd16(wasm_u32x4_extmul_low_u16x8(a, b), wasm_u32x4_extmul_high_u16x8(a, b));
    }

    static PR_FORCE_INLINE V16 mulRoundHighI16(V16 a, V16 b) { return wasm_i16x8_q15mulr_sat(a, b); }
    static PR_FORCE_INLINE V8 addSatI8(V8 a, V8 b) { return wasm_i8x16_add_sat(a, b); }
    static PR_FORCE_INLINE V8 addSatU8(V8 a, V8 b) { return wasm_u8x16_add_sat(a, b); }
    static PR_FORCE_INLINE V16 addSatI16(V16 a, V16 b) { return wasm_i16x8_add_sat(a, b); }
    static PR_FORCE_INLINE V16 addSatU16(V16 a, V16 b) { return wasm_u16x8_add_sat(a, b); }
    static PR_FORCE_INLINE V8 subSatI8(V8 a, V8 b) { return wasm_i8x16_sub_sat(a, b); }
    static PR_FORCE_INLINE V8 subSatU8(V8 a, V8 b) { return wasm_u8x16_sub_sat(a, b); }
    static PR_FORCE_INLINE V16 subSatI16(V16 a, V16 b) { return wasm_i16x8_sub_sat(a, b); }
    static PR_FORCE_INLINE V16 subSatU16(V16 a, V16 b) { return wasm_u16x8_sub_sat(a, b); }
    static PR_FORCE_INLINE V8 minI8(V8 a, V8 b) { return wasm_i8x16_min(a, b); }
    static PR_FORCE_INLINE V8 minU8(V8 a, V8 b) { return wasm_u8x16_min(a, b); }
    static PR_FORCE_INLINE V16 minI16(V16 a, V16 b) { return wasm_i16x8_min(a, b); }
    static PR_FORCE_INLINE V16 minU16(V16 a, V16 b) { return wasm_u16x8_min(a, b); }
    static PR_FORCE_INLINE V32 minI32(V32 a, V32 b) { return wasm_i32x4_min(a, b); }
    static PR_FORCE_INLINE V32 minU32(V32 a, V32 b) { return wasm_u32x4_min(a, b); }
    static PR_FORCE_INLINE V8 maxI8(V8 a, V8 b) { return wasm_i8x16_max(a, b); }
    static PR_FORCE_INLINE V8 maxU8(V8 a, V8 b) { return wasm_u8x16_max(a, b); }
    static PR_FORCE_INLINE V16 maxI16(V16 a, V16 b) { return wasm_i16x8_max(a, b); }
    static PR_FORCE_INLINE V16 maxU16(V16 a, V16 b) { return wasm_u16x8_max(a, b); }
    static PR_FORCE_INLINE V32 maxI32(V32 a, V32 b) { return wasm_i32x4_max(a, b); }
    static PR_FORCE_INLINE V32 maxU32(V32 a, V32 b) { return wasm_u32x4_max(a, b); }
    static PR_FORCE_INLINE V8 absI8(V8 a) { return wasm_i8x16_abs(a); }
    static PR_FORCE_INLINE V16 absI16(V16 a) { return wasm_i16x8_abs(a); }
    static PR_FORCE_INLINE V32 absI32(V32 a) { return wasm_i32x4_abs(a); }
    static PR_FORCE_INLINE V8 absDiffU8(V8 a, V8 b) {
        return wasm_i8x16_sub(wasm_u8x16_max(a, b), wasm_u8x16_min(a, b));
    }
    static PR_FORCE_INLINE V16 absDiffU16(V16 a, V16 b) {
        return wasm_i16x8_sub(wasm_u16x8_max(a, b), wasm_u16x8_min(a, b));
    }
    static PR_FORCE_INLINE V8 averageU8(V8 a, V8 b) { return wasm_u8x16_avgr(a, b); }
    static PR_FORCE_INLINE V16 averageU16(V16 a, V16 b) { return wasm_u16x8_avgr(a, b); }

    // The rounded average less the half that it rounded up, which an odd sum has.
    static PR_FORCE_INLINE V8 halvingAddU8(V8 a, V8 b) {
        return wasm_i8x16_sub(wasm_u8x16_avgr(a, b), wasm_v128_and(wasm_v128_xor(a, b), wasm_u8x16_splat(1)));
    }

    static PR_FORCE_INLINE V16 halvingAddU16(V16 a, V16 b) {
        return wasm_i16x8_sub(wasm_u16x8_avgr(a, b), wasm_v128_and(wasm_v128_xor(a, b), wasm_i16x8_splat(1)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Bits and shifts

    static PR_FORCE_INLINE V8 and8(V8 a, V8 b) { return wasm_v128_and(a, b); }
    static PR_FORCE_INLINE V8 or8(V8 a, V8 b) { return wasm_v128_or(a, b); }
    static PR_FORCE_INLINE V8 xor8(V8 a, V8 b) { return wasm_v128_xor(a, b); }
    static PR_FORCE_INLINE V8 andNot8(V8 a, V8 b) { return wasm_v128_andnot(a, b); }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftLeft8(V8 a) {
        return wasm_i8x16_shl(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftLeft16(V16 a) {
        return wasm_i16x8_shl(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftLeft32(V32 a) {
        return wasm_i32x4_shl(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightI8(V8 a) {
        return wasm_i8x16_shr(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightU8(V8 a) {
        return wasm_u8x16_shr(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightI16(V16 a) {
        return wasm_i16x8_shr(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightU16(V16 a) {
        return wasm_u16x8_shr(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightI32(V32 a) {
        return wasm_i32x4_shr(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightU32(V32 a) {
        return wasm_u32x4_shr(a, N);
    }

    // WebAssembly shifts by a count modulo the lane's bits, so a count of the lane's bits or more shifts every bit out,
    // or fills the lane with its sign, as the other instruction sets do.
    static PR_FORCE_INLINE V16 shiftLeftBy16(V16 a,
            uint32_t count) { return count < 16 ? wasm_i16x8_shl(a, count) : wasm_i16x8_splat(0); }
    static PR_FORCE_INLINE V32 shiftLeftBy32(V32 a,
            uint32_t count) { return count < 32 ? wasm_i32x4_shl(a, count) : wasm_i32x4_splat(0); }
    static PR_FORCE_INLINE V8 shiftRightByU8(V8 a, uint32_t count) {
        return count < 8 ? wasm_u8x16_shr(a, count) : wasm_u8x16_splat(0);
    }
    static PR_FORCE_INLINE V16 shiftRightByI16(V16 a, uint32_t count) {
        return wasm_i16x8_shr(a, count < 16 ? count : 15);
    }
    static PR_FORCE_INLINE V16 shiftRightByU16(V16 a,
            uint32_t count) { return count < 16 ? wasm_u16x8_shr(a, count) : wasm_i16x8_splat(0); }
    static PR_FORCE_INLINE V32 shiftRightByI32(V32 a, uint32_t count) {
        return wasm_i32x4_shr(a, count < 32 ? count : 31);
    }
    static PR_FORCE_INLINE V32 shiftRightByU32(V32 a,
            uint32_t count) { return count < 32 ? wasm_u32x4_shr(a, count) : wasm_i32x4_splat(0); }

    // floor(a / 2^N) and the bit below it, which rounds a half up without the overflow of adding it first.
    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundI16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return wasm_i16x8_add(wasm_i16x8_shr(a, N), wasm_v128_and(wasm_i16x8_shr(a, N - 1), wasm_i16x8_splat(1)));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundU16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return wasm_i16x8_add(wasm_u16x8_shr(a, N), wasm_v128_and(wasm_u16x8_shr(a, N - 1), wasm_i16x8_splat(1)));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightRoundI32(V32 a) {
        if constexpr (N == 0)
            return a;
        else
            return wasm_i32x4_add(wasm_i32x4_shr(a, N), wasm_v128_and(wasm_i32x4_shr(a, N - 1), wasm_i32x4_splat(1)));
    }

    static PR_FORCE_INLINE V16 shiftRightRoundByI16(V16 a, uint32_t count) {
        if (count == 0)
            return a;
        const v128_t half = wasm_v128_and(shiftRightByI16(a, count - 1), wasm_i16x8_splat(1));
        return wasm_i16x8_add(shiftRightByI16(a, count), half);
    }

    static PR_FORCE_INLINE V32 shiftRightRoundByI32(V32 a, uint32_t count) {
        if (count == 0)
            return a;
        const v128_t half = wasm_v128_and(shiftRightByI32(a, count - 1), wasm_i32x4_splat(1));
        return wasm_i32x4_add(shiftRightByI32(a, count), half);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Widening and narrowing

    static PR_FORCE_INLINE V16 widenLowU8(V8 a) { return wasm_u16x8_extend_low_u8x16(a); }
    static PR_FORCE_INLINE V16 widenHighU8(V8 a) { return wasm_u16x8_extend_high_u8x16(a); }
    static PR_FORCE_INLINE V16 widenLowI8(V8 a) { return wasm_i16x8_extend_low_i8x16(a); }
    static PR_FORCE_INLINE V16 widenHighI8(V8 a) { return wasm_i16x8_extend_high_i8x16(a); }
    static PR_FORCE_INLINE V32 widenLowU16(V16 a) { return wasm_u32x4_extend_low_u16x8(a); }
    static PR_FORCE_INLINE V32 widenHighU16(V16 a) { return wasm_u32x4_extend_high_u16x8(a); }
    static PR_FORCE_INLINE V32 widenLowI16(V16 a) { return wasm_i32x4_extend_low_i16x8(a); }
    static PR_FORCE_INLINE V32 widenHighI16(V16 a) { return wasm_i32x4_extend_high_i16x8(a); }
    static PR_FORCE_INLINE V8 narrowSatI16ToU8(V16 low, V16 high) { return wasm_u8x16_narrow_i16x8(low, high); }
    static PR_FORCE_INLINE V8 narrowSatI16ToI8(V16 low, V16 high) { return wasm_i8x16_narrow_i16x8(low, high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToI16(V32 low, V32 high) { return wasm_i16x8_narrow_i32x4(low, high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToU16(V32 low, V32 high) { return wasm_u16x8_narrow_i32x4(low, high); }
    static PR_FORCE_INLINE V8 narrowTrunc16(V16 low, V16 high) { return unzipEven8(low, high); }
    static PR_FORCE_INLINE V16 narrowTrunc32(V32 low, V32 high) { return unzipEven16(low, high); }

    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundI32ToI16(V32 low, V32 high) {
        return wasm_i16x8_narrow_i32x4(shiftRightRoundI32<N>(low), shiftRightRoundI32<N>(high));
    }

    // The half that rounds adds without overflow, by the operation's terms, before one shift.
    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundInRangeI32ToI16(V32 low, V32 high) {
        const v128_t half = wasm_i32x4_splat(1 << (N - 1));
        return wasm_i16x8_narrow_i32x4(wasm_i32x4_shr(wasm_i32x4_add(low, half), N),
            wasm_i32x4_shr(wasm_i32x4_add(high, half), N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 narrowRoundI16ToU8(V16 low, V16 high) {
        return wasm_u8x16_narrow_i16x8(shiftRightRoundI16<N>(low), shiftRightRoundI16<N>(high));
    }

    static PR_FORCE_INLINE V16 pairSumsU8(V8 a) { return wasm_u16x8_extadd_pairwise_u8x16(a); }
    static PR_FORCE_INLINE V32 pairSumsI16(V16 a) { return wasm_i32x4_extadd_pairwise_i16x8(a); }
    static PR_FORCE_INLINE V32 dotI16(V16 a, V16 b) { return wasm_i32x4_dot_i16x8(a, b); }

    // The lanes of a and b interleave, and each pair multiplies by c and d and adds.
    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, V16 c, V16 b, V16 d) {
        return wasm_i32x4_dot_i16x8(zipLow16(a, b), zipLow16(c, d));
    }
    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, V16 c, V16 b,
            V16 d) { return wasm_i32x4_dot_i16x8(zipHigh16(a, b), zipHigh16(c, d)); }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, int16_t c, V16 b, int16_t d) {
        return multiplyAddLowI16(a, wasm_i16x8_splat(c), b, wasm_i16x8_splat(d));
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, int16_t c, V16 b, int16_t d) {
        return multiplyAddHighI16(a, wasm_i16x8_splat(c), b, wasm_i16x8_splat(d));
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateLowI16(V32 acc, V16 a,
            V16 b) { return wasm_i32x4_add(acc, wasm_i32x4_extmul_low_i16x8(a, b)); }
    static PR_FORCE_INLINE V32 multiplyAccumulateHighI16(V32 acc, V16 a,
            V16 b) { return wasm_i32x4_add(acc, wasm_i32x4_extmul_high_i16x8(a, b)); }

    // -----------------------------------------------------------------------------------------------------------------
    // Comparisons, masks and sums

    static PR_FORCE_INLINE V8 equal8(V8 a, V8 b) { return wasm_i8x16_eq(a, b); }
    static PR_FORCE_INLINE V16 equal16(V16 a, V16 b) { return wasm_i16x8_eq(a, b); }
    static PR_FORCE_INLINE V32 equal32(V32 a, V32 b) { return wasm_i32x4_eq(a, b); }
    static PR_FORCE_INLINE V8 lessThanI8(V8 a, V8 b) { return wasm_i8x16_lt(a, b); }
    static PR_FORCE_INLINE V8 lessThanU8(V8 a, V8 b) { return wasm_u8x16_lt(a, b); }
    static PR_FORCE_INLINE V16 lessThanI16(V16 a, V16 b) { return wasm_i16x8_lt(a, b); }
    static PR_FORCE_INLINE V16 lessThanU16(V16 a, V16 b) { return wasm_u16x8_lt(a, b); }
    static PR_FORCE_INLINE V32 lessThanI32(V32 a, V32 b) { return wasm_i32x4_lt(a, b); }
    static PR_FORCE_INLINE V32 lessThanU32(V32 a, V32 b) { return wasm_u32x4_lt(a, b); }
    static PR_FORCE_INLINE V32 equalF32(VF32 a, VF32 b) { return wasm_f32x4_eq(a, b); }
    static PR_FORCE_INLINE V32 lessThanF32(VF32 a, VF32 b) { return wasm_f32x4_lt(a, b); }
    static PR_FORCE_INLINE V8 select8(V8 mask, V8 a, V8 b) { return wasm_v128_bitselect(a, b, mask); }
    static PR_FORCE_INLINE bool any8(V8 a) { return wasm_v128_any_true(a); }
    static PR_FORCE_INLINE bool all8(V8 a) { return wasm_i8x16_all_true(a); }
    static PR_FORCE_INLINE uint32_t bitMask8(V8 a) { return wasm_i8x16_bitmask(a); }
    static PR_FORCE_INLINE uint32_t sumU8(V8 a) {
        return uint32_t(sum32(wasm_u32x4_extadd_pairwise_u16x8(wasm_u16x8_extadd_pairwise_u8x16(a))));
    }
    static PR_FORCE_INLINE int32_t sumI16(V16 a) { return sum32(wasm_i32x4_extadd_pairwise_i16x8(a)); }

    static PR_FORCE_INLINE int32_t sum32(V32 a) {
        const v128_t halves = wasm_i32x4_add(a, wasm_i32x4_shuffle(a, a, 2, 3, 0, 1));
        return wasm_i32x4_extract_lane(wasm_i32x4_add(halves, wasm_i32x4_shuffle(halves, halves, 1, 0, 3, 2)), 0);
    }

    // The halves add, and then the two sums.
    static PR_FORCE_INLINE float sumF32(VF32 a) {
        const v128_t halves = wasm_f32x4_add(a, wasm_i32x4_shuffle(a, a, 2, 3, 0, 1));
        return wasm_f32x4_extract_lane(halves, 0) + wasm_f32x4_extract_lane(halves, 1);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Floats

    static PR_FORCE_INLINE VF32 addF32(VF32 a, VF32 b) { return wasm_f32x4_add(a, b); }
    static PR_FORCE_INLINE VF32 subF32(VF32 a, VF32 b) { return wasm_f32x4_sub(a, b); }
    static PR_FORCE_INLINE VF32 mulF32(VF32 a, VF32 b) { return wasm_f32x4_mul(a, b); }
    static PR_FORCE_INLINE VF32 divF32(VF32 a, VF32 b) { return wasm_f32x4_div(a, b); }

    // The pseudo-minimum of b and a is a < b ? a : b, as SSE's minimum is; the pseudo-maximum of b and a likewise.
    static PR_FORCE_INLINE VF32 minF32(VF32 a, VF32 b) { return wasm_f32x4_pmin(b, a); }
    static PR_FORCE_INLINE VF32 maxF32(VF32 a, VF32 b) { return wasm_f32x4_pmax(b, a); }
    static PR_FORCE_INLINE VF32 sqrtF32(VF32 a) { return wasm_f32x4_sqrt(a); }
    static PR_FORCE_INLINE VF32 floorF32(VF32 a) { return wasm_f32x4_floor(a); }
    static PR_FORCE_INLINE VF32 convertI32ToF32(V32 a) { return wasm_f32x4_convert_i32x4(a); }
    static PR_FORCE_INLINE V32 truncateF32ToI32(VF32 a) { return wasm_i32x4_trunc_sat_f32x4(a); }
    static PR_FORCE_INLINE V32 roundF32ToI32(VF32 a) { return wasm_i32x4_trunc_sat_f32x4(wasm_f32x4_nearest(a)); }
};

} // namespace pr

PR_ASSUME_NONNULL_END

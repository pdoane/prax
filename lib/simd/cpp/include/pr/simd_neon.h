// The NEON instruction set of pr/simd.h, on Arm A64. Its primitives are those of SimdScalar, in the same order.

#pragma once

#include "pr/base.h"
#include "pr/mem.h"

#include <arm_neon.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The NEON instruction set: its native vectors and the primitive operations of pr/simd.h on them.
struct SimdNeon {
    // The blocks of 128 bits of a vector, and the instruction set of a vector of one of them: this one.
    static constexpr uint32_t kBlocks = 1;
    using Narrow = SimdNeon;

    // The native vectors of 128 bits: sixteen lanes of 8 bits, eight of 16, four of 32, and four floats. An integer
    // vector's lanes are signed or unsigned as each operation reads them.
    using V8 = uint8x16_t;
    using V16 = int16x8_t;
    using V32 = int32x4_t;
    using VF32 = float32x4_t;

    // The bits of a vector as lanes of another width or sign.
    static PR_FORCE_INLINE int8x16_t toS8(V8 v) { return vreinterpretq_s8_u8(v); }
    static PR_FORCE_INLINE V8 toU8(int8x16_t v) { return vreinterpretq_u8_s8(v); }
    static PR_FORCE_INLINE uint16x8_t toU16(V16 v) { return vreinterpretq_u16_s16(v); }
    static PR_FORCE_INLINE V16 toS16(uint16x8_t v) { return vreinterpretq_s16_u16(v); }
    static PR_FORCE_INLINE uint32x4_t toU32(V32 v) { return vreinterpretq_u32_s32(v); }
    static PR_FORCE_INLINE V32 toS32(uint32x4_t v) { return vreinterpretq_s32_u32(v); }

    // -----------------------------------------------------------------------------------------------------------------
    // Construction and memory

    static PR_FORCE_INLINE V8 splat8(uint8_t value) { return vdupq_n_u8(value); }
    static PR_FORCE_INLINE V16 splat16(int16_t value) { return vdupq_n_s16(value); }
    static PR_FORCE_INLINE V32 splat32(int32_t value) { return vdupq_n_s32(value); }
    static PR_FORCE_INLINE VF32 splatF32(float value) { return vdupq_n_f32(value); }
    static PR_FORCE_INLINE V8 load(const void* PR_NONNULL p) { return vld1q_u8(static_cast<const uint8_t*>(p)); }
    static PR_FORCE_INLINE void store(void* PR_NONNULL p, V8 v) { vst1q_u8(static_cast<uint8_t*>(p), v); }
    static PR_FORCE_INLINE V8 loadLow(const void* PR_NONNULL p) {
        return vcombine_u8(vld1_u8(static_cast<const uint8_t*>(p)), vdup_n_u8(0));
    }

    static PR_FORCE_INLINE void storeLow(void* PR_NONNULL p, V8 v) {
        vst1_u8(static_cast<uint8_t*>(p), vget_low_u8(v));
    }

    static PR_FORCE_INLINE V8 loadQuarter(const void* PR_NONNULL p) {
        return vreinterpretq_u8_u32(vsetq_lane_u32(prMemReadU32(p), vdupq_n_u32(0), 0));
    }

    static PR_FORCE_INLINE void storeQuarter(void* PR_NONNULL p, V8 v) {
        const uint32_t bits = vgetq_lane_u32(vreinterpretq_u32_u8(v), 0);
        prMemCopy(p, &bits, 4);
    }

    template <int32_t N>
    static PR_FORCE_INLINE uint8_t extract8(V8 v) {
        return vgetq_lane_u8(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE int16_t extract16(V16 v) {
        return vgetq_lane_s16(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE int32_t extract32(V32 v) {
        return vgetq_lane_s32(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE float extractF32(VF32 v) {
        return vgetq_lane_f32(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 splatLane8(V8 v) {
        return vdupq_laneq_u8(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 splatLane16(V16 v) {
        return vdupq_laneq_s16(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 splatLane32(V32 v) {
        return vdupq_laneq_s32(v, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE VF32 splatLaneF32(VF32 v) {
        return vdupq_laneq_f32(v, N);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lane moves

    template <int32_t N>
    static PR_FORCE_INLINE V8 alignBytes(V8 a, V8 b) {
        if constexpr (N == 0)
            return a;
        else if constexpr (N == 16)
            return b;
        else
            return vextq_u8(a, b, N);
    }

    static PR_FORCE_INLINE V8 zipLow8(V8 a, V8 b) { return vzip1q_u8(a, b); }
    static PR_FORCE_INLINE V8 zipHigh8(V8 a, V8 b) { return vzip2q_u8(a, b); }

    static PR_FORCE_INLINE V8 zipLow16(V8 a, V8 b) {
        return vreinterpretq_u8_u16(vzip1q_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)));
    }

    static PR_FORCE_INLINE V8 zipHigh16(V8 a, V8 b) {
        return vreinterpretq_u8_u16(vzip2q_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)));
    }

    static PR_FORCE_INLINE V8 zipLow32(V8 a, V8 b) {
        return vreinterpretq_u8_u32(vzip1q_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)));
    }

    static PR_FORCE_INLINE V8 zipHigh32(V8 a, V8 b) {
        return vreinterpretq_u8_u32(vzip2q_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)));
    }

    static PR_FORCE_INLINE V8 zipLow64(V8 a, V8 b) {
        return vreinterpretq_u8_u64(vzip1q_u64(vreinterpretq_u64_u8(a), vreinterpretq_u64_u8(b)));
    }

    static PR_FORCE_INLINE V8 zipHigh64(V8 a, V8 b) {
        return vreinterpretq_u8_u64(vzip2q_u64(vreinterpretq_u64_u8(a), vreinterpretq_u64_u8(b)));
    }

    static PR_FORCE_INLINE V8 unzipEven8(V8 a, V8 b) { return vuzp1q_u8(a, b); }
    static PR_FORCE_INLINE V8 unzipOdd8(V8 a, V8 b) { return vuzp2q_u8(a, b); }

    static PR_FORCE_INLINE V8 unzipEven16(V8 a, V8 b) {
        return vreinterpretq_u8_u16(vuzp1q_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)));
    }

    static PR_FORCE_INLINE V8 unzipOdd16(V8 a, V8 b) {
        return vreinterpretq_u8_u16(vuzp2q_u16(vreinterpretq_u16_u8(a), vreinterpretq_u16_u8(b)));
    }

    static PR_FORCE_INLINE V8 unzipEven32(V8 a, V8 b) {
        return vreinterpretq_u8_u32(vuzp1q_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)));
    }

    static PR_FORCE_INLINE V8 unzipOdd32(V8 a, V8 b) {
        return vreinterpretq_u8_u32(vuzp2q_u32(vreinterpretq_u32_u8(a), vreinterpretq_u32_u8(b)));
    }

    // A table lookup gives zero for an index past the table.
    static PR_FORCE_INLINE V8 lookup8(V8 table, V8 indices) { return vqtbl1q_u8(table, indices); }

    template <int32_t Lane>
    static PR_FORCE_INLINE V16 gatherFrom(const int16_t* PR_NONNULL table, V16 indices, V16 out) {
        if constexpr (Lane == 8) {
            return out;
        } else {
            out = vsetq_lane_s16(table[vgetq_lane_u16(toU16(indices), Lane)], out, Lane);
            return gatherFrom<Lane + 1>(table, indices, out);
        }
    }

    static PR_FORCE_INLINE V16 gather16(const int16_t* PR_NONNULL table, V16 indices) {
        return gatherFrom<0>(table, indices, vdupq_n_s16(0));
    }

    static PR_FORCE_INLINE V32 gather32(const int32_t* PR_NONNULL table, V32 indices) {
        V32 out = vdupq_n_s32(table[vgetq_lane_s32(indices, 0)]);
        out = vsetq_lane_s32(table[vgetq_lane_s32(indices, 1)], out, 1);
        out = vsetq_lane_s32(table[vgetq_lane_s32(indices, 2)], out, 2);
        return vsetq_lane_s32(table[vgetq_lane_s32(indices, 3)], out, 3);
    }

    // Lanes transpose in pairs, then pairs of lanes in pairs, and the halves combine.
    static PR_FORCE_INLINE void transpose16(V16 (&rows)[8]) {
        const int16x8x2_t r01 = vtrnq_s16(rows[0], rows[1]);
        const int16x8x2_t r23 = vtrnq_s16(rows[2], rows[3]);
        const int16x8x2_t r45 = vtrnq_s16(rows[4], rows[5]);
        const int16x8x2_t r67 = vtrnq_s16(rows[6], rows[7]);
        const int32x4x2_t even0 = vtrnq_s32(vreinterpretq_s32_s16(r01.val[0]), vreinterpretq_s32_s16(r23.val[0]));
        const int32x4x2_t odd0 = vtrnq_s32(vreinterpretq_s32_s16(r01.val[1]), vreinterpretq_s32_s16(r23.val[1]));
        const int32x4x2_t even1 = vtrnq_s32(vreinterpretq_s32_s16(r45.val[0]), vreinterpretq_s32_s16(r67.val[0]));
        const int32x4x2_t odd1 = vtrnq_s32(vreinterpretq_s32_s16(r45.val[1]), vreinterpretq_s32_s16(r67.val[1]));
        const auto low = [](int32x4_t top, int32x4_t bottom) {
            return vreinterpretq_s16_s64(vzip1q_s64(vreinterpretq_s64_s32(top), vreinterpretq_s64_s32(bottom)));
        };
        const auto high = [](int32x4_t top, int32x4_t bottom) {
            return vreinterpretq_s16_s64(vzip2q_s64(vreinterpretq_s64_s32(top), vreinterpretq_s64_s32(bottom)));
        };
        rows[0] = low(even0.val[0], even1.val[0]);
        rows[1] = low(odd0.val[0], odd1.val[0]);
        rows[2] = low(even0.val[1], even1.val[1]);
        rows[3] = low(odd0.val[1], odd1.val[1]);
        rows[4] = high(even0.val[0], even1.val[0]);
        rows[5] = high(odd0.val[0], odd1.val[0]);
        rows[6] = high(even0.val[1], even1.val[1]);
        rows[7] = high(odd0.val[1], odd1.val[1]);
    }

    // The pairs of lanes of rows 0 and 1, and of rows 2 and 3, interleave, and their halves then combine.
    static PR_FORCE_INLINE void transpose32(V32 (&rows)[4]) {
        const int32x4x2_t ab = vtrnq_s32(rows[0], rows[1]);
        const int32x4x2_t cd = vtrnq_s32(rows[2], rows[3]);
        rows[0] = vcombine_s32(vget_low_s32(ab.val[0]), vget_low_s32(cd.val[0]));
        rows[1] = vcombine_s32(vget_low_s32(ab.val[1]), vget_low_s32(cd.val[1]));
        rows[2] = vcombine_s32(vget_high_s32(ab.val[0]), vget_high_s32(cd.val[0]));
        rows[3] = vcombine_s32(vget_high_s32(ab.val[1]), vget_high_s32(cd.val[1]));
    }

    // Three rounds of trades between pairs of rows, of bytes, of 16-bit pairs and of 32-bit quads, none of which
    // crosses the halves of a vector.
    static PR_FORCE_INLINE void transposeHalves8(V8 (&rows)[8]) {
        uint8x16_t bytes[8];
        for (uint32_t i = 0; i < 8; i += 2) {
            bytes[i] = vtrn1q_u8(rows[i], rows[i + 1]);
            bytes[i + 1] = vtrn2q_u8(rows[i], rows[i + 1]);
        }
        uint16x8_t pairs[8];
        for (uint32_t i = 0; i < 8; i += 4) {
            for (uint32_t k = 0; k < 2; ++k) {
                const uint16x8_t a = vreinterpretq_u16_u8(bytes[i + k]);
                const uint16x8_t b = vreinterpretq_u16_u8(bytes[i + k + 2]);
                pairs[i + k] = vtrn1q_u16(a, b);
                pairs[i + k + 2] = vtrn2q_u16(a, b);
            }
        }
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32x4_t a = vreinterpretq_u32_u16(pairs[k]);
            const uint32x4_t b = vreinterpretq_u32_u16(pairs[k + 4]);
            rows[k] = vreinterpretq_u8_u32(vtrn1q_u32(a, b));
            rows[k + 4] = vreinterpretq_u8_u32(vtrn2q_u32(a, b));
        }
    }

    template <uint32_t Count>
    static PR_FORCE_INLINE void loadInterleaved8(const uint8_t* PR_NONNULL p, V8 (&out)[Count]) {
        static_assert(Count >= 2 && Count <= 4, "two to four vectors interleave");
        if constexpr (Count == 2) {
            const uint8x16x2_t v = vld2q_u8(p);
            out[0] = v.val[0];
            out[1] = v.val[1];
        } else if constexpr (Count == 3) {
            const uint8x16x3_t v = vld3q_u8(p);
            for (uint32_t k = 0; k < 3; ++k)
                out[k] = v.val[k];
        } else {
            const uint8x16x4_t v = vld4q_u8(p);
            for (uint32_t k = 0; k < 4; ++k)
                out[k] = v.val[k];
        }
    }

    template <uint32_t Count>
    static PR_FORCE_INLINE void storeInterleaved8(uint8_t* PR_NONNULL p, const V8 (&in)[Count]) {
        static_assert(Count >= 2 && Count <= 4, "two to four vectors interleave");
        if constexpr (Count == 2) {
            const uint8x16x2_t v = {{in[0], in[1]}};
            vst2q_u8(p, v);
        } else if constexpr (Count == 3) {
            const uint8x16x3_t v = {{in[0], in[1], in[2]}};
            vst3q_u8(p, v);
        } else {
            const uint8x16x4_t v = {{in[0], in[1], in[2], in[3]}};
            vst4q_u8(p, v);
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Integer arithmetic

    static PR_FORCE_INLINE V8 add8(V8 a, V8 b) { return vaddq_u8(a, b); }
    static PR_FORCE_INLINE V16 add16(V16 a, V16 b) { return vaddq_s16(a, b); }
    static PR_FORCE_INLINE V32 add32(V32 a, V32 b) { return vaddq_s32(a, b); }
    static PR_FORCE_INLINE V8 sub8(V8 a, V8 b) { return vsubq_u8(a, b); }
    static PR_FORCE_INLINE V16 sub16(V16 a, V16 b) { return vsubq_s16(a, b); }
    static PR_FORCE_INLINE V32 sub32(V32 a, V32 b) { return vsubq_s32(a, b); }
    static PR_FORCE_INLINE V16 mul16(V16 a, V16 b) { return vmulq_s16(a, b); }
    static PR_FORCE_INLINE V32 mul32(V32 a, V32 b) { return vmulq_s32(a, b); }

    // The high halves of the 32-bit products, which their odd 16-bit lanes hold.
    static PR_FORCE_INLINE V16 mulHighI16(V16 a, V16 b) {
        const int32x4_t low = vmull_s16(vget_low_s16(a), vget_low_s16(b));
        const int32x4_t high = vmull_high_s16(a, b);
        return vuzp2q_s16(vreinterpretq_s16_s32(low), vreinterpretq_s16_s32(high));
    }

    static PR_FORCE_INLINE V16 mulHighU16(V16 a, V16 b) {
        const uint32x4_t low = vmull_u16(vget_low_u16(toU16(a)), vget_low_u16(toU16(b)));
        const uint32x4_t high = vmull_high_u16(toU16(a), toU16(b));
        return toS16(vuzp2q_u16(vreinterpretq_u16_u32(low), vreinterpretq_u16_u32(high)));
    }

    // (2ab + 2^15) >> 16, which is (ab + 2^14) >> 15.
    static PR_FORCE_INLINE V16 mulRoundHighI16(V16 a, V16 b) { return vqrdmulhq_s16(a, b); }

    static PR_FORCE_INLINE V8 addSatI8(V8 a, V8 b) { return toU8(vqaddq_s8(toS8(a), toS8(b))); }
    static PR_FORCE_INLINE V8 addSatU8(V8 a, V8 b) { return vqaddq_u8(a, b); }
    static PR_FORCE_INLINE V16 addSatI16(V16 a, V16 b) { return vqaddq_s16(a, b); }
    static PR_FORCE_INLINE V16 addSatU16(V16 a, V16 b) { return toS16(vqaddq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V8 subSatI8(V8 a, V8 b) { return toU8(vqsubq_s8(toS8(a), toS8(b))); }
    static PR_FORCE_INLINE V8 subSatU8(V8 a, V8 b) { return vqsubq_u8(a, b); }
    static PR_FORCE_INLINE V16 subSatI16(V16 a, V16 b) { return vqsubq_s16(a, b); }
    static PR_FORCE_INLINE V16 subSatU16(V16 a, V16 b) { return toS16(vqsubq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V8 minI8(V8 a, V8 b) { return toU8(vminq_s8(toS8(a), toS8(b))); }
    static PR_FORCE_INLINE V8 minU8(V8 a, V8 b) { return vminq_u8(a, b); }
    static PR_FORCE_INLINE V16 minI16(V16 a, V16 b) { return vminq_s16(a, b); }
    static PR_FORCE_INLINE V16 minU16(V16 a, V16 b) { return toS16(vminq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V32 minI32(V32 a, V32 b) { return vminq_s32(a, b); }
    static PR_FORCE_INLINE V32 minU32(V32 a, V32 b) { return toS32(vminq_u32(toU32(a), toU32(b))); }
    static PR_FORCE_INLINE V8 maxI8(V8 a, V8 b) { return toU8(vmaxq_s8(toS8(a), toS8(b))); }
    static PR_FORCE_INLINE V8 maxU8(V8 a, V8 b) { return vmaxq_u8(a, b); }
    static PR_FORCE_INLINE V16 maxI16(V16 a, V16 b) { return vmaxq_s16(a, b); }
    static PR_FORCE_INLINE V16 maxU16(V16 a, V16 b) { return toS16(vmaxq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V32 maxI32(V32 a, V32 b) { return vmaxq_s32(a, b); }
    static PR_FORCE_INLINE V32 maxU32(V32 a, V32 b) { return toS32(vmaxq_u32(toU32(a), toU32(b))); }
    static PR_FORCE_INLINE V8 absI8(V8 a) { return toU8(vabsq_s8(toS8(a))); }
    static PR_FORCE_INLINE V16 absI16(V16 a) { return vabsq_s16(a); }
    static PR_FORCE_INLINE V32 absI32(V32 a) { return vabsq_s32(a); }
    static PR_FORCE_INLINE V8 absDiffU8(V8 a, V8 b) { return vabdq_u8(a, b); }
    static PR_FORCE_INLINE V16 absDiffU16(V16 a, V16 b) { return toS16(vabdq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V8 averageU8(V8 a, V8 b) { return vrhaddq_u8(a, b); }
    static PR_FORCE_INLINE V16 averageU16(V16 a, V16 b) { return toS16(vrhaddq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V8 halvingAddU8(V8 a, V8 b) { return vhaddq_u8(a, b); }
    static PR_FORCE_INLINE V16 halvingAddU16(V16 a, V16 b) { return toS16(vhaddq_u16(toU16(a), toU16(b))); }

    // -----------------------------------------------------------------------------------------------------------------
    // Bits and shifts

    static PR_FORCE_INLINE V8 and8(V8 a, V8 b) { return vandq_u8(a, b); }
    static PR_FORCE_INLINE V8 or8(V8 a, V8 b) { return vorrq_u8(a, b); }
    static PR_FORCE_INLINE V8 xor8(V8 a, V8 b) { return veorq_u8(a, b); }
    static PR_FORCE_INLINE V8 andNot8(V8 a, V8 b) { return vbicq_u8(a, b); }

    // A shift right by 0 is no shift, which the instructions' immediates do not encode.
    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftLeft8(V8 a) {
        return vshlq_n_u8(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftLeft16(V16 a) {
        return vshlq_n_s16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftLeft32(V32 a) {
        return vshlq_n_s32(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightI8(V8 a) {
        if constexpr (N == 0)
            return a;
        else
            return toU8(vshrq_n_s8(toS8(a), N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightU8(V8 a) {
        if constexpr (N == 0)
            return a;
        else
            return vshrq_n_u8(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightI16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return vshrq_n_s16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightU16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return toS16(vshrq_n_u16(toU16(a), N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightI32(V32 a) {
        if constexpr (N == 0)
            return a;
        else
            return vshrq_n_s32(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightU32(V32 a) {
        if constexpr (N == 0)
            return a;
        else
            return toS32(vshrq_n_u32(toU32(a), N));
    }

    // A shift by a count in a register shifts left by a positive count and right by a negative one.
    static PR_FORCE_INLINE V16 shiftLeftBy16(V16 a, uint32_t count) {
        return vshlq_s16(a, vdupq_n_s16(int16_t(count)));
    }
    static PR_FORCE_INLINE V32 shiftLeftBy32(V32 a, uint32_t count) {
        return vshlq_s32(a, vdupq_n_s32(int32_t(count)));
    }
    static PR_FORCE_INLINE V8 shiftRightByU8(V8 a, uint32_t count) {
        return vshlq_u8(a, vdupq_n_s8(int8_t(-int32_t(count))));
    }
    static PR_FORCE_INLINE V16 shiftRightByI16(V16 a, uint32_t count) {
        return vshlq_s16(a, vdupq_n_s16(int16_t(-int32_t(count))));
    }
    static PR_FORCE_INLINE V16 shiftRightByU16(V16 a,
            uint32_t count) { return toS16(vshlq_u16(toU16(a), vdupq_n_s16(int16_t(-int32_t(count))))); }
    static PR_FORCE_INLINE V32 shiftRightByI32(V32 a, uint32_t count) {
        return vshlq_s32(a, vdupq_n_s32(-int32_t(count)));
    }
    static PR_FORCE_INLINE V32 shiftRightByU32(V32 a, uint32_t count) {
        return toS32(vshlq_u32(toU32(a), vdupq_n_s32(-int32_t(count))));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundI16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return vrshrq_n_s16(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundU16(V16 a) {
        if constexpr (N == 0)
            return a;
        else
            return toS16(vrshrq_n_u16(toU16(a), N));
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightRoundI32(V32 a) {
        if constexpr (N == 0)
            return a;
        else
            return vrshrq_n_s32(a, N);
    }

    static PR_FORCE_INLINE V16 shiftRightRoundByI16(V16 a,
            uint32_t count) { return vrshlq_s16(a, vdupq_n_s16(int16_t(-int32_t(count)))); }
    static PR_FORCE_INLINE V32 shiftRightRoundByI32(V32 a, uint32_t count) {
        return vrshlq_s32(a, vdupq_n_s32(-int32_t(count)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Widening and narrowing

    static PR_FORCE_INLINE V16 widenLowU8(V8 a) { return toS16(vmovl_u8(vget_low_u8(a))); }
    static PR_FORCE_INLINE V16 widenHighU8(V8 a) { return toS16(vmovl_high_u8(a)); }
    static PR_FORCE_INLINE V16 widenLowI8(V8 a) { return vmovl_s8(vget_low_s8(toS8(a))); }
    static PR_FORCE_INLINE V16 widenHighI8(V8 a) { return vmovl_high_s8(toS8(a)); }
    static PR_FORCE_INLINE V32 widenLowU16(V16 a) { return toS32(vmovl_u16(vget_low_u16(toU16(a)))); }
    static PR_FORCE_INLINE V32 widenHighU16(V16 a) { return toS32(vmovl_high_u16(toU16(a))); }
    static PR_FORCE_INLINE V32 widenLowI16(V16 a) { return vmovl_s16(vget_low_s16(a)); }
    static PR_FORCE_INLINE V32 widenHighI16(V16 a) { return vmovl_high_s16(a); }
    static PR_FORCE_INLINE V8 narrowSatI16ToU8(V16 low, V16 high) { return vqmovun_high_s16(vqmovun_s16(low), high); }
    static PR_FORCE_INLINE V8 narrowSatI16ToI8(V16 low, V16 high) {
        return toU8(vqmovn_high_s16(vqmovn_s16(low), high));
    }
    static PR_FORCE_INLINE V16 narrowSatI32ToI16(V32 low, V32 high) { return vqmovn_high_s32(vqmovn_s32(low), high); }
    static PR_FORCE_INLINE V16 narrowSatI32ToU16(V32 low, V32 high) {
        return toS16(vqmovun_high_s32(vqmovun_s32(low), high));
    }
    static PR_FORCE_INLINE V8 narrowTrunc16(V16 low,
            V16 high) { return vuzp1q_u8(vreinterpretq_u8_s16(low), vreinterpretq_u8_s16(high)); }
    static PR_FORCE_INLINE V16 narrowTrunc32(V32 low,
            V32 high) { return vuzp1q_s16(vreinterpretq_s16_s32(low), vreinterpretq_s16_s32(high)); }

    // A rounding narrow's immediate shifts by 1 to the narrow lane's bits; no shift narrows alone, and a longer shift
    // rounds first.
    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundI32ToI16(V32 low, V32 high) {
        if constexpr (N == 0)
            return narrowSatI32ToI16(low, high);
        else if constexpr (N <= 16)
            return vqrshrn_high_n_s32(vqrshrn_n_s32(low, N), high, N);
        else
            return narrowSatI32ToI16(shiftRightRoundI32<N>(low), shiftRightRoundI32<N>(high));
    }

    // The rounding narrow, which is exact everywhere.
    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundInRangeI32ToI16(V32 low, V32 high) {
        return narrowRoundI32ToI16<N>(low, high);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 narrowRoundI16ToU8(V16 low, V16 high) {
        if constexpr (N == 0)
            return narrowSatI16ToU8(low, high);
        else if constexpr (N <= 8)
            return vqrshrun_high_n_s16(vqrshrun_n_s16(low, N), high, N);
        else
            return narrowSatI16ToU8(shiftRightRoundI16<N>(low), shiftRightRoundI16<N>(high));
    }

    static PR_FORCE_INLINE V16 pairSumsU8(V8 a) { return toS16(vpaddlq_u8(a)); }
    static PR_FORCE_INLINE V32 pairSumsI16(V16 a) { return vpaddlq_s16(a); }

    static PR_FORCE_INLINE V32 dotI16(V16 a, V16 b) {
        return vpaddq_s32(vmull_s16(vget_low_s16(a), vget_low_s16(b)), vmull_high_s16(a, b));
    }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, V16 c, V16 b, V16 d) {
        return vmlal_s16(vmull_s16(vget_low_s16(a), vget_low_s16(c)), vget_low_s16(b), vget_low_s16(d));
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, V16 c, V16 b, V16 d) {
        return vmlal_high_s16(vmull_high_s16(a, c), b, d);
    }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, int16_t c, V16 b, int16_t d) {
        return vmlal_n_s16(vmull_n_s16(vget_low_s16(a), c), vget_low_s16(b), d);
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, int16_t c, V16 b, int16_t d) {
        return vmlal_high_n_s16(vmull_high_n_s16(a, c), b, d);
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateLowI16(V32 acc, V16 a,
            V16 b) { return vmlal_s16(acc, vget_low_s16(a), vget_low_s16(b)); }
    static PR_FORCE_INLINE V32 multiplyAccumulateHighI16(V32 acc, V16 a, V16 b) { return vmlal_high_s16(acc, a, b); }

    // -----------------------------------------------------------------------------------------------------------------
    // Comparisons, masks and sums

    static PR_FORCE_INLINE V8 equal8(V8 a, V8 b) { return vceqq_u8(a, b); }
    static PR_FORCE_INLINE V16 equal16(V16 a, V16 b) { return toS16(vceqq_s16(a, b)); }
    static PR_FORCE_INLINE V32 equal32(V32 a, V32 b) { return toS32(vceqq_s32(a, b)); }
    static PR_FORCE_INLINE V8 lessThanI8(V8 a, V8 b) { return vcltq_s8(toS8(a), toS8(b)); }
    static PR_FORCE_INLINE V8 lessThanU8(V8 a, V8 b) { return vcltq_u8(a, b); }
    static PR_FORCE_INLINE V16 lessThanI16(V16 a, V16 b) { return toS16(vcltq_s16(a, b)); }
    static PR_FORCE_INLINE V16 lessThanU16(V16 a, V16 b) { return toS16(vcltq_u16(toU16(a), toU16(b))); }
    static PR_FORCE_INLINE V32 lessThanI32(V32 a, V32 b) { return toS32(vcltq_s32(a, b)); }
    static PR_FORCE_INLINE V32 lessThanU32(V32 a, V32 b) { return toS32(vcltq_u32(toU32(a), toU32(b))); }
    static PR_FORCE_INLINE V32 equalF32(VF32 a, VF32 b) { return toS32(vceqq_f32(a, b)); }
    static PR_FORCE_INLINE V32 lessThanF32(VF32 a, VF32 b) { return toS32(vcltq_f32(a, b)); }
    static PR_FORCE_INLINE V8 select8(V8 mask, V8 a, V8 b) { return vbslq_u8(mask, a, b); }
    static PR_FORCE_INLINE bool any8(V8 a) { return vmaxvq_u8(a) != 0; }
    static PR_FORCE_INLINE bool all8(V8 a) { return vminvq_u8(a) != 0; }

    // Each byte's top bit selects its bit's weight, and each half's weights add to a byte of the mask.
    static PR_FORCE_INLINE uint32_t bitMask8(V8 a) {
        static const uint8_t kWeights[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
        const uint8x16_t bits = vandq_u8(toU8(vshrq_n_s8(toS8(a), 7)), vld1q_u8(kWeights));
        return uint32_t(vaddv_u8(vget_low_u8(bits))) | (uint32_t(vaddv_u8(vget_high_u8(bits))) << 8);
    }

    static PR_FORCE_INLINE uint32_t sumU8(V8 a) { return vaddlvq_u8(a); }
    static PR_FORCE_INLINE int32_t sumI16(V16 a) { return vaddlvq_s16(a); }
    static PR_FORCE_INLINE int32_t sum32(V32 a) { return vaddvq_s32(a); }

    // The halves add, and then the two sums.
    static PR_FORCE_INLINE float sumF32(VF32 a) { return vpadds_f32(vadd_f32(vget_low_f32(a), vget_high_f32(a))); }

    // -----------------------------------------------------------------------------------------------------------------
    // Floats

    static PR_FORCE_INLINE VF32 addF32(VF32 a, VF32 b) { return vaddq_f32(a, b); }
    static PR_FORCE_INLINE VF32 subF32(VF32 a, VF32 b) { return vsubq_f32(a, b); }
    static PR_FORCE_INLINE VF32 mulF32(VF32 a, VF32 b) { return vmulq_f32(a, b); }
    static PR_FORCE_INLINE VF32 divF32(VF32 a, VF32 b) { return vdivq_f32(a, b); }

    // The lesser selects by a comparison, as SSE's does, rather than by the instruction's rules for zeros and NaNs.
    static PR_FORCE_INLINE VF32 minF32(VF32 a, VF32 b) { return vbslq_f32(vcltq_f32(a, b), a, b); }
    static PR_FORCE_INLINE VF32 maxF32(VF32 a, VF32 b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }
    static PR_FORCE_INLINE VF32 sqrtF32(VF32 a) { return vsqrtq_f32(a); }
    static PR_FORCE_INLINE VF32 floorF32(VF32 a) { return vrndmq_f32(a); }
    static PR_FORCE_INLINE VF32 convertI32ToF32(V32 a) { return vcvtq_f32_s32(a); }
    static PR_FORCE_INLINE V32 truncateF32ToI32(VF32 a) { return vcvtq_s32_f32(a); }
    static PR_FORCE_INLINE V32 roundF32ToI32(VF32 a) { return vcvtnq_s32_f32(a); }
};

} // namespace pr

PR_ASSUME_NONNULL_END

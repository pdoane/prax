// The scalar instruction set of pr/simd.h: each lane in a plain array, as the reference that the other instruction sets
// match lane for lane and the one that a target without them builds. Its primitives are those of SimdNeon, SimdX86 and
// SimdWasm, in the same order.

#pragma once

#include "pr/base.h"
#include "pr/bit_cast.h"
#include "pr/float.h"
#include "pr/mem.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// The scalar instruction set: its native vectors and the primitive operations of pr/simd.h on them.
struct SimdScalar {
    // The blocks of 128 bits of a vector, and the instruction set of a vector of one of them: this one.
    static constexpr uint32_t kBlocks = 1;
    using Narrow = SimdScalar;

    // The native vectors of 128 bits: sixteen lanes of 8 bits, eight of 16, four of 32, and four floats. An integer
    // vector's lanes are signed or unsigned as each operation reads them.
    struct V8 {
        uint8_t lanes[16];
    };
    struct V16 {
        int16_t lanes[8];
    };
    struct V32 {
        int32_t lanes[4];
    };
    struct VF32 {
        float lanes[4];
    };

    // The lanes of a vector as an array of `Lane`, which the primitives below compute one at a time.
    template <typename Lane>
    struct Lanes {
        Lane lanes[16 / sizeof(Lane)];
    };

    template <typename Lane, typename V>
    static PR_FORCE_INLINE Lanes<Lane> lanesOf(V v) {
        return bitCast<Lanes<Lane>>(v);
    }

    template <typename V, typename Lane>
    static PR_FORCE_INLINE V vectorOf(Lanes<Lane> lanes) {
        return bitCast<V>(lanes);
    }

    // Each lane of `fn` of the lanes of `a`, or of the pairs of lanes of `a` and `b`, read as `Lane`.
    template <typename Lane, typename V, typename Fn>
    static PR_FORCE_INLINE V map(V a, Fn fn) {
        const Lanes<Lane> x = lanesOf<Lane>(a);
        Lanes<Lane> out;
        for (uint32_t i = 0; i < 16 / sizeof(Lane); ++i)
            out.lanes[i] = Lane(fn(x.lanes[i]));
        return vectorOf<V>(out);
    }

    template <typename Lane, typename V, typename Fn>
    static PR_FORCE_INLINE V map(V a, V b, Fn fn) {
        const Lanes<Lane> x = lanesOf<Lane>(a);
        const Lanes<Lane> y = lanesOf<Lane>(b);
        Lanes<Lane> out;
        for (uint32_t i = 0; i < 16 / sizeof(Lane); ++i)
            out.lanes[i] = Lane(fn(x.lanes[i], y.lanes[i]));
        return vectorOf<V>(out);
    }

    // Returns `value` clamped to the range of `Lane`.
    template <typename Lane>
    static PR_FORCE_INLINE Lane saturate(int64_t value) {
        constexpr int64_t kBits = int64_t(8 * sizeof(Lane));
        constexpr bool kSigned = Lane(-1) < Lane(0);
        constexpr int64_t kLow = kSigned ? -(int64_t(1) << (kBits - 1)) : 0;
        constexpr int64_t kHigh = (int64_t(1) << (kSigned ? kBits - 1 : kBits)) - 1;
        return Lane(value < kLow ? kLow : value > kHigh ? kHigh : value);
    }

    // A lane of all ones where `holds`, and of zeros where it does not.
    template <typename Lane>
    static PR_FORCE_INLINE Lane mask(bool holds) {
        return holds ? Lane(~Lane(0)) : Lane(0);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Construction and memory

    static PR_FORCE_INLINE V8 splat8(uint8_t value) {
        Lanes<uint8_t> out;
        for (uint8_t& lane : out.lanes)
            lane = value;
        return vectorOf<V8>(out);
    }

    static PR_FORCE_INLINE V16 splat16(int16_t value) { return bitCast<V16>(splatOf(value)); }
    static PR_FORCE_INLINE V32 splat32(int32_t value) { return bitCast<V32>(splatOf(value)); }
    static PR_FORCE_INLINE VF32 splatF32(float value) { return bitCast<VF32>(splatOf(value)); }

    template <typename Lane>
    static PR_FORCE_INLINE Lanes<Lane> splatOf(Lane value) {
        Lanes<Lane> out;
        for (Lane& lane : out.lanes)
            lane = value;
        return out;
    }

    static PR_FORCE_INLINE V8 load(const void* PR_NONNULL p) {
        V8 out;
        prMemCopy(out.lanes, p, 16);
        return out;
    }

    static PR_FORCE_INLINE void store(void* PR_NONNULL p, V8 v) { prMemCopy(p, v.lanes, 16); }

    // The first 8 or 4 bytes, and zeros after them.
    static PR_FORCE_INLINE V8 loadLow(const void* PR_NONNULL p) {
        V8 out = {};
        prMemCopy(out.lanes, p, 8);
        return out;
    }

    static PR_FORCE_INLINE void storeLow(void* PR_NONNULL p, V8 v) { prMemCopy(p, v.lanes, 8); }

    static PR_FORCE_INLINE V8 loadQuarter(const void* PR_NONNULL p) {
        V8 out = {};
        prMemCopy(out.lanes, p, 4);
        return out;
    }

    static PR_FORCE_INLINE void storeQuarter(void* PR_NONNULL p, V8 v) { prMemCopy(p, v.lanes, 4); }

    template <int32_t N>
    static PR_FORCE_INLINE uint8_t extract8(V8 v) {
        return v.lanes[N];
    }

    template <int32_t N>
    static PR_FORCE_INLINE int16_t extract16(V16 v) {
        return v.lanes[N];
    }

    template <int32_t N>
    static PR_FORCE_INLINE int32_t extract32(V32 v) {
        return v.lanes[N];
    }

    template <int32_t N>
    static PR_FORCE_INLINE float extractF32(VF32 v) {
        return v.lanes[N];
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 splatLane8(V8 v) {
        return splat8(v.lanes[N]);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 splatLane16(V16 v) {
        return splat16(v.lanes[N]);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 splatLane32(V32 v) {
        return splat32(v.lanes[N]);
    }

    template <int32_t N>
    static PR_FORCE_INLINE VF32 splatLaneF32(VF32 v) {
        return splatF32(v.lanes[N]);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lane moves

    template <int32_t N>
    static PR_FORCE_INLINE V8 alignBytes(V8 a, V8 b) {
        V8 out;
        for (int32_t i = 0; i < 16; ++i)
            out.lanes[i] = i + N < 16 ? a.lanes[i + N] : b.lanes[i + N - 16];
        return out;
    }

    // The lanes of the low halves of `a` and `b` interleaved, or of the high halves, read as `Lane`.
    template <typename Lane>
    static PR_FORCE_INLINE V8 zip(V8 a, V8 b, uint32_t half) {
        const Lanes<Lane> x = lanesOf<Lane>(a);
        const Lanes<Lane> y = lanesOf<Lane>(b);
        constexpr uint32_t kHalf = 8 / sizeof(Lane);
        Lanes<Lane> out;
        for (uint32_t i = 0; i < kHalf; ++i) {
            out.lanes[2 * i] = x.lanes[half * kHalf + i];
            out.lanes[2 * i + 1] = y.lanes[half * kHalf + i];
        }
        return vectorOf<V8>(out);
    }

    // The even lanes of `a` then of `b`, or the odd ones, read as `Lane`.
    template <typename Lane>
    static PR_FORCE_INLINE V8 unzip(V8 a, V8 b, uint32_t odd) {
        const Lanes<Lane> x = lanesOf<Lane>(a);
        const Lanes<Lane> y = lanesOf<Lane>(b);
        constexpr uint32_t kHalf = 8 / sizeof(Lane);
        Lanes<Lane> out;
        for (uint32_t i = 0; i < kHalf; ++i) {
            out.lanes[i] = x.lanes[2 * i + odd];
            out.lanes[kHalf + i] = y.lanes[2 * i + odd];
        }
        return vectorOf<V8>(out);
    }

    static PR_FORCE_INLINE V8 zipLow8(V8 a, V8 b) { return zip<uint8_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 zipHigh8(V8 a, V8 b) { return zip<uint8_t>(a, b, 1); }
    static PR_FORCE_INLINE V8 zipLow16(V8 a, V8 b) { return zip<uint16_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 zipHigh16(V8 a, V8 b) { return zip<uint16_t>(a, b, 1); }
    static PR_FORCE_INLINE V8 zipLow32(V8 a, V8 b) { return zip<uint32_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 zipHigh32(V8 a, V8 b) { return zip<uint32_t>(a, b, 1); }
    static PR_FORCE_INLINE V8 zipLow64(V8 a, V8 b) { return zip<uint64_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 zipHigh64(V8 a, V8 b) { return zip<uint64_t>(a, b, 1); }
    static PR_FORCE_INLINE V8 unzipEven8(V8 a, V8 b) { return unzip<uint8_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 unzipOdd8(V8 a, V8 b) { return unzip<uint8_t>(a, b, 1); }
    static PR_FORCE_INLINE V8 unzipEven16(V8 a, V8 b) { return unzip<uint16_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 unzipOdd16(V8 a, V8 b) { return unzip<uint16_t>(a, b, 1); }
    static PR_FORCE_INLINE V8 unzipEven32(V8 a, V8 b) { return unzip<uint32_t>(a, b, 0); }
    static PR_FORCE_INLINE V8 unzipOdd32(V8 a, V8 b) { return unzip<uint32_t>(a, b, 1); }

    static PR_FORCE_INLINE V8 lookup8(V8 table, V8 indices) {
        V8 out;
        for (uint32_t i = 0; i < 16; ++i)
            out.lanes[i] = indices.lanes[i] < 16 ? table.lanes[indices.lanes[i]] : 0;
        return out;
    }

    static PR_FORCE_INLINE V16 gather16(const int16_t* PR_NONNULL table, V16 indices) {
        V16 out;
        for (uint32_t i = 0; i < 8; ++i)
            out.lanes[i] = table[uint16_t(indices.lanes[i])];
        return out;
    }

    static PR_FORCE_INLINE V32 gather32(const int32_t* PR_NONNULL table, V32 indices) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i)
            out.lanes[i] = table[indices.lanes[i]];
        return out;
    }

    static PR_FORCE_INLINE void transpose16(V16 (&rows)[8]) {
        V16 copy[8];
        for (uint32_t i = 0; i < 8; ++i)
            copy[i] = rows[i];
        for (uint32_t i = 0; i < 8; ++i) {
            for (uint32_t j = 0; j < 8; ++j)
                rows[i].lanes[j] = copy[j].lanes[i];
        }
    }

    static PR_FORCE_INLINE void transpose32(V32 (&rows)[4]) {
        V32 copy[4];
        for (uint32_t i = 0; i < 4; ++i)
            copy[i] = rows[i];
        for (uint32_t i = 0; i < 4; ++i) {
            for (uint32_t j = 0; j < 4; ++j)
                rows[i].lanes[j] = copy[j].lanes[i];
        }
    }

    static PR_FORCE_INLINE void transposeHalves8(V8 (&rows)[8]) {
        V8 copy[8];
        for (uint32_t i = 0; i < 8; ++i)
            copy[i] = rows[i];
        for (uint32_t i = 0; i < 8; ++i) {
            for (uint32_t j = 0; j < 8; ++j) {
                rows[j].lanes[i] = copy[i].lanes[j];
                rows[j].lanes[i + 8] = copy[i].lanes[j + 8];
            }
        }
    }

    // Byte i of vector k is byte Count * i + k of the memory.
    template <uint32_t Count>
    static PR_FORCE_INLINE void loadInterleaved8(const uint8_t* PR_NONNULL p, V8 (&out)[Count]) {
        for (uint32_t k = 0; k < Count; ++k) {
            for (uint32_t i = 0; i < 16; ++i)
                out[k].lanes[i] = p[Count * i + k];
        }
    }

    template <uint32_t Count>
    static PR_FORCE_INLINE void storeInterleaved8(uint8_t* PR_NONNULL p, const V8 (&in)[Count]) {
        for (uint32_t k = 0; k < Count; ++k) {
            for (uint32_t i = 0; i < 16; ++i)
                p[Count * i + k] = in[k].lanes[i];
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Integer arithmetic

    static PR_FORCE_INLINE V8 add8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return x + y; });
    }
    static PR_FORCE_INLINE V16 add16(V16 a, V16 b) { return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) {
        return x + y; });
    }
    static PR_FORCE_INLINE V32 add32(V32 a, V32 b) { return map<uint32_t>(a, b, [](uint32_t x, uint32_t y) {
        return x + y; });
    }
    static PR_FORCE_INLINE V8 sub8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return x - y; });
    }
    static PR_FORCE_INLINE V16 sub16(V16 a, V16 b) { return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) {
        return x - y; });
    }
    static PR_FORCE_INLINE V32 sub32(V32 a, V32 b) { return map<uint32_t>(a, b, [](uint32_t x, uint32_t y) {
        return x - y; });
    }
    static PR_FORCE_INLINE V16 mul16(V16 a, V16 b) { return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) {
        return uint32_t(x) * y; });
    }
    static PR_FORCE_INLINE V32 mul32(V32 a, V32 b) { return map<uint32_t>(a, b, [](uint32_t x, uint32_t y) {
        return x * y; });
    }

    static PR_FORCE_INLINE V16 mulHighI16(V16 a, V16 b) {
        return map<int16_t>(a, b, [](int16_t x, int16_t y) { return (int32_t(x) * y) >> 16; });
    }

    static PR_FORCE_INLINE V16 mulHighU16(V16 a, V16 b) {
        return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return (uint32_t(x) * y) >> 16; });
    }

    static PR_FORCE_INLINE V16 mulRoundHighI16(V16 a, V16 b) {
        return map<int16_t>(a, b, [](int16_t x, int16_t y) { return saturate<int16_t>((int32_t(x) * y + (1 << 14)) >> 15); });
    }

    static PR_FORCE_INLINE V8 addSatI8(V8 a, V8 b) { return map<int8_t>(a, b, [](int8_t x, int8_t y) {
        return saturate<int8_t>(x + y); });
    }
    static PR_FORCE_INLINE V8 addSatU8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return saturate<uint8_t>(x + y); });
    }

    static PR_FORCE_INLINE V16 addSatI16(V16 a, V16 b) {
        return map<int16_t>(a, b, [](int16_t x, int16_t y) { return saturate<int16_t>(x + y); });
    }

    static PR_FORCE_INLINE V16 addSatU16(V16 a, V16 b) {
        return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return saturate<uint16_t>(x + y); });
    }

    static PR_FORCE_INLINE V8 subSatI8(V8 a, V8 b) { return map<int8_t>(a, b, [](int8_t x, int8_t y) {
        return saturate<int8_t>(x - y); });
    }
    static PR_FORCE_INLINE V8 subSatU8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return saturate<uint8_t>(x - y); });
    }

    static PR_FORCE_INLINE V16 subSatI16(V16 a, V16 b) {
        return map<int16_t>(a, b, [](int16_t x, int16_t y) { return saturate<int16_t>(x - y); });
    }

    static PR_FORCE_INLINE V16 subSatU16(V16 a, V16 b) {
        return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return saturate<uint16_t>(x - y); });
    }

    template <typename Lane, typename V>
    static PR_FORCE_INLINE V minOf(V a, V b) {
        return map<Lane>(a, b, [](Lane x, Lane y) { return x < y ? x : y; });
    }

    template <typename Lane, typename V>
    static PR_FORCE_INLINE V maxOf(V a, V b) {
        return map<Lane>(a, b, [](Lane x, Lane y) { return x > y ? x : y; });
    }

    static PR_FORCE_INLINE V8 minI8(V8 a, V8 b) { return minOf<int8_t>(a, b); }
    static PR_FORCE_INLINE V8 minU8(V8 a, V8 b) { return minOf<uint8_t>(a, b); }
    static PR_FORCE_INLINE V16 minI16(V16 a, V16 b) { return minOf<int16_t>(a, b); }
    static PR_FORCE_INLINE V16 minU16(V16 a, V16 b) { return minOf<uint16_t>(a, b); }
    static PR_FORCE_INLINE V32 minI32(V32 a, V32 b) { return minOf<int32_t>(a, b); }
    static PR_FORCE_INLINE V32 minU32(V32 a, V32 b) { return minOf<uint32_t>(a, b); }
    static PR_FORCE_INLINE V8 maxI8(V8 a, V8 b) { return maxOf<int8_t>(a, b); }
    static PR_FORCE_INLINE V8 maxU8(V8 a, V8 b) { return maxOf<uint8_t>(a, b); }
    static PR_FORCE_INLINE V16 maxI16(V16 a, V16 b) { return maxOf<int16_t>(a, b); }
    static PR_FORCE_INLINE V16 maxU16(V16 a, V16 b) { return maxOf<uint16_t>(a, b); }
    static PR_FORCE_INLINE V32 maxI32(V32 a, V32 b) { return maxOf<int32_t>(a, b); }
    static PR_FORCE_INLINE V32 maxU32(V32 a, V32 b) { return maxOf<uint32_t>(a, b); }

    // The magnitude wraps for the least value, as the instructions' do.
    static PR_FORCE_INLINE V8 absI8(V8 a) { return map<int8_t>(a, [](int8_t x) { return x < 0 ? -x : x; }); }
    static PR_FORCE_INLINE V16 absI16(V16 a) { return map<int16_t>(a, [](int16_t x) { return x < 0 ? -x : x; }); }
    static PR_FORCE_INLINE V32 absI32(V32 a) { return map<uint32_t>(a, [](uint32_t x) {
        return int32_t(x) < 0 ? 0 - x : x; });
    }

    static PR_FORCE_INLINE V8 absDiffU8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return x > y ? x - y : y - x; });
    }

    static PR_FORCE_INLINE V16 absDiffU16(V16 a, V16 b) {
        return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return x > y ? x - y : y - x; });
    }

    static PR_FORCE_INLINE V8 averageU8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return (x + y + 1) >> 1; });
    }

    static PR_FORCE_INLINE V16 averageU16(V16 a, V16 b) {
        return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return (uint32_t(x) + y + 1) >> 1; });
    }

    static PR_FORCE_INLINE V8 halvingAddU8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return (x + y) >> 1; });
    }

    static PR_FORCE_INLINE V16 halvingAddU16(V16 a, V16 b) {
        return map<uint16_t>(a, b, [](uint16_t x, uint16_t y) { return (uint32_t(x) + y) >> 1; });
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Bits and shifts

    static PR_FORCE_INLINE V8 and8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return x & y; });
    }
    static PR_FORCE_INLINE V8 or8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) { return x | y; }); }
    static PR_FORCE_INLINE V8 xor8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return x ^ y; });
    }
    static PR_FORCE_INLINE V8 andNot8(V8 a, V8 b) { return map<uint8_t>(a, b, [](uint8_t x, uint8_t y) {
        return x & ~y; });
    }

    template <typename Lane, typename V>
    static PR_FORCE_INLINE V shiftLeftBy(V a, uint32_t count) {
        return map<Lane>(a, [count](Lane x) { return count < 8 * sizeof(Lane) ? Lane(x << count) : Lane(0); });
    }

    template <typename Lane, typename V>
    static PR_FORCE_INLINE V shiftRightBy(V a, uint32_t count) {
        constexpr uint32_t kBits = 8 * sizeof(Lane);
        return map<Lane>(a, [count](Lane x) { return count < kBits ? Lane(x >> count) : Lane(x < 0 ? -1 : 0); });
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftLeft8(V8 a) {
        return shiftLeftBy<uint8_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftLeft16(V16 a) {
        return shiftLeftBy<uint16_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftLeft32(V32 a) {
        return shiftLeftBy<uint32_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightI8(V8 a) {
        return shiftRightBy<int8_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 shiftRightU8(V8 a) {
        return shiftRightBy<uint8_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightI16(V16 a) {
        return shiftRightBy<int16_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightU16(V16 a) {
        return shiftRightBy<uint16_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightI32(V32 a) {
        return shiftRightBy<int32_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightU32(V32 a) {
        return shiftRightBy<uint32_t>(a, N);
    }

    static PR_FORCE_INLINE V16 shiftLeftBy16(V16 a, uint32_t count) { return shiftLeftBy<uint16_t>(a, count); }
    static PR_FORCE_INLINE V32 shiftLeftBy32(V32 a, uint32_t count) { return shiftLeftBy<uint32_t>(a, count); }
    static PR_FORCE_INLINE V8 shiftRightByU8(V8 a, uint32_t count) { return shiftRightBy<uint8_t>(a, count); }
    static PR_FORCE_INLINE V16 shiftRightByI16(V16 a, uint32_t count) { return shiftRightBy<int16_t>(a, count); }
    static PR_FORCE_INLINE V16 shiftRightByU16(V16 a, uint32_t count) { return shiftRightBy<uint16_t>(a, count); }
    static PR_FORCE_INLINE V32 shiftRightByI32(V32 a, uint32_t count) { return shiftRightBy<int32_t>(a, count); }
    static PR_FORCE_INLINE V32 shiftRightByU32(V32 a, uint32_t count) { return shiftRightBy<uint32_t>(a, count); }

    // (a + 2^(count - 1)) >> count in a wider type, which does not overflow.
    template <typename Lane, typename V>
    static PR_FORCE_INLINE V shiftRightRoundBy(V a, uint32_t count) {
        if (count == 0)
            return a;
        return map<Lane>(a, [count](Lane x) { return Lane((int64_t(x) + (int64_t(1) << (count - 1))) >> count); });
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundI16(V16 a) {
        return shiftRightRoundBy<int16_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 shiftRightRoundU16(V16 a) {
        return shiftRightRoundBy<uint16_t>(a, N);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V32 shiftRightRoundI32(V32 a) {
        return shiftRightRoundBy<int32_t>(a, N);
    }

    static PR_FORCE_INLINE V16 shiftRightRoundByI16(V16 a, uint32_t count) {
        return shiftRightRoundBy<int16_t>(a, count);
    }
    static PR_FORCE_INLINE V32 shiftRightRoundByI32(V32 a, uint32_t count) {
        return shiftRightRoundBy<int32_t>(a, count);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Widening and narrowing

    // The low or high half of `a`'s lanes, read as `From`, each widened to `To`.
    template <typename From, typename To, typename V, typename W>
    static PR_FORCE_INLINE W widen(V a, uint32_t half) {
        const Lanes<From> x = lanesOf<From>(a);
        Lanes<To> out;
        for (uint32_t i = 0; i < 16 / sizeof(To); ++i)
            out.lanes[i] = To(x.lanes[half * (16 / sizeof(To)) + i]);
        return vectorOf<W>(out);
    }

    static PR_FORCE_INLINE V16 widenLowU8(V8 a) { return widen<uint8_t, uint16_t, V8, V16>(a, 0); }
    static PR_FORCE_INLINE V16 widenHighU8(V8 a) { return widen<uint8_t, uint16_t, V8, V16>(a, 1); }
    static PR_FORCE_INLINE V16 widenLowI8(V8 a) { return widen<int8_t, int16_t, V8, V16>(a, 0); }
    static PR_FORCE_INLINE V16 widenHighI8(V8 a) { return widen<int8_t, int16_t, V8, V16>(a, 1); }
    static PR_FORCE_INLINE V32 widenLowU16(V16 a) { return widen<uint16_t, uint32_t, V16, V32>(a, 0); }
    static PR_FORCE_INLINE V32 widenHighU16(V16 a) { return widen<uint16_t, uint32_t, V16, V32>(a, 1); }
    static PR_FORCE_INLINE V32 widenLowI16(V16 a) { return widen<int16_t, int32_t, V16, V32>(a, 0); }
    static PR_FORCE_INLINE V32 widenHighI16(V16 a) { return widen<int16_t, int32_t, V16, V32>(a, 1); }

    // The lanes of `low` then of `high`, read as `From`, each narrowed to `To` by `fn`.
    template <typename From, typename To, typename V, typename W, typename Fn>
    static PR_FORCE_INLINE W narrow(V low, V high, Fn fn) {
        const Lanes<From> x = lanesOf<From>(low);
        const Lanes<From> y = lanesOf<From>(high);
        constexpr uint32_t kHalf = 16 / sizeof(From);
        Lanes<To> out;
        for (uint32_t i = 0; i < kHalf; ++i) {
            out.lanes[i] = To(fn(x.lanes[i]));
            out.lanes[kHalf + i] = To(fn(y.lanes[i]));
        }
        return vectorOf<W>(out);
    }

    static PR_FORCE_INLINE V8 narrowSatI16ToU8(V16 low, V16 high) {
        return narrow<int16_t, uint8_t, V16, V8>(low, high, [](int16_t x) { return saturate<uint8_t>(x); });
    }

    static PR_FORCE_INLINE V8 narrowSatI16ToI8(V16 low, V16 high) {
        return narrow<int16_t, int8_t, V16, V8>(low, high, [](int16_t x) { return saturate<int8_t>(x); });
    }

    static PR_FORCE_INLINE V16 narrowSatI32ToI16(V32 low, V32 high) {
        return narrow<int32_t, int16_t, V32, V16>(low, high, [](int32_t x) { return saturate<int16_t>(x); });
    }

    static PR_FORCE_INLINE V16 narrowSatI32ToU16(V32 low, V32 high) {
        return narrow<int32_t, uint16_t, V32, V16>(low, high, [](int32_t x) { return saturate<uint16_t>(x); });
    }

    static PR_FORCE_INLINE V8 narrowTrunc16(V16 low, V16 high) {
        return narrow<uint16_t, uint8_t, V16, V8>(low, high, [](uint16_t x) { return x; });
    }

    static PR_FORCE_INLINE V16 narrowTrunc32(V32 low, V32 high) {
        return narrow<uint32_t, uint16_t, V32, V16>(low, high, [](uint32_t x) { return x; });
    }

    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundI32ToI16(V32 low, V32 high) {
        return narrowSatI32ToI16(shiftRightRoundI32<N>(low), shiftRightRoundI32<N>(high));
    }

    // The rounding narrow, which is exact everywhere.
    template <int32_t N>
    static PR_FORCE_INLINE V16 narrowRoundInRangeI32ToI16(V32 low, V32 high) {
        return narrowRoundI32ToI16<N>(low, high);
    }

    template <int32_t N>
    static PR_FORCE_INLINE V8 narrowRoundI16ToU8(V16 low, V16 high) {
        return narrowSatI16ToU8(shiftRightRoundI16<N>(low), shiftRightRoundI16<N>(high));
    }

    static PR_FORCE_INLINE V16 pairSumsU8(V8 a) {
        Lanes<uint16_t> out;
        for (uint32_t i = 0; i < 8; ++i)
            out.lanes[i] = uint16_t(a.lanes[2 * i] + a.lanes[2 * i + 1]);
        return vectorOf<V16>(out);
    }

    static PR_FORCE_INLINE V32 pairSumsI16(V16 a) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i)
            out.lanes[i] = int32_t(a.lanes[2 * i]) + a.lanes[2 * i + 1];
        return out;
    }

    // The products of the pairs of lanes, as 32 bits, summed by adjacent pairs, wrapped to 32 bits.
    static PR_FORCE_INLINE V32 dotI16(V16 a, V16 b) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t sum = uint32_t(int32_t(a.lanes[2 * i]) * b.lanes[2 * i]) +
                uint32_t(int32_t(a.lanes[2 * i + 1]) * b.lanes[2 * i + 1]);
            out.lanes[i] = int32_t(sum);
        }
        return out;
    }

    // a * c + b * d of four lanes from `first`, as 32 bits, wrapped to 32 bits.
    static PR_FORCE_INLINE V32 multiplyAdd(V16 a, V16 c, V16 b, V16 d, uint32_t first) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t k = first + i;
            out.lanes[i] =
                int32_t(uint32_t(int32_t(a.lanes[k]) * c.lanes[k]) + uint32_t(int32_t(b.lanes[k]) * d.lanes[k]));
        }
        return out;
    }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, V16 c, V16 b, V16 d) { return multiplyAdd(a, c, b, d, 0); }
    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, V16 c, V16 b, V16 d) { return multiplyAdd(a, c, b, d, 4); }

    static PR_FORCE_INLINE V32 multiplyAddLowI16(V16 a, int16_t c, V16 b, int16_t d) {
        return multiplyAdd(a, splat16(c), b, splat16(d), 0);
    }

    static PR_FORCE_INLINE V32 multiplyAddHighI16(V16 a, int16_t c, V16 b, int16_t d) {
        return multiplyAdd(a, splat16(c), b, splat16(d), 4);
    }

    static PR_FORCE_INLINE V32 multiplyAccumulateLowI16(V32 acc, V16 a, V16 b) {
        return add32(acc, multiplyAdd(a, b, a, splat16(0), 0));
    }
    static PR_FORCE_INLINE V32 multiplyAccumulateHighI16(V32 acc, V16 a, V16 b) {
        return add32(acc, multiplyAdd(a, b, a, splat16(0), 4));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Comparisons, masks and sums

    template <typename Lane, typename V>
    static PR_FORCE_INLINE V equalOf(V a, V b) {
        return map<Lane>(a, b, [](Lane x, Lane y) { return mask<Lane>(x == y); });
    }

    template <typename Lane, typename V>
    static PR_FORCE_INLINE V lessThanOf(V a, V b) {
        return map<Lane>(a, b, [](Lane x, Lane y) { return mask<Lane>(x < y); });
    }

    static PR_FORCE_INLINE V8 equal8(V8 a, V8 b) { return equalOf<uint8_t>(a, b); }
    static PR_FORCE_INLINE V16 equal16(V16 a, V16 b) { return equalOf<uint16_t>(a, b); }
    static PR_FORCE_INLINE V32 equal32(V32 a, V32 b) { return equalOf<uint32_t>(a, b); }
    static PR_FORCE_INLINE V8 lessThanI8(V8 a, V8 b) { return lessThanOf<int8_t>(a, b); }
    static PR_FORCE_INLINE V8 lessThanU8(V8 a, V8 b) { return lessThanOf<uint8_t>(a, b); }
    static PR_FORCE_INLINE V16 lessThanI16(V16 a, V16 b) { return lessThanOf<int16_t>(a, b); }
    static PR_FORCE_INLINE V16 lessThanU16(V16 a, V16 b) { return lessThanOf<uint16_t>(a, b); }
    static PR_FORCE_INLINE V32 lessThanI32(V32 a, V32 b) { return lessThanOf<int32_t>(a, b); }
    static PR_FORCE_INLINE V32 lessThanU32(V32 a, V32 b) { return lessThanOf<uint32_t>(a, b); }

    static PR_FORCE_INLINE V32 equalF32(VF32 a, VF32 b) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i)
            out.lanes[i] = mask<int32_t>(a.lanes[i] == b.lanes[i]);
        return out;
    }

    static PR_FORCE_INLINE V32 lessThanF32(VF32 a, VF32 b) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i)
            out.lanes[i] = mask<int32_t>(a.lanes[i] < b.lanes[i]);
        return out;
    }

    static PR_FORCE_INLINE V8 select8(V8 mask, V8 a, V8 b) { return or8(and8(mask, a), andNot8(b, mask)); }

    static PR_FORCE_INLINE bool any8(V8 a) {
        bool any = false;
        for (uint8_t lane : a.lanes)
            any |= lane != 0;
        return any;
    }

    static PR_FORCE_INLINE bool all8(V8 a) {
        bool all = true;
        for (uint8_t lane : a.lanes)
            all &= lane != 0;
        return all;
    }

    static PR_FORCE_INLINE uint32_t bitMask8(V8 a) {
        uint32_t bits = 0;
        for (uint32_t i = 0; i < 16; ++i)
            bits |= uint32_t(a.lanes[i] >> 7) << i;
        return bits;
    }

    static PR_FORCE_INLINE uint32_t sumU8(V8 a) {
        uint32_t sum = 0;
        for (uint8_t lane : a.lanes)
            sum += lane;
        return sum;
    }

    static PR_FORCE_INLINE int32_t sumI16(V16 a) {
        int32_t sum = 0;
        for (int16_t lane : a.lanes)
            sum += lane;
        return sum;
    }

    static PR_FORCE_INLINE int32_t sum32(V32 a) {
        uint32_t sum = 0;
        for (int32_t lane : a.lanes)
            sum += uint32_t(lane);
        return int32_t(sum);
    }

    static PR_FORCE_INLINE float sumF32(VF32 a) { return (a.lanes[0] + a.lanes[2]) + (a.lanes[1] + a.lanes[3]); }

    // -----------------------------------------------------------------------------------------------------------------
    // Floats

    // Each operation rounds on its own: a lane's sum of products is never one fused operation.
    static PR_FORCE_INLINE VF32 addF32(VF32 a, VF32 b) { return map<float>(a, b, [](float x, float y) {
        return x + y; });
    }
    static PR_FORCE_INLINE VF32 subF32(VF32 a, VF32 b) { return map<float>(a, b, [](float x, float y) {
        return x - y; });
    }
    static PR_FORCE_INLINE VF32 mulF32(VF32 a, VF32 b) { return map<float>(a, b, [](float x, float y) {
        return x * y; });
    }
    static PR_FORCE_INLINE VF32 divF32(VF32 a, VF32 b) { return map<float>(a, b, [](float x, float y) {
        return x / y; });
    }
    static PR_FORCE_INLINE VF32 minF32(VF32 a, VF32 b) { return map<float>(a, b, [](float x, float y) {
        return x < y ? x : y; });
    }
    static PR_FORCE_INLINE VF32 maxF32(VF32 a, VF32 b) { return map<float>(a, b, [](float x, float y) {
        return x > y ? x : y; });
    }
    static PR_FORCE_INLINE VF32 sqrtF32(VF32 a) { return map<float>(a, [](float x) { return prF32Sqrt(x); }); }
    static PR_FORCE_INLINE VF32 floorF32(VF32 a) { return map<float>(a, [](float x) { return prF32Floor(x); }); }

    static PR_FORCE_INLINE VF32 convertI32ToF32(V32 a) {
        VF32 out;
        for (uint32_t i = 0; i < 4; ++i)
            out.lanes[i] = float(a.lanes[i]);
        return out;
    }

    static PR_FORCE_INLINE V32 truncateF32ToI32(VF32 a) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i)
            out.lanes[i] = int32_t(a.lanes[i]);
        return out;
    }

    // Rounds half to even, as the default rounding of the instructions does. A float's fraction past its floor is
    // exact.
    static PR_FORCE_INLINE V32 roundF32ToI32(VF32 a) {
        V32 out;
        for (uint32_t i = 0; i < 4; ++i) {
            const float floor = prF32Floor(a.lanes[i]);
            const float fraction = a.lanes[i] - floor;
            int32_t rounded = int32_t(floor);
            if (fraction > 0.5f || (fraction == 0.5f && (rounded & 1) != 0))
                ++rounded;
            out.lanes[i] = rounded;
        }
        return out;
    }
};

} // namespace pr

PR_ASSUME_NONNULL_END

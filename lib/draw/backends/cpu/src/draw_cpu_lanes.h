// The working form of colors in the CPU executor: premultiplied RGBA in planes of lanes, sixteen pixels to a chunk, in
// one of two forms that the same code computes in, and the arithmetic that its stages share.
//
// Lowp holds each channel in 16-bit lanes as 255ths, within [0, 255] between stages and up to 510 within one, which the
// 8-bit surfaces that it serves clip as they store. Its products round as an 8-bit surface does: x * y / 255, rounded
// to the nearest. Highp holds floats, unclamped, for half-float surfaces and for what lowp cannot hold: colors outside
// [0, 1], blend modes, and compositing in linear light.
//
// A stage written once over a form `L` names its vectors L::V and its operations L::mul, L::inv and so on, and is
// instantiated for both.

#pragma once

#include "pr/base.h"
#include "pr/mem.h"
#include "pr/pixels.h"
#include "pr/simd.h"
#include "pr/type_traits.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most pixels that one span of shading or compositing covers, and the pixels of a chunk, which a stage computes at
// once.
constexpr uint32_t kDrawCpuSpan = 256;
constexpr uint32_t kDrawCpuChunk = 16;

// Sixteen floats, as two vectors of eight.
struct DrawCpuF32x16 {
    F32x8 lo;
    F32x8 hi;
};

// Each lane's sum, difference and product.
PR_FORCE_INLINE DrawCpuF32x16 operator+(DrawCpuF32x16 a, DrawCpuF32x16 b) {
    return {a.lo + b.lo, a.hi + b.hi};
}
PR_FORCE_INLINE DrawCpuF32x16 operator-(DrawCpuF32x16 a, DrawCpuF32x16 b) {
    return {a.lo - b.lo, a.hi - b.hi};
}
PR_FORCE_INLINE DrawCpuF32x16 operator*(DrawCpuF32x16 a, DrawCpuF32x16 b) {
    return {a.lo * b.lo, a.hi * b.hi};
}

// ---------------------------------------------------------------------------------------------------------------------
// Arithmetic of floats in lanes

// 2 to the power of each lane, within a few units in the last place, for lanes past -126 and below 128.
PR_FORCE_INLINE F32x8 drawCpuExp2(F32x8 x) {
    x = min(max(x, F32x8::splat(-126)), F32x8::splat(127));
    const I32x8 whole = I32x8::fromRounded(x);
    const F32x8 f = x - F32x8::from(whole);
    // 2^f for f in [-1/2, 1/2], by its series in f ln 2 to the seventh term.
    F32x8 p = F32x8::splat(1.5403530e-4f);
    p = p * f + F32x8::splat(1.3333558e-3f);
    p = p * f + F32x8::splat(9.6181291e-3f);
    p = p * f + F32x8::splat(5.5504109e-2f);
    p = p * f + F32x8::splat(2.4022651e-1f);
    p = p * f + F32x8::splat(6.9314718e-1f);
    p = p * f + F32x8::splat(1);
    return p * reinterpret<float>(shiftLeft<23>(whole + I32x8::splat(127)));
}

// The base-2 logarithm of each positive, finite lane.
PR_FORCE_INLINE F32x8 drawCpuLog2(F32x8 x) {
    const I32x8 bits = reinterpret<int32_t>(x);
    // x = m 2^e with m in [sqrt(1/2), sqrt(2)).
    const I32x8 shifted = bits - I32x8::splat(0x3F3504F3);
    const I32x8 e = shiftRight<23>(shifted);
    const F32x8 m = reinterpret<float>(bits - shiftLeft<23>(e));
    // ln m = 2 atanh(s), s = (m - 1) / (m + 1), by its series to s^9.
    const F32x8 s = (m - F32x8::splat(1)) / (m + F32x8::splat(1));
    const F32x8 s2 = s * s;
    F32x8 p = F32x8::splat(2.0f / 9);
    p = p * s2 + F32x8::splat(2.0f / 7);
    p = p * s2 + F32x8::splat(2.0f / 5);
    p = p * s2 + F32x8::splat(2.0f / 3);
    p = p * s2 + F32x8::splat(2);
    return F32x8::from(e) + p * s * F32x8::splat(1.4426950f);
}

// Each lane of `x` to the power `y`, zero where `x` is not positive.
PR_FORCE_INLINE F32x8 drawCpuPow(F32x8 x, F32x8 y) {
    const I32x8 positive = greaterThan(x, F32x8::splat(0));
    const F32x8 safe = select(positive, x, F32x8::splat(1));
    return select(positive, drawCpuExp2(y * drawCpuLog2(safe)), F32x8::splat(0));
}

// The error function of each lane, within 5e-4 (Abramowitz and Stegun 7.1.27).
PR_FORCE_INLINE F32x8 drawCpuErf(F32x8 x) {
    const F32x8 a = min(abs(x), F32x8::splat(8));
    F32x8 t = a * F32x8::splat(0.078108f) + F32x8::splat(0.000972f);
    t = t * a + F32x8::splat(0.230389f);
    t = t * a + F32x8::splat(0.278393f);
    t = t * a + F32x8::splat(1);
    t = t * t;
    const F32x8 e = F32x8::splat(1) - F32x8::splat(1) / (t * t);
    return select(lessThan(x, F32x8::splat(0)), -e, e);
}

// Each lane of sRGB's encoding as linear light, and of linear light as sRGB's encoding, symmetric about zero, as
// prColorTransferDecode and prColorTransferEncode convert them.
PR_FORCE_INLINE F32x8 drawCpuDecodeSrgb(F32x8 v) {
    const F32x8 m = abs(v);
    const F32x8 curve = drawCpuPow((m + F32x8::splat(0.055f)) * F32x8::splat(1 / 1.055f), F32x8::splat(2.4f));
    const F32x8 linear = select(greaterThan(m, F32x8::splat(0.04045f)), curve, m * F32x8::splat(1 / 12.92f));
    return select(lessThan(v, F32x8::splat(0)), -linear, linear);
}
PR_FORCE_INLINE F32x8 drawCpuEncodeSrgb(F32x8 v) {
    const F32x8 m = abs(v);
    const F32x8 curve = F32x8::splat(1.055f) * drawCpuPow(m, F32x8::splat(1 / 2.4f)) - F32x8::splat(0.055f);
    const F32x8 encoded = select(greaterThan(m, F32x8::splat(0.0031308f)), curve, m * F32x8::splat(12.92f));
    return select(lessThan(v, F32x8::splat(0)), -encoded, encoded);
}

// ---------------------------------------------------------------------------------------------------------------------
// The forms

// 255ths in 16-bit lanes.
struct DrawCpuLowp {
    using Scalar = uint16_t;
    using V = U16x16;

    static PR_FORCE_INLINE V splat(Scalar value) { return V::splat(value); }
    static PR_FORCE_INLINE V zero() { return V::splat(0); }
    static PR_FORCE_INLINE V one() { return V::splat(255); }
    static PR_FORCE_INLINE V load(const Scalar* p) { return V::load(p); }
    static PR_FORCE_INLINE void store(Scalar* p, V v) { v.store(p); }

    // x * y / 255 rounded, exactly, for x * y up to 255 * 255.
    static PR_FORCE_INLINE V mul(V a, V b) { return multiplyHigh(a * b + V::splat(128), V::splat(257)); }
    static PR_FORCE_INLINE V inv(V a) { return V::splat(255) - a; }
    static PR_FORCE_INLINE V least(V a, V b) { return min(a, b); }
    static PR_FORCE_INLINE V most(V a, V b) { return max(a, b); }

    // The lanes of `a` where the byte lanes of `mask` are all ones, else of `b`.
    static PR_FORCE_INLINE V choose(U8x16 mask, V a, V b) {
        const I16x16 wide = asSigned(fromBytes(mask));
        return select(greaterThan(wide, I16x16::splat(0)), a, b);
    }

    // The bytes of 8-bit channels as 255ths, and 255ths as bytes, each clipped to [0, 255].
    static PR_FORCE_INLINE V fromBytes(U8x16 b) { return V::fromBlocks(b.widenLow(), b.widenHigh()); }
    static PR_FORCE_INLINE U8x16 toBytes(V v) {
        return U8x16::fromSaturated(asSigned(v.lowBlock()), asSigned(v.highBlock()));
    }

    // A value of [0, 1] in 255ths, rounded half up, and floats clipped to [0, 1] in 255ths.
    static PR_FORCE_INLINE Scalar fromUnit(float v) { return Scalar(v * 255 + 0.5f); }
    static PR_FORCE_INLINE V fromFloats(DrawCpuF32x16 f) {
        auto half = [](F32x8 v) {
            v = min(max(v, F32x8::splat(0)), F32x8::splat(1)) * F32x8::splat(255) + F32x8::splat(0.5f);
            I32x8 i = I32x8::fromTruncated(v);
            return asUnsigned(I16x8::fromSaturated(i.lowBlock(), i.highBlock()));
        };
        return V::fromBlocks(half(f.lo), half(f.hi));
    }
    static PR_FORCE_INLINE DrawCpuF32x16 toFloats(V v) {
        const F32x8 scale = F32x8::splat(1.0f / 255);
        auto floats = [&](U16x8 h) {
            return F32x8::fromBlocks(F32x4::from(asSigned(h.widenLow())), F32x4::from(asSigned(h.widenHigh())));
        };
        return {floats(v.lowBlock()) * scale, floats(v.highBlock()) * scale};
    }
};

// Floats, unclamped.
struct DrawCpuHighp {
    using Scalar = float;
    using V = DrawCpuF32x16;

    static PR_FORCE_INLINE V splat(Scalar value) { return {F32x8::splat(value), F32x8::splat(value)}; }
    static PR_FORCE_INLINE V zero() { return splat(0); }
    static PR_FORCE_INLINE V one() { return splat(1); }
    static PR_FORCE_INLINE V load(const Scalar* p) { return {F32x8::load(p), F32x8::load(p + 8)}; }
    static PR_FORCE_INLINE void store(Scalar* p, V v) {
        v.lo.store(p);
        v.hi.store(p + 8);
    }

    static PR_FORCE_INLINE V mul(V a, V b) { return a * b; }
    static PR_FORCE_INLINE V inv(V a) { return one() - a; }
    static PR_FORCE_INLINE V least(V a, V b) { return {min(a.lo, b.lo), min(a.hi, b.hi)}; }
    static PR_FORCE_INLINE V most(V a, V b) { return {max(a.lo, b.lo), max(a.hi, b.hi)}; }

    static PR_FORCE_INLINE V choose(U8x16 mask, V a, V b) {
        const I16x16 wide = asSigned(DrawCpuLowp::fromBytes(mask));
        const I32x8 lo = I32x8::fromBlocks(wide.lowBlock().widenLow(), wide.lowBlock().widenHigh());
        const I32x8 hi = I32x8::fromBlocks(wide.highBlock().widenLow(), wide.highBlock().widenHigh());
        return {select(greaterThan(lo, I32x8::splat(0)), a.lo, b.lo), select(greaterThan(hi, I32x8::splat(0)), a.hi, b.hi)};
    }

    static PR_FORCE_INLINE V fromBytes(U8x16 b) { return DrawCpuLowp::toFloats(DrawCpuLowp::fromBytes(b)); }
    static PR_FORCE_INLINE U8x16 toBytes(V v) { return DrawCpuLowp::toBytes(DrawCpuLowp::fromFloats(v)); }

    static PR_FORCE_INLINE Scalar fromUnit(float v) { return v; }
    static PR_FORCE_INLINE V fromFloats(DrawCpuF32x16 f) { return f; }
    static PR_FORCE_INLINE DrawCpuF32x16 toFloats(V v) { return v; }
};

// A span of colors in a form: each channel's plane, R, G, B and A, premultiplied. Its planes hold a chunk more than a
// span, so a stage may compute a whole chunk from any pixel of a span.
template <typename L>
struct DrawCpuColors {
    alignas(32) typename L::Scalar planes[4][kDrawCpuSpan + kDrawCpuChunk];
};

// Weights of [0, 1] in a form: as floats in highp, and in lowp as 256ths, which lerp in lowp reads.
template <typename L>
PR_FORCE_INLINE typename L::V drawCpuWeights(DrawCpuF32x16 w) {
    if constexpr (isSame<L, DrawCpuLowp>) {
        auto half = [](F32x8 f) {
            I32x8 i = I32x8::fromTruncated(f * F32x8::splat(256) + F32x8::splat(0.5f));
            return asUnsigned(I16x8::fromSaturated(i.lowBlock(), i.highBlock()));
        };
        return U16x16::fromBlocks(half(w.lo), half(w.hi));
    } else {
        return w;
    }
}

// a + (b - a) w, by weights of drawCpuWeights.
template <typename L>
PR_FORCE_INLINE typename L::V drawCpuLerp(typename L::V a, typename L::V b, typename L::V w) {
    if constexpr (isSame<L, DrawCpuLowp>) {
        const U16x16 k = U16x16::splat(256);
        return shiftRight<8>(a * (k - w) + b * w + U16x16::splat(128));
    } else {
        return a + (b - a) * w;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Pixels in memory

// Returns the floats of eight half floats, infinities and NaN included.
PR_FORCE_INLINE F32x8 drawCpuFromHalves(U16x8 halves) {
    auto four = [](U32x4 widened) {
        const I32x4 h = asSigned(widened);
        const I32x4 magnitude = h & I32x4::splat(0x7FFF);
        // The magnitude's bits moved into a float's place read as the value over 2^112, subnormals included.
        const I32x4 bits = shiftLeft<13>(magnitude);
        F32x4 f = reinterpret<float>(bits) * F32x4::splat(0x1p112f);
        const F32x4 special = reinterpret<float>(bits | I32x4::splat(0x7F800000));
        f = select(greaterThan(magnitude, I32x4::splat(0x7BFF)), special, f);
        return reinterpret<float>(reinterpret<int32_t>(f) | shiftLeft<16>(h & I32x4::splat(0x8000)));
    };
    return F32x8::fromBlocks(four(halves.widenLow()), four(halves.widenHigh()));
}

// Returns eight floats as half floats, rounded to the nearest with ties to even: past the largest half, infinity, and
// NaN as NaN.
PR_FORCE_INLINE U16x8 drawCpuToHalves(F32x8 floats) {
    auto four = [](F32x4 f) {
        I32x4 bits = reinterpret<int32_t>(f);
        const I32x4 sign = bits & I32x4::splat(int32_t(0x80000000u));
        bits = bits ^ sign;
        // Past the largest half: infinity, or NaN for NaN.
        const I32x4 nan = greaterThan(bits, I32x4::splat(0x7F800000));
        const I32x4 large = select(nan, I32x4::splat(0x7E00), I32x4::splat(0x7C00));
        // Below the smallest normal half: the sum with one half rounds the float's bits into a subnormal's.
        const F32x4 magic = F32x4::splat(0.5f);
        const I32x4 small = reinterpret<int32_t>(reinterpret<float>(bits) + magic) - reinterpret<int32_t>(magic);
        // Between: the exponent rebiased, and the mantissa rounded to nearest, ties to even.
        const I32x4 odd = shiftRight<13>(bits) & I32x4::splat(1);
        const I32x4 normal = shiftRight<13>(bits + I32x4::splat(int32_t((15u - 127u) << 23) + 0xFFF) + odd);
        I32x4 half = select(lessThan(bits, I32x4::splat(113 << 23)), small, normal);
        half = select(greaterThan(bits, I32x4::splat((143 << 23) - 1)), large, half);
        return half | (shiftRight<16>(sign) & I32x4::splat(0x8000));
    };
    return U16x8::fromTruncated(four(floats.lowBlock()), four(floats.highBlock()));
}

// Loads sixteen pixels of four half floats, each channel in its own vector.
PR_FORCE_INLINE void drawCpuLoadHalves(const uint8_t* p, DrawCpuF32x16 (&out)[4]) {
    F32x8 channels[2][4];
    for (uint32_t h = 0; h < 2; ++h) {
        const uint16_t* at = reinterpret_cast<const uint16_t*>(p) + h * 32;
        U16x8 v[4];
        for (uint32_t k = 0; k < 4; ++k)
            v[k] = U16x8::load(at + k * 8);
        // Each vector holds two pixels: even lanes are red and blue, odd lanes green and alpha.
        const U16x8 even0 = unzipEven(v[0], v[1]);
        const U16x8 odd0 = unzipOdd(v[0], v[1]);
        const U16x8 even1 = unzipEven(v[2], v[3]);
        const U16x8 odd1 = unzipOdd(v[2], v[3]);
        channels[h][0] = drawCpuFromHalves(unzipEven(even0, even1));
        channels[h][1] = drawCpuFromHalves(unzipEven(odd0, odd1));
        channels[h][2] = drawCpuFromHalves(unzipOdd(even0, even1));
        channels[h][3] = drawCpuFromHalves(unzipOdd(odd0, odd1));
    }
    for (uint32_t k = 0; k < 4; ++k)
        out[k] = DrawCpuF32x16{channels[0][k], channels[1][k]};
}

// Stores sixteen pixels of four half floats from each channel's vector.
PR_FORCE_INLINE void drawCpuStoreHalves(uint8_t* p, const DrawCpuF32x16 (&in)[4]) {
    for (uint32_t h = 0; h < 2; ++h) {
        U16x8 c[4];
        for (uint32_t k = 0; k < 4; ++k)
            c[k] = drawCpuToHalves(h == 0 ? in[k].lo : in[k].hi);
        // Red with green and blue with alpha, as pairs of 32 bits, then the pairs of each pixel side by side.
        const U32x4 rg[2] = {reinterpret<uint32_t>(zipLow(c[0], c[1])), reinterpret<uint32_t>(zipHigh(c[0], c[1]))};
        const U32x4 ba[2] = {reinterpret<uint32_t>(zipLow(c[2], c[3])), reinterpret<uint32_t>(zipHigh(c[2], c[3]))};
        uint16_t* at = reinterpret_cast<uint16_t*>(p) + h * 32;
        for (uint32_t k = 0; k < 2; ++k) {
            reinterpret<uint16_t>(zipLow(rg[k], ba[k])).store(at + k * 16);
            reinterpret<uint16_t>(zipHigh(rg[k], ba[k])).store(at + k * 16 + 8);
        }
    }
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

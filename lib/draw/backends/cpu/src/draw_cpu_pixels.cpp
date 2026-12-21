// Pixels for the CPU executor: formats, the view reader and the compositor, a chunk of sixteen pixels at a time.

#include "draw/backends/cpu/src/draw_cpu_pixels.h"

#include "pr/float.h"
#include "pr/float16.h"
#include "pr/mem.h"

namespace pr_impl {
namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Formats

template <PrPixelFormat F>
struct FormatOf {
    static constexpr PrPixelFormat kFormat = F;
    static constexpr uint32_t kBytes = F == PrPixelFormat_RgbaF16 ? 8 : F == PrPixelFormat_R8 ? 1 : 4;
};

// Calls `fn` with the FormatOf a format of the executor's surfaces, so that each loop is compiled for each format.
template <typename Fn>
PR_FORCE_INLINE void withFormat(PrPixelFormat format, Fn fn) {
    switch (format) {
        case PrPixelFormat_Rgba8: fn(FormatOf<PrPixelFormat_Rgba8>{}); return;
        case PrPixelFormat_Bgra8: fn(FormatOf<PrPixelFormat_Bgra8>{}); return;
        case PrPixelFormat_R8: fn(FormatOf<PrPixelFormat_R8>{}); return;
        case PrPixelFormat_RgbaF16: fn(FormatOf<PrPixelFormat_RgbaF16>{}); return;
        case PrPixelFormat_RF32: fn(FormatOf<PrPixelFormat_RF32>{}); return;
        default: return;
    }
}

// Loads and stores a chunk of pixels of format F in a form. 8-bit channels store clipped to [0, 1]; half and single
// floats load clipped to [0, 1] in lowp, as an 8-bit surface reads a source, and store only from highp.
template <typename L, PrPixelFormat F>
struct Io {
    using V = typename L::V;

    static PR_FORCE_INLINE void load(const uint8_t* p, V (&out)[4]) {
        if constexpr (F == PrPixelFormat_Rgba8 || F == PrPixelFormat_Bgra8) {
            U8x16 channels[4];
            loadInterleaved<4>(p, channels);
            constexpr bool bgra = F == PrPixelFormat_Bgra8;
            out[0] = L::fromBytes(channels[bgra ? 2 : 0]);
            out[1] = L::fromBytes(channels[1]);
            out[2] = L::fromBytes(channels[bgra ? 0 : 2]);
            out[3] = L::fromBytes(channels[3]);
        } else if constexpr (F == PrPixelFormat_R8) {
            out[0] = out[1] = out[2] = L::zero();
            out[3] = L::fromBytes(U8x16::load(p));
        } else if constexpr (F == PrPixelFormat_RgbaF16) {
            DrawCpuF32x16 floats[4];
            drawCpuLoadHalves(p, floats);
            for (uint32_t k = 0; k < 4; ++k)
                out[k] = L::fromFloats(floats[k]);
        } else {
            const float* f = reinterpret_cast<const float*>(p);
            out[0] = out[1] = out[2] = L::zero();
            out[3] = L::fromFloats(DrawCpuF32x16{F32x8::load(f), F32x8::load(f + 8)});
        }
    }

    static PR_FORCE_INLINE void store(uint8_t* p, const V (&in)[4]) {
        if constexpr (F == PrPixelFormat_Rgba8 || F == PrPixelFormat_Bgra8) {
            constexpr bool bgra = F == PrPixelFormat_Bgra8;
            const U8x16 channels[4] = {
                L::toBytes(in[bgra ? 2 : 0]), L::toBytes(in[1]), L::toBytes(in[bgra ? 0 : 2]), L::toBytes(in[3]),
            };
            storeInterleaved<4>(p, channels);
        } else if constexpr (F == PrPixelFormat_R8) {
            L::toBytes(in[3]).store(p);
        } else if constexpr (isSame<L, DrawCpuHighp> && F == PrPixelFormat_RgbaF16) {
            drawCpuStoreHalves(p, in);
        } else if constexpr (isSame<L, DrawCpuHighp>) {
            float* f = reinterpret_cast<float*>(p);
            in[3].lo.store(f);
            in[3].hi.store(f + 8);
        }
    }
};

// Calls `fn` with the chunk of `n` pixels at `p`, of `bytes` each: in place where `room` pixels from `p` hold a whole
// chunk, or else staged, so that a chunk past the end of a row of the host's pixels reads and writes none past it.
template <typename Fn>
PR_FORCE_INLINE void atChunk(uint8_t* p, uint32_t n, uint32_t room, uint32_t bytes, Fn fn) {
    if (room >= kDrawCpuChunk) {
        fn(p);
        return;
    }
    alignas(32) uint8_t staged[kDrawCpuChunk * 8] = {};
    prMemCopy(staged, p, size_t(n) * bytes);
    fn(staged);
    prMemCopy(p, staged, size_t(n) * bytes);
}

// The lanes below `n` of a chunk, as a mask of bytes.
PR_FORCE_INLINE U8x16 lanesBelow(uint32_t n) {
    static const uint8_t kLanes[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    return asUnsigned(lessThan(U8x16::load(kLanes), U8x16::splat(uint8_t(n))));
}

// ---------------------------------------------------------------------------------------------------------------------
// Blending, eight pixels at a time in floats

struct Px {
    F32x8 c[4];
};

PR_FORCE_INLINE F32x8 one8() {
    return F32x8::splat(1);
}

F32x8 blendChannel(PrDrawBlendMode mode, F32x8 b, F32x8 s) {
    const F32x8 one = one8();
    const F32x8 zero = F32x8::splat(0);
    const F32x8 half = F32x8::splat(0.5f);
    switch (mode) {
        case PrDrawBlendMode_Multiply:
            return b * s;
        case PrDrawBlendMode_Screen:
            return b + s - b * s;
        case PrDrawBlendMode_Overlay: {
            const F32x8 t = b + b - one;
            return select(greaterThan(b, half), s + t - s * t, s * (b + b));
        }
        case PrDrawBlendMode_Darken:
            return min(b, s);
        case PrDrawBlendMode_Lighten:
            return max(b, s);
        case PrDrawBlendMode_ColorDodge: {
            const F32x8 dodge = min(one, b / (one - s));
            const F32x8 r = select(lessThan(s, one), dodge, one);
            return select(greaterThan(b, zero), r, zero);
        }
        case PrDrawBlendMode_ColorBurn: {
            const F32x8 burn = one - min(one, (one - b) / s);
            const F32x8 r = select(greaterThan(s, zero), burn, zero);
            return select(lessThan(b, one), r, one);
        }
        case PrDrawBlendMode_HardLight: {
            const F32x8 t = s + s - one;
            return select(greaterThan(s, half), b + t - b * t, b * (s + s));
        }
        case PrDrawBlendMode_SoftLight: {
            const F32x8 low = b - (one - s - s) * b * (one - b);
            const F32x8 d = select(greaterThan(b, F32x8::splat(0.25f)), sqrt(max(b, zero)),
                ((F32x8::splat(16) * b - F32x8::splat(12)) * b + F32x8::splat(4)) * b);
            const F32x8 high = b + (s + s - one) * (d - b);
            return select(greaterThan(s, half), high, low);
        }
        case PrDrawBlendMode_Difference:
            return abs(b - s);
        case PrDrawBlendMode_Exclusion:
            return b + s - F32x8::splat(2) * b * s;
        case PrDrawBlendMode_HardMix:
            return select(lessThan(b + s, one), zero, one);
        default:
            return s;
    }
}

PR_FORCE_INLINE F32x8 lum(const F32x8 (&c)[3]) {
    return F32x8::splat(0.3f) * c[0] + F32x8::splat(0.59f) * c[1] + F32x8::splat(0.11f) * c[2];
}

void setLum(const F32x8 (&c)[3], F32x8 l, F32x8 (&out)[3]) {
    const F32x8 d = l - lum(c);
    for (uint32_t i = 0; i < 3; ++i)
        out[i] = c[i] + d;
    // The color clipped into gamut about its luminosity.
    const F32x8 lo = lum(out);
    const F32x8 n = min(out[0], min(out[1], out[2]));
    const F32x8 x = max(out[0], max(out[1], out[2]));
    const F32x8 zero = F32x8::splat(0);
    const I32x8 under = lessThan(n, zero) & greaterThan(lo - n, zero);
    for (uint32_t i = 0; i < 3; ++i)
        out[i] = select(under, lo + (out[i] - lo) * lo / (lo - n), out[i]);
    const I32x8 over = greaterThan(x, one8()) & greaterThan(x - lo, zero);
    for (uint32_t i = 0; i < 3; ++i)
        out[i] = select(over, lo + (out[i] - lo) * (one8() - lo) / (x - lo), out[i]);
}

void setSat(const F32x8 (&c)[3], F32x8 s, F32x8 (&out)[3]) {
    const F32x8 low = min(c[0], min(c[1], c[2]));
    const F32x8 high = max(c[0], max(c[1], c[2]));
    const I32x8 spread = greaterThan(high, low);
    for (uint32_t i = 0; i < 3; ++i)
        out[i] = select(spread, (c[i] - low) * s / (high - low), F32x8::splat(0));
}

PR_FORCE_INLINE F32x8 sat(const F32x8 (&c)[3]) {
    return max(c[0], max(c[1], c[2])) - min(c[0], min(c[1], c[2]));
}

void blendColor(PrDrawBlendMode mode, const F32x8 (&b)[3], const F32x8 (&s)[3], F32x8 (&out)[3]) {
    F32x8 t[3];
    switch (mode) {
        case PrDrawBlendMode_Hue:
            setSat(s, sat(b), t);
            setLum(t, lum(b), out);
            return;
        case PrDrawBlendMode_Saturation:
            setSat(b, sat(s), t);
            setLum(t, lum(b), out);
            return;
        case PrDrawBlendMode_Color:
            setLum(s, lum(b), out);
            return;
        case PrDrawBlendMode_Luminosity:
            setLum(b, lum(s), out);
            return;
        default:
            for (uint32_t i = 0; i < 3; ++i)
                out[i] = blendChannel(mode, b[i], s[i]);
            return;
    }
}

// The Porter-Duff factors of the source and the destination for an operator whose result is a sum of the two by factors
// of their alphas: all but PlusDarker. Lighter and PlusLighter add.
template <typename V, typename L>
PR_FORCE_INLINE void factorsOf(PrDrawComposite op, V sa, V da, V& fa, V& fb) {
    switch (op) {
        case PrDrawComposite_Clear: fa = L::zero(); fb = L::zero(); return;
        case PrDrawComposite_Copy: fa = L::one(); fb = L::zero(); return;
        case PrDrawComposite_SourceIn: fa = da; fb = L::zero(); return;
        case PrDrawComposite_SourceOut: fa = L::inv(da); fb = L::zero(); return;
        case PrDrawComposite_SourceAtop: fa = da; fb = L::inv(sa); return;
        case PrDrawComposite_DestinationOver: fa = L::inv(da); fb = L::one(); return;
        case PrDrawComposite_DestinationIn: fa = L::zero(); fb = sa; return;
        case PrDrawComposite_DestinationOut: fa = L::zero(); fb = L::inv(sa); return;
        case PrDrawComposite_DestinationAtop: fa = L::inv(da); fb = sa; return;
        case PrDrawComposite_Xor: fa = L::inv(da); fb = L::inv(sa); return;
        case PrDrawComposite_Lighter:
        case PrDrawComposite_PlusLighter: fa = L::one(); fb = L::one(); return;
        default: fa = L::one(); fb = L::inv(sa); return;
    }
}

// The factors of eight lanes of floats.
struct Lanes8 {
    static PR_FORCE_INLINE F32x8 zero() { return F32x8::splat(0); }
    static PR_FORCE_INLINE F32x8 one() { return F32x8::splat(1); }
    static PR_FORCE_INLINE F32x8 inv(F32x8 a) { return F32x8::splat(1) - a; }
};

// A premultiplied color in linear light, from sRGB's encoding, or back.
void convert(Px& p, bool decode) {
    const I32x8 covered = greaterThan(p.c[3], F32x8::splat(0));
    const F32x8 a = select(covered, p.c[3], F32x8::splat(1));
    for (uint32_t k = 0; k < 3; ++k) {
        const F32x8 straight = p.c[k] / a;
        const F32x8 converted = decode ? drawCpuDecodeSrgb(straight) : drawCpuEncodeSrgb(straight);
        p.c[k] = select(covered, converted * a, p.c[k]);
    }
}

// Composites eight pixels by any operator and blend mode, as drawCpuCompositeSpan defines it, in floats.
void compositeGeneral8(const DrawCpuComposite& how, Px s, const Px& d, F32x8 cover, Px& out) {
    const bool adds = !how.knockout && (how.op == PrDrawComposite_Lighter || how.op == PrDrawComposite_PlusLighter);
    if (adds) {
        for (F32x8& c : s.c)
            c = c * cover;
    }
    Px o = d;
    if (how.knockout) {
        for (F32x8& c : o.c)
            c = F32x8::splat(0);
    }
    if (how.linear) {
        convert(s, true);
        convert(o, true);
    }
    if (how.blend != PrDrawBlendMode_Normal) {
        const I32x8 shown = greaterThan(s.c[3], F32x8::splat(0));
        const F32x8 sa = select(shown, s.c[3], one8());
        const I32x8 under = greaterThan(o.c[3], F32x8::splat(0));
        const F32x8 da = select(under, o.c[3], one8());
        F32x8 cs[3];
        F32x8 cb[3];
        for (uint32_t k = 0; k < 3; ++k) {
            cs[k] = s.c[k] / sa;
            cb[k] = select(under, o.c[k] / da, F32x8::splat(0));
        }
        F32x8 mixed[3];
        blendColor(how.blend, cb, cs, mixed);
        for (uint32_t k = 0; k < 3; ++k) {
            const F32x8 m = min(max(mixed[k], F32x8::splat(0)), one8());
            s.c[k] = select(shown, ((one8() - o.c[3]) * cs[k] + o.c[3] * m) * s.c[3], s.c[k]);
        }
    }
    Px r;
    if (how.op == PrDrawComposite_PlusLighter) {
        for (uint32_t k = 0; k < 4; ++k)
            r.c[k] = min(one8(), s.c[k] + o.c[k]);
    } else if (how.op == PrDrawComposite_PlusDarker) {
        r.c[3] = min(one8(), s.c[3] + o.c[3]);
        for (uint32_t k = 0; k < 3; ++k)
            r.c[k] = max(F32x8::splat(0), r.c[3] - (s.c[3] - s.c[k]) - (o.c[3] - o.c[k]));
    } else {
        F32x8 fa;
        F32x8 fb;
        factorsOf<F32x8, Lanes8>(how.op, s.c[3], o.c[3], fa, fb);
        for (uint32_t k = 0; k < 4; ++k)
            r.c[k] = s.c[k] * fa + o.c[k] * fb;
    }
    if (how.linear)
        convert(r, false);
    for (uint32_t k = 0; k < 4; ++k)
        out.c[k] = adds ? r.c[k] : d.c[k] + (r.c[k] - d.c[k]) * cover;
}

// ---------------------------------------------------------------------------------------------------------------------
// Compositing a span

// Composites a span by an operator whose result is a sum of the source and the destination by factors of their alphas,
// in the normal blend mode, encoded, without knockout: s fa c + d (1 - c (1 - fb)), the operator's result mixed with
// the pixel by the coverage c, which for the operators that add is the paint times its coverage added to the pixel.
// PlusLighter then limits each channel to one.
template <typename L, typename Format>
void compositeSimple(uint8_t* p, uint32_t count, uint32_t room, const DrawCpuSource<L>& source,
        const uint8_t* PR_NULLABLE coverage, PrDrawComposite op) {
    using V = typename L::V;
    using Chunk = Io<L, Format::kFormat>;
    constexpr uint32_t kBytes = Format::kBytes;
    V s[4];
    const bool constant = source.colors == nullptr;
    for (uint32_t k = 0; constant && k < 4; ++k)
        s[k] = L::splat(source.color[k]);
    const bool over = op == PrDrawComposite_SourceOver;
    const bool opaque = constant && over && source.color[3] == L::fromUnit(1);
    // An opaque color replaces the chunks that it covers whole with its pixels, encoded once.
    alignas(32) uint8_t encoded[kDrawCpuChunk * kBytes];
    if (opaque)
        Chunk::store(encoded, s);
    for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
        const uint32_t n = count - i < kDrawCpuChunk ? count - i : kDrawCpuChunk;
        uint8_t* chunk = p + size_t(i) * kBytes;
        // A chunk that the source covers whole, and that the pixels hold, needs no coverage.
        if (coverage == nullptr && n == kDrawCpuChunk && opaque) {
            prMemCopy(chunk, encoded, sizeof(encoded));
            continue;
        }
        const U8x16 lanes = n < kDrawCpuChunk ? lanesBelow(n) : U8x16::splat(0xFF);
        U8x16 bytes = lanes;
        if (coverage != nullptr) {
            bytes = U8x16::load(coverage + i) & lanes;
            if (!any(bytes))
                continue;
        }
        const bool covered = coverage == nullptr || all(asSigned(equal(bytes, U8x16::splat(0xFF))));
        const bool whole = n == kDrawCpuChunk && covered;
        if (opaque && whole && room - i >= kDrawCpuChunk) {
            prMemCopy(chunk, encoded, sizeof(encoded));
            continue;
        }
        const V c = L::fromBytes(bytes);
        for (uint32_t k = 0; !constant && k < 4; ++k)
            s[k] = L::load(source.colors->planes[k] + i);
        atChunk(chunk, n, room - i, kBytes, [&](uint8_t* at) {
            V d[4];
            Chunk::load(at, d);
            V r[4];
            if (over && whole) {
                const V kd = L::inv(s[3]);
                for (uint32_t k = 0; k < 4; ++k)
                    r[k] = s[k] + L::mul(d[k], kd);
            } else if (over) {
                const V kd = L::inv(L::mul(c, s[3]));
                for (uint32_t k = 0; k < 4; ++k)
                    r[k] = L::mul(s[k], c) + L::mul(d[k], kd);
            } else {
                V fa;
                V fb;
                factorsOf<V, L>(op, s[3], d[3], fa, fb);
                const V ks = whole ? fa : L::mul(c, fa);
                const V kd = whole ? fb : L::inv(L::mul(c, L::inv(fb)));
                for (uint32_t k = 0; k < 4; ++k)
                    r[k] = L::mul(s[k], ks) + L::mul(d[k], kd);
                if (op == PrDrawComposite_PlusLighter) {
                    for (uint32_t k = 0; k < 4; ++k)
                        r[k] = L::least(r[k], L::one());
                }
            }
            if (!whole) {
                // Lanes past the span keep their pixels, whatever the operator leaves where it covers nothing.
                for (uint32_t k = 0; k < 4; ++k)
                    r[k] = L::choose(lanes, r[k], d[k]);
            }
            Chunk::store(at, r);
        });
    }
}

// Composites a span by any operator, blend mode and flags, in floats.
template <typename Format>
void compositeGeneral(uint8_t* p, uint32_t count, uint32_t room, const DrawCpuSource<DrawCpuHighp>& source,
        const uint8_t* PR_NULLABLE coverage, const DrawCpuComposite& how) {
    using L = DrawCpuHighp;
    using V = L::V;
    using Chunk = Io<L, Format::kFormat>;
    constexpr uint32_t kBytes = Format::kBytes;
    for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
        const uint32_t n = count - i < kDrawCpuChunk ? count - i : kDrawCpuChunk;
        const U8x16 lanes = n < kDrawCpuChunk ? lanesBelow(n) : U8x16::splat(0xFF);
        U8x16 bytes = lanes;
        if (coverage != nullptr) {
            bytes = U8x16::load(coverage + i) & lanes;
            if (!any(bytes))
                continue;
        }
        const V c = L::fromBytes(bytes);
        V s[4];
        for (uint32_t k = 0; k < 4; ++k)
            s[k] = source.colors == nullptr ? L::splat(source.color[k]) : L::load(source.colors->planes[k] + i);
        atChunk(p + size_t(i) * kBytes, n, room - i, kBytes, [&](uint8_t* at) {
            V d[4];
            Chunk::load(at, d);
            Px sl{{s[0].lo, s[1].lo, s[2].lo, s[3].lo}};
            Px sh{{s[0].hi, s[1].hi, s[2].hi, s[3].hi}};
            Px dl{{d[0].lo, d[1].lo, d[2].lo, d[3].lo}};
            Px dh{{d[0].hi, d[1].hi, d[2].hi, d[3].hi}};
            Px rl;
            Px rh;
            compositeGeneral8(how, sl, dl, c.lo, rl);
            compositeGeneral8(how, sh, dh, c.hi, rh);
            V r[4];
            for (uint32_t k = 0; k < 4; ++k)
                r[k] = L::choose(bytes, V{rl.c[k], rh.c[k]}, d[k]);
            Chunk::store(at, r);
        });
    }
}

// Reads the pixels of row `y` from `x` into the span's planes, transparent outside their box.
template <typename L>
void readPixels(const DrawCpuPixels* PR_NULLABLE pixels, int32_t x, int32_t y, uint32_t count, DrawCpuColors<L>& out) {
    for (uint32_t k = 0; k < 4; ++k) {
        for (uint32_t i = 0; i < count; i += kDrawCpuChunk)
            L::store(out.planes[k] + i, L::zero());
    }
    if (pixels == nullptr || pixels->data == nullptr || y < pixels->box.top || y >= pixels->box.bottom)
        return;
    const int32_t from = x > pixels->box.left ? x : pixels->box.left;
    const int32_t to = x + int32_t(count) < pixels->box.right ? x + int32_t(count) : pixels->box.right;
    if (from >= to)
        return;
    const uint32_t width = uint32_t(to - from);
    const uint32_t room = pixels->room - uint32_t(from - pixels->box.left);
    uint8_t* row = drawCpuPixel(*pixels, from, y);
    withFormat(pixels->format, [&](auto format) {
        using Format = decltype(format);
        for (uint32_t i = 0; i < width; i += kDrawCpuChunk) {
            const uint32_t n = width - i < kDrawCpuChunk ? width - i : kDrawCpuChunk;
            typename L::V c[4];
            atChunk(row + size_t(i) * Format::kBytes, n, room - i, Format::kBytes,
                [&](uint8_t* at) { Io<L, Format::kFormat>::load(at, c); });
            if (n < kDrawCpuChunk) {
                const U8x16 lanes = lanesBelow(n);
                for (uint32_t k = 0; k < 4; ++k)
                    c[k] = L::choose(lanes, c[k], L::zero());
            }
            for (uint32_t k = 0; k < 4; ++k)
                L::store(out.planes[k] + (from - x) + i, c[k]);
        }
    });
}

// Writes `count` pixels of the planes into row `y` from `x`, which the pixels' box holds.
void writePixels(const DrawCpuPixels& pixels, int32_t x, int32_t y, uint32_t count, const DrawCpuColors<DrawCpuHighp>& in) {
    const uint32_t room = pixels.room - uint32_t(x - pixels.box.left);
    uint8_t* row = drawCpuPixel(pixels, x, y);
    withFormat(pixels.format, [&](auto format) {
        using Format = decltype(format);
        for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
            const uint32_t n = count - i < kDrawCpuChunk ? count - i : kDrawCpuChunk;
            DrawCpuHighp::V c[4];
            for (uint32_t k = 0; k < 4; ++k)
                c[k] = DrawCpuHighp::load(in.planes[k] + i);
            atChunk(row + size_t(i) * Format::kBytes, n, room - i, Format::kBytes, [&](uint8_t* at) {
                if (n < kDrawCpuChunk) {
                    DrawCpuHighp::V d[4];
                    Io<DrawCpuHighp, Format::kFormat>::load(at, d);
                    const U8x16 lanes = lanesBelow(n);
                    for (uint32_t k = 0; k < 4; ++k)
                        c[k] = DrawCpuHighp::choose(lanes, c[k], d[k]);
                }
                Io<DrawCpuHighp, Format::kFormat>::store(at, c);
            });
        }
    });
}

// Loads eight pixels of interleaved floats from `count` at `p`, transparent past them, into lanes, and stores them.
void loadFloats(const float* p, uint32_t count, Px& out) {
    alignas(32) float planes[4][8] = {};
    for (uint32_t i = 0; i < count && i < 8; ++i) {
        for (uint32_t k = 0; k < 4; ++k)
            planes[k][i] = p[i * 4 + k];
    }
    for (uint32_t k = 0; k < 4; ++k)
        out.c[k] = F32x8::load(planes[k]);
}

void storeFloats(const Px& in, uint32_t count, float* p) {
    alignas(32) float planes[4][8];
    for (uint32_t k = 0; k < 4; ++k)
        in.c[k].store(planes[k]);
    for (uint32_t i = 0; i < count && i < 8; ++i) {
        for (uint32_t k = 0; k < 4; ++k)
            p[i * 4 + k] = planes[k][i];
    }
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Pixels

void drawCpuClear(const DrawCpuPixels& p, PrIRect box) {
    box = prIRectIntersect(box, p.box);
    if (prIRectIsEmpty(box) || p.data == nullptr)
        return;
    const size_t bytes = size_t(prIRectWidth(box)) * prPixelFormatSize(p.format);
    for (int32_t y = box.top; y < box.bottom; ++y)
        prMemZero(drawCpuPixel(p, box.left, y), bytes);
}

void drawCpuFill(const DrawCpuPixels& p, PrIRect box, const float* rgba) {
    box = prIRectIntersect(box, p.box);
    if (prIRectIsEmpty(box) || p.data == nullptr)
        return;
    // One chunk of the color, encoded, which each row repeats.
    uint8_t chunk[kDrawCpuChunk * 8];
    withFormat(p.format, [&](auto format) {
        using Format = decltype(format);
        DrawCpuHighp::V c[4];
        for (uint32_t k = 0; k < 4; ++k)
            c[k] = DrawCpuHighp::splat(rgba[k]);
        Io<DrawCpuHighp, Format::kFormat>::store(chunk, c);
    });
    // Each row repeats the chunk's first sixteen bytes, four stores at a time, which hold whole pixels of every format
    // whose size divides sixteen, and copies the chunk otherwise.
    const size_t bytes = prPixelFormatSize(p.format);
    const size_t width = size_t(prIRectWidth(box)) * bytes;
    const size_t whole = 16 % bytes == 0 ? 16 : size_t(kDrawCpuChunk) * bytes;
    const U8x16 pattern = U8x16::load(chunk);
    uint8_t* row = drawCpuPixel(p, box.left, box.top);
    for (int32_t y = box.top; y < box.bottom; ++y, row += p.stride) {
        size_t i = 0;
        if (whole == 16) {
            for (; i + 64 <= width; i += 64) {
                pattern.store(row + i);
                pattern.store(row + i + 16);
                pattern.store(row + i + 32);
                pattern.store(row + i + 48);
            }
            for (; i + 16 <= width; i += 16)
                pattern.store(row + i);
        } else {
            for (; i + whole <= width; i += whole)
                prMemCopy(row + i, chunk, whole);
        }
        if (i < width)
            prMemCopy(row + i, chunk, width - i);
    }
}

void drawCpuCopy(const DrawCpuPixels& to, const DrawCpuPixels& from, PrIRect box) {
    box = prIRectIntersect(box, prIRectIntersect(to.box, from.box));
    if (prIRectIsEmpty(box) || to.data == nullptr || from.data == nullptr)
        return;
    const uint32_t width = uint32_t(prIRectWidth(box));
    if (to.format == from.format) {
        for (int32_t y = box.top; y < box.bottom; ++y)
            prMemCopy(drawCpuPixel(to, box.left, y), drawCpuPixel(from, box.left, y),
                size_t(width) * prPixelFormatSize(to.format));
        return;
    }
    DrawCpuColors<DrawCpuHighp> colors;
    for (int32_t y = box.top; y < box.bottom; ++y) {
        for (uint32_t start = 0; start < width; start += kDrawCpuSpan) {
            uint32_t count = width - start < kDrawCpuSpan ? width - start : kDrawCpuSpan;
            readPixels(&from, box.left + int32_t(start), y, count, colors);
            writePixels(to, box.left + int32_t(start), y, count, colors);
        }
    }
}

void drawCpuWriteFloats(const DrawCpuPixels& p, int32_t x, int32_t y, uint32_t count, const float* rgba) {
    DrawCpuColors<DrawCpuHighp> colors;
    for (uint32_t start = 0; start < count; start += kDrawCpuSpan) {
        const uint32_t n = count - start < kDrawCpuSpan ? count - start : kDrawCpuSpan;
        for (uint32_t i = 0; i < n; ++i) {
            for (uint32_t k = 0; k < 4; ++k)
                colors.planes[k][i] = rgba[(start + i) * 4 + k];
        }
        writePixels(p, x + int32_t(start), y, n, colors);
    }
}

bool drawCpuViewIsLowp(const DrawCpuView& view) {
    if (view.pixels != nullptr && !drawCpuIsLowp(view.pixels->format) && view.pixels->format != PrPixelFormat_RgbaF16)
        return false;
    if (view.under != nullptr)
        return drawCpuViewIsLowp(*view.under);
    for (uint32_t k = 0; k < 4; ++k) {
        if (!(view.color[k] >= 0 && view.color[k] <= 1))
            return false;
    }
    return true;
}

template <typename L>
void drawCpuViewColors(const DrawCpuView& view, int32_t x, int32_t y, uint32_t count, DrawCpuColors<L>& out) {
    using V = typename L::V;
    PR_ASSERT(count <= kDrawCpuSpan);
    readPixels(view.pixels, x, y, count, out);
    const bool colored = view.color[3] != 0 || view.color[0] != 0 || view.color[1] != 0 || view.color[2] != 0;
    if (view.under == nullptr && !colored)
        return;
    DrawCpuColors<L> below;
    if (view.under != nullptr)
        drawCpuViewColors(*view.under, x, y, count, below);
    V color[4];
    for (uint32_t k = 0; k < 4; ++k)
        color[k] = L::splat(L::fromUnit(view.color[k]));
    for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
        const V keep = L::inv(L::load(out.planes[3] + i));
        for (uint32_t k = 0; k < 4; ++k) {
            V u = view.under != nullptr ? L::load(below.planes[k] + i) : color[k];
            L::store(out.planes[k] + i, L::load(out.planes[k] + i) + L::mul(u, keep));
        }
    }
}

template void drawCpuViewColors(const DrawCpuView&, int32_t, int32_t, uint32_t, DrawCpuColors<DrawCpuLowp>&);
template void drawCpuViewColors(const DrawCpuView&, int32_t, int32_t, uint32_t, DrawCpuColors<DrawCpuHighp>&);

// ---------------------------------------------------------------------------------------------------------------------
// Compositing

bool drawCpuCompositeIsLowp(const DrawCpuComposite& how) {
    return how.blend == PrDrawBlendMode_Normal && !how.knockout && !how.linear && how.op != PrDrawComposite_PlusDarker;
}

template <typename L>
void drawCpuCompositeSpan(const DrawCpuPixels& target, int32_t x, int32_t y, uint32_t count,
        const DrawCpuSource<L>& source, const uint8_t* PR_NULLABLE coverage, const DrawCpuComposite& how) {
    uint8_t* p = drawCpuPixel(target, x, y);
    const uint32_t room = target.room - uint32_t(x - target.box.left);
    withFormat(target.format, [&](auto format) {
        using Format = decltype(format);
        if constexpr (isSame<L, DrawCpuLowp>) {
            if constexpr (Format::kFormat != PrPixelFormat_RgbaF16 && Format::kFormat != PrPixelFormat_RF32) {
                PR_ASSERT(drawCpuCompositeIsLowp(how));
                compositeSimple<L, Format>(p, count, room, source, coverage, how.op);
            }
        } else if (!drawCpuCompositeIsLowp(how)) {
            compositeGeneral<Format>(p, count, room, source, coverage, how);
        } else {
            compositeSimple<L, Format>(p, count, room, source, coverage, how.op);
        }
    });
}

template void drawCpuCompositeSpan(const DrawCpuPixels&, int32_t, int32_t, uint32_t, const DrawCpuSource<DrawCpuLowp>&,
    const uint8_t*, const DrawCpuComposite&);
template void drawCpuCompositeSpan(const DrawCpuPixels&, int32_t, int32_t, uint32_t,
    const DrawCpuSource<DrawCpuHighp>&, const uint8_t*, const DrawCpuComposite&);

void drawCpuCompositeFloats(const float* s, const float* d, uint32_t count, PrDrawComposite op, PrDrawBlendMode blend,
        float* out) {
    const DrawCpuComposite how{.op = op, .blend = blend};
    for (uint32_t i = 0; i < count; i += 8) {
        Px sp;
        Px dp;
        loadFloats(s + i * 4, count - i, sp);
        loadFloats(d + i * 4, count - i, dp);
        Px r;
        compositeGeneral8(how, sp, dp, one8(), r);
        storeFloats(r, count - i, out + i * 4);
    }
}

void drawCpuConvertFloats(float* rgba, uint32_t count, bool decode) {
    for (uint32_t i = 0; i < count; i += 8) {
        Px p;
        loadFloats(rgba + i * 4, count - i, p);
        convert(p, decode);
        storeFloats(p, count - i, rgba + i * 4);
    }
}

} // namespace pr_impl

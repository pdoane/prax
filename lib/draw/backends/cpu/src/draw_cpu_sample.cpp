// The sampler: textures read in place into the working form of colors, a chunk of pixels at a time.

#include "draw/backends/cpu/src/draw_cpu_sample.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/color.h"
#include "pr/float.h"
#include "pr/image_process.h"
#include "pr/mem.h"

namespace pr_impl {
namespace {

using Highp = DrawCpuHighp;

// ---------------------------------------------------------------------------------------------------------------------
// Addressing

// One axis of a source in texels of a level: from its texel `origin` over `size`, repeated every `period` as `mode`
// says, each copy filtered on its own if `clamped`, and reading texels from `first` to `last` of the level. The period
// is the tile's extent in texels, which rounding alone parts from `size`, by a gap that a tap reads none of.
struct Axis {
    float origin;
    float size;
    float period;
    PrDrawExtend mode;
    bool clamped;
    int32_t first;
    int32_t last;
};

Axis axisOf(float origin, float size, float period, PrDrawExtend mode, bool clamped, float scale, uint32_t levelSize) {
    Axis a{
        .origin = origin * scale,
        .size = size * scale,
        .period = period * scale,
        .mode = mode,
        .clamped = clamped && (mode == PrDrawExtend_Repeat || mode == PrDrawExtend_Reflect),
    };
    int32_t top = int32_t(levelSize) - 1;
    int32_t first = int32_t(prF32Floor(a.origin));
    int32_t last = int32_t(prF32Ceil(a.origin + a.size)) - 1;
    a.first = first < 0 ? 0 : first > top ? top : first;
    a.last = last < 0 ? 0 : last > top ? top : last;
    if (a.last < a.first)
        a.last = a.first;
    return a;
}

PR_FORCE_INLINE I32x8 isOdd(F32x8 copy) {
    return asSigned(greaterThan(I32x8::fromTruncated(abs(copy)) & I32x8::splat(1), I32x8::splat(0)));
}

// Moves points `u`, from the first copy's start, into the copy that a filter places its taps in: the nearest, half of
// each gap belonging to the copy on either side, mirrored if it reflects; or for copies filtered on their own, the copy
// that holds the point, clearing `valid` where it falls between copies.
PR_FORCE_INLINE F32x8 place(const Axis& a, F32x8 u, I32x8& valid) {
    if (a.mode != PrDrawExtend_Repeat && a.mode != PrDrawExtend_Reflect)
        return u;
    const F32x8 period = F32x8::splat(a.period);
    const F32x8 size = F32x8::splat(a.size);
    F32x8 copy;
    if (a.clamped) {
        copy = floor(u / period);
        u = u - copy * period;
        // At a copy's start, the quotient can round down to the copy before.
        const I32x8 past = lessThan(u, period) ^ I32x8::splat(-1);
        u = select(past, u - period, u);
        copy = select(past, copy + F32x8::splat(1), copy);
        valid = valid & lessThan(u, size);
    } else {
        copy = floor((u + F32x8::splat((a.period - a.size) * 0.5f)) / period);
        u = u - copy * period;
    }
    if (a.mode == PrDrawExtend_Reflect)
        u = select(isOdd(copy), size - u, u);
    return u;
}

// Returns the texel index of the taps `k` texels from the source's origin, or -1 where a tap reads none: past a copy,
// or in a gap between copies, for Repeat and Reflect; and the edge texel past the source for Pad and for copies
// filtered on their own.
PR_FORCE_INLINE I32x8 tapIndex(const Axis& a, F32x8 k) {
    F32x8 position = k + F32x8::splat(0.5f);
    I32x8 valid = I32x8::splat(-1);
    const F32x8 size = F32x8::splat(a.size);
    if (a.clamped || a.mode == PrDrawExtend_Pad) {
        position = min(max(position, F32x8::splat(0.5f)), F32x8::splat(prF32Max(a.size - 0.5f, 0.5f)));
    } else {
        const F32x8 period = F32x8::splat(a.period);
        const F32x8 tile = floor(position / period);
        position = position - tile * period;
        valid = lessThan(position, size);
        if (a.period > a.size)
            valid = valid & equal(tile, F32x8::splat(0));
        if (a.mode == PrDrawExtend_Reflect)
            position = select(isOdd(tile), size - position, position);
    }
    I32x8 index = I32x8::fromTruncated(floor(F32x8::splat(a.origin) + position));
    index = min(max(index, I32x8::splat(a.first)), I32x8::splat(a.last));
    return select(valid, index, I32x8::splat(-1));
}

// ---------------------------------------------------------------------------------------------------------------------
// Texels

// Decodes sixteen texels of `format` at `p`, which hold alpha as `alpha` says, into a form, premultiplied: 8 bits a
// channel, or half floats, which lowp clips to [0, 1]. An opaque texture's alpha is one if `opaque`.
template <typename L>
void decode(PrPixelFormat format, PrTextureAlpha alpha, const uint8_t* p, bool opaque, typename L::V (&out)[4]) {
    if (format == PrPixelFormat_RgbaF16) {
        DrawCpuF32x16 c[4];
        drawCpuLoadHalves(p, c);
        if (opaque)
            c[3] = Highp::one();
        if (alpha == PrTextureAlpha_Straight) {
            for (uint32_t k = 0; k < 3; ++k)
                c[k] = c[k] * c[3];
        }
        for (uint32_t k = 0; k < 4; ++k)
            out[k] = L::fromFloats(c[k]);
        return;
    }
    if (format == PrPixelFormat_R8) {
        out[0] = out[1] = out[2] = L::zero();
        out[3] = opaque ? L::one() : L::fromBytes(U8x16::load(p));
        return;
    }
    U8x16 channels[4];
    loadInterleaved<4>(p, channels);
    const bool bgra = format == PrPixelFormat_Bgra8;
    out[0] = L::fromBytes(channels[bgra ? 2 : 0]);
    out[1] = L::fromBytes(channels[1]);
    out[2] = L::fromBytes(channels[bgra ? 0 : 2]);
    out[3] = opaque ? L::one() : L::fromBytes(channels[3]);
    if (alpha == PrTextureAlpha_Straight) {
        for (uint32_t k = 0; k < 3; ++k)
            out[k] = L::mul(out[k], out[3]);
    }
}

// Copies the texels of a level at lanes' indices, `Bytes` each, to `staged`: if `checked`, zero where either index is
// -1, and for an opaque texture with its alpha one where it reads a texel; otherwise every lane reads one as it is.
template <uint32_t Bytes>
PR_FORCE_INLINE void fetch(const DrawCpuLevel& level, const int32_t* xs, const int32_t* ys, bool checked, bool opaque,
        uint8_t* staged) {
    using Texel = Conditional<Bytes == 8, uint64_t, Conditional<Bytes == 4, uint32_t, uint8_t>>;
    constexpr Texel kOpaque = Bytes == 8 ? Texel(0x3C00000000000000ull) : Bytes == 4 ? Texel(0xFF000000u) : Texel(0xFF);
    constexpr Texel kAlpha = Bytes == 8 ? Texel(0xFFFF000000000000ull) : Bytes == 4 ? Texel(0xFF000000u) : Texel(0xFF);
    Texel* out = reinterpret_cast<Texel*>(staged);
    if (!checked) {
        for (uint32_t i = 0; i < kDrawCpuChunk; ++i)
            prMemCopy(out + i, level.data + size_t(ys[i]) * level.stride + size_t(xs[i]) * Bytes, Bytes);
        return;
    }
    for (uint32_t i = 0; i < kDrawCpuChunk; ++i) {
        Texel t = 0;
        if (xs[i] >= 0 && ys[i] >= 0) {
            prMemCopy(&t, level.data + size_t(ys[i]) * level.stride + size_t(xs[i]) * Bytes, Bytes);
            if (opaque)
                t = Texel((t & ~kAlpha) | kOpaque);
        }
        out[i] = t;
    }
}

// Copies the texels of a row at lanes' indices, `Bytes` each, to `staged`, as fetch does, or zeros without a row.
template <uint32_t Bytes>
PR_FORCE_INLINE void fetchRow(const uint8_t* PR_NULLABLE row, const int32_t* xs, bool opaque, uint8_t* staged) {
    using Texel = Conditional<Bytes == 8, uint64_t, Conditional<Bytes == 4, uint32_t, uint8_t>>;
    constexpr Texel kOpaque = Bytes == 8 ? Texel(0x3C00000000000000ull) : Bytes == 4 ? Texel(0xFF000000u) : Texel(0xFF);
    constexpr Texel kAlpha = Bytes == 8 ? Texel(0xFFFF000000000000ull) : Bytes == 4 ? Texel(0xFF000000u) : Texel(0xFF);
    const Texel mask = opaque ? Texel(~kAlpha) : Texel(~Texel(0));
    const Texel set = opaque ? kOpaque : Texel(0);
    Texel* out = reinterpret_cast<Texel*>(staged);
    if (row == nullptr) {
        prMemZero(staged, sizeof(Texel) * kDrawCpuChunk);
        return;
    }
    for (uint32_t i = 0; i < kDrawCpuChunk; ++i) {
        Texel t = 0;
        if (xs[i] >= 0) {
            prMemCopy(&t, row + size_t(xs[i]) * Bytes, Bytes);
            t = Texel((t & mask) | set);
        }
        out[i] = t;
    }
}

// Reads the texels of a level at lanes' indices, decoded and premultiplied: if `checked`, transparent where either is
// -1, and otherwise each lane's texel.
template <typename L>
void gather(const DrawCpuTexture& t, const DrawCpuLevel& level, const int32_t* xs, const int32_t* ys, bool checked,
        typename L::V (&out)[4]) {
    alignas(32) uint8_t staged[kDrawCpuChunk * 8];
    // An opaque texture's alpha is one where a tap reads a texel, and zero elsewhere.
    const bool opaque = t.alpha == PrTextureAlpha_None;
    if (t.format == PrPixelFormat_RgbaF16)
        fetch<8>(level, xs, ys, checked, opaque, staged);
    else if (t.format == PrPixelFormat_R8)
        fetch<1>(level, xs, ys, checked, opaque, staged);
    else
        fetch<4>(level, xs, ys, checked, opaque, staged);
    decode<L>(t.format, t.alpha, staged, opaque && !checked, out);
}

// Reads the samples of a plane of `channels` samples a texel at lanes' indices, normalized, as (first, second, 0, 1),
// and transparent where either index is -1.
void gatherPlane(const DrawCpuTexture& t, const DrawCpuLevel& level, uint32_t channels, const int32_t* xs,
        const int32_t* ys, Highp::V (&out)[4]) {
    alignas(32) float planes[4][kDrawCpuChunk];
    const uint32_t bytes = t.sampleBytes;
    const float scale = bytes == 2 ? 1.0f / 65535 : 1.0f / 255;
    for (uint32_t i = 0; i < kDrawCpuChunk; ++i) {
        float c[2] = {0, 0};
        bool read = xs[i] >= 0 && ys[i] >= 0;
        if (read) {
            const uint8_t* at = level.data + size_t(ys[i]) * level.stride + size_t(xs[i]) * bytes * channels;
            for (uint32_t k = 0; k < channels; ++k) {
                uint32_t v = at[k * bytes];
                if (bytes == 2) {
                    uint16_t sample = 0;
                    prMemCopy(&sample, at + k * 2, 2);
                    v = sample;
                }
                c[k] = float(v) * scale;
            }
        }
        planes[0][i] = c[0];
        planes[1][i] = c[1];
        planes[2][i] = 0;
        planes[3][i] = read ? 1.0f : 0.0f;
    }
    for (uint32_t k = 0; k < 4; ++k)
        out[k] = Highp::load(planes[k]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Sources

// How a source, or a nine-slice's piece, maps brush space to texels of the first level: points from the tile's top
// left, scaled into texels, from which the axes place copies, then moved by `shift` texels; and how it filters.
struct Source {
    const DrawCpuTexture* texture;
    const DrawCpuLevel* levels;     // the texture's levels, or a plane's
    uint32_t levelCount;
    uint32_t channels;              // a plane's samples a texel, or zero for the texture's colors
    PrRect tile;
    PrVec2 scale;                   // texels per unit of brush space
    PrVec2 pointScale;              // a plane's texels per texel of the picture
    PrVec2 shift;
    float originX;
    float originY;
    float sizeX;
    float sizeY;
    float periodX;
    float periodY;
    PrDrawExtend modeX;
    PrDrawExtend modeY;
    bool clamped;
    PrDrawSampling sampling;
};

Source sourceOf(const DrawCpuImageSource& s) {
    const DrawCpuTexture& t = *s.texture;
    const float tileWidth = prRectWidth(s.tile);
    const float tileHeight = prRectHeight(s.tile);
    const PrVec2 scale{prRectWidth(s.texels) / tileWidth, prRectHeight(s.texels) / tileHeight};
    return Source{
        .texture = &t,
        .levels = t.levels,
        .levelCount = t.levelCount,
        .tile = s.tile,
        .scale = scale,
        .pointScale = {1, 1},
        .originX = s.texels.left,
        .originY = s.texels.top,
        .sizeX = prRectWidth(s.texels),
        .sizeY = prRectHeight(s.texels),
        .periodX = tileWidth * scale.x,
        .periodY = tileHeight * scale.y,
        .modeX = s.tileX,
        .modeY = s.tileY,
        .clamped = (s.tileFlags & PrDrawTileFlag_Clamped) != 0,
        .sampling = s.sampling,
    };
}

// A plane of a picture of Y'CbCr as a source: its texels are the picture's scaled by `scale` and moved by `shift`.
Source planeOf(const Source& s, const DrawCpuLevel* levels, uint32_t channels, PrVec2 scale, PrVec2 shift) {
    Source p = s;
    p.levels = levels;
    p.levelCount = 1;
    p.channels = channels;
    p.pointScale = scale;
    p.shift = shift;
    p.originX *= scale.x;
    p.originY *= scale.y;
    p.sizeX *= scale.x;
    p.sizeY *= scale.y;
    p.periodX *= scale.x;
    p.periodY *= scale.y;
    return p;
}

// The detail that a footprint reads (Mipmap sampling, pr/draw.h): its level of detail, and its taps along its major
// axis, or zero taps for the first level alone.
struct Detail {
    float lod;
    uint32_t taps;
    PrVec2 axis;
};

Detail detailOf(const Source& s, PrVec2 across, PrVec2 down) {
    float a = prF32Sqrt(across.x * across.x + across.y * across.y);
    float b = prF32Sqrt(down.x * down.x + down.y * down.y);
    float major = prF32Max(a, b);
    float minor = prF32Min(a, b);
    if (s.sampling != PrDrawSampling_Mipmap || s.levelCount < 2 || !(major > 1))
        return Detail{};
    constexpr float kSlack = float(kPrDrawAnisotropySlack);
    float ratio = minor > 0 ? prF32Ceil(major * kSlack / (minor * (kSlack + 1))) : float(kPrDrawMaxAnisotropy);
    uint32_t taps = uint32_t(prF32Clamp(ratio, 1, float(kPrDrawMaxAnisotropy)));
    float lod = prF32Clamp(prF32Log2(prF32Max(major / float(taps), minor)), 0, float(s.levelCount - 1));
    return Detail{lod, taps, a >= b ? across : down};
}

// A chunk's points in a source's texels, before its axes place them, and whether each samples at all.
struct Points {
    alignas(32) float u[kDrawCpuChunk];
    alignas(32) float v[kDrawCpuChunk];
    alignas(32) int32_t valid[kDrawCpuChunk];
    bool whole;                     // every point samples
};

// The filter that a level reads with.
enum { Filter_Nearest, Filter_Linear, Filter_Cubic };
typedef uint8_t Filter;

// Catmull-Rom weights of the four taps around a fraction.
PR_FORCE_INLINE void cubicWeights(F32x8 t, F32x8 (&w)[4]) {
    const F32x8 half = F32x8::splat(0.5f);
    const F32x8 t2 = t * t;
    const F32x8 t3 = t2 * t;
    w[0] = (t2 + t2 - t3 - t) * half;
    w[1] = (F32x8::splat(3) * t3 - F32x8::splat(5) * t2 + F32x8::splat(2)) * half;
    w[2] = (F32x8::splat(4) * t2 - F32x8::splat(3) * t3 + t) * half;
    w[3] = (t3 - t2) * half;
}

// A level of a source and its axes, as its texels' scale places them.
struct LevelOf {
    const DrawCpuLevel* texels;
    float scale;
    Axis ax;
    Axis ay;
};

LevelOf levelOf(const Source& s, uint32_t level) {
    const float scale = 1.0f / float(1u << level);
    const DrawCpuLevel& texels = s.levels[level];
    return LevelOf{
        &texels, scale,
        axisOf(s.originX, s.sizeX, s.periodX, s.modeX, s.clamped, scale, texels.width),
        axisOf(s.originY, s.sizeY, s.periodY, s.modeY, s.clamped, scale, texels.height),
    };
}

// The taps along y of points that lie on one row of texels, alike in every point: the rows of texels that they read, -1
// for none, and the second's weight.
struct RowTaps {
    int32_t rows[2];
    float fraction;
};

// Returns the taps along y of a level of a source at `v` texels of the first level, nearest or linearly.
RowTaps rowOf(const Source& s, const LevelOf& at, float v, bool linear) {
    I32x8 valid = I32x8::splat(-1);
    F32x8 at8 = place(at.ay, F32x8::splat(v * s.pointScale.y * at.scale), valid) + F32x8::splat(s.shift.y * at.scale);
    if (linear)
        at8 = at8 - F32x8::splat(0.5f);
    const F32x8 v0 = floor(at8);
    alignas(32) float fractions[8];
    alignas(32) int32_t first[8];
    alignas(32) int32_t second[8];
    (at8 - v0).store(fractions);
    select(valid, tapIndex(at.ay, v0), I32x8::splat(-1)).store(first);
    select(valid, tapIndex(at.ay, v0 + F32x8::splat(1)), I32x8::splat(-1)).store(second);
    return RowTaps{{first[0], second[0]}, fractions[0]};
}

// Reads sixteen texels of a level's row `row` from column `x`, decoded and premultiplied, or transparent without a row.
// Lanes past the row's end read nothing that a tap reads.
template <typename L>
PR_FORCE_INLINE void readTexels(const DrawCpuTexture& t, const DrawCpuLevel& level, int32_t row, int32_t x,
        typename L::V (&out)[4]) {
    if (row < 0) {
        for (uint32_t k = 0; k < 4; ++k)
            out[k] = L::zero();
        return;
    }
    const uint32_t bytes = t.format == PrPixelFormat_RgbaF16 ? 8 : t.format == PrPixelFormat_R8 ? 1 : 4;
    const uint8_t* at = level.data + size_t(row) * level.stride + size_t(x) * bytes;
    const bool opaque = t.alpha == PrTextureAlpha_None;
    if (uint32_t(x) + kDrawCpuChunk <= level.width) {
        decode<L>(t.format, t.alpha, at, opaque, out);
        return;
    }
    alignas(32) uint8_t staged[kDrawCpuChunk * 8] = {};
    prMemCopy(staged, at, size_t(level.width - uint32_t(x)) * bytes);
    decode<L>(t.format, t.alpha, staged, opaque, out);
}

// The most tap positions along a row that a run's window holds: a span's at up to two texels a pixel.
constexpr int32_t kRunWindow = 2 * int32_t(kDrawCpuSpan) + 2;

// A position along a row whose taps read nothing.
constexpr int32_t kNoPosition = INT32_MIN;

// Reads a chunk's taps along a row of texels, each lane's from its position along x, transparent for kNoPosition, and
// the row's along y, as fetch does: blended linearly by `fx` and `fy`, along y first.
template <typename L>
void readRowTaps(const DrawCpuTexture& t, const DrawCpuLevel& texels, const Axis& ax, const int32_t* rows, bool linear,
        const int32_t* positions, typename L::V fx, typename L::V fy, typename L::V (&out)[4]) {
    using V = typename L::V;
    const uint32_t taps = linear ? 2 : 1;
    alignas(32) int32_t xs[2][kDrawCpuChunk];
    for (uint32_t h = 0; h < kDrawCpuChunk; h += 8) {
        const I32x8 at = I32x8::load(positions + h);
        const I32x8 reads = ~equal(at, I32x8::splat(kNoPosition));
        for (uint32_t k = 0; k < taps; ++k)
            select(reads, tapIndex(ax, F32x8::from(at + I32x8::splat(int32_t(k)))), I32x8::splat(-1)).store(xs[k] + h);
    }
    alignas(32) uint8_t staged[4][kDrawCpuChunk * 8];
    const bool opaque = t.alpha == PrTextureAlpha_None;
    for (uint32_t r = 0; r < taps; ++r) {
        const uint8_t* row = rows[r] >= 0 ? texels.data + size_t(rows[r]) * texels.stride : nullptr;
        for (uint32_t k = 0; k < taps; ++k) {
            if (t.format == PrPixelFormat_RgbaF16)
                fetchRow<8>(row, xs[k], opaque, staged[2 * r + k]);
            else if (t.format == PrPixelFormat_R8)
                fetchRow<1>(row, xs[k], opaque, staged[2 * r + k]);
            else
                fetchRow<4>(row, xs[k], opaque, staged[2 * r + k]);
        }
    }
    if (!linear) {
        decode<L>(t.format, t.alpha, staged[0], false, out);
        return;
    }
    V c[4][4];
    for (uint32_t k = 0; k < 4; ++k)
        decode<L>(t.format, t.alpha, staged[k], false, c[k]);
    for (uint32_t k = 0; k < 4; ++k)
        out[k] = drawCpuLerp<L>(drawCpuLerp<L>(c[0][k], c[2][k], fy), drawCpuLerp<L>(c[1][k], c[3][k], fy), fx);
}

// Samples a level of a source's colors at `count` pixels of a row whose centers lie on one row of texels, nearest or
// linearly, into the planes: the first pixel's center at `u` texels of the first level along x, and each next one
// `step` further. Each pixel's taps along x lie at whole positions, which the axis places in the source, and the row's
// taps along y are alike in every pixel. So lowp reads each position that the run's taps span once, its texels decoded
// and the rows blended, into a window, and then each pixel's pair of positions from the window: the same sums in the
// same order as reading each pixel's texels. Pixels that step one texel each along an axis that neither repeats nor
// reflects read, where a chunk's texels are a run of the source's, that run in place.
template <typename L>
void sampleRow(const Source& s, const LevelOf& level, const RowTaps& along, bool linear, float u, float step,
        uint32_t count, DrawCpuColors<L>& out) {
    using V = typename L::V;
    const DrawCpuTexture& t = *s.texture;
    const DrawCpuLevel& texels = *level.texels;
    const Axis& ax = level.ax;
    const int32_t* rows = along.rows;
    const float scale = s.pointScale.x * level.scale;
    const float shift = s.shift.x * level.scale;
    const V fy = drawCpuWeights<L>(Highp::splat(along.fraction));
    // `n` pixels from pixel `first` of the run, into the planes from `into`.
    auto sample = [&](uint32_t first, uint32_t n) {
        // Each pixel's first tap's position along x, and the second's weight.
        static const float kSteps[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        alignas(32) int32_t positions[kDrawCpuSpan + kDrawCpuChunk];
        alignas(32) float weights[kDrawCpuSpan + kDrawCpuChunk];
        I32x8 low = I32x8::splat(INT32_MAX);
        I32x8 high = I32x8::splat(kNoPosition);
        for (uint32_t i = 0; i < alignUp(n, kDrawCpuChunk); i += 8) {
            I32x8 valid = I32x8::splat(-1);
            const F32x8 lanes = F32x8::splat(float(first + i)) + F32x8::load(kSteps);
            F32x8 x = place(ax, (F32x8::splat(step) * lanes + F32x8::splat(u)) * F32x8::splat(scale), valid) +
                F32x8::splat(shift);
            if (linear)
                x = x - F32x8::splat(0.5f);
            const F32x8 x0 = floor(x);
            (x - x0).store(weights + i);
            const I32x8 position = select(valid, I32x8::fromTruncated(x0), I32x8::splat(kNoPosition));
            position.store(positions + i);
            low = min(low, select(valid, position, I32x8::splat(INT32_MAX)));
            high = max(high, position);
        }
        alignas(32) int32_t ends[2][8];
        low.store(ends[0]);
        high.store(ends[1]);
        int32_t from = INT32_MAX;
        int32_t to = kNoPosition;
        for (uint32_t k = 0; k < 8; ++k) {
            from = ends[0][k] < from ? ends[0][k] : from;
            to = ends[1][k] > to ? ends[1][k] : to;
        }
        const int32_t span = to - from + (linear ? 2 : 1);
        if constexpr (isSame<L, DrawCpuLowp>) {
            if (from <= to && span <= kRunWindow) {
                // The window's texels, as premultiplied bytes, and transparent ones past them for taps that read none.
                alignas(32) uint8_t window[(kRunWindow + kDrawCpuChunk + 2) * 4];
                static const int32_t kLanes[8] = {0, 1, 2, 3, 4, 5, 6, 7};
                for (int32_t p = 0; p < span; p += int32_t(kDrawCpuChunk)) {
                    alignas(32) int32_t xs[kDrawCpuChunk];
                    I32x8 apart = I32x8::splat(0);
                    for (uint32_t h = 0; h < kDrawCpuChunk; h += 8) {
                        const I32x8 q = I32x8::splat(from + p + int32_t(h)) + I32x8::load(kLanes);
                        const I32x8 index = tapIndex(ax, F32x8::from(q));
                        index.store(xs + h);
                        apart = apart | (index ^ (I32x8::splat(xs[0] + int32_t(h)) + I32x8::load(kLanes)));
                    }
                    const bool run = xs[0] >= 0 && !any(apart) && uint32_t(xs[0]) + kDrawCpuChunk <= texels.width;
                    V c[2][4];
                    for (uint32_t r = 0; r < (linear ? 2u : 1u); ++r) {
                        if (run) {
                            readTexels<L>(t, texels, rows[r], xs[0], c[r]);
                            continue;
                        }
                        const uint8_t* row = rows[r] >= 0 ? texels.data + size_t(rows[r]) * texels.stride : nullptr;
                        const bool opaque = t.alpha == PrTextureAlpha_None;
                        alignas(32) uint8_t staged[kDrawCpuChunk * 8];
                        if (t.format == PrPixelFormat_RgbaF16)
                            fetchRow<8>(row, xs, opaque, staged);
                        else if (t.format == PrPixelFormat_R8)
                            fetchRow<1>(row, xs, opaque, staged);
                        else
                            fetchRow<4>(row, xs, opaque, staged);
                        decode<L>(t.format, t.alpha, staged, false, c[r]);
                    }
                    U8x16 bytes[4];
                    for (uint32_t k = 0; k < 4; ++k)
                        bytes[k] = L::toBytes(linear ? drawCpuLerp<L>(c[0][k], c[1][k], fy) : c[0][k]);
                    storeInterleaved<4>(window + p * 4, bytes);
                }
                prMemZero(window + span * 4, 8);
                for (uint32_t i = 0; i < n; i += kDrawCpuChunk) {
                    // Each pixel's texels from the window: as pairs for linear taps, and the transparent pair past the
                    // window's texels for taps that read none.
                    alignas(32) uint8_t staged[kDrawCpuChunk * 8];
                    auto gather = [&](auto texel) {
                        for (uint32_t k = 0; k < kDrawCpuChunk; ++k) {
                            const int32_t position = positions[i + k];
                            prMemCopy(staged + k * sizeof(texel), window + (position != kNoPosition ? position - from : span) * 4,
                                sizeof(texel));
                        }
                    };
                    if (linear)
                        gather(uint64_t(0));
                    else
                        gather(uint32_t(0));
                    V c[4];
                    if (!linear) {
                        decode<L>(PrPixelFormat_Rgba8, PrTextureAlpha_Premultiplied, staged, false, c);
                    } else {
                        U8x16 pairs[2][4];
                        loadInterleaved<4>(staged, pairs[0]);
                        loadInterleaved<4>(staged + 64, pairs[1]);
                        const V fx = drawCpuWeights<L>(Highp::load(weights + i));
                        for (uint32_t k = 0; k < 4; ++k) {
                            c[k] = drawCpuLerp<L>(L::fromBytes(unzipEven(pairs[0][k], pairs[1][k])),
                                L::fromBytes(unzipOdd(pairs[0][k], pairs[1][k])), fx);
                        }
                    }
                    for (uint32_t k = 0; k < 4; ++k)
                        L::store(out.planes[k] + first + i, c[k]);
                }
                return;
            }
        }
        for (uint32_t i = 0; i < n; i += kDrawCpuChunk) {
            V c[4];
            readRowTaps<L>(t, texels, ax, rows, linear, positions + i, drawCpuWeights<L>(Highp::load(weights + i)), fy, c);
            for (uint32_t k = 0; k < 4; ++k)
                L::store(out.planes[k] + first + i, c[k]);
        }
    };
    if (!linear && rows[0] >= 0 && ax.mode == PrDrawExtend_Pad && step * scale == 1) {
        // The chunks whose sixteen texels from the first pixel's on lie in the source and the level read in place, and
        // the pixels before and after them as any: the chunks from `i` that start at least `lo` pixels and at most `hi`
        // into the run.
        const int32_t chunk = int32_t(kDrawCpuChunk);
        const int32_t start = int32_t(prF32Floor(u * scale + shift));
        const int32_t column = int32_t(prF32Floor(ax.origin + (float(start) + 0.5f)));
        auto most = [](int32_t a, int32_t b) { return a > b ? a : b; };
        auto least = [](int32_t a, int32_t b) { return a < b ? a : b; };
        const int32_t lo = most(most(-start, ax.first - column), 0);
        const int32_t hi = least(least(int32_t(prF32Floor(ax.size)) - start, ax.last + 1 - column),
            int32_t(texels.width) - column) - chunk;
        const int32_t i = int32_t(alignUp(uint32_t(lo), kDrawCpuChunk));
        const int32_t end = hi < i ? i : least((hi / chunk + 1) * chunk, int32_t(alignUp(count, kDrawCpuChunk)));
        if (end > i) {
            if (i > 0)
                sample(0, uint32_t(i));
            for (int32_t k = i; k < end; k += chunk) {
                V c[4];
                readTexels<L>(t, texels, rows[0], column + k, c);
                for (uint32_t n = 0; n < 4; ++n)
                    L::store(out.planes[n] + uint32_t(k), c[n]);
            }
            if (uint32_t(end) < count)
                sample(uint32_t(end), count - uint32_t(end));
            return;
        }
    }
    sample(0, count);
}

template <typename L>
void sampleLevel(const Source& s, const LevelOf& at, Filter filter, const Points& p, typename L::V (&out)[4]) {
    using V = typename L::V;
    const float scale = at.scale;
    const DrawCpuLevel& texels = *at.texels;
    const Axis& ax = at.ax;
    const Axis& ay = at.ay;
    const uint32_t taps = filter == Filter_Nearest ? 1 : filter == Filter_Linear ? 2 : 4;
    alignas(32) int32_t xs[4][kDrawCpuChunk];
    alignas(32) int32_t ys[4][kDrawCpuChunk];
    alignas(32) float wx[4][kDrawCpuChunk];
    alignas(32) float wy[4][kDrawCpuChunk];
    for (uint32_t h = 0; h < kDrawCpuChunk; h += 8) {
        I32x8 valid = I32x8::load(p.valid + h);
        F32x8 u = place(ax, F32x8::load(p.u + h) * F32x8::splat(s.pointScale.x * scale), valid) + F32x8::splat(s.shift.x * scale);
        F32x8 v = place(ay, F32x8::load(p.v + h) * F32x8::splat(s.pointScale.y * scale), valid) + F32x8::splat(s.shift.y * scale);
        if (filter != Filter_Nearest) {
            u = u - F32x8::splat(0.5f);
            v = v - F32x8::splat(0.5f);
        }
        const F32x8 u0 = floor(u);
        const F32x8 v0 = floor(v);
        const F32x8 fu = u - u0;
        const F32x8 fv = v - v0;
        F32x8 weightsX[4];
        F32x8 weightsY[4];
        F32x8 start = F32x8::splat(0);
        if (filter == Filter_Nearest) {
            weightsX[0] = weightsY[0] = F32x8::splat(1);
        } else if (filter == Filter_Linear) {
            weightsX[0] = F32x8::splat(1) - fu;
            weightsX[1] = fu;
            weightsY[0] = F32x8::splat(1) - fv;
            weightsY[1] = fv;
        } else {
            cubicWeights(fu, weightsX);
            cubicWeights(fv, weightsY);
            start = F32x8::splat(-1);
        }
        for (uint32_t k = 0; k < taps; ++k) {
            const F32x8 step = start + F32x8::splat(float(k));
            select(valid, tapIndex(ax, u0 + step), I32x8::splat(-1)).store(xs[k] + h);
            select(valid, tapIndex(ay, v0 + step), I32x8::splat(-1)).store(ys[k] + h);
            // Nearest reads weigh nothing, and linear ones by the second tap's weights.
            if (filter == Filter_Cubic || (filter == Filter_Linear && k == 1)) {
                weightsX[k].store(wx[k] + h);
                weightsY[k].store(wy[k] + h);
            }
        }
    }
    // Every tap reads a texel where every point samples and each axis reads one wherever a tap lies.
    auto reads = [](const Axis& a) {
        return a.mode == PrDrawExtend_Pad || (!a.clamped && !(a.period > a.size));
    };
    const bool checked = !p.whole || !reads(ax) || !reads(ay);
    auto read = [&](uint32_t i, uint32_t j, V (&c)[4]) {
        if constexpr (isSame<L, Highp>) {
            if (s.channels != 0) {
                gatherPlane(*s.texture, texels, s.channels, xs[i], ys[j], c);
                return;
            }
        }
        gather<L>(*s.texture, texels, xs[i], ys[j], checked, c);
    };
    if (filter == Filter_Nearest) {
        read(0, 0, out);
        return;
    }
    if (filter == Filter_Linear) {
        const V fx = drawCpuWeights<L>(Highp::load(wx[1]));
        const V fy = drawCpuWeights<L>(Highp::load(wy[1]));
        V c[4][4];
        read(0, 0, c[0]);
        read(1, 0, c[1]);
        read(0, 1, c[2]);
        read(1, 1, c[3]);
        for (uint32_t k = 0; k < 4; ++k)
            out[k] = drawCpuLerp<L>(drawCpuLerp<L>(c[0][k], c[2][k], fy), drawCpuLerp<L>(c[1][k], c[3][k], fy), fx);
        return;
    }
    if constexpr (isSame<L, Highp>) {
        // The cubic rings past what it read: each channel stays within the taps' range.
        V low[4];
        V high[4];
        for (uint32_t k = 0; k < 4; ++k) {
            out[k] = Highp::zero();
            low[k] = Highp::splat(kPrF32Infinity);
            high[k] = Highp::splat(-kPrF32Infinity);
        }
        for (uint32_t j = 0; j < 4; ++j) {
            for (uint32_t i = 0; i < 4; ++i) {
                V c[4];
                read(i, j, c);
                const V w = Highp::load(wx[i]) * Highp::load(wy[j]);
                for (uint32_t k = 0; k < 4; ++k) {
                    out[k] = out[k] + c[k] * w;
                    low[k] = Highp::least(low[k], c[k]);
                    high[k] = Highp::most(high[k], c[k]);
                }
            }
        }
        for (uint32_t k = 0; k < 4; ++k)
            out[k] = Highp::least(Highp::most(out[k], low[k]), high[k]);
    }
}

// Samples a level of a picture of Y'CbCr: its planes, each as an image is, then converted, since conversion is affine
// and so commutes with filtering. The picture is opaque where its luma covers.
void sampleYcbcr(const Source& s, Filter filter, const Points& p, Highp::V (&out)[4]) {
    const DrawCpuTexture& t = *s.texture;
    Highp::V y[4];
    const Source luma = planeOf(s, t.levels, 1, PrVec2{1, 1}, PrVec2{0, 0});
    sampleLevel<Highp>(luma, levelOf(luma, 0), filter, p, y);
    Highp::V chroma[4];
    const Source blue = planeOf(s, &t.chroma[0], t.chromaCount == 1 ? 2 : 1, t.chromaScale, t.chromaShift);
    sampleLevel<Highp>(blue, levelOf(blue, 0), filter, p, chroma);
    Highp::V cr = chroma[0];
    Highp::V crAlpha = chroma[3];
    if (t.chromaCount == 2) {
        Highp::V second[4];
        const Source red = planeOf(s, &t.chroma[1], 1, t.chromaScale, t.chromaShift);
        sampleLevel<Highp>(red, levelOf(red, 0), filter, p, second);
        cr = second[0];
        crAlpha = second[3];
    } else {
        cr = chroma[1];
    }
    auto ratio = [](F32x8 v, F32x8 a) { return select(greaterThan(a, F32x8::splat(0)), v / a, F32x8::splat(0)); };
    for (uint32_t h = 0; h < 2; ++h) {
        auto lanes = [&](const Highp::V& v) { return h == 0 ? v.lo : v.hi; };
        const F32x8 ya = lanes(y[3]);
        const F32x8 samples[3] = {
            ratio(lanes(y[0]), ya), ratio(lanes(chroma[0]), lanes(chroma[3])), ratio(lanes(cr), lanes(crAlpha)),
        };
        for (uint32_t row = 0; row < 3; ++row) {
            const float* m = t.matrix + row * 4;
            F32x8 c = F32x8::splat(m[0]) * samples[0] + F32x8::splat(m[1]) * samples[1] +
                F32x8::splat(m[2]) * samples[2] + F32x8::splat(m[3]);
            c = min(max(c, F32x8::splat(0)), F32x8::splat(1)) * ya;
            (h == 0 ? out[row].lo : out[row].hi) = c;
        }
        (h == 0 ? out[3].lo : out[3].hi) = ya;
    }
}

// The chunks of a span that a source samples: `count` pixels of row `y` from `x`, into the span's planes, which the
// sampler may write a chunk past.
template <typename L>
void sampleRun(const Source& s, const DrawCpuImage& image, int32_t x, int32_t y, uint32_t count,
        const PrVec2* PR_NULLABLE points, const DrawCpuFootprint* PR_NULLABLE footprints, DrawCpuColors<L>& out) {
    using V = typename L::V;
    const DrawCpuTexture& t = *s.texture;
    // Pixels' centers to texels of the first level, from the tile's top left, for an affine map.
    PrAffine2 toTexels{};
    if (image.affine) {
        const PrAffine2& m = image.toBrush;
        toTexels = PrAffine2{
            m.a * s.scale.x, m.b * s.scale.y, m.c * s.scale.x, m.d * s.scale.y,
            (m.e - s.tile.left) * s.scale.x, (m.f - s.tile.top) * s.scale.y,
        };
    }
    // An affine map gives every pixel one footprint, and so one detail.
    Detail uniform{};
    bool shared = image.affine || footprints == nullptr;
    if (image.affine)
        uniform = detailOf(s, PrVec2{toTexels.a, toTexels.b}, PrVec2{toTexels.c, toTexels.d});
    Filter filter = Filter_Linear;
    if (s.sampling == PrDrawSampling_Nearest)
        filter = Filter_Nearest;
    else if (s.sampling == PrDrawSampling_Cubic)
        filter = Filter_Cubic;
    if (filter == Filter_Linear && image.affine && uniform.taps == 0 && toTexels.a == 1 && toTexels.b == 0 &&
            toTexels.c == 0 && toTexels.d == 1 && toTexels.e == prF32Floor(toTexels.e) &&
            toTexels.f == prF32Floor(toTexels.f)) {
        // Reading linearly at texel centers reads the nearest texel.
        filter = Filter_Nearest;
    }
    const float cy = float(y) + 0.5f;
    static const float kSteps[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    auto pointsOf = [&](uint32_t i, Points& p) {
        if (image.affine) {
            const float cx = float(x + int32_t(i)) + 0.5f;
            for (uint32_t h = 0; h < kDrawCpuChunk; h += 8) {
                const F32x8 lanes = F32x8::splat(cx) + F32x8::load(kSteps + h);
                (F32x8::splat(toTexels.a) * lanes + F32x8::splat(toTexels.c * cy + toTexels.e)).store(p.u + h);
                (F32x8::splat(toTexels.b) * lanes + F32x8::splat(toTexels.d * cy + toTexels.f)).store(p.v + h);
                I32x8::splat(-1).store(p.valid + h);
            }
            p.whole = true;
            return;
        }
        p.whole = false;
        for (uint32_t k = 0; k < kDrawCpuChunk; ++k) {
            PrVec2 b = i + k < count ? points[i + k] : PrVec2{kPrF32Nan, kPrF32Nan};
            bool valid = !prF32IsNan(b.x);
            p.u[k] = valid ? (b.x - s.tile.left) * s.scale.x : 0;
            p.v[k] = valid ? (b.y - s.tile.top) * s.scale.y : 0;
            p.valid[k] = valid ? -1 : 0;
        }
    };
    const bool direct = shared && uniform.taps <= 1 && filter != Filter_Cubic && s.channels == 0 && !t.planar;
    if (direct) {
        // One level, or two mixed, read alike by every pixel, in the form.
        uint32_t levels[2] = {0, 0};
        uint32_t levelCount = 1;
        float mix = 0;
        if (uniform.taps == 1) {
            levels[0] = uint32_t(uniform.lod);
            mix = uniform.lod - float(levels[0]);
            if (mix > 0 && levels[0] + 1 < s.levelCount) {
                levels[1] = levels[0] + 1;
                levelCount = 2;
            }
        }
        const Filter levelFilter = uniform.taps == 1 ? Filter_Linear : filter;
        const V weight = drawCpuWeights<L>(Highp::splat(mix));
        const LevelOf first = levelOf(s, levels[0]);
        const LevelOf second = levelOf(s, levels[1]);
        // A map along the axes places the run on one row of texels of each level.
        const bool row = image.affine && toTexels.b == 0;
        const bool linear = levelFilter == Filter_Linear;
        const float v = toTexels.d * cy + toTexels.f;
        RowTaps rows[2] = {};
        for (uint32_t k = 0; k < levelCount && row; ++k)
            rows[k] = rowOf(s, k == 0 ? first : second, v, linear);
        // Each level's colors of the run, and the second's mixed into the first's.
        auto sample = [&](const LevelOf& level, const RowTaps& taps, DrawCpuColors<L>& colors) {
            if (row) {
                const float u = toTexels.a * (float(x) + 0.5f) + toTexels.c * cy + toTexels.e;
                sampleRow<L>(s, level, taps, linear, u, toTexels.a, count, colors);
                return;
            }
            for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
                Points p;
                pointsOf(i, p);
                V c[4];
                sampleLevel<L>(s, level, levelFilter, p, c);
                for (uint32_t k = 0; k < 4; ++k)
                    L::store(colors.planes[k] + i, c[k]);
            }
        };
        sample(first, rows[0], out);
        if (levelCount == 2) {
            DrawCpuColors<L> mixed;
            sample(second, rows[1], mixed);
            for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
                for (uint32_t k = 0; k < 4; ++k) {
                    typename L::Scalar* c = out.planes[k] + i;
                    L::store(c, drawCpuLerp<L>(L::load(c), L::load(mixed.planes[k] + i), weight));
                }
            }
        }
        return;
    }
    // Any footprint, filter and texture, in floats: each pixel's taps along its major axis, each read at the two levels
    // about its detail, weighed lane by lane.
    for (uint32_t i = 0; i < count; i += kDrawCpuChunk) {
        Points p;
        pointsOf(i, p);
        alignas(32) float lodLow[kDrawCpuChunk];
        alignas(32) float mixes[kDrawCpuChunk];
        alignas(32) float tapCounts[kDrawCpuChunk];
        alignas(32) float axisX[kDrawCpuChunk];
        alignas(32) float axisY[kDrawCpuChunk];
        uint32_t most = 1;
        uint32_t levelMask = 0;
        for (uint32_t k = 0; k < kDrawCpuChunk; ++k) {
            Detail d = uniform;
            if (!shared && i + k < count) {
                const DrawCpuFootprint& f = footprints[i + k];
                d = detailOf(s, PrVec2{f.across.x * s.scale.x, f.across.y * s.scale.y},
                    PrVec2{f.down.x * s.scale.x, f.down.y * s.scale.y});
            }
            uint32_t low = uint32_t(d.lod);
            float mix = d.lod - float(low);
            if (!(mix > 0) || low + 1 >= s.levelCount)
                mix = 0;
            lodLow[k] = float(low);
            mixes[k] = mix;
            tapCounts[k] = float(d.taps < 1 ? 1 : d.taps);
            axisX[k] = d.axis.x;
            axisY[k] = d.axis.y;
            most = d.taps > most ? d.taps : most;
            if (p.valid[k] != 0) {
                levelMask |= 1u << low;
                if (mix > 0)
                    levelMask |= 1u << (low + 1);
            }
        }
        Highp::V sum[4];
        for (uint32_t k = 0; k < 4; ++k)
            sum[k] = Highp::zero();
        for (uint32_t j = 0; j < most; ++j) {
            Points tap = p;
            alignas(32) float share[kDrawCpuChunk];
            for (uint32_t k = 0; k < kDrawCpuChunk; ++k) {
                const float n = tapCounts[k];
                const bool reads = float(j) < n;
                const float along = (float(j) + 0.5f) / n - 0.5f;
                tap.u[k] = p.u[k] + axisX[k] * along;
                tap.v[k] = p.v[k] + axisY[k] * along;
                share[k] = reads && p.valid[k] != 0 ? 1 / n : 0;
            }
            for (uint32_t level = 0; level < kDrawCpuMaxLevels; ++level) {
                if ((levelMask & (1u << level)) == 0)
                    continue;
                alignas(32) float weights[kDrawCpuChunk];
                bool any = false;
                for (uint32_t k = 0; k < kDrawCpuChunk; ++k) {
                    const float low = lodLow[k];
                    float w = float(level) == low ? 1 - mixes[k] : float(level) == low + 1 ? mixes[k] : 0;
                    weights[k] = w * share[k];
                    any = any || weights[k] != 0;
                }
                if (!any)
                    continue;
                Highp::V c[4];
                if (t.planar)
                    sampleYcbcr(s, filter, tap, c);
                else
                    sampleLevel<Highp>(s, levelOf(s, level), filter, tap, c);
                const Highp::V w = Highp::load(weights);
                for (uint32_t k = 0; k < 4; ++k)
                    sum[k] = sum[k] + c[k] * w;
            }
        }
        for (uint32_t k = 0; k < 4; ++k)
            L::store(out.planes[k] + i, L::fromFloats(sum[k]));
    }
}

} // namespace

bool drawCpuImagePrepare(DrawCpuImage& out, const DrawCpuImageSource& source, const PrAffine2* PR_NULLABLE toBrush) {
    out.source = source;
    out.affine = toBrush != nullptr;
    out.toBrush = toBrush != nullptr ? *toBrush : PrAffine2{};
    const DrawCpuTexture& t = *source.texture;
    if (t.levelCount == 0 || t.levels[0].data == nullptr)
        return false;
    return prRectWidth(source.tile) > 0 && prRectHeight(source.tile) > 0 && prRectWidth(source.texels) > 0 &&
        prRectHeight(source.texels) > 0;
}

template <typename L>
void drawCpuImageSpan(const DrawCpuImage& image, int32_t x, int32_t y, const PrVec2* PR_NULLABLE points,
        const DrawCpuFootprint* PR_NULLABLE footprints, uint32_t count, DrawCpuColors<L>& out) {
    sampleRun<L>(sourceOf(image.source), image, x, y, count, points, footprints, out);
}

template void drawCpuImageSpan(const DrawCpuImage&, int32_t, int32_t, const PrVec2*, const DrawCpuFootprint*,
    uint32_t, DrawCpuColors<DrawCpuLowp>&);
template void drawCpuImageSpan(const DrawCpuImage&, int32_t, int32_t, const PrVec2*, const DrawCpuFootprint*,
    uint32_t, DrawCpuColors<DrawCpuHighp>&);

void drawCpuTextureMips(DrawCpuTexture& texture, uint8_t* PR_NULLABLE (&storage)[kDrawCpuMaxLevels]) {
    const uint32_t bytes = prPixelFormatSize(texture.format);
    while (texture.levelCount < kDrawCpuMaxLevels) {
        const DrawCpuLevel above = texture.levels[texture.levelCount - 1];
        if (above.width <= 1 && above.height <= 1)
            break;
        DrawCpuLevel level{};
        level.width = above.width > 1 ? above.width / 2 : 1;
        level.height = above.height > 1 ? above.height / 2 : 1;
        level.stride = size_t(level.width) * bytes;
        uint8_t*& data = storage[texture.levelCount];
        prMemoryFree(data);
        data = static_cast<uint8_t*>(prMemoryAlloc(level.stride * level.height));
        prImageMipLevel(PrPixelView{above.data, above.stride, {above.width, above.height}},
            PrPixels{data, level.stride, {level.width, level.height}}, texture.format);
        level.data = data;
        texture.levels[texture.levelCount++] = level;
    }
}

} // namespace pr_impl

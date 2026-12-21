// Filter steps for the CPU executor. A pass's steps compute in bands of rows, which the pool's threads take: each step
// reads its inputs as images of premultiplied RGBA floats over the pixels that the band needs, computes its part of the
// band, and keeps it for the steps after it, of which the last writes its surface. No step holds more than a band.

#include "draw/backends/cpu/src/draw_cpu_steps.h"

#include "pr/alloc.h"
#include "pr/color_space.h"
#include "pr/draw_filter.h"
#include "pr/float.h"
#include "pr/image_process.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

namespace pr_impl {
namespace {

// The mask for indices into the noise lattice, and the shift that keeps points positive.
constexpr int32_t kLatticeMask = kPrImageNoiseLattice - 1;
constexpr int32_t kPerlinShift = 0x1000;

// Premultiplied RGBA over `box`, transparent outside it.
struct Image {
    float* PR_NULLABLE data;
    PrIRect box;

    float* at(int32_t x, int32_t y) const {
        return data + (size_t(y - box.top) * size_t(prIRectWidth(box)) + size_t(x - box.left)) * 4;
    }
    bool holds(int32_t x, int32_t y) const {
        return x >= box.left && x < box.right && y >= box.top && y < box.bottom;
    }
    // Writes the pixel at (x, y), transparent outside the box.
    void read(int32_t x, int32_t y, float out[4]) const {
        if (!holds(x, y)) {
            out[0] = out[1] = out[2] = out[3] = 0;
            return;
        }
        prMemCopy(out, at(x, y), 4 * sizeof(float));
    }
};

Image newImage(PrIRect box) {
    if (prIRectIsEmpty(box))
        box = PrIRect{0, 0, 0, 0};
    size_t count = size_t(prIRectWidth(box)) * size_t(prIRectHeight(box)) * 4;
    return Image{static_cast<float*>(prMemoryAllocZeroed(count * sizeof(float) + sizeof(float))), box};
}

void release(Image& image) {
    prMemoryFree(image.data);
    image.data = nullptr;
}

// Reads the view over `box`.
Image readImage(const DrawCpuView* PR_NULLABLE view, PrIRect box) {
    Image image = newImage(box);
    if (view == nullptr)
        return image;
    uint32_t width = uint32_t(prIRectWidth(image.box));
    DrawCpuColors<DrawCpuHighp> colors;
    for (int32_t y = image.box.top; y < image.box.bottom; ++y) {
        for (uint32_t start = 0; start < width; start += kDrawCpuSpan) {
            uint32_t count = width - start < kDrawCpuSpan ? width - start : kDrawCpuSpan;
            drawCpuViewColors(*view, image.box.left + int32_t(start), y, count, colors);
            float* row = image.at(image.box.left + int32_t(start), y);
            for (uint32_t i = 0; i < count; ++i) {
                for (uint32_t k = 0; k < 4; ++k)
                    row[i * 4 + k] = colors.planes[k][i];
            }
        }
    }
    return image;
}

// Returns the index that `edge` reads for `i` along an axis of `count` pixels from zero, or -1 for none.
int32_t edgeIndex(int32_t i, int32_t count, PrImageEdgeMode edge) {
    if (i >= 0 && i < count)
        return i;
    if (count <= 0)
        return -1;
    if (edge == PrImageEdgeMode_Duplicate)
        return i < 0 ? 0 : count - 1;
    if (edge == PrImageEdgeMode_Wrap)
        return ((i % count) + count) % count;
    if (edge == PrImageEdgeMode_Mirror) {
        int32_t period = count * 2;
        int32_t at = ((i % period) + period) % period;
        return at < count ? at : period - 1 - at;
    }
    return -1;
}

// The pixels that an edge mode reads beyond a rectangle.
struct Edges {
    PrIRect rect;
    PrImageEdgeMode mode;
};

Edges edgesOf(const float* values, PrImageEdgeMode mode) {
    PrRect r{values[0], values[1], values[2], values[3]};
    return Edges{prIRectRoundOut(r), mode};
}

// Reads the image at (x, y) as the edges say.
void readEdged(const Image& image, const Edges& edges, int32_t x, int32_t y, float out[4]) {
    const PrIRect& r = edges.rect;
    int32_t sx = edgeIndex(x - r.left, int32_t(prIRectWidth(r)), edges.mode);
    int32_t sy = edgeIndex(y - r.top, int32_t(prIRectHeight(r)), edges.mode);
    if (sx < 0 || sy < 0) {
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    }
    image.read(r.left + sx, r.top + sy, out);
}

// The pixels that reading `needed` through the edges reads.
PrIRect edgedRegion(PrIRect needed, const Edges& edges) {
    return edges.mode == PrImageEdgeMode_None ? prIRectIntersect(needed, edges.rect) : edges.rect;
}

void unpremultiply(const float* p, float out[4]) {
    out[3] = prF32Clamp(p[3], 0, 1);
    for (uint32_t c = 0; c < 3; ++c)
        out[c] = out[3] > 0 ? prF32Clamp(p[c] / out[3], 0, 1) : 0;
}

void premultiply(const float straight[4], float* out) {
    float a = prF32Clamp(straight[3], 0, 1);
    for (uint32_t c = 0; c < 3; ++c)
        out[c] = prF32Clamp(straight[c], 0, 1) * a;
    out[3] = a;
}

// Returns a straight color, premultiplied.
void tint(const float* straight, float out[4]) {
    float a = prF32Clamp(straight[3], 0, 1);
    for (uint32_t c = 0; c < 3; ++c)
        out[c] = straight[c] * a;
    out[3] = a;
}

// Reads the image bilinearly at (u, v) pixels, transparent outside it.
void readLinear(const Image& image, float u, float v, float out[4]) {
    float fu = u - 0.5f;
    float fv = v - 0.5f;
    int32_t x0 = int32_t(prF32Floor(fu));
    int32_t y0 = int32_t(prF32Floor(fv));
    float tx = fu - float(x0);
    float ty = fv - float(y0);
    float c00[4];
    float c10[4];
    float c01[4];
    float c11[4];
    image.read(x0, y0, c00);
    image.read(x0 + 1, y0, c10);
    image.read(x0, y0 + 1, c01);
    image.read(x0 + 1, y0 + 1, c11);
    for (uint32_t k = 0; k < 4; ++k) {
        float upper = c00[k] + (c10[k] - c00[k]) * tx;
        float lower = c01[k] + (c11[k] - c01[k]) * tx;
        out[k] = upper + (lower - upper) * ty;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Transfer functions

float transfer(const float* t, float c) {
    PrDrawTransferKind kind = PrDrawTransferKind(t[0]);
    uint32_t count = uint32_t(t[6]);
    const float* values = t + 7;
    switch (kind) {
        case PrDrawTransferKind_Table: {
            if (count == 0)
                return c;
            if (count == 1)
                return values[0];
            float at = c * float(count - 1);
            float clamped = prF32Clamp(at, 0, float(count - 2));
            uint32_t k = uint32_t(clamped);
            return values[k] + (at - float(k)) * (values[k + 1] - values[k]);
        }
        case PrDrawTransferKind_Discrete: {
            if (count == 0)
                return c;
            uint32_t k = uint32_t(prF32Max(c, 0) * float(count));
            return values[k >= count ? count - 1 : k];
        }
        case PrDrawTransferKind_Linear:
            return t[1] * c + t[2];
        case PrDrawTransferKind_Gamma:
            return t[3] * prF32Pow(c, t[4]) + t[5];
        default:
            return c;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Noise

struct Stitch {
    int32_t width;
    int32_t height;
    int32_t wrapX;
    int32_t wrapY;
};

float sCurve(float t) {
    return t * t * (3 - 2 * t);
}

// Returns the noise of one channel at a point of noise space. Stitching wraps the lattice points before they are masked
// into the lattice, since its bounds lie beyond the mask.
float noise2(const PrImageNoise& n, uint32_t channel, float vx, float vy, const Stitch* PR_NULLABLE s) {
    float t = vx + kPerlinShift;
    int32_t bx0 = int32_t(t);
    int32_t bx1 = bx0 + 1;
    float rx0 = t - float(int32_t(t));
    float rx1 = rx0 - 1;
    t = vy + kPerlinShift;
    int32_t by0 = int32_t(t);
    int32_t by1 = by0 + 1;
    float ry0 = t - float(int32_t(t));
    float ry1 = ry0 - 1;
    if (s != nullptr) {
        if (bx0 >= s->wrapX)
            bx0 -= s->width;
        if (bx1 >= s->wrapX)
            bx1 -= s->width;
        if (by0 >= s->wrapY)
            by0 -= s->height;
        if (by1 >= s->wrapY)
            by1 -= s->height;
    }
    bx0 &= kLatticeMask;
    bx1 &= kLatticeMask;
    by0 &= kLatticeMask;
    by1 &= kLatticeMask;
    int32_t i = n.lattice[bx0];
    int32_t j = n.lattice[bx1];
    int32_t b00 = n.lattice[i + by0];
    int32_t b10 = n.lattice[j + by0];
    int32_t b01 = n.lattice[i + by1];
    int32_t b11 = n.lattice[j + by1];
    float sx = sCurve(rx0);
    float sy = sCurve(ry0);
    const float* q = n.gradients[channel][b00];
    float u = rx0 * q[0] + ry0 * q[1];
    q = n.gradients[channel][b10];
    float v = rx1 * q[0] + ry0 * q[1];
    float a = u + sx * (v - u);
    q = n.gradients[channel][b01];
    u = rx0 * q[0] + ry1 * q[1];
    q = n.gradients[channel][b11];
    v = rx1 * q[0] + ry1 * q[1];
    float b = u + sx * (v - u);
    return a + sy * (b - a);
}

// Returns the turbulence of one channel at a point of the filter's space, stitched over the tile.
float turbulence(const PrImageNoise& n, uint32_t channel, PrVec2 point, PrVec2 frequency, uint32_t octaves,
        PrDrawTurbulenceKind kind, bool stitching, PrRect tile) {
    Stitch stitch{};
    const Stitch* s = nullptr;
    if (stitching) {
        float tileWidth = prRectWidth(tile);
        float tileHeight = prRectHeight(tile);
        auto adjust = [](float f, float size) {
            if (f == 0 || size <= 0)
                return f;
            float low = prF32Floor(size * f) / size;
            float high = prF32Ceil(size * f) / size;
            return low > 0 && f / low < high / f ? low : high;
        };
        frequency.x = adjust(frequency.x, tileWidth);
        frequency.y = adjust(frequency.y, tileHeight);
        stitch.width = int32_t(tileWidth * frequency.x + 0.5f);
        stitch.wrapX = int32_t(tile.left * frequency.x + kPerlinShift + float(stitch.width));
        stitch.height = int32_t(tileHeight * frequency.y + 0.5f);
        stitch.wrapY = int32_t(tile.top * frequency.y + kPerlinShift + float(stitch.height));
        s = &stitch;
    }
    float sum = 0;
    float vx = point.x * frequency.x;
    float vy = point.y * frequency.y;
    float ratio = 1;
    for (uint32_t octave = 0; octave < octaves; ++octave) {
        float value = noise2(n, channel, vx, vy, s);
        sum += (kind == PrDrawTurbulenceKind_FractalNoise ? value : prF32Abs(value)) / ratio;
        vx *= 2;
        vy *= 2;
        ratio *= 2;
        if (s != nullptr) {
            stitch.width *= 2;
            stitch.wrapX = 2 * stitch.wrapX - kPerlinShift;
            stitch.height *= 2;
            stitch.wrapY = 2 * stitch.wrapY - kPerlinShift;
        }
    }
    return sum;
}

// ---------------------------------------------------------------------------------------------------------------------
// Steps

// A step being computed: its inputs read over what it needs, and its result over its box.
struct Run {
    const PrDrawPlanStep* step;
    const float* PR_NULLABLE data;
    const DrawCpuView* PR_NULLABLE const* PR_NONNULL inputs;
    const Image* PR_NULLABLE earlier[3];    // the earlier results of the pass that inputs read in place of views
    PrIRect box;                            // the part of the step's box in the band
    Image result;
};

Image input(const Run& r, uint32_t index, PrIRect box) {
    const Image* earlier = r.earlier[index];
    if (earlier == nullptr)
        return readImage(r.inputs[index], box);
    Image image = newImage(box);
    PrIRect common = prIRectIntersect(image.box, earlier->box);
    for (int32_t y = common.top; y < common.bottom; ++y)
        prMemCopy(image.at(common.left, y), earlier->at(common.left, y),
            size_t(prIRectWidth(common)) * 4 * sizeof(float));
    return image;
}

// Calls `fn(y)` for each row of the step's part of the band.
template <typename F>
void eachRow(const Run& r, F fn) {
    for (int32_t y = r.box.top; y < r.box.bottom; ++y)
        fn(y);
}

// Calls `fn(in, out)` for each pixel of the box, with input 0's pixel.
template <typename F>
void pointOp(Run& r, F fn) {
    Image in = input(r, 0, r.box);
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x)
            fn(in.at(x, y), r.result.at(x, y));
    });
    release(in);
}

// Calls `fn(a, b, out)` for each pixel of the box, with the pixels of inputs 0 and 1.
template <typename F>
void pairOp(Run& r, F fn) {
    Image a = input(r, 0, r.box);
    Image b = input(r, 1, r.box);
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x)
            fn(a.at(x, y), b.at(x, y), r.result.at(x, y));
    });
    release(a);
    release(b);
}

// Returns `box` widened by `radius` along x, or along y.
PrIRect along(PrIRect box, int32_t radius, bool alongX) {
    if (alongX)
        return PrIRect{box.left - radius, box.top, box.right + radius, box.bottom};
    return PrIRect{box.left, box.top - radius, box.right, box.bottom + radius};
}

// An index that reads no pixel.
constexpr int32_t kNoIndex = INT32_MIN;

// Writes, for each index of a run along an axis, the index that the edges read along that axis, or kNoIndex: the axis's
// part of readEdged, which reads a pixel where both axes read one.
void edgeIndices(const Edges& edges, bool alongX, int32_t from, int32_t count, int32_t* out) {
    const PrIRect& e = edges.rect;
    int32_t first = alongX ? e.left : e.top;
    int32_t size = alongX ? int32_t(prIRectWidth(e)) : int32_t(prIRectHeight(e));
    for (int32_t i = 0; i < count; ++i) {
        int32_t at = edgeIndex(from + i - first, size, edges.mode);
        out[i] = at < 0 ? kNoIndex : first + at;
    }
}

// Returns the image's pixel at (x, y) as a vector, transparent outside it or where an index is kNoIndex.
PR_FORCE_INLINE F32x4 pixelAt(const Image& image, int32_t x, int32_t y) {
    return x != kNoIndex && y != kNoIndex && image.holds(x, y) ? F32x4::load(image.at(x, y)) : F32x4::splat(0);
}

void blur(Run& r, bool alongX) {
    const float* values = r.step->values;
    const float* kernel = r.data;
    // Without a kernel, the input passes through.
    const float identity[1] = {1};
    int32_t radius = 0;
    const float* weights = identity;
    if (kernel != nullptr && r.step->dataCount >= 2) {
        radius = int32_t(prF32Clamp(kernel[0], 0, float(r.step->dataCount - 2)));
        weights = kernel + 1;
    }
    Edges edges = edgesOf(values, PrImageEdgeMode_None);
    PrIRect needed = along(r.box, radius, alongX);
    Image in = input(r, 0, edgedRegion(needed, edges));
    bool alpha = (r.step->flags & PrDrawStepFlag_Alpha) != 0;
    static const float kAlpha[4] = {0, 0, 0, 1};
    const F32x4 keep = alpha ? F32x4::load(kAlpha) : F32x4::splat(1);
    // The indices that each tap reads along the axis, and the other axis's for each pixel of the box.
    int32_t start = alongX ? r.box.left - radius : r.box.top - radius;
    int32_t span = (alongX ? int32_t(prIRectWidth(r.box)) : int32_t(prIRectHeight(r.box))) + 2 * radius;
    RawArray<int32_t> along;
    along.resize(uint32_t(span));
    edgeIndices(edges, alongX, start, span, along.data);
    int32_t across = alongX ? int32_t(prIRectHeight(r.box)) : int32_t(prIRectWidth(r.box));
    RawArray<int32_t> other;
    other.resize(uint32_t(across));
    edgeIndices(edges, !alongX, alongX ? r.box.top : r.box.left, across, other.data);
    eachRow(r, [&](int32_t y) {
        int32_t oy = alongX ? other.data[y - r.box.top] : 0;
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            int32_t ox = alongX ? 0 : other.data[x - r.box.left];
            const int32_t* taps = along.data + ((alongX ? x - r.box.left : y - r.box.top));
            F32x4 sum = F32x4::splat(0);
            for (int32_t k = -radius; k <= radius; ++k) {
                int32_t at = taps[k + radius];
                F32x4 p = alongX ? pixelAt(in, at, oy) : pixelAt(in, ox, at);
                sum += p * F32x4::splat(weights[k < 0 ? -k : k]);
            }
            (sum * keep).store(r.result.at(x, y));
        }
    });
    along.reset();
    other.reset();
    release(in);
}

// Halves by the weights 1, 3, 3, 1 over 8 along each axis that halves, apart: along x into the rows that the result's
// rows read, then along y, so that each pixel weighs four taps along each axis and not sixteen.
void reduce(Run& r) {
    const float* values = r.step->values;
    bool halveX = values[0] != 0;
    bool halveY = values[1] != 0;
    Edges edges = edgesOf(values + 2, PrImageEdgeMode(values[6]));
    PrIRect needed{
        halveX ? r.box.left * 2 - 1 : r.box.left, halveY ? r.box.top * 2 - 1 : r.box.top,
        halveX ? r.box.right * 2 + 1 : r.box.right, halveY ? r.box.bottom * 2 + 1 : r.box.bottom,
    };
    Image in = input(r, 0, edgedRegion(needed, edges));
    static const F32x4 kWeights[4] = {
        F32x4::splat(0.125f), F32x4::splat(0.375f), F32x4::splat(0.375f), F32x4::splat(0.125f),
    };
    const int32_t width = int32_t(prIRectWidth(r.box));
    const int32_t tapsX = halveX ? 4 : 1;
    const int32_t tapsY = halveY ? 4 : 1;
    RawArray<int32_t> xs;
    xs.resize(uint32_t(width * tapsX));
    for (int32_t x = 0; x < width; ++x)
        edgeIndices(edges, true, halveX ? (r.box.left + x) * 2 - 1 : r.box.left + x, tapsX, xs.data + x * tapsX);
    // The input's rows that the result reads, each once, halved along x.
    const int32_t firstRow = halveY ? r.box.top * 2 - 1 : r.box.top;
    const int32_t rowCount = halveY ? int32_t(prIRectHeight(r.box)) * 2 + 2 : int32_t(prIRectHeight(r.box));
    RawArray<int32_t> rows;
    rows.resize(uint32_t(rowCount));
    edgeIndices(edges, false, firstRow, rowCount, rows.data);
    Image across = newImage(PrIRect{r.box.left, firstRow, r.box.right, firstRow + rowCount});
    for (int32_t j = 0; j < rowCount; ++j) {
        float* out = across.at(r.box.left, firstRow + j);
        for (int32_t x = 0; x < width; ++x) {
            const int32_t* columns = xs.data + x * tapsX;
            F32x4 sum = F32x4::splat(0);
            for (int32_t i = 0; i < tapsX; ++i)
                sum += pixelAt(in, columns[i], rows.data[j]) * (halveX ? kWeights[i] : F32x4::splat(1));
            sum.store(out + x * 4);
        }
    }
    eachRow(r, [&](int32_t y) {
        const int32_t from = halveY ? (y * 2 - 1) - firstRow : y - firstRow;
        float* out = r.result.at(r.box.left, y);
        for (int32_t x = 0; x < width; ++x) {
            F32x4 sum = F32x4::splat(0);
            for (int32_t j = 0; j < tapsY; ++j)
                sum += F32x4::load(across.at(r.box.left + x, firstRow + from + j)) *
                    (halveY ? kWeights[j] : F32x4::splat(1));
            sum.store(out + x * 4);
        }
    });
    release(across);
    xs.reset();
    rows.reset();
    release(in);
}

void expand(Run& r) {
    const float* values = r.step->values;
    float fx = values[0] > 1 ? 2.0f : 1.0f;
    float fy = values[1] > 1 ? 2.0f : 1.0f;
    PrIRect needed{
        int32_t(prF32Floor(float(r.box.left) / fx)) - 1, int32_t(prF32Floor(float(r.box.top) / fy)) - 1,
        int32_t(prF32Ceil(float(r.box.right) / fx)) + 1, int32_t(prF32Ceil(float(r.box.bottom) / fy)) + 1,
    };
    // Every tap lies within `needed`, transparent past the input's box.
    Image in = input(r, 0, needed);
    eachRow(r, [&](int32_t y) {
        float v = (float(y) + 0.5f) / fy - 0.5f;
        int32_t y0 = int32_t(prF32Floor(v));
        const F32x4 ty = F32x4::splat(v - float(y0));
        const float* top = in.at(in.box.left, y0);
        const float* bottom = in.at(in.box.left, y0 + 1);
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            float u = (float(x) + 0.5f) / fx - 0.5f;
            int32_t x0 = int32_t(prF32Floor(u));
            const F32x4 tx = F32x4::splat(u - float(x0));
            size_t a = size_t(x0 - in.box.left) * 4;
            size_t b = size_t(x0 + 1 - in.box.left) * 4;
            F32x4 upper = F32x4::load(top + a) + (F32x4::load(top + b) - F32x4::load(top + a)) * tx;
            F32x4 lower = F32x4::load(bottom + a) + (F32x4::load(bottom + b) - F32x4::load(bottom + a)) * tx;
            (upper + (lower - upper) * ty).store(r.result.at(x, y));
        }
    });
    release(in);
}

// Writes the extreme, the greatest for `dilate` and the least otherwise, of each window of 2 radius + 1 elements of a
// line of `count` + 2 radius elements that `get` reads, as `put(i, value)` for the window from element i: by van Herk
// and Gil-Werman's running extremes over blocks of the window's length, a few operations an element whatever the
// radius. `forward` and `backward` hold the line's elements.
template <typename Get, typename Put>
void runningExtreme(uint32_t count, uint32_t radius, bool dilate, F32x4* forward, F32x4* backward, Get get, Put put) {
    const uint32_t window = 2 * radius + 1;
    const uint32_t length = count + 2 * radius;
    auto pick = [&](F32x4 a, F32x4 b) { return dilate ? max(a, b) : min(a, b); };
    // Within each block, the extreme from its start to each element, and from each element to its end.
    for (uint32_t i = 0; i < length; ++i) {
        F32x4 v = get(i);
        backward[i] = v;
        forward[i] = i % window == 0 ? v : pick(forward[i - 1], v);
    }
    for (uint32_t i = length - 1; i-- > 0;) {
        if ((i + 1) % window != 0)
            backward[i] = pick(backward[i], backward[i + 1]);
    }
    // A window spans the end of one block and the start of the next, or is one block.
    for (uint32_t i = 0; i < count; ++i)
        put(i, pick(backward[i], forward[i + window - 1]));
}

// Dilates or erodes along an axis: each pixel the extreme of each channel over the 2 radius + 1 pixels about it, where
// the input is transparent past its box.
void morphology(Run& r, bool alongX) {
    const uint32_t radius = uint32_t(prF32Floor(prF32Max(r.step->values[0], 0)));
    const bool dilate = PrDrawMorphologyOp(r.step->values[1]) == PrDrawMorphologyOp_Dilate;
    PrIRect needed = along(r.box, int32_t(radius), alongX);
    Image in = input(r, 0, needed);
    const uint32_t count = uint32_t(alongX ? prIRectWidth(r.box) : prIRectHeight(r.box));
    RawArray<F32x4> forward;
    RawArray<F32x4> backward;
    forward.resize(count + 2 * radius);
    backward.resize(count + 2 * radius);
    // The extremes of premultiplied colors stay within [0, 1], as a window of transparency and of opacity bounds them.
    const F32x4 bound = F32x4::splat(dilate ? 0.0f : 1.0f);
    auto clamp = [&](F32x4 v) { return dilate ? max(v, bound) : min(v, bound); };
    auto pixel = [&](int32_t x, int32_t y) {
        return in.holds(x, y) ? F32x4::load(in.at(x, y)) : F32x4::splat(0);
    };
    if (alongX) {
        eachRow(r, [&](int32_t y) {
            const int32_t from = r.box.left - int32_t(radius);
            runningExtreme(count, radius, dilate, forward.data, backward.data,
                [&](uint32_t i) { return pixel(from + int32_t(i), y); },
                [&](uint32_t i, F32x4 v) { clamp(v).store(r.result.at(r.box.left + int32_t(i), y)); });
        });
    } else {
        const int32_t from = r.box.top - int32_t(radius);
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            runningExtreme(count, radius, dilate, forward.data, backward.data,
                [&](uint32_t i) { return pixel(x, from + int32_t(i)); },
                [&](uint32_t i, F32x4 v) { clamp(v).store(r.result.at(x, r.box.top + int32_t(i))); });
        }
    }
    forward.reset();
    backward.reset();
    release(in);
}

void convolution(Run& r) {
    const float* v = r.step->values;
    uint32_t columns = uint32_t(v[0]);
    uint32_t rows = uint32_t(v[1]);
    const float* kernel = r.data;
    if (kernel == nullptr || columns == 0 || rows == 0 || r.step->dataCount < columns * rows)
        return;
    float divisor = v[2];
    if (divisor == 0) {
        for (uint32_t i = 0; i < columns * rows; ++i)
            divisor += kernel[i];
        if (divisor == 0)
            divisor = 1;
    }
    float bias = v[3];
    int32_t targetX = int32_t(v[4]);
    int32_t targetY = int32_t(v[5]);
    bool preserveAlpha = v[6] != 0;
    Edges edges = edgesOf(v + 7, PrImageEdgeMode_None);
    PrIRect needed{
        r.box.left - targetX, r.box.top - targetY, r.box.right - targetX + int32_t(columns),
        r.box.bottom - targetY + int32_t(rows),
    };
    Image in = input(r, 0, prIRectUnion(edgedRegion(needed, edges), r.box));
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            float sum[4] = {0, 0, 0, 0};
            for (uint32_t j = 0; j < rows; ++j) {
                for (uint32_t i = 0; i < columns; ++i) {
                    float p[4];
                    readEdged(in, edges, x - targetX + int32_t(i), y - targetY + int32_t(j), p);
                    // The kernel is applied rotated by a half turn, which is the definition of a convolution.
                    float weight = kernel[(rows - 1 - j) * columns + (columns - 1 - i)];
                    if (preserveAlpha) {
                        float s[4];
                        unpremultiply(p, s);
                        for (uint32_t c = 0; c < 3; ++c)
                            sum[c] += s[c] * weight;
                    } else {
                        for (uint32_t c = 0; c < 4; ++c)
                            sum[c] += p[c] * weight;
                    }
                }
            }
            float* o = r.result.at(x, y);
            if (preserveAlpha) {
                float original[4];
                in.read(x, y, original);
                float result[4] = {
                    sum[0] / divisor + bias, sum[1] / divisor + bias, sum[2] / divisor + bias,
                    original[3],
                };
                premultiply(result, o);
            } else {
                o[3] = prF32Clamp(sum[3] / divisor + bias, 0, 1);
                for (uint32_t c = 0; c < 3; ++c)
                    o[c] = prF32Clamp(sum[c] / divisor + bias, 0, o[3]);
            }
        }
    });
    release(in);
}

void turbulenceStep(Run& r) {
    const float* d = r.data;
    if (d == nullptr || r.step->dataCount < 16)
        return;
    PrAffine2 toFilter{d[0], d[1], d[2], d[3], d[4], d[5]};
    PrVec2 frequency{d[6], d[7]};
    uint32_t octaves = uint32_t(prF32Clamp(d[8], 0, float(kPrDrawTurbulenceMaxOctaves)));
    PrDrawTurbulenceKind kind = PrDrawTurbulenceKind(d[9]);
    bool stitch = d[10] != 0;
    PrRect tile{d[11], d[12], d[13], d[14]};
    PrImageNoise* noise = alloc<PrImageNoise>();
    prImageNoise(d[15], noise);
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            PrVec2 p = prAffine2MapPoint(toFilter, PrVec2{float(x), float(y)});
            float s[4];
            for (uint32_t c = 0; c < 4; ++c) {
                float value = turbulence(*noise, c, p, frequency, octaves, kind, stitch, tile);
                s[c] = kind == PrDrawTurbulenceKind_FractalNoise ? (value + 1) / 2 : value;
            }
            premultiply(s, r.result.at(x, y));
        }
    });
    prMemoryFree(noise);
}

// Extends the input beyond a rectangle by an edge mode, reading only the input's pixels that the box maps to.
void pad(Run& r) {
    const float* v = r.step->values;
    Edges edges = edgesOf(v, PrImageEdgeMode(v[4]));
    if (prIRectIsEmpty(edges.rect))
        return;
    const int32_t width = int32_t(prIRectWidth(r.box));
    const int32_t height = int32_t(prIRectHeight(r.box));
    RawArray<int32_t> xs;
    xs.resize(uint32_t(width));
    edgeIndices(edges, true, r.box.left, width, xs.data);
    RawArray<int32_t> ys;
    ys.resize(uint32_t(height));
    edgeIndices(edges, false, r.box.top, height, ys.data);
    auto span = [](const int32_t* at, int32_t count, int32_t* lo, int32_t* hi) {
        *lo = INT32_MAX;
        *hi = INT32_MIN;
        for (int32_t i = 0; i < count; ++i) {
            if (at[i] == kNoIndex)
                continue;
            *lo = at[i] < *lo ? at[i] : *lo;
            *hi = at[i] + 1 > *hi ? at[i] + 1 : *hi;
        }
    };
    PrIRect read{};
    span(xs.data, width, &read.left, &read.right);
    span(ys.data, height, &read.top, &read.bottom);
    if (read.left < read.right && read.top < read.bottom) {
        Image in = input(r, 0, read);
        eachRow(r, [&](int32_t y) {
            for (int32_t x = r.box.left; x < r.box.right; ++x)
                pixelAt(in, xs.data[x - r.box.left], ys.data[y - r.box.top]).store(r.result.at(x, y));
        });
        release(in);
    }
    xs.reset();
    ys.reset();
}

void shadow(Run& r) {
    const float* v = r.step->values;
    float color[4];
    tint(v + 2, color);
    bool inside = v[6] != 0;
    bool alone = v[9] != 0;
    float fx = v[7] > 1 ? 2.0f : 1.0f;
    float fy = v[8] > 1 ? 2.0f : 1.0f;
    PrIRect moved = prIRectOutset(PrIRect{
        int32_t(prF32Floor((float(r.box.left) - v[0]) / fx)), int32_t(prF32Floor((float(r.box.top) - v[1]) / fy)),
        int32_t(prF32Ceil((float(r.box.right) - v[0]) / fx)), int32_t(prF32Ceil((float(r.box.bottom) - v[1]) / fy)),
    }, 1);
    Image shadow = input(r, 1, moved);
    Image in = input(r, 0, r.box);
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            float s[4];
            readLinear(shadow, (float(x) + 0.5f - v[0]) / fx, (float(y) + 0.5f - v[1]) / fy, s);
            float a = prF32Clamp(s[3], 0, 1);
            const float* top = in.at(x, y);
            float* o = r.result.at(x, y);
            float covered = color[3] * a;
            for (uint32_t c = 0; c < 4; ++c) {
                float shade = color[c] * a;
                if (inside)
                    o[c] = shade * top[3] + (alone ? 0 : top[c] * (1 - covered));
                else
                    o[c] = alone ? shade : top[c] + shade * (1 - top[3]);
            }
        }
    });
    release(in);
    release(shadow);
}

void displacement(Run& r) {
    const float* v = r.step->values;
    uint32_t channelX = uint32_t(v[2]) & 3;
    uint32_t channelY = uint32_t(v[3]) & 3;
    // The displaced reads reach as far as half the scales.
    int32_t reachX = int32_t(prF32Ceil(prF32Abs(v[0]) / 2)) + 1;
    int32_t reachY = int32_t(prF32Ceil(prF32Abs(v[1]) / 2)) + 1;
    Image in = input(r, 0, PrIRect{r.box.left - reachX, r.box.top - reachY, r.box.right + reachX, r.box.bottom + reachY});
    Image map = input(r, 1, r.box);
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            float m[4];
            unpremultiply(map.at(x, y), m);
            float sx = float(x) + v[0] * (m[channelX] - 0.5f);
            float sy = float(y) + v[1] * (m[channelY] - 0.5f);
            in.read(int32_t(prF32Floor(sx + 0.5f)), int32_t(prF32Floor(sy + 0.5f)), r.result.at(x, y));
        }
    });
    release(in);
    release(map);
}

void lighting(Run& r) {
    const float* d = r.data;
    if (d == nullptr || r.step->dataCount < 20)
        return;
    PrDrawLightingKind kind = PrDrawLightingKind(d[0]);
    float surface = d[1];
    float constant = d[2];
    float exponent = d[3];
    float light[3] = {d[4], d[5], d[6]};
    PrDrawLightKind lightKind = PrDrawLightKind(d[7]);
    float azimuth = d[8];
    float elevation = d[9];
    float lx = d[10];
    float ly = d[11];
    float lz = d[12];
    float tx = d[13];
    float ty = d[14];
    float tz = d[15];
    float spotExponent = d[16];
    float coneCos = d[17];
    float scaleX = d[18];
    float scaleY = d[19];
    Image in = input(r, 0, prIRectOutset(r.box, 1));
    auto alphaAt = [&](int32_t x, int32_t y) {
        x = x < in.box.left ? in.box.left : x >= in.box.right ? in.box.right - 1 : x;
        y = y < in.box.top ? in.box.top : y >= in.box.bottom ? in.box.bottom - 1 : y;
        return in.holds(x, y) ? in.at(x, y)[3] : 0.0f;
    };
    float spot[3] = {(tx - lx) / scaleX, (ty - ly) / scaleY, tz - lz};
    float spotLength = prF32Sqrt(spot[0] * spot[0] + spot[1] * spot[1] + spot[2] * spot[2]);
    for (float& c : spot)
        c = spotLength > 0 ? c / spotLength : 0;
    // The surface's slope is per unit of the filter's space, whatever the pixels' size.
    float slopeX = surface * scaleX / 4;
    float slopeY = surface * scaleY / 4;
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            float nx = -slopeX * ((alphaAt(x + 1, y - 1) + 2 * alphaAt(x + 1, y) + alphaAt(x + 1, y + 1)) -
                (alphaAt(x - 1, y - 1) + 2 * alphaAt(x - 1, y) + alphaAt(x - 1, y + 1)));
            float ny = -slopeY * ((alphaAt(x - 1, y + 1) + 2 * alphaAt(x, y + 1) + alphaAt(x + 1, y + 1)) -
                (alphaAt(x - 1, y - 1) + 2 * alphaAt(x, y - 1) + alphaAt(x + 1, y - 1)));
            float nLength = prF32Sqrt(nx * nx + ny * ny + 1);
            float n[3] = {nx / nLength, ny / nLength, 1 / nLength};
            float z = surface * alphaAt(x, y);
            float lv[3];
            float color[3] = {light[0], light[1], light[2]};
            if (lightKind == PrDrawLightKind_Distant) {
                lv[0] = prF32Cos(azimuth) * prF32Cos(elevation);
                lv[1] = prF32Sin(azimuth) * prF32Cos(elevation);
                lv[2] = prF32Sin(elevation);
            } else {
                lv[0] = (lx - float(x)) / scaleX;
                lv[1] = (ly - float(y)) / scaleY;
                lv[2] = lz - z;
                float length = prF32Sqrt(lv[0] * lv[0] + lv[1] * lv[1] + lv[2] * lv[2]);
                for (float& c : lv)
                    c = length > 0 ? c / length : 0;
                if (lightKind == PrDrawLightKind_Spot) {
                    float along = -(lv[0] * spot[0] + lv[1] * spot[1] + lv[2] * spot[2]);
                    float factor = along < coneCos ? 0 : prF32Pow(prF32Max(along, 0), spotExponent);
                    for (float& c : color)
                        c *= factor;
                }
            }
            float* o = r.result.at(x, y);
            if (kind == PrDrawLightingKind_Specular) {
                float h[3] = {lv[0], lv[1], lv[2] + 1};
                float hLength = prF32Sqrt(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
                float dot = hLength > 0 ? (n[0] * h[0] + n[1] * h[1] + n[2] * h[2]) / hLength : 0;
                float factor = constant * prF32Pow(prF32Max(dot, 0), exponent);
                // Specular light is a color whose alpha is its brightest channel, so it is already premultiplied.
                for (uint32_t c = 0; c < 3; ++c)
                    o[c] = prF32Clamp(color[c] * factor, 0, 1);
                o[3] = prF32Max(o[0], prF32Max(o[1], o[2]));
            } else {
                float dot = n[0] * lv[0] + n[1] * lv[1] + n[2] * lv[2];
                float factor = constant * prF32Max(dot, 0);
                float result[4] = {color[0] * factor, color[1] * factor, color[2] * factor, 1};
                premultiply(result, o);
            }
        }
    });
    release(in);
}

void mix(Run& r) {
    const float* v = r.step->values;
    Image a = input(r, 0, r.box);
    Image b = input(r, 1, r.box);
    Image weights = input(r, 2, r.box);
    float span = v[1] - v[0];
    eachRow(r, [&](int32_t y) {
        for (int32_t x = r.box.left; x < r.box.right; ++x) {
            float t = span != 0 ? prF32Clamp((weights.at(x, y)[3] - v[0]) / span, 0, 1) : 0;
            const float* p = a.at(x, y);
            const float* q = b.at(x, y);
            float* o = r.result.at(x, y);
            for (uint32_t c = 0; c < 4; ++c)
                o[c] = p[c] + (q[c] - p[c]) * t;
        }
    });
    release(a);
    release(b);
    release(weights);
}

// Leaves the image black with its alpha, as a step that reads alpha alone writes.
void keepAlpha(const Image& image) {
    size_t count = size_t(prIRectWidth(image.box)) * size_t(prIRectHeight(image.box));
    for (size_t i = 0; i < count; ++i)
        image.data[i * 4] = image.data[i * 4 + 1] = image.data[i * 4 + 2] = 0;
}

void compute(Run& r) {
    const PrDrawPlanStep& step = *r.step;
    const float* v = step.values;
    switch (step.op) {
        case PrDrawStepOp_Offset: {
            PrIRect needed = prIRectOutset(PrIRect{
                r.box.left - int32_t(prF32Ceil(v[0])), r.box.top - int32_t(prF32Ceil(v[1])),
                r.box.right - int32_t(prF32Floor(v[0])), r.box.bottom - int32_t(prF32Floor(v[1])),
            }, 1);
            Image in = input(r, 0, needed);
            eachRow(r, [&](int32_t y) {
                for (int32_t x = r.box.left; x < r.box.right; ++x)
                    readLinear(in, float(x) + 0.5f - v[0], float(y) + 0.5f - v[1], r.result.at(x, y));
            });
            release(in);
            return;
        }
        case PrDrawStepOp_Flood: {
            float color[4] = {v[0], v[1], v[2], v[3]};
            eachRow(r, [&](int32_t y) {
                for (int32_t x = r.box.left; x < r.box.right; ++x)
                    prMemCopy(r.result.at(x, y), color, sizeof(color));
            });
            return;
        }
        case PrDrawStepOp_ColorMatrix: {
            const float* m = r.data;
            if (m == nullptr || step.dataCount < 20)
                return;
            pointOp(r, [&](const float* p, float* o) {
                float s[4];
                unpremultiply(p, s);
                float out[4];
                for (uint32_t row = 0; row < 4; ++row) {
                    const float* w = m + row * 5;
                    out[row] = w[0] * s[0] + w[1] * s[1] + w[2] * s[2] + w[3] * s[3] + w[4];
                }
                premultiply(out, o);
            });
            return;
        }
        case PrDrawStepOp_Transfer: {
            if (r.data == nullptr)
                return;
            const float* channels[4];
            const float* at = r.data;
            for (const float*& channel : channels) {
                channel = at;
                at += 7 + uint32_t(at[6]);
            }
            pointOp(r, [&](const float* p, float* o) {
                float s[4];
                unpremultiply(p, s);
                for (uint32_t c = 0; c < 4; ++c)
                    s[c] = transfer(channels[c], s[c]);
                premultiply(s, o);
            });
            return;
        }
        case PrDrawStepOp_Composite:
        case PrDrawStepOp_Blend: {
            bool composite = step.op == PrDrawStepOp_Composite;
            PrDrawComposite op = composite ? PrDrawComposite(v[0]) : PrDrawComposite_SourceOver;
            PrDrawBlendMode blend = composite ? PrDrawBlendMode_Normal : PrDrawBlendMode(v[0]);
            Image a = input(r, 0, r.box);
            Image b = input(r, 1, r.box);
            const uint32_t width = uint32_t(prIRectWidth(r.box));
            eachRow(r, [&](int32_t y) {
                drawCpuCompositeFloats(a.at(r.box.left, y), b.at(r.box.left, y), width, op, blend,
                    r.result.at(r.box.left, y));
            });
            release(a);
            release(b);
            return;
        }
        case PrDrawStepOp_Arithmetic:
            pairOp(r, [&](const float* a, const float* b, float* o) {
                o[3] = prF32Clamp(v[0] * a[3] * b[3] + v[1] * a[3] + v[2] * b[3] + v[3], 0, 1);
                for (uint32_t c = 0; c < 3; ++c)
                    o[c] = prF32Clamp(v[0] * a[c] * b[c] + v[1] * a[c] + v[2] * b[c] + v[3], 0, o[3]);
            });
            return;
        case PrDrawStepOp_BlurX:
        case PrDrawStepOp_BlurY:
            blur(r, step.op == PrDrawStepOp_BlurX);
            return;
        case PrDrawStepOp_Reduce:
            reduce(r);
            return;
        case PrDrawStepOp_Expand:
            expand(r);
            return;
        case PrDrawStepOp_MorphologyX:
        case PrDrawStepOp_MorphologyY:
            morphology(r, step.op == PrDrawStepOp_MorphologyX);
            return;
        case PrDrawStepOp_Convolution:
            convolution(r);
            return;
        case PrDrawStepOp_Turbulence:
            turbulenceStep(r);
            return;
        case PrDrawStepOp_Pad:
            pad(r);
            return;
        case PrDrawStepOp_Shadow:
            shadow(r);
            return;
        case PrDrawStepOp_Displacement:
            displacement(r);
            return;
        case PrDrawStepOp_Lighting:
            lighting(r);
            return;
        case PrDrawStepOp_Mix:
            mix(r);
            return;
        case PrDrawStepOp_Convert: {
            Image in = input(r, 0, r.box);
            const uint32_t width = uint32_t(prIRectWidth(r.box));
            eachRow(r, [&](int32_t y) {
                float* row = r.result.at(r.box.left, y);
                prMemCopy(row, in.at(r.box.left, y), size_t(width) * 4 * sizeof(float));
                drawCpuConvertFloats(row, width, v[0] != 0);
            });
            release(in);
            return;
        }
        case PrDrawStepOp_Limit: {
            Image in = input(r, 0, r.box);
            eachRow(r, [&](int32_t y) {
                const float* from = in.at(r.box.left, y);
                float* row = r.result.at(r.box.left, y);
                for (int32_t x = r.box.left; x < r.box.right; ++x, from += 4, row += 4) {
                    float a = from[3];
                    PrColor c{from[0], from[1], from[2], a};
                    if (a > 0) {
                        PrColor straight = prColorLimit(PrColor{c.r / a, c.g / a, c.b / a, a}, v[0]);
                        c = PrColor{straight.r * a, straight.g * a, straight.b * a, a};
                    }
                    prMemCopy(row, &c, sizeof(c));
                }
            });
            release(in);
            return;
        }
        default:
            return;
    }
}

// Returns how many rows above and below its own a step reads.
float verticalReach(const PrDrawPlanStep& step, const float* PR_NULLABLE data) {
    switch (step.op) {
        case PrDrawStepOp_MorphologyY:
            return prF32Max(step.values[0], 0);
        case PrDrawStepOp_BlurY:
            return step.dataCount != 0 && data != nullptr ? prF32Max(data[step.data], 0) : 0;
        case PrDrawStepOp_Convolution:
            return prF32Max(step.values[1], 0);
        case PrDrawStepOp_Offset:
            return prF32Abs(step.values[1]) + 1;
        case PrDrawStepOp_Shadow:
            return prF32Abs(step.values[1]) + 1;
        case PrDrawStepOp_Displacement:
            return prF32Abs(step.values[1]) / 2 + 1;
        default:
            return 2;
    }
}

} // namespace

void drawCpuRunSteps(const PrDrawPlanStep* steps, uint32_t count, const float* PR_NULLABLE data,
        const DrawCpuView* PR_NULLABLE const* PR_NONNULL inputs, const DrawCpuPixels& out, const DrawCpuTasks& tasks) {
    count = count < uint32_t(kPrDrawPassMaxSteps) ? count : uint32_t(kPrDrawPassMaxSteps);
    if (count == 0)
        return;
    const PrIRect box = prIRectIntersect(steps[count - 1].box, out.box);
    if (prIRectIsEmpty(box))
        return;
    // Bands of the last step's rows, each of which every step computes in turn. A first step that reads rows above and
    // below its own reads them again for each band, so its bands are at least four times as tall as it reaches, and
    // read at most half again as many rows as they compute, whatever the reach.
    const int32_t kBandRows = 32;
    const int32_t reach = int32_t(prF32Min(verticalReach(steps[0], data), 1e6f));
    const int32_t bandRows = kBandRows > 4 * reach ? kBandRows : 4 * reach;
    const uint32_t bands = uint32_t((int32_t(prIRectHeight(box)) + bandRows - 1) / bandRows);
    drawCpuForEach(tasks, bands, [&](uint32_t band, uint32_t) {
        const int32_t top = box.top + int32_t(band) * bandRows;
        const int32_t bottom = top + bandRows < box.bottom ? top + bandRows : box.bottom;
        Image results[kPrDrawPassMaxSteps] = {};
        for (uint32_t i = 0; i < count; ++i) {
            const PrDrawPlanStep& step = steps[i];
            PrIRect part = prIRectIntersect(i + 1 == count ? box : step.box, PrIRect{step.box.left, top, step.box.right, bottom});
            if (prIRectIsEmpty(part))
                continue;
            Run r{
                &step, step.dataCount != 0 && data != nullptr ? data + step.data : nullptr, inputs + 3 * i, {}, part,
                newImage(part),
            };
            for (uint32_t k = 0; k < 3; ++k) {
                uint32_t earlier = step.inputs[k] - uint32_t(kPrDrawStepInputEarlier);
                if (step.inputs[k] >= uint32_t(kPrDrawStepInputEarlier) && earlier < i)
                    r.earlier[k] = &results[earlier];
            }
            compute(r);
            if ((step.flags & PrDrawStepFlag_Alpha) != 0)
                keepAlpha(r.result);
            results[i] = r.result;
        }
        const Image& last = results[count - 1];
        if (last.data != nullptr) {
            for (int32_t y = last.box.top; y < last.box.bottom; ++y) {
                drawCpuWriteFloats(out, last.box.left, y, uint32_t(prIRectWidth(last.box)), last.at(last.box.left, y));
            }
        }
        for (uint32_t i = 0; i < count; ++i)
            release(results[i]);
    });
}

} // namespace pr_impl

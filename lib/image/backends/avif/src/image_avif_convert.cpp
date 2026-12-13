#include "image/backends/avif/src/image_avif_convert.h"

#include "pr/assert.h"
#include "pr/color_space.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/min_max.h"

namespace pr_impl {

namespace {

// The affine map of a code value to its value, code * scale + offset, which is (code - bias) / range in Rec. ITU-T
// H.273's equations 20 to 31. A code above `largest` reads as `largest`.
struct Expansion {
    float scale;
    float offset;
    uint32_t largest;
};

Expansion expansionOf(uint32_t bitDepth, float bias, float range) {
    return Expansion{.scale = 1.0f / range, .offset = -bias / range, .largest = (1u << bitDepth) - 1};
}

// The expansion of luma, and of R', G' and B' coded as luma is, of `bitDepth` bits.
Expansion lumaExpansion(uint32_t bitDepth, bool fullRange) {
    if (fullRange)
        return expansionOf(bitDepth, 0.0f, float((1u << bitDepth) - 1));
    return expansionOf(bitDepth, float(16u << (bitDepth - 8)), float(219u << (bitDepth - 8)));
}

// The expansion of chroma of `bitDepth` bits.
Expansion chromaExpansion(uint32_t bitDepth, bool fullRange) {
    const float bias = float(1u << (bitDepth - 1));
    return expansionOf(bitDepth, bias, fullRange ? float((1u << bitDepth) - 1) : float(224u << (bitDepth - 8)));
}

template <typename Sample>
void expandSamples(float* out, const uint8_t* bytes, uint32_t first, uint32_t count, const Expansion& expansion) {
    const Sample* samples = reinterpret_cast<const Sample*>(bytes) + first;
    for (uint32_t i = 0; i < count; ++i)
        out[i] = float(min(uint32_t(samples[i]), expansion.largest)) * expansion.scale + expansion.offset;
}

// Writes the values of the `count` samples of row `y` of plane `plane` from column `first` to `out`.
void expandRow(const AvifPlanes& planes, uint32_t plane, uint32_t y, uint32_t first, uint32_t count,
        const Expansion& expansion, float* out) {
    const uint8_t* row = planes.data[plane] + size_t(y) * planes.strides[plane];
    if (planes.sampleBytes == 1)
        expandSamples<uint8_t>(out, row, first, count, expansion);
    else
        expandSamples<uint16_t>(out, row, first, count, expansion);
}

// The two chroma rows that a luma row reads, and the weight of the second: the nearest row, and the one on the other
// side of the luma row, which is the nearest again at the plane's edge.
struct Tap {
    uint32_t nearest;
    uint32_t other;
    float weight;
};

// Returns the tap of luma row `luma` of planes subsampled down by `shift`, whose chroma planes have `count` rows. A
// centered chroma row lies halfway between two luma rows, so each luma row is a quarter of a chroma row from its
// nearest one. A cosited chroma row lies on the first of its two luma rows, and the second is halfway to the next.
Tap tapOf(uint32_t luma, uint32_t shift, bool centered, uint32_t count) {
    if (shift == 0)
        return Tap{.nearest = luma, .other = luma, .weight = 0.0f};
    const uint32_t nearest = luma >> 1;
    const bool second = (luma & 1) != 0;
    const uint32_t next = min(nearest + 1, count - 1);
    if (centered)
        return Tap{.nearest = nearest, .other = second ? next : nearest == 0 ? 0 : nearest - 1, .weight = 0.25f};
    if (!second)
        return Tap{.nearest = nearest, .other = nearest, .weight = 0.0f};
    return Tap{.nearest = nearest, .other = next, .weight = 0.5f};
}

// Writes the chroma of `rows` of plane `plane` from chroma column `first` for `count` columns to `out`, blended down.
// `scratch` holds `count` floats.
void blendRows(const AvifPlanes& planes, uint32_t plane, const Tap& rows, uint32_t first, uint32_t count,
        const Expansion& expansion, float* out, float* scratch) {
    expandRow(planes, plane, rows.nearest, first, count, expansion, out);
    if (rows.weight == 0.0f)
        return;
    expandRow(planes, plane, rows.other, first, count, expansion, scratch);
    const float nearestWeight = 1.0f - rows.weight;
    for (uint32_t i = 0; i < count; ++i)
        out[i] = out[i] * nearestWeight + scratch[i] * rows.weight;
}

// The buffers of a row of the conversion, each of a row's width and four more floats.
struct Rows {
    float* luma;
    float* chroma[2];               // upsampled to luma's columns
    float* columns;                 // chroma at chroma's columns
    float* scratch;
    float* rgb[3];
};

// Returns the chroma of plane `plane` at the `width` luma columns from `x0` of a luma row whose chroma rows are `rows`,
// blended down and upsampled across into `out`. A centered column upsamples as a centered row does, and a cosited
// column as a cosited row does.
const float* chromaRow(const AvifPlanes& planes, uint32_t plane, const Tap& rows, uint32_t x0, uint32_t width,
        bool centered, uint32_t chromaWidth, const Expansion& expansion, Rows& buffers, float* out) {
    if (planes.subsampling.x == 0) {
        blendRows(planes, plane, rows, x0, width, expansion, out, buffers.scratch);
        return out;
    }
    // The columns of chroma from first - 1 to last + 1 at index column - first + 1, the edge's past the plane's edge.
    const uint32_t first = x0 >> 1;
    const uint32_t last = (x0 + width - 1) >> 1;
    const uint32_t from = first == 0 ? 0 : first - 1;
    const uint32_t to = min(last + 1, chromaWidth - 1);
    float* columns = buffers.columns;
    blendRows(planes, plane, rows, from, to - from + 1, expansion, columns + (from + 1 - first), buffers.scratch);
    if (first == 0)
        columns[0] = columns[1];
    if (to == last)
        columns[last - first + 2] = columns[last - first + 1];
    // Luma columns 2 * first onward, at index column - 2 * first.
    const uint32_t pairs = last - first + 1;
    if (centered) {
        for (uint32_t k = 0; k < pairs; ++k) {
            const float* c = columns + k + 1;
            out[2 * k] = c[0] * 0.75f + c[-1] * 0.25f;
            out[2 * k + 1] = c[0] * 0.75f + c[1] * 0.25f;
        }
    } else {
        for (uint32_t k = 0; k < pairs; ++k) {
            const float* c = columns + k + 1;
            out[2 * k] = c[0];
            out[2 * k + 1] = (c[0] + c[1]) * 0.5f;
        }
    }
    return out + (x0 - 2 * first);
}

// Stores `value`, clamped to [0, 1], as a sample of type `Out` of `scale`, rounded.
template <typename Out>
Out quantize(float value, float scale) {
    return Out(clamp(value, 0.0f, 1.0f) * scale + 0.5f);
}

// Stores `count` pixels of R', G' and B' into the first three channels of pixels of `channels` samples of type `Out`,
// or of `Channels` if it is not zero.
template <typename Out, uint32_t Channels>
void storeRgb(uint8_t* pixels, uint32_t channels, const float* r, const float* g, const float* b, uint32_t count, float scale) {
    Out* out = reinterpret_cast<Out*>(pixels);
    const uint32_t step = Channels != 0 ? Channels : channels;
    for (uint32_t i = 0; i < count; ++i) {
        out[i * step] = quantize<Out>(r[i], scale);
        out[i * step + 1] = quantize<Out>(g[i], scale);
        out[i * step + 2] = quantize<Out>(b[i], scale);
    }
}

template <typename Out>
void storeRgbOf(uint8_t* pixels, uint32_t channels, const float* r, const float* g, const float* b, uint32_t count,
        float scale) {
    if (channels == 3)
        storeRgb<Out, 3>(pixels, channels, r, g, b, count, scale);
    else if (channels == 4)
        storeRgb<Out, 4>(pixels, channels, r, g, b, count, scale);
    else
        storeRgb<Out, 0>(pixels, channels, r, g, b, count, scale);
}

template <typename Out>
void storeChannel(uint8_t* pixels, uint32_t channels, uint32_t channel, const float* values, uint32_t count, float scale) {
    Out* out = reinterpret_cast<Out*>(pixels) + channel;
    for (uint32_t i = 0; i < count; ++i)
        out[size_t(i) * channels] = quantize<Out>(values[i], scale);
}

float scaleOf(const AvifOutput& output) {
    return output.sampleBytes == 1 ? 255.0f : 65535.0f;
}

void checkPlanes(const AvifPlanes& planes, PrUVec2 origin, const AvifOutput& output) {
    PR_ASSERT(origin.x + output.pixels.extent.x <= planes.extent.x);
    PR_ASSERT(origin.y + output.pixels.extent.y <= planes.extent.y);
    PR_ASSERT(planes.bitDepth >= 8 && planes.bitDepth <= 16);
    PR_ASSERT(planes.sampleBytes == 2 || (planes.sampleBytes == 1 && planes.bitDepth == 8));
    PR_ASSERT(planes.planeCount == 1 || planes.planeCount == 3);
    PR_ASSERT(output.sampleBytes == 1 || output.sampleBytes == 2);
}

// Writes the chromaticities that colour primaries `primaries` name (Rec. ITU-T H.273, table 2) to `*out`, with
// unspecified primaries BT.709's. Returns false for reserved primaries.
bool chromaticitiesOf(uint8_t primaries, PrColorChromaticities* out) {
    constexpr PrVec2 kD65 = {0.3127f, 0.3290f};
    constexpr PrVec2 kIlluminantC = {0.310f, 0.316f};
    switch (primaries) {
        case 1:
        case 2: *out = {{0.640f, 0.330f}, {0.300f, 0.600f}, {0.150f, 0.060f}, kD65}; return true;
        case 4: *out = {{0.67f, 0.33f}, {0.21f, 0.71f}, {0.14f, 0.08f}, kIlluminantC}; return true;
        case 5: *out = {{0.64f, 0.33f}, {0.29f, 0.60f}, {0.15f, 0.06f}, kD65}; return true;
        case 6:
        case 7: *out = {{0.630f, 0.340f}, {0.310f, 0.595f}, {0.155f, 0.070f}, kD65}; return true;
        case 8: *out = {{0.681f, 0.319f}, {0.243f, 0.692f}, {0.145f, 0.049f}, kIlluminantC}; return true;
        case 9: *out = {{0.708f, 0.292f}, {0.170f, 0.797f}, {0.131f, 0.046f}, kD65}; return true;
        case 10: *out = {{1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f / 3, 1.0f / 3}}; return true;
        case 11: *out = {{0.680f, 0.320f}, {0.265f, 0.690f}, {0.150f, 0.060f}, {0.314f, 0.351f}}; return true;
        case 12: *out = {{0.680f, 0.320f}, {0.265f, 0.690f}, {0.150f, 0.060f}, kD65}; return true;
        case 22: *out = {{0.630f, 0.340f}, {0.295f, 0.605f}, {0.155f, 0.077f}, kD65}; return true;
        default: return false;
    }
}

// An orientation as the map from a displayed pixel to the stored pixel that shows there: stored x is xx * x + xy * y,
// and stored y is yx * x + yy * y, each offset so that it lies within the stored image.
struct Map {
    int32_t xx;
    int32_t xy;
    int32_t yx;
    int32_t yy;
};

// The map of each orientation, as prImageOrient applies it.
constexpr Map kMaps[] = {
    {1, 0, 0, 1},       // Identity
    {-1, 0, 0, 1},      // FlipHorizontal
    {-1, 0, 0, -1},     // Rotate180
    {1, 0, 0, -1},      // FlipVertical
    {0, 1, 1, 0},       // Transpose
    {0, 1, -1, 0},      // Rotate90
    {0, -1, -1, 0},     // Transverse
    {0, -1, 1, 0},      // Rotate270
};

PrImageOrientation orientationOf(const Map& map) {
    for (uint32_t i = 0; i < 8; ++i) {
        const Map& known = kMaps[i];
        if (known.xx == map.xx && known.xy == map.xy && known.yx == map.yx && known.yy == map.yy)
            return PrImageOrientation(i);
    }
    PR_ASSERT(false && "a map of the eight orientations");
    return PrImageOrientation_Identity;
}

// Returns the stored pixel of an image of `stored` extent that shows at `displayed` in `orientation`.
PrUVec2 storedOf(PrImageOrientation orientation, PrUVec2 stored, PrUVec2 displayed) {
    const Map& map = kMaps[orientation];
    const int64_t x = int64_t(map.xx) * displayed.x + int64_t(map.xy) * displayed.y;
    const int64_t y = int64_t(map.yx) * displayed.x + int64_t(map.yy) * displayed.y;
    // A negative term counts back from the far edge.
    const int64_t offsetX = map.xx < 0 || map.xy < 0 ? int64_t(stored.x) - 1 : 0;
    const int64_t offsetY = map.yx < 0 || map.yy < 0 ? int64_t(stored.y) - 1 : 0;
    return PrUVec2{uint32_t(x + offsetX), uint32_t(y + offsetY)};
}

} // namespace

bool avifYcbcrFromCicp(uint8_t matrix, uint8_t primaries, bool fullRange, AvifYcbcr* out) {
    // KR and KB of each system that Rec. ITU-T H.273 table 4 gives them for.
    AvifYcbcr encoding = {.kind = AvifMatrixKind_Ycbcr, .fullRange = fullRange};
    switch (matrix) {
        case 0:
            encoding.kind = AvifMatrixKind_Identity;
            break;
        case 1:
            encoding.kr = 0.2126f;
            encoding.kb = 0.0722f;
            break;
        case 4:
            encoding.kr = 0.30f;
            encoding.kb = 0.11f;
            break;
        case 2:
        case 5:
        case 6:
            encoding.kr = 0.299f;
            encoding.kb = 0.114f;
            break;
        case 7:
            encoding.kr = 0.212f;
            encoding.kb = 0.087f;
            break;
        case 8:
            encoding.kind = AvifMatrixKind_Ycgco;
            break;
        case 9:
            encoding.kr = 0.2627f;
            encoding.kb = 0.0593f;
            break;
        case 12: {
            // The chromaticity-derived system of non-constant luminance takes KR and KB from the colour primaries: the
            // luminance of red and of blue (Rec. ITU-T H.273, equations 32 to 37).
            PrColorChromaticities chromaticities = {};
            PrDMatrix3 toXyz = {};
            if (!chromaticitiesOf(primaries, &chromaticities) || !prColorChromaticitiesToXyz(&chromaticities, &toXyz))
                return false;
            encoding.kr = float(toXyz.m[1][0]);
            encoding.kb = float(toXyz.m[1][2]);
            break;
        }
        default:
            return false;
    }
    *out = encoding;
    return true;
}

void avifConvertColor(const AvifPlanes& planes, const AvifYcbcr& ycbcr, PrUVec2 origin, const AvifOutput& output) {
    checkPlanes(planes, origin, output);
    PR_ASSERT(output.channels >= 3);
    const uint32_t width = output.pixels.extent.x;
    if (width == 0)
        return;
    const uint32_t depth = planes.bitDepth;
    const Expansion luma = lumaExpansion(depth, ycbcr.fullRange);
    // Identity codes B' and R' as it codes G' (Rec. ITU-T H.273, equations 41 to 43).
    const Expansion chroma = ycbcr.kind == AvifMatrixKind_Identity ? luma : chromaExpansion(depth, ycbcr.fullRange);

    // Rec. ITU-T H.273, equations 33 to 35 solved for R', G' and B'.
    const float kr = ycbcr.kr;
    const float kb = ycbcr.kb;
    const float kg = 1.0f - kr - kb;
    const float rFromCr = 2 * (1 - kr);
    const float bFromCb = 2 * (1 - kb);
    const float gFromCr = ycbcr.kind == AvifMatrixKind_Ycbcr ? 2 * kr * (1 - kr) / kg : 0.0f;
    const float gFromCb = ycbcr.kind == AvifMatrixKind_Ycbcr ? 2 * kb * (1 - kb) / kg : 0.0f;

    const size_t rowFloats = size_t(width) + 4;
    float* storage = static_cast<float*>(prMemoryAlloc(rowFloats * 8 * sizeof(float)));
    Rows rows = {
        .luma = storage,
        .chroma = {storage + rowFloats, storage + 2 * rowFloats},
        .columns = storage + 3 * rowFloats,
        .scratch = storage + 4 * rowFloats,
        .rgb = {storage + 5 * rowFloats, storage + 6 * rowFloats, storage + 7 * rowFloats},
    };
    const PrUVec2 chromaExtent = {
        (planes.extent.x + planes.subsampling.x) >> planes.subsampling.x,
        (planes.extent.y + planes.subsampling.y) >> planes.subsampling.y,
    };
    const bool centeredX = planes.chroma == AvifChroma_Center;
    const bool centeredY = planes.chroma != AvifChroma_TopLeft;
    const float scale = scaleOf(output);
    for (uint32_t y = 0; y < output.pixels.extent.y; ++y) {
        const uint32_t lumaY = origin.y + y;
        uint8_t* pixels = output.pixels.data + size_t(y) * output.pixels.stride;
        const float* l = rows.luma;
        expandRow(planes, 0, lumaY, origin.x, width, luma, rows.luma);
        const float* r = l;
        const float* g = l;
        const float* b = l;
        if (planes.planeCount == 3) {
            const Tap tap = tapOf(lumaY, planes.subsampling.y, centeredY, chromaExtent.y);
            const float* cb = chromaRow(planes, 1, tap, origin.x, width, centeredX, chromaExtent.x, chroma, rows,
                rows.chroma[0]);
            const float* cr = chromaRow(planes, 2, tap, origin.x, width, centeredX, chromaExtent.x, chroma, rows,
                rows.chroma[1]);
            float* red = rows.rgb[0];
            float* green = rows.rgb[1];
            float* blue = rows.rgb[2];
            switch (ycbcr.kind) {
                case AvifMatrixKind_Identity:
                    r = cr;
                    b = cb;
                    break;
                case AvifMatrixKind_Ycgco:
                    // Rec. ITU-T H.273, equations 47 to 50, whose chroma planes hold Cg and then Co.
                    for (uint32_t i = 0; i < width; ++i) {
                        const float t = l[i] - cb[i];
                        green[i] = l[i] + cb[i];
                        blue[i] = t - cr[i];
                        red[i] = t + cr[i];
                    }
                    r = red;
                    g = green;
                    b = blue;
                    break;
                default:
                    for (uint32_t i = 0; i < width; ++i) {
                        red[i] = l[i] + rFromCr * cr[i];
                        green[i] = l[i] - gFromCr * cr[i] - gFromCb * cb[i];
                        blue[i] = l[i] + bFromCb * cb[i];
                    }
                    r = red;
                    g = green;
                    b = blue;
                    break;
            }
        }
        if (output.sampleBytes == 1)
            storeRgbOf<uint8_t>(pixels, output.channels, r, g, b, width, scale);
        else
            storeRgbOf<uint16_t>(pixels, output.channels, r, g, b, width, scale);
    }
    prMemoryFree(storage);
}

void avifConvertLuma(const AvifPlanes& planes, bool fullRange, PrUVec2 origin, uint32_t channel, const AvifOutput& output) {
    checkPlanes(planes, origin, output);
    PR_ASSERT(channel < output.channels);
    const uint32_t width = output.pixels.extent.x;
    if (width == 0)
        return;
    const Expansion luma = lumaExpansion(planes.bitDepth, fullRange);
    float* values = static_cast<float*>(prMemoryAlloc(width * sizeof(float)));
    const float scale = scaleOf(output);
    for (uint32_t y = 0; y < output.pixels.extent.y; ++y) {
        uint8_t* pixels = output.pixels.data + size_t(y) * output.pixels.stride;
        expandRow(planes, 0, origin.y + y, origin.x, width, luma, values);
        if (output.sampleBytes == 1)
            storeChannel<uint8_t>(pixels, output.channels, channel, values, width, scale);
        else
            storeChannel<uint16_t>(pixels, output.channels, channel, values, width, scale);
    }
    prMemoryFree(values);
}

void avifFillAlpha(PrImageSample sample, uint32_t offset, uint32_t pixelSize, PrPixels output) {
    const uint16_t opaque = 0xffff;
    const size_t bytes = sample == PrImageSample_U8 ? 1 : sizeof(uint16_t);
    for (uint32_t y = 0; y < output.extent.y; ++y) {
        uint8_t* pixel = output.data + size_t(y) * output.stride + offset;
        for (uint32_t x = 0; x < output.extent.x; ++x, pixel += pixelSize)
            prMemCopy(pixel, &opaque, bytes);
    }
}

uint64_t avifCanvasBytes(PrUVec2 extent, const AvifPlanes& format) {
    const uint64_t luma = uint64_t(extent.x) * extent.y;
    if (format.planeCount == 1)
        return luma * format.sampleBytes;
    const uint64_t chroma = uint64_t((extent.x + format.subsampling.x) >> format.subsampling.x) *
        ((extent.y + format.subsampling.y) >> format.subsampling.y);
    return (luma + 2 * chroma) * format.sampleBytes;
}

void avifCanvasLayout(AvifCanvas& canvas, PrUVec2 extent, const AvifPlanes& format) {
    const size_t bytes = size_t(avifCanvasBytes(extent, format));
    if (bytes > canvas.capacity) {
        prMemoryFree(canvas.storage);
        canvas.storage = static_cast<uint8_t*>(prMemoryAlloc(bytes));
        canvas.capacity = bytes;
    }
    canvas.planes = AvifPlanes{
        .extent = extent,
        .subsampling = format.subsampling,
        .bitDepth = format.bitDepth,
        .sampleBytes = format.sampleBytes,
        .planeCount = format.planeCount,
        .chroma = format.chroma,
    };
    uint8_t* at = canvas.storage;
    for (uint8_t*& samples : canvas.samples)
        samples = nullptr;
    for (uint32_t plane = 0; plane < format.planeCount; ++plane) {
        const uint32_t shiftX = plane == 0 ? 0 : format.subsampling.x;
        const uint32_t shiftY = plane == 0 ? 0 : format.subsampling.y;
        const uint32_t width = (extent.x + shiftX) >> shiftX;
        const uint32_t height = (extent.y + shiftY) >> shiftY;
        canvas.samples[plane] = at;
        canvas.planes.data[plane] = at;
        canvas.planes.strides[plane] = size_t(width) * format.sampleBytes;
        at += size_t(width) * height * format.sampleBytes;
    }
}

void avifCanvasFree(AvifCanvas& canvas) {
    prMemoryFree(canvas.storage);
    canvas = {};
}

void avifCanvasPlace(AvifCanvas& canvas, const AvifPlanes& tile, PrUVec2 origin) {
    const AvifPlanes& planes = canvas.planes;
    PR_ASSERT(tile.planeCount == planes.planeCount && tile.subsampling == planes.subsampling);
    PR_ASSERT(tile.sampleBytes == planes.sampleBytes);
    PR_ASSERT((origin.x >> planes.subsampling.x << planes.subsampling.x) == origin.x);
    PR_ASSERT((origin.y >> planes.subsampling.y << planes.subsampling.y) == origin.y);
    for (uint32_t plane = 0; plane < planes.planeCount; ++plane) {
        const uint32_t shiftX = plane == 0 ? 0 : planes.subsampling.x;
        const uint32_t shiftY = plane == 0 ? 0 : planes.subsampling.y;
        const PrUVec2 at = {origin.x >> shiftX, origin.y >> shiftY};
        const PrUVec2 canvasExtent = {(planes.extent.x + shiftX) >> shiftX, (planes.extent.y + shiftY) >> shiftY};
        const PrUVec2 tileExtent = {(tile.extent.x + shiftX) >> shiftX, (tile.extent.y + shiftY) >> shiftY};
        if (at.x >= canvasExtent.x || at.y >= canvasExtent.y)
            continue;
        const uint32_t width = min(tileExtent.x, canvasExtent.x - at.x);
        const uint32_t height = min(tileExtent.y, canvasExtent.y - at.y);
        uint8_t* to = canvas.samples[plane];
        const size_t sampleBytes = planes.sampleBytes;
        for (uint32_t row = 0; row < height; ++row) {
            prMemCopy(to + (size_t(at.y) + row) * planes.strides[plane] + size_t(at.x) * sampleBytes,
                tile.data[plane] + size_t(row) * tile.strides[plane], size_t(width) * sampleBytes);
        }
    }
}

bool avifViewFromTransforms(PrUVec2 extent, const PrHeifTransform* PR_NULLABLE transforms, uint32_t count, AvifView* out) {
    AvifView view = {.origin = {0, 0}, .extent = extent, .orientation = PrImageOrientation_Identity};
    for (uint32_t i = 0; i < count; ++i) {
        const PrHeifTransform& transform = transforms[i];
        const Map& now = kMaps[view.orientation];
        // The map of the transform from its result back to the image before it.
        Map step = kMaps[PrImageOrientation_Identity];
        switch (transform.kind) {
            case PrHeifTransformKind_Crop: {
                const bool swaps = prImageOrientationSwapsAxes(view.orientation);
                const PrUVec2 displayed = swaps ? PrUVec2{view.extent.y, view.extent.x} : view.extent;
                const PrIVec2 cropOrigin = transform.cropOrigin;
                const PrUVec2 cropExtent = transform.cropExtent;
                if (cropOrigin.x < 0 || cropOrigin.y < 0 || cropExtent.x == 0 || cropExtent.y == 0 ||
                        uint64_t(cropOrigin.x) + cropExtent.x > displayed.x ||
                        uint64_t(cropOrigin.y) + cropExtent.y > displayed.y)
                    return false;
                const PrUVec2 first = storedOf(view.orientation, view.extent,
                    PrUVec2{uint32_t(cropOrigin.x), uint32_t(cropOrigin.y)});
                const PrUVec2 last = storedOf(view.orientation, view.extent,
                    PrUVec2{uint32_t(cropOrigin.x) + cropExtent.x - 1, uint32_t(cropOrigin.y) + cropExtent.y - 1});
                view.origin.x += min(first.x, last.x);
                view.origin.y += min(first.y, last.y);
                view.extent = PrUVec2{
                    max(first.x, last.x) - min(first.x, last.x) + 1,
                    max(first.y, last.y) - min(first.y, last.y) + 1,
                };
                continue;
            }
            case PrHeifTransformKind_Rotate: {
                // A quarter turn counterclockwise shows as Rotate270 does.
                const PrImageOrientation turns[] = {
                    PrImageOrientation_Identity, PrImageOrientation_Rotate270,
                    PrImageOrientation_Rotate180, PrImageOrientation_Rotate90,
                };
                step = kMaps[turns[transform.quarterTurns & 3]];
                break;
            }
            case PrHeifTransformKind_Mirror: {
                // A horizontal axis reverses the rows, and a vertical one the columns.
                const PrImageOrientation flips[] = {PrImageOrientation_FlipHorizontal, PrImageOrientation_FlipVertical};
                step = kMaps[flips[transform.horizontalAxis ? 1 : 0]];
                break;
            }
            default:
                break;
        }
        // Stored from displayed is the current map after the step's.
        const Map composed = {
            .xx = now.xx * step.xx + now.xy * step.yx,
            .xy = now.xx * step.xy + now.xy * step.yy,
            .yx = now.yx * step.xx + now.yy * step.yx,
            .yy = now.yx * step.xy + now.yy * step.yy,
        };
        view.orientation = orientationOf(composed);
    }
    *out = view;
    return true;
}

} // namespace pr_impl

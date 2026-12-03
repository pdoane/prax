// AV1's intra prediction from an area's edges.

#include "av1/src/av1_intra.h"

#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/simd.h"

namespace pr_impl {

namespace {

// Sm_Weights_Tx_4x4 to Sm_Weights_Tx_64x64, by the log2 of the dimension that they weight.
const uint8_t* const kSmoothWeights[7] = {
    nullptr,
    nullptr,
    kAv1SmWeightsTx4x4,
    kAv1SmWeightsTx8x8,
    kAv1SmWeightsTx16x16,
    kAv1SmWeightsTx32x32,
    kAv1SmWeightsTx64x64,
};

int32_t round2(int32_t value, uint32_t bits) {
    return (value + ((1 << bits) >> 1)) >> bits;
}

int32_t clip1(int32_t value, uint32_t bitDepth) {
    return clamp(value, 0, (1 << bitDepth) - 1);
}

// Calls `fill` with the area's width, 4 to 64, as its template argument, which fixes the vectors of a row.
template <typename Fill>
PR_FORCE_INLINE void withWidth(uint32_t log2Width, Fill fill) {
    switch (log2Width) {
        case 2:
            fill.template operator()<4>();
            break;
        case 3:
            fill.template operator()<8>();
            break;
        case 4:
            fill.template operator()<16>();
            break;
        case 5:
            fill.template operator()<32>();
            break;
        default:
            fill.template operator()<64>();
            break;
    }
}

// Copies the W samples of `row` to each of the `h` rows of `out`: a row of sixteen bytes or more as vectors of bytes,
// which load once, and a shorter one as one integer.
template <uint32_t W, typename Pixel>
PR_FORCE_INLINE void fillRows(const Pixel* row, Pixel* out, size_t stride, uint32_t h) {
    constexpr uint32_t kBytes = W * uint32_t(sizeof(Pixel));
    if constexpr (kBytes >= 16) {
        U8x16 vectors[kBytes / 16];
        for (uint32_t k = 0; k < kBytes / 16; ++k)
            vectors[k] = U8x16::load(reinterpret_cast<const uint8_t*>(row) + 16 * k);
        for (uint32_t i = 0; i < h; ++i) {
            uint8_t* to = reinterpret_cast<uint8_t*>(out + i * stride);
            for (uint32_t k = 0; k < kBytes / 16; ++k)
                vectors[k].store(to + 16 * k);
        }
    } else if constexpr (kBytes == 8) {
        const uint64_t bits = prMemReadU64(row);
        for (uint32_t i = 0; i < h; ++i)
            prMemCopy(out + i * stride, &bits, sizeof(bits));
    } else {
        static_assert(kBytes == 4, "a row is at least four samples of a byte");
        const uint32_t bits = prMemReadU32(row);
        for (uint32_t i = 0; i < h; ++i)
            prMemCopy(out + i * stride, &bits, sizeof(bits));
    }
}

// Writes `value` to the W samples of `out`: a row of sixteen bytes or more in vectors of the sample's size, and a
// shorter one sample at a time.
template <uint32_t W, typename Pixel>
PR_FORCE_INLINE void fillRow(Pixel* out, uint32_t value) {
    if constexpr (W * sizeof(Pixel) < 16) {
        for (uint32_t j = 0; j < W; ++j)
            out[j] = Pixel(value);
    } else if constexpr (sizeof(Pixel) == 1) {
        const U8x16 values = U8x16::splat(uint8_t(value));
        for (uint32_t j = 0; j < W; j += 16)
            values.store(out + j);
    } else {
        const U16x8 values = U16x8::splat(uint16_t(value));
        for (uint32_t j = 0; j < W; j += 8)
            values.store(out + j);
    }
}

// The basic intra prediction process (AV1 7.11.2.2), which predicts with PAETH_PRED.
template <typename Pixel>
void predictPaeth(const uint16_t* above, const uint16_t* left, uint32_t w, uint32_t h, Pixel* out, size_t stride) {
    const int32_t topLeft = above[-1];
    for (uint32_t i = 0; i < h; ++i) {
        for (uint32_t j = 0; j < w; ++j) {
            const int32_t base = above[j] + left[i] - topLeft;
            const int32_t pLeft = abs(base - left[i]);
            const int32_t pTop = abs(base - above[j]);
            const int32_t pTopLeft = abs(base - topLeft);
            uint16_t value = uint16_t(topLeft);
            if (pLeft <= pTop && pLeft <= pTopLeft)
                value = left[i];
            else if (pTop <= pTopLeft)
                value = above[j];
            out[i * stride + j] = Pixel(value);
        }
    }
}

// The recursive intra prediction process (AV1 7.11.2.3): each 4x2 block from the 7 samples above and to its left, some
// of which it predicted before. A block's eight samples are a vector, each the sum of the 7 samples by its own taps:
// the taps of each of the 7 are a vector, by which the sample's splat multiplies. The two samples to a block's left
// after a row's first are the last of each row of the block before it, which splat from its vector. The positive taps
// of a sample, and the negative, sum to at most 28 in magnitude, so a sum of samples of up to 10 bits fits 16 bits, and
// of 12 bits 32. Round2Signed of a sum d is (d + 8 - (d < 0)) >> 4, and its result fits 16 bits.
template <typename Pixel>
void predictRecursive(const uint16_t* above, const uint16_t* left, Av1FilterIntraMode mode, uint32_t w, uint32_t h,
        uint32_t bitDepth, Pixel* out, size_t stride) {
    static_assert(kAv1IntraFilterScaleBits == 4, "the rounding below shifts by 4");
    I16x8 taps[7];
    for (uint32_t i = 0; i < 7; ++i) {
        int16_t lanes[8];
        for (uint32_t k = 0; k < 8; ++k)
            lanes[k] = kAv1IntraFilterTaps[mode][k][i];
        taps[i] = I16x8::load(lanes);
    }
    const I16x8 zero = I16x8::splat(0);
    const I16x8 pixelMax = I16x8::splat(int16_t((1 << bitDepth) - 1));
    const auto predict = [&]<bool Narrow>() PR_FORCE_INLINE_LAMBDA {
        for (uint32_t i2 = 0; i2 < h >> 1; ++i2) {
            Pixel* top = out + (i2 << 1) * stride;
            Pixel* bottom = top + stride;
            I16x8 previous = zero;
            for (uint32_t j4 = 0; j4 < w >> 2; ++j4) {
                int32_t p[5];
                for (uint32_t i = 0; i < 5; ++i) {
                    const int32_t column = int32_t(j4 << 2) + int32_t(i) - 1;
                    if (i2 == 0)
                        p[i] = above[column];
                    else if (j4 == 0 && i == 0)
                        p[i] = left[int32_t(i2 << 1) - 1];
                    else
                        p[i] = out[((i2 << 1) - 1) * stride + size_t(column)];
                }
                I16x8 samples[7];
                for (uint32_t i = 0; i < 5; ++i)
                    samples[i] = I16x8::splat(int16_t(p[i]));
                samples[5] = j4 == 0 ? I16x8::splat(int16_t(left[i2 << 1])) : splatLane<3>(previous);
                samples[6] = j4 == 0 ? I16x8::splat(int16_t(left[(i2 << 1) + 1])) : splatLane<7>(previous);
                I16x8 values;
                if constexpr (Narrow) {
                    I16x8 sum = samples[0] * taps[0];
                    for (uint32_t i = 1; i < 7; ++i)
                        sum = sum + samples[i] * taps[i];
                    values = shiftRight<4>(sum + I16x8::splat(8) + shiftRight<15>(sum));
                } else {
                    const I32x4 half = I32x4::splat(8);
                    const auto rounded = [&](I32x4 d) PR_FORCE_INLINE_LAMBDA {
                        return shiftRight<4>(d + half + shiftRight<31>(d));
                    };
                    I32x4 low = multiplyAddLow(samples[6], taps[6], zero, zero);
                    I32x4 high = multiplyAddHigh(samples[6], taps[6], zero, zero);
                    for (uint32_t i = 0; i < 6; i += 2) {
                        low = low + multiplyAddLow(samples[i], taps[i], samples[i + 1], taps[i + 1]);
                        high = high + multiplyAddHigh(samples[i], taps[i], samples[i + 1], taps[i + 1]);
                    }
                    values = I16x8::fromSaturated(rounded(low), rounded(high));
                }
                previous = clamp(values, zero, pixelMax);
                storePixelHalves(top + (j4 << 2), bottom + (j4 << 2), previous);
            }
        }
    };
    if (bitDepth <= 10)
        predict.template operator()<true>();
    else
        predict.template operator()<false>();
}

// The intra edge filter strength selection process (AV1 7.11.2.9).
uint32_t edgeFilterStrength(uint32_t w, uint32_t h, bool smoothNeighbor, int32_t delta) {
    const int32_t d = abs(delta);
    const uint32_t blkWh = w + h;
    uint32_t strength = 0;
    if (!smoothNeighbor) {
        if (blkWh <= 8) {
            if (d >= 56)
                strength = 1;
        } else if (blkWh <= 16) {
            if (d >= 40)
                strength = 1;
        } else if (blkWh <= 24) {
            if (d >= 8)
                strength = 1;
            if (d >= 16)
                strength = 2;
            if (d >= 32)
                strength = 3;
        } else if (blkWh <= 32) {
            strength = 1;
            if (d >= 4)
                strength = 2;
            if (d >= 32)
                strength = 3;
        } else {
            strength = 3;
        }
    } else {
        if (blkWh <= 8) {
            if (d >= 40)
                strength = 1;
            if (d >= 64)
                strength = 2;
        } else if (blkWh <= 16) {
            if (d >= 20)
                strength = 1;
            if (d >= 48)
                strength = 2;
        } else if (blkWh <= 24) {
            if (d >= 4)
                strength = 3;
        } else {
            strength = 3;
        }
    }
    return strength;
}

// The intra edge upsample selection process (AV1 7.11.2.10).
bool edgeUpsamples(uint32_t w, uint32_t h, bool smoothNeighbor, int32_t delta) {
    const int32_t d = abs(delta);
    if (d <= 0 || d >= 40)
        return false;
    return w + h <= (smoothNeighbor ? 8u : 16u);
}

// The intra edge filter process (AV1 7.11.2.12) of `size` samples of an edge from index -1.
//
// The filter reads the edge as it was, with its ends repeated past them, so the edge copies to `extended` with its
// first sample twice before it and its last twice after it. The kernel's weights sum to 16, so a sum of 12-bit samples
// fits 16 unsigned bits, in which eight samples run at a time, and the rest one at a time.
void filterEdge(uint16_t* edge, uint32_t size, uint32_t strength) {
    if (strength == 0)
        return;
    PR_ASSERT(size >= 1 && size <= kAv1IntraEdgeCapacity);
    uint16_t extended[kAv1IntraEdgeCapacity + 4];
    extended[0] = edge[-1];
    extended[1] = edge[-1];
    prMemCopy(extended + 2, edge - 1, size * sizeof(uint16_t));
    extended[size + 2] = extended[size + 1];
    extended[size + 3] = extended[size + 1];
    const uint8_t* kernel = kAv1IntraEdgeKernel[strength - 1];
    U16x8 taps[kAv1IntraEdgeTaps];
    for (uint32_t j = 0; j < uint32_t(kAv1IntraEdgeTaps); ++j)
        taps[j] = U16x8::splat(uint16_t(kernel[j]));
    uint32_t i = 1;
    for (; i + 8 <= size; i += 8) {
        U16x8 sum = U16x8::splat(8);
        for (uint32_t j = 0; j < uint32_t(kAv1IntraEdgeTaps); ++j)
            sum = sum + U16x8::load(extended + i + j) * taps[j];
        shiftRight(sum, 4).store(edge + i - 1);
    }
    for (; i < size; ++i) {
        int32_t sum = 0;
        for (uint32_t j = 0; j < uint32_t(kAv1IntraEdgeTaps); ++j)
            sum += kernel[j] * extended[i + j];
        edge[int32_t(i) - 1] = uint16_t((sum + 8) >> 4);
    }
}

// The intra edge upsample process (AV1 7.11.2.11): doubles `count` samples of an edge from index -1, which then holds
// samples from index -2 to 2 * count - 2.
void upsampleEdge(uint16_t* edge, uint32_t count, uint32_t bitDepth) {
    int32_t dup[kAv1IntraEdgeCapacity];
    dup[0] = edge[-1];
    for (int32_t i = -1; i < int32_t(count); ++i)
        dup[i + 2] = edge[i];
    dup[count + 2] = edge[int32_t(count) - 1];
    edge[-2] = uint16_t(dup[0]);
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t sum = -dup[i] + 9 * dup[i + 1] + 9 * dup[i + 2] - dup[i + 3];
        edge[2 * int32_t(i) - 1] = uint16_t(clip1(round2(sum, 4), bitDepth));
        edge[2 * i] = uint16_t(dup[i + 2]);
    }
}

// The directional intra prediction process (AV1 7.11.2.4). Returns the eight samples between each pair of consecutive
// edge samples from edge[ 0 ], `shift` 32nds of the way from the first: Round2( edge[ j ] * (32 - shift) + edge[ j + 1
// ] * shift, 5 ), for samples of type Pixel. A sum of 8-bit samples, at most 255 * 32, fits 16 bits, and of wider ones
// 32. It reads the edge up to edge[ 8 ].
template <typename Pixel>
PR_FORCE_INLINE I16x8 interpolate8(const uint16_t* edge, int32_t shift) {
    const int16_t near = int16_t(32 - shift);
    const int16_t far = int16_t(shift);
    const I16x8 a = asSigned(U16x8::load(edge));
    const I16x8 b = asSigned(U16x8::load(edge + 1));
    if constexpr (sizeof(Pixel) == 1)
        return shiftRightRound<5>(a * I16x8::splat(near) + b * I16x8::splat(far));
    else
        return I16x8::fromRounded<5>(multiplyAddLow(a, near, b, far), multiplyAddHigh(a, near, b, far));
}

// Writes `count` samples as interpolate8 computes them for samples of type Pixel, to `out` of type Out, sixteen at a
// time, then eight, and the rest one at a time. It reads the edge up to edge[ count ].
template <typename Pixel, typename Out>
PR_FORCE_INLINE void interpolate(const uint16_t* edge, int32_t shift, uint32_t count, Out* out) {
    uint32_t j = 0;
    for (; j + 16 <= count; j += 16)
        storePixels16(out + j, interpolate8<Pixel>(edge + j, shift), interpolate8<Pixel>(edge + j + 8, shift));
    for (; j + 8 <= count; j += 8)
        storePixels(out + j, interpolate8<Pixel>(edge + j, shift));
    for (; j < count; ++j)
        out[j] = Out(round2(edge[j] * (32 - shift) + edge[j + 1] * shift, 5));
}

template <typename Pixel>
void predictDirectional(uint16_t* above, uint16_t* left, const Av1IntraPredictor& predictor, Pixel* out, size_t stride) {
    const uint32_t w = 1u << predictor.log2Width;
    const uint32_t h = 1u << predictor.log2Height;
    const int32_t angle = kAv1ModeToAngle[predictor.mode] + predictor.angleDelta * kAv1AngleStep;
    uint32_t upsampleAbove = 0;
    uint32_t upsampleLeft = 0;
    if (predictor.edgeFilter) {
        const bool smooth = predictor.smoothNeighbor;
        if (angle != 90 && angle != 180) {
            if (angle > 90 && angle < 180 && w + h >= 24) {
                // The filter corner process (AV1 7.11.2.7).
                const uint16_t corner = uint16_t(round2(left[0] * 5 + above[-1] * 6 + above[0] * 5, 4));
                above[-1] = corner;
                left[-1] = corner;
            }
            if (predictor.haveAbove) {
                const uint32_t strength = edgeFilterStrength(w, h, smooth, angle - 90);
                const uint32_t count = min(w, predictor.aboveExtent) + (angle < 90 ? h : 0) + 1;
                filterEdge(above, count, strength);
            }
            if (predictor.haveLeft) {
                const uint32_t strength = edgeFilterStrength(w, h, smooth, angle - 180);
                const uint32_t count = min(h, predictor.leftExtent) + (angle > 180 ? w : 0) + 1;
                filterEdge(left, count, strength);
            }
        }
        if (edgeUpsamples(w, h, smooth, angle - 90)) {
            upsampleAbove = 1;
            upsampleEdge(above, w + (angle < 90 ? h : 0), predictor.bitDepth);
        }
        if (edgeUpsamples(w, h, smooth, angle - 180)) {
            upsampleLeft = 1;
            upsampleEdge(left, h + (angle > 180 ? w : 0), predictor.bitDepth);
        }
    }
    // Each zone's samples along a row of the area (along a column for zone 3) read the edge at positions a fixed step
    // apart, with one fraction, so each runs as a loop across them.
    if (angle < 90) {
        const int32_t dx = kAv1DrIntraDerivative[angle];
        const int32_t maxBaseX = int32_t((w + h - 1) << upsampleAbove);
        for (uint32_t i = 0; i < h; ++i) {
            const int32_t idx = int32_t(i + 1) * dx;
            const int32_t shift = ((idx << upsampleAbove) >> 1) & 0x1F;
            const int32_t base = idx >> (6 - upsampleAbove);
            // The samples whose position lies before maxBaseX; the rest take the edge's last sample.
            uint32_t count = 0;
            if (base < maxBaseX)
                count = min(w, uint32_t((maxBaseX - base + (1 << upsampleAbove) - 1) >> upsampleAbove));
            Pixel* row = out + i * stride;
            const uint16_t* edge = above + base;
            if (upsampleAbove == 0) {
                interpolate<Pixel>(edge, shift, count, row);
            } else {
                for (uint32_t j = 0; j < count; ++j)
                    row[j] = Pixel(round2(edge[2 * j] * (32 - shift) + edge[2 * j + 1] * shift, 5));
            }
            for (uint32_t j = count; j < w; ++j)
                row[j] = Pixel(above[maxBaseX]);
        }
    } else if (angle > 90 && angle < 180) {
        const int32_t dx = kAv1DrIntraDerivative[180 - angle];
        const int32_t dy = kAv1DrIntraDerivative[angle - 90];
        // A sample reads the above edge where its position there, (j << 6) - (i + 1) * dx in 64ths, is at least -64,
        // which holds from the row's first such j on, and the left edge before it.
        const auto firstAbove = [&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
            return min(w, uint32_t(max(0, (int32_t(i + 1) * dx - 64 + 63) >> 6)));
        };
        // Down a column, a sample's position on the left edge, (i << 6) - (j + 1) * dy in 64ths, steps by one sample
        // per row at one fraction, so the samples that read the left edge are computed by columns, in bands of up to
        // eight rows, each column of a band as one vector, and eight columns transpose into the band's rows. A band
        // covers each column that any of its rows reads the left edge at, and the rows then write their samples that
        // read the above edge over the band's. A column's band starts at most seven rows before its first sample on the
        // left edge, at LeftCol[ -1 ] or after, and those rows' samples, which the above edge replaces, read from
        // LeftCol[ -8 ], whose samples before LeftCol[ -1 ] are set to zero. A column's vector reads up to seven rows
        // past the last band's, whose samples it does not write, within the edge's w + h samples where the area is at
        // least 8 by 8 or 16 by 4.
        const bool leftByColumns = upsampleLeft == 0 && w >= 8 && (h >= 8 || w >= 16);
        if (leftByColumns) {
            static_assert(kAv1IntraEdgeOrigin >= 9);
            U16x8::splat(0).store(left - 9);
            const uint32_t bandRows = min(h, 8u);
            for (uint32_t r = 0; r < h; r += 8) {
                const uint32_t columns = firstAbove(r + bandRows - 1);
                for (uint32_t j0 = 0; j0 < columns; j0 += 8) {
                    I16x8 tile[8];
                    for (uint32_t c = 0; c < 8; ++c) {
                        const uint32_t j = j0 + c;
                        if (j >= columns) {
                            tile[c] = I16x8::splat(0);
                            continue;
                        }
                        const int32_t idx = int32_t(r << 6) - int32_t(j + 1) * dy;
                        PR_ASSERT((idx >> 6) >= -8);
                        tile[c] = interpolate8<Pixel>(left + (idx >> 6), (idx >> 1) & 0x1F);
                    }
                    transpose(tile);
                    for (uint32_t k = 0; k < bandRows; ++k)
                        storePixels(out + (r + k) * stride + j0, tile[k]);
                }
            }
        }
        for (uint32_t i = 0; i < h; ++i) {
            const int32_t offset = int32_t(i + 1) * dx;
            const uint32_t first = firstAbove(i);
            Pixel* row = out + i * stride;
            for (uint32_t j = 0; j < (leftByColumns ? 0 : first); ++j) {
                const int32_t idx = int32_t(i << 6) - int32_t(j + 1) * dy;
                const int32_t base = idx >> (6 - upsampleLeft);
                const int32_t shift = ((idx * (1 << upsampleLeft)) >> 1) & 0x1F;
                row[j] = Pixel(round2(left[base] * (32 - shift) + left[base + 1] * shift, 5));
            }
            if (first == w)
                continue;
            const int32_t idx = int32_t(first << 6) - offset;
            const int32_t shift = ((idx * (1 << upsampleAbove)) >> 1) & 0x1F;
            const uint16_t* edge = above + (idx >> (6 - upsampleAbove));
            const uint32_t count = w - first;
            Pixel* rest = row + first;
            if (upsampleAbove == 0) {
                interpolate<Pixel>(edge, shift, count, rest);
            } else {
                for (uint32_t j = 0; j < count; ++j)
                    rest[j] = Pixel(round2(edge[2 * j] * (32 - shift) + edge[2 * j + 1] * shift, 5));
            }
        }
    } else if (angle > 180) {
        // Each column is computed down its rows into a transposed area, which then turns into the output's rows, in
        // tiles of 8 by 8 if both sides are at least 8.
        const int32_t dy = kAv1DrIntraDerivative[270 - angle];
        uint16_t transposed[64 * 64];
        for (uint32_t j = 0; j < w; ++j) {
            const int32_t idx = int32_t(j + 1) * dy;
            const int32_t shift = ((idx << upsampleLeft) >> 1) & 0x1F;
            const uint16_t* edge = left + (idx >> (6 - upsampleLeft));
            uint16_t* column = transposed + j * h;
            if (upsampleLeft == 0) {
                interpolate<Pixel>(edge, shift, h, column);
            } else {
                for (uint32_t i = 0; i < h; ++i)
                    column[i] = uint16_t(round2(edge[2 * i] * (32 - shift) + edge[2 * i + 1] * shift, 5));
            }
        }
        if (w >= 8 && h >= 8) {
            for (uint32_t i = 0; i < h; i += 8) {
                for (uint32_t j = 0; j < w; j += 8) {
                    I16x8 tile[8];
                    for (uint32_t c = 0; c < 8; ++c)
                        tile[c] = asSigned(U16x8::load(transposed + (j + c) * h + i));
                    transpose(tile);
                    for (uint32_t r = 0; r < 8; ++r)
                        storePixels(out + (i + r) * stride + j, tile[r]);
                }
            }
            return;
        }
        for (uint32_t i = 0; i < h; ++i) {
            Pixel* row = out + i * stride;
            for (uint32_t j = 0; j < w; ++j)
                row[j] = Pixel(transposed[j * h + i]);
        }
    } else if (angle == 90) {
        withWidth(predictor.log2Width, [&]<uint32_t W>() PR_FORCE_INLINE_LAMBDA {
            Pixel row[W];
            if constexpr (W == 4) {
                for (uint32_t j = 0; j < W; ++j)
                    row[j] = Pixel(above[j]);
            } else {
                for (uint32_t j = 0; j < W; j += 8)
                    storePixels(row + j, U16x8::load(above + j));
            }
            fillRows<W>(row, out, stride, h);
        });
    } else {
        withWidth(predictor.log2Width, [&]<uint32_t W>() PR_FORCE_INLINE_LAMBDA {
            for (uint32_t i = 0; i < h; ++i)
                fillRow<W>(out + i * stride, left[i]);
        });
    }
}

// The DC intra prediction process (AV1 7.11.2.5): the average of the edges that the block has, or the middle of the
// range. Each edge of at least eight samples sums eight at a time in 32-bit lanes.
template <typename Pixel>
void predictDc(const uint16_t* above, const uint16_t* left, const Av1IntraPredictor& predictor, Pixel* out, size_t stride) {
    const uint32_t log2W = predictor.log2Width;
    const uint32_t log2H = predictor.log2Height;
    const uint32_t w = 1u << log2W;
    const uint32_t h = 1u << log2H;
    const auto sum = [](const uint16_t* edge, uint32_t count) PR_FORCE_INLINE_LAMBDA {
        if (count < 8) {
            uint32_t total = 0;
            for (uint32_t k = 0; k < count; ++k)
                total += edge[k];
            return total;
        }
        I32x4 total = I32x4::splat(0);
        for (uint32_t k = 0; k < count; k += 8)
            total = total + pairSums(asSigned(U16x8::load(edge + k)));
        return uint32_t(laneSum(total));
    };
    uint32_t average = 1u << (predictor.bitDepth - 1);
    if (predictor.haveLeft && predictor.haveAbove)
        average = (sum(above, w) + sum(left, h) + ((w + h) >> 1)) / (w + h);
    else if (predictor.haveLeft)
        average = (sum(left, h) + (h >> 1)) >> log2H;
    else if (predictor.haveAbove)
        average = (sum(above, w) + (w >> 1)) >> log2W;
    withWidth(log2W, [&]<uint32_t W>() PR_FORCE_INLINE_LAMBDA {
        for (uint32_t i = 0; i < h; ++i)
            fillRow<W>(out + i * stride, average);
    });
}

// The smooth intra prediction process (AV1 7.11.2.6). Each smooth predictor weighs the sample above and the bottom left
// one by its row's weight, or the sample to the left and the top right one by its column's, or both, eight samples at a
// time: a row's, or two rows of four. At 8 bits each weighted pair is at most 256 * 255, which fits 16 unsigned bits,
// and the halving add of two rounds as their sum does, since Floor( (Floor( (a + b) / 2 ) + 128) / 256 ) is Round2( a +
// b, 9 ); wider samples sum 16-bit products in 32 bits.
template <typename Pixel>
void predictSmooth(const uint16_t* above, const uint16_t* left, const Av1IntraPredictor& predictor, Pixel* out, size_t stride) {
    const uint32_t w = 1u << predictor.log2Width;
    const uint32_t h = 1u << predictor.log2Height;
    const uint8_t* weightsX = kSmoothWeights[predictor.log2Width];
    const uint8_t* weightsY = kSmoothWeights[predictor.log2Height];
    const I16x8 bottomLefts = I16x8::splat(int16_t(left[h - 1]));
    const I16x8 topRights = I16x8::splat(int16_t(above[w - 1]));
    const I16x8 full = I16x8::splat(256);
    const auto run = [&]<Av1PredictionMode Mode>() PR_FORCE_INLINE_LAMBDA {
        // The prediction of eight samples from those above them and to their left, by their rows' and columns' weights.
        const auto predict = [&](I16x8 aboves, I16x8 lefts, I16x8 wy, I16x8 wx) PR_FORCE_INLINE_LAMBDA {
            const I16x8 restY = full - wy;
            const I16x8 restX = full - wx;
            if constexpr (sizeof(Pixel) == 1) {
                const U16x8 vertical = asUnsigned(aboves * wy + bottomLefts * restY);
                const U16x8 horizontal = asUnsigned(lefts * wx + topRights * restX);
                U16x8 sum = vertical;
                if constexpr (Mode == Av1PredictionMode_Smooth)
                    sum = halvingAdd(vertical, horizontal);
                else if constexpr (Mode == Av1PredictionMode_SmoothH)
                    sum = horizontal;
                return asSigned(shiftRight(sum + U16x8::splat(128), 8));
            } else {
                const I32x4 verticalLow = multiplyAddLow(aboves, wy, bottomLefts, restY);
                const I32x4 verticalHigh = multiplyAddHigh(aboves, wy, bottomLefts, restY);
                const I32x4 horizontalLow = multiplyAddLow(lefts, wx, topRights, restX);
                const I32x4 horizontalHigh = multiplyAddHigh(lefts, wx, topRights, restX);
                if constexpr (Mode == Av1PredictionMode_Smooth)
                    return I16x8::fromRounded<9>(verticalLow + horizontalLow, verticalHigh + horizontalHigh);
                else if constexpr (Mode == Av1PredictionMode_SmoothV)
                    return I16x8::fromRounded<8>(verticalLow, verticalHigh);
                else
                    return I16x8::fromRounded<8>(horizontalLow, horizontalHigh);
            }
        };
        if (w == 4) {
            const int16_t columns[8] = {
                int16_t(weightsX[0]), int16_t(weightsX[1]), int16_t(weightsX[2]), int16_t(weightsX[3]),
                int16_t(weightsX[0]), int16_t(weightsX[1]), int16_t(weightsX[2]), int16_t(weightsX[3]),
            };
            const I16x8 wx = I16x8::load(columns);
            const I16x8 aboves = asSigned(U16x8::loadHalves(above, above));
            for (uint32_t i = 0; i < h; i += 2) {
                Pixel* row = out + i * stride;
                const I16x8 lefts = I16x8::splatHalves(int16_t(left[i]), int16_t(left[i + 1]));
                const I16x8 wy = I16x8::splatHalves(int16_t(weightsY[i]), int16_t(weightsY[i + 1]));
                storePixelHalves(row, row + stride, predict(aboves, lefts, wy, wx));
            }
            return;
        }
        for (uint32_t i = 0; i < h; ++i) {
            Pixel* row = out + i * stride;
            const I16x8 lefts = I16x8::splat(int16_t(left[i]));
            const I16x8 wy = I16x8::splat(int16_t(weightsY[i]));
            // Eight samples from column j; a row of sixteen or more stores sixteen at a time.
            const auto at = [&](uint32_t j) PR_FORCE_INLINE_LAMBDA {
                const I16x8 aboves = asSigned(U16x8::load(above + j));
                return predict(aboves, lefts, wy, asSigned(U16x8::loadWidened(weightsX + j)));
            };
            if (w == 8) {
                storePixels(row, at(0));
                continue;
            }
            for (uint32_t j = 0; j < w; j += 16)
                storePixels16(row + j, at(j), at(j + 8));
        }
    };
    if (predictor.mode == Av1PredictionMode_Smooth)
        run.template operator()<Av1PredictionMode_Smooth>();
    else if (predictor.mode == Av1PredictionMode_SmoothV)
        run.template operator()<Av1PredictionMode_SmoothV>();
    else
        run.template operator()<Av1PredictionMode_SmoothH>();
}

} // namespace

template <typename Pixel>
void av1IntraPredict(Av1IntraEdges& edges, const Av1IntraPredictor& predictor, Pixel* out, size_t stride) {
    PR_ASSERT(predictor.log2Width >= 2 && predictor.log2Width <= 6);
    PR_ASSERT(predictor.log2Height >= 2 && predictor.log2Height <= 6);
    uint16_t* above = edges.above + kAv1IntraEdgeOrigin;
    uint16_t* left = edges.left + kAv1IntraEdgeOrigin;
    const uint32_t w = 1u << predictor.log2Width;
    const uint32_t h = 1u << predictor.log2Height;
    const Av1PredictionMode mode = predictor.mode;
    if (predictor.useFilterIntra)
        predictRecursive(above, left, predictor.filterIntraMode, w, h, predictor.bitDepth, out, stride);
    else if (av1IsDirectionalMode(mode))
        predictDirectional(above, left, predictor, out, stride);
    else if (mode == Av1PredictionMode_Smooth || mode == Av1PredictionMode_SmoothV || mode == Av1PredictionMode_SmoothH)
        predictSmooth(above, left, predictor, out, stride);
    else if (mode == Av1PredictionMode_Dc)
        predictDc(above, left, predictor, out, stride);
    else
        predictPaeth(above, left, w, h, out, stride);
}

template void av1IntraPredict<uint8_t>(Av1IntraEdges& edges, const Av1IntraPredictor& predictor, uint8_t* out, size_t stride);
template void av1IntraPredict<uint16_t>(Av1IntraEdges& edges, const Av1IntraPredictor& predictor, uint16_t* out, size_t stride);

} // namespace pr_impl

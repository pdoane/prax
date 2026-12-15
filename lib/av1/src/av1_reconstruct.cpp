// AV1's prediction and reconstruction of a frame's blocks.

#include "av1/src/av1_reconstruct.h"

#include "pr/assert.h"
#include "pr/min_max.h"
#include "pr/simd.h"

#include "av1/src/av1_intra.h"
#include "av1/src/av1_transform.h"

namespace pr_impl {

namespace {

int32_t round2(int32_t value, uint32_t bits) {
    return (value + ((1 << bits) >> 1)) >> bits;
}

uint16_t clip1(int32_t value, uint32_t bitDepth) {
    return uint16_t(clamp(value, 0, (1 << bitDepth) - 1));
}

// The subsampling of `plane`'s columns and rows.
uint32_t subsamplingX(const Av1Reconstructor& reconstructor, uint32_t plane) {
    return plane == 0 ? 0 : reconstructor.sequence->color.subsamplingX;
}

uint32_t subsamplingY(const Av1Reconstructor& reconstructor, uint32_t plane) {
    return plane == 0 ? 0 : reconstructor.sequence->color.subsamplingY;
}

// Returns sample (x, y) of `plane`.
template <typename Pixel>
Pixel* sampleAt(const Av1PlaneView<Pixel>& plane, uint32_t x, uint32_t y) {
    PR_ASSERT(x < plane.width && y < plane.height);
    return plane.at(x, y);
}

template <typename Pixel>
void predictIntra(Av1Reconstructor& reconstructor, const Av1IntraPrediction& prediction) {
    const Av1PlaneView<Pixel> plane = av1PlaneView<Pixel>(reconstructor.frame->planes[prediction.plane]);
    const uint32_t bitDepth = reconstructor.sequence->color.bitDepth;
    const uint32_t x = prediction.x;
    const uint32_t y = prediction.y;
    const uint32_t w = 1u << prediction.log2Width;
    const uint32_t h = 1u << prediction.log2Height;
    const uint32_t maxX = ((reconstructor.header->miCols * uint32_t(kAv1MiSize)) >> subsamplingX(reconstructor,
        prediction.plane)) - 1;
    const uint32_t maxY = ((reconstructor.header->miRows * uint32_t(kAv1MiSize)) >> subsamplingY(reconstructor,
        prediction.plane)) - 1;
    PR_ASSERT(x <= maxX && y <= maxY);
    const bool haveLeft = prediction.haveLeft;
    const bool haveAbove = prediction.haveAbove;

    const Av1IntraPredictor predictor = {
        .mode = prediction.mode,
        .angleDelta = prediction.angleDelta,
        .useFilterIntra = prediction.useFilterIntra,
        .filterIntraMode = prediction.filterIntraMode,
        .log2Width = prediction.log2Width,
        .log2Height = prediction.log2Height,
        .bitDepth = uint8_t(bitDepth),
        .haveLeft = haveLeft,
        .haveAbove = haveAbove,
        .edgeFilter = reconstructor.sequence->enableIntraEdgeFilter,
        .smoothNeighbor = prediction.smoothNeighbor,
        .aboveExtent = maxX - x + 1,
        .leftExtent = maxY - y + 1,
    };

    // AboveRow and LeftCol (AV1 7.11.2), as many samples of each as the prediction reads.
    Av1IntraEdges edges;
    uint16_t* above = edges.above + kAv1IntraEdgeOrigin;
    uint16_t* left = edges.left + kAv1IntraEdgeOrigin;
    const Av1IntraEdgeCounts counts = av1IntraEdgeCounts(predictor);
    // Each edge reads the samples up to its limit, eight at a time where they are, and repeats the last.
    if (haveAbove) {
        const uint32_t count = counts.above;
        const Pixel* row = sampleAt(plane, x, y - 1);
        const uint32_t aboveLimit = min(maxX, x + (prediction.haveAboveRight ? 2 * w : w) - 1);
        const uint32_t inside = min(count, aboveLimit - x + 1);
        uint32_t i = 0;
        for (; i + 8 <= inside; i += 8)
            loadPixels(row + i).store(above + i);
        for (; i < inside; ++i)
            above[i] = row[i];
        for (; i < count; ++i)
            above[i] = row[inside - 1];
    } else {
        const uint16_t value = haveLeft ? uint16_t(*sampleAt(plane, x - 1, y)) : uint16_t((1u << (bitDepth - 1)) - 1);
        for (uint32_t i = 0; i < counts.above; ++i)
            above[i] = value;
    }
    if (haveLeft) {
        const uint32_t count = counts.left;
        const uint32_t leftLimit = min(maxY, y + (prediction.haveBelowLeft ? 2 * h : h) - 1);
        const uint32_t inside = min(count, leftLimit - y + 1);
        const Pixel* column = sampleAt(plane, x - 1, y);
        uint32_t i = 0;
        for (; i < inside; ++i)
            left[i] = column[size_t(i) * plane.stride];
        for (; i < count; ++i)
            left[i] = left[inside - 1];
    } else {
        const uint16_t value = haveAbove ? uint16_t(*sampleAt(plane, x, y - 1)) : uint16_t((1u << (bitDepth - 1)) + 1);
        for (uint32_t i = 0; i < counts.left; ++i)
            left[i] = value;
    }
    if (haveAbove && haveLeft)
        above[-1] = *sampleAt(plane, x - 1, y - 1);
    else if (haveAbove)
        above[-1] = *sampleAt(plane, x, y - 1);
    else if (haveLeft)
        above[-1] = *sampleAt(plane, x - 1, y);
    else
        above[-1] = uint16_t(1u << (bitDepth - 1));
    left[-1] = above[-1];

    PR_ASSERT(x + w <= plane.width && y + h <= plane.height);
    av1IntraPredict(edges, predictor, sampleAt(plane, x, y), plane.stride);
}

template <typename Pixel>
void predictPalette(Av1Reconstructor& reconstructor, const Av1PalettePrediction& prediction) {
    const Av1PlaneView<Pixel> plane = av1PlaneView<Pixel>(reconstructor.frame->planes[prediction.plane]);
    const uint32_t w = kAv1TxWidth[prediction.txSize];
    const uint32_t h = kAv1TxHeight[prediction.txSize];
    PR_ASSERT(prediction.x + w <= plane.width && prediction.y + h <= plane.height);
    for (uint32_t i = 0; i < h; ++i) {
        Pixel* row = sampleAt(plane, prediction.x, prediction.y + i);
        const uint8_t* indices = prediction.indices + size_t(i) * prediction.stride;
        for (uint32_t j = 0; j < w; ++j)
            row[j] = Pixel(prediction.colors[indices[j]]);
    }
}

// Writes L less lumaAvg (AV1 7.11.5) of the chroma area of `prediction`, the luma subsampled by SubX and SubY with 3
// fractional bits less its average, to `out`, in rows of its width. Luma past the maximum extent repeats its edge. The
// subsampled luma, of at most 12 bits less SubX and SubY plus 3, and its difference from the average fit 16 bits. Eight
// values at a time are within the extent run in vectors, and the rest one at a time.
template <typename Pixel, uint32_t SubX, uint32_t SubY>
void lumaAc(const Av1PlaneView<Pixel>& luma, const Av1CflPrediction& prediction, uint32_t log2W, uint32_t log2H,
        int16_t* out) {
    const uint32_t w = 1u << log2W;
    const uint32_t h = 1u << log2H;
    // The columns whose luma lies within the maximum extent, from the first; the rest repeat the last of the extent.
    const uint32_t lastX = prediction.maxLumaWidth - (1u << SubX);
    const uint32_t inside = min(w, ((lastX >> SubX) + 1) - min(prediction.x, (lastX >> SubX) + 1));
    const uint32_t vectorInside = inside & ~7u;
    int32_t sum = 0;
    I32x4 sums = I32x4::splat(0);
    for (uint32_t i = 0; i < h; ++i) {
        const uint32_t lumaY = min((prediction.y + i) << SubY, prediction.maxLumaHeight - (1u << SubY));
        const Pixel* top = luma.row(lumaY);
        const Pixel* bottom = top + (SubY != 0 ? luma.stride : 0);
        int16_t* row = out + size_t(i) * w;
        for (uint32_t j = 0; j < vectorInside; j += 8) {
            const size_t x = size_t(prediction.x + j) << SubX;
            const auto columns = [&](size_t at) PR_FORCE_INLINE_LAMBDA {
                U16x8 v = loadPixels(top + at);
                if constexpr (SubY != 0)
                    v = v + loadPixels(bottom + at);
                return asSigned(v);
            };
            I16x8 values;
            if constexpr (SubX != 0)
                values = I16x8::fromSaturated(pairSums(columns(x)), pairSums(columns(x + 8)));
            else
                values = columns(x);
            values = shiftLeft<3 - int32_t(SubX) - int32_t(SubY)>(values);
            values.store(row + j);
            sums = sums + pairSums(values);
        }
        // The subsampled luma whose first sample is in column `x`.
        const auto at = [&](uint32_t x) PR_FORCE_INLINE_LAMBDA {
            int32_t t = top[x];
            if constexpr (SubX != 0)
                t += top[x + 1];
            if constexpr (SubY != 0) {
                t += bottom[x];
                if constexpr (SubX != 0)
                    t += bottom[x + 1];
            }
            return t << (3 - SubX - SubY);
        };
        for (uint32_t j = vectorInside; j < inside; ++j) {
            row[j] = int16_t(at((prediction.x + j) << SubX));
            sum += row[j];
        }
        if (inside < w) {
            const int32_t edge = at(lastX);
            for (uint32_t j = inside; j < w; ++j)
                row[j] = int16_t(edge);
            sum += edge * int32_t(w - inside);
        }
    }
    const I16x8 average = I16x8::splat(int16_t(round2(sum + laneSum(sums), log2W + log2H)));
    for (uint32_t k = 0; k < w * h; k += 8)
        (I16x8::load(out + k) - average).store(out + k);
}

// Adds a w by h residual to the samples of `plane` at (x, y), clipped to the samples' range, sixteen samples at a time
// from a row of at least sixteen, and otherwise eight, from one row of eight or two rows of four. `residual(i, j)`
// gives the residual's eight values at row i and column j, a multiple of 8, or of rows i and i + 1 if w is 4, saturated
// to 16 bits. Saturation keeps the clipped sum: a sample is within 12 bits, so its saturated sum with a residual past
// 16 bits still lies past the range on the residual's side. Samples of 8 bits store with unsigned saturation, which
// clips them.
template <typename Pixel, typename Residual>
PR_FORCE_INLINE void addResidual(const Av1PlaneView<Pixel>& plane, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
        uint32_t bitDepth, Residual residual) {
    PR_ASSERT(x + w <= plane.width && y + h <= plane.height);
    const I16x8 zero = I16x8::splat(0);
    const I16x8 pixelMax = I16x8::splat(int16_t((1 << bitDepth) - 1));
    const auto add = [&](U16x8 samples, I16x8 values) PR_FORCE_INLINE_LAMBDA {
        const I16x8 sum = addSaturate(asSigned(samples), values);
        if constexpr (sizeof(Pixel) == 1)
            return sum;
        else
            return clamp(sum, zero, pixelMax);
    };
    if (w == 4) {
        for (uint32_t i = 0; i < h; i += 2) {
            Pixel* top = plane.at(x, y + i);
            Pixel* bottom = top + plane.stride;
            const U16x8 samples = loadPixelHalves(top, bottom);
            storePixelHalves(top, bottom, add(samples, residual(i, 0)));
        }
        return;
    }
    if (w == 8) {
        for (uint32_t i = 0; i < h; ++i) {
            Pixel* row = plane.at(x, y + i);
            storePixels(row, add(loadPixels(row), residual(i, 0)));
        }
        return;
    }
    for (uint32_t i = 0; i < h; ++i) {
        Pixel* row = plane.at(x, y + i);
        for (uint32_t j = 0; j < w; j += 16) {
            const SimdPair<U16x8> samples = loadPixels16(row + j);
            storePixels16(row + j, add(samples.low, residual(i, j)), add(samples.high, residual(i, j + 8)));
        }
    }
}

template <typename Pixel>
void predictChromaFromLuma(Av1Reconstructor& reconstructor, const Av1CflPrediction& prediction) {
    PR_ASSERT(prediction.plane > 0);
    const Av1PlaneView<Pixel> plane = av1PlaneView<Pixel>(reconstructor.frame->planes[prediction.plane]);
    const uint32_t bitDepth = reconstructor.sequence->color.bitDepth;
    const uint32_t log2W = kAv1TxWidthLog2[prediction.txSize];
    const uint32_t log2H = kAv1TxHeightLog2[prediction.txSize];
    const uint32_t w = 1u << log2W;
    const uint32_t h = 1u << log2H;
    PR_ASSERT(w <= 32 && h <= 32);

    // Both chroma planes of an area read the same luma, which the first computes.
    Av1CflAc& cache = reconstructor.cflAc;
    if (!cache.valid || cache.x != prediction.x || cache.y != prediction.y || cache.txSize != prediction.txSize) {
        const Av1PlaneView<Pixel> luma = av1PlaneView<Pixel>(reconstructor.frame->planes[0]);
        const uint32_t subX = reconstructor.sequence->color.subsamplingX;
        const uint32_t subY = reconstructor.sequence->color.subsamplingY;
        if (subX != 0 && subY != 0)
            lumaAc<Pixel, 1, 1>(luma, prediction, log2W, log2H, cache.values);
        else if (subX != 0)
            lumaAc<Pixel, 1, 0>(luma, prediction, log2W, log2H, cache.values);
        else
            lumaAc<Pixel, 0, 0>(luma, prediction, log2W, log2H, cache.values);
        cache.valid = true;
        cache.x = prediction.x;
        cache.y = prediction.y;
        cache.txSize = prediction.txSize;
    }

    // Each value scales by alpha, in 32 bits, and rounds off 6 bits with halves away from zero (Round2Signed), which is
    // (d + 32 - (d < 0)) >> 6. The scaled values, of at most 16 * 2^15 / 2^6, fit 16 bits.
    const int16_t alpha = int16_t(prediction.alpha);
    const I16x8 zero = I16x8::splat(0);
    const I32x4 half = I32x4::splat(32);
    const auto scaled = [&](I32x4 d) PR_FORCE_INLINE_LAMBDA { return shiftRight<6>(d + half + shiftRight<31>(d)); };
    const int16_t* values = cache.values;
    addResidual(plane, prediction.x, prediction.y, w, h, bitDepth, [&](uint32_t i, uint32_t j) PR_FORCE_INLINE_LAMBDA {
        const I16x8 ac = w == 4 ? I16x8::load(values + size_t(i) * 4) : I16x8::load(values + size_t(i) * w + j);
        return I16x8::fromSaturated(scaled(multiplyAddLow(ac, alpha, zero, 0)), scaled(multiplyAddHigh(ac, alpha, zero, 0)));
    });
}

template <typename Pixel>
void predictBlockCopy(Av1Reconstructor& reconstructor, const Av1BlockCopy& copy) {
    const PrAv1FrameHeader& header = *reconstructor.header;
    const Av1PlaneView<Pixel> plane = av1PlaneView<Pixel>(reconstructor.frame->planes[copy.plane]);
    const uint32_t bitDepth = reconstructor.sequence->color.bitDepth;
    const uint32_t subX = subsamplingX(reconstructor, copy.plane);
    const uint32_t subY = subsamplingY(reconstructor, copy.plane);

    // The rounding variables derivation process (AV1 7.11.3.2) of a prediction from one reference.
    const uint32_t interRound0 = bitDepth == 12 ? 5 : 3;
    const uint32_t interRound1 = bitDepth == 12 ? 9 : 11;

    // The motion vector scaling process (AV1 7.11.3.3) with the frame as its own reference, whose scale is 1.
    const int64_t width = header.frameWidth;
    const int64_t height = header.frameHeight;
    const int64_t xScale = ((width << kAv1RefScaleShift) + width / 2) / width;
    const int64_t yScale = ((height << kAv1RefScaleShift) + height / 2) / height;
    const int64_t halfSample = 1 << (kAv1SubpelBits - 1);
    const int64_t origX = (int64_t(copy.x) << kAv1SubpelBits) + ((2 * copy.mv.col) >> subX) + halfSample;
    const int64_t origY = (int64_t(copy.y) << kAv1SubpelBits) + ((2 * copy.mv.row) >> subY) + halfSample;
    const int64_t baseX = origX * xScale - (halfSample << kAv1RefScaleShift);
    const int64_t baseY = origY * yScale - (halfSample << kAv1RefScaleShift);
    const int64_t offset = (1 << (kAv1ScaleSubpelBits - kAv1SubpelBits)) / 2;
    const uint32_t positionBits = kAv1RefScaleShift + kAv1SubpelBits - kAv1ScaleSubpelBits;
    const auto round2Signed64 = [](int64_t value, uint32_t bits) {
        const int64_t half = int64_t(1) << (bits - 1);
        return value >= 0 ? (value + half) >> bits : -((-value + half) >> bits);
    };
    const int32_t startX = int32_t(round2Signed64(baseX, positionBits) + offset);
    const int32_t startY = int32_t(round2Signed64(baseY, positionBits) + offset);
    const int32_t stepX = int32_t(round2Signed64(xScale, kAv1RefScaleShift - kAv1ScaleSubpelBits));
    const int32_t stepY = int32_t(round2Signed64(yScale, kAv1RefScaleShift - kAv1ScaleSubpelBits));

    // The block inter prediction process (AV1 7.11.3.4) through the bilinear filter, which weights only the taps at 3
    // and 4. The prediction reads the mode info area of the frame, which is not cropped to the frame's extent.
    const int32_t lastX = int32_t(((header.miCols * uint32_t(kAv1MiSize) + subX) >> subX) - 1);
    const int32_t lastY = int32_t(((header.miRows * uint32_t(kAv1MiSize) + subY) >> subY) - 1);
    const int16_t(*filters)[8] = kAv1SubpelFilters[PrAv1InterpFilter_Bilinear];
    const auto horizontal = [&](int32_t row, uint32_t c) {
        const Pixel* samples = plane.row(uint32_t(clamp(row, 0, lastY)));
        const int32_t p = startX + stepX * int32_t(c);
        const int16_t* filter = filters[(p >> 6) & kAv1SubpelMask];
        const int32_t x = p >> 10;
        int32_t sum = filter[3] * samples[clamp(x, 0, lastX)];
        if (filter[4] != 0)
            sum += filter[4] * samples[clamp(x + 1, 0, lastX)];
        return round2(sum, interRound0);
    };
    PR_ASSERT(copy.x + copy.width <= plane.width && copy.y + copy.height <= plane.height);
    for (uint32_t r = 0; r < copy.height; ++r) {
        const int32_t p = (startY & 1023) + stepY * int32_t(r);
        const int16_t* filter = filters[(p >> 6) & kAv1SubpelMask];
        const int32_t row = (startY >> 10) + (p >> 10);
        Pixel* out = sampleAt(plane, copy.x, copy.y + r);
        for (uint32_t c = 0; c < copy.width; ++c) {
            int32_t sum = filter[3] * horizontal(row, c);
            if (filter[4] != 0)
                sum += filter[4] * horizontal(row + 1, c);
            out[c] = Pixel(clip1(round2(sum, interRound1), bitDepth));
        }
    }
}

template <typename Pixel>
void reconstruct(Av1Reconstructor& reconstructor, const Av1TransformBlock& block) {
    const Av1PlaneView<Pixel> plane = av1PlaneView<Pixel>(reconstructor.frame->planes[block.plane]);
    const uint32_t bitDepth = reconstructor.sequence->color.bitDepth;
    const Av1TxSize txSize = block.txSize;
    const Av1TxType txType = block.txType;
    const uint32_t w = kAv1TxWidth[txSize];
    const uint32_t h = kAv1TxHeight[txSize];

    // A DCT of DC alone is the same value everywhere.
    if (block.eob == 1 && txType == Av1TxType_DctDct && !block.lossless) {
        const int32_t value = av1InverseDctOfDc(block.coefficients[0], txSize, bitDepth);
        const I16x8 values = I16x8::splat(int16_t(clamp(value, int32_t(INT16_MIN), int32_t(INT16_MAX))));
        addResidual(plane, block.x, block.y, w, h, bitDepth, [&](uint32_t, uint32_t) { return values; });
        return;
    }

    int16_t residual[64 * 64];
    av1InverseTransform(block.coefficients, block.rows, txSize, txType, block.lossless, bitDepth, residual);

    // The residual's columns run right to left if its horizontal transform is a flipped ADST, and its rows bottom to
    // top if its vertical transform is.
    const bool flipRows = txType == Av1TxType_FlipadstDct || txType == Av1TxType_FlipadstAdst ||
        txType == Av1TxType_VFlipadst || txType == Av1TxType_FlipadstFlipadst;
    const bool flipColumns = txType == Av1TxType_DctFlipadst || txType == Av1TxType_AdstFlipadst ||
        txType == Av1TxType_HFlipadst || txType == Av1TxType_FlipadstFlipadst;
    const auto source = [&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        return residual + size_t(flipRows ? h - 1 - i : i) * w;
    };
    if (flipColumns) {
        for (uint32_t i = 0; i < h; ++i) {
            const int16_t* from = source(i);
            Pixel* row = sampleAt(plane, block.x, block.y + i);
            for (uint32_t j = 0; j < w; ++j)
                row[j] = Pixel(clip1(row[j] + from[w - 1 - j], bitDepth));
        }
        return;
    }
    addResidual(plane, block.x, block.y, w, h, bitDepth, [&](uint32_t i, uint32_t j) PR_FORCE_INLINE_LAMBDA {
        return w == 4 ? I16x8::loadHalves(source(i), source(i + 1)) : I16x8::load(source(i) + j);
    });
}

// Runs `run` with the type of the frame's samples.
template <typename Run>
void withPixel(const Av1Reconstructor& reconstructor, Run run) {
    if (reconstructor.frame->format.sampleBytes == 1)
        run(uint8_t{});
    else
        run(uint16_t{});
}

} // namespace

void av1PredictIntra(Av1Reconstructor& reconstructor, const Av1IntraPrediction& prediction) {
    withPixel(reconstructor, [&](auto pixel) { predictIntra<decltype(pixel)>(reconstructor, prediction); });
}

void av1PredictPalette(Av1Reconstructor& reconstructor, const Av1PalettePrediction& prediction) {
    withPixel(reconstructor, [&](auto pixel) { predictPalette<decltype(pixel)>(reconstructor, prediction); });
}

void av1PredictChromaFromLuma(Av1Reconstructor& reconstructor, const Av1CflPrediction& prediction) {
    withPixel(reconstructor, [&](auto pixel) { predictChromaFromLuma<decltype(pixel)>(reconstructor, prediction); });
}

void av1PredictBlockCopy(Av1Reconstructor& reconstructor, const Av1BlockCopy& copy) {
    withPixel(reconstructor, [&](auto pixel) { predictBlockCopy<decltype(pixel)>(reconstructor, copy); });
}

Av1Dequantization av1Dequantization(Av1TxSize txSize, Av1TxType txType, uint32_t plane, uint16_t dcQuantizer,
        uint16_t acQuantizer, uint8_t qmLevel, uint32_t bitDepth) {
    // dqDenom, a power of two.
    uint32_t shift = 0;
    switch (txSize) {
        case Av1TxSize_32x32:
        case Av1TxSize_16x32:
        case Av1TxSize_32x16:
        case Av1TxSize_16x64:
        case Av1TxSize_64x16:
            shift = 1;
            break;
        case Av1TxSize_64x64:
        case Av1TxSize_32x64:
        case Av1TxSize_64x32:
            shift = 2;
            break;
        default:
            break;
    }
    const uint8_t* matrix = nullptr;
    if (qmLevel < 15 && txType < Av1TxType_Idtx)
        matrix = kAv1QuantizerMatrix[qmLevel][plane > 0 ? 1 : 0] + kAv1QmOffset[txSize];
    return Av1Dequantization{
        .matrix = matrix,
        .dcQuantizer = dcQuantizer,
        .acQuantizer = acQuantizer,
        .shift = shift,
        .limit = int32_t(1) << (7 + bitDepth),
    };
}

void av1Reconstruct(Av1Reconstructor& reconstructor, const Av1TransformBlock& block) {
    withPixel(reconstructor, [&](auto pixel) { reconstruct<decltype(pixel)>(reconstructor, block); });
}

} // namespace pr_impl

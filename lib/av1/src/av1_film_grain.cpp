// AV1's film grain synthesis.

#include "av1/src/av1_film_grain.h"

#include "pr/align.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/simd.h"

namespace pr_impl {

namespace {

// The luma rows of a stripe of noise, and the luma columns of a block of it (AV1 7.18.3.5).
constexpr int32_t kStripeHeight = 32;
constexpr int32_t kBlockWidth = 32;

// Returns Round2( value, n ), for any n including zero.
inline int32_t round2(int32_t value, int32_t n) {
    return (value + ((1 << n) >> 1)) >> n;
}

// Returns `bits` pseudo-random bits, and advances `state`, which is RandomRegister (AV1 7.18.3.2).
inline int32_t randomNumber(uint32_t& state, int32_t bits) {
    const uint32_t bit = ((state >> 0) ^ (state >> 1) ^ (state >> 3) ^ (state >> 12)) & 1;
    state = (state >> 1) | (bit << 15);
    return int32_t((state >> (16 - bits)) & ((1u << bits) - 1));
}

// The values that the steps of the synthesis share.
struct Grain {
    const PrAv1FilmGrain* params;
    int32_t bitDepth;
    int32_t grainMin;                   // GrainMin
    int32_t grainMax;                   // GrainMax
};

// Fills the `width` by `height` samples of the template `grain` with white noise drawn from `state`, or with zeros if
// `hasGrain` is false.
void whiteNoise(int16_t (*grain)[kAv1GrainWidth], int32_t width, int32_t height, uint32_t state, bool hasGrain,
        const Grain& g) {
    const int32_t shift = 12 - g.bitDepth + g.params->grainScaleShift;
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t x = 0; x < width; ++x) {
            const int32_t value = hasGrain ? kAv1GaussianSequence[randomNumber(state, 11)] : 0;
            grain[y][x] = int16_t(round2(value, shift));
        }
    }
}

// Runs the autoregressive filter of `coeffs` with lag `lag` over the `width` by `height` template `grain`, from row and
// column 3 to 3 columns before the end (AV1 7.18.3.3): each sample adds Round2( sum, `shift` ) of the weighted sum of
// the samples within the lag in the rows above it and to its left in its row, plus `extra( y, x )`, and clamps to the
// grain's range. A sample depends on those before it in its row, but the rows above are done: their terms and the extra
// term weigh eight samples at a time in 32-bit sums, two taps to a multiply, and the samples to the left then add one
// at a time. The vectors read up to 10 columns past the row's last sample, into lanes that are not kept: within the
// template's row, whose columns past `width` hold zeros, or within the row below, which is above the row filtered.
template <typename Extra>
void autoregress(int16_t (*grain)[kAv1GrainWidth], int32_t width, int32_t height, const int8_t* coeffs, int32_t lag,
        int32_t shift, const Grain& g, Extra extra) {
    constexpr int32_t kFirst = 3;
    const int32_t last = width - 3;
    const int32_t vectorEnd = kFirst + alignUp(last - kFirst, 8);
    // The taps of the rows above, in the coefficients' order, as offsets within the template.
    int32_t offsets[24];
    int16_t weights[24 + 1];
    int32_t taps = 0;
    for (int32_t deltaRow = -lag; deltaRow < 0; ++deltaRow) {
        for (int32_t deltaCol = -lag; deltaCol <= lag; ++deltaCol) {
            offsets[taps] = deltaRow * kAv1GrainWidth + deltaCol;
            weights[taps] = coeffs[taps];
            ++taps;
        }
    }
    // An odd tap pairs with a weight of zero.
    weights[taps] = 0;
    const int8_t* left = coeffs + taps;
    int32_t sums[kAv1GrainWidth];
    for (int32_t y = 3; y < height; ++y) {
        const int16_t* row = grain[y];
        for (int32_t x = kFirst; x < vectorEnd; x += 8) {
            I32x4 low = I32x4::splat(0);
            I32x4 high = I32x4::splat(0);
            for (int32_t t = 0; t < taps; t += 2) {
                const I16x8 a = I16x8::load(row + x + offsets[t]);
                const I16x8 b = t + 1 < taps ? I16x8::load(row + x + offsets[t + 1]) : I16x8::splat(0);
                low = low + multiplyAddLow(a, weights[t], b, weights[t + 1]);
                high = high + multiplyAddHigh(a, weights[t], b, weights[t + 1]);
            }
            low.store(sums + x - kFirst);
            high.store(sums + x - kFirst + 4);
        }
        int16_t* out = grain[y];
        for (int32_t x = kFirst; x < last; ++x) {
            int32_t sum = sums[x - kFirst] + extra(y, x);
            for (int32_t deltaCol = -lag; deltaCol < 0; ++deltaCol)
                sum += left[deltaCol + lag] * out[x + deltaCol];
            out[x] = int16_t(clamp(out[x] + round2(sum, shift), g.grainMin, g.grainMax));
        }
    }
}

// The generate grain process (AV1 7.18.3.3): fills the templates of each plane.
void generateGrain(Av1FilmGrainScratch& scratch, const Grain& g, const PrAv1ColorConfig& color) {
    const PrAv1FilmGrain& params = *g.params;
    const int32_t lag = params.arCoeffLag;
    const int32_t shift = params.arCoeffShiftMinus6 + 6;
    int16_t (*luma)[kAv1GrainWidth] = scratch.grain[0];
    whiteNoise(luma, kAv1GrainWidth, kAv1GrainHeight, params.grainSeed, params.yPointCount > 0, g);
    const auto none = [](int32_t, int32_t) PR_FORCE_INLINE_LAMBDA { return 0; };
    autoregress(luma, kAv1GrainWidth, kAv1GrainHeight, params.arCoeffsY, lag, shift, g, none);
    if (color.monochrome)
        return;
    const int32_t subX = color.subsamplingX;
    const int32_t subY = color.subsamplingY;
    const int32_t chromaWidth = subX != 0 ? 44 : kAv1GrainWidth;
    const int32_t chromaHeight = subY != 0 ? 38 : kAv1GrainHeight;
    // The last coefficient of each chroma plane correlates its grain with the luma grain at its position.
    const int32_t lumaTap = lag * (2 * lag + 1) + lag;
    for (uint32_t plane = 1; plane < 3; ++plane) {
        int16_t (*chroma)[kAv1GrainWidth] = scratch.grain[plane];
        const int8_t* coeffs = plane == 1 ? params.arCoeffsCb : params.arCoeffsCr;
        whiteNoise(chroma, chromaWidth, chromaHeight, params.grainSeed ^ (plane == 1 ? 0xB524u : 0x49D8u),
            (plane == 1 ? params.cbPointCount > 0 : params.crPointCount > 0) || params.chromaScalingFromLuma, g);
        for (int32_t y = 0; y < chromaHeight; ++y)
            prMemZero(chroma[y] + chromaWidth, size_t(kAv1GrainWidth - chromaWidth) * sizeof(int16_t));
        const int32_t lumaWeight = params.yPointCount > 0 ? coeffs[lumaTap] : 0;
        const auto lumaTerm = [&](int32_t y, int32_t x) PR_FORCE_INLINE_LAMBDA {
            const int32_t lumaX = ((x - 3) << subX) + 3;
            const int32_t lumaY = ((y - 3) << subY) + 3;
            int32_t average = 0;
            for (int32_t i = 0; i <= subY; ++i) {
                for (int32_t j = 0; j <= subX; ++j)
                    average += luma[lumaY + i][lumaX + j];
            }
            return round2(average, subX + subY) * lumaWeight;
        };
        autoregress(chroma, chromaWidth, chromaHeight, coeffs, lag, shift, g, lumaTerm);
    }
}

// Fills `lut` with the scaling function of `count` points, each a value and its scaling (AV1 7.18.3.4).
void initializeScaling(uint8_t* lut, const uint8_t* values, const uint8_t* scalings, int32_t count) {
    if (count == 0) {
        prMemZero(lut, 256);
        return;
    }
    for (int32_t x = 0; x < values[0]; ++x)
        lut[x] = scalings[0];
    for (int32_t i = 0; i < count - 1; ++i) {
        const int32_t deltaY = scalings[i + 1] - scalings[i];
        const int32_t deltaX = values[i + 1] - values[i];
        const int32_t delta = deltaY * ((65536 + (deltaX >> 1)) / deltaX);
        for (int32_t x = 0; x < deltaX; ++x)
            lut[values[i] + x] = uint8_t(scalings[i] + ((x * delta + 32768) >> 16));
    }
    for (int32_t x = values[count - 1]; x < 256; ++x)
        lut[x] = scalings[count - 1];
}

// Returns scale_lut( plane, index ) (AV1 7.18.3.5): the scaling function of `lut` at sample value `index`.
inline int32_t scale(const uint8_t* lut, int32_t index, int32_t bitDepth) {
    const int32_t shift = bitDepth - 8;
    const int32_t x = index >> shift;
    if (shift == 0 || x == 255)
        return lut[x];
    const int32_t rem = index - (x << shift);
    const int32_t start = lut[x];
    const int32_t end = lut[x + 1];
    return start + round2((end - start) * rem, shift);
}

// Fills each plane's factors from its scaling function: for each sample value, its scaling shifted left by
// `factorShift`. It is not inlined: MSVC 14.51's optimizer, inlining its loops into filmGrain, read their bound from a
// stack slot that filmGrain stores only later.
PR_NOINLINE void initializeFactors(Av1FilmGrainScratch& scratch, int32_t bitDepth, int32_t factorShift) {
    for (uint32_t plane = 0; plane < 3; ++plane) {
        for (int32_t value = 0; value < (1 << bitDepth); ++value)
            scratch.factors[plane][value] = int16_t(scale(scratch.scaling[plane], value, bitDepth) << factorShift);
    }
}

// Returns the blend of noise `old` and `value` where blocks or stripes overlap: across two samples, at `position` 0 or
// 1, or across one sample if `single`.
inline int32_t blend(int32_t old, int32_t value, int32_t position, bool single, const Grain& g) {
    int32_t sum = 0;
    if (single)
        sum = old * 23 + value * 22;
    else if (position == 0)
        sum = old * 27 + value * 17;
    else
        sum = old * 17 + value * 27;
    return clamp(round2(sum, 5), g.grainMin, g.grainMax);
}

// A plane's grain template, and the extents of its blocks and stripes of noise, in samples of the plane.
struct NoisePlane {
    const int16_t (*grain)[kAv1GrainWidth];
    int32_t subX;
    int32_t subY;
    int32_t blockWidth;
    int32_t stripeHeight;
};

// Returns the first sample of the template that a block of noise copies from, at the random `offset` of the block
// (planeOffsetX and planeOffsetY, AV1 7.18.3.5).
const int16_t* blockOrigin(const NoisePlane& plane, uint8_t offset, int32_t i) {
    const int32_t offsetX = offset >> 4;
    const int32_t offsetY = offset & 15;
    const int32_t x = plane.subX != 0 ? 6 + offsetX : 9 + offsetX * 2;
    const int32_t y = plane.subY != 0 ? 6 + offsetY : 9 + offsetY * 2;
    return plane.grain[y + i] + x;
}

// Writes row `i` of block `block` of a stripe of noise (noiseStripe, AV1 7.18.3.5) to `out`, by column of the block,
// where `offsets` holds the stripe's offsets by block.
void stripeNoise(int16_t* out, const NoisePlane& plane, const uint8_t* offsets, int32_t block, int32_t i, const Grain& g) {
    const int16_t* row = blockOrigin(plane, offsets[block], i);
    for (int32_t j = 0; j < plane.blockWidth; ++j)
        out[j] = row[j];
    if (!g.params->overlap || block == 0)
        return;
    // The block blends its first columns with the columns of the block to its left that extend past that block.
    const int16_t* left = blockOrigin(plane, offsets[block - 1], i) + plane.blockWidth;
    const int32_t overlap = plane.subX != 0 ? 1 : 2;
    for (int32_t j = 0; j < overlap; ++j)
        out[j] = int16_t(blend(left[j], out[j], j, plane.subX != 0, g));
}

// Writes row `i` of block `block` of the noise of stripe `stripe` (noiseImage, AV1 7.18.3.5) to `out`, where `offsets`
// holds the stripe's offsets then the stripe above's.
void noiseRow(int16_t* out, const NoisePlane& plane, const uint8_t (*offsets)[kAv1GrainBlocksMax], int32_t stripe,
        int32_t block, int32_t i, const Grain& g) {
    stripeNoise(out, plane, offsets[0], block, i, g);
    const int32_t overlap = plane.subY != 0 ? 1 : 2;
    if (!g.params->overlap || stripe == 0 || i >= overlap)
        return;
    // The stripe blends its first rows with the rows of the stripe above that extend past that stripe.
    int16_t above[kBlockWidth];
    stripeNoise(above, plane, offsets[1], block, i + plane.stripeHeight, g);
    for (int32_t j = 0; j < plane.blockWidth; ++j)
        out[j] = int16_t(blend(above[j], out[j], i, plane.subY != 0, g));
}

// Synthesizes film grain on `frame`, whose samples are of type `Pixel`, in place, as av1FilmGrain does.
template <typename Pixel>
void filmGrain(Av1FrameBuffer& frame, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color,
        Av1FilmGrainScratch& scratch) {
    const PrAv1FilmGrain& params = header.filmGrain;
    const int32_t bitDepth = color.bitDepth;
    const int32_t grainCenter = 128 << (bitDepth - 8);
    const Grain g = {
        .params = &params,
        .bitDepth = bitDepth,
        .grainMin = -grainCenter,
        .grainMax = (256 << (bitDepth - 8)) - 1 - grainCenter,
    };
    generateGrain(scratch, g, color);
    initializeScaling(scratch.scaling[0], params.yPointValues, params.yPointScalings, params.yPointCount);
    if (params.chromaScalingFromLuma) {
        prMemCopy(scratch.scaling[1], scratch.scaling[0], 256);
        prMemCopy(scratch.scaling[2], scratch.scaling[0], 256);
    } else {
        initializeScaling(scratch.scaling[1], params.cbPointValues, params.cbPointScalings, params.cbPointCount);
        initializeScaling(scratch.scaling[2], params.crPointValues, params.crPointScalings, params.crPointCount);
    }

    int32_t minValue = 0;
    int32_t maxLuma = (256 << (bitDepth - 8)) - 1;
    int32_t maxChroma = maxLuma;
    if (params.clipToRestrictedRange) {
        minValue = 16 << (bitDepth - 8);
        maxLuma = 235 << (bitDepth - 8);
        maxChroma = color.matrix == Av1MatrixCoefficients_Identity ? maxLuma : 240 << (bitDepth - 8);
    }
    const int32_t scalingShift = params.grainScalingMinus8 + 8;
    // A scaling of 8 bits shifted by 15 - ScalingShift, at most 7, fits 16 bits, and a rounding multiply of the noise
    // and it, taking the product's high half, is Round2( scaling * noise, ScalingShift ).
    const int32_t factorShift = 15 - scalingShift;
    initializeFactors(scratch, bitDepth, factorShift);
    const int32_t pixelMax = (1 << bitDepth) - 1;
    const int32_t width = int32_t(header.upscaledWidth);
    const int32_t height = int32_t(header.frameHeight);
    const int32_t subX = color.subsamplingX;
    const int32_t subY = color.subsamplingY;

    // Which planes take noise. The others keep their samples.
    const bool applies[3] = {
        params.yPointCount > 0,
        color.planeCount > 1 && (params.cbPointCount > 0 || params.chromaScalingFromLuma),
        color.planeCount > 1 && (params.crPointCount > 0 || params.chromaScalingFromLuma),
    };

    // Chroma's multipliers and offsets, by plane.
    const int32_t mults[3] = {0, params.cbMult - 128, params.crMult - 128};
    const int32_t lumaMults[3] = {0, params.cbLumaMult - 128, params.crLumaMult - 128};
    const int32_t offsets[3] = {0, (params.cbOffset - 256) << (bitDepth - 8), (params.crOffset - 256) << (bitDepth - 8)};

    const Av1PlaneView<Pixel> lumaIn = av1PlaneView<Pixel>(frame.planes[0]);
    const int32_t blocks = ((width + 1) / 2 + 15) / 16;
    const int32_t stripes = ((height + 1) / 2 + 15) / 16;
    // The noise of a block's row, which lies within the grain's range.
    int16_t noise[kBlockWidth];
    const I16x8 zero = I16x8::splat(0);
    const I16x8 pixelHigh = I16x8::splat(int16_t(pixelMax));
    for (int32_t stripe = 0; stripe < stripes; ++stripe) {
        // Each stripe draws its blocks' offsets from a seed of its own.
        prMemCopy(scratch.offsets[1], scratch.offsets[0], size_t(blocks));
        uint32_t state = params.grainSeed;
        state ^= uint32_t(((stripe * 37 + 178) & 255) << 8);
        state ^= uint32_t((stripe * 173 + 105) & 255);
        for (int32_t block = 0; block < blocks; ++block)
            scratch.offsets[0][block] = uint8_t(randomNumber(state, 8));

        // Chroma reads luma's rows of the same stripe before luma takes its noise, so that it reads them without noise.
        for (uint32_t plane = frame.format.planeCount; plane-- > 0;) {
            if (!applies[plane])
                continue;
            const int32_t planeSubX = plane == 0 ? 0 : subX;
            const int32_t planeSubY = plane == 0 ? 0 : subY;
            const NoisePlane noisePlane = {
                .grain = scratch.grain[plane],
                .subX = planeSubX,
                .subY = planeSubY,
                .blockWidth = kBlockWidth >> planeSubX,
                .stripeHeight = kStripeHeight >> planeSubY,
            };
            const int32_t planeWidth = (width + planeSubX) >> planeSubX;
            const int32_t planeHeight = (height + planeSubY) >> planeSubY;
            const Av1PlaneView<Pixel> samples = av1PlaneView<Pixel>(frame.planes[plane]);
            const int16_t* planeFactors = scratch.factors[plane];
            const int32_t rowEnd = min(planeHeight, (stripe + 1) * noisePlane.stripeHeight);
            for (int32_t y = stripe * noisePlane.stripeHeight; y < rowEnd; ++y) {
                const int32_t i = y - stripe * noisePlane.stripeHeight;
                Pixel* row = samples.row(uint32_t(y));
                const Pixel* luma = lumaIn.row(uint32_t(y << planeSubY));
                for (int32_t block = 0; block < blocks; ++block) {
                    const int32_t x0 = block * noisePlane.blockWidth;
                    if (x0 >= planeWidth)
                        break;
                    noiseRow(noise, noisePlane, scratch.offsets, stripe, block, i, g);
                    const int32_t count = min(noisePlane.blockWidth, planeWidth - x0);
                    Pixel* out = row + x0;
                    const int32_t maxValue = plane == 0 ? maxLuma : maxChroma;
                    const I16x8 low = I16x8::splat(int16_t(minValue));
                    const I16x8 high = I16x8::splat(int16_t(maxValue));
                    // Each sample's factor is at its own value for luma, and for chroma at luma's, averaged over the
                    // samples that it covers, or blended with its own. Eight samples at a time whose luma lies within
                    // the frame gather their factors, take their scaled noise and clamp to the plane's range: luma's
                    // pairs sum in 32 bits and round by 1, and chroma's blend's floor by 6 plus the offset is a
                    // rounding narrow of it plus 64 times the offset less 32. The rest run one at a time.
                    int32_t j = 0;
                    for (; j + 8 <= count && (plane == 0 || ((x0 + j + 7) << planeSubX) + planeSubX < width); j += 8) {
                        const I16x8 orig = asSigned(loadPixels(out + j));
                        I16x8 index = orig;
                        if (plane > 0) {
                            const Pixel* at = luma + ((x0 + j) << planeSubX);
                            index = asSigned(loadPixels(at));
                            if (planeSubX != 0) {
                                index = I16x8::fromRounded<1>(pairSums(index), pairSums(asSigned(loadPixels(at + 8))));
                            }
                            if (!params.chromaScalingFromLuma) {
                                const int16_t lumaMult = int16_t(lumaMults[plane]);
                                const int16_t mult = int16_t(mults[plane]);
                                const I32x4 bias = I32x4::splat(offsets[plane] * 64 - 32);
                                index = clamp(I16x8::fromRounded<6>(multiplyAddLow(index, lumaMult, orig, mult) + bias,
                                    multiplyAddHigh(index, lumaMult, orig, mult) + bias), zero, pixelHigh);
                            }
                        }
                        const I16x8 factor = gather(planeFactors, asUnsigned(index));
                        const I16x8 value = multiplyRoundHigh(I16x8::load(noise + j), factor);
                        storePixels(out + j, clamp(orig + value, low, high));
                    }
                    for (; j < count; ++j) {
                        int32_t index = out[j];
                        if (plane > 0) {
                            const int32_t lumaX = (x0 + j) << planeSubX;
                            index = luma[lumaX];
                            if (planeSubX != 0)
                                index = round2(index + luma[min(lumaX + 1, width - 1)], 1);
                            if (!params.chromaScalingFromLuma) {
                                const int32_t combined = index * lumaMults[plane] + out[j] * mults[plane];
                                index = clamp((combined >> 6) + offsets[plane], 0, pixelMax);
                            }
                        }
                        const int32_t factor = planeFactors[index] >> factorShift;
                        const int32_t value = round2(factor * noise[j], scalingShift);
                        out[j] = Pixel(clamp(int32_t(out[j]) + value, minValue, maxValue));
                    }
                }
            }
        }
    }
}

} // namespace

bool av1FilmGrainIsOn(const PrAv1FrameHeader& header, const PrAv1ColorConfig& color) {
    const PrAv1FilmGrain& params = header.filmGrain;
    if (!params.applyGrain)
        return false;
    return params.yPointCount > 0 || (color.planeCount > 1 &&
        (params.cbPointCount > 0 || params.crPointCount > 0 || params.chromaScalingFromLuma));
}

void av1FilmGrain(Av1FrameBuffer& frame, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color,
        Av1FilmGrainScratch& scratch) {
    if (frame.format.sampleBytes == 1)
        filmGrain<uint8_t>(frame, header, color, scratch);
    else
        filmGrain<uint16_t>(frame, header, color, scratch);
}

} // namespace pr_impl

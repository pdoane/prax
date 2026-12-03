// AV1's loop restoration.

#include "av1/src/av1_restoration.h"

#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/simd.h"

#include "av1/src/av1_superres.h"

namespace pr_impl {

namespace {

// The height of a stripe in luma rows, and how far its stripes are offset upward (AV1 7.17.1).
constexpr int32_t kStripeHeight = 64;
constexpr int32_t kStripeOffset = 8;

// The rows that the stage keeps at each boundary between stripes: two above it and two below it.
constexpr int32_t kBoundaryRows = 4;

// Returns Round2( value, n ), for any n including zero.
inline int32_t round2(int32_t value, int32_t n) {
    return (value + ((1 << n) >> 1)) >> n;
}

// The box filter's A for each z below 256 (a2, AV1 7.17.3). A z of 255 or more gives the A of 255.
struct BoxScales {
    int32_t values[256];
};

constexpr BoxScales boxScales() {
    BoxScales scales = {};
    scales.values[0] = 1;
    for (int32_t z = 1; z < 255; ++z)
        scales.values[z] = ((z << kAv1SgrprojSgrBits) + z / 2) / (z + 1);
    scales.values[255] = 1 << kAv1SgrprojSgrBits;
    return scales;
}

constexpr BoxScales kBoxScales = boxScales();

// A stripe of one plane, and the frames that its filters read (AV1 7.17.1), whose samples are of type `Pixel`. The
// stage filters the frame in place, block by block from the left, so the columns to the left of a block that its window
// reads are those that the stage saved before it filtered the block before.
template <typename Pixel>
struct Stripe {
    Av1PlaneView<Pixel> frame;          // UpscaledCdefFrame, filtered up to the current block
    Av1PlaneView<Pixel> boundaries;     // the rows that av1RestorationSaveBoundaries wrote
    const Pixel* PR_NULLABLE left;      // kAv1RestorationBorder samples of each of the stripe's rows left of the block
    int32_t index;                      // stripeNum
    int32_t startY;                     // StripeStartY
    int32_t endY;                       // StripeEndY
    int32_t planeEndX;                  // PlaneEndX
    int32_t planeEndY;                  // PlaneEndY
};

// Returns the row of source samples that the get source sample process (AV1 7.17.6) gives for row `y` of the stripe's
// plane, and sets `*row` to its row of the stripe if it is the frame's, and to -1 if it is a boundary's.
template <typename Pixel>
const Pixel* sourceRow(const Stripe<Pixel>& stripe, int32_t y, int32_t* row) {
    y = clamp(y, 0, stripe.planeEndY);
    *row = -1;
    const Av1PlaneView<Pixel>& boundaries = stripe.boundaries;
    // A row above the stripe is in the boundary at its start, and one below it in the boundary at the next stripe's
    // start, after that boundary's two rows above.
    if (y < stripe.startY) {
        y = max(stripe.startY - 2, y);
        return boundaries.row(uint32_t((stripe.index - 1) * kBoundaryRows + y - (stripe.startY - 2)));
    }
    if (y > stripe.endY) {
        y = min(stripe.endY + 2, y);
        return boundaries.row(uint32_t(stripe.index * kBoundaryRows + 2 + y - (stripe.endY + 1)));
    }
    *row = y - max(stripe.startY, 0);
    return stripe.frame.row(uint32_t(y));
}

// Fills the scratch's window with the source samples of the `width` by `height` block at `x` and `y` and its border.
template <typename Pixel>
void loadWindow(Av1RestorationScratch& scratch, const Stripe<Pixel>& stripe, int32_t x, int32_t y, int32_t width,
        int32_t height) {
    // The window's columns that lie within the plane, from `left` to before `right`; those outside it repeat its edge.
    const int32_t columns = width + 2 * kAv1RestorationBorder;
    const int32_t first = x - kAv1RestorationBorder;
    const int32_t left = clamp(-first, 0, columns);
    const int32_t right = clamp(stripe.planeEndX + 1 - first, left, columns);
    for (int32_t r = 0; r < height + 2 * kAv1RestorationBorder; ++r) {
        int32_t stripeRow = 0;
        const Pixel* row = sourceRow(stripe, y + r - kAv1RestorationBorder, &stripeRow);
        uint16_t* window = scratch.window[r];
        for (int32_t c = 0; c < left; ++c)
            window[c] = row[0];
        const Pixel* inside = row + first;
        for (int32_t c = left; c < right; ++c)
            window[c] = inside[c];
        for (int32_t c = right; c < columns; ++c)
            window[c] = row[stripe.planeEndX];
        // The stripe's columns left of the block, which the block before has filtered.
        if (stripeRow >= 0 && x > 0) {
            const Pixel* saved = stripe.left + stripeRow * kAv1RestorationBorder;
            for (int32_t c = 0; c < kAv1RestorationBorder; ++c)
                window[c] = saved[c];
        }
    }
}

// Returns the 7 taps of a Wiener filter from its 3 coded coefficients (AV1 7.17.5).
void wienerTaps(const int8_t* coefficients, int32_t* taps) {
    taps[3] = 128;
    for (int32_t i = 0; i < 3; ++i) {
        taps[i] = coefficients[i];
        taps[6 - i] = coefficients[i];
        taps[3] -= 2 * coefficients[i];
    }
}

// Writes the Wiener filter of the scratch's window to the `width` by `height` samples of `out`, in rows of `stride`
// samples (AV1 7.17.4), rounding off Round0 bits in the horizontal pass and Round1 in the vertical one. Eight samples
// of a row run at a time, each pair of taps multiplying 16-bit lanes and adding in 32 bits, which hold a tap's sum
// exactly, and the row's last samples one at a time. The taps are symmetric, so the horizontal pass first adds the
// samples that share a tap, which fit 16 bits; the vertical pass's intermediate values may not, so it pairs its taps.
// The rounded sums saturate to 16 bits before they clamp to a range within them, which keeps the clamp's result.
template <int32_t Round0, int32_t Round1, typename Pixel>
void wienerFilterRounded(Av1RestorationScratch& scratch, const Av1RestorationUnit& unit, int32_t width, int32_t height,
        uint32_t bitDepth, Pixel* out, size_t stride) {
    int32_t vertical[7];
    int32_t horizontal[7];
    wienerTaps(unit.wiener[0], vertical);
    wienerTaps(unit.wiener[1], horizontal);
    const int32_t offset = 1 << (int32_t(bitDepth) + kAv1FilterBits - Round0 - 1);
    const int32_t limit = (1 << (int32_t(bitDepth) + 1 + kAv1FilterBits - Round0)) - 1;
    const int32_t pixelMax = (1 << bitDepth) - 1;
    int16_t h[7];
    int16_t v[7];
    for (int32_t t = 0; t < 7; ++t) {
        h[t] = int16_t(horizontal[t]);
        v[t] = int16_t(vertical[t]);
    }
    const I16x8 intermediateLow = I16x8::splat(int16_t(-offset));
    const I16x8 intermediateHigh = I16x8::splat(int16_t(limit - offset));
    const I16x8 zero = I16x8::splat(0);
    const I16x8 pixelHigh = I16x8::splat(int16_t(pixelMax));
    const int32_t vectorWidth = width & ~7;
    for (int32_t r = 0; r < height + 2 * kAv1RestorationBorder; ++r) {
        const uint16_t* window = scratch.window[r];
        int16_t* intermediate = scratch.intermediate[r];
        for (int32_t c = 0; c < vectorWidth; c += 8) {
            const auto at = [&](int32_t t) PR_FORCE_INLINE_LAMBDA { return asSigned(U16x8::load(window + c + t)); };
            const I16x8 outer = at(0) + at(6);
            const I16x8 middle = at(1) + at(5);
            const I16x8 inner = at(2) + at(4);
            const I16x8 center = at(3);
            const I32x4 low = multiplyAddLow(outer, h[0], middle, h[1]) + multiplyAddLow(inner, h[2], center, h[3]);
            const I32x4 high = multiplyAddHigh(outer, h[0], middle, h[1]) + multiplyAddHigh(inner, h[2], center, h[3]);
            clamp(I16x8::fromRounded<Round0>(low, high), intermediateLow, intermediateHigh).store(intermediate + c);
        }
        for (int32_t c = vectorWidth; c < width; ++c) {
            int32_t sum = 0;
            for (int32_t t = 0; t < 7; ++t)
                sum += horizontal[t] * window[c + t];
            intermediate[c] = int16_t(clamp(round2(sum, Round0), -offset, limit - offset));
        }
    }
    for (int32_t r = 0; r < height; ++r) {
        Pixel* row = out + size_t(r) * stride;
        // The vertical filter of eight samples from column c, clamped to the samples' range, which samples of 8 bits
        // are as they store with unsigned saturation.
        const auto filtered = [&](int32_t c) PR_FORCE_INLINE_LAMBDA {
            const auto at = [&](int32_t t) PR_FORCE_INLINE_LAMBDA { return I16x8::load(scratch.intermediate[r + t] + c); };
            I32x4 low;
            I32x4 high;
            if constexpr (sizeof(Pixel) == 1) {
                // At 8 bits an intermediate value lies within [-2^11, 3 * 2^11), so the two that share a tap sum within
                // 16 bits.
                const I16x8 outer = at(0) + at(6);
                const I16x8 middle = at(1) + at(5);
                const I16x8 inner = at(2) + at(4);
                const I16x8 center = at(3);
                low = multiplyAddLow(outer, v[0], middle, v[1]) + multiplyAddLow(inner, v[2], center, v[3]);
                high = multiplyAddHigh(outer, v[0], middle, v[1]) + multiplyAddHigh(inner, v[2], center, v[3]);
            } else {
                const I16x8 i0 = at(0);
                const I16x8 i1 = at(1);
                const I16x8 i2 = at(2);
                const I16x8 i3 = at(3);
                const I16x8 i4 = at(4);
                const I16x8 i5 = at(5);
                const I16x8 i6 = at(6);
                low = multiplyAddLow(i0, v[0], i1, v[1]) + multiplyAddLow(i2, v[2], i3, v[3]) +
                    multiplyAddLow(i4, v[4], i5, v[5]) + multiplyAddLow(i6, v[6], zero, 0);
                high = multiplyAddHigh(i0, v[0], i1, v[1]) + multiplyAddHigh(i2, v[2], i3, v[3]) +
                    multiplyAddHigh(i4, v[4], i5, v[5]) + multiplyAddHigh(i6, v[6], zero, 0);
            }
            const I16x8 values = I16x8::fromRounded<Round1>(low, high);
            if constexpr (sizeof(Pixel) == 1)
                return values;
            else
                return clamp(values, zero, pixelHigh);
        };
        int32_t column = 0;
        for (; column + 16 <= vectorWidth; column += 16)
            storePixels16(row + column, filtered(column), filtered(column + 8));
        if (column < vectorWidth)
            storePixels(row + column, filtered(column));
        for (int32_t c = vectorWidth; c < width; ++c) {
            int32_t sum = 0;
            for (int32_t t = 0; t < 7; ++t)
                sum += vertical[t] * scratch.intermediate[r + t][c];
            row[c] = Pixel(clamp(round2(sum, Round1), 0, pixelMax));
        }
    }
}

// Writes the Wiener filter of the scratch's window with the rounding variables of a prediction that is not compound
// (AV1 7.11.3.2) at `bitDepth`.
template <typename Pixel>
void wienerFilter(Av1RestorationScratch& scratch, const Av1RestorationUnit& unit, int32_t width, int32_t height,
        uint32_t bitDepth, Pixel* out, size_t stride) {
    if (bitDepth == 12)
        wienerFilterRounded<5, 9>(scratch, unit, width, height, bitDepth, out, stride);
    else
        wienerFilterRounded<3, 11>(scratch, unit, width, height, bitDepth, out, stride);
}

// Computes the A and B of the box filter of radius `radius` and scale `eps` over the scratch's window, for the `width`
// by `height` block and one sample around it (AV1 7.17.3). `pass` 0 computes only the odd rows, which are all that its
// filter reads.
void boxSums(Av1RestorationScratch& scratch, int32_t pass, int32_t radius, int32_t eps, int32_t width, int32_t height,
        uint32_t bitDepth) {
    const int32_t n = (2 * radius + 1) * (2 * radius + 1);
    const int32_t n2e = n * n * eps;
    const uint32_t s = uint32_t(((1 << kAv1SgrprojMtableBits) + n2e / 2) / n2e);
    const uint32_t oneOverN = uint32_t(((1 << kAv1SgrprojRecipBits) + n / 2) / n);
    const int32_t shift = int32_t(bitDepth) - 8;
    const int32_t columns = width + 2 * kAv1RestorationBorder;
    // The sums of each column of the window over the box's rows, of its samples and of their squares: at most 5 rows of
    // 12-bit samples, whose sum fits 16 bits and the sum of their squares 31.
    uint16_t sums[kAv1RestorationWindowMax];
    int32_t squares[kAv1RestorationWindowMax];
    const int32_t step = pass == 0 ? 2 : 1;
    // A and B of a box's sums (AV1 7.17.3), as unsigned: at 12 bits, p * s and b2 come within 2% of 32 bits. A's scale
    // comes from a table, which each lane reads in turn.
    const auto scale = [&](uint32_t a, uint32_t b, int32_t& aOut, int32_t& bOut) PR_FORCE_INLINE_LAMBDA {
        const int32_t scaledA = int32_t((a + ((1u << (2 * shift)) >> 1)) >> (2 * shift));
        const int32_t d = int32_t((b + ((1u << shift) >> 1)) >> shift);
        const uint32_t p = uint32_t(max(0, scaledA * n - d * d));
        const uint32_t z = (p * s + (1u << (kAv1SgrprojMtableBits - 1))) >> kAv1SgrprojMtableBits;
        const int32_t a2 = kBoxScales.values[min(z, 255u)];
        const uint32_t b2 = uint32_t((1 << kAv1SgrprojSgrBits) - a2) * b * oneOverN;
        aOut = a2;
        bOut = int32_t((b2 + (1u << (kAv1SgrprojRecipBits - 1))) >> kAv1SgrprojRecipBits);
    };
    const I32x4 vn = I32x4::splat(n);
    const I32x4 vs = I32x4::splat(int32_t(s));
    const I32x4 vOneOverN = I32x4::splat(int32_t(oneOverN));
    const I32x4 zero = I32x4::splat(0);
    const I32x4 tableEnd = I32x4::splat(255);
    const I32x4 sgrOne = I32x4::splat(1 << kAv1SgrprojSgrBits);
    const I32x4 zHalf = I32x4::splat(1 << (kAv1SgrprojMtableBits - 1));
    const I32x4 bHalf = I32x4::splat(1 << (kAv1SgrprojRecipBits - 1));
    const int32_t vectorColumns = columns & ~7;
    // The box's columns, from j = -1 to width, four at a time where the window holds the box's last column.
    const int32_t vectorEnd = -1 + ((width + 2) & ~3);
    for (int32_t i = -1; i <= height; i += step) {
        const int32_t top = i + kAv1RestorationBorder - radius;
        // Eight columns at a time: the samples sum in 16-bit lanes and their squares accumulate in 32.
        for (int32_t c = 0; c < vectorColumns; c += 8) {
            I16x8 sum = I16x8::splat(0);
            I32x4 squareLow = zero;
            I32x4 squareHigh = zero;
            for (int32_t dy = 0; dy <= 2 * radius; ++dy) {
                const I16x8 sample = asSigned(U16x8::load(scratch.window[top + dy] + c));
                sum = sum + sample;
                squareLow = multiplyAccumulateLow(squareLow, sample, sample);
                squareHigh = multiplyAccumulateHigh(squareHigh, sample, sample);
            }
            asUnsigned(sum).store(sums + c);
            squareLow.store(squares + c);
            squareHigh.store(squares + c + 4);
        }
        for (int32_t c = vectorColumns; c < columns; ++c) {
            int32_t sum = 0;
            int32_t square = 0;
            for (int32_t dy = 0; dy <= 2 * radius; ++dy) {
                const int32_t sample = scratch.window[top + dy][c];
                sum += sample;
                square += sample * sample;
            }
            sums[c] = uint16_t(sum);
            squares[c] = square;
        }
        int32_t* aRow = scratch.a[pass][i + 1];
        int32_t* bRow = scratch.b[pass][i + 1];
        for (int32_t j = -1; j < vectorEnd; j += 4) {
            const int32_t first = j + kAv1RestorationBorder - radius;
            I32x4 b = I32x4::loadWidened(sums + first);
            I32x4 a = I32x4::load(squares + first);
            for (int32_t dx = 1; dx <= 2 * radius; ++dx) {
                b = b + I32x4::loadWidened(sums + first + dx);
                a = a + I32x4::load(squares + first + dx);
            }
            const I32x4 scaledA = shiftRightRound(a, uint32_t(2 * shift));
            const I32x4 d = shiftRightRound(b, uint32_t(shift));
            const I32x4 p = max(zero, scaledA * vn - d * d);
            const I32x4 z = min(asSigned(shiftRight<kAv1SgrprojMtableBits>(asUnsigned(p * vs + zHalf))), tableEnd);
            int32_t indices[4];
            z.store(indices);
            const int32_t scales[4] = {
                kBoxScales.values[indices[0]],
                kBoxScales.values[indices[1]],
                kBoxScales.values[indices[2]],
                kBoxScales.values[indices[3]],
            };
            const I32x4 a2 = I32x4::load(scales);
            const I32x4 b2 = (sgrOne - a2) * b * vOneOverN;
            a2.store(aRow + j + 1);
            asSigned(shiftRight<kAv1SgrprojRecipBits>(asUnsigned(b2 + bHalf))).store(bRow + j + 1);
        }
        for (int32_t j = vectorEnd; j <= width; ++j) {
            uint32_t b = 0;
            uint32_t a = 0;
            for (int32_t dx = -radius; dx <= radius; ++dx) {
                b += uint32_t(sums[j + kAv1RestorationBorder + dx]);
                a += uint32_t(squares[j + kAv1RestorationBorder + dx]);
            }
            scale(a, b, aRow[j + 1], bRow[j + 1]);
        }
    }
}

// Returns a box filter's A or B at a row and column, weighted about it (AV1 7.17.3), for `pass` and an `odd` row of the
// first pass: of 6 and 5, as 5 of every term and one more of the 6s, and of 4 and 3, as 3 of every term and one more of
// the 4s. `at( r, c )` gives the value at row r and column c of the 3 by 3 about it, in values of type T.
template <typename T, typename At>
PR_FORCE_INLINE T weighBox(int32_t pass, bool odd, At at, T five, T three) {
    if (pass == 0 && odd)
        return five * (at(1, 0) + at(1, 1) + at(1, 2)) + at(1, 1);
    if (pass == 0) {
        const T middle = at(0, 1) + at(2, 1);
        return five * (middle + at(0, 0) + at(0, 2) + at(2, 0) + at(2, 2)) + middle;
    }
    const T cross = at(1, 1) + at(1, 0) + at(1, 2) + at(0, 1) + at(2, 1);
    return three * (cross + at(0, 0) + at(0, 2) + at(2, 0) + at(2, 2)) + cross;
}

// Writes the self-guided filter of the scratch's window to the `width` by `height` samples of `out`, in rows of
// `stride` samples (AV1 7.17.2): the source and the two box filters (AV1 7.17.3), or the source again for a filter of
// radius zero, weighted, summed and rounded. Both filters' A and B are computed first, and then each sample sums its
// terms at once, four at a time in 32-bit lanes, and a row's last ones one at a time.
template <typename Pixel>
void selfGuidedFilter(Av1RestorationScratch& scratch, const Av1RestorationUnit& unit, int32_t width, int32_t height,
        uint32_t bitDepth, Pixel* out, size_t stride) {
    const uint8_t* params = kAv1SgrParams[unit.sgrSet];
    const int32_t radii[2] = {params[0], params[2]};
    for (int32_t pass = 0; pass < 2; ++pass) {
        if (radii[pass] != 0)
            boxSums(scratch, pass, radii[pass], params[pass * 2 + 1], width, height, bitDepth);
    }
    const int32_t w0 = unit.sgrXqd[0];
    const int32_t w1 = unit.sgrXqd[1];
    const int32_t w2 = (1 << kAv1SgrprojPrjBits) - w0 - w1;
    const int32_t weights[2] = {w0, w2};
    const int32_t pixelMax = (1 << bitDepth) - 1;
    constexpr int32_t kOutShift = kAv1SgrprojRstBits + kAv1SgrprojPrjBits;
    // The rounding of each kind of row: the first pass's odd rows weigh their own row, and round by one bit less than
    // its even rows, which weigh the odd rows above and below them, and than the second pass's rows.
    constexpr int32_t kOddShift = kAv1SgrprojSgrBits + 4 - kAv1SgrprojRstBits;
    constexpr int32_t kShift = kAv1SgrprojSgrBits + 5 - kAv1SgrprojRstBits;

    const I32x4 zero = I32x4::splat(0);
    const I32x4 high = I32x4::splat(pixelMax);
    const I32x4 five = I32x4::splat(5);
    const I32x4 three = I32x4::splat(3);
    const I32x4 sourceWeight = I32x4::splat(w1 << kAv1SgrprojRstBits);
    const I32x4 filterWeights[2] = {I32x4::splat(w0), I32x4::splat(w2)};
    const int32_t vectorWidth = width & ~3;
    for (int32_t i = 0; i < height; ++i) {
        const uint16_t* window = scratch.window[i + kAv1RestorationBorder] + kAv1RestorationBorder;
        Pixel* row = out + size_t(i) * stride;
        const bool odd = (i & 1) != 0;
        for (int32_t j = 0; j < vectorWidth; j += 4) {
            const I32x4 x = I32x4::loadWidened(window + j);
            I32x4 v = sourceWeight * x;
            for (int32_t pass = 0; pass < 2; ++pass) {
                if (radii[pass] == 0) {
                    v = v + I32x4::splat(weights[pass] << kAv1SgrprojRstBits) * x;
                    continue;
                }
                const auto from = [&](const int32_t (*rows)[kAv1RestorationTileMax + 2]) PR_FORCE_INLINE_LAMBDA {
                    return [&, rows](int32_t r, int32_t c) PR_FORCE_INLINE_LAMBDA {
                        return I32x4::load(rows[i + r] + j + c);
                    };
                };
                const I32x4 a = weighBox(pass, odd, from(scratch.a[pass]), five, three);
                const I32x4 b = weighBox(pass, odd, from(scratch.b[pass]), five, three);
                const I32x4 product = a * x + b;
                I32x4 filtered;
                if (pass == 0 && odd)
                    filtered = shiftRightRound<kOddShift>(product);
                else
                    filtered = shiftRightRound<kShift>(product);
                v = v + filterWeights[pass] * filtered;
            }
            storePixels4(row + j, clamp(shiftRightRound<kOutShift>(v), zero, high));
        }
        for (int32_t j = vectorWidth; j < width; ++j) {
            const int32_t x = window[j];
            int32_t v = w1 * (x << kAv1SgrprojRstBits);
            for (int32_t pass = 0; pass < 2; ++pass) {
                if (radii[pass] == 0) {
                    v += weights[pass] * (x << kAv1SgrprojRstBits);
                    continue;
                }
                const auto from = [&](const int32_t (*rows)[kAv1RestorationTileMax + 2]) PR_FORCE_INLINE_LAMBDA {
                    return [&, rows](int32_t r, int32_t c) PR_FORCE_INLINE_LAMBDA { return rows[i + r][j + c]; };
                };
                const int32_t a = weighBox(pass, odd, from(scratch.a[pass]), 5, 3);
                const int32_t b = weighBox(pass, odd, from(scratch.b[pass]), 5, 3);
                v += weights[pass] * round2(a * x + b, pass == 0 && odd ? kOddShift : kShift);
            }
            row[j] = Pixel(clamp(round2(v, kOutShift), 0, pixelMax));
        }
    }
}

// Copies the `width` by `height` samples at `x` and `y` of `source` to the same samples of `destination`. Saves the
// rows of each stripe boundary of `deblocked`, as av1RestorationSaveBoundaries does, for samples of type `Pixel`.
template <typename Pixel>
void saveBoundaries(Av1Frame& boundaries, const Av1Frame& deblocked, const Av1FrameHeader& header, const Av1ColorConfig& color) {
    const int32_t count = int32_t(av1RestorationBoundaryRows(header)) / kBoundaryRows;
    for (uint32_t plane = 0; plane < deblocked.format.planeCount; ++plane) {
        const uint32_t subX = plane == 0 ? 0 : color.subsamplingX;
        const uint32_t subY = plane == 0 ? 0 : color.subsamplingY;
        const int32_t planeEndY = int32_t((header.frameHeight + subY) >> subY) - 1;
        const uint32_t width = (header.upscaledWidth + subX) >> subX;
        Av1SuperresPlane upscaling = {};
        if (header.useSuperres)
            upscaling = av1SuperresPlane(header, subX);
        const Av1PlaneView<Pixel> source = av1PlaneView<Pixel>(deblocked.planes[plane]);
        const Av1PlaneView<Pixel> destination = av1PlaneView<Pixel>(boundaries.planes[plane]);
        for (int32_t k = 1; k <= count; ++k) {
            const int32_t startY = (k * kStripeHeight - kStripeOffset) >> subY;
            for (int32_t t = 0; t < kBoundaryRows; ++t) {
                const int32_t y = startY - 2 + t;
                if (y > planeEndY)
                    break;
                Pixel* out = destination.row(uint32_t((k - 1) * kBoundaryRows + t));
                const Pixel* row = source.row(uint32_t(y));
                if (header.useSuperres)
                    av1SuperresUpscaleRow(out, row, upscaling, color.bitDepth);
                else
                    prMemCopy(out, row, width * sizeof(Pixel));
            }
        }
    }
}

// Restores each plane of `frame` in place, as av1Restoration does, for samples of type `Pixel`.
template <typename Pixel>
void restore(Av1Frame& frame, const Av1Frame& boundaries, const Av1FrameState& state, const Av1FrameHeader& header,
        const Av1ColorConfig& color, Av1RestorationScratch& scratch) {
    // The columns left of the current block, and those that the next block reads, by stripe row.
    Pixel saved[2][kStripeHeight * kAv1RestorationBorder];
    for (uint32_t plane = 0; plane < frame.format.planeCount; ++plane) {
        const uint32_t subX = plane == 0 ? 0 : color.subsamplingX;
        const uint32_t subY = plane == 0 ? 0 : color.subsamplingY;
        const int32_t planeWidth = int32_t((header.upscaledWidth + subX) >> subX);
        const int32_t planeHeight = int32_t((header.frameHeight + subY) >> subY);
        const Av1PlaneView<Pixel> samples = av1PlaneView<Pixel>(frame.planes[plane]);
        if (header.restoration.types[plane] == Av1RestorationType_None)
            continue;
        const int32_t unitSize = header.restoration.unitSizes[plane];
        const int32_t unitRows = int32_t(state.restorationRows[plane]);
        const int32_t unitCols = int32_t(state.restorationCols[plane]);
        const Av1RestorationUnit* units = state.restorationUnits[plane];
        Stripe<Pixel> stripe = {
            .frame = samples,
            .boundaries = av1PlaneView<Pixel>(boundaries.planes[plane]),
            .planeEndX = planeWidth - 1,
            .planeEndY = planeHeight - 1,
        };
        for (int32_t index = 0;; ++index) {
            stripe.index = index;
            stripe.startY = (index * kStripeHeight - kStripeOffset) >> subY;
            stripe.endY = stripe.startY + (kStripeHeight >> subY) - 1;
            const int32_t y = max(stripe.startY, 0);
            if (y > stripe.planeEndY)
                break;
            const int32_t height = min(stripe.endY, stripe.planeEndY) - y + 1;
            // Every block of a stripe is in the same row of units, which the stripe's first luma row gives.
            const int32_t lumaY = max(index * kStripeHeight - kStripeOffset, 0);
            const int32_t unitRow = min(unitRows - 1, ((lumaY + kStripeOffset) >> subY) / unitSize);
            uint32_t current = 0;
            for (int32_t unitCol = 0; unitCol < unitCols; ++unitCol) {
                const Av1RestorationUnit& unit = units[unitRow * unitCols + unitCol];
                const int32_t unitStart = unitCol * unitSize;
                const int32_t unitEnd = unitCol == unitCols - 1 ? planeWidth : min(planeWidth, unitStart + unitSize);
                for (int32_t x = unitStart; x < unitEnd; x += kAv1RestorationTileMax) {
                    const int32_t width = min(kAv1RestorationTileMax, unitEnd - x);
                    // The block's last columns, which the next block reads to its left, before its filter writes them.
                    Pixel* next = saved[current ^ 1];
                    for (int32_t i = 0; i < height; ++i) {
                        const Pixel* row = samples.at(uint32_t(x + width - kAv1RestorationBorder), uint32_t(y + i));
                        for (int32_t c = 0; c < kAv1RestorationBorder; ++c)
                            next[i * kAv1RestorationBorder + c] = row[c];
                    }
                    stripe.left = saved[current];
                    current ^= 1;
                    Pixel* block = samples.at(uint32_t(x), uint32_t(y));
                    switch (unit.type) {
                        case Av1RestorationType_Wiener:
                            loadWindow(scratch, stripe, x, y, width, height);
                            wienerFilter(scratch, unit, width, height, color.bitDepth, block, samples.stride);
                            break;
                        case Av1RestorationType_Sgrproj:
                            loadWindow(scratch, stripe, x, y, width, height);
                            selfGuidedFilter(scratch, unit, width, height, color.bitDepth, block, samples.stride);
                            break;
                        default:
                            break;
                    }
                }
            }
        }
    }
}

} // namespace

uint32_t av1RestorationBoundaryRows(const Av1FrameHeader& header) {
    // Stripe k > 0 starts at luma row 64 * k - 8.
    return (header.frameHeight + kStripeOffset) / kStripeHeight * kBoundaryRows;
}

void av1RestorationSaveBoundaries(Av1Frame& boundaries, const Av1Frame& deblocked, const Av1FrameHeader& header,
        const Av1ColorConfig& color) {
    if (deblocked.format.sampleBytes == 1)
        saveBoundaries<uint8_t>(boundaries, deblocked, header, color);
    else
        saveBoundaries<uint16_t>(boundaries, deblocked, header, color);
}

void av1Restoration(Av1Frame& frame, const Av1Frame& boundaries, const Av1FrameState& state,
        const Av1FrameHeader& header, const Av1ColorConfig& color, Av1RestorationScratch& scratch) {
    if (frame.format.sampleBytes == 1)
        restore<uint8_t>(frame, boundaries, state, header, color, scratch);
    else
        restore<uint16_t>(frame, boundaries, state, header, color, scratch);
}

} // namespace pr_impl

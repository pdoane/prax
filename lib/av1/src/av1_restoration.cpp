// AV1's loop restoration.

#include "av1/src/av1_restoration.h"

#include "pr/align.h"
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
        // The stripe's columns left of the block, which the block before has filtered, and otherwise those of the
        // source from `left`.
        int32_t from = left;
        if (stripeRow >= 0 && x > 0) {
            const Pixel* saved = stripe.left + stripeRow * kAv1RestorationBorder;
            for (int32_t c = 0; c < kAv1RestorationBorder; ++c)
                window[c] = saved[c];
            from = kAv1RestorationBorder;
        }
        for (int32_t c = 0; c < left; ++c)
            window[c] = row[0];
        // Sixteen columns at a time, the last sixteen over those before them.
        const Pixel* inside = row + first;
        if (right - from >= 16) {
            for (int32_t at = from; at < right - 16; at += 16)
                loadPixels<Pixel, SimdNativeWide>(inside + at).store(window + at);
            loadPixels<Pixel, SimdNativeWide>(inside + right - 16).store(window + right - 16);
        } else {
            for (int32_t at = from; at < right; ++at)
                window[at] = inside[at];
        }
        for (int32_t c = right; c < columns; ++c)
            window[c] = row[stripe.planeEndX];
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

// Writes the Wiener filter (AV1 7.17.4) of the `width` by `height` samples at (x, y) of the stripe's frame, a span of a
// unit's columns, in place, rounding off Round0 bits in the horizontal pass and Round1 in the vertical one, a row at a
// time: each row of source samples, the span's and its border's, copies to the scratch's line, and its horizontal pass
// to the scratch's rows, from which each output row filters vertically as soon as its last source row has; the rows
// that a horizontal pass reads lie below those that the vertical pass has written. The border left of the span is the
// stripe's saved columns on its own rows, and the source rows' own past them, and at the plane's edges each repeats its
// edge's sample.
//
// Sixteen samples of a row run at a time in vectors of two blocks, each pair of taps multiplying 16-bit lanes and
// adding in 32 bits, which hold a tap's sum exactly. A sum is within 2^24, of taps whose magnitudes sum to under 2^9
// and of values of under 2^15, so the half that rounds it adds without overflow. The taps are symmetric, so each pass
// first adds the values that share a tap. The rounded sums saturate to 16 bits before they clamp to a range within
// them, which keeps the clamp's result. Vectors run past the span's last column, to a multiple of 16, but for the
// output, whose last vector of a row lies over the one before, or, in a span narrower than a vector, stores its samples
// alone. A filter whose outer taps are zero in both directions, as chroma's always are, runs as one of 5 taps if Short,
// which reads and filters two fewer rows.
template <int32_t Round0, int32_t Round1, bool Short, typename Pixel>
void wienerSpan(Av1RestorationScratch& scratch, const Av1RestorationUnit& unit, const Stripe<Pixel>& stripe, int32_t x,
        int32_t y, int32_t width, int32_t height, uint32_t bitDepth) {
    PR_ASSERT(width >= 1 && width <= kAv1RestorationSpanMax);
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
    using V = I16x16;
    using V32 = SimdVector<V::IsaType, int32_t>;
    using Copy = SimdVector<SimdNative, Pixel>;
    constexpr int32_t kFirst = Short ? 1 : 0;
    const int32_t columns = alignUp(width, 16);
    Pixel* line = reinterpret_cast<Pixel*>(scratch.line);
    const V low = V::splat(int16_t(-offset));
    const V high = V::splat(int16_t(limit - offset));
    // The rows of the horizontal pass hold its values less `offset`, centered within [-2 offset, 2 offset), so that two
    // of them sum within 16 bits: offset is at most 2^13. The vertical taps sum to 128, so the sum of the centered
    // values is short by 128 times offset, a multiple of 2^Round1, and its rounded shift by offset << 7 >> Round1.
    const V centered = V::splat(int16_t(offset));
    const V uncentered = V::splat(int16_t((offset << 7) >> Round1));
    PR_ASSERT(((offset << 7) & ((1 << Round1) - 1)) == 0);

    for (int32_t k = kFirst; k < height + 2 * kAv1RestorationBorder - kFirst; ++k) {
        // The row's source samples, from the column 3 left of the span.
        int32_t stripeRow = 0;
        const Pixel* row = sourceRow(stripe, y + k - kAv1RestorationBorder, &stripeRow);
        for (int32_t c = 0; c < kAv1RestorationBorder; ++c) {
            if (x == 0)
                line[c] = row[0];
            else if (stripeRow >= 0)
                line[c] = stripe.left[stripeRow * kAv1RestorationBorder + c];
            else
                line[c] = row[x - kAv1RestorationBorder + c];
        }
        if (width >= int32_t(Copy::kLanes)) {
            int32_t at = 0;
            for (; at + int32_t(Copy::kLanes) < width; at += int32_t(Copy::kLanes))
                Copy::load(row + x + at).store(line + kAv1RestorationBorder + at);
            at = width - int32_t(Copy::kLanes);
            Copy::load(row + x + at).store(line + kAv1RestorationBorder + at);
        } else {
            for (int32_t at = 0; at < width; ++at)
                line[kAv1RestorationBorder + at] = row[x + at];
        }
        for (int32_t c = 0; c < kAv1RestorationBorder; ++c)
            line[kAv1RestorationBorder + width + c] = row[min(x + width + c, stripe.planeEndX)];
        // The horizontal pass.
        int16_t* intermediate = scratch.rows[k & 7];
        for (int32_t c = 0; c < columns; c += 16) {
            const auto tap = [&](int32_t t) PR_FORCE_INLINE_LAMBDA {
                return asSigned(loadPixels<Pixel, V::IsaType>(line + c + t));
            };
            const V middle = tap(1) + tap(5);
            const V inner = tap(2) + tap(4);
            const V center = tap(3);
            V32 lows;
            V32 highs;
            if constexpr (Short) {
                lows = multiplyAddLow(middle, h[1], inner, h[2]) + multiplyAddLow(center, h[3], V::splat(0), 0);
                highs = multiplyAddHigh(middle, h[1], inner, h[2]) + multiplyAddHigh(center, h[3], V::splat(0), 0);
            } else {
                const V outer = tap(0) + tap(6);
                lows = multiplyAddLow(outer, h[0], middle, h[1]) + multiplyAddLow(inner, h[2], center, h[3]);
                highs = multiplyAddHigh(outer, h[0], middle, h[1]) + multiplyAddHigh(inner, h[2], center, h[3]);
            }
            (clamp(V::template fromRoundedInRange<Round0>(lows, highs), low, high) - centered).store(intermediate + c);
        }
        // The vertical pass of the output row whose last source row this is.
        const int32_t i = k - 2 * kAv1RestorationBorder + kFirst;
        if (i < 0)
            continue;
        Pixel* out = stripe.frame.at(uint32_t(x), uint32_t(y + i));
        const auto filterColumns = [&](int32_t c, Pixel* to) PR_FORCE_INLINE_LAMBDA {
            const auto at = [&](int32_t t) PR_FORCE_INLINE_LAMBDA { return V::load(scratch.rows[(i + t) & 7] + c); };
            // The rows' values, centered, which share a tap sum within 16 bits.
            const V middle = at(1) + at(5);
            const V inner = at(2) + at(4);
            const V center = at(3);
            V32 lows;
            V32 highs;
            if constexpr (Short) {
                lows = multiplyAddLow(middle, v[1], inner, v[2]) + multiplyAddLow(center, v[3], V::splat(0), 0);
                highs = multiplyAddHigh(middle, v[1], inner, v[2]) + multiplyAddHigh(center, v[3], V::splat(0), 0);
            } else {
                const V outer = at(0) + at(6);
                lows = multiplyAddLow(outer, v[0], middle, v[1]) + multiplyAddLow(inner, v[2], center, v[3]);
                highs = multiplyAddHigh(outer, v[0], middle, v[1]) + multiplyAddHigh(inner, v[2], center, v[3]);
            }
            V values = V::template fromRoundedInRange<Round1>(lows, highs) + uncentered;
            if constexpr (sizeof(Pixel) != 1)
                values = clamp(values, V::splat(0), V::splat(int16_t(pixelMax)));
            storePixels(to, values);
        };
        if (width < 16) {
            Pixel samples[16];
            filterColumns(0, samples);
            prMemCopy(out, samples, size_t(width) * sizeof(Pixel));
            continue;
        }
        int32_t c = 0;
        for (; c + 16 <= width; c += 16)
            filterColumns(c, out + c);
        if (c < width)
            filterColumns(width - 16, out + width - 16);
    }
}

// Writes the Wiener filter of a span of a unit's columns, as wienerSpan does, with the rounding variables of a
// prediction that is not compound (AV1 7.11.3.2) at `bitDepth`.
template <typename Pixel>
void wienerFilterSpan(Av1RestorationScratch& scratch, const Av1RestorationUnit& unit, const Stripe<Pixel>& stripe,
        int32_t x, int32_t y, int32_t width, int32_t height, uint32_t bitDepth) {
    const auto withRounding = [&]<bool Short>() PR_FORCE_INLINE_LAMBDA {
        if (bitDepth == 12)
            wienerSpan<5, 9, Short>(scratch, unit, stripe, x, y, width, height, bitDepth);
        else
            wienerSpan<3, 11, Short>(scratch, unit, stripe, x, y, width, height, bitDepth);
    };
    if (unit.wiener[0][0] == 0 && unit.wiener[1][0] == 0)
        withRounding.template operator()<true>();
    else
        withRounding.template operator()<false>();
}

// The specification's A (a2) of the self-guided filter by z, subtracted from 1 << kAv1SgrprojSgrBits: A is 1 for 0, 256
// for 255, and otherwise the quotient of (z << 8) + z / 2 by z + 1.
constexpr struct SgrComplements {
    int32_t values[256];
} kSgrComplements = [] {
    SgrComplements table = {};
    for (int32_t z = 0; z < 256; ++z) {
        const int32_t a2 = z == 0 ? 1 : z == 255 ? 256 : ((z << 8) + z / 2) / (z + 1);
        table.values[z] = (1 << kAv1SgrprojSgrBits) - a2;
    }
    return table;
}();

// Computes the A and B of the box filter of radius Radius and scale `eps` over the scratch's window, for the `width` by
// `height` block and one sample around it (AV1 7.17.3), of samples of 8 + Shift bits, and stores them weighted along
// each row as Av1RestorationScratch holds them. A radius of 2 is the first filter's, which computes only box row -1 and
// the odd rows, which are all that it reads. Every column runs in vectors, to the multiples of their lanes past the
// block, whose values are unused.
template <int32_t Radius, int32_t Shift>
void boxSumsOf(Av1RestorationScratch& scratch, int32_t eps, int32_t width, int32_t height) {
    constexpr bool kFirst = Radius == 2;
    constexpr int32_t n = (2 * Radius + 1) * (2 * Radius + 1);
    const int32_t n2e = n * n * eps;
    const uint32_t s = uint32_t(((1 << kAv1SgrprojMtableBits) + n2e / 2) / n2e);
    const uint32_t oneOverN = uint32_t(((1 << kAv1SgrprojRecipBits) + n / 2) / n);
    // The sums of each column of the window over a box row's rows, of its samples and of their squares: at most 5 rows
    // of 12-bit samples, whose sum fits 16 bits and the sum of their squares 31.
    struct ColumnSums {
        uint16_t sums[kAv1RestorationWindowStride];
        int32_t squares[kAv1RestorationWindowStride];
    };
    constexpr int32_t kStep = kFirst ? 2 : 1;
    // The A and B of the boxes of the 8 columns from j, in 32-bit lanes, as unsigned: at 12 bits, p * s and b2 come
    // within 2% of 32 bits.
    const auto scaleColumns = [&](const ColumnSums& columnSums, int32_t j, int32_t* aRow, int32_t* bRow)
            PR_FORCE_INLINE_LAMBDA {
        using V = I32x8;
        const int32_t first = j + kAv1RestorationBorder - Radius;
        V b = V::loadWidened(columnSums.sums + first);
        V a = V::load(columnSums.squares + first);
        PR_UNROLL
        for (int32_t dx = 1; dx <= 2 * Radius; ++dx) {
            b = b + V::loadWidened(columnSums.sums + first + dx);
            a = a + V::load(columnSums.squares + first + dx);
        }
        const V zero = V::splat(0);
        const V scaledA = shiftRightRound<2 * Shift>(a);
        const V d = shiftRightRound<Shift>(b);
        const V p = max(zero, scaledA * V::splat(n) - d * d);
        const V zHalf = V::splat(1 << (kAv1SgrprojMtableBits - 1));
        const V z = min(asSigned(shiftRight<kAv1SgrprojMtableBits>(asUnsigned(p * V::splat(int32_t(s)) + zHalf))),
            V::splat(255));
        const V complement = gather(kSgrComplements.values, z);
        (V::splat(1 << kAv1SgrprojSgrBits) - complement).store(aRow + j + 1);
        const V b2 = complement * b * V::splat(int32_t(oneOverN));
        const V bHalf = V::splat(1 << (kAv1SgrprojRecipBits - 1));
        asSigned(shiftRight<kAv1SgrprojRecipBits>(asUnsigned(b2 + bHalf))).store(bRow + j + 1);
    };
    // The boxes' columns, to a multiple of 8, and the window's columns that they read, from the first through the last
    // box's last, to a multiple of 16.
    const int32_t boxColumns = alignUp(width + 2, 8);
    const int32_t columns = alignUp(boxColumns + 2 + Radius, 16);
    static_assert(kAv1RestorationBoxStride >= alignUp(kAv1RestorationTileMax + 2, 8));
    static_assert(kAv1RestorationWindowStride >= alignUp(kAv1RestorationBoxStride + 2 + 2, 16));
    const int32_t weightedColumns = alignUp(width, 8);
    // The row's `values` weighted about each column: by 5, 6 and 5 for the first filter, to `first`, and otherwise by
    // 3, 4 and 3 to `first` and 4, 4 and 4 to `second`.
    const auto weigh =
            [&](const int32_t* values, int32_t* first, [[maybe_unused]] int32_t* second) PR_FORCE_INLINE_LAMBDA {
        using V = I32x8;
        for (int32_t c = 0; c < weightedColumns; c += 8) {
            const V left = V::load(values + c);
            const V center = V::load(values + c + 1);
            const V right = V::load(values + c + 2);
            const V sum = left + center + right;
            if constexpr (kFirst) {
                (shiftLeft<2>(sum) + sum + center).store(first + c);
            } else {
                const V fours = shiftLeft<2>(sum);
                (fours - left - right).store(first + c);
                fours.store(second + c);
            }
        }
    };
    // The column sums of box row i.
    const auto sumColumns = [&](int32_t i, ColumnSums& columnSums) PR_FORCE_INLINE_LAMBDA {
        const int32_t top = i + kAv1RestorationBorder - Radius;
        // Sixteen columns at a time: the samples sum in 16-bit lanes and their squares accumulate in 32, the low and
        // the high half of each block apart, which store to the block's columns.
        for (int32_t c = 0; c < columns; c += 16) {
            using V = I16x16;
            using U = SimdVector<V::IsaType, uint16_t>;
            using W = SimdVector<V::IsaType, int32_t>;
            V sum = V::splat(0);
            W squareLow = W::splat(0);
            W squareHigh = W::splat(0);
            PR_UNROLL
            for (int32_t dy = 0; dy <= 2 * Radius; ++dy) {
                const V sample = asSigned(U::load(scratch.window[top + dy] + c));
                sum = sum + sample;
                squareLow = multiplyAccumulateLow(squareLow, sample, sample);
                squareHigh = multiplyAccumulateHigh(squareHigh, sample, sample);
            }
            asUnsigned(sum).store(columnSums.sums + c);
            squareLow.storeBlocks(columnSums.squares + c, columnSums.squares + c + 8);
            squareHigh.storeBlocks(columnSums.squares + c + 4, columnSums.squares + c + 12);
        }
    };
    // Each box row's column sums, then its A and B, then their weighing.
    ColumnSums columnSums;
    int32_t aRow[kAv1RestorationBoxStride];
    int32_t bRow[kAv1RestorationBoxStride];
    for (int32_t i = -1; i <= height; i += kStep) {
        sumColumns(i, columnSums);
        // The box's columns, from j = -1 to width, eight at a time.
        for (int32_t j = -1; j < boxColumns - 1; j += 8)
            scaleColumns(columnSums, j, aRow, bRow);
        if constexpr (kFirst) {
            weigh(aRow, scratch.a565[(i + 1) / 2], nullptr);
            weigh(bRow, scratch.b565[(i + 1) / 2], nullptr);
        } else {
            weigh(aRow, scratch.a343[i + 1], scratch.a444[i + 1]);
            weigh(bRow, scratch.b343[i + 1], scratch.b444[i + 1]);
        }
    }
}

// Computes the A and B of the box filter of radius `radius`, 1 or 2, as boxSumsOf does, for samples of `bitDepth`.
void boxSums(Av1RestorationScratch& scratch, int32_t radius, int32_t eps, int32_t width, int32_t height,
        uint32_t bitDepth) {
    const auto withRadius = [&]<int32_t Shift>() PR_FORCE_INLINE_LAMBDA {
        if (radius == 1)
            boxSumsOf<1, Shift>(scratch, eps, width, height);
        else
            boxSumsOf<2, Shift>(scratch, eps, width, height);
    };
    if (bitDepth == 8)
        withRadius.template operator()<0>();
    else if (bitDepth == 10)
        withRadius.template operator()<2>();
    else
        withRadius.template operator()<4>();
}

// Writes the self-guided filter of the scratch's window to the `width` by `height` samples of `out`, in rows of
// `stride` samples (AV1 7.17.2): the source and the two box filters (AV1 7.17.3), or the source again for a filter of
// radius zero, weighted, summed and rounded. Both filters' weighted A and B are computed first, and then each sample
// sums its terms at once, eight or four at a time in 32-bit lanes, and a row's last ones one at a time: the first
// filter's odd rows weigh their own box row, and its even rows the odd ones above and below, and the second filter's
// rows weigh the rows above and below by 3, 4 and 3 and their own by 4, 4 and 4.
template <typename Pixel>
void selfGuidedFilter(Av1RestorationScratch& scratch, const Av1RestorationUnit& unit, int32_t width, int32_t height,
        uint32_t bitDepth, Pixel* out, size_t stride) {
    const uint8_t* params = kAv1SgrParams[unit.sgrSet];
    const bool first = params[0] != 0;
    const bool second = params[2] != 0;
    if (first)
        boxSums(scratch, params[0], params[1], width, height, bitDepth);
    if (second)
        boxSums(scratch, params[2], params[3], width, height, bitDepth);
    const int32_t w0 = unit.sgrXqd[0];
    const int32_t w1 = unit.sgrXqd[1];
    const int32_t w2 = (1 << kAv1SgrprojPrjBits) - w0 - w1;
    const int32_t pixelMax = (1 << bitDepth) - 1;
    // The weight of the source: its own, and that of each filter of radius zero.
    const int32_t sourceWeight = (w1 + (first ? 0 : w0) + (second ? 0 : w2)) << kAv1SgrprojRstBits;
    constexpr int32_t kOutShift = kAv1SgrprojRstBits + kAv1SgrprojPrjBits;
    // The rounding of each kind of row: the first filter's odd rows weigh one box row, and round by one bit less than
    // its even rows, which weigh two, and than the second filter's rows.
    constexpr int32_t kOddShift = kAv1SgrprojSgrBits + 4 - kAv1SgrprojRstBits;
    constexpr int32_t kShift = kAv1SgrprojSgrBits + 5 - kAv1SgrprojRstBits;

    // The samples of row i from column j, in values T, of which `load( row, j )` gives those of an array's row, with
    // each filter if First and Second, on an Odd row.
    const auto filter = [&]<bool First, bool Second, bool Odd, typename T, typename Load>(int32_t i, int32_t j, T x,
            Load load, auto splat, auto round) PR_FORCE_INLINE_LAMBDA {
        T v = splat(sourceWeight) * x;
        if constexpr (First) {
            if constexpr (Odd) {
                const T a = load(scratch.a565[(i + 1) / 2], j);
                const T b = load(scratch.b565[(i + 1) / 2], j);
                v = v + splat(w0) * round.template operator()<kOddShift>(a * x + b);
            } else {
                const T a = load(scratch.a565[i / 2], j) + load(scratch.a565[i / 2 + 1], j);
                const T b = load(scratch.b565[i / 2], j) + load(scratch.b565[i / 2 + 1], j);
                v = v + splat(w0) * round.template operator()<kShift>(a * x + b);
            }
        }
        if constexpr (Second) {
            const T a = load(scratch.a343[i], j) + load(scratch.a444[i + 1], j) + load(scratch.a343[i + 2], j);
            const T b = load(scratch.b343[i], j) + load(scratch.b444[i + 1], j) + load(scratch.b343[i + 2], j);
            v = v + splat(w2) * round.template operator()<kShift>(a * x + b);
        }
        return round.template operator()<kOutShift>(v);
    };
    // The samples of V::kLanes columns of row i from j, in 32-bit lanes.
    const auto filterColumns = [&]<bool First, bool Second, bool Odd, typename V>(int32_t i, int32_t j,
            const uint16_t* window, Pixel* row) PR_FORCE_INLINE_LAMBDA {
        const V filtered = filter.template operator()<First, Second, Odd>(i, j, V::loadWidened(window + j),
            [](const int32_t* values, int32_t at) PR_FORCE_INLINE_LAMBDA { return V::load(values + at); },
            [](int32_t value) PR_FORCE_INLINE_LAMBDA { return V::splat(value); },
            []<int32_t N>(V value) PR_FORCE_INLINE_LAMBDA { return shiftRightRound<N>(value); });
        const V samples = clamp(filtered, V::splat(0), V::splat(pixelMax));
        if constexpr (V::kBlocks == 2)
            storePixels(row + j, I16x8::fromSaturated(samples.lowBlock(), samples.highBlock()));
        else
            storePixels4(row + j, samples);
    };
    const auto rows = [&]<bool First, bool Second>() PR_FORCE_INLINE_LAMBDA {
        const auto filterRow = [&]<bool Odd>(int32_t i) PR_FORCE_INLINE_LAMBDA {
            const uint16_t* window = scratch.window[i + kAv1RestorationBorder] + kAv1RestorationBorder;
            Pixel* row = out + size_t(i) * stride;
            // Eight samples at a time, then four, and the rest one at a time.
            int32_t vectorWidth = 0;
            for (; vectorWidth + 8 <= width; vectorWidth += 8)
                filterColumns.template operator()<First, Second, Odd, I32x8>(i, vectorWidth, window, row);
            for (; vectorWidth + 4 <= width; vectorWidth += 4)
                filterColumns.template operator()<First, Second, Odd, I32x4>(i, vectorWidth, window, row);
            for (int32_t j = vectorWidth; j < width; ++j) {
                const int32_t filtered = filter.template operator()<First, Second, Odd>(i, j, int32_t(window[j]),
                    [](const int32_t* values, int32_t at) PR_FORCE_INLINE_LAMBDA { return values[at]; },
                    [](int32_t value) PR_FORCE_INLINE_LAMBDA { return value; },
                    []<int32_t N>(int32_t value) PR_FORCE_INLINE_LAMBDA { return round2(value, N); });
                row[j] = Pixel(clamp(filtered, 0, pixelMax));
            }
        };
        for (int32_t i = 0; i < height; i += 2) {
            filterRow.template operator()<false>(i);
            if (i + 1 < height)
                filterRow.template operator()<true>(i + 1);
        }
    };
    if (first && second)
        rows.template operator()<true, true>();
    else if (first)
        rows.template operator()<true, false>();
    else
        rows.template operator()<false, true>();
}

// Copies the `width` by `height` samples at `x` and `y` of `source` to the same samples of `destination`. Saves the
// rows of each stripe boundary of `deblocked`, as av1RestorationSaveBoundaries does, for samples of type `Pixel`.
template <typename Pixel>
void saveBoundaries(Av1FrameBuffer& boundaries, const Av1FrameBuffer& deblocked, const PrAv1FrameHeader& header,
        const PrAv1ColorConfig& color) {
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
void restore(Av1FrameBuffer& frame, const Av1FrameBuffer& boundaries, const Av1FrameState& state,
        const PrAv1FrameHeader& header, const PrAv1ColorConfig& color, Av1RestorationScratch& scratch) {
    // The columns left of the current block, and those that the next block reads, by stripe row.
    Pixel saved[2][kStripeHeight * kAv1RestorationBorder];
    for (uint32_t plane = 0; plane < frame.format.planeCount; ++plane) {
        const uint32_t subX = plane == 0 ? 0 : color.subsamplingX;
        const uint32_t subY = plane == 0 ? 0 : color.subsamplingY;
        const int32_t planeWidth = int32_t((header.upscaledWidth + subX) >> subX);
        const int32_t planeHeight = int32_t((header.frameHeight + subY) >> subY);
        const Av1PlaneView<Pixel> samples = av1PlaneView<Pixel>(frame.planes[plane]);
        if (header.restoration.types[plane] == PrAv1RestorationType_None)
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
                // A Wiener filter runs on the unit's span whole, unless it is narrower than a vector, and the rest of
                // the filters on tiles of it.
                const bool span = unit.type == PrAv1RestorationType_Wiener;
                const int32_t step = span ? unitEnd - unitStart : kAv1RestorationTileMax;
                for (int32_t x = unitStart; x < unitEnd; x += step) {
                    const int32_t width = min(step, unitEnd - x);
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
                    if (span) {
                        wienerFilterSpan(scratch, unit, stripe, x, y, width, height, color.bitDepth);
                        continue;
                    }
                    if (unit.type == PrAv1RestorationType_Sgrproj) {
                        loadWindow(scratch, stripe, x, y, width, height);
                        selfGuidedFilter(scratch, unit, width, height, color.bitDepth, block, samples.stride);
                    }
                }
            }
        }
    }
}

} // namespace

uint32_t av1RestorationBoundaryRows(const PrAv1FrameHeader& header) {
    // Stripe k > 0 starts at luma row 64 * k - 8.
    return (header.frameHeight + kStripeOffset) / kStripeHeight * kBoundaryRows;
}

void av1RestorationSaveBoundaries(Av1FrameBuffer& boundaries, const Av1FrameBuffer& deblocked, const PrAv1FrameHeader& header,
        const PrAv1ColorConfig& color) {
    if (deblocked.format.sampleBytes == 1)
        saveBoundaries<uint8_t>(boundaries, deblocked, header, color);
    else
        saveBoundaries<uint16_t>(boundaries, deblocked, header, color);
}

void av1Restoration(Av1FrameBuffer& frame, const Av1FrameBuffer& boundaries, const Av1FrameState& state,
        const PrAv1FrameHeader& header, const PrAv1ColorConfig& color, Av1RestorationScratch& scratch) {
    if (frame.format.sampleBytes == 1)
        restore<uint8_t>(frame, boundaries, state, header, color, scratch);
    else
        restore<uint16_t>(frame, boundaries, state, header, color, scratch);
}

} // namespace pr_impl

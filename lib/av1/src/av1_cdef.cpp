// AV1's constrained directional enhancement filter.

#include "av1/src/av1_cdef.h"

#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/min_max.h"
#include "pr/simd.h"

namespace pr_impl {

namespace {

// The samples that the filter of a block reads past each of its sides: the largest offset of Cdef_Directions.
constexpr int32_t kPadding = 2;

// The rows of a superblock's padded samples, in samples: a superblock of 64x64 luma samples, and the padding on each
// side.
constexpr int32_t kPaddedStride = 64 + 2 * kPadding;

// The value of a padded sample that is not available to the filter (CdefAvailable is 0). It leaves the filter as the
// spec's test of availability does, without a test: it is below every sample, so it is never the largest, and above
// every sample as unsigned, so it is never the smallest. Its difference from a sample is at least 2^15, past threshold
// << shift, which is less than 2^(damping + 1) and at most 2^11, so constrain( ) makes it 0.
constexpr int16_t kUnavailable = INT16_MIN;

// How a block of one plane is filtered (AV1 7.15.3).
struct CdefFilter {
    int32_t primary;                    // priStr
    int32_t secondary;                  // secStr
    uint32_t damping;
    uint32_t direction;                 // dir
    uint32_t coeffShift;
};

// Returns the shift of constrain( ) for `threshold` and `damping`: Max( 0, damping - FloorLog2( threshold ) ).
inline int32_t dampingShift(int32_t threshold, uint32_t damping) {
    if (threshold == 0)
        return 0;
    return max(0, int32_t(damping) - int32_t(prU64HighestBit(uint64_t(threshold))));
}

// The samples of a plane that CDEF in place has overwritten when a later superblock reads them: the kPadding rows above
// the superblock's row, and the kPadding columns to the left of the superblock, saved before the filter wrote them. The
// rest of a superblock's padding lies to its right or below, which the filter has not reached.
template <typename Pixel>
struct Unfiltered {
    const Pixel* PR_NULLABLE above[kPadding];   // each a row of the plane, from its first column
    const Pixel* PR_NULLABLE left;              // kPadding samples of each row of the superblock
};

// Copies the `width` by `height` samples of `buffer` at `x0` and `y0`, and the kPadding samples around them, to
// `padded`, in rows of kPaddedStride, reading the samples above and to the left from `unfiltered`. A sample outside the
// plane's `availableWidth` by `availableHeight` samples is kUnavailable. A row's samples copy eight at a time.
template <typename Pixel>
void padBlock(int16_t* padded, const Av1PlaneView<Pixel>& buffer, const Unfiltered<Pixel>& unfiltered, int32_t x0,
        int32_t y0, int32_t width, int32_t height, int32_t availableWidth, int32_t availableHeight) {
    // The columns of the padded row that lie within the plane, from `left` to before `right`.
    const int32_t left = max(-kPadding, -x0);
    const int32_t right = min(width + kPadding, availableWidth - x0);
    for (int32_t i = -kPadding; i < height + kPadding; ++i) {
        int16_t* row = padded + (i + kPadding) * kPaddedStride + kPadding;
        const int32_t y = y0 + i;
        if (y < 0 || y >= availableHeight) {
            for (int32_t j = -kPadding; j < width + kPadding; ++j)
                row[j] = kUnavailable;
            continue;
        }
        const Pixel* source = (i < 0 ? unfiltered.above[i + kPadding] : buffer.row(uint32_t(y))) + x0;
        for (int32_t j = -kPadding; j < left; ++j)
            row[j] = kUnavailable;
        int32_t column = left;
        for (; column + 8 <= right; column += 8)
            asSigned(loadPixels(source + column)).store(row + column);
        for (; column < right; ++column)
            row[column] = int16_t(source[column]);
        for (int32_t j = right; j < width + kPadding; ++j)
            row[j] = kUnavailable;
        if (i >= 0 && i < height) {
            const Pixel* saved = unfiltered.left + i * kPadding;
            for (int32_t j = left; j < 0; ++j)
                row[j] = int16_t(saved[j + kPadding]);
        }
    }
}

// Filters the `Width` by `Height` samples of a block from its padded samples, and writes them to `out`, in rows of
// `stride` samples (AV1 7.15.3). A vector holds a row of eight samples, or two rows of four. Each lane's terms fit in
// 16 bits: the taps sum to at most 4,000 or so at 12 bits.
//
// constrain( p - x, threshold, damping ) is min( |p - x|, threshold - (|p - x| >> shift) clamped to zero ), with the
// sign of p - x, which the lanes take as unsigned: an unavailable tap, kUnavailable, is then at least 2^15 - 4095 from
// any sample, so its term is zero; above every sample as unsigned, it is never the smallest, and below every sample as
// signed, it is never the largest. That leaves the sum, the largest and the smallest as the spec's skipping of it does.
//
// A block of one strength alone, Primary or Secondary, needs no clamp: the weights of one kind of tap sum to 12, so the
// filter moves a sample by at most 12/16 of its largest constrained difference, which no more than its difference from
// a tap, and the result lies between the smallest and the largest. It reads only that kind's taps.
template <bool Primary, bool Secondary, int32_t Width, int32_t Height, typename Pixel>
void filterBlock(Pixel* out, size_t stride, const int16_t* padded, const CdefFilter& filter) {
    static_assert(Width == 8 || Width == 4, "a vector holds a row of eight or two rows of four");
    const uint32_t taps = uint32_t(filter.primary >> filter.coeffShift) & 1;
    const uint32_t primaryShift = uint32_t(dampingShift(filter.primary, filter.damping));
    const uint32_t secondaryShift = uint32_t(dampingShift(filter.secondary, filter.damping));
    const U16x8 primary = U16x8::splat(uint16_t(filter.primary));
    const U16x8 secondary = U16x8::splat(uint16_t(filter.secondary));
    // The offsets of each tap within the padded samples, by k: the primary direction, then the secondary directions two
    // steps to either side of it.
    int32_t primaryOffsets[2];
    int32_t secondaryOffsets[2][2];
    I16x8 primaryTaps[2];
    I16x8 secondaryTaps[2];
    for (uint32_t k = 0; k < 2; ++k) {
        const int8_t* primaryDirection = kAv1CdefDirections[filter.direction][k];
        const int8_t* secondary0 = kAv1CdefDirections[(filter.direction + 2) & 7][k];
        const int8_t* secondary1 = kAv1CdefDirections[(filter.direction + 6) & 7][k];
        primaryOffsets[k] = primaryDirection[0] * kPaddedStride + primaryDirection[1];
        secondaryOffsets[k][0] = secondary0[0] * kPaddedStride + secondary0[1];
        secondaryOffsets[k][1] = secondary1[0] * kPaddedStride + secondary1[1];
        primaryTaps[k] = I16x8::splat(int16_t(kAv1CdefPriTaps[taps][k]));
        secondaryTaps[k] = I16x8::splat(int16_t(kAv1CdefSecTaps[taps][k]));
    }
    constexpr int32_t kRows = Width == 8 ? 1 : 2;
    const I16x8 zero = I16x8::splat(0);
    const I16x8 rounding = I16x8::splat(8);
    for (int32_t i = 0; i < Height; i += kRows) {
        const int16_t* row = padded + (i + kPadding) * kPaddedStride + kPadding;
        const auto load = [&](int32_t offset) PR_FORCE_INLINE_LAMBDA {
            if constexpr (Width == 8)
                return I16x8::load(row + offset);
            else
                return I16x8::loadHalves(row + offset, row + kPaddedStride + offset);
        };
        const I16x8 x = load(0);
        I16x8 sum = zero;
        I16x8 largest = x;
        U16x8 smallest = asUnsigned(x);
        const auto tap = [&](int32_t offset, I16x8 weight, U16x8 threshold, uint32_t shift) PR_FORCE_INLINE_LAMBDA {
            const I16x8 p = load(offset);
            const U16x8 magnitude = absDiff(asUnsigned(p), asUnsigned(x));
            const U16x8 value = min(magnitude, subSaturate(threshold, shiftRight(magnitude, shift)));
            sum += negateIf(lessThan(asUnsigned(p), asUnsigned(x)), asSigned(value)) * weight;
            if constexpr (Primary && Secondary) {
                largest = max(largest, p);
                smallest = min(smallest, asUnsigned(p));
            }
        };
        for (uint32_t k = 0; k < 2; ++k) {
            if constexpr (Primary) {
                tap(primaryOffsets[k], primaryTaps[k], primary, primaryShift);
                tap(-primaryOffsets[k], primaryTaps[k], primary, primaryShift);
            }
            if constexpr (Secondary) {
                for (uint32_t t = 0; t < 2; ++t) {
                    tap(secondaryOffsets[k][t], secondaryTaps[k], secondary, secondaryShift);
                    tap(-secondaryOffsets[k][t], secondaryTaps[k], secondary, secondaryShift);
                }
            }
        }
        // x + ((8 + sum - (sum < 0)) >> 4), where the mask of sum < 0 is -1.
        const I16x8 rounded = shiftRight<4>(sum + rounding + lessThan(sum, zero));
        I16x8 result = x + rounded;
        if constexpr (Primary && Secondary)
            result = clamp(result, asSigned(smallest), largest);
        Pixel* outRow = out + size_t(i) * stride;
        if constexpr (Width == 8)
            storePixels(outRow, result);
        else
            storePixelHalves(outRow, outRow + stride, result);
    }
}

// Copies the `width` by `height` samples of `buffer` at `x0` and `y0`, and the kPadding samples around them, which all
// lie within the plane, to `padded`, in rows of kPaddedStride, reading the samples above and to the left from
// `unfiltered`. A row of at least sixteen samples copies sixteen at a time, the last sixteen over those before them,
// within the row.
void padBytes(uint8_t* padded, const Av1PlaneView<uint8_t>& buffer, const Unfiltered<uint8_t>& unfiltered, int32_t x0,
        int32_t y0, int32_t width, int32_t height) {
    const int32_t count = width + 2 * kPadding;
    for (int32_t i = -kPadding; i < height + kPadding; ++i) {
        uint8_t* row = padded + (i + kPadding) * kPaddedStride;
        const uint8_t* source = (i < 0 ? unfiltered.above[i + kPadding] : buffer.row(uint32_t(y0 + i))) + x0 - kPadding;
        if (count >= 16) {
            for (int32_t j = 0; j + 16 < count; j += 16)
                U8x16::load(source + j).store(row + j);
            U8x16::load(source + count - 16).store(row + count - 16);
        } else {
            prMemCopy(row, source, size_t(count));
        }
        if (i >= 0 && i < height)
            prMemCopy(row, unfiltered.left + i * kPadding, kPadding);
    }
}

// Filters a block as filterBlock does, from padded samples of 8 bits that all lie within the plane, sixteen at a time:
// two rows of eight or four rows of four. The terms fit 8 bits: a constrained difference is at most the strength, 15,
// and the two taps of a direction's pair, which share a weight, sum to at most 30 and weigh at most 120. Their sums
// take 16 bits.
template <bool Primary, bool Secondary, int32_t Width, int32_t Height>
void filterBlockBytes(uint8_t* out, size_t stride, const uint8_t* padded, const CdefFilter& filter) {
    static_assert(Width == 8 || Width == 4, "a vector holds two rows of eight or four rows of four");
    PR_ASSERT(filter.coeffShift == 0 && filter.primary < 256 && filter.secondary < 256);
    const uint32_t taps = uint32_t(filter.primary) & 1;
    const uint32_t primaryShift = uint32_t(dampingShift(filter.primary, filter.damping));
    const uint32_t secondaryShift = uint32_t(dampingShift(filter.secondary, filter.damping));
    const U8x16 primary = U8x16::splat(uint8_t(filter.primary));
    const U8x16 secondary = U8x16::splat(uint8_t(filter.secondary));
    int32_t primaryOffsets[2];
    int32_t secondaryOffsets[2][2];
    I16x8 primaryTaps[2];
    I16x8 secondaryTaps[2];
    for (uint32_t k = 0; k < 2; ++k) {
        const int8_t* primaryDirection = kAv1CdefDirections[filter.direction][k];
        const int8_t* secondary0 = kAv1CdefDirections[(filter.direction + 2) & 7][k];
        const int8_t* secondary1 = kAv1CdefDirections[(filter.direction + 6) & 7][k];
        primaryOffsets[k] = primaryDirection[0] * kPaddedStride + primaryDirection[1];
        secondaryOffsets[k][0] = secondary0[0] * kPaddedStride + secondary0[1];
        secondaryOffsets[k][1] = secondary1[0] * kPaddedStride + secondary1[1];
        primaryTaps[k] = I16x8::splat(int16_t(kAv1CdefPriTaps[taps][k]));
        secondaryTaps[k] = I16x8::splat(int16_t(kAv1CdefSecTaps[taps][k]));
    }
    constexpr int32_t kRows = Width == 8 ? 2 : 4;
    const I16x8 zero = I16x8::splat(0);
    const I16x8 rounding = I16x8::splat(8);
    for (int32_t i = 0; i < Height; i += kRows) {
        const uint8_t* row = padded + (i + kPadding) * kPaddedStride + kPadding;
        const auto load = [&](int32_t offset) PR_FORCE_INLINE_LAMBDA {
            const uint8_t* at = row + offset;
            if constexpr (Width == 8)
                return U8x16::loadHalves(at, at + kPaddedStride);
            else
                return U8x16::loadQuarters(at, at + kPaddedStride, at + 2 * kPaddedStride, at + 3 * kPaddedStride);
        };
        const U8x16 x = load(0);
        I16x8 low = zero;
        I16x8 high = zero;
        U8x16 largest = x;
        U8x16 smallest = x;
        // The constrained difference of the tap at `offset`, with its sign.
        const auto constrained = [&](int32_t offset, U8x16 threshold, uint32_t shift) PR_FORCE_INLINE_LAMBDA {
            const U8x16 p = load(offset);
            const U8x16 magnitude = absDiff(p, x);
            const U8x16 value = min(magnitude, subSaturate(threshold, shiftRight(magnitude, shift)));
            if constexpr (Primary && Secondary) {
                largest = max(largest, p);
                smallest = min(smallest, p);
            }
            return negateIf(lessThan(p, x), asSigned(value));
        };
        const auto tapPair = [&](int32_t offset, I16x8 weight, U8x16 threshold, uint32_t shift) PR_FORCE_INLINE_LAMBDA {
            const I8x16 pair = constrained(offset, threshold, shift) + constrained(-offset, threshold, shift);
            low += pair.widenLow() * weight;
            high += pair.widenHigh() * weight;
        };
        for (uint32_t k = 0; k < 2; ++k) {
            if constexpr (Primary)
                tapPair(primaryOffsets[k], primaryTaps[k], primary, primaryShift);
            if constexpr (Secondary) {
                for (uint32_t t = 0; t < 2; ++t)
                    tapPair(secondaryOffsets[k][t], secondaryTaps[k], secondary, secondaryShift);
            }
        }
        // x + ((8 + sum - (sum < 0)) >> 4), where the mask of sum < 0 is -1.
        const auto filtered = [&](I16x8 samples, I16x8 sum) PR_FORCE_INLINE_LAMBDA {
            return samples + shiftRight<4>(sum + rounding + lessThan(sum, zero));
        };
        U8x16 result = U8x16::fromSaturated(filtered(asSigned(x.widenLow()), low), filtered(asSigned(x.widenHigh()), high));
        if constexpr (Primary && Secondary)
            result = min(max(result, smallest), largest);
        uint8_t* outRow = out + size_t(i) * stride;
        if constexpr (Width == 8)
            result.storeHalves(outRow, outRow + stride);
        else
            result.storeQuarters(outRow, outRow + stride, outRow + 2 * stride, outRow + 3 * stride);
    }
}

// The padded samples of each plane of a superblock, which a plane's first filtered block fills, so that each sample is
// copied once for the superblock's blocks rather than once for each block that reads it: of 8 bits as they are where
// the padding lies within the plane, and otherwise widened, with kUnavailable past the plane.
struct PaddedSuperblock {
    int16_t samples[3][kPaddedStride * kPaddedStride];
    uint8_t bytes[3][kPaddedStride * kPaddedStride];
    bool filled[3];
};

// The window of a superblock in one plane, and the samples of the plane that the filter may read.
struct PlaneWindow {
    int32_t x0;
    int32_t y0;
    int32_t width;
    int32_t height;
    int32_t availableWidth;
    int32_t availableHeight;
};

// Filters the `width` by `height` block of `plane` of `frame` at `x0` and `y0`, which lies within the superblock of
// `window`, in place, padding the superblock's plane first if no block has.
template <typename Pixel>
void filterPlaneBlock(Av1FrameBuffer& frame, uint32_t plane, const PlaneWindow& window,
        const Unfiltered<Pixel>& unfiltered,
        PaddedSuperblock& padded, int32_t x0, int32_t y0, int32_t width, int32_t height, const CdefFilter& filter) {
    // A block of no strength keeps its samples.
    if (filter.primary == 0 && filter.secondary == 0)
        return;
    // Samples of 8 bits filter as bytes where the superblock's padding lies within the plane.
    const bool bytes = sizeof(Pixel) == 1 && window.x0 >= kPadding && window.y0 >= kPadding &&
        window.x0 + window.width + kPadding <= window.availableWidth &&
        window.y0 + window.height + kPadding <= window.availableHeight;
    const Av1PlaneView<Pixel> destination = av1PlaneView<Pixel>(frame.planes[plane]);
    if (!padded.filled[plane]) {
        if constexpr (sizeof(Pixel) == 1) {
            if (bytes) {
                padBytes(padded.bytes[plane], destination, unfiltered, window.x0, window.y0, window.width,
                    window.height);
            }
        }
        if (!bytes) {
            padBlock(padded.samples[plane], destination, unfiltered, window.x0, window.y0, window.width,
                window.height, window.availableWidth, window.availableHeight);
        }
        padded.filled[plane] = true;
    }
    const int32_t offset = (y0 - window.y0) * kPaddedStride + (x0 - window.x0);
    Pixel* at = destination.at(uint32_t(x0), uint32_t(y0));
    const auto run = [&]<bool Primary, bool Secondary>() PR_FORCE_INLINE_LAMBDA {
        const auto sized = [&]<int32_t W, int32_t H>() PR_FORCE_INLINE_LAMBDA {
            if constexpr (sizeof(Pixel) == 1) {
                if (bytes) {
                    filterBlockBytes<Primary, Secondary, W, H>(at, destination.stride, padded.bytes[plane] + offset, filter);
                    return;
                }
            }
            filterBlock<Primary, Secondary, W, H>(at, destination.stride, padded.samples[plane] + offset, filter);
        };
        if (width == 8 && height == 8)
            sized.template operator()<8, 8>();
        else if (width == 4 && height == 4)
            sized.template operator()<4, 4>();
        else if (width == 4)
            sized.template operator()<4, 8>();
        else
            sized.template operator()<8, 4>();
    };
    if (filter.primary != 0 && filter.secondary != 0)
        run.template operator()<true, true>();
    else if (filter.primary != 0)
        run.template operator()<true, false>();
    else
        run.template operator()<false, true>();
}

// Returns true if every 4x4 block of the 8x8 block at `row` and `col` is skipped (AV1 7.15.1). MiRows and MiCols are
// even, so the 8x8 block lies within the mode info.
bool isSkipped(const Av1FrameState& state, uint32_t row, uint32_t col) {
    const Av1ModeInfo* top = state.modeInfo + size_t(row) * state.miCols + col;
    const Av1ModeInfo* bottom = top + state.miCols;
    return top[0].skip && top[1].skip && bottom[0].skip && bottom[1].skip;
}

// The unfiltered samples that CDEF in place saves of each plane (Unfiltered): two sets of kPadding rows, those above
// the current row of superblocks and those that the next row reads, and two sets of the kPadding columns of a
// superblock's rows, those to the left of the current superblock and those that the next reads.
template <typename Pixel>
struct SavedPlanes {
    Pixel* lines[3][2];         // by plane: kPadding rows of the plane's width each
    Pixel* columns[3][2];       // by plane: kPadding samples of each of a superblock's rows
    uint32_t widths[3];
};

// Saves the samples of rows `first` to `first + kPadding - 1` of `plane` to `lines`.
template <typename Pixel>
void saveRows(Pixel* lines, const Av1PlaneView<Pixel>& plane, int32_t first) {
    for (int32_t i = 0; i < kPadding; ++i) {
        if (first + i >= 0 && uint32_t(first + i) < plane.height)
            prMemCopy(lines + size_t(i) * plane.width, plane.row(uint32_t(first + i)), plane.width * sizeof(Pixel));
    }
}

// Saves the kPadding columns of `plane` from `first` of each of the `height` rows from `y0` to `columns`.
template <typename Pixel>
void saveColumns(Pixel* columns, const Av1PlaneView<Pixel>& plane, int32_t first, int32_t y0, int32_t height) {
    for (int32_t i = 0; i < height; ++i) {
        const Pixel* row = plane.row(uint32_t(y0 + i));
        for (int32_t j = 0; j < kPadding; ++j)
            columns[i * kPadding + j] = first + j >= 0 ? row[first + j] : Pixel(0);
    }
}

// Filters `frame`, whose samples are of type `Pixel`, in place, as av1Cdef does.
template <typename Pixel>
void cdef(Av1FrameBuffer& frame, const Av1FrameState& state, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color) {
    const PrAv1Cdef& cdef = header.cdef;
    const uint32_t coeffShift = color.bitDepth - 8u;
    const uint32_t subX = color.subsamplingX;
    const uint32_t subY = color.subsamplingY;
    // The samples that the filter may read: those of the frame's mode info (AV1 5.11.52, is_inside_filter_region).
    const int32_t lumaWidth = int32_t(state.miCols) * kAv1MiSize;
    const int32_t lumaHeight = int32_t(state.miRows) * kAv1MiSize;
    const uint32_t step = kAv1Num4x4BlocksWide[Av1BlockSize_8x8];
    const uint32_t size64 = kAv1Num4x4BlocksWide[Av1BlockSize_64x64];
    const uint32_t planeCount = frame.format.planeCount;
    size_t savedSamples = 0;
    for (uint32_t plane = 0; plane < planeCount; ++plane)
        savedSamples += 2 * kPadding * (size_t(frame.planes[plane].width) + 64);
    PaddedSuperblock* padded =
        static_cast<PaddedSuperblock*>(prMemoryAlloc(sizeof(PaddedSuperblock) + savedSamples * sizeof(Pixel)));
    SavedPlanes<Pixel> saved = {};
    Pixel* at = reinterpret_cast<Pixel*>(padded + 1);
    for (uint32_t plane = 0; plane < planeCount; ++plane) {
        const uint32_t width = frame.planes[plane].width;
        saved.widths[plane] = width;
        for (uint32_t k = 0; k < 2; ++k) {
            saved.lines[plane][k] = at;
            at += size_t(kPadding) * width;
            saved.columns[plane][k] = at;
            at += size_t(kPadding) * 64;
        }
    }
    for (uint32_t baseRow = 0; baseRow < state.miRows; baseRow += size64) {
        const uint32_t rowEnd = min(baseRow + size64, state.miRows);
        const uint32_t sbRow = baseRow / size64;
        // The rows that the next row of superblocks reads above it, before this row's filter writes them.
        for (uint32_t plane = 0; plane < planeCount; ++plane) {
            const uint32_t shiftY = plane == 0 ? 0 : subY;
            const int32_t end = int32_t(rowEnd * kAv1MiSize) >> shiftY;
            saveRows(saved.lines[plane][(sbRow + 1) & 1], av1PlaneView<Pixel>(frame.planes[plane]), end - kPadding);
        }
        for (uint32_t baseCol = 0; baseCol < state.miCols; baseCol += size64) {
            const uint32_t sbCol = baseCol / size64;
            const uint32_t colEnd = min(baseCol + size64, state.miCols);
            // The columns that the next superblock reads to its left, before this superblock's filter writes them.
            for (uint32_t plane = 0; plane < planeCount; ++plane) {
                const uint32_t shiftX = plane == 0 ? 0 : subX;
                const uint32_t shiftY = plane == 0 ? 0 : subY;
                const int32_t end = int32_t(colEnd * kAv1MiSize) >> shiftX;
                const int32_t top = int32_t(baseRow * kAv1MiSize) >> shiftY;
                const int32_t height = int32_t((rowEnd - baseRow) * kAv1MiSize) >> shiftY;
                saveColumns(saved.columns[plane][(sbCol + 1) & 1], av1PlaneView<Pixel>(frame.planes[plane]),
                    end - kPadding, top, height);
            }
            Unfiltered<Pixel> unfiltered[3] = {};
            for (uint32_t plane = 0; plane < planeCount; ++plane) {
                for (int32_t i = 0; i < kPadding; ++i)
                    unfiltered[plane].above[i] = saved.lines[plane][sbRow & 1] + size_t(i) * saved.widths[plane];
                unfiltered[plane].left = saved.columns[plane][sbCol & 1];
            }
            const int32_t index = state.cdefIndices[size_t(sbRow) * state.cdefCols + sbCol];
            if (index == -1)
                continue;
            const int32_t yPrimary = int32_t(cdef.yPrimaryStrengths[index]) << coeffShift;
            const int32_t ySecondary = int32_t(cdef.ySecondaryStrengths[index]) << coeffShift;
            int32_t uvPrimary = 0;
            int32_t uvSecondary = 0;
            if (color.planeCount > 1) {
                uvPrimary = int32_t(cdef.uvPrimaryStrengths[index]) << coeffShift;
                uvSecondary = int32_t(cdef.uvSecondaryStrengths[index]) << coeffShift;
            }
            const bool filtersLuma = yPrimary != 0 || ySecondary != 0;
            const bool filtersChroma = uvPrimary != 0 || uvSecondary != 0;
            if (!filtersLuma && !filtersChroma)
                continue;
            const int32_t sbX = int32_t(baseCol) * kAv1MiSize;
            const int32_t sbY = int32_t(baseRow) * kAv1MiSize;
            const int32_t sbWidth = int32_t(colEnd - baseCol) * kAv1MiSize;
            const int32_t sbHeight = int32_t(rowEnd - baseRow) * kAv1MiSize;
            const PlaneWindow windows[3] = {
                {sbX, sbY, sbWidth, sbHeight, lumaWidth, lumaHeight},
                {sbX >> subX, sbY >> subY, sbWidth >> subX, sbHeight >> subY, lumaWidth >> subX, lumaHeight >> subY},
                {sbX >> subX, sbY >> subY, sbWidth >> subX, sbHeight >> subY, lumaWidth >> subX, lumaHeight >> subY},
            };
            padded->filled[0] = padded->filled[1] = padded->filled[2] = false;
            for (uint32_t row = baseRow; row < rowEnd; row += step) {
                for (uint32_t col = baseCol; col < colEnd; col += step) {
                    if (isSkipped(state, row, col))
                        continue;
                    const int32_t x0 = int32_t(col) * kAv1MiSize;
                    const int32_t y0 = int32_t(row) * kAv1MiSize;
                    // The direction matters only to a primary filter.
                    Av1CdefDirection direction = {};
                    if (yPrimary != 0 || uvPrimary != 0) {
                        // The filter writes only the blocks before this one, so its own samples are unfiltered.
                        const Av1PlaneView<Pixel> luma = av1PlaneView<Pixel>(frame.planes[0]);
                        direction = av1CdefDirection(luma.at(uint32_t(x0), uint32_t(y0)), luma.stride, color.bitDepth);
                    }
                    if (filtersLuma) {
                        int32_t primary = yPrimary;
                        const int32_t variance = direction.variance;
                        const int32_t varianceStrength =
                            (variance >> 6) != 0 ? min(int32_t(prU64HighestBit(uint64_t(variance >> 6))), 12) : 0;
                        primary = variance != 0 ? (primary * (4 + varianceStrength) + 8) >> 4 : 0;
                        const CdefFilter filter = {
                            .primary = primary,
                            .secondary = ySecondary,
                            .damping = cdef.damping + coeffShift,
                            .direction = yPrimary != 0 ? direction.direction : 0,
                            .coeffShift = coeffShift,
                        };
                        filterPlaneBlock<Pixel>(frame, 0, windows[0], unfiltered[0], *padded, x0, y0, 8, 8, filter);
                    }
                    if (!filtersChroma)
                        continue;
                    const CdefFilter filter = {
                        .primary = uvPrimary,
                        .secondary = uvSecondary,
                        .damping = cdef.damping + coeffShift - 1,
                        .direction = uvPrimary != 0 ? kAv1CdefUvDir[subX][subY][direction.direction] : 0u,
                        .coeffShift = coeffShift,
                    };
                    const int32_t width = 8 >> subX;
                    const int32_t height = 8 >> subY;
                    for (uint32_t plane = 1; plane < color.planeCount; ++plane) {
                        filterPlaneBlock<Pixel>(frame, plane, windows[plane], unfiltered[plane], *padded, x0 >> subX,
                            y0 >> subY, width, height, filter);
                    }
                }
            }
        }
    }
    prMemoryFree(padded);
}

} // namespace

bool av1CdefIsOn(const PrAv1FrameHeader& header, uint32_t planeCount) {
    const PrAv1Cdef& cdef = header.cdef;
    for (uint32_t i = 0; i < (1u << cdef.bits); ++i) {
        if (cdef.yPrimaryStrengths[i] != 0 || cdef.ySecondaryStrengths[i] != 0)
            return true;
        if (planeCount > 1 && (cdef.uvPrimaryStrengths[i] != 0 || cdef.uvSecondaryStrengths[i] != 0))
            return true;
    }
    return false;
}

// The weights of a direction's lines, 840 over each line's samples (the specification's Div_Table), for the directions
// of 15 lines, of 11 and of 8, each padded with zeros to a multiple of 4 lines.
constexpr int32_t kLines15[16] = {840, 420, 280, 210, 168, 140, 120, 105, 120, 140, 168, 210, 280, 420, 840, 0};
constexpr int32_t kLines11[12] = {420, 210, 140, 105, 105, 105, 105, 105, 140, 210, 420, 0};
constexpr int32_t kLines8[4] = {105, 105, 105, 105};

// The partial sums of the directions whose lines run across rows, in vectors of 16-bit lanes. Each partial sum of a
// direction gathers the samples along one of its lines, and each row adds to a direction's sums as a vector at an
// offset that its index gives, which spans two of the vectors. A sample less 128 is within 8 bits, and a sum of 8 of
// them within 12 bits. Direction 4 adds rows reversed, so its sums are kept reversed, which its cost does not see;
// directions 1 and 3 add rows summed in pairs, so their sums are kept at twice the resolution, from the row's samples,
// and the pairs are summed at the end.
struct DirectionSums {
    I16x8 diagonal[2];                      // direction 0: sample (i, j) at i + j
    I16x8 antiDiagonal[2];                  // direction 4, reversed: at 7 - i + j
    I16x8 steep[2];                         // direction 5: at 3 - i / 2 + j
    I16x8 shallow[2];                       // direction 7: at i / 2 + j
    I16x8 doubled1[3];                      // direction 1: at 2i + j, a pair of which is sum i + j / 2
    I16x8 doubled3[3];                      // direction 3: at 14 - 2i + j, a pair of which is sum 3 + i - j / 2
};

// Adds `row` to `sums` at lane Offset of the vectors taken as one.
template <int32_t Offset, size_t Count>
PR_FORCE_INLINE void addAt(I16x8 (&sums)[Count], I16x8 row) {
    constexpr int32_t kVector = Offset / 8;
    constexpr int32_t kLane = Offset % 8;
    const I16x8 zero = I16x8::splat(0);
    sums[kVector] = sums[kVector] + alignLanes<8 - kLane>(zero, row);
    if constexpr (kLane != 0)
        sums[kVector + 1] = sums[kVector + 1] + alignLanes<8 - kLane>(row, zero);
}

// Adds row I of a block to the sums of each direction.
template <int32_t I>
PR_FORCE_INLINE void addRow(DirectionSums& sums, I16x8 row) {
    addAt<I>(sums.diagonal, row);
    addAt<7 - I>(sums.antiDiagonal, row);
    addAt<3 - I / 2>(sums.steep, row);
    addAt<I / 2>(sums.shallow, row);
    addAt<2 * I>(sums.doubled1, row);
    addAt<14 - 2 * I>(sums.doubled3, row);
}

template <typename Pixel>
Av1CdefDirection av1CdefDirection(const Pixel* samples, size_t stride, uint32_t bitDepth) {
    DirectionSums sums = {};
    int32_t rows[8];                        // direction 2
    I16x8 columns = I16x8::splat(0);        // direction 6
    const I16x8 bias = I16x8::splat(128);
    const auto row = [&](int32_t i) PR_FORCE_INLINE_LAMBDA {
        const I16x8 x = asSigned(shiftRight(loadPixels(samples + size_t(i) * stride), bitDepth - 8)) - bias;
        rows[i] = laneSum(x);
        columns = columns + x;
        return x;
    };
    addRow<0>(sums, row(0));
    addRow<1>(sums, row(1));
    addRow<2>(sums, row(2));
    addRow<3>(sums, row(3));
    addRow<4>(sums, row(4));
    addRow<5>(sums, row(5));
    addRow<6>(sums, row(6));
    addRow<7>(sums, row(7));
    int16_t diagonal[16];
    int16_t antiDiagonal[16];
    int16_t steep[16];
    int16_t shallow[16];
    int16_t doubled1[24];
    int16_t doubled3[24];
    for (uint32_t k = 0; k < 3; ++k) {
        if (k < 2) {
            sums.diagonal[k].store(diagonal + 8 * k);
            sums.antiDiagonal[k].store(antiDiagonal + 8 * k);
            sums.steep[k].store(steep + 8 * k);
            sums.shallow[k].store(shallow + 8 * k);
        }
        sums.doubled1[k].store(doubled1 + 8 * k);
        sums.doubled3[k].store(doubled3 + 8 * k);
    }
    // A direction's cost is the sum of its lines' squared sums, each weighted by 840 over the line's samples, in 32-bit
    // lanes, which hold it: a line of n samples, each of magnitude at most 128, has a weighted square of at most 128 *
    // 840 times its sum's magnitude, and the magnitudes of the 64 samples' sums add to at most 64 * 128. Lines of the
    // same length lie at the same distance from either end, so a direction's sums may run in either order.
    const auto weighted = [](I32x4 sums, const int32_t* weights) PR_FORCE_INLINE_LAMBDA {
        return sums * sums * I32x4::load(weights);
    };
    const auto cost15 = [&](const int16_t* sums) PR_FORCE_INLINE_LAMBDA {
        I32x4 total = weighted(I32x4::loadWidened(sums), kLines15);
        for (uint32_t k = 4; k < 16; k += 4)
            total = total + weighted(I32x4::loadWidened(sums + k), kLines15 + k);
        return laneSum(total);
    };
    const auto cost11 = [&](const int16_t* sums) PR_FORCE_INLINE_LAMBDA {
        I32x4 total = weighted(I32x4::loadWidened(sums), kLines11);
        for (uint32_t k = 4; k < 12; k += 4)
            total = total + weighted(I32x4::loadWidened(sums + k), kLines11 + k);
        return laneSum(total);
    };
    // Directions 1 and 3 sum their pairs first; direction 3's pairs run from its last line to its first.
    const auto costPairs = [&](const int16_t* doubled) PR_FORCE_INLINE_LAMBDA {
        I32x4 total = weighted(pairSums(I16x8::load(doubled)), kLines11);
        for (uint32_t k = 8; k < 24; k += 8)
            total = total + weighted(pairSums(I16x8::load(doubled + k)), kLines11 + k / 2);
        return laneSum(total);
    };
    int16_t columnSums[8];
    columns.store(columnSums);
    int32_t cost[8];
    cost[0] = cost15(diagonal);
    cost[1] = costPairs(doubled1);
    cost[2] = laneSum(weighted(I32x4::load(rows), kLines8) + weighted(I32x4::load(rows + 4), kLines8));
    cost[3] = costPairs(doubled3);
    cost[4] = cost15(antiDiagonal);
    cost[5] = cost11(steep);
    cost[6] = laneSum(weighted(I32x4::loadWidened(columnSums), kLines8) + weighted(I32x4::loadWidened(columnSums + 4), kLines8));
    cost[7] = cost11(shallow);
    int32_t bestCost = 0;
    uint32_t direction = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        if (cost[i] > bestCost) {
            bestCost = cost[i];
            direction = i;
        }
    }
    return {.direction = direction, .variance = (bestCost - cost[(direction + 4) & 7]) >> 10};
}

template Av1CdefDirection av1CdefDirection<uint8_t>(const uint8_t* samples, size_t stride, uint32_t bitDepth);
template Av1CdefDirection av1CdefDirection<uint16_t>(const uint16_t* samples, size_t stride, uint32_t bitDepth);

void av1Cdef(Av1FrameBuffer& frame, const Av1FrameState& state, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color) {
    if (frame.format.sampleBytes == 1)
        cdef<uint8_t>(frame, state, header, color);
    else
        cdef<uint16_t>(frame, state, header, color);
}

} // namespace pr_impl

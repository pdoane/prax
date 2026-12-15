// AV1's loop filter.

#include "av1/src/av1_loop_filter.h"

#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/simd.h"

namespace pr_impl {

namespace {

// The levels of the edges of a frame, and the limits of each level, which the edges of every plane share.
struct LoopFilter {
    const Av1FrameState* state;
    const PrAv1FrameHeader* header;
    uint32_t bitDepth;

    // A level's limit (AV1 7.14.4) is the level shifted right by `limitShift`, within 1 and `limitMax`.
    uint32_t limitShift;
    int16_t limitMax;

    // The level of an intra block of each segment, by plane and direction, if the frame codes no changes of the levels
    // (delta_lf_present), when they depend on nothing else; and whether the frame codes no segments either, when every
    // block's segment is 0, so that the level of each plane and direction is that of segment 0, for every block.
    bool levelsBySegment;
    bool levelsByPlane;
    uint8_t segmentLevels[3][2][kPrAv1MaxSegments];
};

// The lanes of a group of edge segments side by side along their edge, MI_SIZE lanes each, of samples of type Pixel, in
// a vector V of them: of one block, sixteen bytes, four segments, or eight 16-bit lanes, two; and of two blocks, twice
// as many. A mask of lanes, and the signed samples of the narrow filter, are the signed lanes of the samples' width.
template <typename Pixel>
using GroupLanes = SimdVector<SimdNative, Pixel>;
template <typename Pixel>
using WideGroupLanes = SimdVector<SimdNativeWide, Pixel>;
template <typename V>
using SignedLanes = SimdMask<typename V::IsaType, typename V::LaneType>;
template <typename V>
constexpr uint32_t kSegments = V::kLanes / uint32_t(kAv1MiSize);

// The parameters of a group's lanes, by segment: each segment's MI_SIZE lanes in turn. A level's limits are at most 193
// at 8 bits, at level 63 of sharpness 0, which fit a byte.
template <typename V>
struct LaneParams {
    V limit;
    V blimit;
    V thresh;
    SignedLanes<V> enabled;                         // masks of the lanes whose segment the filter changes
    SignedLanes<V> atLeast6;                        // of a filter length of at least 6
    SignedLanes<V> atLeast8;
    SignedLanes<V> is16;
};

// Returns the lanes of a group of edge segments, each of the segments' values of `small`, in its low lanes, repeated
// across its segment's MI_SIZE lanes: two rounds of zips with themselves, which work within each block, and a vector of
// two blocks the segments of its high block moved down to the low lanes of another.
template <typename V, typename Small>
PR_FORCE_INLINE V segmentLanes(Small small) {
    static_assert(kAv1MiSize == 4, "two zips repeat a lane four times");
    const auto repeat = [](Small values) PR_FORCE_INLINE_LAMBDA {
        const Small pairs = zipLow(values, values);
        return zipLow(pairs, pairs);
    };
    if constexpr (V::kBlocks == 2) {
        constexpr int32_t kBlockSegments = int32_t(kSegments<V> / 2);
        return V::fromBlocks(repeat(small), repeat(alignLanes<kBlockSegments>(small, Small::splat(0))));
    } else {
        return repeat(small);
    }
}

// The parameters of a group's lanes from the segments' levels and filter lengths, a byte each from the low byte. Each
// level's limits (AV1 7.14.4) are computed in 16-bit lanes, one a segment.
template <typename V>
LaneParams<V> laneParams(const LoopFilter& lf, uint64_t levels, uint64_t lengths) {
    using Pixel = typename V::LaneType;
    using Bytes = SimdVector<SimdNative, uint8_t>;
    using Halves = SimdVector<SimdNative, int16_t>;
    const auto bytesOf = [](uint64_t packed) PR_FORCE_INLINE_LAMBDA {
        uint8_t values[8];
        prMemCopy(values, &packed, sizeof(values));
        return Bytes::loadLow(values);
    };
    const Halves level = asSigned(bytesOf(levels).widenLow());
    const Halves length = asSigned(bytesOf(lengths).widenLow());
    const uint32_t scale = lf.bitDepth - 8;
    const Halves limit = clamp(shiftRight(level, lf.limitShift), Halves::splat(1), Halves::splat(lf.limitMax));
    const Halves blimit = shiftLeft<1>(level + Halves::splat(2)) + limit;
    const Halves thresh = shiftRight<4>(level);
    const Halves enabled = greaterThan(length, Halves::splat(0));
    const Halves atLeast6 = greaterThan(length, Halves::splat(5));
    const Halves atLeast8 = greaterThan(length, Halves::splat(7));
    const Halves is16 = equal(length, Halves::splat(16));
    // A segment's values in the lanes of its samples: of bytes, limits saturate as unsigned, within which they fit, at
    // most 193, and masks as signed, which they remain.
    const auto lanes = [&](Halves values) PR_FORCE_INLINE_LAMBDA {
        if constexpr (sizeof(Pixel) == 1)
            return segmentLanes<V>(Bytes::fromSaturated(values, values));
        else
            return segmentLanes<V>(asUnsigned(values));
    };
    const auto masks = [&](Halves values) PR_FORCE_INLINE_LAMBDA {
        using Signed = SignedLanes<V>;
        if constexpr (sizeof(Pixel) == 1)
            return segmentLanes<Signed>(SimdVector<SimdNative, int8_t>::fromSaturated(values, values));
        else
            return segmentLanes<Signed>(values);
    };
    return LaneParams<V>{
        .limit = lanes(shiftLeft(limit, scale)),
        .blimit = lanes(shiftLeft(blimit, scale)),
        .thresh = lanes(shiftLeft(thresh, scale)),
        .enabled = masks(enabled),
        .atLeast6 = masks(atLeast6),
        .atLeast8 = masks(atLeast8),
        .is16 = masks(is16),
    };
}

// Returns the mask of the lanes of `value` greater than those of `limit`.
template <typename V>
PR_FORCE_INLINE SignedLanes<V> exceeds(V value, V limit) {
    return lessThan(limit, value);
}

// Writes the low pass filter of 2^Log2Size, whose N2 taps on each side of the center weigh 2 (AV1 7.14.6.4), of the
// lanes' samples from -N to N - 1 to `out`, as `v` holds them: sample k at v[Side + k], and the samples past them
// repeat p(N) and q(N - 1). Each output's sum is the sum of the 2N + 1 samples about it and of the 2 * N2 + 1 nearest,
// so the next output's adds the samples that enter each window less those that leave it. The sums reach 16 times a
// sample, which fits 16 unsigned bits at 12 bits, and a difference that wraps on the way does not change the sum.
template <int32_t N, int32_t N2, int32_t Log2Size, typename U16, size_t Size>
PR_FORCE_INLINE void wideFilter(const U16 (&v)[Size], U16 (&out)[Size]) {
    constexpr int32_t Side = int32_t(Size / 2);
    static_assert(N + 1 <= Side, "the filter reads a sample past p(N) and q(N - 1)");
    const auto at = [&](int32_t k) PR_FORCE_INLINE_LAMBDA { return v[Side + clamp(k, -(N + 1), N)]; };
    U16 t = U16::splat(uint16_t(1 << (Log2Size - 1)));
    for (int32_t j = -N; j <= N; ++j)
        t = t + at(-N + j);
    for (int32_t j = -N2; j <= N2; ++j)
        t = t + at(-N + j);
    for (int32_t i = -N; i < N; ++i) {
        out[Side + i] = shiftRight(t, uint32_t(Log2Size));
        t = t + at(i + N + 1) - at(i - N) + at(i + N2 + 1) - at(i - N2);
    }
}

// Filters the lanes of a group of edge segments (AV1 7.14.6), reading Side samples on each side of the edge: as many as
// the group's longest filter reads. Each lane computes its masks and every filter that it may apply, and keeps the one
// that its masks choose; a lane of a shorter filter has the masks of the longer ones off, and a lane of no edge keeps
// its samples. `q0` points at the first lane's first sample past the edge, `across` is the distance from each sample to
// the next one across the edge, and `along` the distance from each lane to the next: one of them is 1.
//
// The masks are the greatest of the differences that each limit bounds. The narrow filter runs in signed lanes about
// the middle of the range, where filter4_clamp( ) clamps to a signed sample of the bit depth: for bytes, the range of
// the lanes, so each of its sums and differences saturates, and three steps that saturate as they add reach the bound
// that their sum's clamp does, since each moves the same way; for wider samples, whose sums do not saturate, a clamp. A
// lane that the narrow filter does not change has a filter of 0, which changes none of its samples. The wide filters
// run in 16-bit lanes, to which bytes widen by halves.
//
// The lanes of a horizontal edge are a row's samples. Those of a vertical edge are its rows, which load as tiles of 8
// by 8 samples, Tiles of them side by side from TileSide samples before the edge, and transpose so that each vector
// holds a column: bytes, of sixteen rows, as two tiles in the halves of the vectors. The filter's results transpose
// back and store over the tiles. A filter of 16 samples lies at least 8 samples within the plane, and a shorter one at
// least 4, as do the samples past its edge.
template <int32_t Side, typename V>
void filterLanes(typename V::LaneType* q0, ptrdiff_t across, ptrdiff_t along, const LaneParams<V>& params,
        uint32_t bitDepth) {
    using Pixel = typename V::LaneType;
    using S = SignedLanes<V>;
    using U16 = SimdVector<typename V::IsaType, uint16_t>;
    constexpr bool kBytes = sizeof(Pixel) == 1;
    constexpr int32_t Tiles = Side <= 4 ? 1 : 2;
    constexpr int32_t TileSide = 4 * Tiles;
    const auto column = [](V (&tiles)[Tiles][8], int32_t k) PR_FORCE_INLINE_LAMBDA -> V& {
        return tiles[(TileSide + k) / 8][(TileSide + k) % 8];
    };
    const auto rowAt = [&](uint32_t r, int32_t t) PR_FORCE_INLINE_LAMBDA {
        return q0 + ptrdiff_t(r) * along + 8 * t - TileSide;
    };
    PR_ASSERT(along == 1 || across == 1);
    // A vector of two blocks holds a row's samples alone, of a horizontal edge.
    PR_ASSERT(V::kBlocks == 1 || along == 1);

    // v[Side + k] holds sample k of each lane, from p(Side - 1) at k = -Side to q(Side - 1).
    V v[2 * Side];
    V tiles[Tiles][8];
    if (V::kBlocks == 2 || along == 1) {
        for (int32_t k = -Side; k < Side; ++k)
            v[Side + k] = V::load(q0 + ptrdiff_t(k) * across);
    } else if constexpr (V::kBlocks == 1) {
        for (int32_t t = 0; t < Tiles; ++t) {
            if constexpr (kBytes) {
                for (uint32_t r = 0; r < 8; ++r)
                    tiles[t][r] = V::loadHalves(rowAt(r, t), rowAt(r + 8, t));
                transposeHalves(tiles[t]);
            } else {
                for (uint32_t r = 0; r < 8; ++r)
                    tiles[t][r] = V::load(rowAt(r, t));
                transpose(tiles[t]);
            }
        }
        for (int32_t k = -Side; k < Side; ++k)
            v[Side + k] = column(tiles, k);
    }
    const auto p = [&](int32_t i) PR_FORCE_INLINE_LAMBDA { return v[Side - 1 - i]; };
    const auto q = [&](int32_t i) PR_FORCE_INLINE_LAMBDA { return v[Side + i]; };
    const auto onlyWhere = [](V value, S mask) PR_FORCE_INLINE_LAMBDA { return value & asUnsigned(mask); };

    // The masks (AV1 7.14.6.2).
    const V inner = max(absDiff(p(1), p(0)), absDiff(q(1), q(0)));
    V steps = inner;
    if constexpr (Side >= 3)
        steps = max(steps, onlyWhere(max(absDiff(p(2), p(1)), absDiff(q(2), q(1))), params.atLeast6));
    if constexpr (Side >= 4)
        steps = max(steps, onlyWhere(max(absDiff(p(3), p(2)), absDiff(q(3), q(2))), params.atLeast8));
    const V across0 = absDiff(p(0), q(0));
    const V edge = addSaturate(addSaturate(across0, across0), shiftRight<1>(absDiff(p(1), q(1))));
    const S filter = ~(exceeds(steps, params.limit) | exceeds(edge, params.blimit)) & params.enabled;
    if (!any(filter))
        return;
    const S hev = exceeds(inner, params.thresh);
    const V flatThreshold = V::splat(Pixel(1u << (bitDepth - 8)));
    S flat = S::splat(0);
    if constexpr (Side >= 3) {
        V spread = max(inner, max(absDiff(p(2), p(0)), absDiff(q(2), q(0))));
        if constexpr (Side >= 4)
            spread = max(spread, onlyWhere(max(absDiff(p(3), p(0)), absDiff(q(3), q(0))), params.atLeast8));
        flat = ~exceeds(spread, flatThreshold) & params.atLeast6 & filter;
    }
    S flat2 = S::splat(0);
    if constexpr (Side >= 7) {
        V spread = absDiff(p(4), p(0));
        for (int32_t i = 4; i < 7; ++i)
            spread = max(spread, max(absDiff(p(i), p(0)), absDiff(q(i), q(0))));
        flat2 = ~exceeds(spread, flatThreshold) & params.is16 & flat;
    }

    // The narrow filter (AV1 7.14.6.3).
    const V offset = V::splat(Pixel(0x80u << (bitDepth - 8)));
    const S low = S::splat(typename S::LaneType(-(1 << (bitDepth - 1))));
    const S high = S::splat(typename S::LaneType((1 << (bitDepth - 1)) - 1));
    const auto clamped = [&](S x) PR_FORCE_INLINE_LAMBDA {
        if constexpr (kBytes)
            return x;
        else
            return clamp(x, low, high);
    };
    const S ps1 = asSigned(p(1) - offset);
    const S ps0 = asSigned(p(0) - offset);
    const S qs0 = asSigned(q(0) - offset);
    const S qs1 = asSigned(q(1) - offset);
    const S step = subSaturate(qs0, ps0);
    S f = clamped(subSaturate(ps1, qs1)) & hev;
    f = clamped(addSaturate(addSaturate(addSaturate(f, step), step), step)) & filter & ~flat;
    const S filter1 = shiftRight<3>(clamped(addSaturate(f, S::splat(4))));
    const S filter2 = shiftRight<3>(clamped(addSaturate(f, S::splat(3))));
    const S outer = shiftRight<1>(filter1 + S::splat(1)) & ~hev;
    // The lanes' results, starting from their samples, by sample k at Side + k.
    V out[2 * Side];
    for (int32_t k = -Side; k < Side; ++k)
        out[Side + k] = v[Side + k];
    out[Side - 2] = asUnsigned(clamped(addSaturate(ps1, outer))) + offset;
    out[Side - 1] = asUnsigned(clamped(addSaturate(ps0, filter2))) + offset;
    out[Side] = asUnsigned(clamped(subSaturate(qs0, filter1))) + offset;
    out[Side + 1] = asUnsigned(clamped(subSaturate(qs1, outer))) + offset;

    // The wide filters (AV1 7.14.6.4), where the lanes are flat.
    if constexpr (Side >= 3) {
        if (any(flat)) {
            // The samples in 16-bit lanes: those of bytes by halves, low then high.
            constexpr uint32_t kHalves = kBytes ? 2 : 1;
            U16 wide[kHalves][2 * Side];
            for (int32_t k = 0; k < 2 * Side; ++k) {
                if constexpr (kBytes) {
                    wide[0][k] = v[k].widenLow();
                    wide[1][k] = v[k].widenHigh();
                } else {
                    wide[0][k] = v[k];
                }
            }
            const auto apply = [&]<int32_t N, int32_t N2, int32_t Log2Size>(S mask) PR_FORCE_INLINE_LAMBDA {
                U16 filtered[kHalves][2 * Side];
                for (uint32_t h = 0; h < kHalves; ++h)
                    wideFilter<N, N2, Log2Size>(wide[h], filtered[h]);
                for (int32_t k = -N; k < N; ++k) {
                    if constexpr (kBytes) {
                        const V samples = V::fromSaturated(asSigned(filtered[0][Side + k]), asSigned(filtered[1][Side + k]));
                        out[Side + k] = select(mask, samples, out[Side + k]);
                    } else {
                        out[Side + k] = select(mask, filtered[0][Side + k], out[Side + k]);
                    }
                }
            };
            if constexpr (Side == 3)
                apply.template operator()<2, 1, 3>(flat);
            else
                apply.template operator()<3, 0, 3>(flat);
            if constexpr (Side >= 7) {
                if (any(flat2))
                    apply.template operator()<6, 1, 4>(flat2);
            }
        }
    }

    // The samples that a filter of the group may change.
    constexpr int32_t kReach = Side == 2 ? 2 : Side - 1;
    if (V::kBlocks == 2 || along == 1) {
        for (int32_t k = -kReach; k < kReach; ++k)
            out[Side + k].store(q0 + ptrdiff_t(k) * across);
    } else if constexpr (V::kBlocks == 1) {
        for (int32_t k = -kReach; k < kReach; ++k)
            column(tiles, k) = out[Side + k];
        for (int32_t t = 0; t < Tiles; ++t) {
            if constexpr (kBytes) {
                transposeHalves(tiles[t]);
                for (uint32_t r = 0; r < 8; ++r)
                    tiles[t][r].storeHalves(rowAt(r, t), rowAt(r + 8, t));
            } else {
                transpose(tiles[t]);
                for (uint32_t r = 0; r < 8; ++r)
                    tiles[t][r].store(rowAt(r, t));
            }
        }
    }
}

// Filters a group of edge segments, reading as far from the edge as its longest filter does: their levels and their
// filter lengths (AV1 7.14.6.2), 4, 6 for chroma's wider edges, 8 or 16, or 0 for a segment that the filter does not
// change, a byte each from the low byte.
template <typename V>
void filterGroup(const LoopFilter& lf, typename V::LaneType* q0, ptrdiff_t across, ptrdiff_t along, uint64_t levels,
        uint64_t lengths) {
    const LaneParams<V> params = laneParams<V>(lf, levels, lengths);
    // The longest filter's bit is the highest of the lengths' bits: 16, 8, the 2 of a 6, or the 4 of every length.
    uint64_t bits = lengths | lengths >> 32;
    bits |= bits >> 16;
    bits |= bits >> 8;
    if ((bits & 16) != 0)
        filterLanes<7, V>(q0, across, along, params, lf.bitDepth);
    else if ((bits & 8) != 0)
        filterLanes<4, V>(q0, across, along, params, lf.bitDepth);
    else if ((bits & 2) != 0)
        filterLanes<3, V>(q0, across, along, params, lf.bitDepth);
    else
        filterLanes<2, V>(q0, across, along, params, lf.bitDepth);
}

// The edges of one plane in one direction (AV1 7.14.2): the left edges of its 4x4 blocks if `pass` is 0, and their top
// edges if it is 1, in the plane's units of 4x4 blocks.
struct PlaneEdges {
    const LoopFilter* lf;
    uint32_t plane;
    uint32_t pass;
    uint32_t subX;
    uint32_t subY;
    uint32_t cols;                          // the plane's columns of 4x4 blocks within the frame
};

// The edge segments of 16 4x4 blocks of a row of a plane, from column `col`: their filter lengths and levels.
struct EdgeRow {
    U8x16 lengths;
    U8x16 levels;
};

// Returns the edge segments of the 16 4x4 blocks of row `row` of the plane from column `col`, a multiple of 16, and the
// mask of those that the filter changes. An edge is a transform's side: a transform is aligned to its extent, so a
// block's left edge is one if its column is a multiple of its transform's width, and its top edge if its row is of its
// height. The filter's length is the shorter of the transforms' extents on the edge's two sides, at most 16 for luma
// and 8 for chroma, whose wider edges filter 6 samples. Every block's level is the plane's if the frame has one, and is
// otherwise its own, or the block's on the other side if its own is 0, which leaves no edge if that one's is too.
// Columns past the frame have no edges, nor has the plane's first, whose left edge is the frame's.
EdgeRow edgeRow(const PlaneEdges& edges, uint32_t row, uint32_t col, uint32_t& mask) {
    const LoopFilter& lf = *edges.lf;
    const Av1FrameState& state = *lf.state;
    const uint32_t pass = edges.pass;
    const bool chroma = edges.plane > 0;
    const uint8_t* extents = state.loopFilterTxExtents[edges.plane] + size_t(row) * state.miCols + col;
    const U8x16 own = U8x16::load(extents);
    const U8x16 low = U8x16::splat(15);
    alignas(16) static constexpr uint8_t kColumns[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    U8x16 extent;
    U8x16 other;
    U8x16 position;
    if (pass == 0) {
        extent = own & low;
        other = (col > 0 ? U8x16::load(extents - 1) : alignLanes<15>(U8x16::splat(0), own)) & low;
        position = U8x16::load(kColumns);
    } else {
        extent = shiftRight<4>(own);
        other = shiftRight<4>(U8x16::load(extents - state.miCols));
        position = U8x16::splat(uint8_t(row & 15));
    }
    // A transform of 2^e 4x4 blocks has its edge where the position's low e bits are zero.
    alignas(16) static constexpr uint8_t kLowBits[16] = {0, 1, 3, 7, 15};
    const U8x16 isEdge = asUnsigned(equal(position & lookup(U8x16::load(kLowBits), extent), U8x16::splat(0)));
    alignas(16) static constexpr uint8_t kLumaLengths[16] = {4, 8, 16};
    alignas(16) static constexpr uint8_t kChromaLengths[16] = {4, 6};
    const U8x16 size = min(min(extent, other), U8x16::splat(chroma ? 1 : 2));
    U8x16 lengths = lookup(U8x16::load(chroma ? kChromaLengths : kLumaLengths), size) & isEdge;
    // The columns within the frame, past the first.
    const uint32_t within = edges.cols - min(edges.cols, col);
    if (within < 16)
        lengths = lengths & asUnsigned(greaterThan(I8x16::splat(int8_t(within)), asSigned(U8x16::load(kColumns))));
    if (pass == 0 && col == 0)
        lengths = lengths & alignLanes<15>(U8x16::splat(0), U8x16::splat(0xFF));
    mask = bitMask(asUnsigned(greaterThan(asSigned(lengths), I8x16::splat(0))));
    if (lf.levelsByPlane)
        return {.lengths = lengths, .levels = U8x16::splat(lf.segmentLevels[edges.plane][pass][0])};
    // Each level from the mode info: an edge's own, or its other side's if its own is 0.
    alignas(16) uint8_t levels[16] = {};
    alignas(16) uint8_t kept[16];
    lengths.store(kept);
    const uint32_t miRow = (row << edges.subY) | edges.subY;
    const uint32_t miCol = (col << edges.subX) | edges.subX;
    const auto levelOf = [&](uint32_t r, uint32_t c) PR_FORCE_INLINE_LAMBDA {
        const size_t index = size_t(r) * state.miCols + c;
        const uint32_t segmentId = state.modeInfo[index].segmentId;
        if (lf.levelsBySegment)
            return uint32_t(lf.segmentLevels[edges.plane][pass][segmentId]);
        return av1LoopFilterLevel(*lf.header, segmentId, state.deltaLfs[index], edges.plane, pass);
    };
    for (uint32_t bits = mask; bits != 0; bits &= bits - 1) {
        const uint32_t j = prU64LowestBit(bits);
        const uint32_t r = miRow;
        const uint32_t c = miCol + (j << edges.subX);
        uint32_t level = levelOf(r, c);
        if (level == 0)
            level = pass == 0 ? levelOf(r, c - (1u << edges.subX)) : levelOf(r - (1u << edges.subY), c);
        levels[j] = uint8_t(level);
        if (level == 0) {
            kept[j] = 0;
            mask &= ~(1u << j);
        }
    }
    return {.lengths = U8x16::load(kept), .levels = U8x16::load(levels)};
}

// Filters the edges of a plane in one direction (AV1 7.14.2), a group of segments along each edge at a time: four of
// 8-bit samples, and two of wider ones. A vertical edge changes only its own rows, after the edges to its left in them,
// so groups of rows run in order, each across its columns; a horizontal edge runs after the edges above it, so the rows
// run in order, each across its columns in groups aligned to the group's width, whose samples lie within the plane,
// which extends to whole superblocks. A group runs only where an edge of its segments lies.
template <typename Pixel>
void filterPlane(const LoopFilter& lf, const Av1PlaneView<Pixel>& buffer, uint32_t plane, uint32_t pass, uint32_t subX,
        uint32_t subY) {
    constexpr uint32_t Segments = kSegments<GroupLanes<Pixel>>;
    // A horizontal edge's groups are rows of a vector of two blocks.
    constexpr uint32_t WideSegments = kSegments<WideGroupLanes<Pixel>>;
    const Av1FrameState& state = *lf.state;
    const PrAv1FrameHeader& header = *lf.header;
    if (lf.levelsByPlane && lf.segmentLevels[plane][pass][0] == 0)
        return;
    // The 4x4 blocks within the frame, in the plane's units.
    const uint32_t rowEnd = min(state.miRows, (header.frameHeight + uint32_t(kAv1MiSize) - 1) / uint32_t(kAv1MiSize));
    const uint32_t colEnd = min(state.miCols, (header.frameWidth + uint32_t(kAv1MiSize) - 1) / uint32_t(kAv1MiSize));
    const uint32_t rows = (rowEnd + (1u << subY) - 1) >> subY;
    const PlaneEdges edges = {
        .lf = &lf,
        .plane = plane,
        .pass = pass,
        .subX = subX,
        .subY = subY,
        .cols = (colEnd + (1u << subX) - 1) >> subX,
    };
    const ptrdiff_t stride = ptrdiff_t(buffer.stride);
    if (pass == 0) {
        // Each column of a group's rows packs their lengths and levels a byte a row, from the group's first.
        using Packed = Conditional<Segments == 4, uint32_t, uint16_t>;
        for (uint32_t row = 0; row < rows; row += Segments) {
            for (uint32_t col = 0; col < edges.cols; col += 16) {
                EdgeRow segments[Segments];
                uint32_t any = 0;
                for (uint32_t k = 0; k < Segments; ++k) {
                    uint32_t mask = 0;
                    if (row + k < rows) {
                        segments[k] = edgeRow(edges, row + k, col, mask);
                    } else {
                        segments[k] = {.lengths = U8x16::splat(0), .levels = U8x16::splat(0)};
                    }
                    any |= mask;
                }
                if (any == 0)
                    continue;
                alignas(16) Packed lengths[16];
                alignas(16) Packed levels[16];
                const auto pack = [&](U8x16 EdgeRow::* field, Packed* out) PR_FORCE_INLINE_LAMBDA {
                    const U8x16 pairs[2] = {
                        zipLow(segments[0].*field, segments[1].*field),
                        zipHigh(segments[0].*field, segments[1].*field),
                    };
                    if constexpr (Segments == 4) {
                        const U8x16 rest[2] = {
                            zipLow(segments[2].*field, segments[3].*field),
                            zipHigh(segments[2].*field, segments[3].*field),
                        };
                        for (uint32_t h = 0; h < 2; ++h) {
                            const U16x8 low = asUnsigned(zipLow(U16x8::fromBytes(pairs[h].bytes()),
                                U16x8::fromBytes(rest[h].bytes())));
                            const U16x8 high = asUnsigned(zipHigh(U16x8::fromBytes(pairs[h].bytes()),
                                U16x8::fromBytes(rest[h].bytes())));
                            U32x4::fromBytes(low.bytes()).store(out + 8 * h);
                            U32x4::fromBytes(high.bytes()).store(out + 8 * h + 4);
                        }
                    } else {
                        U16x8::fromBytes(pairs[0].bytes()).store(out);
                        U16x8::fromBytes(pairs[1].bytes()).store(out + 8);
                    }
                };
                pack(&EdgeRow::lengths, lengths);
                pack(&EdgeRow::levels, levels);
                for (uint32_t bits = any; bits != 0; bits &= bits - 1) {
                    const uint32_t j = prU64LowestBit(bits);
                    Pixel* q0 = buffer.at((col + j) * uint32_t(kAv1MiSize), row * uint32_t(kAv1MiSize));
                    filterGroup<GroupLanes<Pixel>>(lf, q0, 1, stride, levels[j], lengths[j]);
                }
            }
        }
        return;
    }
    // A row's groups start at multiples of their width.
    using Packed = Conditional<WideSegments == 8, uint64_t, uint32_t>;
    constexpr uint32_t kGroupMask = (1u << WideSegments) - 1;
    for (uint32_t row = 1; row < rows; ++row) {
        for (uint32_t col = 0; col < edges.cols; col += 16) {
            uint32_t mask = 0;
            const EdgeRow segments = edgeRow(edges, row, col, mask);
            if (mask == 0)
                continue;
            alignas(16) uint8_t lengths[16];
            alignas(16) uint8_t levels[16];
            segments.lengths.store(lengths);
            segments.levels.store(levels);
            for (uint32_t g = 0; g < 16; g += WideSegments) {
                if (((mask >> g) & kGroupMask) == 0)
                    continue;
                Packed groupLengths;
                Packed groupLevels;
                prMemCopy(&groupLengths, lengths + g, sizeof(Packed));
                prMemCopy(&groupLevels, levels + g, sizeof(Packed));
                Pixel* q0 = buffer.at((col + g) * uint32_t(kAv1MiSize), row * uint32_t(kAv1MiSize));
                filterGroup<WideGroupLanes<Pixel>>(lf, q0, stride, 1, groupLevels, groupLengths);
            }
        }
    }
}

} // namespace

bool av1LoopFilterIsOn(const PrAv1FrameHeader& header) {
    return header.loopFilter.levels[0] != 0 || header.loopFilter.levels[1] != 0;
}

uint32_t av1LoopFilterLevel(const PrAv1FrameHeader& header, uint32_t segmentId,
        const int8_t (&deltaLf)[kAv1FrameLfCount], uint32_t plane, uint32_t pass) {
    const PrAv1LoopFilter& params = header.loopFilter;
    const uint32_t i = plane == 0 ? pass : plane + 1;
    const int32_t delta = header.delta.lfMulti ? deltaLf[i] : deltaLf[0];
    int32_t level = clamp(delta + int32_t(params.levels[i]), 0, kAv1MaxLoopFilter);
    const uint32_t feature = uint32_t(kAv1SegLvlAltLfYV) + i;
    if (av1SegmentFeatureActive(header, segmentId, feature))
        level = clamp(level + int32_t(header.segmentation.featureData[segmentId][feature]), 0, kAv1MaxLoopFilter);
    if (params.deltaEnabled) {
        // An intra block adds its reference's delta, and no mode's.
        const int32_t shift = level >> 5;
        level = clamp(level + params.refDeltas[PrAv1RefFrame_Intra] * (1 << shift), 0, kAv1MaxLoopFilter);
    }
    return uint32_t(level);
}

Av1EdgeLimits av1EdgeLimits(uint32_t level, uint32_t sharpness, uint32_t bitDepth) {
    uint32_t shift = 0;
    if (sharpness > 4)
        shift = 2;
    else if (sharpness > 0)
        shift = 1;
    uint32_t limit = max(1u, level >> shift);
    if (sharpness > 0)
        limit = clamp(level >> shift, 1u, 9 - sharpness);
    const uint32_t blimit = 2 * (level + 2) + limit;
    const uint32_t thresh = level >> 4;
    const uint32_t scale = bitDepth - 8;
    return {
        .limit = uint16_t(limit << scale),
        .blimit = uint16_t(blimit << scale),
        .thresh = uint16_t(thresh << scale),
    };
}

template <typename Pixel>
Av1EdgeMasks av1EdgeMasks(const Pixel* samples, ptrdiff_t step, uint32_t filterSize, bool chroma,
        const Av1EdgeLimits& limits, uint32_t bitDepth) {
    // The samples on each side of the edge: p0 and q0 are the nearest to it.
    int32_t p[7] = {};
    int32_t q[7] = {};
    const uint32_t count = filterSize == 16 ? 7 : 4;
    for (uint32_t i = 0; i < count; ++i) {
        p[i] = samples[-ptrdiff_t(i + 1) * step];
        q[i] = samples[ptrdiff_t(i) * step];
    }
    uint32_t filterLen = 16;
    if (filterSize == 4)
        filterLen = 4;
    else if (chroma)
        filterLen = 6;
    else if (filterSize == 8)
        filterLen = 8;
    const int32_t limit = limits.limit;
    const int32_t thresh = limits.thresh;
    Av1EdgeMasks masks = {};
    masks.hev = abs(p[1] - p[0]) > thresh || abs(q[1] - q[0]) > thresh;
    bool mask = abs(p[1] - p[0]) > limit || abs(q[1] - q[0]) > limit ||
        abs(p[0] - q[0]) * 2 + abs(p[1] - q[1]) / 2 > int32_t(limits.blimit);
    if (filterLen >= 6)
        mask = mask || abs(p[2] - p[1]) > limit || abs(q[2] - q[1]) > limit;
    if (filterLen >= 8)
        mask = mask || abs(p[3] - p[2]) > limit || abs(q[3] - q[2]) > limit;
    masks.filter = !mask;
    const int32_t flatThreshold = 1 << (bitDepth - 8);
    if (filterSize >= 8) {
        bool notFlat = false;
        const uint32_t flatCount = filterLen >= 8 ? 4 : 3;
        for (uint32_t i = 1; i < flatCount; ++i)
            notFlat = notFlat || abs(p[i] - p[0]) > flatThreshold || abs(q[i] - q[0]) > flatThreshold;
        masks.flat = !notFlat;
    }
    if (filterSize >= 16) {
        bool notFlat = false;
        for (uint32_t i = 4; i < 7; ++i)
            notFlat = notFlat || abs(p[i] - p[0]) > flatThreshold || abs(q[i] - q[0]) > flatThreshold;
        masks.flat2 = !notFlat;
    }
    return masks;
}

void av1LoopFilter(Av1FrameBuffer& frame, const Av1FrameState& state, const PrAv1FrameHeader& header,
        const PrAv1ColorConfig& color) {
    const uint32_t sharpness = header.loopFilter.sharpness;
    LoopFilter lf = {
        .state = &state,
        .header = &header,
        .bitDepth = color.bitDepth,
        .limitShift = sharpness > 4 ? 2u : (sharpness > 0 ? 1u : 0u),
        .limitMax = int16_t(sharpness > 0 ? 9 - sharpness : kAv1MaxLoopFilter),
    };
    lf.levelsBySegment = !header.delta.lfPresent;
    lf.levelsByPlane = lf.levelsBySegment && !header.segmentation.enabled;
    if (lf.levelsBySegment) {
        const int8_t noDeltas[kAv1FrameLfCount] = {};
        for (uint32_t segment = 0; segment < uint32_t(kPrAv1MaxSegments); ++segment) {
            for (uint32_t plane = 0; plane < 3; ++plane) {
                for (uint32_t pass = 0; pass < 2; ++pass) {
                    lf.segmentLevels[plane][pass][segment] =
                        uint8_t(av1LoopFilterLevel(header, segment, noDeltas, plane, pass));
                }
            }
        }
    }
    for (uint32_t plane = 0; plane < color.planeCount; ++plane) {
        if (plane > 0 && header.loopFilter.levels[plane + 1] == 0)
            continue;
        const uint32_t subX = plane > 0 ? color.subsamplingX : 0;
        const uint32_t subY = plane > 0 ? color.subsamplingY : 0;
        for (uint32_t pass = 0; pass < 2; ++pass) {
            if (frame.format.sampleBytes == 1)
                filterPlane(lf, av1PlaneView<uint8_t>(frame.planes[plane]), plane, pass, subX, subY);
            else
                filterPlane(lf, av1PlaneView<uint16_t>(frame.planes[plane]), plane, pass, subX, subY);
        }
    }
}

template Av1EdgeMasks av1EdgeMasks<uint8_t>(const uint8_t* samples, ptrdiff_t step, uint32_t filterSize, bool chroma,
    const Av1EdgeLimits& limits, uint32_t bitDepth);
template Av1EdgeMasks av1EdgeMasks<uint16_t>(const uint16_t* samples, ptrdiff_t step, uint32_t filterSize,
    bool chroma, const Av1EdgeLimits& limits, uint32_t bitDepth);

} // namespace pr_impl

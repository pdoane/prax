// AV1's loop filter.

#include "av1/src/av1_loop_filter.h"

#include "pr/assert.h"
#include "pr/min_max.h"
#include "pr/simd.h"

namespace pr_impl {

namespace {

// The levels of the edges of a frame, and the limits of each level, which the edges of every plane share.
struct LoopFilter {
    const Av1FrameState* state;
    const Av1FrameHeader* header;
    uint32_t bitDepth;
    Av1EdgeLimits limits[kAv1MaxLoopFilter + 1];    // by level

    // The level of an intra block of each segment, by plane and direction, if the frame codes no changes of the levels
    // (delta_lf_present), when they depend on nothing else; and whether the frame codes no segments either, when every
    // block's segment is 0, so that the level of each plane and direction is that of segment 0, for every block.
    bool levelsBySegment;
    bool levelsByPlane;
    uint8_t segmentLevels[3][2][kAv1MaxSegments];
};

// One edge segment of MI_SIZE samples (AV1 7.14.2): its filter length (AV1 7.14.6.2), 4, 6 for chroma's wider edges, 8
// or 16, or 0 if it is not an edge that the filter changes, and its level.
struct EdgeSegment {
    uint32_t filterLen;
    uint32_t level;
};

// The lanes of a group of edge segments side by side along their edge, MI_SIZE lanes each, of samples of type Pixel:
// sixteen bytes, four segments, or eight 16-bit lanes, two. A mask of lanes, and the signed samples of the narrow
// filter, are the signed lanes of the samples' width.
template <typename Pixel>
using GroupLanes = SimdVector<SimdNative, Pixel>;
template <typename Pixel>
using SignedLanes = SimdMask<SimdNative, Pixel>;
template <typename Pixel>
constexpr uint32_t kSegments = GroupLanes<Pixel>::kLanes / uint32_t(kAv1MiSize);

// The parameters of a group's lanes, by segment: each segment's MI_SIZE lanes in turn. A level's limits are at most 193
// at 8 bits, at level 63 of sharpness 0, which fit a byte.
template <typename Pixel>
struct LaneParams {
    GroupLanes<Pixel> limit;
    GroupLanes<Pixel> blimit;
    GroupLanes<Pixel> thresh;
    SignedLanes<Pixel> enabled;                     // masks of the lanes whose segment the filter changes
    SignedLanes<Pixel> atLeast6;                    // of a filter length of at least 6
    SignedLanes<Pixel> atLeast8;
    SignedLanes<Pixel> is16;
};

// Each segment's values fill a vector's low lanes, one lane each, from the 8 bytes that it loads, and two rounds of
// zips with themselves repeat each across its segment's MI_SIZE lanes.
template <typename Pixel>
LaneParams<Pixel> laneParams(const LoopFilter& lf, const EdgeSegment (&segments)[kSegments<Pixel>]) {
    using V = GroupLanes<Pixel>;
    static_assert(kAv1MiSize == 4, "two zips repeat a lane four times");
    Pixel values[7][8 / sizeof(Pixel)] = {};
    for (uint32_t k = 0; k < kSegments<Pixel>; ++k) {
        const Av1EdgeLimits& limits = lf.limits[segments[k].level];
        const uint32_t filterLen = segments[k].filterLen;
        const auto maskOf = [](bool holds) { return holds ? Pixel(~Pixel(0)) : Pixel(0); };
        values[0][k] = Pixel(limits.limit);
        values[1][k] = Pixel(limits.blimit);
        values[2][k] = Pixel(limits.thresh);
        values[3][k] = maskOf(filterLen != 0);
        values[4][k] = maskOf(filterLen >= 6);
        values[5][k] = maskOf(filterLen >= 8);
        values[6][k] = maskOf(filterLen == 16);
    }
    const auto lanes = [&](uint32_t i) PR_FORCE_INLINE_LAMBDA {
        const V each = V::loadLow(values[i]);
        const V pairs = zipLow(each, each);
        return zipLow(pairs, pairs);
    };
    return LaneParams<Pixel>{
        .limit = lanes(0),
        .blimit = lanes(1),
        .thresh = lanes(2),
        .enabled = asSigned(lanes(3)),
        .atLeast6 = asSigned(lanes(4)),
        .atLeast8 = asSigned(lanes(5)),
        .is16 = asSigned(lanes(6)),
    };
}

// Returns the mask of the lanes of `value` greater than those of `limit`.
template <typename Pixel>
PR_FORCE_INLINE SignedLanes<Pixel> exceeds(GroupLanes<Pixel> value, GroupLanes<Pixel> limit) {
    return lessThan(limit, value);
}

// Writes the low pass filter of 2^Log2Size, whose N2 taps on each side of the center weigh 2 (AV1 7.14.6.4), of the
// lanes' samples from -N to N - 1 to `out`, as `v` holds them: sample k at v[Side + k], and the samples past them
// repeat p(N) and q(N - 1). Each output's sum is the sum of the 2N + 1 samples about it and of the 2 * N2 + 1 nearest,
// so the next output's adds the samples that enter each window less those that leave it. The sums reach 16 times a
// sample, which fits 16 unsigned bits at 12 bits, and a difference that wraps on the way does not change the sum.
template <int32_t N, int32_t N2, int32_t Log2Size, size_t Size>
PR_FORCE_INLINE void wideFilter(const U16x8 (&v)[Size], U16x8 (&out)[Size]) {
    constexpr int32_t Side = int32_t(Size / 2);
    static_assert(N + 1 <= Side, "the filter reads a sample past p(N) and q(N - 1)");
    const auto at = [&](int32_t k) PR_FORCE_INLINE_LAMBDA { return v[Side + clamp(k, -(N + 1), N)]; };
    U16x8 t = U16x8::splat(uint16_t(1 << (Log2Size - 1)));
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
template <int32_t Side, typename Pixel>
void filterLanes(Pixel* q0, ptrdiff_t across, ptrdiff_t along, const LaneParams<Pixel>& params, uint32_t bitDepth) {
    using V = GroupLanes<Pixel>;
    using S = SignedLanes<Pixel>;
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

    // v[Side + k] holds sample k of each lane, from p(Side - 1) at k = -Side to q(Side - 1).
    V v[2 * Side];
    V tiles[Tiles][8];
    if (along == 1) {
        for (int32_t k = -Side; k < Side; ++k)
            v[Side + k] = V::load(q0 + ptrdiff_t(k) * across);
    } else {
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
            U16x8 wide[kHalves][2 * Side];
            for (int32_t k = 0; k < 2 * Side; ++k) {
                if constexpr (kBytes) {
                    wide[0][k] = v[k].widenLow();
                    wide[1][k] = v[k].widenHigh();
                } else {
                    wide[0][k] = v[k];
                }
            }
            const auto apply = [&]<int32_t N, int32_t N2, int32_t Log2Size>(S mask) PR_FORCE_INLINE_LAMBDA {
                U16x8 filtered[kHalves][2 * Side];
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
    if (along == 1) {
        for (int32_t k = -kReach; k < kReach; ++k)
            out[Side + k].store(q0 + ptrdiff_t(k) * across);
    } else {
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

// Filters a group of edge segments, reading as far from the edge as its longest filter does.
template <typename Pixel>
void filterGroup(const LoopFilter& lf, Pixel* q0, ptrdiff_t across, ptrdiff_t along,
        const EdgeSegment (&segments)[kSegments<Pixel>]) {
    const LaneParams<Pixel> params = laneParams<Pixel>(lf, segments);
    uint32_t filterLen = 0;
    for (const EdgeSegment& segment : segments)
        filterLen = max(filterLen, segment.filterLen);
    switch (filterLen) {
        case 4:
            filterLanes<2>(q0, across, along, params, lf.bitDepth);
            break;
        case 6:
            filterLanes<3>(q0, across, along, params, lf.bitDepth);
            break;
        case 8:
            filterLanes<4>(q0, across, along, params, lf.bitDepth);
            break;
        default:
            filterLanes<7>(q0, across, along, params, lf.bitDepth);
            break;
    }
}

// The edges of one plane in one direction (AV1 7.14.2): the left edges of its 4x4 blocks if `pass` is 0, and their top
// edges if it is 1.
struct PlaneEdges {
    const LoopFilter* lf;
    uint32_t plane;
    uint32_t pass;
    uint32_t subX;
    uint32_t subY;
};

// Returns the edge segment of the 4x4 block at `row` and `col`, in mode info units, which lies within the frame, and
// sets `next` to the next column of the row whose block may have one. A transform's edges are its left and top sides,
// and a transform is aligned to its size, so a vertical edge lies only at the next transform's column, and a horizontal
// one, if the block's is not a transform's top, only past the transform's columns.
PR_FORCE_INLINE EdgeSegment edgeAt(const PlaneEdges& edges, uint32_t row, uint32_t col, uint32_t& next) {
    const LoopFilter& lf = *edges.lf;
    const Av1FrameState& state = *lf.state;
    const Av1FrameHeader& header = *lf.header;
    const uint32_t subX = edges.subX;
    const uint32_t subY = edges.subY;
    const uint32_t pass = edges.pass;
    const Av1TxSize* txSizes = state.loopFilterTxSizes[edges.plane];
    const bool chroma = edges.plane > 0;
    const uint32_t miRow = row | subY;
    const uint32_t miCol = col | subX;
    // The edge's offset from the block on its other side, in mode info units.
    const uint32_t prevRow = miRow - (pass == 1 ? 1u << subY : 0);
    const uint32_t prevCol = miCol - (pass == 0 ? 1u << subX : 0);
    // Most 4x4 blocks lie within a transform, which their own transform size says. Each extent is a power of two.
    const Av1TxSize txSize = txSizes[size_t(miRow >> subY) * state.miCols + (miCol >> subX)];
    const uint32_t txWidth = kAv1TxWidth[txSize];
    const uint32_t x = (col * uint32_t(kAv1MiSize)) >> subX;
    const uint32_t nextTransform = (((x | (txWidth - 1)) + 1) << subX) / uint32_t(kAv1MiSize);
    const uint32_t position = pass == 0 ? x : (row * uint32_t(kAv1MiSize)) >> subY;
    const uint32_t txExtent = pass == 0 ? txWidth : kAv1TxHeight[txSize];
    const bool isTxEdge = (position & (txExtent - 1)) == 0;
    next = pass == 0 || !isTxEdge ? nextTransform : col + (1u << subX);
    if (!isTxEdge)
        return {};
    const Av1TxSize prevTxSize = txSizes[size_t(prevRow >> subY) * state.miCols + (prevCol >> subX)];
    const uint32_t prevTxExtent = pass == 0 ? kAv1TxWidth[prevTxSize] : kAv1TxHeight[prevTxSize];
    // An edge within a block that is skipped is not filtered if the block is inter, which no block of a frame without
    // references is, so every transform edge is filtered.
    const auto levelOf = [&](uint32_t r, uint32_t c) PR_FORCE_INLINE_LAMBDA {
        if (lf.levelsByPlane)
            return uint32_t(lf.segmentLevels[edges.plane][pass][0]);
        const size_t index = size_t(r) * state.miCols + c;
        const uint32_t segmentId = state.modeInfo[index].segmentId;
        if (lf.levelsBySegment)
            return uint32_t(lf.segmentLevels[edges.plane][pass][segmentId]);
        return av1LoopFilterLevel(header, segmentId, state.deltaLfs[index], edges.plane, pass);
    };
    uint32_t level = levelOf(miRow, miCol);
    if (level == 0) {
        level = levelOf(prevRow, prevCol);
        if (level == 0)
            return {};
    }
    const uint32_t filterSize = min(chroma ? 8u : 16u, min(txExtent, prevTxExtent));
    uint32_t filterLen = filterSize;
    if (filterSize == 4)
        filterLen = 4;
    else if (chroma)
        filterLen = 6;
    return EdgeSegment{.filterLen = filterLen, .level = level};
}

// Filters the edges of a plane in one direction (AV1 7.14.2), a group of segments along each edge at a time: four of
// 8-bit samples, and two of wider ones. A vertical edge changes only its own rows, after the edges to its left in them,
// so groups of rows run in order, each across its columns; a horizontal edge runs after the edges above it, so the rows
// run in order, each across its columns in groups aligned to the group's width, whose samples lie within the plane,
// which extends to whole superblocks. Both read the mode info in its order.
template <typename Pixel>
void filterPlane(const LoopFilter& lf, const Av1PlaneView<Pixel>& buffer, uint32_t plane, uint32_t pass, uint32_t subX,
        uint32_t subY) {
    constexpr uint32_t Segments = kSegments<Pixel>;
    const Av1FrameState& state = *lf.state;
    const Av1FrameHeader& header = *lf.header;
    const PlaneEdges edges = {.lf = &lf, .plane = plane, .pass = pass, .subX = subX, .subY = subY};
    const ptrdiff_t stride = ptrdiff_t(buffer.stride);
    const uint32_t stepRow = 1u << subY;
    const uint32_t stepCol = 1u << subX;
    // The 4x4 blocks within the frame, in mode info units.
    const uint32_t rowEnd = min(state.miRows, (header.frameHeight + uint32_t(kAv1MiSize) - 1) / uint32_t(kAv1MiSize));
    const uint32_t colEnd = min(state.miCols, (header.frameWidth + uint32_t(kAv1MiSize) - 1) / uint32_t(kAv1MiSize));
    const auto filter = [&](uint32_t row, uint32_t col, ptrdiff_t across, ptrdiff_t along,
            const EdgeSegment (&segments)[Segments]) PR_FORCE_INLINE_LAMBDA {
        Pixel* q0 = buffer.at((col * uint32_t(kAv1MiSize)) >> subX, (row * uint32_t(kAv1MiSize)) >> subY);
        filterGroup(lf, q0, across, along, segments);
    };
    if (pass == 0) {
        for (uint32_t row = 0; row < rowEnd; row += Segments * stepRow) {
            for (uint32_t col = stepCol; col < colEnd;) {
                EdgeSegment segments[Segments] = {};
                uint32_t next = colEnd;
                bool any = false;
                for (uint32_t k = 0; k < Segments && row + k * stepRow < rowEnd; ++k) {
                    uint32_t segmentNext = colEnd;
                    segments[k] = edgeAt(edges, row + k * stepRow, col, segmentNext);
                    next = min(next, segmentNext);
                    any |= segments[k].filterLen != 0;
                }
                if (any)
                    filter(row, col, 1, stride, segments);
                col = next;
            }
        }
        return;
    }
    // A row's groups start at multiples of their width, and each next group at the one that holds the next column of
    // the row whose block may have an edge.
    const uint32_t groupWidth = Segments * stepCol;
    for (uint32_t row = stepRow; row < rowEnd; row += stepRow) {
        uint32_t next = 0;
        for (uint32_t col = 0; col < colEnd; col = max(col + groupWidth, next & ~(groupWidth - 1))) {
            EdgeSegment segments[Segments] = {};
            bool any = false;
            for (uint32_t k = 0; k < Segments; ++k) {
                const uint32_t at = col + k * stepCol;
                if (at >= colEnd)
                    break;
                if (at < next)
                    continue;
                segments[k] = edgeAt(edges, row, at, next);
                any |= segments[k].filterLen != 0;
            }
            if (any)
                filter(row, col, stride, 1, segments);
        }
    }
}

} // namespace

bool av1LoopFilterIsOn(const Av1FrameHeader& header) {
    return header.loopFilter.levels[0] != 0 || header.loopFilter.levels[1] != 0;
}

uint32_t av1LoopFilterLevel(const Av1FrameHeader& header, uint32_t segmentId, const int8_t (&deltaLf)[kAv1FrameLfCount],
        uint32_t plane, uint32_t pass) {
    const Av1LoopFilterParams& params = header.loopFilter;
    const uint32_t i = plane == 0 ? pass : plane + 1;
    const int32_t delta = header.delta.lfMulti ? deltaLf[i] : deltaLf[0];
    int32_t level = clamp(delta + int32_t(params.levels[i]), 0, kAv1MaxLoopFilter);
    const uint32_t feature = uint32_t(kAv1SegLvlAltLfYV) + i;
    if (av1SegmentFeatureActive(header, segmentId, feature))
        level = clamp(level + int32_t(header.segmentation.featureData[segmentId][feature]), 0, kAv1MaxLoopFilter);
    if (params.deltaEnabled) {
        // An intra block adds its reference's delta, and no mode's.
        const int32_t shift = level >> 5;
        level = clamp(level + params.refDeltas[Av1RefFrame_Intra] * (1 << shift), 0, kAv1MaxLoopFilter);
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

void av1LoopFilter(Av1Frame& frame, const Av1FrameState& state, const Av1FrameHeader& header, const Av1ColorConfig& color) {
    LoopFilter lf = {.state = &state, .header = &header, .bitDepth = color.bitDepth};
    for (uint32_t level = 0; level <= uint32_t(kAv1MaxLoopFilter); ++level)
        lf.limits[level] = av1EdgeLimits(level, header.loopFilter.sharpness, color.bitDepth);
    lf.levelsBySegment = !header.delta.lfPresent;
    lf.levelsByPlane = lf.levelsBySegment && !header.segmentation.enabled;
    if (lf.levelsBySegment) {
        const int8_t noDeltas[kAv1FrameLfCount] = {};
        for (uint32_t segment = 0; segment < uint32_t(kAv1MaxSegments); ++segment) {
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
        for (uint32_t pass = 0; pass < 2; ++pass)
            if (frame.format.sampleBytes == 1)
                filterPlane(lf, av1PlaneView<uint8_t>(frame.planes[plane]), plane, pass, subX, subY);
        else
            filterPlane(lf, av1PlaneView<uint16_t>(frame.planes[plane]), plane, pass, subX, subY);
    }
}

template Av1EdgeMasks av1EdgeMasks<uint8_t>(const uint8_t* samples, ptrdiff_t step, uint32_t filterSize, bool chroma,
    const Av1EdgeLimits& limits, uint32_t bitDepth);
template Av1EdgeMasks av1EdgeMasks<uint16_t>(const uint16_t* samples, ptrdiff_t step, uint32_t filterSize,
    bool chroma, const Av1EdgeLimits& limits, uint32_t bitDepth);

} // namespace pr_impl

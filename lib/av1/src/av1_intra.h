// AV1's intra prediction from an area's edges (AV1 7.11.2.2 to 7.11.2.12): the prediction of an area of up to 64x64
// samples from the reconstructed samples above it and to its left, which the caller reads from the frame.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The index of AboveRow[ 0 ] and LeftCol[ 0 ] in the arrays of Av1IntraEdges. The edge upsample process writes from
// index -2.
constexpr uint32_t kAv1IntraEdgeOrigin = 16;

// The entries of each array of Av1IntraEdges: the origin, then the w + h samples of an area of up to 64x64 samples.
constexpr uint32_t kAv1IntraEdgeCapacity = kAv1IntraEdgeOrigin + 2 * 64;

// The samples of the row above an area and of the column to its left (AboveRow and LeftCol, AV1 7.11.2), from index -1
// to w + h - 1, as the intra prediction process derives them from the frame. Each holds samples of the frame's bit
// depth. A directional prediction filters and upsamples them in place.
struct Av1IntraEdges {
    uint16_t above[kAv1IntraEdgeCapacity];  // AboveRow[ i ] at above[ kAv1IntraEdgeOrigin + i ]
    uint16_t left[kAv1IntraEdgeCapacity];   // LeftCol[ i ] at left[ kAv1IntraEdgeOrigin + i ]
};

// How an area of 2^log2Width by 2^log2Height samples is predicted from its edges.
struct Av1IntraPredictor {
    Av1PredictionMode mode;                 // an intra mode, other than UV_CFL_PRED
    int8_t angleDelta;                      // in steps of ANGLE_STEP degrees
    bool useFilterIntra;                    // the recursive intra prediction process, with filterIntraMode
    Av1FilterIntraMode filterIntraMode;
    uint8_t log2Width;
    uint8_t log2Height;
    uint8_t bitDepth;
    bool haveLeft;
    bool haveAbove;

    // The edge processes of a directional prediction (AV1 7.11.2.4): whether they run (enable_intra_edge_filter), the
    // filter type (AV1 7.11.2.8), and how many samples of the row above and of the column to the left lie within the
    // plane's mode info area, from the area's first (maxX - x + 1 and maxY - y + 1).
    bool edgeFilter;
    bool smoothNeighbor;
    uint32_t aboveExtent;
    uint32_t leftExtent;
};

// Returns is_directional_mode (AV1 5.11.44).
inline bool av1IsDirectionalMode(Av1PredictionMode mode) {
    return mode >= Av1PredictionMode_V && mode <= Av1PredictionMode_D67;
}

// The samples of AboveRow and of LeftCol from index 0 that a prediction reads, besides index -1.
struct Av1IntraEdgeCounts {
    uint32_t above;
    uint32_t left;
};

// Returns the samples of each edge that the prediction of `predictor` reads: the area's width of AboveRow and its
// height of LeftCol, but w + h of the row above where a directional angle reads past the area's top right, and of the
// column to the left where it reads past its bottom left or, between 90 and 180 degrees, may read ahead of the samples
// that it keeps.
inline Av1IntraEdgeCounts av1IntraEdgeCounts(const Av1IntraPredictor& predictor) {
    const uint32_t w = 1u << predictor.log2Width;
    const uint32_t h = 1u << predictor.log2Height;
    Av1IntraEdgeCounts counts = {.above = w, .left = h};
    if (!predictor.useFilterIntra && av1IsDirectionalMode(predictor.mode)) {
        const int32_t angle = kAv1ModeToAngle[predictor.mode] + predictor.angleDelta * kAv1AngleStep;
        if (angle < 90)
            counts.above = w + h;
        else if (angle > 90 && angle != 180)
            counts.left = w + h;
    }
    return counts;
}

// Writes the prediction of the area to `out`, in rows of `stride` samples of type `Pixel`, uint8_t or uint16_t (AV1
// 7.11.2). It may modify `edges`.
template <typename Pixel>
void av1IntraPredict(Av1IntraEdges& edges, const Av1IntraPredictor& predictor, Pixel* PR_NONNULL out, size_t stride);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

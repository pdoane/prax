// AV1's loop filter (AV1 7.14): the deblocking of the edges of a frame's transform blocks, which filters CurrFrame in
// place.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_sequence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The strength of the filter across one edge (AV1 7.14.4), scaled to the frame's bit depth.
struct Av1EdgeLimits {
    uint16_t limit;
    uint16_t blimit;
    uint16_t thresh;
};

// The masks of the samples across an edge (AV1 7.14.6.2), which choose the filter that applies there.
struct Av1EdgeMasks {
    bool hev;                           // hevMask
    bool filter;                        // filterMask
    bool flat;                          // flatMask, if filterSize is at least 8
    bool flat2;                         // flatMask2, if filterSize is 16
};

// Returns true if the frame's loop filter runs (AV1 7.4): it has a level for luma's vertical or horizontal edges.
bool av1LoopFilterIsOn(const PrAv1FrameHeader& header);

// Returns the level of the filter of a block of `segmentId` and `deltaLf`, its DeltaLFs, across the edges of `plane` in
// the direction of `pass`, 0 for vertical edges and 1 for horizontal ones (AV1 7.14.4, 7.14.5). Every block of a frame
// without references is intra.
uint32_t av1LoopFilterLevel(const PrAv1FrameHeader& header, uint32_t segmentId,
    const int8_t (&deltaLf)[kAv1FrameLfCount], uint32_t plane, uint32_t pass);

// Returns the limits of a filter at `level` of `sharpness`, for samples of `bitDepth` (AV1 7.14.4).
Av1EdgeLimits av1EdgeLimits(uint32_t level, uint32_t sharpness, uint32_t bitDepth);

// Returns the masks of the samples across an edge (AV1 7.14.6.2). `samples`, of type uint8_t or uint16_t, points at q0,
// the first sample past the edge, and `step` is the distance from each sample to the next one across the edge.
// `filterSize` is 4, 8 or 16, and `chroma` selects the shorter filter of a chroma plane.
template <typename Pixel>
Av1EdgeMasks av1EdgeMasks(const Pixel* PR_NONNULL samples, ptrdiff_t step, uint32_t filterSize, bool chroma,
    const Av1EdgeLimits& limits, uint32_t bitDepth);

// Filters the edges of `frame`, which is CurrFrame, in place (AV1 7.14.1): each plane's vertical edges, then its
// horizontal edges. The caller runs it only if av1LoopFilterIsOn.
void av1LoopFilter(Av1FrameBuffer& frame, const Av1FrameState& state, const PrAv1FrameHeader& header,
    const PrAv1ColorConfig& color);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

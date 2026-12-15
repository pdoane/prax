// AV1's constrained directional enhancement filter (AV1 7.15): the deringing of each 8x8 block of a frame along the
// direction that its luma samples show, which writes CdefFrame from the loop filtered CurrFrame.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_sequence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The direction of an 8x8 block of luma samples, and how strongly the block shows it (AV1 7.15.2).
struct Av1CdefDirection {
    uint32_t direction;                 // yDir: 0 to 7
    int32_t variance;                   // var
};

// Returns true if CDEF changes a frame of `header` with `planeCount` planes: some preset has a strength that is not
// zero (AV1 7.15.1). Otherwise CdefFrame is CurrFrame.
bool av1CdefIsOn(const PrAv1FrameHeader& header, uint32_t planeCount);

// Returns the direction of the 8x8 block of luma samples of `bitDepth` at `samples`, in rows of `stride` samples (AV1
// 7.15.2).
template <typename Pixel>
Av1CdefDirection av1CdefDirection(const Pixel* PR_NONNULL samples, size_t stride, uint32_t bitDepth);

// Filters `frame`, which is CurrFrame after the loop filter, in place into CdefFrame (AV1 7.15). The filter of each
// block reads only samples that the filter has not yet written, as the spec's separate frames give them. The caller
// runs it only if av1CdefIsOn.
void av1Cdef(Av1FrameBuffer& frame, const Av1FrameState& state, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

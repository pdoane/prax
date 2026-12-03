// AV1's loop restoration (AV1 7.17): the Wiener filter or self-guided filter of each loop restoration unit, which
// writes LrFrame from UpscaledCdefFrame.
//
// The filters run in stripes 64 luma rows high, offset 8 rows upward. Within its stripe a filter reads
// UpscaledCdefFrame, and above and below the stripe it reads up to two rows of UpscaledCurrFrame, the frame before
// CDEF. The filters read nothing else of UpscaledCurrFrame, so the stage keeps only those rows, four at each boundary
// between stripes. av1RestorationSaveBoundaries copies them from CurrFrame, or upscales them if the frame uses
// superres.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_sequence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The largest block of samples that the stage filters at once: the rows of a stripe, and the columns of a tile of a
// loop restoration unit.
constexpr int32_t kAv1RestorationTileMax = 64;

// The samples that a filter reads past each side of the block that it filters.
constexpr int32_t kAv1RestorationBorder = 3;

// The extent of the samples that the filters read for a block of kAv1RestorationTileMax samples.
constexpr int32_t kAv1RestorationWindowMax = kAv1RestorationTileMax + 2 * kAv1RestorationBorder;

// The samples that a block's filters read and write, which the stage reuses from one block to the next.
struct Av1RestorationScratch {
    // The source samples of the block and its border, each as the get source sample process gives it (AV1 7.17.6).
    uint16_t window[kAv1RestorationWindowMax][kAv1RestorationWindowMax];

    // The Wiener filter's horizontal pass (intermediate).
    int16_t intermediate[kAv1RestorationWindowMax][kAv1RestorationTileMax];

    // The A and B of each of the self-guided filter's box filters, by pass, of the block and one sample around it (AV1
    // 7.17.3).
    int32_t a[2][kAv1RestorationTileMax + 2][kAv1RestorationTileMax + 2];
    int32_t b[2][kAv1RestorationTileMax + 2][kAv1RestorationTileMax + 2];
};

// Returns the number of rows of `boundaries` that av1RestorationSaveBoundaries writes for a frame of `header`: four for
// each stripe after the first that starts within the frame.
uint32_t av1RestorationBoundaryRows(const Av1FrameHeader& header);

// Writes the rows of UpscaledCurrFrame that the filters read at the boundaries between stripes to `boundaries`, from
// `deblocked`, which is CurrFrame after the loop filter. `boundaries` holds av1RestorationBoundaryRows rows of each
// plane, at the frame's upscaled width. If the frame uses superres, the rows are upscaled (AV1 7.16).
void av1RestorationSaveBoundaries(Av1Frame& boundaries, const Av1Frame& deblocked, const Av1FrameHeader& header,
    const Av1ColorConfig& color);

// Restores `frame`, which is UpscaledCdefFrame, in place into LrFrame, at the frame's upscaled width (AV1 7.17). Each
// block's filter reads only samples that the stage has not yet written, as the spec's separate frames give them.
// `boundaries` holds the rows that av1RestorationSaveBoundaries wrote. The caller runs it only if the frame uses loop
// restoration.
void av1Restoration(Av1Frame& frame, const Av1Frame& boundaries, const Av1FrameState& state,
    const Av1FrameHeader& header, const Av1ColorConfig& color, Av1RestorationScratch& scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

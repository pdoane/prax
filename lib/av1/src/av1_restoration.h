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

// The columns of a row of the window, past its extent to a multiple of 16, which vectors of sixteen read whole.
constexpr int32_t kAv1RestorationWindowStride = 80;

// The columns of a row of a box filter's A and B: those of the block and one sample around it, to a multiple of 8.
constexpr int32_t kAv1RestorationBoxStride = 72;

// The widest span of a loop restoration unit's columns: one and a half of the largest unit's, the last unit of a row,
// which a Wiener filter filters at once.
constexpr int32_t kAv1RestorationSpanMax = 384;

// The samples that a block's filters read and write, which the stage reuses from one block to the next.
struct Av1RestorationScratch {
    // The source samples of the block and its border, each as the get source sample process gives it (AV1 7.17.6). The
    // columns past them are any values.
    uint16_t window[kAv1RestorationWindowMax][kAv1RestorationWindowStride];

    // The Wiener filter of a unit's span: the source samples of a row of it and its border, in samples of the frame's
    // type, with room past them for a last vector's taps; and the horizontal pass of its last 8 rows, each at row
    // number modulo 8, to a multiple of 16 columns.
    uint16_t line[kAv1RestorationSpanMax + 2 * kAv1RestorationBorder + 32];
    int16_t rows[8][kAv1RestorationSpanMax];

    // The A and B of the self-guided filter's box filters (AV1 7.17.3), of each box row weighted along it as the filter
    // weighs them about each column of the block: the first filter's of box row -1 and each odd row by 5, 6 and 5, and
    // the second's of each row from -1 by 3, 4 and 3 and by 4, 4 and 4.
    int32_t a565[kAv1RestorationTileMax / 2 + 1][kAv1RestorationTileMax];
    int32_t b565[kAv1RestorationTileMax / 2 + 1][kAv1RestorationTileMax];
    int32_t a343[kAv1RestorationTileMax + 2][kAv1RestorationTileMax];
    int32_t b343[kAv1RestorationTileMax + 2][kAv1RestorationTileMax];
    int32_t a444[kAv1RestorationTileMax + 2][kAv1RestorationTileMax];
    int32_t b444[kAv1RestorationTileMax + 2][kAv1RestorationTileMax];
};

// Returns the number of rows of `boundaries` that av1RestorationSaveBoundaries writes for a frame of `header`: four for
// each stripe after the first that starts within the frame.
uint32_t av1RestorationBoundaryRows(const PrAv1FrameHeader& header);

// Writes the rows of UpscaledCurrFrame that the filters read at the boundaries between stripes to `boundaries`, from
// `deblocked`, which is CurrFrame after the loop filter. `boundaries` holds av1RestorationBoundaryRows rows of each
// plane, at the frame's upscaled width. If the frame uses superres, the rows are upscaled (AV1 7.16).
void av1RestorationSaveBoundaries(Av1FrameBuffer& boundaries, const Av1FrameBuffer& deblocked, const PrAv1FrameHeader& header,
    const PrAv1ColorConfig& color);

// Restores `frame`, which is UpscaledCdefFrame, in place into LrFrame, at the frame's upscaled width (AV1 7.17). Each
// block's filter reads only samples that the stage has not yet written, as the spec's separate frames give them.
// `boundaries` holds the rows that av1RestorationSaveBoundaries wrote. The caller runs it only if the frame uses loop
// restoration.
void av1Restoration(Av1FrameBuffer& frame, const Av1FrameBuffer& boundaries, const Av1FrameState& state,
    const PrAv1FrameHeader& header, const PrAv1ColorConfig& color, Av1RestorationScratch& scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

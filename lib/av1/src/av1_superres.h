// AV1's superres upscaling (AV1 7.16): the horizontal upscaling of a frame that is coded at FrameWidth to
// UpscaledWidth, which writes UpscaledCdefFrame from CdefFrame.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_sequence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The upscaling of the rows of one plane (AV1 7.16). Upscaled sample x filters the source samples around position
// (initialSubpelX + x * stepX) / (1 << SUPERRES_SCALE_BITS) - 1, and a source position past the plane's mode info is
// clamped to it.
struct Av1SuperresPlane {
    int32_t initialSubpelX;             // initialSubpelX
    int32_t stepX;                      // stepX
    uint32_t width;                     // upscaledPlaneW
    int32_t maxX;                       // maxX: the last source column that the filter reads
};

// Returns the upscaling of the rows of a plane subsampled by `subX` of a frame of `header`, which uses superres.
Av1SuperresPlane av1SuperresPlane(const PrAv1FrameHeader& header, uint32_t subX);

// Writes the upscaling of `row`, a row of source samples, to the `plane.width` samples of `out`. Samples are of type
// `Pixel`, uint8_t or uint16_t, and of `bitDepth` bits.
template <typename Pixel>
void av1SuperresUpscaleRow(Pixel* PR_NONNULL out, const Pixel* PR_NONNULL row, const Av1SuperresPlane& plane, uint32_t bitDepth);

// Writes the upscaling of `frame`, which is CdefFrame, to `out`, which is UpscaledCdefFrame and holds the frame at its
// upscaled width (AV1 7.16). The caller runs it only if the frame uses superres.
void av1Superres(Av1FrameBuffer& out, const Av1FrameBuffer& frame, const PrAv1FrameHeader& header,
    const PrAv1ColorConfig& color);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

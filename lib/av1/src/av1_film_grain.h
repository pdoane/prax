// AV1's film grain synthesis (AV1 7.18.3): the noise that the output process adds to the picture that a frame shows,
// from the grain parameters of its header.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_sequence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The extent of the luma grain template, and of a chroma template that is not subsampled (AV1 7.18.3.3).
constexpr int32_t kAv1GrainWidth = 82;
constexpr int32_t kAv1GrainHeight = 73;

// The most blocks of 32 luma columns that a row of a frame holds, at the widest frame that a header can code.
constexpr int32_t kAv1GrainBlocksMax = ((1 << 16) / 2 + 15) / 16;

// The grain of a frame, which the stage reuses from one frame to the next.
struct Av1FilmGrainScratch {
    // The grain templates by plane: LumaGrain, CbGrain and CrGrain (AV1 7.18.3.3).
    int16_t grain[3][kAv1GrainHeight][kAv1GrainWidth];

    // The scaling function of each plane, by sample value at 8 bits (ScalingLut, AV1 7.18.3.4).
    uint8_t scaling[3][256];

    // The scaling of each plane by sample value at the frame's bit depth (scale_lut, AV1 7.18.3.5), shifted left by 15
    // less ScalingShift, the factor that multiplies the noise.
    int16_t factors[3][1 << 12];

    // The random offsets into the templates of each block of 32 luma columns: those of the stripe that the stage
    // blends, then those of the stripe above it, by block.
    uint8_t offsets[2][kAv1GrainBlocksMax];
};

// Returns true if film grain synthesis applies to some plane of a frame of `header` and `color` (AV1 7.18.3.5). A plane
// that it applies to takes noise and is clipped to the range that the parameters give, even if its scaling is zero.
bool av1FilmGrainIsOn(const PrAv1FrameHeader& header, const PrAv1ColorConfig& color);

// Adds film grain to `frame`, the frame that the decoder shows, in place, at the frame's upscaled width (AV1 7.18.3).
// The caller runs it only if av1FilmGrainIsOn.
void av1FilmGrain(Av1FrameBuffer& frame, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color,
    Av1FilmGrainScratch& scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

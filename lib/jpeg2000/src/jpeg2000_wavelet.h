// JPEG 2000's inverse discrete wavelet transform (T.800, Annex F): the reversible 5/3 filter on integers and the
// irreversible 9/7 filter on floats, one decomposition level at a time.

#pragma once

#include "pr/base.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A resolution level's samples, of which a level of the transform makes the next: `width` by `height` samples, each row
// `stride` after the one before, whose first sample is at (`x`, `y`) of the tile-component's grid at that resolution.
// Its subbands lie as they decode: the lower resolution's, `lowWidth` by `lowHeight`, at the top left, the horizontally
// high-pass to its right, the vertically high-pass below it, and the high-pass of both to the bottom right.
struct Jpeg2000WaveletLevel {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t lowWidth;
    uint32_t lowHeight;
    size_t stride;
};

// The space that the transform works in, which a decoder keeps from one level to the next.
struct Jpeg2000WaveletScratch {
    RawArray<float> samples;
};

// Frees what the scratch holds.
void jpeg2000WaveletScratchReset(Jpeg2000WaveletScratch& scratch);

// Makes a level's samples from its subbands in place with the 5/3 filter (T.800, F.3.8.1).
void jpeg2000WaveletReversible(Jpeg2000WaveletScratch& scratch, const Jpeg2000WaveletLevel& level, int32_t* samples);

// Makes a level's samples from its subbands in place with the 9/7 filter (T.800, F.3.8.2).
void jpeg2000WaveletIrreversible(Jpeg2000WaveletScratch& scratch, const Jpeg2000WaveletLevel& level, float* samples);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// JPEG 2000's code-blocks: the coefficient bit modeling of T.800, Annex D, which codes a code-block's coefficients bit
// plane by bit plane in three passes each, with the MQ coder or raw.

#pragma once

#include "pr/base.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "jpeg2000/src/jpeg2000_codestream.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The subbands of a resolution (T.800, B.5): horizontally low or high pass, then vertically.
enum {
    Jpeg2000Band_Ll,
    Jpeg2000Band_Hl,
    Jpeg2000Band_Lh,
    Jpeg2000Band_Hh,
};
typedef uint8_t Jpeg2000Band;

// The most passes of a code-block: three for each bit plane of the most, less the first two (T.800, B.10.7).
constexpr uint32_t kJpeg2000MaxPasses = 3 * 38 - 2;

// The most bit planes that a code-block's coefficients, region of interest's shift included, may decode in.
constexpr uint32_t kJpeg2000MaxBlockPlanes = 30;

// A codeword segment of a code-block: its bytes, which follow those of the segments before it, and its passes.
struct Jpeg2000Segment {
    uint32_t bytes;
    uint32_t passes;
};

// What a code-block's coding is: its extent, at most 4096 coefficients, its style and subband, the bit planes of its
// magnitudes that are coded, those that the region of interest's shift adds included, and that shift (T.800, Annex H).
struct Jpeg2000BlockParams {
    uint32_t width;
    uint32_t height;
    Jpeg2000BlockStyle style;
    Jpeg2000Band band;
    uint32_t planes;
    uint32_t roiShift;
};

// The state that decoding a code-block uses, which a decoder keeps from one code-block to the next.
struct Jpeg2000BlockScratch {
    RawArray<uint16_t> flags;
};

// Frees what the scratch holds.
void jpeg2000BlockScratchReset(Jpeg2000BlockScratch& scratch);

// Decodes the coefficients of a code-block from the segments `segments`, whose bytes `data` holds, into `out`, `width`
// to a row. A coefficient is twice its magnitude, with the half that its undecoded bit planes leave as the middle of
// their range, signed: 2|q| + 1 when every bit plane decoded. Coefficients of the region of interest's background are
// shifted down. Returns NotSupported for more bit planes than the decoder holds.
PrStatus jpeg2000BlockDecode(Jpeg2000BlockScratch& scratch, const Jpeg2000BlockParams& params,
    const uint8_t* PR_NULLABLE data, const Jpeg2000Segment* PR_NULLABLE segments, uint32_t segmentCount, int32_t* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

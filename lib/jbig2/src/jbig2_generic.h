// JBIG2's generic regions, coded arithmetically or as MMR (T.88, 6.2), and its refinements (6.3).

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/coding_mq.h"
#include "pr/status.h"

#include "jbig2/src/jbig2_bitmap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The contexts of the generic region decoding procedure, enough for any template.
constexpr uint32_t kJbig2GenericContexts = 1 << 16;

// The parameters of a generic region's decoding (T.88, Table 2): the template and its adaptive pixels, as (x, y) pairs,
// typical prediction, and the bitmap of the pixels to skip, which are white, or null.
struct Jbig2GenericParams {
    uint8_t templateIndex;
    bool typicalPrediction;
    int16_t adaptive[8];        // wider than a segment codes them, for the patterns of a pattern dictionary
    const Jbig2Bitmap* PR_NULLABLE skip;
};

// Decodes `out`'s pixels, which are white, with the arithmetic decoding procedure (T.88, 6.2.5) and `contexts`, of
// kJbig2GenericContexts.
void jbig2GenericDecode(PrCodingMqDecoder& decoder, PrCodingMqContext* contexts, const Jbig2GenericParams& params,
    Jbig2Bitmap& out);

// Decodes `out`'s pixels with MMR (T.88, 6.2.6) from `data`, and sets `*used` to the bytes that the rows and their
// end-of-block code take. Returns Truncated or InvalidData for data that ends early or is damaged, whose rows below are
// white.
PrStatus jbig2GenericDecodeMmr(PrByteView data, Jbig2Bitmap& out, size_t* used);

// The contexts of the refinement decoding procedure, enough for either template.
constexpr uint32_t kJbig2RefinementContexts = 1 << 13;

// The parameters of a refinement's decoding (T.88, Table 6): the template, its adaptive pixels, the reference and its
// offset, and typical prediction.
struct Jbig2RefinementParams {
    const Jbig2Bitmap* reference;
    int32_t referenceDx;
    int32_t referenceDy;
    uint8_t templateIndex;
    bool typicalPrediction;
    int8_t adaptive[4];
};

// Decodes `out`'s pixels, which are white, with the refinement decoding procedure (T.88, 6.3.5) and `contexts`, of
// kJbig2RefinementContexts.
void jbig2RefinementDecode(PrCodingMqDecoder& decoder, PrCodingMqContext* contexts, const Jbig2RefinementParams& params,
    Jbig2Bitmap& out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// JBIG2's pattern dictionaries (T.88, 6.7 and 7.4.4) and halftone regions (6.6 and 7.4.5), which render a gray-scale
// image with their patterns.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "jbig2/src/jbig2_bitmap.h"
#include "jbig2/src/jbig2_huffman.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The patterns of a pattern dictionary.
struct Jbig2Patterns {
    RawArray<Jbig2Bitmap> bitmaps;
    uint32_t width;
    uint32_t height;
};

// Decodes a pattern dictionary segment's data (T.88, 7.4.4) into `*out`.
PrStatus jbig2PatternDictionaryDecode(Jbig2Context& context, PrByteView data, Jbig2Patterns* out);

// Frees the patterns.
void jbig2PatternsReset(Jbig2Context& context, Jbig2Patterns& patterns);

// Decodes a halftone region segment's data after its region information (T.88, 7.4.5) into `region`, of the region's
// extent, with the patterns of the dictionary that it refers to.
PrStatus jbig2HalftoneRegionDecode(Jbig2Context& context, PrByteView data, const Jbig2Patterns& patterns, Jbig2Bitmap& region);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

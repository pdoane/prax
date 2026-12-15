// JBIG2's symbol dictionaries (T.88, 6.5 and 7.4.2) and text regions (6.4 and 7.4.3), which place their symbols.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/coding_mq.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "jbig2/src/jbig2_bitmap.h"
#include "jbig2/src/jbig2_huffman.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The bitmaps of symbols, which a symbol dictionary exports and text regions place.
struct Jbig2Symbols {
    RawArray<Jbig2Bitmap> bitmaps;
};

// What a symbol dictionary keeps for the dictionaries after it: its exported symbols, and, if it retains them, the
// contexts of its generic and refinement decoding.
struct Jbig2SymbolDictionary {
    Jbig2Symbols exported;
    PrCodingMqContext* PR_NULLABLE genericContexts;
    PrCodingMqContext* PR_NULLABLE refinementContexts;
    uint8_t templateIndex;          // SDTEMPLATE, which the retained generic contexts are for
    uint8_t refinementTemplate;     // SDRTEMPLATE
};

// What a symbol dictionary and a text region refer to: the symbols of the dictionaries that they refer to, in order,
// the custom tables of the table segments, in order, and the dictionary whose contexts they may reuse.
struct Jbig2References {
    const Jbig2SymbolDictionary* PR_NONNULL const* PR_NULLABLE dictionaries;
    uint32_t dictionaryCount;
    const Jbig2HuffmanTable* PR_NONNULL const* PR_NULLABLE tables;
    uint32_t tableCount;
};

// Decodes a symbol dictionary segment's data (T.88, 7.4.2) into `*out`. Returns InvalidData or Truncated for data that
// breaks the format or ends early, and Limit past the budget.
PrStatus jbig2SymbolDictionaryDecode(Jbig2Context& context, PrByteView data, const Jbig2References& references,
    Jbig2SymbolDictionary* out);

// Frees the dictionary.
void jbig2SymbolDictionaryReset(Jbig2Context& context, Jbig2SymbolDictionary& dictionary);

// Decodes a text region segment's data after its region information (T.88, 7.4.3) into `region`, of the region's
// extent.
PrStatus jbig2TextRegionDecode(Jbig2Context& context, PrByteView data, const Jbig2References& references, Jbig2Bitmap& region);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

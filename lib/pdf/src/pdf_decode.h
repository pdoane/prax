// The decoding of PDF's standard filters that are not an image codec's (ISO 32000-2, 7.4), into a growable array, so
// that a chain of filters passes each one's output to the next without copying it into a blob.

#pragma once

#include "pr/base.h"
#include "pr/compress.h"
#include "pr/pdf_filter.h"
#include "pr/raw_array.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Decodes `input` through `filter` with `parameters`, appending to `out`, which holds at most `limit` bytes. Returns
// the statuses of prPdfFilterDecode. After Truncated, `out` holds what decoded before the damage, and after any other
// failure, its contents are unspecified.
PrStatus pdfDecode(PrPdfFilter filter, const PrPdfFilterParameters& parameters, PrByteView input,
    const PrCompressCodecSet* compress, uint64_t limit, RawArray<uint8_t>& out);

// Returns a blob that takes the storage of `bytes`, which it leaves empty.
const PrBlob* pdfBlobFromArray(RawArray<uint8_t>& bytes);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

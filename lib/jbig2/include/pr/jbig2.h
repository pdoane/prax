// JBIG2 (ITU-T T.88): bilevel pages coded as segments: generic regions, coded arithmetically or as MMR, refinements of
// them, text regions of symbols from symbol dictionaries, and halftone regions of patterns from pattern dictionaries.
// The segments come in a file, or embedded in another format, as PDF's JBIG2Decode filter carries a page's segments and
// its global segments apart (T.88, Annex D.3). Colour palettes and extensions are not decoded.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The size of the identification string that begins a JBIG2 file (T.88, D.4.1).
enum { kPrJbig2SignatureBytes = 8 };

// Returns true if `bytes` begin with a JBIG2 file's identification string.
bool prJbig2HasSignature(PrByteView bytes);

// The largest amounts of resources that a decode may use. Each is a hard limit.
typedef struct PrJbig2Limits {
    uint64_t pixels;        // of a page, and of each region, symbol and pattern
    uint64_t workingBytes;  // the total bytes of the bitmaps and dictionaries that a decoder holds at once
    uint64_t work;          // the pixels that a page's segments decode, region by region
} PrJbig2Limits;

// Returns the default limits, which bound the resources that the images of a page can reasonably use.
PrJbig2Limits prJbig2LimitsDefault(void);

// A page's bitmap: a bit for each pixel, 1 for black, the first pixel of a row in the high bit of its first byte, and
// each row filled out to a byte with 0 bits.
typedef struct PrJbig2PageBitmap {
    const uint8_t* PR_NULLABLE bytes;
    size_t stride;          // in bytes
    PrUVec2 extent;
} PrJbig2PageBitmap;

// What a page's information segment says of it (T.88, 7.4.8).
typedef struct PrJbig2Page {
    PrUVec2 extent;         // the height is that of its stripes once they end, for a page whose height is unknown
    PrVec2 pixelsPerMeter;  // zero if the page does not say
    uint32_t number;        // the page's number in its segments' page associations
} PrJbig2Page;

// The segments of a JBIG2 bit stream, and the pages that they code. One thread uses a decoder at a time.
typedef struct PrJbig2Decoder PrJbig2Decoder;

// Opens the JBIG2 file in `bytes` (T.88, Annex D.4), in its sequential or its random-access organization, within
// `limits`, or the defaults if they are null. The bytes must stay valid until the decoder is destroyed. Returns
// NotSupported without the identification string, and Truncated for a file header that ends early: `*out` is null.
// Otherwise `*out` is the decoder, of the segments before any damage: the status is InvalidData for a segment header
// that breaks the format, and Truncated for segments that end early, whose data that there is the decoder reads.
PrStatus prJbig2DecoderCreate(PrByteView bytes, const PrJbig2Limits* PR_NULLABLE limits,
    PrJbig2Decoder* PR_NULLABLE* PR_NONNULL out);

// Opens the segments of an embedded bit stream (T.88, D.3) in the sequential organization, without a file header:
// `globals`, the global segments, whose page association is 0, which may be empty, and `segments`, those of its pages.
// Both must stay valid until the decoder is destroyed. `*out` is the decoder, and the status is that of the segments,
// as prJbig2DecoderCreate gives it: damaged globals leave the segments of the pages to decode without the rest of them.
PrStatus prJbig2DecoderCreateEmbedded(PrByteView globals, PrByteView segments, const PrJbig2Limits* PR_NULLABLE limits,
    PrJbig2Decoder* PR_NULLABLE* PR_NONNULL out);

// Frees the decoder and what it holds.
void prJbig2DecoderDestroy(PrJbig2Decoder* PR_NULLABLE decoder);

// Returns the pages that the segments code, each by its page information segment, in the order of those segments.
uint32_t prJbig2DecoderPageCount(const PrJbig2Decoder* decoder);

// Returns what the page at `index` is, before it is decoded.
PrJbig2Page prJbig2DecoderPage(const PrJbig2Decoder* decoder, uint32_t index);

// Decodes the page at `index` into `*out`, whose bytes are valid until the next decode or the decoder's destruction.
// Returns NotSupported for a page with a segment that the decoder does not decode, such as a colour palette, and Limit
// past the limits. Returns InvalidData for a segment that breaks the format, and Truncated for one whose data ends
// early: the page holds the segments decoded before it, and as much of it as decoded. `*out` is the page if the status
// is Ok, InvalidData or Truncated, and empty otherwise.
PrStatus prJbig2DecoderReadPage(PrJbig2Decoder* decoder, uint32_t index, PrJbig2PageBitmap* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

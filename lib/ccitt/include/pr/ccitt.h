// CCITT fax coding (ITU-T T.4 and T.6): bilevel images coded one row after another, in the one-dimensional Modified
// Huffman coding, T.4's mixed one- and two-dimensional coding, or T.6's two-dimensional coding (Group 4). The data has
// no header: what the coding is comes from a container, such as a PDF filter's parameters or a TIFF file's tags.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The coding of the rows.
enum {
    PrCcittCoding_OneDimensional,   // T.4's one-dimensional coding (Group 3, 1-D): each row in runs
    PrCcittCoding_Mixed,            // T.4's two-dimensional coding (Group 3, 2-D): a tag bit says how each row is
    PrCcittCoding_TwoDimensional,   // T.6 (Group 4): each row coded against the row above it
};
typedef uint8_t PrCcittCoding;

// The most pixels in a row, which bounds what a decoder allocates: a few bytes for each. JBIG2 codes the symbols of a
// height class as one row of them side by side.
enum { kPrCcittMaxColumns = 1 << 24 };

// How the data is coded and laid out, as ISO 32000-2's CCITTFaxDecode parameters (Table 11) and TIFF's tags for the
// coding describe it.
typedef struct PrCcittOptions {
    PrCcittCoding coding;
    uint32_t columns;               // the pixels of a row
    uint32_t rows;                  // the rows of the image, or zero if the data's end decides

    // The layout: each row's code begins on a byte, an end-of-line code precedes each row, and the data ends with an
    // end-of-block code (T.4's RTC or T.6's EOFB), whatever `rows` says.
    bool byteAlign;
    bool endOfLine;
    bool endOfBlock;

    bool blackIs1;                  // a black pixel is a 1 bit, and a white one a 0 bit, rather than the reverse

    // The damaged rows that a decode replaces before it fails: each is found by the end-of-line code after it, and
    // replaced with the row above, or a white row if that row was damaged too. It applies to the codings of T.4 with
    // end-of-line codes.
    uint32_t damagedRowsBeforeError;
} PrCcittOptions;

// Returns the default options of ISO 32000-2, Table 11: one-dimensional coding of 1728 columns, rows to the data's end,
// an end-of-block code, and black as 0 bits.
PrCcittOptions prCcittOptionsDefault(void);

// Returns the bytes of a row of `columns` pixels: one bit for each pixel, the first in the high bit of the first byte,
// filled out to a byte.
size_t prCcittRowBytes(uint32_t columns);

// The rows of coded data, decoded one at a time. One thread uses a decoder at a time.
typedef struct PrCcittDecoder PrCcittDecoder;

// Creates a decoder of the coded data in `bytes`, which must stay valid until the decoder is destroyed, with `options`,
// or the defaults if they are null. Returns InvalidData for options whose columns are zero or past kPrCcittMaxColumns.
// `*out` is the decoder if the status is Ok, and null otherwise.
PrStatus prCcittDecoderCreate(PrByteView bytes, const PrCcittOptions* PR_NULLABLE options,
    PrCcittDecoder* PR_NULLABLE* PR_NONNULL out);

// Frees the decoder.
void prCcittDecoderDestroy(PrCcittDecoder* PR_NULLABLE decoder);

// Decodes the next row into `row`, of prCcittRowBytes bytes, whose bits past the columns are 0. Returns Ok for a row,
// replaced or not, and NotFound once no row follows: the data reached its end-of-block code, its rows, or the end of
// its bytes between rows. Returns Truncated for a row that the bytes end inside, whose pixels past the last code are
// white, and InvalidData for a damaged row that the options do not replace, whose pixels past the damage are white.
// After either failure, no row follows.
PrStatus prCcittDecoderReadRow(PrCcittDecoder* decoder, uint8_t* row);

// Returns the rows that the decoder has replaced because they were damaged.
uint32_t prCcittDecoderDamagedRows(const PrCcittDecoder* decoder);

// Reads the end-of-block code at the decoder's position, if one is there, and returns the bytes that the decoder has
// read, a partial byte counted whole: where data that follows coded rows in the same bytes begins, as JBIG2's bitplanes
// coded one after another do. No row follows.
size_t prCcittDecoderReadEnd(PrCcittDecoder* decoder);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

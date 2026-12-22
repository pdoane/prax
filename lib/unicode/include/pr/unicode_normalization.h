// Unicode normalization (UAX #15, https://www.unicode.org/reports/tr15/): the canonical and compatibility normalization
// forms.
//
// tools/gen/gen_unicode.py takes the decompositions and composition exclusions from the Unicode Character Database.

#pragma once

#include "pr/base.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A normalization form.
enum {
    PrUnicodeNormalForm_Nfd,      // canonical decomposition
    PrUnicodeNormalForm_Nfc,      // canonical decomposition, then canonical composition
    PrUnicodeNormalForm_Nfkd,     // compatibility decomposition
    PrUnicodeNormalForm_Nfkc,     // compatibility decomposition, then canonical composition
};
typedef uint8_t PrUnicodeNormalForm;

// Returns `text` in `form`. `text` may be ill-formed: each ill-formed sequence becomes U+FFFD. A lone surrogate, which
// no normalization changes, stays itself. The caller releases the result with prRawStringReset.
PrRawString prUnicodeNormalize(PrStringView text, PrUnicodeNormalForm form);

// Normalizes `text` as prUnicodeNormalize does, unless its decomposition, which every form goes through, has more than
// `maxCodePoints` code points: returns false then, and writes nothing, so that a caller with a limit on its text never
// holds more than the limit in the normalization's working memory.
bool prUnicodeNormalizeWithin(PrStringView text, PrUnicodeNormalForm form, uint32_t maxCodePoints, PrRawString* out);

// Returns true if `text` is well-formed and in `form`.
bool prUnicodeIsNormalized(PrStringView text, PrUnicodeNormalForm form);

// The most code points in the canonical decomposition of one code point.
enum { kPrUnicodeDecompositionMax = 4 };

// Writes the full canonical decomposition of `codePoint` to `out` and returns its length. A code point that does not
// decompose is its own decomposition.
uint32_t prUnicodeDecompose(uint32_t codePoint, uint32_t out[PR_NONNULL kPrUnicodeDecompositionMax]);

// Writes the primary composite of `first` followed by `second` to `*composite` and returns true, or returns false if
// the two compose to nothing. A Hangul leading consonant composes with a vowel, and their syllable with a trailing
// consonant.
bool prUnicodeCompose(uint32_t first, uint32_t second, uint32_t* composite);

// The most code points that a segment of a PrUnicodeNfdReader holds.
enum { kPrUnicodeNfdSegmentMax = 32 };

// Reads text in NFD a code point at a time, with no allocation: the text decomposed a segment at a time, each a code
// point and the non-starters that follow it, in canonical order. A segment ends before kPrUnicodeNfdSegmentMax code
// points, as the Stream-Safe Text Format (UAX #15, section 13) bounds a run of non-starters. `text` is WTF-8, and a
// lone surrogate reads as itself.
typedef struct PrUnicodeNfdReader {
    PrStringView text;
    size_t at;                                      // the byte after the code points that the segment holds
    uint32_t segment[kPrUnicodeNfdSegmentMax];      // the segment's code points in NFD
    uint32_t count;                                 // the code points of the segment
    uint32_t next;                                  // the segment's next code point to read
} PrUnicodeNfdReader;

// Starts reading `text`.
void prUnicodeNfdReaderStart(PrUnicodeNfdReader* reader, PrStringView text);

// Writes the next code point of the text in NFD to `*codePoint` and returns true, or returns false at its end.
bool prUnicodeNfdReaderNext(PrUnicodeNfdReader* reader, uint32_t* codePoint);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

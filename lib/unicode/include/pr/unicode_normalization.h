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

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

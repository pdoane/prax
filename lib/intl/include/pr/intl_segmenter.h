// Text segmented for a locale (ECMA-402 #segmenter-objects): into grapheme clusters, words or sentences, by the
// boundaries of Unicode Text Segmentation (UAX #29).
//
// ECMA-402 - https://tc39.es/ecma402/
// uax29 - https://www.unicode.org/reports/tr29/

#pragma once

#include "pr/base.h"
#include "pr/intl.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a segment is: a grapheme cluster, a word or the run between words, or a sentence.
enum {
    PrIntlGranularity_Grapheme,
    PrIntlGranularity_Word,
    PrIntlGranularity_Sentence,
};
typedef uint8_t PrIntlGranularity;

// A segmenter: a locale and a granularity. A segmenter is immutable, and thread-safe.
typedef struct PrIntlSegmenter PrIntlSegmenter;

// Creates a segmenter of `granularity` for `locale`.
PrIntlSegmenter* prIntlSegmenterCreate(PrIntlLocale locale, PrIntlGranularity granularity);

// Destroys a segmenter.
void prIntlSegmenterDestroy(PrIntlSegmenter* PR_NULLABLE segmenter);

// Returns a segmenter's locale and granularity.
PrIntlLocale prIntlSegmenterLocale(const PrIntlSegmenter* segmenter);
PrIntlGranularity prIntlSegmenterGranularity(const PrIntlSegmenter* segmenter);

// Returns the byte offset where the segment that starts at byte `at` of `text`, UTF-8, ends, which is where the next
// starts, or `text.size` for the last. `at` is a boundary: zero, or an offset that an earlier call returned.
size_t prIntlSegmenterNext(const PrIntlSegmenter* segmenter, PrStringView text, size_t at);

// Returns whether a word segment is a word, as ECMA-402's isWordLike says: whether it holds a letter, or a digit of a
// number, and is no run of spaces, punctuation or symbols.
bool prIntlSegmentIsWordLike(PrStringView segment);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

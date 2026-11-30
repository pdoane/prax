// Text segmented for a locale, over lib/unicode's boundaries of grapheme clusters, words and sentences
// (pr/unicode_grapheme.h).

#include "pr/intl_segmenter.h"

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/unicode.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

// A segmenter: its locale and granularity.
struct PrIntlSegmenter {
    PrIntlLocale locale;
    PrIntlGranularity granularity;
};

using namespace pr_impl;

PrIntlSegmenter* prIntlSegmenterCreate(PrIntlLocale locale, PrIntlGranularity granularity) {
    PrIntlSegmenter* segmenter = allocZeroed<PrIntlSegmenter>();
    segmenter->locale = locale;
    segmenter->granularity = granularity;
    return segmenter;
}

void prIntlSegmenterDestroy(PrIntlSegmenter* PR_NULLABLE segmenter) {
    prMemoryFree(segmenter);
}

PrIntlLocale prIntlSegmenterLocale(const PrIntlSegmenter* segmenter) {
    return segmenter->locale;
}

PrIntlGranularity prIntlSegmenterGranularity(const PrIntlSegmenter* segmenter) {
    return segmenter->granularity;
}

size_t prIntlSegmenterNext(const PrIntlSegmenter* segmenter, PrStringView text, size_t at) {
    switch (segmenter->granularity) {
        case PrIntlGranularity_Word: return prUnicodeWordNext(text, at);
        case PrIntlGranularity_Sentence: return prUnicodeSentenceNext(text, at);
        default: return prUnicodeGraphemeNext(text, at);
    }
}

bool prIntlSegmentIsWordLike(PrStringView segment) {
    for (size_t at = 0; at < segment.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(segment, at, &codePoint);
        PrUnicodeWordBreak word = prUnicodeWordBreak(codePoint);
        if (word == PrUnicodeWordBreak_ALetter || word == PrUnicodeWordBreak_HebrewLetter ||
                word == PrUnicodeWordBreak_Katakana || word == PrUnicodeWordBreak_Numeric)
            return true;
        // A letter that UAX #29's classes leave out, as an ideograph, kana or a letter of a script that writes no
        // spaces between its words.
        PrUnicodeGeneralCategory category = prUnicodeGeneralCategory(codePoint);
        if (category <= PrUnicodeGeneralCategory_OtherLetter)
            return true;
    }
    return false;
}

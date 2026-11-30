// Lists formatted for a locale (ECMA-402 #listformat-objects): items joined in the locale's patterns of a type of list,
// as "a, b, and c" or "a, b, or c".
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-general.html#ListPatterns

#pragma once

#include "pr/base.h"
#include "pr/intl.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The type of a list: of items all of which hold, of items one of which does, or of the measures of a unit, as "3 feet,
// 7 inches".
enum {
    PrIntlListType_Conjunction,
    PrIntlListType_Disjunction,
    PrIntlListType_Unit,
};
typedef uint8_t PrIntlListType;

// The length of a list's words: long, short or narrow, as "a, b, and c", "a, b, & c" or "a, b, c".
enum {
    PrIntlListStyle_Long,
    PrIntlListStyle_Short,
    PrIntlListStyle_Narrow,
};
typedef uint8_t PrIntlListStyle;

// How lists are formatted.
typedef struct PrIntlListFormatOptions {
    PrIntlListType type;
    PrIntlListStyle style;
} PrIntlListFormatOptions;

// A list format: a locale and its options. A format is immutable, and thread-safe.
typedef struct PrIntlListFormat PrIntlListFormat;

// Creates a format of lists in `locale`, as `options` say.
PrIntlListFormat* prIntlListFormatCreate(PrIntlLocale locale, const PrIntlListFormatOptions* options);

// Destroys a format.
void prIntlListFormatDestroy(PrIntlListFormat* PR_NULLABLE format);

// Returns a format's locale and options.
PrIntlLocale prIntlListFormatLocale(const PrIntlListFormat* format);
const PrIntlListFormatOptions* prIntlListFormatOptions(const PrIntlListFormat* format);

// Appends the `count` items formatted to `out` (ECMA-402 #sec-createpartsfromlist), each an Element part, and the
// patterns' text between them literal. A word that joins two items takes the form that the item after it calls for, as
// Spanish "y" is "e" before "i".
void prIntlListFormatAppend(const PrIntlListFormat* format, const PrStringView* PR_NULLABLE items, uint32_t count,
    PrIntlFormatted* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

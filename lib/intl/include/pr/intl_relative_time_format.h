// Relative times formatted for a locale (ECMA-402 #relativetimeformat-objects): a number of a unit of time before or
// after now, as "in 3 days" or "2 hours ago", in the locale's patterns of the unit, or the locale's phrase of a time
// near now, as "yesterday".
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Calendar_Fields

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/locale_preferences.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The length of a relative time's words: long, short or narrow, as "in 3 months", "in 3 mo." or "in 3mo".
enum {
    PrIntlRelativeStyle_Long,
    PrIntlRelativeStyle_Short,
    PrIntlRelativeStyle_Narrow,
};
typedef uint8_t PrIntlRelativeStyle;

// Whether a relative time is always written with its number, as "in 1 day", or with the locale's phrase where it has
// one, as "tomorrow".
enum {
    PrIntlRelativeNumeric_Always,
    PrIntlRelativeNumeric_Auto,
};
typedef uint8_t PrIntlRelativeNumeric;

// How relative times are formatted. The numbering system is None for the locale's own, and otherwise one that writes
// decimal digits (prIntlNumberingSystemIsNumeric).
typedef struct PrIntlRelativeTimeFormatOptions {
    PrNumberingSystem numbering;
    PrIntlRelativeStyle style;
    PrIntlRelativeNumeric numeric;
} PrIntlRelativeTimeFormatOptions;

// A relative time format: a locale and its options, resolved. A format is immutable, and thread-safe.
typedef struct PrIntlRelativeTimeFormat PrIntlRelativeTimeFormat;

// Creates a format of relative times in `locale`, as `options` say.
PrIntlRelativeTimeFormat* prIntlRelativeTimeFormatCreate(PrIntlLocale locale, const PrIntlRelativeTimeFormatOptions* options);

// Destroys a format.
void prIntlRelativeTimeFormatDestroy(PrIntlRelativeTimeFormat* PR_NULLABLE format);

// Returns a format's locale, and its options resolved: the numbering system that it writes numbers in.
PrIntlLocale prIntlRelativeTimeFormatLocale(const PrIntlRelativeTimeFormat* format);
const PrIntlRelativeTimeFormatOptions* prIntlRelativeTimeFormatOptions(const PrIntlRelativeTimeFormat* format);

// Appends `value` of `unit`, a unit from Year through Second, formatted to `out` (ECMA-402
// #sec-PartitionRelativeTimePattern): a time after now where `value` is positive or +0, and before it where `value` is
// negative or -0. `value` is finite. The parts that the number writes have the unit.
void prIntlRelativeTimeFormatAppend(const PrIntlRelativeTimeFormat* format, double value, PrIntlTimeUnit unit,
    PrIntlFormatted* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

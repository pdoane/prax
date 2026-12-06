// Internationalization: the locales whose data lib/intl holds, and the matching of the locales that a caller requests
// to them (ECMA-402 #sec-locale-and-parameter-negotiation). The module's services format and compare for a locale that
// matching chooses.
//
// A requested locale is a canonical locale identifier (pr/locale_id.h). Matching reads its language identifier, and
// leaves its extensions to the caller, which reads the keywords that a service takes. Every function is thread-safe.
//
// ECMA-402 - https://tc39.es/ecma402/

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An available locale (ECMA-402 #sec-available-locales), by its index in the order of the tags that name them. The
// available locales are CLDR's locales, each named by its tag and by its minimal tag (UTS #35, "Remove Likely
// Subtags"), so that `zh-TW` is available and names the data of `zh-Hant-TW`.
typedef uint16_t PrIntlLocale;

// The available locale that a lookup does not find.
enum { kPrIntlLocaleMissing = 0xffff };

// The index of a requested locale that no match came from. A list of requested locales is shorter, as an enum constant
// is an int.
enum { kPrIntlRequestedNone = 0x7fffffff };

// Returns the number of available locales.
uint32_t prIntlLocaleCount(void);

// Returns the tag of an available locale: a canonical language identifier, with no extensions.
PrStringView prIntlLocaleTag(PrIntlLocale locale);

// Returns the available locale that the canonical identifier `id` falls back to (ECMA-402 #sec-bestavailablelocale):
// its language identifier, or the longest prefix of it that is available, a subtag of one letter or digit going with
// the subtag after it. Returns kPrIntlLocaleMissing if none is.
PrIntlLocale prIntlLocaleFromId(PrStringView id);

// Returns the default locale (ECMA-402 #sec-defaultlocale): the available locale of the first of the user's `languages`
// that has one, or `en-US`'s if none does. The languages are canonical identifiers joined by commas, as
// prLocaleIdListCanonicalize gives them.
PrIntlLocale prIntlDefaultLocale(PrStringView languages);

// The locale that matching chooses, and the requested locale that it came from.
typedef struct PrIntlLocaleMatch {
    PrIntlLocale locale;
    uint32_t requested;     // the index of the requested locale, or kPrIntlRequestedNone if it is the default
} PrIntlLocaleMatch;

// Returns the available locale of the first of the `count` requested locales that has one, or `defaultLocale` if none
// does (ECMA-402 #sec-lookupmatcher). The requested locales are canonical identifiers.
PrIntlLocaleMatch prIntlLocaleLookup(const PrStringView* PR_NULLABLE requested, uint32_t count,
    PrIntlLocale defaultLocale);

// Writes to `out`, up to `capacity`, the index of each requested locale that has an available locale, in order, and
// returns how many do (ECMA-402 #sec-lookupsupportedlocales). The requested locales are canonical identifiers.
uint32_t prIntlLocaleSupported(const PrStringView* PR_NULLABLE requested, uint32_t count, uint32_t* PR_NULLABLE out,
    uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Formatted values

// The kind of a part of a formatted value, as formatToParts names it in its `type`: the parts of a number (ECMA-402
// #sec-partitionnumberpattern), the parts of a date (ECMA-402 #sec-formatdatetimepattern), and an item of a list.
enum {
    PrIntlPartKind_Literal,
    PrIntlPartKind_Integer,
    PrIntlPartKind_Group,
    PrIntlPartKind_Decimal,
    PrIntlPartKind_Fraction,
    PrIntlPartKind_MinusSign,
    PrIntlPartKind_PlusSign,
    PrIntlPartKind_PercentSign,
    PrIntlPartKind_Currency,
    PrIntlPartKind_Unit,
    PrIntlPartKind_Compact,
    PrIntlPartKind_ExponentSeparator,
    PrIntlPartKind_ExponentMinusSign,
    PrIntlPartKind_ExponentInteger,
    PrIntlPartKind_Nan,
    PrIntlPartKind_Infinity,
    PrIntlPartKind_ApproximatelySign,
    PrIntlPartKind_Era,
    PrIntlPartKind_Year,
    PrIntlPartKind_RelatedYear,
    PrIntlPartKind_Month,
    PrIntlPartKind_Weekday,
    PrIntlPartKind_Day,
    PrIntlPartKind_DayPeriod,
    PrIntlPartKind_Hour,
    PrIntlPartKind_Minute,
    PrIntlPartKind_Second,
    PrIntlPartKind_FractionalSecond,
    PrIntlPartKind_TimeZoneName,
    PrIntlPartKind_Element,
    PrIntlPartKind_Count,
};
typedef uint8_t PrIntlPartKind;

// Returns the name of a kind, as formatToParts writes it, such as "minusSign".
PrStringView prIntlPartKindName(PrIntlPartKind kind);

// Which end of a formatted range a part belongs to, or Shared for a part of both, or of a value that is no range.
enum {
    PrIntlPartSource_Shared,
    PrIntlPartSource_StartRange,
    PrIntlPartSource_EndRange,
};
typedef uint8_t PrIntlPartSource;

// Returns the name of a source, as formatRangeToParts writes it, such as "startRange".
PrStringView prIntlPartSourceName(PrIntlPartSource source);

// The unit of time that a part of a relative time or a duration writes, as formatToParts names it in its `unit`, or
// None for a part of no unit.
enum {
    PrIntlTimeUnit_None,
    PrIntlTimeUnit_Year,
    PrIntlTimeUnit_Quarter,
    PrIntlTimeUnit_Month,
    PrIntlTimeUnit_Week,
    PrIntlTimeUnit_Day,
    PrIntlTimeUnit_Hour,
    PrIntlTimeUnit_Minute,
    PrIntlTimeUnit_Second,
    PrIntlTimeUnit_Millisecond,
    PrIntlTimeUnit_Microsecond,
    PrIntlTimeUnit_Nanosecond,
    PrIntlTimeUnit_Count,
};
typedef uint8_t PrIntlTimeUnit;

// Returns the name of a unit, singular, as formatToParts writes it, such as "hour". None has the empty name.
PrStringView prIntlTimeUnitName(PrIntlTimeUnit unit);

// A part of a formatted value: its kind, the bytes of the value's text that it covers, its source, and its unit.
typedef struct PrIntlPart {
    uint32_t start;
    uint32_t end;
    PrIntlPartKind kind;
    PrIntlPartSource source;
    PrIntlTimeUnit unit;
} PrIntlPart;

// A formatted value: its UTF-8 text, and the parts that cover the text in order, with no gap between them. Zero is an
// empty value. A service appends to a value.
typedef struct PrIntlFormatted {
    PrTextBuffer text;
    PrIntlPart* PR_NULLABLE parts;
    uint32_t partCount;
    uint32_t partCapacity;
} PrIntlFormatted;

// Appends `text` to the value as a part of `kind`, which joins the last part if both are literal.
void prIntlFormattedAppend(PrIntlFormatted* formatted, PrIntlPartKind kind, PrStringView text);

// Appends the parts of `other` to the value, each with `source`, and with `unit` unless it is None, which keeps each
// part's own. A literal joins a last part that is a literal of the same source and unit.
void prIntlFormattedAppendParts(PrIntlFormatted* formatted, const PrIntlFormatted* other, PrIntlPartSource source,
    PrIntlTimeUnit unit);

// Empties the value, keeping the room of its text and parts for the next value that a service appends to it.
void prIntlFormattedClear(PrIntlFormatted* formatted);

// Frees the value's text and parts, and empties it.
void prIntlFormattedReset(PrIntlFormatted* formatted);

// Returns the text of the part at `index`.
PrStringView prIntlFormattedPart(const PrIntlFormatted* formatted, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

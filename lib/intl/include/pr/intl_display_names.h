// Display names for a locale (ECMA-402 #intl-displaynames-objects): the locale's names of languages, regions, scripts,
// currencies, calendars and the fields of dates, by their codes.
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-general.html#Display_Name_Elements

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a code names: a language, a region, a script, a currency, a calendar, or a field of dates.
enum {
    PrIntlDisplayType_Language,
    PrIntlDisplayType_Region,
    PrIntlDisplayType_Script,
    PrIntlDisplayType_Currency,
    PrIntlDisplayType_Calendar,
    PrIntlDisplayType_DateTimeField,
};
typedef uint8_t PrIntlDisplayType;

// The length of a name: long, short or narrow, as "United Kingdom", "UK" and "UK".
enum {
    PrIntlDisplayStyle_Long,
    PrIntlDisplayStyle_Short,
    PrIntlDisplayStyle_Narrow,
};
typedef uint8_t PrIntlDisplayStyle;

// How a language with a script or a region is named: as its dialect where the locale names one, as "British English",
// or as the language with its script and region, as "English (United Kingdom)".
enum {
    PrIntlLanguageDisplay_Dialect,
    PrIntlLanguageDisplay_Standard,
};
typedef uint8_t PrIntlLanguageDisplay;

// The fields of dates, as the codes of the DateTimeField type name them.
enum {
    PrIntlDateTimeField_Era,
    PrIntlDateTimeField_Year,
    PrIntlDateTimeField_Quarter,
    PrIntlDateTimeField_Month,
    PrIntlDateTimeField_WeekOfYear,
    PrIntlDateTimeField_Weekday,
    PrIntlDateTimeField_Day,
    PrIntlDateTimeField_DayPeriod,
    PrIntlDateTimeField_Hour,
    PrIntlDateTimeField_Minute,
    PrIntlDateTimeField_Second,
    PrIntlDateTimeField_TimeZoneName,
    PrIntlDateTimeField_Count,
};
typedef uint8_t PrIntlDateTimeField;

// Returns the code of a field, as "weekOfYear", and the field of a code, or Count for one that names none.
PrStringView prIntlDateTimeFieldCode(PrIntlDateTimeField field);
PrIntlDateTimeField prIntlDateTimeFieldFromCode(PrStringView code);

// Which names a format writes.
typedef struct PrIntlDisplayNamesOptions {
    PrIntlDisplayType type;
    PrIntlDisplayStyle style;
    PrIntlLanguageDisplay languageDisplay;
} PrIntlDisplayNamesOptions;

// A format of display names: a locale and its options. A format is immutable, and thread-safe.
typedef struct PrIntlDisplayNames PrIntlDisplayNames;

// Creates a format of names in `locale`, as `options` say.
PrIntlDisplayNames* prIntlDisplayNamesCreate(PrIntlLocale locale, const PrIntlDisplayNamesOptions* options);

// Destroys a format.
void prIntlDisplayNamesDestroy(PrIntlDisplayNames* PR_NULLABLE names);

// Returns a format's locale and options.
PrIntlLocale prIntlDisplayNamesLocale(const PrIntlDisplayNames* names);
const PrIntlDisplayNamesOptions* prIntlDisplayNamesOptions(const PrIntlDisplayNames* names);

// Appends the name of `code` to `out`. The code is canonical for the type (ECMA-402 #sec-canonicalcodefordisplaynames):
// a canonical language identifier with no extensions, an uppercase region or currency, a titlecase script, a calendar's
// BCP 47 type, or a field's code. A language is named by its dialect's name or its own, with the names of its script,
// region and variants that the dialect does not name in the locale's pattern of qualifiers. Returns false where the
// locale lacks a name that the code needs, having appended the code, or for a language's qualifier, its subtag, in its
// place.
bool prIntlDisplayNamesAppend(const PrIntlDisplayNames* names, PrStringView code, PrTextBuffer* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// Dates and times formatted for a locale (ECMA-402 #datetimeformat-objects): a moment, in a time zone and a calendar,
// written in the locale's pattern for the fields that the options ask for, which UTS #35's skeletons match (UTS #35,
// "Date Format Patterns", "Matching Skeletons"), or for the lengths of its date and time styles.
//
// A moment is a time value: milliseconds since 1970-01-01 00:00 UTC, without leap seconds, as JavaScript's Date counts
// them, an integer whose magnitude is at most 8.64e15.
//
// ECMA-402 - https://tc39.es/ecma402/
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html

#pragma once

#include "pr/base.h"
#include "pr/intl.h"
#include "pr/locale_preferences.h"
#include "pr/time_zone.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The length of a date or time style: none, or the locale's full, long, medium or short pattern.
enum {
    PrIntlDateStyle_None,
    PrIntlDateStyle_Full,
    PrIntlDateStyle_Long,
    PrIntlDateStyle_Medium,
    PrIntlDateStyle_Short,
};
typedef uint8_t PrIntlDateStyle;

// How a field that is a name is written: not at all, or narrow, short or long, as a weekday, an era or a day period.
enum {
    PrIntlDateText_None,
    PrIntlDateText_Narrow,
    PrIntlDateText_Short,
    PrIntlDateText_Long,
};
typedef uint8_t PrIntlDateText;

// How a field that is a number is written: not at all, as its digits, or as two digits, as a year, a day, an hour, a
// minute or a second. A year of two digits is its last two.
enum {
    PrIntlDateNumeric_None,
    PrIntlDateNumeric_Numeric,
    PrIntlDateNumeric_TwoDigit,
};
typedef uint8_t PrIntlDateNumeric;

// How the month is written: not at all, as a number, of two digits, or as a narrow, short or long name.
enum {
    PrIntlDateMonth_None,
    PrIntlDateMonth_Numeric,
    PrIntlDateMonth_TwoDigit,
    PrIntlDateMonth_Narrow,
    PrIntlDateMonth_Short,
    PrIntlDateMonth_Long,
};
typedef uint8_t PrIntlDateMonth;

// How the time zone is written: not at all, by its short or long name in daylight or standard time, by its offset from
// GMT, short or long, or by its name in general, short or long.
enum {
    PrIntlDateZoneName_None,
    PrIntlDateZoneName_Short,
    PrIntlDateZoneName_Long,
    PrIntlDateZoneName_ShortOffset,
    PrIntlDateZoneName_LongOffset,
    PrIntlDateZoneName_ShortGeneric,
    PrIntlDateZoneName_LongGeneric,
};
typedef uint8_t PrIntlDateZoneName;

// How moments are formatted. A format with a date style or a time style writes those, and no other field. A format
// without them writes each field that is not None, in the locale's pattern of them; a format with no field writes the
// year, the month and the day.
//
// The calendar is an available one (prIntlCalendarAvailable), or None for the locale's region's first. The hour cycle
// is None for the locale's own (prIntlRegionHourCycles). The numbering system is None for the locale's own, and
// otherwise one that writes decimal digits (prIntlNumberingSystemIsNumeric).
typedef struct PrIntlDateTimeFormatOptions {
    PrCalendar calendar;
    PrNumberingSystem numbering;
    PrHourCycle hourCycle;
    PrTimeZone timeZone;            // a zone of the database or an offset time zone, which moments are written in
    PrIntlDateStyle dateStyle;
    PrIntlDateStyle timeStyle;
    PrIntlDateText weekday;
    PrIntlDateText era;
    PrIntlDateNumeric year;
    PrIntlDateMonth month;
    PrIntlDateNumeric day;
    PrIntlDateText dayPeriod;
    PrIntlDateNumeric hour;
    PrIntlDateNumeric minute;
    PrIntlDateNumeric second;
    uint8_t fractionalSecondDigits;     // 0 through 3
    PrIntlDateZoneName timeZoneName;
} PrIntlDateTimeFormatOptions;

// A date and time format: a locale, and options with the pattern that they choose, resolved. A format is immutable, and
// thread-safe.
typedef struct PrIntlDateTimeFormat PrIntlDateTimeFormat;

// Creates a format of moments in `locale`, as `options` say.
PrIntlDateTimeFormat* prIntlDateTimeFormatCreate(PrIntlLocale locale, const PrIntlDateTimeFormatOptions* options);

// Destroys a format.
void prIntlDateTimeFormatDestroy(PrIntlDateTimeFormat* PR_NULLABLE format);

// Returns a format's locale, and its options resolved: the calendar, numbering system and hour cycle that it formats
// with, and the fields that its pattern writes, each as wide as the pattern writes it. A format whose pattern writes no
// hour has no hour cycle. A format of styles has its styles, and no fields.
PrIntlLocale prIntlDateTimeFormatLocale(const PrIntlDateTimeFormat* format);
const PrIntlDateTimeFormatOptions* prIntlDateTimeFormatOptions(const PrIntlDateTimeFormat* format);

// Returns the pattern that a format writes a moment in (UTS #35, "Date Format Patterns").
PrStringView prIntlDateTimeFormatPattern(const PrIntlDateTimeFormat* format);

// Appends the moment `time` formatted to `out` (ECMA-402 #sec-formatdatetimepattern).
void prIntlDateTimeFormatAppend(const PrIntlDateTimeFormat* format, double time, PrIntlFormatted* out);

// Appends the range from `start` to `end` formatted to `out` (ECMA-402 #sec-partitiondatetimerangepattern), each part
// with the end of the range that it belongs to, or Shared. Two moments that the pattern writes alike are written once.
// Moments that differ only in fields that the locale's interval pattern of the format's fields covers share the rest of
// the pattern, and other moments are each written whole, joined by the locale's fallback.
void prIntlDateTimeFormatAppendRange(const PrIntlDateTimeFormat* format, double start, double end, PrIntlFormatted* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

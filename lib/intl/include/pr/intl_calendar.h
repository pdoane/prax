// Calendars: the date that a day is in each calendar that lib/intl computes, as the date formats write it (ECMA-402
// #sec-calendar-types). The calendars are the Gregorian and ISO 8601 calendars, the calendars over the Gregorian year
// (Buddhist, Japanese and ROC), and the arithmetic calendars (Coptic, Ethiopic in each era, Hebrew, Indian, Persian,
// and the tabular Islamic calendars). The calendars whose dates follow observations or astronomy, the Chinese, Dangi,
// observed Islamic and Umm al-Qura calendars, are not computed: each is formatted as the calendar that
// prIntlCalendarAvailable gives in its place.
//
// A day is a whole number of days from 1970-01-01, as pr/date_time.h counts them.
//
// ECMA-402 - https://tc39.es/ecma402/#sec-calendar-types
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Calendar_Elements

#pragma once

#include "pr/base.h"
#include "pr/date_time.h"
#include "pr/locale_preferences.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns true if lib/intl computes dates in `calendar`.
bool prIntlCalendarIsAvailable(PrCalendar calendar);

// Returns the calendar that dates are computed in for `calendar`: the calendar itself where it is available, the
// tabular civil calendar for the Islamic calendars that are not, and the Gregorian calendar for the others, and for
// None.
PrCalendar prIntlCalendarAvailable(PrCalendar calendar);

// A date in a calendar.
//
// The year is the year of its era, which CLDR numbers as the calendar's eras are numbered among its names, and the
// extended year counts the calendar's years through all of its eras, so that the year before the calendar's year 1 is
// 0. A year of an era may be 0 or less before the era's first, in a calendar of one era.
//
// The month is ordinal, counting a leap month, from 1. Its code is the month's number and whether it is a leap month,
// as Temporal names it, such as M05L for the Hebrew calendar's Adar I. The month's name is CLDR's number of it, which a
// locale's names of the months are by, and a leap year chooses the name of a month that CLDR names apart in a leap
// year, such as Adar II.
typedef struct PrIntlCalendarDate {
    int64_t year;
    int64_t extendedYear;
    uint16_t era;
    uint8_t month;
    uint8_t monthCode;
    bool leapMonth;
    uint8_t monthName;
    bool leapYear;
    uint8_t day;
    PrDateTimeWeekday weekday;
} PrIntlCalendarDate;

// Returns the date of the day `days` in `calendar`, which is available (prIntlCalendarIsAvailable).
PrIntlCalendarDate prIntlCalendarDateFromDays(PrCalendar calendar, int64_t days);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

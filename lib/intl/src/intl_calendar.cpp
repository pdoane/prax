// Calendars, by their arithmetic: the Gregorian calendar's (pr/date_time.h), and the arithmetic calendars' as Reingold
// and Dershowitz's Calendrical Calculations gives them, on days from 1970-01-01. The Japanese calendar's eras begin on
// the days that CLDR gives (intl_calendar_data.cpp).

#include "pr/intl_calendar.h"

#include "pr/assert.h"
#include "pr/search.h"

#include "intl/src/intl_calendar_data.h"

namespace pr_impl {
namespace {

// The first days of the arithmetic calendars' epochs.
constexpr int64_t kCopticEpoch = -615558;           // 284-08-29 in the Julian calendar
constexpr int64_t kEthiopicEpoch = -716367;         // 8-08-29 in the Julian calendar
constexpr int64_t kIslamicCivilEpoch = -492148;     // 622-07-16 in the Julian calendar, a Friday
constexpr int64_t kIslamicTblaEpoch = -492149;      // the Thursday before
constexpr int64_t kHebrewEpoch = -2092590;          // 3761 BCE 10-07 in the Julian calendar
constexpr int64_t kPersianEpoch = -492268;          // 622-03-21 in the Gregorian calendar

// The years of the Amete Alem era before the Amete Mihret era's first.
constexpr int64_t kAmeteAlemYears = 5500;

// Returns `value` divided by `divisor`, rounded toward negative infinity.
int64_t floorDivide(int64_t value, int64_t divisor) {
    int64_t quotient = value / divisor;
    return quotient - ((value % divisor != 0) && ((value < 0) != (divisor < 0)) ? 1 : 0);
}

// Returns the day of a Gregorian date.
int64_t gregorianDays(int64_t year, uint32_t month, uint32_t day) {
    return prDateTimeToDays(PrDateTime{.year = year, .month = uint8_t(month), .day = uint8_t(day)});
}

// A date's fields in a calendar of its own numbering: its extended year, its month as the calendar's arithmetic numbers
// it, and its day.
struct Ymd {
    int64_t year;
    uint32_t month;
    uint32_t day;
};

Ymd gregorianOf(int64_t days) {
    PrDateTime date = prDateTimeFromDays(days);
    return Ymd{date.year, date.month, date.day};
}

// ---------------------------------------------------------------------------------------------------------------------
// Coptic and Ethiopic: twelve months of 30 days and five or six epagomenal days, in years of four.

Ymd copticOf(int64_t days, int64_t epoch) {
    int64_t year = floorDivide(4 * (days - epoch) + 1463, 1461);
    int64_t start = epoch - 1 + 365 * (year - 1) + floorDivide(year, 4) + 1;
    int64_t dayOfYear = days - start;
    return Ymd{year, uint32_t(dayOfYear / 30 + 1), uint32_t(dayOfYear % 30 + 1)};
}

// ---------------------------------------------------------------------------------------------------------------------
// The tabular Islamic calendars: months of 30 and 29 days, in cycles of 30 years of which 11 are leap.

int64_t islamicDays(int64_t epoch, int64_t year, int64_t month, int64_t day) {
    return day + 29 * (month - 1) + floorDivide(6 * month - 1, 11) + (year - 1) * 354 + floorDivide(3 + 11 * year, 30) +
        epoch - 1;
}

Ymd islamicOf(int64_t days, int64_t epoch) {
    int64_t year = floorDivide(30 * (days - epoch) + 10646, 10631);
    int64_t prior = days - islamicDays(epoch, year, 1, 1);
    int64_t month = floorDivide(11 * prior + 330, 325);
    int64_t day = days - islamicDays(epoch, year, month, 1) + 1;
    return Ymd{year, uint32_t(month), uint32_t(day)};
}

// ---------------------------------------------------------------------------------------------------------------------
// The Hebrew calendar: lunar months, with a leap month in 7 of every 19 years, and years that begin on the day of the
// molad of Tishri, moved by the rules of postponement. Its months are numbered from Nisan, as Calendrical Calculations
// numbers them, Adar II being 13.

// Returns `value` modulo `divisor`, which is positive, as a value from 0 to below it.
int64_t floorModulo(int64_t value, int64_t divisor) {
    return value - floorDivide(value, divisor) * divisor;
}

bool hebrewLeap(int64_t year) {
    return floorModulo(7 * year + 1, 19) < 7;
}

int64_t hebrewElapsedDays(int64_t year) {
    int64_t months = floorDivide(235 * year - 234, 19);
    int64_t parts = 12084 + 13753 * months;
    int64_t days = 29 * months + floorDivide(parts, 25920);
    return floorModulo(3 * (days + 1), 7) < 3 ? days + 1 : days;
}

int64_t hebrewNewYear(int64_t year) {
    int64_t previous = hebrewElapsedDays(year - 1);
    int64_t current = hebrewElapsedDays(year);
    int64_t next = hebrewElapsedDays(year + 1);
    int64_t correction = 0;
    if (next - current == 356)
        correction = 2;
    else if (current - previous == 382)
        correction = 1;
    return kHebrewEpoch + current + correction;
}

uint32_t hebrewMonthDays(int64_t year, uint32_t month) {
    int64_t length = hebrewNewYear(year + 1) - hebrewNewYear(year);
    bool longHeshvan = length == 355 || length == 385;
    bool shortKislev = length == 353 || length == 383;
    if (month == 2 || month == 4 || month == 6 || month == 10 || month == 13)
        return 29;
    if (month == 12 && !hebrewLeap(year))
        return 29;
    if (month == 8 && !longHeshvan)
        return 29;
    if (month == 9 && shortKislev)
        return 29;
    return 30;
}

uint32_t hebrewLastMonth(int64_t year) {
    return hebrewLeap(year) ? 13 : 12;
}

int64_t hebrewDays(int64_t year, uint32_t month, uint32_t day) {
    int64_t days = hebrewNewYear(year) + day - 1;
    if (month < 7) {
        for (uint32_t m = 7; m <= hebrewLastMonth(year); ++m)
            days += hebrewMonthDays(year, m);
        for (uint32_t m = 1; m < month; ++m)
            days += hebrewMonthDays(year, m);
    } else {
        for (uint32_t m = 7; m < month; ++m)
            days += hebrewMonthDays(year, m);
    }
    return days;
}

Ymd hebrewOf(int64_t days) {
    // The mean year is 35975351 / 98496 days, which places the day in the year before its approximation or after it.
    int64_t year = floorDivide((days - kHebrewEpoch) * 98496, 35975351);
    while (hebrewNewYear(year + 1) <= days)
        ++year;
    uint32_t month = days < hebrewDays(year, 1, 1) ? 7 : 1;
    while (days > hebrewDays(year, month, hebrewMonthDays(year, month)))
        ++month;
    return Ymd{year, month, uint32_t(days - hebrewDays(year, month, 1) + 1)};
}

// ---------------------------------------------------------------------------------------------------------------------
// The Persian calendar, as its arithmetic form computes it: 8 leap years in every 33, and months of 31 days, then of
// 30, then a last of 29 or 30.

Ymd persianOf(int64_t days) {
    int64_t sinceEpoch = days - kPersianEpoch;
    int64_t year = 1 + floorDivide(33 * sinceEpoch + 3, 12053);
    int64_t start = 365 * (year - 1) + floorDivide(8 * year + 21, 33);
    int64_t dayOfYear = sinceEpoch - start;
    uint32_t month = uint32_t(dayOfYear < 186 ? dayOfYear / 31 : (dayOfYear - 6) / 30);
    uint32_t first = month < 6 ? month * 31 : month * 30 + 6;
    return Ymd{year, month + 1, uint32_t(dayOfYear - first + 1)};
}

// ---------------------------------------------------------------------------------------------------------------------
// The Indian national calendar: the Gregorian year less 78, from Chaitra 1, the day after the March equinox's day,
// March 22, or 21 in a Gregorian leap year. Chaitra has 31 days in such a year, the next five months 31, and the rest
// 30.

Ymd indianOf(int64_t days) {
    int64_t gregorianYear = gregorianOf(days).year;
    auto chaitra = [](int64_t year) {
        return gregorianDays(year, 3, prDateTimeIsLeapYear(year) ? 21 : 22);
    };
    if (days < chaitra(gregorianYear))
        --gregorianYear;
    int64_t dayOfYear = days - chaitra(gregorianYear);
    uint32_t first = prDateTimeIsLeapYear(gregorianYear) ? 31 : 30;
    uint32_t month = 1;
    if (dayOfYear >= first) {
        dayOfYear -= first;
        if (dayOfYear < 5 * 31) {
            month = 2 + uint32_t(dayOfYear / 31);
            dayOfYear %= 31;
        } else {
            dayOfYear -= 5 * 31;
            month = 7 + uint32_t(dayOfYear / 30);
            dayOfYear %= 30;
        }
    }
    return Ymd{gregorianYear - 78, month, uint32_t(dayOfYear + 1)};
}

// ---------------------------------------------------------------------------------------------------------------------
// Eras

// Sets the era and its year of a calendar of two eras: `after`, which counts from the calendar's year 1, and `before`,
// which counts back from the year before it, as 1 BCE does.
void twoEras(PrIntlCalendarDate* date, uint16_t after, uint16_t before) {
    if (date->extendedYear >= 1) {
        date->era = after;
        date->year = date->extendedYear;
    } else {
        date->era = before;
        date->year = 1 - date->extendedYear;
    }
}

// Sets the Japanese era that a day is in, the last whose first day is no later, and its year. A day before the first is
// in the Gregorian calendar's eras.
void japaneseEra(PrIntlCalendarDate* date, int64_t days) {
    uint32_t at = partitionPoint(0, kIntlJapaneseEraCount, [&](uint32_t i) { return kIntlJapaneseEraStarts[i] <= days; });
    if (at == 0) {
        twoEras(date, 1, 0);
        return;
    }
    date->era = uint16_t(kIntlJapaneseEraFirst + at - 1);
    date->year = date->extendedYear - prDateTimeFromDays(kIntlJapaneseEraStarts[at - 1]).year + 1;
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

bool prIntlCalendarIsAvailable(PrCalendar calendar) {
    switch (calendar) {
        case PrCalendar_Buddhist:
        case PrCalendar_Coptic:
        case PrCalendar_Ethioaa:
        case PrCalendar_Ethiopic:
        case PrCalendar_Gregory:
        case PrCalendar_Hebrew:
        case PrCalendar_Indian:
        case PrCalendar_IslamicCivil:
        case PrCalendar_IslamicTbla:
        case PrCalendar_Iso8601:
        case PrCalendar_Japanese:
        case PrCalendar_Persian:
        case PrCalendar_Roc: return true;
        default: return false;
    }
}

PrCalendar prIntlCalendarAvailable(PrCalendar calendar) {
    if (prIntlCalendarIsAvailable(calendar))
        return calendar;
    if (calendar == PrCalendar_Islamic || calendar == PrCalendar_IslamicRgsa || calendar == PrCalendar_IslamicUmalqura)
        return PrCalendar_IslamicCivil;
    return PrCalendar_Gregory;
}

PrIntlCalendarDate prIntlCalendarDateFromDays(PrCalendar calendar, int64_t days) {
    PR_ASSERT(prIntlCalendarIsAvailable(calendar));
    Ymd ymd = {};
    switch (calendar) {
        case PrCalendar_Coptic: ymd = copticOf(days, kCopticEpoch); break;
        case PrCalendar_Ethioaa:
        case PrCalendar_Ethiopic: ymd = copticOf(days, kEthiopicEpoch); break;
        case PrCalendar_Hebrew: ymd = hebrewOf(days); break;
        case PrCalendar_Indian: ymd = indianOf(days); break;
        case PrCalendar_IslamicCivil: ymd = islamicOf(days, kIslamicCivilEpoch); break;
        case PrCalendar_IslamicTbla: ymd = islamicOf(days, kIslamicTblaEpoch); break;
        case PrCalendar_Persian: ymd = persianOf(days); break;
        default: ymd = gregorianOf(days); break;
    }
    PrIntlCalendarDate date = {
        .year = ymd.year,
        .extendedYear = ymd.year,
        .month = uint8_t(ymd.month),
        .monthCode = uint8_t(ymd.month),
        .monthName = uint8_t(ymd.month),
        .day = uint8_t(ymd.day),
        .weekday = prDateTimeWeekdayFromDays(days),
    };
    switch (calendar) {
        case PrCalendar_Gregory:
        case PrCalendar_Iso8601: twoEras(&date, 1, 0); break;
        case PrCalendar_Buddhist:
            date.extendedYear = ymd.year + 543;
            date.year = date.extendedYear;
            break;
        case PrCalendar_Roc:
            date.extendedYear = ymd.year - 1911;
            twoEras(&date, 1, 0);
            break;
        case PrCalendar_Japanese: japaneseEra(&date, days); break;
        // Coptic has the one era, its era 1, which counts back from its year 1 as 0 and less.
        case PrCalendar_Coptic: date.era = 1; break;
        // The Islamic calendars' era of their year 1 is their era 0.
        case PrCalendar_IslamicCivil:
        case PrCalendar_IslamicTbla: twoEras(&date, 0, 1); break;
        case PrCalendar_Ethiopic:
            if (ymd.year < 1) {
                date.era = 0;
                date.year = ymd.year + kAmeteAlemYears;
            } else {
                date.era = 1;
            }
            break;
        case PrCalendar_Ethioaa:
            date.extendedYear = ymd.year + kAmeteAlemYears;
            date.year = date.extendedYear;
            break;
        case PrCalendar_Hebrew: {
            // The year begins with Tishri, the 7th month from Nisan, and a leap year's Adar I is M05L.
            bool leap = hebrewLeap(ymd.year);
            uint32_t m = ymd.month;
            uint32_t ordinal = m >= 7 ? m - 6 : m + (leap ? 7 : 6);
            date.month = uint8_t(ordinal);
            date.leapYear = leap;
            if (m >= 7 && m <= 11) {
                date.monthCode = uint8_t(m - 6);
                date.monthName = uint8_t(m - 6);
            } else if (m == 12 && leap) {
                date.monthCode = 5;
                date.leapMonth = true;
                date.monthName = 6;
            } else if (m == 12 || m == 13) {
                date.monthCode = 6;
                date.monthName = 7;
            } else {
                date.monthCode = uint8_t(m + 6);
                date.monthName = uint8_t(m + 7);
            }
            break;
        }
        default: break;
    }
    return date;
}

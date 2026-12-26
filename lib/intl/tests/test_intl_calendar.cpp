#include "pr/intl_calendar.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// The day of a Gregorian date.
int64_t dayOf(int64_t year, uint8_t month, uint8_t day) {
    return prDateTimeToDays(PrDateTime{.year = year, .month = month, .day = day});
}

// Checks the era, the year of the era, the ordinal month and the day of a Gregorian date in `calendar`.
void check(PrCalendar calendar, int64_t year, uint8_t month, uint8_t day, uint16_t era, int64_t eraYear,
        uint8_t ordinal, uint8_t dayOfMonth) {
    PrIntlCalendarDate date = prIntlCalendarDateFromDays(calendar, dayOf(year, month, day));
    INFO(prCalendarType(calendar));
    CHECK(date.era == era);
    CHECK(date.year == eraYear);
    CHECK(date.month == ordinal);
    CHECK(date.day == dayOfMonth);
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the calendars over the Gregorian year count it from their own epochs and eras") {
    check(PrCalendar_Gregory, 2026, 11, 24, 1, 2026, 11, 24);
    check(PrCalendar_Gregory, 0, 6, 1, 0, 1, 6, 1);
    check(PrCalendar_Iso8601, 2026, 11, 24, 1, 2026, 11, 24);
    check(PrCalendar_Buddhist, 2026, 11, 24, 0, 2569, 11, 24);
    check(PrCalendar_Roc, 2026, 11, 24, 1, 115, 11, 24);
    check(PrCalendar_Roc, 1911, 6, 1, 0, 1, 6, 1);
    // Heisei's last day, and Reiwa's first.
    check(PrCalendar_Japanese, 2019, 4, 30, 235, 31, 4, 30);
    check(PrCalendar_Japanese, 2019, 5, 1, 236, 1, 5, 1);
    // Meiji's first day, and the day before it, which is in the Gregorian era.
    check(PrCalendar_Japanese, 1868, 10, 23, 232, 1, 10, 23);
    check(PrCalendar_Japanese, 1868, 10, 22, 1, 1868, 10, 22);
    check(PrCalendar_Japanese, 0, 6, 1, 0, 1, 6, 1);
}

TEST_CASE("the arithmetic calendars begin their years and months on their own days") {
    check(PrCalendar_Coptic, 2026, 9, 11, 1, 1743, 1, 1);
    check(PrCalendar_Ethiopic, 2026, 9, 11, 1, 2019, 1, 1);
    check(PrCalendar_Ethioaa, 2026, 9, 11, 0, 7519, 1, 1);
    check(PrCalendar_Indian, 2026, 3, 22, 0, 1948, 1, 1);
    check(PrCalendar_Persian, 2026, 3, 21, 0, 1405, 1, 1);
    check(PrCalendar_Persian, 2026, 3, 20, 0, 1404, 12, 29);
    check(PrCalendar_IslamicCivil, 2026, 11, 24, 0, 1448, 6, 13);
    check(PrCalendar_IslamicTbla, 2026, 11, 24, 0, 1448, 6, 14);
    // A year before the Hijra is a year of its era before it.
    PrIntlCalendarDate before = prIntlCalendarDateFromDays(PrCalendar_IslamicCivil, dayOf(600, 1, 1));
    CHECK(before.era == 1);
    CHECK(before.extendedYear == 1 - before.year);
}

TEST_CASE("the Hebrew year begins with Tishri, and a leap year's Adar I is a leap month before Adar II") {
    // Rosh Hashanah 5785.
    PrIntlCalendarDate tishri = prIntlCalendarDateFromDays(PrCalendar_Hebrew, dayOf(2024, 10, 3));
    CHECK(tishri.year == 5785);
    CHECK(tishri.month == 1);
    CHECK(tishri.day == 1);
    PrIntlCalendarDate adarI = prIntlCalendarDateFromDays(PrCalendar_Hebrew, dayOf(2024, 2, 20));
    CHECK(adarI.year == 5784);
    CHECK(adarI.month == 6);
    CHECK(adarI.monthCode == 5);
    CHECK(adarI.leapMonth);
    CHECK(adarI.monthName == 6);
    CHECK(adarI.day == 11);
    PrIntlCalendarDate adarII = prIntlCalendarDateFromDays(PrCalendar_Hebrew, dayOf(2024, 3, 20));
    CHECK(adarII.month == 7);
    CHECK(adarII.monthCode == 6);
    CHECK(!adarII.leapMonth);
    CHECK(adarII.monthName == 7);
    CHECK(adarII.leapYear);
    CHECK(adarII.day == 10);
    // 5785 is a common year, whose Adar is the sixth month, and Nisan the seventh.
    PrIntlCalendarDate nisan = prIntlCalendarDateFromDays(PrCalendar_Hebrew, dayOf(2025, 4, 13));
    CHECK(nisan.month == 7);
    CHECK(nisan.monthCode == 7);
    CHECK(nisan.monthName == 8);
    CHECK(!nisan.leapYear);
}

TEST_CASE("a calendar that lib/intl does not compute is formatted as an available one") {
    CHECK(prIntlCalendarAvailable(PrCalendar_Persian) == PrCalendar_Persian);
    CHECK(prIntlCalendarAvailable(PrCalendar_IslamicUmalqura) == PrCalendar_IslamicCivil);
    CHECK(prIntlCalendarAvailable(PrCalendar_Islamic) == PrCalendar_IslamicCivil);
    CHECK(prIntlCalendarAvailable(PrCalendar_Chinese) == PrCalendar_Gregory);
    CHECK(prIntlCalendarAvailable(PrCalendar_None) == PrCalendar_Gregory);
    CHECK(!prIntlCalendarIsAvailable(PrCalendar_Dangi));
}

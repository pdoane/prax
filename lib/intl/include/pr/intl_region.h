// The conventions of regions, as CLDR's supplemental data gives them: the calendars that a region prefers, the hour
// cycle of its clocks, and its week. A region that the data does not name follows the world's (001).
//
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Calendar_Preference_Data
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Time_Data
// uts35 - https://www.unicode.org/reports/tr35/tr35-dates.html#Week_Data

#pragma once

#include "pr/base.h"
#include "pr/date_time.h"
#include "pr/locale.h"
#include "pr/locale_preferences.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes up to `capacity` of the calendars that a region prefers to `out`, the most preferred first, and returns their
// total, which is at least one.
uint32_t prIntlRegionCalendars(PrRegion region, PrCalendar* PR_NULLABLE out, uint32_t capacity);

// The hour cycles of clocks: the one that they keep, and the ones that they keep when they count 12 hours, h11 or h12,
// and when they count 24, h23 or h24.
typedef struct PrIntlHourCycles {
    PrHourCycle preferred;
    PrHourCycle twelveHour;
    PrHourCycle twentyFourHour;
} PrIntlHourCycles;

// Returns the hour cycles of clocks of a language in a region: the language's own there where the data gives them, else
// the region's (UTS #35, "Time Data").
PrIntlHourCycles prIntlRegionHourCycles(PrRegion region, PrLanguage language);

// A region's week: the day that it starts on, the days that its weekend starts and ends on, which wraps past Saturday
// where it ends before it starts, and the fewest days of a year that its first week has.
PR_NO_PADDING_BEGIN
typedef struct PrIntlWeek {
    PrDateTimeWeekday firstDay;
    PrDateTimeWeekday weekendStart;
    PrDateTimeWeekday weekendEnd;
    uint8_t minimalDays;
} PrIntlWeek;
PR_NO_PADDING_END

// Returns a region's week.
PrIntlWeek prIntlRegionWeek(PrRegion region);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

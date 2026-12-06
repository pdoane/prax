// The harness of the intl-calendars suite (tools/suite/intl/calendars.py): the dates of a calendar of lib/intl
// (pr/intl_calendar.h) through a run of Gregorian years.
//
//     intl_calendars <calendar> <first year> <last year>
//
// prints a line for each Gregorian year, `<year>|<run>;<run>;...`, where a run is `<day of the year>,<era>,<year>,
// <month>,<day>`: the year's first day, and each day after it whose era, year or month differs from the day before's,
// or whose day is not the next. The days of a run between its first and the next run's are the days after its first, so
// that two lines that are equal agree on every day of the year.

#include "pr/date_time.h"
#include "pr/integer.h"
#include "pr/intl_calendar.h"
#include "pr/locale_preferences.h"
#include "pr/print.h"
#include "pr/string.h"

using namespace pr;

int main(int argc, char** argv) {
    if (argc != 4) {
        printError("usage: intl_calendars <calendar> <first year> <last year>\n");
        return 2;
    }
    PrCalendar calendar = prCalendarFromType(PrStringView(argv[1]));
    int64_t first = 0;
    int64_t last = 0;
    PrStringView firstText = argv[2];
    PrStringView lastText = argv[3];
    if (calendar == PrCalendar_None || !prIntlCalendarIsAvailable(calendar) ||
            !prI64Parse(firstText.data, firstText.size, &first, 10) || !prI64Parse(lastText.data, lastText.size, &last, 10)) {
        printError("intl_calendars: no computed calendar or no years given\n");
        return 2;
    }
    for (int64_t year = first; year <= last; ++year) {
        int64_t start = prDateTimeToDays(PrDateTime{.year = year, .month = 1, .day = 1});
        int64_t end = prDateTimeToDays(PrDateTime{.year = year + 1, .month = 1, .day = 1});
        String line = format("{}|", year);
        PrIntlCalendarDate previous = {};
        for (int64_t day = start; day < end; ++day) {
            PrIntlCalendarDate date = prIntlCalendarDateFromDays(calendar, day);
            bool continues = day > start && date.era == previous.era && date.year == previous.year &&
                date.month == previous.month && date.day == previous.day + 1;
            if (!continues)
                line = format("{}{},{},{},{},{};", line, day - start, date.era, date.year, date.month, date.day);
            previous = date;
        }
        print("{}\n", line);
    }
    return 0;
}

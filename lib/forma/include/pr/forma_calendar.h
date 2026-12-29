// Forma's calendar: a month of days to choose one from, by the pointer or the keys.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A day that is none, as when no day is chosen. A day is otherwise the days since 1970-01-01 (prDateTimeToDays).
#define kPrFormaDayNone INT64_MIN

// A calendar: its key, the chosen day, which the calendar reads and writes in the call that creates it, or
// kPrFormaDayNone, the day that is today (prTimeZoneDateTime), its name, and whether it is disabled.
typedef struct PrFormaCalendar {
    PrUiKey key;
    int64_t* day;
    int64_t today;
    PrStringView name;
    bool disabled;
} PrFormaCalendar;

// Creates a calendar: the grid of a month's days, in weeks that start on the day that the forma's locale starts them
// on, under the month's name and the buttons that show the month before and after. It shows the month of the chosen
// day, or of today, and marks both. The days of the months beside it fill its first and last weeks.
//
// One day is focusable, the chosen day where it is shown, and the arrows move focus by a day or a week, Home and End to
// the start or the end of the week, Page Up and Page Down by a month, and with Shift by a year, showing the month that
// focus moves to. A press, or Enter or Space, chooses a day, as one edit gesture (prUiEdit). Returns the calendar.
PrLayoutNode prFormaCalendar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCalendar calendar);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

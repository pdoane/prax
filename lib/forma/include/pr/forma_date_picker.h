// Forma's date picker: a control that shows a day, and opens a calendar to choose it from.

#pragma once

#include "pr/forma_calendar.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A date picker: its key, the chosen day, which the picker reads and writes in the call that creates it, or
// kPrFormaDayNone, the day that is today (prTimeZoneDateTime), the text shown while no day is chosen, its name, or none
// for the label of the field that it is created in, its size, and whether its day is not valid or it is disabled.
typedef struct PrFormaDatePicker {
    PrUiKey key;
    int64_t* day;
    int64_t today;
    PrStringView placeholder;
    PrStringView name;
    PrFormaSize size;
    bool invalid;
    bool disabled;
} PrFormaDatePicker;

// Creates a date picker: a control that fills the width of its parent and shows the chosen day, written in the forma's
// locale, and returns it. Activating it opens a calendar below it (prFormaCalendar), with focus on the chosen day, or
// today. Choosing a day closes it, and so do Escape and a press outside it, and focus goes back to the control.
PrLayoutNode prFormaDatePicker(PrUiBuilder* builder, PrLayoutNode parent, PrFormaDatePicker picker);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

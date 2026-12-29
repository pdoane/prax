// Forma's select: a control that shows the chosen one of a list of options, and opens the list to choose another. A
// select whose list virtualizes chooses among options past counting, as it creates only the options near what the list
// shows (prFormaVirtualList).

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A select: the label of the chosen option, or empty for none, the text shown while none is chosen, its name, or none
// for the label of the field that it is created in, its size, whether its value is invalid or it is disabled, whether
// its list virtualizes, and for one that does, about how tall each option is, or 0 for a small control's height, and
// the index of the chosen option, where the list opens.
typedef struct PrFormaSelect {
    PrUiKey key;
    PrStringView value;
    PrStringView placeholder;
    PrStringView name;
    PrFormaSize size;
    bool invalid;
    bool disabled;
    bool virtualized;
    float rowSize;                  // px
    uint32_t chosen;
} PrFormaSelect;

// Creates a select: a control that fills the width of its parent and shows the chosen value, and, while it is open, the
// list of its options, which floats below it. Returns the list, which the caller fills with options, or with the
// options of its window if it virtualizes, or none while the select is closed. Activating the control, or Down, Up, or
// Alt and Down on it, opens the list, which takes the select's name. Focus enters the list at the chosen option, which
// scrolls into view, and Up, Down, Home and End move it among the options, and in a list that virtualizes, the page
// keys by what it shows. Choosing an option, Escape, Alt and Up, Tab or a press outside closes the list, and focus goes
// back to the control. A list taller than its room scrolls.
PrLayoutNode prFormaSelect(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSelect select);

// An option of a select's list: its key, which is not zero, its index among the list's options, which a list that
// virtualizes places it by, its label, whether it is the chosen one, and whether it is disabled.
typedef struct PrFormaSelectOption {
    PrUiKey key;
    uint32_t index;
    PrStringView label;
    bool selected;
    bool disabled;
} PrFormaSelectOption;

// Creates an option in `list`, a select's list, marked while it is the chosen one. Activating it closes the list, and
// the caller chooses it (prFormaActivated).
PrLayoutNode prFormaSelectOption(PrUiBuilder* builder, PrLayoutNode list, PrFormaSelectOption option);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

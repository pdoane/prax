// Forma's combobox: a text field that suggests options for its text from a list below it. A combobox whose list
// virtualizes suggests options past counting, as it creates only the options near what the list shows
// (prFormaVirtualList).

#pragma once

#include "pr/forma.h"
#include "pr/forma_text_field.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A combobox: its key, its text, which the caller holds and passes in each round, the text shown faint while the text
// is empty, its name, or none for the label of the field that it is created in, its size, whether its text is not valid
// or it is disabled, whether its list virtualizes, and for one that does, about how tall each option is, or 0 for a
// small control's height.
typedef struct PrFormaCombobox {
    PrUiKey key;
    PrStringView text;
    PrStringView placeholder;
    PrStringView name;
    PrFormaSize size;
    bool invalid;
    bool disabled;
    bool virtualized;
    float rowSize;                  // px
} PrFormaCombobox;

// Creates a combobox: a text field that fills the width of its parent, and, while it is open, the list of the options
// that the caller suggests for its text, which floats below it. Returns the list, which the caller fills with options,
// or with the options of its window if it virtualizes, or none while the combobox is closed, and writes what the user
// did to its text to `change`, if it is not null.
//
// Focus stays in the field, and moving focus to it opens nothing. Typing opens the list with its first option active,
// and Down does too, and a click in the field, or Alt and Down, opens it with none active. The chevron at the field's
// end opens and closes the list. Down and Up make the next or the previous option active, wrapping, past those that are
// disabled, and the pointer makes the option that it moves onto active. Enter chooses the active option, as a press on
// an option does. Choosing an option, Escape, Alt and Up, a press outside, or focus leaving the field closes the list.
// A list taller than its room scrolls.
PrLayoutNode prFormaCombobox(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCombobox combobox,
    PrFormaTextChange* PR_NULLABLE change);

// An option of a combobox's list: its key, which is not zero, its index among the list's options, which a list that
// virtualizes places it by, its label, whether it is the chosen one, and whether it is disabled.
typedef struct PrFormaComboboxOption {
    PrUiKey key;
    uint32_t index;
    PrStringView label;
    bool selected;
    bool disabled;
} PrFormaComboboxOption;

// Creates an option in `list`, a combobox's list, lit while it is active and marked while it is the chosen one.
// Choosing it closes the list, and the caller chooses it (prFormaActivated), as by taking its label for the text.
PrLayoutNode prFormaComboboxOption(PrUiBuilder* builder, PrLayoutNode list, PrFormaComboboxOption option);

// Creates the text that a combobox's list shows in place of options, as while none matches the combobox's text.
PrLayoutNode prFormaComboboxEmpty(PrUiBuilder* builder, PrLayoutNode list, PrStringView text);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// Forma's field: a control with its label, a description, and what is wrong with its value.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A field around one control: its key, its label, the text that describes it, what is wrong with the control's value,
// which replaces the description and marks the control invalid, whether a value is required, and whether the field is
// disabled.
typedef struct PrFormaField {
    PrUiKey key;
    PrStringView label;
    PrStringView description;
    PrStringView error;
    bool required;
    bool disabled;
} PrFormaField;

// Creates a field, a column of its label, its control and its message, as wide as its parent gives it, and returns the
// node that the caller creates the control under: a text field, a text area, a slider, a checkbox or a switch. The
// control takes the field's label as its name and its message as its description, and the error marks it invalid. A
// click on the label focuses the control, or flips a checkbox's or a switch's flag.
PrLayoutNode prFormaField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaField field);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

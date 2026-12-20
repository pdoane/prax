// Forma's number field: a number that the user types, or steps up and down by its buttons and the arrow keys.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The number that a number field shows and edits: its key, the number, which the field reads and writes in the call
// that creates it, its range, from `min` to `max`, or none where `max` is not above `min`, the step that its buttons
// and the arrow keys move it by, or zero for one of the last digit that it shows, the fraction digits that it shows,
// whether it shows the number as a percent, as 0.25 shows as 25%, its name, or none for the label of the field that it
// is created in, its size, whether the number is not valid, and whether it is disabled.
typedef struct PrFormaNumberField {
    PrUiKey key;
    double* value;
    double min;
    double max;
    double step;
    uint8_t fractionDigits;
    bool percent;
    PrStringView name;
    PrFormaSize size;
    bool invalid;
    bool disabled;
} PrFormaNumberField;

// Creates a number field, as wide as its parent gives it, with a button at its start that steps the number down and one
// at its end that steps it up, and returns its text. The number shows as the locale writes it, and the user types it as
// the locale writes it, which the field reads as Enter is pressed or as focus leaves it, within the range, or else goes
// back to the number. Up and Down step the number, Page Up and Page Down by ten steps, and Home and End go to either
// end of the range, if it has one; a step from a number between steps goes to the next one. A press on a button steps
// once and then again while it is held, and leaves focus where it is. Each step is one edit gesture (prUiEdit).
PrLayoutNode prFormaNumberField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaNumberField field);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

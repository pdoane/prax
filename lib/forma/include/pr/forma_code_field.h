// Forma's code field: a row of boxes, one for each character of a short code, as one sent to the user to sign in.

#pragma once

#include "pr/forma_text_field.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The most characters that a code field takes.
#define kPrFormaCodeLengthMax 16

// A code field: its key, its text, which the caller holds and passes in each round, the characters that it takes, 6 for
// 0, up to kPrFormaCodeLengthMax, how many boxes go in a group, with a dash between groups, or 0 for one group, its
// name, or none for the label of the field that it is created in, whether it takes letters as well as digits, and
// whether its text is not valid or it is disabled.
typedef struct PrFormaCodeField {
    PrUiKey key;
    PrStringView text;
    uint32_t length;
    uint32_t group;
    PrStringView name;
    bool letters;
    bool invalid;
    bool disabled;
} PrFormaCodeField;

// Creates a code field: a box for each character of the code, left to right in any direction of text, the next one to
// fill lit while it has focus. Typing or pasting fills the boxes, keeping the digits, and the ASCII letters if it takes
// them, of what is typed, up to its length, and Backspace empties the last. Writes what the user did to its text to
// `change`, if it is not null, and returns the field. On a touch screen it asks for a number pad, and offers a code
// that the system received, unless it takes letters.
PrLayoutNode prFormaCodeField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCodeField code,
    PrFormaTextChange* PR_NULLABLE change);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

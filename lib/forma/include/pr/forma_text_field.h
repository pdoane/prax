// Forma's text field: one line of text that the user edits.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a text field edits: its key, its text, which the caller holds and passes in each round, the text shown faint
// while the text is empty, its name, or none for the label of the field that it is created in, or else its placeholder,
// the kind of text, which chooses the on-screen keyboard, its size, whether the text is not valid, which outlines the
// field in the danger color, and whether it is disabled.
typedef struct PrFormaTextField {
    PrUiKey key;
    PrStringView text;
    PrStringView placeholder;
    PrStringView name;
    PrAppTextInputKind kind;
    PrFormaSize size;
    bool invalid;
    bool disabled;
} PrFormaTextField;

// What the user did to the text of a text field or a text area in the current round: whether they changed it, and the
// new text, which is valid until the round ends, and which the caller takes as its text.
typedef struct PrFormaTextChange {
    bool changed;
    PrStringView text;
} PrFormaTextChange;

// Creates a text field, as wide as its parent gives it, and writes what the user did to its text to `change`, if it is
// not null.
PrLayoutNode prFormaTextField(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTextField field,
    PrFormaTextChange* PR_NULLABLE change);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

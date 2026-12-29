// Forma's text area: lines of text that the user edits.

#pragma once

#include "pr/forma.h"
#include "pr/forma_text_field.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a text area edits: its key, its text, which the caller holds and passes in each round, the text shown faint
// while the text is empty, its name, or none for the label of the field that it is created in, or else its placeholder,
// the number of lines that it is tall, or zero for three, whether the text is not valid, and whether it is disabled.
typedef struct PrFormaTextArea {
    PrUiKey key;
    PrStringView text;
    PrStringView placeholder;
    PrStringView name;
    uint32_t rows;
    bool invalid;
    bool disabled;
} PrFormaTextArea;

// Creates a text area, as wide as its parent gives it, which grows with its text, and writes what the user did to its
// text to `change`, if it is not null. Return inserts a line.
PrLayoutNode prFormaTextArea(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTextArea area,
    PrFormaTextChange* PR_NULLABLE change);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

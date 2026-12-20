// Forma's checkbox.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A flag that a checkbox shows and flips: its key, the flag, which the checkbox reads and writes in the call that
// creates it, its label, its name, or none for its label, whether it stands for flags of which only some are set, and
// whether it is disabled.
typedef struct PrFormaCheckbox {
    PrUiKey key;
    bool* value;
    PrStringView label;
    PrStringView name;
    bool mixed;
    bool disabled;
} PrFormaCheckbox;

// Creates a checkbox: a row of the box and the label, which flips the flag when it is activated and reports the edit
// (prUiEdit). A mixed checkbox shows a dash in place of its flag, as a checkbox that selects all of a list's rows does
// while only some are selected, and activating it sets the flag.
PrLayoutNode prFormaCheckbox(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCheckbox checkbox);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

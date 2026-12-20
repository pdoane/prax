// Forma's button group: buttons, and other controls, joined in a row or a column, as a toolbar's or a split button's.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A button group: its key, its name, which says what its controls are for, and whether it runs in a row or a column.
typedef struct PrFormaButtonGroup {
    PrUiKey key;
    PrStringView name;
    PrFormaOrientation orientation;
} PrFormaButtonGroup;

// Creates a button group, and returns it. The caller creates its controls in it, as buttons, text fields and selects,
// which the group joins once the build has created them: they round only the corners at the group's ends, and two
// controls side by side share the border between them. Tab reaches each control in turn.
PrLayoutNode prFormaButtonGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaButtonGroup group);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

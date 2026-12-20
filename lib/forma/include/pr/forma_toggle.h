// Forma's toggle: a button that stays pressed or not.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The state that a toggle shows and flips: its key, whether it is pressed, which the toggle reads and writes in the
// call that creates it, its label, the icon before it, or none, whether it shows only its icon, a square that the label
// names, and whether it is disabled.
typedef struct PrFormaToggle {
    PrUiKey key;
    bool* pressed;
    PrStringView label;
    PrIconKind icon;
    bool iconOnly;
    bool disabled;
} PrFormaToggle;

// How a toggle looks: its size, and whether it is outlined while it is not pressed.
typedef struct PrFormaToggleStyle {
    PrFormaSize size;
    bool outline;
} PrFormaToggleStyle;

// Creates a toggle, which flips its state when it is activated and reports the edit (prUiEdit).
PrLayoutNode prFormaToggle(PrUiBuilder* builder, PrLayoutNode parent, PrFormaToggle toggle, PrFormaToggleStyle style);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

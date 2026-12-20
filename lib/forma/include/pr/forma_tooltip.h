// Forma's tooltip: a short label that names or explains an element, shown while the pointer rests on it or the keyboard
// focuses it.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A tooltip: its key among what floats from its anchor, its text, the shortcut of what the anchor does, shown faint
// after the text, or none, and the side of the anchor it shows on.
typedef struct PrFormaTooltip {
    PrUiKey key;
    PrStringView text;
    PrStringView shortcut;
    PrFormaSide side;
} PrFormaTooltip;

// Creates the tooltip of `anchor`, and returns it while it shows, or none. It shows once the pointer has rested on the
// anchor for a moment, and while the anchor has visible focus, and hides as the anchor is pressed. Escape hides it
// until the pointer and the focus leave the anchor. Its text describes the anchor, whether it shows or not.
PrLayoutNode prFormaTooltip(PrUiBuilder* builder, PrLayoutNode anchor, PrFormaTooltip tooltip);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

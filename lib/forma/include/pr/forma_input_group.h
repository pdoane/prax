// Forma's input group: a text field or a text area with addons in its frame, as icons, text and buttons beside the text
// or above and below it.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An input group: its key, the size of its text, whether its text is not valid, which outlines the group in the danger
// color, and whether it is disabled.
typedef struct PrFormaInputGroup {
    PrUiKey key;
    PrFormaSize size;
    bool invalid;
    bool disabled;
} PrFormaInputGroup;

// Creates an input group, and returns it. The caller creates in it, in the order that they show, its addons and one
// text field or text area, which the group frames: the text takes the group's size and states, and the room that the
// addons leave, and the group shows the text's focus. A press on the group away from its controls focuses the text. In
// a field, the group is the field's control, and its text takes the field's label.
PrLayoutNode prFormaInputGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaInputGroup group);

// An addon of an input group: its key, and the side of the text that it is on: its start or its end, or a line of its
// own above or below it.
typedef struct PrFormaInputAddon {
    PrUiKey key;
    PrFormaSide side;
} PrFormaInputAddon;

// Creates an addon of `group`, and returns it. The caller creates in it what it shows, as icons, text, keys and small
// buttons, which it shows in the muted text color.
PrLayoutNode prFormaInputAddon(PrUiBuilder* builder, PrLayoutNode group, PrFormaInputAddon addon);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

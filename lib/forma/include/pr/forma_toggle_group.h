// Forma's toggle group: a row of toggles, of which one or several are pressed.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A toggle group: its key, its name, the size of its items, and whether it is disabled.
typedef struct PrFormaToggleGroup {
    PrUiKey key;
    PrStringView name;
    PrFormaSize size;
    bool disabled;
} PrFormaToggleGroup;

// Creates a toggle group, which is one stop of Tab traversal: the item that last had focus, or else the first. The
// arrow keys move focus among the items, wrapping at either end, and Home and End to the first and the last. Moving
// focus presses nothing: an item is pressed or released as it is activated, which the caller decides, letting one item
// or several be pressed.
PrLayoutNode prFormaToggleGroup(PrUiBuilder* builder, PrLayoutNode parent, PrFormaToggleGroup group);

// An item of a toggle group: its key, its label, the icon before it, or none, whether it shows only its icon, a square
// that the label names, whether it is pressed, and whether it is disabled.
typedef struct PrFormaToggleItem {
    PrUiKey key;
    PrStringView label;
    PrIconKind icon;
    bool iconOnly;
    bool pressed;
    bool disabled;
} PrFormaToggleItem;

// Creates an item of `group`, which must be a toggle group itself. The caller presses or releases it when it is
// activated (prFormaActivated).
PrLayoutNode prFormaToggleItem(PrUiBuilder* builder, PrLayoutNode group, PrFormaToggleItem item);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// Forma's button.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a button looks: outlined on the surface, filled with the accent for the one action that a view leads with,
// without a background until the pointer is over it, or filled with the danger color for an action that destroys.
enum {
    PrFormaButtonVariant_Secondary,
    PrFormaButtonVariant_Primary,
    PrFormaButtonVariant_Ghost,
    PrFormaButtonVariant_Danger,
};
typedef uint8_t PrFormaButtonVariant;

// What a button shows: its key, its label, the icon before it, or none, whether it shows only its icon, a square that
// the label names, as a toolbar's buttons do, and whether it is disabled.
typedef struct PrFormaButton {
    PrUiKey key;
    PrStringView label;
    PrIconKind icon;
    bool iconOnly;
    bool disabled;
} PrFormaButton;

// How a button looks.
typedef struct PrFormaButtonStyle {
    PrFormaButtonVariant variant;
    PrFormaSize size;
} PrFormaButtonStyle;

// Creates a button that shows its label, and returns its node, under which the caller may put an icon after the label.
// The caller asks whether it was activated (prFormaActivated).
PrLayoutNode prFormaButton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaButton button, PrFormaButtonStyle style);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

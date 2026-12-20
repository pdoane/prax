// Forma's icon: a glyph of the icon set (pr/icon.h), in the color of the text around it.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An icon: its key, the glyph, its side in px, or zero for the forma's icon size, and the label that names it, or none
// for an icon beside text that says what it means.
typedef struct PrFormaIcon {
    PrUiKey key;
    PrIconKind icon;
    float size;
    PrStringView label;
} PrFormaIcon;

// Creates an icon, a square in the color of the text around it, which the caller sets on the icon's node or around it.
// An icon with a label is an image that the label names. One without is decoration, which declares nothing.
PrLayoutNode prFormaIcon(PrUiBuilder* builder, PrLayoutNode parent, PrFormaIcon icon);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

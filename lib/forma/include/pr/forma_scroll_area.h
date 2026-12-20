// Forma's scroll area: a region of fixed size whose content scrolls within it, as a long list of tags or a row of
// cards, under thin scrollbars in the theme's colors.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The axes that a scroll area's content scrolls along.
enum {
    PrFormaScrollAxes_Vertical,
    PrFormaScrollAxes_Horizontal,
    PrFormaScrollAxes_Both,
};
typedef uint8_t PrFormaScrollAxes;

// A scroll area: its name, which says what its content is, the axes that it scrolls along, and its extent in px, or 0
// along an axis for the extent that its parent gives it.
typedef struct PrFormaScrollArea {
    PrUiKey key;
    PrStringView name;
    PrFormaScrollAxes axes;
    float width;
    float height;
} PrFormaScrollArea;

// Creates a scroll area, and returns it, which the caller fills. While its content overflows it, it is a stop of Tab
// traversal, where the arrow keys, Page Up and Page Down, Home and End scroll it, so that the keyboard reaches what the
// pointer would scroll to.
PrLayoutNode prFormaScrollArea(PrUiBuilder* builder, PrLayoutNode parent, PrFormaScrollArea area);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// Forma's sheet: a dialog against an edge of the window, as a panel of settings slides in from the side, or a drawer
// rises from the bottom.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A sheet: whether it is open, bound to the caller's state, the control that opens it, or none, its title and the
// description below it, the edge of the window it is against, the bottom by default, as a drawer is, and its width at
// the start or the end, or its greatest height at the top or the bottom, in px, or 0 for the default.
typedef struct PrFormaSheet {
    PrUiKey key;
    bool* open;
    PrLayoutNode trigger;
    PrStringView title;
    PrStringView description;
    PrFormaSide side;
    float size;
} PrFormaSheet;

// Creates the sheet, against the edge of the window that shows `parent`, over a scrim that dims the rest, and returns
// its body, a column below its title that fills the sheet and scrolls, or none while it is closed. It slides in from
// its edge as it opens. It is a modal dialog as prFormaDialog creates one: nothing beneath it takes input, Tab stays
// within it, Escape, a press on the scrim and its close button close it, focus goes back to where it was, and its
// trigger declares that it opens it. A drawer at the bottom also follows a drag down from anywhere in it but its
// controls, and closes if the drag lets go past a quarter of its height, or flings it down. Its actions go in a footer
// at its bottom (prFormaDialogFooter).
PrLayoutNode prFormaSheet(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSheet sheet);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

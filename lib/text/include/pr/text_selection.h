// Selection in shown text, over its geometry (pr/text_geometry.h): a selection's ends, how motion moves and extends it,
// and the units that a press selects at a point and a drag after it keeps whole. A selection's text and highlight are
// those of its range (prTextRangeText, prTextRangeRects).

#pragma once

#include "pr/text_geometry.h"
#include "pr/text_motion.h"
#include "pr/text_unit.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The text between the anchor, where the selection started, and the focus, where it ends and the caret stands. The
// focus is at the anchor if nothing is selected. Either may come first in the order of the text.
typedef struct PrTextSelection {
    PrTextPosition anchor;
    PrTextPosition focus;

    // The position along the line that motion between lines keeps, in the units of `along`, used if `hasGoal` is true.
    float goal;
    bool hasGoal;
} PrTextSelection;

// Returns true if the selection holds no text: its ends are at one offset of one node.
bool prTextSelectionIsCollapsed(PrTextSelection selection);

// Writes the ends of the selection in the order of the text.
void prTextSelectionRange(const PrTextGeometry* geometry, PrTextSelection selection, PrTextPosition* start,
    PrTextPosition* end);

// What a motion does to a selection's anchor.
enum {
    PrTextSelectionMove_Collapse,   // the anchor moves with the focus
    PrTextSelectionMove_Extend,     // the anchor stays
};
typedef uint8_t PrTextSelectionMove;

// Returns the selection after `motion`. A collapsing motion by cluster or along a line, of a selection that holds text,
// goes to the end of the selection that the motion goes toward. A collapsing motion between lines moves from that end.
PrTextSelection prTextSelectionMove(const PrTextGeometry* geometry, PrTextSelection selection, PrTextMotion motion,
    PrTextSelectionMove kind);

// Returns the selection of `unit` around `at`, its anchor at its start and its focus at its end. A word is the one that
// holds the text after `at`, or at a paragraph's end the one before it, and spans the nodes that no separation divides.
// A line is the visual line that holds `at`, and a paragraph the text that no separation and no line feed divides.
PrTextSelection prTextSelectionAround(const PrTextGeometry* geometry, PrTextPosition at, PrTextUnit unit);

// Writes the selection that a press at `point`, in the geometry's space, makes to `out`: the unit around the character
// under the point, or for Character, the caret nearest it (prTextPositionFromPoint). Returns false if the geometry is
// not hit tested or shows no line.
bool prTextSelectionAtPoint(const PrTextGeometry* geometry, PrVec2 point, PrTextUnit unit, PrTextSelection* out);

// Writes the selection that a drag to `point` makes from `initial`, the selection that its press made of `unit`, to
// `out`. It holds `initial` whole and the unit at the point, with its anchor at the end of `initial` away from the
// point. Returns false as prTextSelectionAtPoint does.
bool prTextSelectionExtendToPoint(const PrTextGeometry* geometry, PrTextSelection initial, PrVec2 point,
    PrTextUnit unit, PrTextSelection* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

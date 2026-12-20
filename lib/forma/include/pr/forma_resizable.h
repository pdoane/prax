// Forma's resizable panes: a box divided among panes, with a handle between each pair that the user drags, or moves by
// the keys, to give one pane's room to the other.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Panes that divide a box: their key, how many there are, at least two, the share of the box that each takes, in
// percent, which add up to 100 and which the handles read and write, the panes' names, `count` of them, or none, the
// smallest share that the handles leave a pane, 10 for 0, whether the panes are stacked top to bottom rather than side
// by side, and whether the handles show a grip.
typedef struct PrFormaResizable {
    PrUiKey key;
    uint32_t count;
    float* sizes;
    const PrStringView* PR_NULLABLE names;
    float minSize;
    bool vertical;
    bool grip;
} PrFormaResizable;

// Creates the panes, which fill `parent`, and returns their box. Each pane is a column that clips its content. A drag
// of a handle moves room between the panes either side of it, as one edit gesture (prUiEdit), and Escape puts them
// back. A handle takes focus, and the arrows along the panes' axis move it by 5 percent, toward the end in the
// direction of the text, Home and End as far as the panes allow, each one edit gesture. A handle is a separator whose
// value is the share of the pane before it, which it controls and whose name it takes. A named pane is a group of its
// name.
PrLayoutNode prFormaResizable(PrUiBuilder* builder, PrLayoutNode parent, PrFormaResizable resizable);

// Returns the pane at `index` of `resizable`, a box that prFormaResizable returned in the current round.
PrLayoutNode prFormaResizablePane(PrUiBuilder* builder, PrLayoutNode resizable, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

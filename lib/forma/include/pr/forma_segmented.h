// Forma's segmented control: a row of segments in a well, of which one is chosen.
//
// The caller creates the segments under the control. Each says whether it is the chosen one, and the caller asks each
// whether it was activated (prFormaActivated), so the caller's choice keeps its own type. A disabled control disables
// its segments.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A segmented control: its key, its name, which a screen reader announces, its size, and whether it is disabled.
typedef struct PrFormaSegmented {
    PrUiKey key;
    PrStringView name;
    PrFormaSize size;
    bool disabled;
} PrFormaSegmented;

// Creates a segmented control, and returns the node that its segments are created under.
PrLayoutNode prFormaSegmented(PrUiBuilder* builder, PrLayoutNode parent, PrFormaSegmented segmented);

// A segment: its key, its label, whether it is the chosen one, and whether it is disabled.
typedef struct PrFormaSegment {
    PrUiKey key;
    PrStringView label;
    bool selected;
    bool disabled;
} PrFormaSegment;

// Creates a segment in `segmented`, a node that prFormaSegmented returned. The chosen segment is raised from the well.
PrLayoutNode prFormaSegment(PrUiBuilder* builder, PrLayoutNode segmented, PrFormaSegment segment);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

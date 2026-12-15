// Where a caret goes: motion through positions in shown text, over its geometry (pr/text_geometry.h), so that one set
// of rules serves flat text and a tree of nodes in every script and writing mode.

#pragma once

#include "pr/text_geometry.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Where a caret goes, independent of the keys. Before and after are in the order of the text.
enum {
    PrTextMotion_None,
    PrTextMotion_Left,              // one cluster along the line as it shows, onto the line that continues the text
    PrTextMotion_Right,
    PrTextMotion_ClusterBefore,
    PrTextMotion_ClusterAfter,
    PrTextMotion_StopBefore,        // as Cluster, stopping first at a change of direction, on each of its sides
    PrTextMotion_StopAfter,
    PrTextMotion_WordLeft,          // a word before or after, by the way the paragraph runs
    PrTextMotion_WordRight,
    PrTextMotion_WordBefore,
    PrTextMotion_WordAfter,
    PrTextMotion_LineLeft,          // the start or end of the visual line, by the way the paragraph runs
    PrTextMotion_LineRight,
    PrTextMotion_LineStart,         // the first place of the visual line in the order of the text
    PrTextMotion_LineEnd,
    PrTextMotion_LinePrevious,      // the nearest place to the goal on the visual line before, or the start of the text
    PrTextMotion_LineNext,
    PrTextMotion_TextStart,
    PrTextMotion_TextEnd,
};
typedef uint8_t PrTextMotion;

// Returns where `motion` takes a caret at `at`. `goal` is the position along the line that motion between lines keeps.
// A first such motion passes `hasGoal` false, and this writes both. Other motions leave them alone. Where the geometry
// has no line, because the text is not shown as it stands, the text's own paragraphs serve as lines.
PrTextPosition prTextMotionMove(const PrTextGeometry* geometry, PrTextPosition at, PrTextMotion motion, float* goal,
    bool* hasGoal);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

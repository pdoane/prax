// The geometry of text that a layout tree shows (pr/text_geometry.h), for motion, selection and hit testing. Its space
// is layout coordinates in px (PrLayoutCoordinates_Layout), before any transform or scroll.

#pragma once

#include "pr/layout_query.h"
#include "pr/text_geometry.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns the flow of the lines of a writing mode.
PrTextFlow prLayoutTextFlow(PrLayoutWritingMode mode);

// Creates the geometry of the text nodes of `root` and its descendants as the last layout of `tree` placed them,
// without those that `filter` skips. The tree and the filter's context must stay valid while the geometry is in use,
// and a position's node is a PrLayoutNode. Nodes that a block boundary, a br or a replaced element divides are
// separated by a line. Finding the line near a point costs as much as one prLayoutTextPositionFromPoint.
PrTextGeometry prLayoutTextGeometry(PrLayoutTree* tree, PrLayoutNode root, const PrLayoutNodeFilter* PR_NULLABLE filter);

// Creates the geometry of the flat text `text`, which the one text node `node` shows, perhaps with more after it so
// that a line has somewhere to place a caret. A position's node is `node`. No stop lies past the end of `text`, which
// must stay valid while the geometry is in use. If the node's text differs from `text`, its lines are out of date, and
// the geometry answers the text's own paragraphs, in the direction and writing mode that the node's style gives them.
PrTextGeometry prLayoutTextGeometryFromText(PrLayoutTree* tree, PrLayoutNode node, PrStringView text);

// A text node that shows part of a flat text, from byte `start` of the text up to the next run's start.
typedef struct PrLayoutTextRun {
    PrLayoutNode node;
    uint32_t start;
} PrLayoutTextRun;

// Creates the geometry of the flat text `text`, which the text nodes of `runs` show in order under `root`, as styled
// text shows. The last node may show more after the text, as prLayoutTextGeometryFromText's may. `runs` and `text` must
// stay valid while the geometry is in use. A position's node is `node`, any value that the caller names the text by,
// and offsets count in the flat text. The place where two runs meet is one stop.
PrTextGeometry prLayoutTextGeometryFromRuns(PrLayoutTree* tree, PrLayoutNode root, const PrLayoutTextRun* runs,
    uint32_t count, PrStringView text, uint64_t node);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

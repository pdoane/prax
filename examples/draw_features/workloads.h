// Workloads: dense drawings for measurement, each stressing one route through a renderer. The last one mixes them as a
// user interface does, interleaving work that batches separately.

#pragma once

#include "examples/draw_features/drawing.h"

PR_ASSUME_NONNULL_BEGIN

namespace drawings {

// Returns a filter node of `kind` in sRGB that reads the group's source.
PrDrawFilterNode filterNode(PrDrawFilterKind kind);

// Draws a page's content for filters to act on, within `area`: rows of cards with headings and text.
void pageContent(PrDrawRecorder* recorder, PrRect area);

// Returns the workloads, in the order that they are shown.
const Array<Drawing>& workloadDrawings();

// Releases the images that the workloads created. A workload drawn afterward creates its images again.
void releaseWorkloadImages();

} // namespace drawings

PR_ASSUME_NONNULL_END

// pdf.js's reftests as a viewer collection (suites.h).

#pragma once

#include "tools/viewer/documents.h"

#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// Returns pdf.js's reftests, each drawn by lib/pdf against pdf.js's images of its pages. Returns an empty list if the
// pdfjs comparison has not captured those images.
std::vector<Collection> pdfjsCollections();

} // namespace viewer

PR_ASSUME_NONNULL_END

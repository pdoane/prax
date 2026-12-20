// PDFium's pixel tests as a viewer collection (suites.h).

#pragma once

#include "tools/viewer/documents.h"

#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// Returns PDFium's pixel tests, each drawn by lib/pdf against PDFium's renders of its pages and the system's browser.
// Returns an empty list if the tests are not fetched.
std::vector<Collection> pdfiumCollections();

} // namespace viewer

PR_ASSUME_NONNULL_END

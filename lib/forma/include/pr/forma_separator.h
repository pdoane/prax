// Forma's separator: a line between content.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a separator that runs `orientation`, the length of its parent's content.
PrLayoutNode prFormaSeparator(PrUiBuilder* builder, PrLayoutNode parent, PrFormaOrientation orientation);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

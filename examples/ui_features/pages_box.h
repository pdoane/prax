// The pages of the box: the space inside and around boxes and between a container's children, and their sizes.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// Padding and margins on every side, an axis, or one side, logical or physical, and space between children.
void pageSpacing(Features& f, UiBuilder& ui, PrLayoutNode page);

// Widths and heights: fixed, a percentage, the sizes that content gives, and their limits.
void pageSizing(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

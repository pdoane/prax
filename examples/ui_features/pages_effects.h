// The pages of effects: shadows, opacity, blending and masks, and filters over an element and over what is behind it.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// The scales of elevations and of inset shadows, shadows of any offset, blur and spread, and colored shadows.
void pageShadows(Features& f, UiBuilder& ui, PrLayoutNode page);

// Opacity, the blending of an element with what is behind it, isolation, and masks.
void pageBlending(Features& f, UiBuilder& ui, PrLayoutNode page);

// Each filter function over an element, combined filters, and drop shadows of an element's alpha.
void pageFilters(Features& f, UiBuilder& ui, PrLayoutNode page);

// Each filter function over what shows behind an element.
void pageBackdrop(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

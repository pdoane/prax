// The pages of decoration: backgrounds and gradients, borders and their radii, outlines, rings and dividers.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// Background colors and layers: their attachment, clip, origin, position, repeat, size and blending.
void pageBackgrounds(Features& f, UiBuilder& ui, PrLayoutNode page);

// Linear, radial and conic gradients, their stops, and the color spaces that they interpolate in.
void pageGradients(Features& f, UiBuilder& ui, PrLayoutNode page);

// Border widths on each side, logical and physical, their colors and styles.
void pageBorders(Features& f, UiBuilder& ui, PrLayoutNode page);

// The scale of radii, and radii on sides and corners, logical and physical.
void pageRadii(Features& f, UiBuilder& ui, PrLayoutNode page);

// Outlines, rings and inset rings, and borders between a container's children.
void pageOutlines(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

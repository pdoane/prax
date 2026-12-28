// The pages of motion: transitions between styles, animations that repeat, and transforms in two and three dimensions.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// The properties that transition, their durations, easings and delays.
void pageTransitions(Features& f, UiBuilder& ui, PrLayoutNode page);

// The animations that repeat while an element shows.
void pageAnimations(Features& f, UiBuilder& ui, PrLayoutNode page);

// Rotation, scale, skew and translation, their origin, and the order that they compose in.
void pageTransforms(Features& f, UiBuilder& ui, PrLayoutNode page);

// Rotation about each axis under a perspective, depth, the faces that turn away, and flattened descendants.
void pageTransforms3d(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

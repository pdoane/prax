// The pages of elements and ops: the kinds of element that a builder creates, the overlays that float above the page,
// lists that create only the rows that show, and styles kept as data and placed among siblings.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// Returns the picture that the samples' images draw: a sky over two hills, 160 by 100 texels, which the caller releases
// (prTextureSourceRelease).
const PrTextureSource* createPicture();

// Block and inline elements, an element that keeps its state as it moves, and the replaced elements that draw paths,
// images and draw lists.
void pageElements(Features& f, UiBuilder& ui, PrLayoutNode page);

// A popup menu, a modal dialog and a tooltip.
void pageOverlays(Features& f, UiBuilder& ui, PrLayoutNode page);

// A list of many rows, of which only those near the scrollport are created.
void pageLists(Features& f, UiBuilder& ui, PrLayoutNode page);

// Styles kept as lists of ops, and ops that apply by an element's place among its siblings.
void pageOps(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

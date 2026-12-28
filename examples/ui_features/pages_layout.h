// The pages of layout: the boxes that elements make, how they are positioned, what shows of what overflows them, floats
// and columns, tables, flex containers, grids, and the alignment of both.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// The outer and inner display types, what sizes include, and ratios of width to height.
void pageDisplay(Features& f, UiBuilder& ui, PrLayoutNode page);

// Relative, absolute and sticky positioning, insets on the logical and physical sides, and stacking.
void pagePosition(Features& f, UiBuilder& ui, PrLayoutNode page);

// Each way that a box treats what overflows it, overscroll, and visibility.
void pageOverflow(Features& f, UiBuilder& ui, PrLayoutNode page);

// Floats and what clears them, multiple columns and the breaks between them, and the decoration of a box that breaks.
void pageFlow(Features& f, UiBuilder& ui, PrLayoutNode page);

// Containment, the size that a box that size contains takes, and containers.
void pageContainment(Features& f, UiBuilder& ui, PrLayoutNode page);

// Tables: collapsed and separate borders, the spacing between cells, fixed and automatic layout, and captions.
void pageTables(Features& f, UiBuilder& ui, PrLayoutNode page);

// Flex containers in each direction and wrapping, and how their items grow, shrink and order.
void pageFlex(Features& f, UiBuilder& ui, PrLayoutNode page);

// Grids: tracks, spans and lines, automatic placement and implicit tracks.
void pageGrid(Features& f, UiBuilder& ui, PrLayoutNode page);

// Alignment along a flex container's main axis and across it, of its lines, and of one item.
void pageAlignment(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

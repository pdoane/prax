// The pages of interactivity, accessibility and variants: the pointer and selection, cursors, scrolling, what elements
// mean to assistive technology, and styles for states and the user's preferences.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// Elements that the pointer passes through, the text that the user may select and its colors, and layers.
void pageSelection(Features& f, UiBuilder& ui, PrLayoutNode page);

// Every cursor.
void pageCursors(Features& f, UiBuilder& ui, PrLayoutNode page);

// Snapping, the margins and padding of what is scrolled into view, scroll anchoring, and scrollbars.
void pageScrolling(Features& f, UiBuilder& ui, PrLayoutNode page);

// What elements mean to assistive technology, elements that only a screen reader reads, and decoration that it skips.
void pageAccessibility(Features& f, UiBuilder& ui, PrLayoutNode page);

// Styles under the pointer, a press and focus, of disabled elements, and for the user's preferences.
void pageStates(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

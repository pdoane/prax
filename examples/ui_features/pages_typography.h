// The pages of typography: families, sizes, weights and widths, the glyphs of numbers, the lines of text and how they
// are decorated, and how text wraps.

#pragma once

#include "examples/ui_features/features.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// The families, the scale of sizes, the weights, widths and slants.
void pageFonts(Features& f, UiBuilder& ui, PrLayoutNode page);

// The glyphs of numbers: figures, their spacing, fractions, ordinals and the slashed zero.
void pageNumbers(Features& f, UiBuilder& ui, PrLayoutNode page);

// Letter spacing, line height, alignment, decoration, case, indentation, vertical alignment and shadows.
void pageText(Features& f, UiBuilder& ui, PrLayoutNode page);

// White space, line breaks within words, hyphens, balanced lines, truncation and clamping.
void pageWrapping(Features& f, UiBuilder& ui, PrLayoutNode page);

// Vertical writing modes, the orientation of characters in them, and bidirectional text.
void pageWritingModes(Features& f, UiBuilder& ui, PrLayoutNode page);

} // namespace ui_features

PR_ASSUME_NONNULL_END

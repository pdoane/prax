// Bounds of what draws: the one place that says how far each value of the vocabulary may paint. Pictures compute their
// facts from these, and the planner, the executors and the translators size surfaces and cull by them, so that every
// consumer agrees on where a draw can reach.
//
// Each bound holds the exact geometry, in the space of the draw, unless it says otherwise. A consumer that maps a bound
// to target pixels rounds it out and widens it by a pixel for antialiased and snapped edges.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/font.h"
#include "pr/geom.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns how far the outline of `stroke` may lie from the geometry that it strokes, in the space of the draw.
float drawStrokeReach(const PrDrawStroke* stroke);

// Returns the bounds of a geometry's fill: its area, or a Line's segment. These are the fill bounds that an
// ObjectBounds brush maps onto (drawBrushFromTarget), whether the geometry is filled or stroked.
PrRect drawGeometryBounds(const PrDrawGeometry* geometry);

// Returns the bounds of a geometry filled, or stroked by `stroke`.
PrRect drawShapeBounds(const PrDrawGeometry* geometry, const PrDrawStroke* PR_NULLABLE stroke);

// Returns the bounds of a glyph run filled: each glyph's outline and its cell, from the font's ascent to its descent
// and across its advance, which color layers may reach. A Glyphs item holds them (PrDrawItemGlyphsDraw).
PrRect drawGlyphRunBounds(const PrFontGlyphRun* run);

// Returns the bounds of a Glyphs item filled, or stroked by its stroke.
PrRect drawGlyphsBounds(PrDrawItem item);

// Returns what a glyph run holds (PrDrawGlyphsFlags), which a Glyphs item keeps.
PrDrawGlyphsFlags drawGlyphRunFlags(const PrFontGlyphRun* run);

// Returns the bounds of a border, which lies within its outer edge.
PrRect drawBorderBounds(const PrDrawBorder* border);

// Returns the bounds of a shadow: a drop shadow's shape and as far as its blur reaches past it (prDrawBlurReach), an
// inner shadow's opening. A non-scaling shadow's blur, spread and offset are in target pixels: its bounds are its box,
// and `reach` is how far past them it paints, in target pixels. Any other shadow's reach is zero.
PrRect drawShadowBounds(const PrDrawShadow* shadow, float* reach);

// Returns the bounds of a text decoration's area, by its style.
PrRect drawDecorationBounds(const PrDrawDecoration* decoration);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

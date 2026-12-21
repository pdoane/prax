// Spaces: where a consumer of a picture is as it walks the transforms from the root, and the values it snaps there.
//
// A consumer snaps what it draws. A draw whose edges are PrDrawEdges_Snapped passes the values that snap through the
// functions below, under the space that it draws in, and draws what they return. Each function rounds only where the
// snap space maps each axis onto an axis of the target, and otherwise returns its input as it is.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/geom.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The space that a consumer draws in: the composition of the transforms from the root.
struct DrawSpace {
    PrDAffine2 daffine;         // the composition in doubles, which transforms compose with
    PrAffine2 affine;           // `daffine` in floats, which maps geometry

    // The snap space: the composition without the transforms that snap apart, in which snapped edges round to target
    // pixels (PrDrawEdges_Snapped).
    PrDAffine2 snap;

    // True if the space collapses the plane toward a line or a point, is not finite, or lies inside a degenerate space.
    // Nothing in it draws.
    bool degenerate;
};

// Returns the space of `transform` alone, as at the root.
DrawSpace drawSpaceFromDAffine2(PrDAffine2 transform);

// Returns the space inside `transform`, which applies before `space`. Its origin and its rectangle snap as its flags
// say, in the snap space of `space`.
DrawSpace drawSpacePush(const DrawSpace* space, const PrDrawTransform* transform);

// Returns `space` moved by `offset`, which applies before it, as inside an embedded picture.
DrawSpace drawSpaceMoved(const DrawSpace* space, PrDVec2 offset);

// Returns `rect`, a rect, a corner rect's rect or a clip rect, with its edges rounded to target pixels.
PrRect drawSpaceSnapRect(const DrawSpace* space, PrRect rect);

// Returns `border` with its outer edges rounded to target pixels, and each side's width rounded to whole target pixels,
// and to at least one if the side has width. A side as wide as a target pixel so stays one wherever the border lands,
// where an inner edge rounded on its own could round to the same target pixel as its outer edge.
PrDrawBorder drawSpaceSnapBorder(const DrawSpace* space, const PrDrawBorder* border);

// Returns the tile of the image brush `brush` with its start rounded to target pixels, and its far edge too along an
// axis that pads; along another axis the tile keeps its size. The tile snaps where the brush's transform places it, if
// the brush is in user space and its transform only moves or mirrors the tile or turns it by quarter turns, as an
// upright image's does (prDrawBrushImageUpright). Otherwise the tile is returned as it is.
PrRect drawSpaceSnapTile(const DrawSpace* space, const PrDrawBrush* brush);

// Returns the geometry of a draw or a clip whose edges are `edges`: a Rect's rect or a CornerRect's rect snapped
// (drawSpaceSnapRect) if they are PrDrawEdges_Snapped, and any other geometry as it is.
PrDrawGeometry drawSpaceSnapGeometry(const DrawSpace* space, const PrDrawGeometry* geometry, PrDrawEdges edges);

// Returns the brush of a draw whose edges are `edges`: an image brush with its tile snapped (drawSpaceSnapTile) if they
// are PrDrawEdges_Snapped, and any other brush as it is.
PrDrawBrush drawSpaceSnapBrush(const DrawSpace* space, const PrDrawBrush* brush, PrDrawEdges edges);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

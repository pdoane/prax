// Lowering that only the planner and the translator walk read: the one definition of each geometric value that both
// place, how a value can draw as something cheaper, and values lowered into fills. Borders are draw_border.h's.

#pragma once

#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/draw_plan.h"
#include "pr/geom.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Gradients

// Returns a hash of the inputs that decide a gradient's ramp (prDrawGradientRamp), the key of a cached ramp. Brushes
// that differ only in geometry, extend or space share a ramp.
uint64_t drawGradientRampHash(const PrDrawBrush* brush, PrColor color);

// Returns true if two gradients, each with the color it multiplies, have the same ramp, judged by the inputs that
// drawGradientRampHash hashes.
bool drawGradientRampEquals(const PrDrawBrush* a, PrColor aColor, const PrDrawBrush* b, PrColor bColor);

// ---------------------------------------------------------------------------------------------------------------------
// Geometry and strokes

// Returns the largest rectangle of the surface's pixels, upright, that `toSurface` maps `rect` over.
PrRect drawInscribedRect(PrAffine2 toSurface, PrRect rect);

// Returns a rectangle of the shape's space that the shape covers whole: its rect, inside its corners' curves.
PrRect drawPlanCornerRectInterior(const PrDrawPlanCornerRect& shape);

// Returns the shape with its corners fitted (prCornerRectFit), as the plan's records hold it.
PrDrawPlanCornerRect drawPlanCornerRect(const PrCornerRect& shape);

// Writes the shape that a fill of `geometry` covers to `out` if a rectangle with shaped corners is that shape, as it is
// for a Rect, a CornerRect and an Ellipse, in the geometry's space. Returns false for any other kind.
bool drawGeometryCornerRect(const PrDrawGeometry* geometry, PrCornerRect* out);

// Writes the stroke as it draws under `toTarget` to `out`, and the factor by which it fades its paint to `fade`: a
// stroke narrower than a target pixel draws a pixel wide, faded by its width, unless its edges are `aliased`. Returns
// false if it draws nothing: its width is not above zero, or the transform collapses it.
bool drawStrokeAsDrawn(const PrDrawStroke* stroke, PrAffine2 toTarget, bool aliased, PrDrawStroke* out, float* fade);

// Lowers `path`, stroked as `stroke` under `transform`, into its outline in target pixels, which fills by the nonzero
// rule, and appends it to `out`. A centered stroke is the stroker's outline. A stroke aligned inside or outside strokes
// its closed contours at twice the width and keeps the part inside them or outside them, and strokes its open contours
// centered. Curves and round parts flatten to within `tolerance` target pixels. Width, dashes and caps scale with the
// transform.
void drawStrokeLower(const PrPath* path, const PrDrawStroke* stroke, PrAffine2 transform, float tolerance,
    PrPathPolyline* out);

// Writes the transform from target pixels to the brush's space to `out`, for a draw under `transform` whose fill
// geometry has `bounds`, where `target` maps the target's space, which a Target brush is in, to those pixels. Returns
// false if the mapping is singular, such as for an ObjectBounds brush over bounds with no area. Such a brush paints
// nothing.
bool drawBrushFromTarget(const PrDrawBrush* brush, PrAffine2 transform, PrAffine2 target, PrRect bounds, PrAffine2* out);

// ---------------------------------------------------------------------------------------------------------------------
// Shadows

// Where a shadow draws: its shape before its blur and the caster that cuts it, in the shadow's space, the blur's sigma
// in that space, and the transform from that space to target pixels. A non-scaling shadow's space is the caster's moved
// by its offset in target pixels; any other shadow's is the caster's. The shape is a drop shadow's caster offset and
// grown by its spread, or an inner one's opening offset and shrunk by it, its corners growing and shrinking with it.
struct DrawShadowPlace {
    PrCornerRect shape;
    PrCornerRect caster;
    float sigma;
    PrAffine2 toTarget;
};

// Places `shadow` drawn under `toTarget`. Returns false if the transform collapses it.
bool drawShadowPlace(const PrDrawShadow* shadow, PrAffine2 toTarget, DrawShadowPlace* out);

// ---------------------------------------------------------------------------------------------------------------------
// Decorations

// Returns the whole number of periods nearest `periods`, from one to kPrDrawPatternMaxPeriods, or one if `periods` is
// not a number: how many dashes, dots or waves a pattern fits.
uint32_t drawPatternPeriods(float periods);

// The maximum number of rectangles that a decoration's area is made of.
constexpr uint32_t kDrawDecorationMaxRects = 2;

// Writes the rectangles that a solid or double decoration's area is made of to `out`, in the decoration's space, and
// returns their number. They do not overlap, and together they cover what drawDecorationOutline's outline covers.
// Returns zero for a decoration of another style, and for one with no area.
uint32_t drawDecorationRects(const PrDrawDecoration* decoration, PrRect out[PR_NONNULL kDrawDecorationMaxRects]);

// Returns true if the rectangles of a decoration (drawDecorationRects), each drawn under `toSurface` as a draw of its
// own, cover every pixel as one fill of all of them would: no two of them cover parts of one pixel, which would leave a
// seam where they meet.
bool drawDecorationRectsApart(PrAffine2 toSurface, const PrRect* rects, uint32_t count);

// Appends the decoration's area to `out`, as a polyline that fills with the nonzero rule. Curves flatten to within
// `tolerance` in the decoration's space. A decoration has no area unless its length and thickness are finite and above
// zero.
void drawDecorationOutline(const PrDrawDecoration* decoration, float tolerance, PrPathPolyline* out);

// ---------------------------------------------------------------------------------------------------------------------
// Images

// The middle part of an axis of a nine-slice (DrawNineSliceMap): copies of its texels, each `copy` long in brush space,
// one every `period` from `start` on, which paint nothing between them; or its texels stretched over it where `period`
// is zero.
struct DrawSliceTiles {
    float start;
    float copy;
    float period;
};

// A nine-slice (PrDrawNineSlice) as a map from brush space onto texels of its source's first level. Along each axis,
// the breakpoints of `destination` part brush space, and those of `source` the texels, into three parts each, and a
// point in a part of the destination shows the same part of the source: stretched over the first and last parts, and
// over the middle as the tiles of the row or column that holds the point say, those of its row along x (top, middle and
// bottom) and those of its column along y (left, middle and right). A point past the destination shows its nearest
// part, and a part of no texels paints nothing.
struct DrawNineSliceMap {
    float destinationX[4];
    float destinationY[4];
    float sourceX[4];
    float sourceY[4];
    DrawSliceTiles tilesX[3];
    DrawSliceTiles tilesY[3];
};

// Writes the map of a nine-slice from `destination` onto `source`, whose slices are insets into `source`. Its center
// paints whether or not the nine-slice's does: a draw that leaves it out covers the rest alone. Returns false if it
// paints nothing.
bool drawNineSliceMap(const PrDrawNineSlice* slices, PrRect source, PrRect destination, DrawNineSliceMap* out);

// Writes the pieces of a nine-slice's map that meet `area` of brush space, each copy of each part once, cut to its
// part, by rows of parts, up to `capacity`, and returns their number, at most UINT32_MAX. A part's copies lie one
// beside the next, so their number grows with the area's size over a copy's, but the cost of counting them does not.
uint32_t drawNineSlicePieces(const DrawNineSliceMap& map, PrRect area, PrDrawImageRect* PR_NULLABLE out, uint32_t capacity);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

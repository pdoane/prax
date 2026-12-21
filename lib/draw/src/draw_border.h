// Borders: one analysis of a border, which the planner and the translator walk read: the rings that it draws as, each
// band of a run of sides under the run's wedge, and the pieces that it lowers to.

#pragma once

#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/draw_plan.h"
#include "pr/geom.h"
#include "pr/path_polyline.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The factor by which a shaded band's dark tone scales its color's channels, and the least value of the light tone's
// largest channel. Groove, ridge, inset and outset bands paint a side's color in these tones, as light falling from the
// top left gives depth: a band that faces the light is light, and one that faces away is dark.
constexpr float kDrawBorderShade = 0.55f;
constexpr float kDrawBorderLightMin = 0.5f;

// A band of one side of a border: the area between the contours at fractions `from` and `to` of the sides' widths, in
// one color. A contour at a fraction is the outer shape inset by that fraction of each side's width.
struct DrawBorderBand {
    float from;
    float to;
    PrColor color;              // straight alpha, in the tone that the style gives the band
};

// A border analysed once, which each of the functions below reads.
struct DrawBorderShape {
    const PrDrawBorder* border;
    PrCornerRect fitted;            // the outer contour, its radii fitted
    PrRect innerRect;               // the rectangle of the contour at 1
    float widths[PrRectSide_Count]; // zero for a side that paints nothing

    // The bands that each side paints, outermost first: none for a side that paints nothing, dashes or dots.
    DrawBorderBand bands[PrRectSide_Count][kPrDrawBorderMaxBands];
    uint8_t bandCounts[PrRectSide_Count];

    // The side whose style and paint every side shares, if the border is one area: every side paints, and every one is
    // solid, or every one double, in one paint. A side that paints nothing, of no width or no style, makes the border
    // not one area. Null otherwise, and then each side paints its bands between the lines from the corners of the outer
    // contour to the corners of the contour at 1.
    const PrDrawBorderSide* PR_NULLABLE uniform;

    bool square;                // every corner is square
    bool brushes;               // a side that paints has a brush
    bool patterned;             // a side that paints is dashed or dotted
    bool finite;                // the rect and every width that paints are finite
};

// Analyses `border` into `out`, which refers to it.
void drawBorderAnalyze(const PrDrawBorder* border, DrawBorderShape* out);

// Returns the fitted shape of the border's contour at `fraction` of the sides' widths.
PrCornerRect drawBorderContour(const DrawBorderShape& shape, float fraction);

// A run of a border's adjoining sides that paint alike: the same bands, in the same colors and brush. Each of its bands
// is the area between the border's contours at the band's fractions, clipped to the run's wedge, in the border's space.
struct DrawBorderRun {
    uint32_t side;              // its first side, clockwise (PrRectSide)
    PrDrawPlanWedge wedge;
};

// Writes the runs of the border's sides that paint to `out`, in the order that they draw, and returns their number. It
// does so if the border is not one area, no side is dashed or dotted, it is finite, and the reaches of opposite sides
// (each side's width or its corners' radii, whichever is greater) do not overlap, where the wedges' split lies halfway
// between them. Returns zero otherwise, and then the border paints as drawBorderLower lowers it. Within each wedge, the
// line from a corner of the outer contour's rectangle to the corner of the contour at 1 divides a run from the side
// beside it. A side that paints nothing leaves its part of the corner to the side beside it, and a corner where neither
// side paints goes to the side across the split whose inner edge lies on it, if one does, so that the pixels that
// antialias that edge take its paint. Runs that are not opaque draw first. If the runs draw `over` (source-over, in the
// colors that they paint), the wedge of a run that draws first reaches across a line where the run after it paints
// opaque over all of its bands, so that the line shows nothing under the border.
uint32_t drawBorderRuns(const DrawBorderShape& shape, bool over, DrawBorderRun out[PR_NONNULL PrRectSide_Count]);

// A piece of a border: an area painted with one side's brush and one color.
struct DrawBorderPiece {
    PrRectSide side;            // the side whose brush the piece uses
    PrPathFillRule rule;

    // The color that the side's brush multiplies, or that paints alone without one: the side's color, or white at its
    // brush's opacity. Straight alpha, in the tone that the style gives the band.
    PrColor color;
};

// Called with each piece of a border, in order. The piece's area is `shape`, in the border's space, valid only during
// the call.
typedef void (*DrawBorderEmitFn)(void* PR_NULLABLE context, const DrawBorderPiece* piece, const PrPathPolyline* shape);

// Lowers a border into pieces, in order, and passes each piece to `emit`. A border that is one area is one piece.
// Otherwise each side's bands are pieces between the lines from the outer corners to the inner ones, and a dashed or
// dotted side is one piece of its dashes or dots along its contour at one half. Curves flatten to within `tolerance` in
// the border's space.
void drawBorderLower(const DrawBorderShape& shape, float tolerance, DrawBorderEmitFn emit, void* PR_NULLABLE context);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

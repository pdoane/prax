// Lowering: draw list primitives broken into simpler parts, for a backend that cannot draw a primitive directly.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw_commands.h"
#include "pr/draw_filter.h"
#include "pr/geom.h"
#include "pr/path.h"
#include "pr/path_rasterizer.h"
#include "pr/pixels.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Shapes and strokes

// Appends the shape of `command` to `out`, as a path in the command's space. The command is a shape, a glyph run, or a
// clip push other than PushClipTargetRect. A rectangle with no area still has its four sides, which a stroke follows. A
// glyph run's shape is every glyph's outline.
void prDrawShapePath(const PrDrawCommand* command, PrPath* out);

// Returns the bounds of a painting command's fill geometry in the command's space, without the stroke. An ObjectBounds
// brush maps its unit square onto these bounds. A glyph run's bounds are the union of its glyphs' cells. A cell is as
// wide as the glyph's advance and spans from the font's ascent to its descent.
PrRect prDrawFillBounds(const PrDrawCommand* command);

// Returns the bounds of what a painting command can paint, in the command's space: the bounds of its fill geometry
// (prDrawFillBounds) for a shape that it fills with an operator bounded to the shape, whose pixels are those that the
// geometry touches, and otherwise its bounds (prDrawCommandsBounds), which reach past its stroke and antialiasing.
PrRect prDrawPaintedBounds(const PrDrawCommand* command);

// Returns how far the stroke's outline may lie from its shape, as a multiple of the stroke's width (prPathStrokeReach).
// A stroke aligned inside or outside reaches twice as far.
float prDrawStrokeReach(const PrDrawStroke* stroke);

// Lowers `path`, stroked as `stroke` under `transform`, into fills. Appends outlines in target pixels, which fill with
// the nonzero rule, to the three polylines.
//
// A centered stroke appends its outline to `fill`, and nothing to the others. A stroke aligned inside or outside
// appends three parts. `aligned` gets the closed contours stroked at twice the width. `region` gets the closed
// contours, mapped and flattened. `fill` gets the open contours, stroked centered. The stroke of the closed contours is
// `aligned` cut to the nonzero interior of `region` for an inside stroke, or to its exterior for an outside stroke.
//
// Curves and round parts flatten to within `tolerance` target pixels. Width, dashes and caps scale with the transform.
void prDrawLowerStroke(const PrPath* path, const PrDrawStroke* stroke, PrAffine2 transform, float tolerance,
    PrPathPolyline* fill, PrPathPolyline* aligned, PrPathPolyline* region);

// ---------------------------------------------------------------------------------------------------------------------
// Brushes

// Writes the transform from target pixels to the brush's space to `out`, for a command drawn under `transform` whose
// fill geometry has `bounds`. Returns false if the mapping is singular, such as for an ObjectBounds brush over bounds
// with no area. Such a brush paints nothing.
bool prDrawBrushFromTarget(const PrDrawBrush* brush, PrAffine2 transform, PrRect bounds, PrAffine2* out);

// Writes the gradient's parameter at `point` of brush space, before it extends, to `t`. Returns false at points where a
// radial gradient paints nothing.
bool prDrawGradientParameter(const PrDrawBrush* brush, PrVec2 point, float* t);

// Maps `t` by extending the gradient with `extend`: into [0, 1] for Repeat and Reflect, and into [-1, 2] for Pad, which
// keeps a point before the start below 0 and one past the end above 1, where a ramp's end pieces extend its end colors.
// Returns false if the gradient paints nothing at `t`, which is the case past its range with None.
bool prDrawGradientExtend(PrDrawExtend extend, float* t);

// Returns a hash of the inputs that decide a gradient's ramp (prDrawGradientRamp). A backend uses it as the key for the
// ramps that it caches. Brushes that differ only in geometry, extend or space share a ramp.
uint64_t prDrawGradientRampHash(const PrDrawBrush* brush, PrColor color);

// Returns true if two gradients, each with the color it multiplies, have the same ramp, judged by the inputs that
// prDrawGradientRampHash hashes.
bool prDrawGradientRampEquals(const PrDrawBrush* a, PrColor aColor, const PrDrawBrush* b, PrColor bColor);

// A span of a gradient's parameter whose colors a backend interpolates between. Pieces meet where the gradient changes
// color, at its stops, and an interpolation never crosses from one piece into the next, so a stop that changes color
// abruptly stays exact at any resolution. The pieces of a ramp run in order from -1 to 2: the first stop's color before
// 0, the gradient's colors from 0 to 1, and the last stop's color past 1.
typedef struct PrDrawRampPiece {
    float start;                // the parameter where the piece starts
    float end;                  // the parameter where the piece ends
    uint32_t first;             // the piece's first color in the ramp's colors
    uint32_t count;             // colors at even steps from `start` to `end`, or one for a piece of one color
} PrDrawRampPiece;

// The maximum numbers of pieces, and of colors, in the ramp of a gradient with `stopCount` stops at `resolution`.
uint32_t prDrawGradientRampMaxPieces(uint32_t stopCount);
uint32_t prDrawGradientRampMaxColors(uint32_t stopCount, uint32_t resolution);

// Writes the gradient's ramp: its pieces to `pieces`, which holds prDrawGradientRampMaxPieces of them, and their colors
// to `colors`, which holds prDrawGradientRampMaxColors. Returns the number of pieces. A piece whose colors mix linearly
// in `space` has two colors, its ends. A piece that mixes in another space, by a hint, around a hue, or straight
// between stops that differ in both color and alpha has a color at every 1/`resolution` of the parameter, and at its
// ends. Each color is the brush's color times `color` (a command's, straight alpha), premultiplied, with channels in
// `space`, which is sRGB or sRGB-linear.
uint32_t prDrawGradientRamp(const PrDrawBrush* brush, PrColor color, PrColorSpace space, uint32_t resolution,
    PrDrawRampPiece* pieces, PrColor* colors);

// The number of colors in a ramp of `count` pieces.
uint32_t prDrawRampColorCount(const PrDrawRampPiece* PR_NULLABLE pieces, uint32_t count);

// Returns the index of the piece that holds `t`, in [-1, 2], searching forward from `hint`, the index of a piece, such
// as zero or the piece that held the last point. A point where two pieces meet is in the later piece, except at 1,
// which is the end of the gradient's colors and not yet past them.
uint32_t prDrawRampPieceAt(const PrDrawRampPiece* pieces, float t, uint32_t hint);

// Returns the ramp's color at `t`, in [-1, 2], in the piece that holds it.
PrColor prDrawRampColor(const PrDrawRampPiece* piece, const PrColor* colors, float t);

// ---------------------------------------------------------------------------------------------------------------------
// Boxes

// A piece of a border: an area painted with one side's brush and one color.
typedef struct PrDrawBorderPiece {
    PrRectSide side;            // the side whose brush the piece uses
    PrPathFillRule rule;

    // The color that the side's brush multiplies, or that paints alone without one: the side's color, or white at its
    // brush's opacity. Straight alpha, in the tone that the style gives the band (PrDrawBorderBand).
    PrColor color;
} PrDrawBorderPiece;

// Called with each piece of a border, in order. The piece's area is `shape`, in the border's space. If `cut` is not
// null, the area is limited to the nonzero interior of `cut`. The polylines are valid only during the call.
typedef void (*PrDrawBorderEmitFn)(void* PR_NULLABLE context, const PrDrawBorderPiece* piece,
    const PrPathPolyline* shape, const PrPathPolyline* PR_NULLABLE cut);

// Lowers a border into pieces, in order, and passes each piece to `emit`. The bands between the contours that each
// style names come first. The sides divide the bands along the lines from the outer corners to the inner ones, unless
// the border is uniform (prDrawBorderUniformSide). Dashes and dots come next, placed along each side's length on the
// outer contour. Curves flatten to within `tolerance` in the border's space.
void prDrawBorderLower(const PrDrawBorder* border, float tolerance, PrDrawBorderEmitFn emit, void* PR_NULLABLE context);

// The tones in which groove, ridge, inset and outset bands paint a side's color, to give the illusion of depth: light
// falls from the top left, so a band that faces it is light and a band that faces away is dark.
enum {
    PrDrawBorderTone_Light,     // the lit band
    PrDrawBorderTone_Dark,      // the band in shadow
};
typedef uint8_t PrDrawBorderTone;

// The factor by which the dark tone scales the color's channels.
PR_CONSTANT float kPrDrawBorderShade = 0.55f;

// The least value of the light tone's largest channel.
PR_CONSTANT float kPrDrawBorderLightMin = 0.5f;

// Returns `color` in `tone`. The dark tone scales the color's channels by kPrDrawBorderShade. The light tone is the
// color itself if its largest channel is at least kPrDrawBorderLightMin. A darker color has each channel raised by the
// same amount, so that its largest channel is kPrDrawBorderLightMin. Mid and light colors therefore keep their own
// color as the lit band, and the largest channels of the two tones differ by at least 0.225 for every color, black
// included. Channels are encoded, as every color in lib/draw is, and alpha is kept.
PrColor prDrawBorderTone(PrColor color, PrDrawBorderTone tone);

// A band of one side of a border: the area between the contours at fractions `from` and `to` of the sides' widths, in
// one color. A contour at a fraction is the outer shape inset by that fraction of each side's width.
typedef struct PrDrawBorderBand {
    float from;
    float to;
    PrColor color;              // straight alpha, in the tone that the style gives the band (prDrawBorderTone)
} PrDrawBorderBand;

// The maximum number of bands that one side of a border paints.
enum { kPrDrawBorderMaxBands = 2 };

// Writes the bands that `side` paints to `out`, in order, and returns the number of bands. Returns zero for a side that
// paints nothing, or for a side that is dashed or dotted.
uint32_t prDrawBorderBands(const PrDrawBorder* border, PrRectSide side,
    PrDrawBorderBand out[PR_NONNULL kPrDrawBorderMaxBands]);

// Returns the side whose style and paint every side shares, if the border is one area: every side paints, and every one
// is solid, or every one double, in one paint. A side that paints nothing, of no width or no style, makes the border
// not one area. Returns null otherwise, and then each side paints its bands between the lines from the corners of the
// outer contour to the corners of the contour at 1.
const PrDrawBorderSide* PR_NULLABLE prDrawBorderUniformSide(const PrDrawBorder* border);

// Returns the fitted shape of the border's contour at `fraction` of the sides' widths. A side that paints nothing
// counts as having zero width.
PrCornerRect prDrawBorderContour(const PrDrawBorder* border, float fraction);

// A rectangle of a border's area, in one color.
typedef struct PrDrawBorderRect {
    PrRect rect;
    PrColor color;              // straight alpha, in the tone that the style gives the band (prDrawBorderTone)
} PrDrawBorderRect;

// The maximum number of rectangles that a border's area is made of: kPrDrawBorderMaxBands for each of the four sides.
enum { kPrDrawBorderMaxRects = 8 };

// Writes the rectangles that make up the border's area to `out`, in the border's space, and their number to `count`,
// and returns true, if the area is such a set. That is the case if every corner is square, each side that paints is
// bands of a color without a brush (prDrawBorderBands), the bands of opposite sides do not overlap, and two sides that
// meet at a corner have the same bands in the same colors. The rectangles do not overlap, and together they cover what
// prDrawBorderLower's pieces cover. Where two sides meet, the corner's rectangle belongs to the top or bottom side.
// Returns false otherwise, such as where two colors meet along a corner's diagonal.
bool prDrawBorderRects(const PrDrawBorder* border, PrDrawBorderRect out[PR_NONNULL kPrDrawBorderMaxRects], uint32_t* count);

// How a border's sides color one band of its ring, the area between its contours at `from` and `to`, as one area. A
// point of the band takes the color of the side that it lies on. The lines through `split` divide the ring into its
// corners' quarters, and in each quarter the line from the corner of the outer contour to the corner of the contour at
// 1 divides the side before the corner from the side after it, clockwise, as prDrawBorderLower divides the bands. A
// side that paints nothing takes its neighbor's color at the corner, so that none of it blends into the neighbor's
// edge. A corner where neither side paints takes the color of the side whose inner edge lies on the split beside it, if
// one does, so that the pixels across the split that antialias that edge take its color. A backend covers the band as
// one area and weighs the two colors on either side of the line by the area of the pixel on each (prDrawHalfPlaneArea),
// so that the sides meet without a seam.
typedef struct PrDrawBorderSides {
    PrColor colors[PrRectCorner_Count][2];  // the sides before and after each corner, straight alpha

    // Each corner's line (a, b, c), where a x + b y + c is proportional to the distance from the line, positive toward
    // the side after the corner. A corner where no side has width has a line of zeros.
    float lines[PrRectCorner_Count][3];

    PrVec2 split;
    float from;                 // the band's contours, as fractions of the sides' widths (prDrawBorderContour)
    float to;
} PrDrawBorderSides;

// Writes how the border's sides color each of its bands to `out`, outermost first, and returns the number of bands. It
// does so if the border is not one area (prDrawBorderUniformSide), every side that paints paints bands of the same
// fractions (prDrawBorderBands), each of a color without a brush, and the bands of opposite sides do not overlap.
// Returns zero otherwise, and then the border paints as prDrawBorderLower lowers it.
uint32_t prDrawBorderSides(const PrDrawBorder* border, PrDrawBorderSides out[PR_NONNULL kPrDrawBorderMaxBands]);

// Returns the corner, by PrRectCorner, whose quarter of the sides' ring holds `point`.
uint32_t prDrawBorderSidesCorner(const PrDrawBorderSides* sides, PrVec2 point);

// Returns the area of a target pixel on the positive side of a line. `distance` is a measure of the pixel's center from
// the line, zero on it and positive on that side, which changes by `gradient` per target pixel along each axis; it need
// not be in pixels. A backend weighs the colors on either side of a line by it, so that the line antialiases as an edge
// of the same angle covers. A measure that does not change across pixels puts the pixel wholly on one side.
float prDrawHalfPlaneArea(float distance, PrVec2 gradient);

// Returns how far a Gaussian blur of `sigma` spreads what it blurs, in the units of `sigma`: four sigmas, or zero for a
// sigma that is not above zero. The Gaussian weighs less than 0.004% past this distance, a fraction of an 8-bit level,
// so a backend cuts its kernel there or nearer. Every bound of what a blur draws derives from this reach: a box
// shadow's bounds, a filter's outset (prDrawFilterOutset), and the areas that producers invalidate and hit test. A
// backend draws a blur's result only within those bounds, and its layers hold what its own kernel reads.
float prDrawBlurReach(float sigma);

// Which side of its shape a shadow falls on.
enum {
    PrDrawShadowKind_Drop,      // outside the caster, cast by it
    PrDrawShadowKind_Inner,     // inside the caster, cast by the outside of its opening
};
typedef uint8_t PrDrawShadowKind;

// A shadow's shape before its blur, in the shadow's space, and the blur's sigma. The shape of a non-scaling shadow
// leaves out the offset, which is in target pixels.
typedef struct PrDrawShadowGeometry {
    PrCornerRect shape;
    float sigma;
} PrDrawShadowGeometry;

// Returns the shadow's shape and sigma. A drop shadow's shape is the caster, offset and grown by the spread. An inner
// shadow's shape is the opening, offset and shrunk by the spread. Corner radii grow and shrink with the spread.
PrDrawShadowGeometry prDrawShadowGeometry(const PrDrawShadow* shadow, PrDrawShadowKind kind);

// Writes a shadow's coverage to `out`, whose pixel (0, 0) is the target pixel at `origin`. A drop shadow is `shape`
// blurred by a Gaussian of `sigma` target pixels, and cut to outside `caster`. An inner shadow blurs what lies outside
// `shape` instead, and is cut to inside `caster`. Both polylines are in target pixels. A sigma above
// kPrDrawBlurMaxSigma blurs at a lower resolution, and is sampled back between its pixels. `rasterizer` is scratch.
void prDrawShadowCoverage(PrPathRasterizer* rasterizer, const PrPathPolyline* shape, const PrPathPolyline* caster,
    PrDrawShadowKind kind, float sigma, PrPathCoverage coverage, PrIVec2 origin, PrPixels out);

// Appends the decoration's area to `out`, as a polyline that fills with the nonzero rule. Curves flatten to within
// `tolerance` in the decoration's space. A decoration has no area unless its length and thickness are finite and above
// zero.
void prDrawDecorationOutline(const PrDrawDecoration* decoration, float tolerance, PrPathPolyline* out);

// The maximum number of rectangles that a decoration's area is made of.
enum { kPrDrawDecorationMaxRects = 2 };

// Writes the rectangles that a solid or double decoration's area is made of to `out`, in the decoration's space, and
// returns their number. They do not overlap, and together they cover what prDrawDecorationOutline's outline covers.
// Returns zero for a decoration of another style, and for one with no area.
uint32_t prDrawDecorationRects(const PrDrawDecoration* decoration, PrRect out[PR_NONNULL kPrDrawDecorationMaxRects]);

// ---------------------------------------------------------------------------------------------------------------------
// Images

// A rectangle of a source, and the rectangle that it draws to.
typedef struct PrDrawImageRect {
    PrRect source;
    PrRect destination;
} PrDrawImageRect;

// Computes the rectangles that a nine-slice draws, in order: the corners, the edges tiled by their modes, then the
// center if it paints. Writes up to `capacity` rectangles to `out` and returns the total number.
uint32_t prDrawNineSliceRects(const PrDrawNineSlice* slices, PrVec2 imageExtent, PrRect destination,
    PrDrawImageRect* PR_NULLABLE out, uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Layers

// The largest sigma, in pixels, that a blur computes at full resolution. A wider blur computes at the resolution that
// reduces its sigma to this value.
enum { kPrDrawBlurMaxSigma = 16 };

// The maximum distance, in pixels, that a group's filters reach beyond the group at full resolution.
enum { kPrDrawFilterMaxReach = 1024 };

// Returns the resolution of a group's layer, as a fraction of the target's resolution. It is one if `reach`, in target
// pixels, is within kPrDrawFilterMaxReach. Otherwise it is the resolution that reduces the reach to that limit. A
// backend draws a group whose resolution is below one into a layer at that resolution, and resamples the layer as it
// composites.
float prDrawLayerResolution(float reach);

// Returns the extent in texels of the layer that a list's area of `extent` renders into, if a unit of the area covers
// `scale` target pixels along each axis. A layer wider or taller than `limit` keeps its aspect ratio at the largest
// extent that fits, and sampling stretches it. Returns zero by zero for an extent or scale with no area, which has no
// layer.
PrUVec2 prDrawLayerExtent(PrVec2 extent, PrVec2 scale, uint32_t limit);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

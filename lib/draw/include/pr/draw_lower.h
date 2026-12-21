// Lowering: drawing values broken into what the executors' kernels and the writers' formats evaluate: geometry as
// paths, gradients as ramps, the colors of a border's sides, and the pieces that an image draws.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw.h"
#include "pr/geom.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Geometry

// Appends `geometry` to `out`, as a path in the geometry's space. A rect with no area still has its four sides, which a
// stroke follows.
void prDrawGeometryToPath(const PrDrawGeometry* geometry, PrPath* out);

// ---------------------------------------------------------------------------------------------------------------------
// Gradients

// Writes the gradient's parameter at `point` of brush space, before it extends, to `t`. Returns false at points where
// the gradient paints nothing, such as outside a radial gradient's cone.
bool prDrawGradientParameter(const PrDrawBrush* brush, PrVec2 point, float* t);

// Writes the gradient's parameters, each extended by the brush's extend (prDrawGradientExtend), at `count` points of
// brush space from `start`, each `step` past the one before, as a span of pixels maps through an affine map; NaN where
// the gradient paints nothing.
void prDrawGradientParameters(const PrDrawBrush* brush, PrVec2 start, PrVec2 step, uint32_t count, float* out);

// Maps `t` by extending the gradient with `extend`: into [0, 1] for Repeat and Reflect, and into [-1, 2] for Pad, which
// keeps a point before the start below 0 and one past the end above 1, where a ramp's end pieces extend its end colors.
// Returns false if the gradient paints nothing at `t`, which is the case past its range with None.
bool prDrawGradientExtend(PrDrawExtend extend, float* t);

// A span of a gradient's parameter whose colors a consumer interpolates between. Pieces meet where the gradient changes
// color, at its stops, and an interpolation never crosses from one piece into the next, so a stop that changes color
// abruptly stays exact at any resolution. The pieces of a ramp run in order from -1 to 2: the first stop's color before
// 0, the gradient's colors from 0 to 1, and the last stop's color past 1, which a planned ramp of a gradient that does
// not extend (PrDrawExtend_None) makes transparent.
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
// to `colors`, which holds prDrawGradientRampMaxColors. Returns the number of pieces; the number of colors is the last
// piece's `first` plus its `count`. A piece whose colors mix linearly in `space` has two colors, its ends. A piece that
// mixes in another space, by a hint, around a hue, or straight between stops that differ in both color and alpha has a
// color at every 1/`resolution` of the parameter, and at its ends. Each color is the brush's color times `color`
// (straight alpha), premultiplied, with channels in `space`, which is sRGB or sRGB-linear.
uint32_t prDrawGradientRamp(const PrDrawBrush* brush, PrColor color, PrColorSpace space, uint32_t resolution,
    PrDrawRampPiece* pieces, PrColor* colors);

// Returns the index of the piece of the ramp's `count` that holds `t`, in [-1, 2], by bisection from `hint`, the index
// of a piece at or before it, such as zero or the piece that holds the start of a step of its table, so that its cost
// is the logarithm of the pieces however close together their stops lie. A point where two pieces meet is in the later
// piece, except at 1, which is the end of the gradient's colors and not yet past them.
uint32_t prDrawRampPieceAt(const PrDrawRampPiece* pieces, uint32_t count, float t, uint32_t hint);

// Returns the ramp's color at `t`, in [-1, 2], in the piece that holds it.
PrColor prDrawRampColor(const PrDrawRampPiece* piece, const PrColor* colors, float t);

// A gradient's stop as a format takes it: an offset in [0, 1], and a color with straight alpha.
typedef struct PrDrawGradientStop {
    float offset;
    PrColor color;
} PrDrawGradientStop;

// The maximum number of stops that prDrawGradientStops writes for a gradient with `stopCount` stops at `resolution`.
uint32_t prDrawGradientStopsMax(uint32_t stopCount, uint32_t resolution);

// Writes the stops that paint the brush's gradient times `color` (straight alpha) over [0, 1] to `out`, which holds
// prDrawGradientStopsMax of them, and returns their number, at least one. They are for a format that interpolates sRGB
// colors between stops, mixing them as `alpha` says, and extends its end stops: the colors of the gradient's ramp at
// `resolution` (prDrawGradientRamp), where pieces that meet in different colors are two stops at one offset. For a
// format that mixes straight, a piece whose ends differ in alpha has stops close enough that mixing them straight
// matches the ramp, which mixes premultiplied. A stop that repeats the one before it is left out, as is the middle one
// of three at one offset.
uint32_t prDrawGradientStops(const PrDrawBrush* brush, PrColor color, PrDrawAlpha alpha, uint32_t resolution,
    PrDrawGradientStop* out);

// ---------------------------------------------------------------------------------------------------------------------
// Borders

// The maximum number of bands that one side of a border paints.
enum { kPrDrawBorderMaxBands = 2 };

// Returns the area of a target pixel on the positive side of a line. `distance` is a measure of the pixel's center from
// the line, zero on it and positive on that side, which changes by `gradient` per target pixel along each axis; it need
// not be in pixels. A wedge's line (PrDrawPlanWedge) covers by it, so that the line antialiases as an edge of the same
// angle covers. A measure that does not change across pixels puts the pixel wholly on one side.
float prDrawHalfPlaneArea(float distance, PrVec2 gradient);

// ---------------------------------------------------------------------------------------------------------------------
// Images

// A rectangle of a source, and the rectangle that it draws to.
typedef struct PrDrawImageRect {
    PrRect source;
    PrRect destination;
} PrDrawImageRect;

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

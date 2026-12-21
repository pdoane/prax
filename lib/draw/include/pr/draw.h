// Drawing: the vocabulary that pictures record and scenes hold, and that renderers and writers consume.
//
// A color is extended sRGB: sRGB's primaries, white and transfer function, mirrored below zero and extended past one. A
// color outside sRGB's gamut, or brighter than its white, has channels outside [0, 1]. A color carries no alpha
// convention, so each field that holds one says whether its alpha is straight or premultiplied.
//
// Values in this header are plain data that a caller fills and passes by pointer. A picture or a scene copies what a
// call passes, so the caller's storage need not outlive the call.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/font.h"
#include "pr/geom.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/path_stroke.h"
#include "pr/texture.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An immutable recording of drawing (pr/draw_picture.h).
typedef struct PrDrawPicture PrDrawPicture;

// An immutable graph of image operations, applied to a layer's contents or backdrop (pr/draw_filter.h).
typedef struct PrDrawFilter PrDrawFilter;

// ---------------------------------------------------------------------------------------------------------------------
// Compositing

// How a draw's result, once blended (PrDrawBlendMode), combines with what lies beneath: the Porter-Duff operators, and
// plus-lighter and plus-darker (compositing-2). Every operator is bounded to what the draw covers: the composited
// result is mixed with what lies beneath by the coverage, except that Lighter and PlusLighter add the source times its
// coverage, which is the same where nothing clamps. Canvas-style unbounded compositing is a layer with the operator.
//
// No operator clamps unless its definition does. Lighter, Porter-Duff's plus, adds color and alpha alike with no limit
// of its own, so the surface drawn into bounds the sums: an 8-bit surface clips them at one, and a half-float surface
// keeps them, alpha included. PlusLighter clips the sums at one in any surface, and PlusDarker its alpha.
enum {
    PrDrawComposite_SourceOver,
    PrDrawComposite_Clear,
    PrDrawComposite_Copy,
    PrDrawComposite_SourceIn,
    PrDrawComposite_SourceOut,
    PrDrawComposite_SourceAtop,
    PrDrawComposite_DestinationOver,
    PrDrawComposite_DestinationIn,
    PrDrawComposite_DestinationOut,
    PrDrawComposite_DestinationAtop,
    PrDrawComposite_Xor,
    PrDrawComposite_Lighter,
    PrDrawComposite_PlusLighter,
    PrDrawComposite_PlusDarker,
    PrDrawComposite_Count,
};
typedef uint8_t PrDrawComposite;

// Returns true if `composite` changes the destination where the source is transparent. A layer with such an operator
// changes everything within its bounds, not only what it drew.
bool prDrawCompositeIsUnbounded(PrDrawComposite composite);

// Returns true if `composite` adds the source to the destination: Lighter and PlusLighter. A draw that adds composites
// its source times its coverage, and its result depends on what lies beneath it as any operator's but source-over's
// does, though with normal blending it may read nothing (prDrawCompositeReadsDestination).
bool prDrawCompositeAdds(PrDrawComposite composite);

// How a draw's color mixes with the color it is drawn over, before compositing.
enum {
    PrDrawBlendMode_Normal,
    PrDrawBlendMode_Multiply,
    PrDrawBlendMode_Screen,
    PrDrawBlendMode_Overlay,
    PrDrawBlendMode_Darken,
    PrDrawBlendMode_Lighten,
    PrDrawBlendMode_ColorDodge,
    PrDrawBlendMode_ColorBurn,
    PrDrawBlendMode_HardLight,
    PrDrawBlendMode_SoftLight,
    PrDrawBlendMode_Difference,
    PrDrawBlendMode_Exclusion,
    PrDrawBlendMode_HardMix,       // per channel: full if the two channels sum to one or more, otherwise zero
    PrDrawBlendMode_Hue,
    PrDrawBlendMode_Saturation,
    PrDrawBlendMode_Color,
    PrDrawBlendMode_Luminosity,
    PrDrawBlendMode_Count,
};
typedef uint8_t PrDrawBlendMode;

// Returns true if a draw that blends by `blend` and composites by `composite` reads the pixels that it draws over. Only
// source-over and Lighter with normal blending read nothing: source-over blends with fixed factors, and Lighter adds.
// PlusLighter with normal blending reads nothing either where `clips`: the surface drawn into is 8-bit, whose clip of
// what it stores at one is PlusLighter's own limit, so it adds as Lighter does. Pass false where the surface is
// unknown.
bool prDrawCompositeReadsDestination(PrDrawComposite composite, PrDrawBlendMode blend, bool clips);

// How a draw or a clip covers the pixels along its edges.
enum {
    PrDrawEdges_Antialiased,   // by the area of each pixel that it covers
    PrDrawEdges_Aliased,       // all of a pixel whose center it covers, and none of any other

    // By area, once each edge is rounded to the nearest target pixel, half up, where the snap space puts it
    // (PrDrawSnapFlags). A rect, a corner rect's rect, a border's outer and inner edges and a clip rect round. So does
    // an image brush's tile: its start, and its far edge along an axis that does not repeat. Edges round only where the
    // snap space maps each axis onto an axis of the target.
    PrDrawEdges_Snapped,
};
typedef uint8_t PrDrawEdges;

// How a transform takes part in snapping (PrDrawEdges_Snapped). The snap space is the composition of the transforms
// from the root, except those that snap apart.
enum {
    PrDrawSnapFlag_X = 1 << 0,     // the transform's origin rounds to the nearest target pixel along x, half up
    PrDrawSnapFlag_Y = 1 << 1,     // and along y, both in the space that it is applied in
    PrDrawSnapFlag_Apart = 1 << 2, // the snap space inside is the one around it: snapped edges round where they would
                                   // lie without the transform, which then moves them

    // The transform maps a rectangle from the origin of the space inside it, whose four edges round to target pixels:
    // its translation and its scale change so that the rectangle fills the rounded edges. The transform must not rotate
    // or skew.
    PrDrawSnapFlag_Rect = 1 << 3,
};
typedef uint8_t PrDrawSnapFlags;

// A transform applied before the one around it, held in doubles, and how it snaps.
typedef struct PrDrawTransform {
    PrDAffine2 affine;
    PrDrawSnapFlags snap;
    PrVec2 snapExtent;          // the rectangle that PrDrawSnapFlag_Rect fits, from the origin
} PrDrawTransform;

// ---------------------------------------------------------------------------------------------------------------------
// Sources

// What a source draws from.
enum {
    PrDrawSourceKind_None,
    PrDrawSourceKind_Picture,
    PrDrawSourceKind_Texture,
};
typedef uint8_t PrDrawSourceKind;

// What an image brush, an Image leaf, a mask or a filter's image draws from. The kind decides which member is used.
//
// - Picture: `rect`, an area of the picture in its own space, which a renderer renders once at the target scale and
//   samples as an image.
// - Texture: `rect` of the picture that a texture holds (PrTexture, pr/texture.h), in the texels of the picture's
//   source (PrTextureView::source, or the view's own texels where that is zero), as `orientation` displays them. The
//   texture's owner keeps it current, and a renderer draws what it holds when it plans (prTextureViewRect maps the
//   rect), so a picture draws a texture whose contents change, as a video's or a canvas's do, without being recorded
//   again. A texture that holds nothing draws nothing. The texture is on the renderer's device, its values sRGB
//   encoded as a sampler reads them; a texture of a planar format is a picture of Y'CbCr (PrTextureView::ycbcr),
//   opaque, whose R'G'B' is read as sRGB encoded.
//
// A picture that records a source holds a reference to its picture or its texture.
PR_NO_PADDING_BEGIN
typedef struct PrDrawSource {
    PrDrawSourceKind kind;
    PrTextureOrientationFlags orientation;      // Texture
    uint8_t _pad[6];
    PrRect rect;
    union {
        const PrDrawPicture* picture;           // Picture
        const PrTexture* texture;               // Texture
        uint64_t _size;                         // keeps the union of 8 bytes where a pointer has 4
    };
} PrDrawSource;
PR_NO_PADDING_END

// Returns a source of each kind. For a Texture source, pass zero for a rect in stored texels, and the source's
// orientation for a brush that prDrawBrushImageUpright then turns upright.
PrDrawSource prDrawSourcePicture(const PrDrawPicture* picture, PrRect rect);
PrDrawSource prDrawSourceTexture(const PrTexture* texture, PrRect rect, PrTextureOrientationFlags orientation);

// Returns true if the source names an object of its kind and its rect has nonzero area.
bool prDrawSourceIsValid(PrDrawSource source);

// ---------------------------------------------------------------------------------------------------------------------
// Brushes

// The kinds of brush: a gradient, or an image source.
enum {
    PrDrawBrushKind_Linear,
    PrDrawBrushKind_Radial,
    PrDrawBrushKind_Conic,
    PrDrawBrushKind_Diamond,
    PrDrawBrushKind_Image,         // an image source, tiled
};
typedef uint8_t PrDrawBrushKind;

// The space that a brush's transform maps brush space into.
enum {
    PrDrawBrushSpace_User,         // the draw's coordinates
    PrDrawBrushSpace_ObjectBounds, // the unit square mapped onto the bounds of the fill geometry
    PrDrawBrushSpace_Target,       // the target's pixels, regardless of the transforms
};
typedef uint8_t PrDrawBrushSpace;

// How a brush extends past its range: a gradient past parameters 0 and 1, and an image brush past its tile along an
// axis.
enum {
    PrDrawExtend_Pad,          // extends the end colors, or the edge texels
    PrDrawExtend_Repeat,
    PrDrawExtend_Reflect,      // every other copy is reflected
    PrDrawExtend_None,         // nothing past the range
};
typedef uint8_t PrDrawExtend;

// How an image is sampled between its texels, and the flags beside it. Every source is sampled the same way, whatever
// its kind. Mipmap sampling reads the source's own mip levels; a renderer gives an image and a picture rendered for
// Mipmap sampling every level down to one texel, and reads a host texture's levels as the host made them. Cubic
// sampling is a hint of quality, as Canvas's high smoothing quality is: where it minifies, a renderer may sample as
// Mipmap does, and where it magnifies, by a cubic upscale of the texels, which it then samples as Linear does.
enum {
    PrDrawSampling_Nearest,
    PrDrawSampling_Linear,
    PrDrawSampling_Cubic,      // Catmull-Rom over the sixteen nearest texels, as a hint (see below)
    PrDrawSampling_Mipmap,     // Linear, from the two levels that the footprint's minor axis falls between

    PrDrawSamplingFlag_Kind = 0x0f,    // the sampling, one of the values above

    // The caller allows hardware sampling of a source whose rect is part of its texels: filtering reads the texels
    // around the rect. Without this flag, every tap stays within the rect.
    PrDrawSamplingFlag_Gutter = 0x10,
};
typedef uint8_t PrDrawSampling;

// Mipmap sampling is anisotropic. A pixel's footprint has a major and a minor axis, the longer and the shorter of the
// steps in texels to its neighbors across and down. The sampling spreads taps along the major axis, the fewest that
// each cover at most the minor axis grown by its 1 / kPrDrawAnisotropySlack, and at most kPrDrawMaxAnisotropy:
// ceil(major / (minor * (1 + 1 / kPrDrawAnisotropySlack))). Each tap reads the levels of the larger of its share of the
// major axis and the minor axis. The slack makes a footprint whose axes differ by rounding alone, as a uniform scale's
// can, one tap, which blurs along the minor axis by no more than the slack.
enum { kPrDrawMaxAnisotropy = 16 };
enum { kPrDrawAnisotropySlack = 256 };

// A gradient's color at `offset`.
PR_NO_PADDING_BEGIN
typedef struct PrDrawColorStop {
    float offset;               // along the gradient's parameter
    PrColor16 color;            // straight alpha

    // Where between this stop and the next the two colors mix evenly, as a fraction of the gap, below one. Zero means
    // no hint.
    float hint;

    // The stop's hue in degrees, in the brush's interpolation space, used if `hasHue` is set and that space is polar. A
    // stop without one takes its hue from `color`. If `color` leaves that hue powerless, as for a gray, the hue is
    // missing, and the stop takes the hue of the stop that it mixes with. A stated hue applies even where it is
    // powerless, which `color` cannot express.
    float hue;
    bool hasHue;
    uint8_t _pad[3];
} PrDrawColorStop;
PR_NO_PADDING_END

// How a gradient's stops mix their alpha with their color.
enum {
    PrDrawAlpha_Premultiplied,
    PrDrawAlpha_Straight,      // color and alpha interpolate separately, as SVG mixes them
};
typedef uint8_t PrDrawAlpha;

// How the copies of a repeated source are filtered.
enum {
    // Each copy is filtered on its own, as one tile that extends by Pad. A tap past a copy's edge reads the copy's edge
    // texels, and nothing paints between copies. Without this flag, the copies along a Repeat or Reflect axis form one
    // periodic image whose filter reads across a copy's edge into its neighbor.
    PrDrawTileFlag_Clamped = 0x01,
};
typedef uint8_t PrDrawTileFlags;

// How an image brush repeats its source.
PR_NO_PADDING_BEGIN
typedef struct PrDrawTiles {
    PrRect tile;                // one tile, in brush space
    PrVec2 spacing;             // the gap between tiles
    PrDrawExtend x;             // how tiles extend past `tile` along each axis
    PrDrawExtend y;
    PrDrawTileFlags flags;
    uint8_t _pad;
} PrDrawTiles;
PR_NO_PADDING_END

// A linear gradient: the parameter is 0 at `start` and 1 at `end`, along the line between them.
typedef struct PrDrawLinearGradient {
    PrVec2 start;
    PrVec2 end;
} PrDrawLinearGradient;

// A two-point conical gradient between two circles.
typedef struct PrDrawRadialGradient {
    PrVec2 start;               // the circle where the parameter is 0
    float startRadius;
    PrVec2 end;                 // the circle where the parameter is 1
    float endRadius;
} PrDrawRadialGradient;

// A conic gradient: the parameter sweeps once around `center`.
typedef struct PrDrawConicGradient {
    PrVec2 center;
    float angle;                // radians from +x, where the parameter is 0
} PrDrawConicGradient;

// A diamond gradient: the parameter is 0 at `center` and 1 on the diamond whose half-diagonals are `radii`.
typedef struct PrDrawDiamondGradient {
    PrVec2 center;
    PrVec2 radii;
} PrDrawDiamondGradient;

// An image brush's source and how it repeats.
PR_NO_PADDING_BEGIN
typedef struct PrDrawImageFill {
    PrDrawSource source;       // what spans one tile
    PrDrawTiles tiles;

    // The brightest color that the image paints, as a multiple of SDR white, or zero for no limit. A texel past it is
    // scaled down to it (prColorLimit).
    float limit;

    PrDrawSampling sampling;
    uint8_t _pad[7];
} PrDrawImageFill;
PR_NO_PADDING_END

// A brush: paint that varies over the area it covers. Its kind decides which member of the union it uses. A brush
// starts from one of the functions below, since its neutral transform and opacity are not zero.
PR_NO_PADDING_BEGIN
typedef struct PrDrawBrush {
    PrDrawBrushKind kind;
    PrDrawBrushSpace space;
    PrDrawExtend extend;                   // gradients
    PrColorSpace interpolationSpace;       // gradients: the space that stops mix in
    PrColorHueMethod hueMethod;            // gradients interpolating in a polar space
    PrDrawAlpha interpolationAlpha;        // gradients
    uint8_t _pad0[2];
    PrAffine2 transform;                    // brush space to the space that `space` names
    uint32_t stopCount;
    float opacity;                            // multiplies the brush's alpha
    const PrDrawColorStop* PR_NULLABLE stops; // gradients: offsets nondecreasing
    PR_PAD(0, 4)
    union {
        PrDrawLinearGradient linear;       // Linear
        PrDrawRadialGradient radial;       // Radial
        PrDrawConicGradient conic;         // Conic
        PrDrawDiamondGradient diamond;     // Diamond
        PrDrawImageFill image;             // Image
    };
} PrDrawBrush;
PR_NO_PADDING_END

// Returns a brush of `kind` in user space, with the identity transform, at an opacity of one, with no stops and no
// source. A gradient pads past its ends and interpolates premultiplied in sRGB, with hues taking the shorter way. An
// image brush pads its tile, with linear sampling.
PrDrawBrush prDrawBrushDefault(PrDrawBrushKind kind);

// Returns an image brush that places `source` on `destination`, in the draw's space, and extends its edge texels beyond
// it.
PrDrawBrush prDrawBrushImage(PrDrawSource source, PrRect destination, PrDrawSampling sampling);

// Makes an image brush show its source upright. `orientation` says how the stored texels are displayed
// (PrTextureOrientationFlags), and `region` is the rect of stored texels that hold the picture: for a Texture source,
// the extent of the picture's source from the origin. Before the call, the source's rect is in displayed texels; after
// it, in stored texels, with no orientation, and the transform and tiles changed so that the displayed texels span the
// tile. Any other brush, or a zero `orientation`, is left unchanged.
void prDrawBrushImageUpright(PrDrawBrush* brush, PrTextureOrientationFlags orientation, PrRect region);

// Returns a gradient brush over `stops`, in user space with the identity transform, at an opacity of one.
PrDrawBrush prDrawBrushLinear(PrVec2 start, PrVec2 end, const PrDrawColorStop* stops, uint32_t stopCount);
PrDrawBrush prDrawBrushRadial(PrVec2 start, float startRadius, PrVec2 end, float endRadius,
    const PrDrawColorStop* stops, uint32_t stopCount);
PrDrawBrush prDrawBrushConic(PrVec2 center, float angle, const PrDrawColorStop* stops, uint32_t stopCount);
PrDrawBrush prDrawBrushDiamond(PrVec2 center, PrVec2 radii, const PrDrawColorStop* stops, uint32_t stopCount);

// ---------------------------------------------------------------------------------------------------------------------
// Strokes and paint

// The position of a closed contour's stroke relative to the contour.
enum {
    PrDrawStrokeAlign_Center,
    PrDrawStrokeAlign_Inside,  // twice the width, cut to the shape's interior
    PrDrawStrokeAlign_Outside, // twice the width, cut to the shape's exterior
};
typedef uint8_t PrDrawStrokeAlign;

// A stroke: its shape, and how it is placed and painted. It is measured in the space of the draw that it strokes, so
// the transforms scale it. A width of zero or less strokes nothing.
typedef struct PrDrawStroke {
    PrPathStroke shape;
    PrDrawStrokeAlign align;   // ignored for open contours, which stroke centered
} PrDrawStroke;

// Returns a centered stroke with the shape that prPathStrokeDefault returns.
PrDrawStroke prDrawStrokeDefault(void);

// How a draw paints: a color or a brush, over its fill or along its stroke, composited onto the target. A zero paint
// other than its color fills antialiased, source-over with normal blending. Each recording function says which fields
// it reads.
typedef struct PrDrawPaint {
    PrColor16 color;                            // straight alpha; unused with a brush
    const PrDrawBrush* PR_NULLABLE brush;
    const PrDrawStroke* PR_NULLABLE stroke;    // null to fill
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
    PrDrawEdges edges;
} PrDrawPaint;

// ---------------------------------------------------------------------------------------------------------------------
// Geometry

// The kinds of geometry that a Shape fills or strokes and that a clip cuts to.
enum {
    PrDrawGeometryKind_Rect,
    PrDrawGeometryKind_CornerRect,
    PrDrawGeometryKind_Ellipse,
    PrDrawGeometryKind_Line,       // stroked only
    PrDrawGeometryKind_Polyline,
    PrDrawGeometryKind_Path,
};
typedef uint8_t PrDrawGeometryKind;

// A geometry. Its kind decides which member it uses. A picture copies a polyline's points and clones a path.
typedef struct PrDrawGeometry {
    PrDrawGeometryKind kind;
    PrPathFillRule rule;                // Polyline and Path
    union {
        PrRect rect;                    // Rect
        PrCornerRect cornerRect;        // CornerRect
        struct {
            PrVec2 center;
            PrVec2 radii;
        } ellipse;                      // Ellipse, upright: a transform turns it
        struct {
            PrVec2 start;
            PrVec2 end;
        } line;                         // Line
        const PrPathPolyline* polyline; // Polyline
        const PrPath* path;             // Path
    };
} PrDrawGeometry;

// Returns a geometry of each kind.
PrDrawGeometry prDrawGeometryRect(PrRect rect);
PrDrawGeometry prDrawGeometryCornerRect(PrCornerRect shape);
PrDrawGeometry prDrawGeometryEllipse(PrVec2 center, PrVec2 radii);
PrDrawGeometry prDrawGeometryLine(PrVec2 start, PrVec2 end);
PrDrawGeometry prDrawGeometryPolyline(const PrPathPolyline* polyline, PrPathFillRule rule);
PrDrawGeometry prDrawGeometryPath(const PrPath* path, PrPathFillRule rule);

// A clip: everything outside the geometry is cut away. `target` places the geometry in target pixels regardless of the
// transforms; it is valid only for a Rect.
typedef struct PrDrawClip {
    PrDrawGeometry geometry;
    PrDrawEdges edges;
    bool target;
} PrDrawClip;

// ---------------------------------------------------------------------------------------------------------------------
// Boxes and text decoration

// The styles of a side of a border. Hidden and none both paint nothing; they differ only for a client that resolves
// conflicts between borders, such as a table that collapses its borders.
enum {
    PrDrawBorderStyle_None,
    PrDrawBorderStyle_Solid,
    PrDrawBorderStyle_Double,
    PrDrawBorderStyle_Dotted,
    PrDrawBorderStyle_Dashed,
    PrDrawBorderStyle_Groove,
    PrDrawBorderStyle_Ridge,
    PrDrawBorderStyle_Inset,
    PrDrawBorderStyle_Outset,
    PrDrawBorderStyle_Hidden,
};
typedef uint8_t PrDrawBorderStyle;

// The most times a pattern repeats along its length: a border side's dashes or dots, or a wavy decoration's wave.
enum { kPrDrawPatternMaxPeriods = 4096 };

// One side of a border, painted with its color or its brush.
typedef struct PrDrawBorderSide {
    float width;
    PrDrawBorderStyle style;
    PrColor16 color;                        // straight alpha; unused with a brush
    const PrDrawBrush* PR_NULLABLE brush;

    // Dashed and Dotted: how many times the pattern repeats along the side, from 1 through kPrDrawPatternMaxPeriods.
    // Zero fits the pattern to the side's length.
    uint32_t patternPeriods;
} PrDrawBorderSide;

// A border around a box, with a side for each edge.
typedef struct PrDrawBorder {
    PrCornerRect shape;                         // the outer edge
    PrDrawBorderSide sides[PrRectSide_Count];
} PrDrawBorder;

// Which side of its box a shadow falls on.
enum {
    PrDrawShadowKind_Drop,     // outside the box, beneath it
    PrDrawShadowKind_Inner,    // inside the box's opening
};
typedef uint8_t PrDrawShadowKind;

// A blurred shadow of a box.
typedef struct PrDrawShadow {
    PrDrawShadowKind kind;
    bool nonScaling;                    // `sigma` and `offset` are in target pixels
    PrCornerRect shape;                 // the caster, or the opening of an inner shadow
    PrVec2 offset;
    float sigma;                        // the blur's standard deviation
    float spread;
} PrDrawShadow;

// Returns how far a Gaussian blur of standard deviation `sigma` reaches past what it blurs, in the units of `sigma`:
// four sigmas, or zero for a sigma that is not above zero. Every bound of a blur, a shadow and a filter derives from
// it, so a producer that bounds what a blur draws, as one that invalidates or hit tests it does, agrees with the
// renderers.
float prDrawBlurReach(float sigma);

// The styles of a text decoration, as CSS text-decoration-style names them.
enum {
    PrDrawDecorationStyle_Solid,
    PrDrawDecorationStyle_Double,
    PrDrawDecorationStyle_Dotted,
    PrDrawDecorationStyle_Dashed,
    PrDrawDecorationStyle_Wavy,
};
typedef uint8_t PrDrawDecorationStyle;

// A line under, over or through text, running right from `origin`.
typedef struct PrDrawDecoration {
    PrVec2 origin;                      // the start of the center line
    float length;
    float thickness;
    PrDrawDecorationStyle style;
    float wavelength;                   // Wavy
    float amplitude;                    // Wavy
    float phase;                        // Wavy: how far into the wave the origin is
} PrDrawDecoration;

// ---------------------------------------------------------------------------------------------------------------------
// Images

// How a nine-slice fills an edge or its center.
enum {
    PrDrawSliceMode_Stretch,   // one copy scaled
    PrDrawSliceMode_Repeat,    // copies at their scaled size, centered, cut at both ends
    PrDrawSliceMode_Round,     // scaled so a whole number of copies fit
    PrDrawSliceMode_Space,     // a whole number of copies, with the remainder spread between them
};
typedef uint8_t PrDrawSliceMode;

// An image divided by four insets into corners, edges and a center, which stretch or repeat to fill a destination.
typedef struct PrDrawNineSlice {
    float slices[PrRectSide_Count];     // insets into the source's rect
    float widths[PrRectSide_Count];     // insets into the destination
    PrDrawSliceMode horizontal;         // the top and bottom edges, and the center
    PrDrawSliceMode vertical;           // the left and right edges, and the center
    bool center;                        // whether the center paints
} PrDrawNineSlice;

// An image placed on a destination rectangle: its source's rect stretched over it, or nine-sliced if `slices` is set.
typedef struct PrDrawImageDraw {
    PrDrawSource source;
    PrRect destination;
    PrDrawSampling sampling;
    const PrDrawNineSlice* PR_NULLABLE slices;
} PrDrawImageDraw;

// ---------------------------------------------------------------------------------------------------------------------
// Layers

// Which value of a mask's pixels masks a layer.
enum {
    PrDrawMaskMode_Alpha,
    PrDrawMaskMode_Luminance,
};
typedef uint8_t PrDrawMaskMode;

// A mask over a layer, in the layer's space. Its value is its brush's: Alpha mode reads the alpha, Luminance mode the
// luminance in `space` (sRGB or sRGB-linear) times the alpha, and `invert` takes one minus the value.
typedef struct PrDrawMask {
    PrDrawBrush brush;         // an image brush over a picture, for drawn content
    PrDrawMaskMode mode;
    PrColorSpace space;
    bool invert;
} PrDrawMask;

// A layer: its contents, then each effect that is set, in this order.
//
// 1. `projection` draws the contents flat in their plane and places the plane through a matrix that maps (x, y, 0, 1)
//    to homogeneous coordinates of the space around the layer. `bounds` must then be set: it is the part of the plane
//    that draws. The plane is cut where w falls below a small fraction of its largest w over `bounds`.
// 2. `filter` runs over the contents.
// 3. `backdrop` runs over what lies beneath. An isolated layer's result composites over the backdrop's. The contents
//    of a layer that is not isolated draw over the backdrop's result, which the filter then runs over with them, so
//    that their blend modes reach it, as a PDF group that is not isolated starts with its backdrop.
// 4. `clip` cuts the result.
// 5. `mask` masks it.
// 6. `opacity` scales it.
// 7. The result blends by `blendMode` and composites by `composite` onto what lies beneath, in `space`.
//
// `isolated` and `knockout` change how the contents meet each other: an isolated layer's blend modes do not reach what
// lies beneath, and each child of a knockout layer composites against the layer's initial state. A layer with any
// effect from step 2 on, or knockout, or `backdropRoot`, is a backdrop root: a backdrop inside reads only what the
// layer drew before it. Otherwise a backdrop inside reads what lies beneath the layer.
//
// `bounds` is where the contents may draw, in the layer's space, or empty if unknown; a recording computes it for a
// layer that does not set it. A layer with no effect, not isolated, not knockout and with no key, is no layer and is
// not recorded.
//
// A layer with a `key` takes values from the play that draws it (PrDrawValue): its opacity, its projection, and a
// transform that applies around it, in place of those it was recorded with, so that a compositor animates them without
// recording again. It plays as recorded where the play gives it none. Whether it is a backdrop root is decided by what
// it was recorded with. One that plays with no effect and is not isolated is no group: what blends inside it blends
// with what lies beneath it. It may leave `bounds` empty, with a projection too, to take those of what it holds. A
// layer's bounds hold what it holds as recorded, which a keyed layer inside that a play moves may draw past.
typedef struct PrDrawLayer {
    PrRect bounds;
    uint64_t key;                       // zero for none
    const PrMatrix4* PR_NULLABLE projection;
    const PrDrawFilter* PR_NULLABLE filter;
    const PrDrawFilter* PR_NULLABLE backdrop;
    const PrDrawClip* PR_NULLABLE clip;
    const PrDrawMask* PR_NULLABLE mask;
    float opacity;
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
    PrColorSpace space;                 // sRGB or sRGB-linear (SVG's color-interpolation)
    bool isolated;
    bool knockout;
    bool backdropRoot;
} PrDrawLayer;

// Returns a layer with no effect: full opacity, source-over, normal blending, in sRGB.
PrDrawLayer prDrawLayerDefault(void);

// Returns true if the layer has an effect, is isolated or knockout, or has a key, so that it is recorded.
bool prDrawLayerIsLayer(const PrDrawLayer* layer);

// Returns true if a backdrop inside the layer reads only what the layer drew before it.
bool prDrawLayerIsBackdropRoot(const PrDrawLayer* layer);

// Writes to `area` where the layer's result may draw, in the layer's space, before its clip, and returns true, if that
// is known: its bounds, spread by its filter as far as the filter moves what it reads and cut to the filter's region,
// with its backdrop's region. Returns false if the result may draw anywhere: its bounds are not known, or its operator
// is unbounded.
bool prDrawLayerResultArea(const PrDrawLayer* layer, PrRect* area);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

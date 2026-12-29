// The records of draw streams, as executors read them: the instances of a pass, and the records of the shapes, paints
// and tiles that they read, laid out as the GPU executor's shaders read them (draw_gpu_programs.slang), so that it
// uploads a stream's bytes as they are and its C reads them as the structures below. The shaders compile this file too:
// each field's type is on the left of PR_DRAW_TYPE for C, and on its right for the shaders, of the same size.
//
// Every field lies at a multiple of its shader type's alignment (16 bytes for a 4-vector, 8 for a 2-vector, 4 for a
// scalar or an array of scalars), no field is a 3-vector, and every record's size is a multiple of 16 bytes, or of 8
// for a record of 2-vectors and scalars, so C and every shader target lay a record out alike (pr/gpu.slang). The build
// checks that the records that the shaders load (PR_DRAW_STREAM_RECORDS) lay out under these rules, and gives their
// sizes to C++, which asserts them (cmake/shader_library.cmake). The plan's coverage records (pr/draw_plan.h) follow
// the same rules.

#pragma once

#if defined(__SLANG__)

// A field of type `shaderType` in the shaders, which is `cType` in C; a record; and a public enumeration's value.
#define PR_DRAW_TYPE(cType, shaderType) shaderType
#define PR_DRAW_RECORD(Name) struct Name
#define PR_DRAW_PUBLIC(name, value) static const uint32_t name = value;

// The members of an enumeration convert to uint only where it has that type, which C leaves out: this file's
// enumerations have it, as a macro does not expand itself.
#define enum enum : uint

// A projective matrix, by rows (PrMatrix3).
PR_DRAW_RECORD(PrDrawStreamMatrix3) {
    float m[3][3];
};

// An affine map: the images of x, y and the origin (PrAffine2).
typealias PrDrawStreamAffine2 = float2[3];

#else

#include "pr/base.h"
#include "pr/draw_filter.h"
#include "pr/draw_plan.h"
#include "pr/geom.h"
#include "pr/vec.h"

// A field of type `cType` in C, which is `shaderType` in the shaders; a record; and a check of a public value.
#define PR_DRAW_TYPE(cType, shaderType) cType
#define PR_DRAW_RECORD(Name) \
    typedef struct Name Name; \
    struct Name
#define PR_DRAW_PUBLIC(name, value) PR_STATIC_ASSERT((uint32_t)(name) == (value));

// Four lanes of 32 bits, which the shaders read as a 4-vector.
typedef struct PrDrawStreamUint4 {
    uint32_t lanes[4];
} PrDrawStreamUint4;

// Four floats, which the shaders read as a float4.
typedef struct PrDrawStreamFloat4 {
    float lanes[4];
} PrDrawStreamFloat4;

#endif

PR_ASSUME_NONNULL_BEGIN

// ---------------------------------------------------------------------------------------------------------------------
// Constants

// A program, which a pipeline of its own draws. Every program reads one layout of instance (PrDrawStreamInstanceQuad),
// so that any run draws with Generic, which computes every instance, while the pipeline of its own program, which
// computes only what its instances need, compiles (draw_gpu_segment.cpp's placeOf chooses it).
enum {
    PrDrawStreamProgram_Solid,          // a color over whole pixels
    PrDrawStreamProgram_Glyph,          // a coverage texel, of an atlas page or a path's cell, times the color
    PrDrawStreamProgram_Image,          // an image's or a view's sample, times the color
    PrDrawStreamProgram_Generic,        // its covers' coverage times its paint, times the color

    // Generic's paint and covers composited onto the destination by reading it, and mixed with it by the coverage.
    PrDrawStreamProgram_Read,
    PrDrawStreamProgram_Count,
};
typedef uint32_t PrDrawStreamProgram;

// The gradients that a ramp paint draws (PrDrawStreamRampRecord::form), kind * PrDrawStreamGradientExtend_Count +
// extend. Linear is a diamond's too, whose parameter is linear in the brush point's distances from its center along
// each axis. Radial is a cone of two circles, and Focal one whose parameter is a root of a linear equation, as where
// the start circle touches the end circle from within (prDrawGradientParameter).
enum {
    PrDrawStreamGradient_Linear,
    PrDrawStreamGradient_Radial,
    PrDrawStreamGradient_Focal,
    PrDrawStreamGradient_Conic,
    PrDrawStreamGradient_Count,
};
typedef uint32_t PrDrawStreamGradient;

// How a gradient extends past its ends (PrDrawExtend): Pad, which also draws None, whose ramp ends transparent; and
// Repeat and Reflect, which map the parameter into [0, 1].
enum {
    PrDrawStreamGradientExtend_Pad,
    PrDrawStreamGradientExtend_Repeat,
    PrDrawStreamGradientExtend_Reflect,
    PrDrawStreamGradientExtend_Count,
};
typedef uint32_t PrDrawStreamGradientExtend;

// The variant of the Image program: the views that its instances read are of one channel, which holds alpha, as the
// frame's plan makes their surface.
PR_CONSTANT uint32_t kPrDrawStreamImageSingle = 1;
PR_CONSTANT uint32_t kPrDrawStreamImageVariants = 2;

// The variant of the Generic and Read programs: the kinds of what each instance of its draws paints and covers with,
// each in a field of its own as its value plus one: its paint's form (PrDrawStreamPaintForm), its ramp's gradient
// (PrDrawStreamRampRecord::form), and each cover's kind (PrDrawStreamCover), kPrDrawStreamVariantBoxShadow for a box
// shadow. Variant zero names none, which its instances' data then name, and draws any instance.
PR_CONSTANT uint32_t kPrDrawStreamVariantPaintShift = 0;
PR_CONSTANT uint32_t kPrDrawStreamVariantPaintBits = 3;
PR_CONSTANT uint32_t kPrDrawStreamVariantGradientShift = 3;
PR_CONSTANT uint32_t kPrDrawStreamVariantGradientBits = 4;
PR_CONSTANT uint32_t kPrDrawStreamVariantCoverShift = 7;
PR_CONSTANT uint32_t kPrDrawStreamVariantCoverBits = 4;
PR_CONSTANT uint32_t kPrDrawStreamVariantBoxShadow = 9;

// How a Read instance composites (PrDrawStreamInstanceQuad::facts): whether it composites over transparency (a
// knockout) and in linear light; and from kPrDrawStreamReadOpShift its operator (PrDrawComposite), and from
// kPrDrawStreamReadModeShift its blend mode (PrDrawBlendMode).
PR_CONSTANT uint32_t kPrDrawStreamReadKnockout = 2;
PR_CONSTANT uint32_t kPrDrawStreamReadLinear = 4;
PR_CONSTANT uint32_t kPrDrawStreamReadOpShift = 3;
PR_CONSTANT uint32_t kPrDrawStreamReadModeShift = 7;

// The corners of a shadow's shape and its caster: of one ellipse's radii at every corner of each, which are within its
// half size, or square (a PrDrawStreamBoxShadow); of any ellipse at each corner, convex, or square; or of any curve,
// convex or concave (each a PrDrawStreamRoundedShadow), whose sharp shadow the encoder lowers to a path.
enum {
    PrDrawStreamShadowKind_Box,
    PrDrawStreamShadowKind_Elliptic,
    PrDrawStreamShadowKind_Shaped,
    PrDrawStreamShadowKind_Count,
};
typedef uint32_t PrDrawStreamShadowKind;

// An address mode of the samplers along one axis.
enum {
    PrDrawStreamAddress_Clamp,
    PrDrawStreamAddress_Repeat,
    PrDrawStreamAddress_Mirror,
    PrDrawStreamAddress_Count,
};
typedef uint32_t PrDrawStreamAddress;

// The samplers that Image paints and steps filter with: each pair of address modes along x and y at x *
// PrDrawStreamAddress_Count + y, bilinear from the first level, then the same pairs trilinear and anisotropic from
// kPrDrawStreamAnisotropicSamplers, then the same pairs nearest from kPrDrawStreamNearestSamplers.
PR_CONSTANT uint32_t kPrDrawStreamAnisotropicSamplers = PrDrawStreamAddress_Count * PrDrawStreamAddress_Count;
PR_CONSTANT uint32_t kPrDrawStreamNearestSamplers = 2 * kPrDrawStreamAnisotropicSamplers;
PR_CONSTANT uint32_t kPrDrawStreamSamplers = 3 * kPrDrawStreamAnisotropicSamplers;

// The side of a tile of a path's segments (DrawGpuCoverage_TilesNonZero), in pixels.
PR_CONSTANT uint32_t kPrDrawStreamTileSide = 16;

// The values of the public enumerations that the records carry.
PR_DRAW_PUBLIC(PrDrawExtend_Pad, 0)
PR_DRAW_PUBLIC(PrDrawExtend_Repeat, 1)
PR_DRAW_PUBLIC(PrDrawExtend_Reflect, 2)
PR_DRAW_PUBLIC(PrDrawExtend_None, 3)
PR_DRAW_PUBLIC(PrDrawTileFlag_Clamped, 1)
PR_DRAW_PUBLIC(PrDrawSampling_Nearest, 0)
PR_DRAW_PUBLIC(PrDrawSampling_Linear, 1)
PR_DRAW_PUBLIC(PrDrawSampling_Mipmap, 2)
PR_DRAW_PUBLIC(kPrDrawMaxAnisotropy, 16)
PR_DRAW_PUBLIC(kPrDrawAnisotropySlack, 256)
PR_DRAW_PUBLIC(PrDrawComposite_SourceOver, 0)
PR_DRAW_PUBLIC(PrDrawComposite_Clear, 1)
PR_DRAW_PUBLIC(PrDrawComposite_Copy, 2)
PR_DRAW_PUBLIC(PrDrawComposite_SourceIn, 3)
PR_DRAW_PUBLIC(PrDrawComposite_SourceOut, 4)
PR_DRAW_PUBLIC(PrDrawComposite_SourceAtop, 5)
PR_DRAW_PUBLIC(PrDrawComposite_DestinationOver, 6)
PR_DRAW_PUBLIC(PrDrawComposite_DestinationIn, 7)
PR_DRAW_PUBLIC(PrDrawComposite_DestinationOut, 8)
PR_DRAW_PUBLIC(PrDrawComposite_DestinationAtop, 9)
PR_DRAW_PUBLIC(PrDrawComposite_Xor, 10)
PR_DRAW_PUBLIC(PrDrawComposite_Lighter, 11)
PR_DRAW_PUBLIC(PrDrawComposite_PlusLighter, 12)
PR_DRAW_PUBLIC(PrDrawComposite_PlusDarker, 13)
PR_DRAW_PUBLIC(PrDrawBlendMode_Normal, 0)
PR_DRAW_PUBLIC(PrDrawBlendMode_Multiply, 1)
PR_DRAW_PUBLIC(PrDrawBlendMode_Screen, 2)
PR_DRAW_PUBLIC(PrDrawBlendMode_Overlay, 3)
PR_DRAW_PUBLIC(PrDrawBlendMode_Darken, 4)
PR_DRAW_PUBLIC(PrDrawBlendMode_Lighten, 5)
PR_DRAW_PUBLIC(PrDrawBlendMode_ColorDodge, 6)
PR_DRAW_PUBLIC(PrDrawBlendMode_ColorBurn, 7)
PR_DRAW_PUBLIC(PrDrawBlendMode_HardLight, 8)
PR_DRAW_PUBLIC(PrDrawBlendMode_SoftLight, 9)
PR_DRAW_PUBLIC(PrDrawBlendMode_Difference, 10)
PR_DRAW_PUBLIC(PrDrawBlendMode_Exclusion, 11)
PR_DRAW_PUBLIC(PrDrawBlendMode_HardMix, 12)
PR_DRAW_PUBLIC(PrDrawBlendMode_Hue, 13)
PR_DRAW_PUBLIC(PrDrawBlendMode_Saturation, 14)
PR_DRAW_PUBLIC(PrDrawBlendMode_Color, 15)
PR_DRAW_PUBLIC(PrDrawBlendMode_Luminosity, 16)

// ---------------------------------------------------------------------------------------------------------------------
// The plan's coverage records, as the shaders read them from a segment's values

// PrDrawPlanQuad.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamQuad) {
    PR_DRAW_TYPE(PrRect, float4) rect;
    PR_DRAW_TYPE(PrAffine2, PrDrawStreamAffine2) toSurface;
    uint32_t _pad[2];
};
PR_NO_PADDING_END

// PrDrawPlanCornerRect.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamCornerRect) {
    PR_DRAW_TYPE(PrRect, float4) rect;
    PR_DRAW_TYPE(PrVec2, float2) radii[4];
    float shapes[4];
};
PR_NO_PADDING_END

// PrDrawPlanWedge, and room to a multiple of 16 bytes.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamWedge) {
    float lines[4][3];
    PR_DRAW_TYPE(PrVec2, float2) split;
    uint32_t reaching;
    uint32_t _pad;
};
PR_NO_PADDING_END

// PrDrawPlanShadowRecord without its quad.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamShadow) {
    PrDrawStreamCornerRect shape;
    PrDrawStreamCornerRect caster;
    float sigma;
    uint32_t inner;
    uint32_t _pad[2];
};
PR_NO_PADDING_END

// ---------------------------------------------------------------------------------------------------------------------
// The records of shapes that the generic program reads, which the encoder derives from a coverage record of the plan's,
// once for each, into the segment's shapes. Each is a frame, then what its program reads.

// The map from the segment's pixels into a shape's local space, the inverse of its quad's (PrDrawPlanQuad): its first
// two images, those of x and y, are local space's change across the pixels' x and y.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamShapeFrame) {
    PR_DRAW_TYPE(PrAffine2, PrDrawStreamAffine2) fromSurface;
    uint32_t _pad[2];
};
PR_NO_PADDING_END

// A rectangle whose corners are quarters of ellipses or square (a PrDrawPlanCornerRect of such corners): its center and
// half size, and each corner's radii within the size, or zero for a square corner. A rounded cover reads one after its
// frame, and Ring two, the outer, then the inner.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamRounded) {
    PR_DRAW_TYPE(PrDrawStreamFloat4, float4) box;
    PR_DRAW_TYPE(PrVec2, float2) radii[4];
};
PR_NO_PADDING_END

// A box shadow whose shape and caster each have one radius at every corner (PrDrawStreamShadowKind_Box): the center and
// half size of each, their radii, within the half size, or zero for square corners, and the blur: 1 / (sigma sqrt 2),
// the Gaussian's reach, and the half height of the shape's straight middle, between the bands of its corners' rows.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamBoxShadow) {
    PR_DRAW_TYPE(PrDrawStreamFloat4, float4) shape;
    PR_DRAW_TYPE(PrDrawStreamFloat4, float4) caster;
    PR_DRAW_TYPE(PrVec2, float2) radii;
    PR_DRAW_TYPE(PrVec2, float2) casterRadii;
    PR_DRAW_TYPE(PrDrawStreamFloat4, float4) blur;
};
PR_NO_PADDING_END

// A box shadow of other radii at each corner (PrDrawStreamShadowKind_Elliptic), or of other curves, whose corners it
// draws as ellipses of their radii, or square for a concave one, which its blur approximates: its shape and its caster,
// and the blur: 1 / (sigma sqrt 2), the Gaussian's reach, and the top and the bottom of the shape's straight middle,
// between the bands of its corners' rows.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamRoundedShadow) {
    PrDrawStreamRounded shape;
    PrDrawStreamRounded caster;
    PR_DRAW_TYPE(PrDrawStreamFloat4, float4) blur;
};
PR_NO_PADDING_END

// ---------------------------------------------------------------------------------------------------------------------
// A segment's records, which the executor derives from it once and keeps in a buffer of the device

// What covers an instance's pixels: each of its covers' coverage at the pixel (PrDrawStreamCoverRef), by its kind
// (PrDrawStreamCover, in the low bits of `kind`), which the Generic program computes and multiplies. Rounded, Ring and
// Shadow: a shape's record in the segment's shapes at `source` (a PrDrawStreamShapeFrame, then one PrDrawStreamRounded,
// two, or a PrDrawStreamBoxShadow or a PrDrawStreamRoundedShadow by kPrDrawStreamCoverBox), at the pixel's area in
// local space. Wedge: a clip's wedge (PrDrawPlanWedge), its record a frame and the PrDrawStreamWedge, at the part of
// the pixel that the quarter of its center keeps. Page: an atlas page of the frame's, its index plus one as `source`,
// `texel` being what a pixel of the segment adds to be its texel. Cell: a cell of the segment's coverage textures,
// whose handle `source` is, and whose texture's extent in cells `kind` holds from kPrDrawStreamCoverAcrossShift and
// kPrDrawStreamCoverDownShift. View: a view of coverage, the segment's slot plus one as `source`, whose red holds
// coverage for a surface of one channel and alpha otherwise.
enum {
    PrDrawStreamCover_None,
    PrDrawStreamCover_Rounded,
    PrDrawStreamCover_Ring,
    PrDrawStreamCover_Shadow,
    PrDrawStreamCover_Wedge,
    PrDrawStreamCover_Page,
    PrDrawStreamCover_Cell,
    PrDrawStreamCover_View,
};
typedef uint32_t PrDrawStreamCover;
PR_CONSTANT uint32_t kPrDrawStreamCoverKind = 0xf;
PR_CONSTANT uint32_t kPrDrawStreamCoverAliased = 0x10;     // a shape covers a pixel whose center it holds
PR_CONSTANT uint32_t kPrDrawStreamCoverInvert = 0x20;      // what lies outside a shape; an inset shadow
PR_CONSTANT uint32_t kPrDrawStreamCoverUncut = 0x40;       // a shadow whose caster's edge crosses no pixel of it
PR_CONSTANT uint32_t kPrDrawStreamCoverBox = 0x80;         // a shadow of one radius at every corner
PR_CONSTANT uint32_t kPrDrawStreamCoverPaint = 0x100;      // Read: the paint's mask, which multiplies the paint
PR_CONSTANT uint32_t kPrDrawStreamCoverAcrossShift = 16;
PR_CONSTANT uint32_t kPrDrawStreamCoverDownShift = 24;
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamCoverRef) {
    PR_DRAW_TYPE(PrIVec2, int2) texel;
    uint32_t source;
    uint32_t kind;
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamCovers = 3;

// What paints an instance (PrDrawStreamInstanceQuad::paint), times its color, and where its record lies (`paintAt`).
// Color: its color alone. Image: a texture's sample, of a PrDrawStreamSampleRecord in the segment's shapes. View: a
// view's texel at the pixel, of a PrDrawStreamViewRecord there. Ramp: a gradient, of a PrDrawStreamRampRecord in the
// segment's shapes.
enum {
    PrDrawStreamPaintForm_Color,
    PrDrawStreamPaintForm_Image,
    PrDrawStreamPaintForm_View,
    PrDrawStreamPaintForm_Ramp,
};
typedef uint32_t PrDrawStreamPaintForm;

// An instance of every program, whole: a quad of whole pixels, `lo` to `hi` in the segment's pixels, its color,
// premultiplied half floats, its paint and its covers, and for Read, the part of each pixel that its quad covers and
// how it composites (kPrDrawStreamReadKnockout and the others). Its fields are 2-vectors and scalars, so a run's
// instances lie at multiples of 8 bytes.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamInstanceQuad) {
    PR_DRAW_TYPE(PrIVec2, int2) lo;
    PR_DRAW_TYPE(PrIVec2, int2) hi;
    PR_DRAW_TYPE(PrColor16, uint2) color;
    uint32_t paint;
    uint32_t paintAt;
    PrDrawStreamCoverRef covers[kPrDrawStreamCovers];
    float cover;
    uint32_t facts;
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamInstanceCovers = 32;     // the byte offset of `covers`
PR_CONSTANT uint32_t kPrDrawStreamCoverSource = 8;         // the byte offset of a cover's `source`

// The instances of a run of Solid, Glyph or Image, which read no more of an instance than these hold, as written: its
// quad and color; and a Glyph's first cover, or an Image's paint and where its record lies. Every other field is as an
// instance of no paint and no other cover has it. A run of Generic or Read holds whole instances.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamInstanceSolid) {
    PR_DRAW_TYPE(PrIVec2, int2) lo;
    PR_DRAW_TYPE(PrIVec2, int2) hi;
    PR_DRAW_TYPE(PrColor16, uint2) color;
};
PR_DRAW_RECORD(PrDrawStreamInstanceGlyph) {
    PR_DRAW_TYPE(PrIVec2, int2) lo;
    PR_DRAW_TYPE(PrIVec2, int2) hi;
    PR_DRAW_TYPE(PrColor16, uint2) color;
    PrDrawStreamCoverRef cover;
};
PR_DRAW_RECORD(PrDrawStreamInstanceImage) {
    PR_DRAW_TYPE(PrIVec2, int2) lo;
    PR_DRAW_TYPE(PrIVec2, int2) hi;
    PR_DRAW_TYPE(PrColor16, uint2) color;
    uint32_t paint;
    uint32_t paintAt;
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamGlyphCover = 24;          // the byte offset of a Glyph instance's `cover`

// An Image paint: the homogeneous point of its texture at the segment's origin, and its change along the pixels' x and
// y, which a pixel divides by its third coordinate, so that a projective brush is sampled as an affine one is. The
// texture is a segment's image, whose handle `texture` is and whose texture coordinates the points are, or a view, the
// segment's slot plus one with kPrDrawStreamImageView set, whose surface's texels the points are, as the frame places
// them. Its sampler extends the texture along each axis, but for copies that are each filtered on their own (`flags` of
// kPrDrawStreamCopies, kPrDrawStreamCopiesRepeatX and the others): the texture holds one copy, from 0 to 1 along each
// axis, and each point reads its copy's texels alone, through a sampler that clamps. A texture of straight alpha that
// its sampler reads in one tap, as Nearest does, is premultiplied after it (kPrDrawStreamSampleStraight).
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamSampleRecord) {
    float uv[3];
    float dx[3];
    float dy[3];
    uint32_t texture;
    uint32_t sampler;
    uint32_t flags;
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamSampleTexture = 36;      // the byte offset of `texture`
PR_CONSTANT uint32_t kPrDrawStreamImageView = 0x80000000u;
PR_CONSTANT uint32_t kPrDrawStreamCopiesRepeatX = 1u << 0;
PR_CONSTANT uint32_t kPrDrawStreamCopiesReflectX = 1u << 1;  // every other copy along x is reflected
PR_CONSTANT uint32_t kPrDrawStreamCopiesRepeatY = 1u << 2;
PR_CONSTANT uint32_t kPrDrawStreamCopiesReflectY = 1u << 3;
PR_CONSTANT uint32_t kPrDrawStreamCopies = 0xfu;            // the bits of copies, of the four above
PR_CONSTANT uint32_t kPrDrawStreamSampleStraight = 1u << 4;

// A Ramp paint: the map from the segment's pixels to brush space; the gradient's parameters, by its form
// (PrDrawStreamGradient): Linear's start, then what its parameter changes by along each axis of brush space, then 1
// where it is of the distances from the start (a diamond's) and 0 otherwise; the others' as their brushes'
// (PrDrawBrush): Radial its start circle's center and radius, then its end circle's; Conic its center and its angle in
// radians; its ramp's place in the executor's buffer of ramps, its first piece in the segment's ramp pieces.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamRampRecord) {
    PR_DRAW_TYPE(PrMatrix3, PrDrawStreamMatrix3) toBrush;
    float gradient[6];
    uint32_t form;
    uint32_t ramp;
    uint32_t pieces;
    uint32_t _pad[2];
};
PR_NO_PADDING_END

// A View paint: the texel of the view of the segment's slot `slot` plus one at each pixel: the pixel, plus `shift`.
// With kPrDrawStreamViewBounded the view is of a surface alone, transparent outside its box.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamViewRecord) {
    PR_DRAW_TYPE(PrIVec2, int2) shift;
    uint32_t slot;
    uint32_t flags;
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamViewBounded = 1;

// A cell of a segment's coverage texture, which the Tiles program renders before any draw reads it: the cell's top left
// texel, the segment's pixel at its top left, its record in the segment's tiles, in floats, and its height, and from
// kPrDrawStreamTileKindShift its kind (PrDrawStreamCellFactor). A texture holds kPrDrawStreamCellsAcross cells along
// each side at most, each of kPrDrawStreamTileSide texels square.
PR_NO_PADDING_BEGIN
PR_DRAW_RECORD(PrDrawStreamTileCell) {
    PR_DRAW_TYPE(PrIVec2, int2) at;
    PR_DRAW_TYPE(PrIVec2, int2) origin;
    uint32_t first;                 // its record
    uint32_t shape;                 // its height and kind
    uint32_t _pad[2];
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamTileHeight = 0xffffu;
PR_CONSTANT uint32_t kPrDrawStreamTileKindShift = 16;

// What a cell's coverage is. NonZero and EvenOdd: a tile of a path's segments (PrPathSparseKind_Segments) under the
// rule. Dense: coverage that the encoder computed, kPrDrawStreamTileSide floats for each of the tile's rows: of a tile
// of more segments than the program integrates, or of a clip's wedge.
enum {
    PrDrawStreamCellFactor_NonZero,
    PrDrawStreamCellFactor_EvenOdd,
    PrDrawStreamCellFactor_Dense,
};
typedef uint32_t PrDrawStreamCellFactor;

// The most segments of a tile that the Tiles program integrates at each pixel, which bounds its work. The encoder
// computes the coverage of a denser tile and writes it into the tile's cell.
PR_CONSTANT uint32_t kPrDrawStreamTileMaxSegments = 32;
PR_CONSTANT uint32_t kPrDrawStreamCellsAcross = 128;
PR_CONSTANT uint32_t kPrDrawStreamTextureCells = kPrDrawStreamCellsAcross * kPrDrawStreamCellsAcross;

// The records of streams that the shaders load from buffers, which the build checks each shader library to lay out as
// C++ does and to size alike (pr/gpu.slang's PR_GPU_RECORD): `X(Record)` for each.
#define PR_DRAW_STREAM_RECORDS(X) \
    X(PrDrawStreamQuad) \
    X(PrDrawStreamCornerRect) \
    X(PrDrawStreamWedge) \
    X(PrDrawStreamShadow) \
    X(PrDrawStreamShapeFrame) \
    X(PrDrawStreamRounded) \
    X(PrDrawStreamBoxShadow) \
    X(PrDrawStreamRoundedShadow) \
    X(PrDrawStreamCoverRef) \
    X(PrDrawStreamInstanceQuad) \
    X(PrDrawStreamInstanceSolid) \
    X(PrDrawStreamInstanceGlyph) \
    X(PrDrawStreamInstanceImage) \
    X(PrDrawStreamSampleRecord) \
    X(PrDrawStreamViewRecord) \
    X(PrDrawStreamRampRecord) \
    X(PrDrawStreamTileCell)

#if !defined(__SLANG__)

// Each record is a multiple of 16 bytes, with its vectors at the shaders' alignments.
#define PR_DRAW_SIZE(Record) PR_STATIC_ASSERT(sizeof(Record) % 16 == 0)
#define PR_DRAW_AT(Record, field, alignment) PR_STATIC_ASSERT(offsetof(Record, field) % (alignment) == 0)
PR_DRAW_SIZE(PrDrawStreamQuad);
PR_DRAW_SIZE(PrDrawStreamCornerRect);
PR_DRAW_SIZE(PrDrawStreamWedge);
PR_DRAW_SIZE(PrDrawStreamShadow);
PR_DRAW_SIZE(PrDrawStreamShapeFrame);
PR_DRAW_SIZE(PrDrawStreamRounded);
PR_DRAW_SIZE(PrDrawStreamBoxShadow);
PR_DRAW_SIZE(PrDrawStreamRoundedShadow);
PR_DRAW_SIZE(PrDrawStreamCoverRef);
PR_DRAW_SIZE(PrDrawStreamSampleRecord);
PR_DRAW_SIZE(PrDrawStreamViewRecord);
PR_DRAW_SIZE(PrDrawStreamRampRecord);
PR_STATIC_ASSERT(sizeof(PrDrawStreamInstanceQuad) == 88);
PR_STATIC_ASSERT(sizeof(PrDrawStreamInstanceSolid) == 24);
PR_STATIC_ASSERT(sizeof(PrDrawStreamInstanceGlyph) == 40);
PR_STATIC_ASSERT(sizeof(PrDrawStreamInstanceImage) == 32);
PR_STATIC_ASSERT(offsetof(PrDrawStreamInstanceGlyph, cover) == kPrDrawStreamGlyphCover);
PR_DRAW_SIZE(PrDrawStreamTileCell);
PR_DRAW_AT(PrDrawStreamWedge, split, 8);
PR_STATIC_ASSERT(offsetof(PrDrawStreamInstanceQuad, covers) == kPrDrawStreamInstanceCovers);
PR_STATIC_ASSERT(offsetof(PrDrawStreamCoverRef, source) == kPrDrawStreamCoverSource);
PR_STATIC_ASSERT(offsetof(PrDrawStreamSampleRecord, texture) == kPrDrawStreamSampleTexture);
#undef PR_DRAW_SIZE
#undef PR_DRAW_AT

// The plan's records are the shaders' records.
PR_STATIC_ASSERT(sizeof(PrDrawPlanQuad) == sizeof(PrDrawStreamQuad));
PR_STATIC_ASSERT(sizeof(PrDrawPlanCornerRect) == sizeof(PrDrawStreamCornerRect));
PR_STATIC_ASSERT(sizeof(PrDrawPlanWedge) == offsetof(PrDrawStreamWedge, _pad));
PR_STATIC_ASSERT(sizeof(PrDrawPlanShadowRecord) == sizeof(PrDrawStreamQuad) + sizeof(PrDrawStreamShadow));

#endif

PR_ASSUME_NONNULL_END

// The shaders' enumerations after this file are their own.
#if defined(__SLANG__)
#undef enum
#endif

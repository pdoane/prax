// Plans: every decision about a frame that does not depend on how pixels are computed, as plain data that an executor
// turns into pixels.
//
// The planner (internal to lib/draw) walks a play (pr/draw_play.h) and makes the plan: which surfaces exist and how
// large, which passes draw into them in which order, and what each pass draws. An executor (the GPU executor on
// pr/gpu.h, or the CPU executor on a memory device) runs the passes and makes no planning decision: it never culls,
// snaps, splits a pass, sizes a surface, picks a texture's detail or decides how a layer composites. It decides only
// how pixels are computed: pipelines, instance records, rasterization, kernels, threads, and how it packs and pools the
// textures of surfaces.
//
// A plan is read-only, and is valid until its frame is planned again or destroyed. It holds no pointer to a picture:
// everything that it draws is resolved into the records below, in the pixels of the surface that a pass draws into.
//
// Units. A position is in the pixels of the surface that its pass draws into, with y down. A color is premultiplied
// extended sRGB, encoded, and unclamped: a solid color drawn into an 8-bit surface is rounded to what the surface
// holds, and the surface's format alone bounds what it keeps (PrDrawSurfaceFormat). Coverage is area, or the pixel's
// center for an aliased shape: snapping has been applied, so nothing in a plan snaps.
//
// Streams. What a draw pass draws lies in a pass of the frame's streams (draw_stream.h), which the planner writes in
// the form that executors draw: runs of instances by program, and the records that they read. A draw pass's id names
// what it draws, so an executor may key what it derives from it, such as instance records in device memory, on the id,
// and drop what no plan of its frame references any more.
//
// Order. The frames of a renderer share its atlas, and a plan holds the regions of its pages that changed while it was
// planned. A later plan of another frame may read what an earlier plan's changes wrote, so an executor applies the
// changes of every plan in the order in which the plans reach it (PrDrawExecutorFrame), as uploads that land ahead of
// any command buffer submitted later, such as prGpuTextureUpload's, and the frames' command buffers may then be
// submitted in any order.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/geom.h"
#include "pr/pixels.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/texture.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a plan's Draw passes draw, as executors read it (pr/draw_stream.h).
typedef struct PrDrawStream PrDrawStream;

// ---------------------------------------------------------------------------------------------------------------------
// What the planner knows of its executor

// What an executor can do, which decides some of the plan's structure.
enum {
    // A draw can read the pixels of the surface that it draws into as it blends, as framebuffer fetch and the CPU do.
    // Without it, a draw that reads the destination reads a snapshot that a copy pass takes (PrDrawPassKind_Copy), and
    // a play that reads the destination draws into a surface of its own, which the render composites.
    PrDrawExecutorFlag_ReadsDestination = 1 << 0,

    // The executor keeps surfaces of one half-float channel (PrDrawSurfaceFormat_AlphaF16). Without it, the planner
    // makes such surfaces ColorF16.
    PrDrawExecutorFlag_AlphaSurfaces = 1 << 1,

    // How the executor draws streams (PrDrawPlan::stream): it binds textures through slots, so that one run reads one
    // set of them; it draws a pass's runs in their order alone, so that an instance joins no run but its predecessor's;
    // it draws every shape over its whole box, with no slabs; and an instance that reads the destination sees what the
    // draws before its run's wrote but not what the instances before it in its run did, so that those of a run lie
    // apart.
    PrDrawExecutorFlag_StreamSlots = 1 << 2,
    PrDrawExecutorFlag_StreamUnordered = 1 << 3,
    PrDrawExecutorFlag_StreamWhole = 1 << 4,
    PrDrawExecutorFlag_StreamReadsApart = 1 << 5,
};
typedef uint32_t PrDrawExecutorFlags;

// What the planner plans for.
typedef struct PrDrawCapabilities {
    PrDrawExecutorFlags flags;
    uint32_t maxSurfaceSide;    // the largest side of a surface, in texels
} PrDrawCapabilities;

// The planner's optimizations, each of which a reference flag turns off (prDrawRendererSetReference). A plan made with
// a flag renders the same pixels, within the executors' tolerance, at a greater cost. A test compares the two, on
// either executor, and a benchmark measures what each saves. Executors have reference flags of their own for their own
// optimizations.
enum {
    PrDrawPlanReferenceFlag_Layers = 1u << 0,         // every layer draws into a surface: no Direct or Faded groups
    PrDrawPlanReferenceFlag_Paths = 1u << 1,          // every shape is a Path: no analytic coverage, no atlas
    PrDrawPlanReferenceFlag_Boxes = 1u << 2,          // each draw keeps its whole box: no occlusion
    PrDrawPlanReferenceFlag_Filters = 1u << 3,        // one step per filter node: no fusion, no fold, no reduction
    PrDrawPlanReferenceFlag_Replan = 1u << 4,         // every frame walks every picture anew: no fragment, no plan kept
    PrDrawPlanReferenceFlag_Redraw = 1u << 5,         // every frame draws its kept surfaces anew
};
typedef uint32_t PrDrawPlanReferenceFlags;

// ---------------------------------------------------------------------------------------------------------------------
// Surfaces

// What a surface's texels hold. Every color surface is premultiplied extended sRGB, encoded, except the steps of a
// filter that computes in linear light (PrDrawStepOp_Convert). A surface's format alone decides the range that it
// keeps: an 8-bit surface clips each channel that it stores to [0, 1], and that is the only clamp that it imposes; a
// half-float surface keeps colors and alpha outside [0, 1]. Nothing else clamps on a format's behalf.
//
// The planner gives each surface its format: the target's for the target and for what lies beneath it, the format of
// the surface that a layer, a picture source, a mask or a snapshot composites into or copies, and ColorF16 (or
// AlphaF16) for a filter's steps.
enum {
    PrDrawSurfaceFormat_Color8,        // 8 bits per channel
    PrDrawSurfaceFormat_ColorF16,      // half floats
    PrDrawSurfaceFormat_AlphaF16,      // one half-float channel of alpha, which only steps read
    PrDrawSurfaceFormat_Coverage8,     // one 8-bit channel of coverage: a clip's mask

    // The target's pixel format (PrDrawPlan::format), 8-bit or half floats, for a surface that the host's own texture
    // holds or that the host draws into: the target and what lies beneath it.
    PrDrawSurfaceFormat_Target,
};
typedef uint8_t PrDrawSurfaceFormat;

// Where a surface's texels come from and how long they live.
enum {
    PrDrawSurfaceKind_Target,      // the render's target: surface 0, which the render's passes draw into
    PrDrawSurfaceKind_Transient,   // drawn by this plan, and free after its last reader (`lastPass`)

    // Kept under `key` from the plan that draws it to the plan that releases the key. A plan that only reads it may
    // place its box elsewhere, at the same extent: its texels move with it. A plan that draws it again at the same box
    // and format keeps its texels where its passes do not draw, and several surfaces of a plan may be the same key's,
    // each drawing or reading it in plan order.
    PrDrawSurfaceKind_Kept,
    PrDrawSurfaceKind_Beneath,     // what lies beneath the target: the target's beneath texture (PrDrawBeneath)
};
typedef uint8_t PrDrawSurfaceKind;

// What else is true of a surface.
enum {
    PrDrawSurfaceFlag_Drawn = 1 << 0,      // a pass of this plan draws into it; a Kept surface without it is read only
    PrDrawSurfaceFlag_Mipmapped = 1 << 1,  // has every mip level, which the executor fills after its last drawing pass

    // A draw samples it through address modes that wrap or mirror at its edges, so its texture is exactly its box.
    PrDrawSurfaceFlag_Exact = 1 << 2,
};
typedef uint8_t PrDrawSurfaceFlags;

// What made a surface, for statistics (PrDrawStats::surfaceCauses). A surface made for another's sake, such as a step
// of a filter, names the cause of the surface that needs it.
enum {
    PrDrawSurfaceCause_Projection,
    PrDrawSurfaceCause_Filter,
    PrDrawSurfaceCause_Backdrop,
    PrDrawSurfaceCause_Mask,
    PrDrawSurfaceCause_Blending,       // a layer's operator, blend mode or color space
    PrDrawSurfaceCause_Isolation,
    PrDrawSurfaceCause_Opacity,
    PrDrawSurfaceCause_ClipMask,
    PrDrawSurfaceCause_Source,         // a picture that a paint, a mask or a filter samples as an image
    PrDrawSurfaceCause_Snapshot,       // a copy for draws that read the destination
    PrDrawSurfaceCause_Root,           // the play's own surface, when the target cannot hold it
    PrDrawSurfaceCause_Glyphs,         // a page of glyphs that paint themselves, which a frame keeps
    PrDrawSurfaceCause_Count,
};
typedef uint8_t PrDrawSurfaceCause;

// Returns a cause's name in lowercase words, such as "clip mask", or an empty string for no cause.
PrStringView prDrawSurfaceCauseName(PrDrawSurfaceCause cause);

// A surface: texels over `box`, a rectangle of its own pixel space. A surface that lies over its parent's pixels, as a
// layer of an axis-aligned group does, shares its parent's space, so its box is where it lies. A surface in a space of
// its own, as a projected or rotated layer's is, starts at its own origin. Outside its box a surface reads as
// transparent, whatever its texture holds there.
typedef struct PrDrawPlanSurface {
    PrIRect box;
    uint64_t key;                   // Kept: the key that the executor keeps its texture under; zero otherwise
    PrDrawSurfaceKind kind;
    PrDrawSurfaceFormat format;
    PrDrawSurfaceFlags flags;
    PrDrawSurfaceCause cause;

    // The passes that use it, as indices into the plan's passes: from the first that draws into it to the last that
    // reads it. Outside them, an executor may give its texture to another surface of the plan.
    uint32_t firstPass;
    uint32_t lastPass;
} PrDrawPlanSurface;

// What a draw or a step reads: a surface read over another view, or over a color, so that a layer reads over what lies
// beneath it without a pass that stacks them. A view of no surface is its color alone. A view's `under` is a view of a
// surface over its color, never over another view, so a view stacks at most two surfaces. An Image or Layer paint reads
// a view of a surface alone, which has no `under` and a transparent color: a step reads a stack.
typedef struct PrDrawPlanView {
    uint32_t surface;               // the surface's index plus one, or zero for none
    uint32_t under;                 // the view that it reads over, as its index plus one, or zero to read over `color`
    PrColor16 color;                // premultiplied half floats
} PrDrawPlanView;

// ---------------------------------------------------------------------------------------------------------------------
// Coverage

// How a shape covers a pixel. Each kind but Solid reads a record, which starts with a PrDrawPlanQuad and is evaluated
// in the quad's local space at the pixel's center, or over its area. The quad's rectangle holds the center of every
// pixel that the coverage reaches, so an executor may draw the pixels of the box whose centers the quad holds.
enum {
    PrDrawCoverage_Solid,          // every pixel of the draw's box, whole; no record
    PrDrawCoverage_Rect,           // PrDrawPlanQuad: the area of its rectangle
    PrDrawCoverage_CornerRect,     // PrDrawPlanShapeRecord
    PrDrawCoverage_Ring,           // PrDrawPlanRingRecord: inside `outer`, outside `inner`
    PrDrawCoverage_Shadow,         // PrDrawPlanShadowRecord
    PrDrawCoverage_Count,
};
typedef uint8_t PrDrawCoverage;

// The coverage records. Each is a multiple of sixteen bytes, with every field at a multiple of its size, so that an
// executor that keeps records of the same layout may copy them as they are.

// A rectangle of a local space, and the map from that space to the surface's pixels.
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanQuad {
    PrRect rect;
    PrAffine2 toSurface;
    uint32_t _pad[2];
} PrDrawPlanQuad;
PR_NO_PADDING_END

// A rectangle whose corners are superellipses (PrCorner): a corner is square unless both its radii are positive, and
// otherwise has the exponent 2^|K| of its shape K, concave for a negative K. Indexed by PrRectCorner.
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanCornerRect {
    PrRect rect;
    PrVec2 radii[4];
    float shapes[4];
} PrDrawPlanCornerRect;
PR_NO_PADDING_END

// The coverage of a rectangle with shaped corners, which an ellipse and a capsule are too.
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanShapeRecord {
    PrDrawPlanQuad quad;
    PrDrawPlanCornerRect shape;
} PrDrawPlanShapeRecord;
PR_NO_PADDING_END

// The coverage of the area inside one rectangle with shaped corners and outside another: a stroke of a box, or a
// border's band that one color paints.
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanRingRecord {
    PrDrawPlanQuad quad;
    PrDrawPlanCornerRect outer;
    PrDrawPlanCornerRect inner;
} PrDrawPlanRingRecord;
PR_NO_PADDING_END

// A blurred box: an outer shadow is `shape` blurred by a Gaussian of `sigma`, less what `caster` covers; an inner
// shadow is the outside of the blurred shape, within `caster`. The shapes and `sigma` are in the quad's local space,
// whose units the quad's `toSurface` scales into pixels by its largest scale.
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanShadowRecord {
    PrDrawPlanQuad quad;
    PrDrawPlanCornerRect shape;
    PrDrawPlanCornerRect caster;
    float sigma;
    uint32_t inner;
    uint32_t _pad[2];
} PrDrawPlanShadowRecord;
PR_NO_PADDING_END

// An entry of an atlas page: its texels' coverage, or a color atlas's colors, placed with their top left at `origin` in
// the surface's pixels.
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanAtlasEntry {
    PrUVec2 texel;                  // the top left of the entry's texels in its page
    PrUVec2 extent;
    PrIVec2 origin;
    uint32_t page;                  // an index into the plan's pages, the atlas's index of the page
    uint32_t _pad;
} PrDrawPlanAtlasEntry;
PR_NO_PADDING_END

// An image's texture: what a texture (PrTexture) held when the plan was made (PrTextureView). A texture of a planar
// format holds a picture of Y'CbCr, which `ycbcr` describes: an executor samples its planes (prGpuTexturePlane) and
// converts them to R'G'B', read as sRGB encoded, and the picture is opaque.
typedef struct PrDrawPlanImage {
    PrGpuTexture texture;
    PrGpuFormat format;
    PrTextureAlpha alpha;           // how its texels hold alpha
    PrUVec2 extent;                 // of the first level
    uint32_t levelCount;
    uint32_t layer;                 // the texture's array layer that holds the image
    PrColorYcbcr ycbcr;             // of a planar format; zero for any other
    uint64_t changes;               // the texture's count of changes (PrTextureView::changes), which names its texels
} PrDrawPlanImage;

// The steps of a ramp's table over [0, 1] of the gradient's parameter.
enum { kPrDrawPlanRampSteps = 256 };

// A gradient ramp's table, which every executor samples alike: for each step of the parameter from 0 to 1, then for the
// parameters below 0, and for those past 1, the first and the last of the ramp's pieces that hold a parameter of the
// step, counted from the ramp's first piece. A parameter's color is that of the piece that holds it, which lies between
// them, interpolated within the piece. `key` names the ramp's colors, so an executor that derives anything from a ramp
// does so once for every ramp of the key. The planner keeps a table, at one address, for as long as a stream that it
// keeps paints it.
typedef struct PrDrawRampTable {
    uint64_t key;
    uint32_t cells[kPrDrawPlanRampSteps + 2][2];
} PrDrawRampTable;

// A wedge of a border: the part of the plane that one side, or a run of adjoining sides that paint alike, paints (CSS
// Backgrounds 3: the transition between adjoining sides lies on the line from the outer corner to the inner one). The
// lines through `split` divide the plane into its corners' quarters, by PrRectCorner, at the pixels' centers. Each
// quarter covers the part of the pixel on the positive side of its line (a, b, c), where a x + b y + c is positive, as
// prDrawHalfPlaneArea measures it: (0, 0, 1) covers the quarter whole and (0, 0, -1) none of it. A quarter in
// `reaching` covers all of each pixel that its positive side covers any of instead. Where two wedges' lines divide a
// corner, the one drawn first reaches, and the one drawn over it antialiases the line, so that no pixel of the line
// shows what lies under both (an opaque side over the other covers each pixel as one draw of both would).
PR_NO_PADDING_BEGIN
typedef struct PrDrawPlanWedge {
    float lines[4][3];
    PrVec2 split;
    uint32_t reaching;              // a bit for each quarter, 1 << PrRectCorner
} PrDrawPlanWedge;
PR_NO_PADDING_END

// Writes the cells of the table of a ramp of `pieceCount` pieces, as PrDrawRampTable holds them, and leaves its key.
void prDrawPlanRampTable(const PrDrawRampPiece* pieces, uint32_t pieceCount, PrDrawRampTable* table);

// Returns a shadow's coverage (PrDrawPlanShadowRecord) at `point` of its quad's local space, the center of a pixel
// whose neighbors to the right and below lie `dx` and `dy` away there. The blurred shape is the Gaussian's integral
// over it: along x in closed form between the shape's sides at each height, and along y in eight parts through each
// band of its corners, each part weighed by the Gaussian's mass over it, with its corners' superellipses; or the
// shape's own coverage without blur. A drop shadow is that less the caster's coverage, and an inner shadow its outside
// within the caster's coverage, each the area of the pixel inside the caster's edge's tangent at the nearest point (as
// prDrawHalfPlaneArea measures it). Executors draw a shadow as the generic program computes it, which approximates this
// definition, the more closely the wider its blur.
float prDrawPlanShadowCoverage(const PrDrawPlanShadowRecord* record, PrVec2 point, PrVec2 dx, PrVec2 dy);

// ---------------------------------------------------------------------------------------------------------------------
// Filter steps

// The operation of a step. Each reads up to three input views at its output's pixels; a view is transparent outside its
// surface's box, and an input of zero is transparent. Positions and lengths are in the pixels of the step's surface, a
// rectangle is left, top, right, bottom, and a color is straight unless it says premultiplied. Colors that a step adds
// are in the space that the step computes in, already decoded into linear light for a step in linear light. What each
// reads from its `values` and from the plan's `stepData` at `data`:
//
//   Offset         values[0..1] how far input 0 moves along x and y; read bilinearly between pixel centers
//   Flood          values[0..3] a premultiplied color
//   ColorMatrix    data: 20 floats, a row for each of R, G, B and A, each the weights of straight R, G, B, A and 1
//   Transfer       data: for R, G, B and A in turn, the PrDrawTransferKind, slope, intercept, amplitude, exponent,
//                  offset, a count, then `count` values
//   Composite      values[0] the PrDrawComposite; input 0 composites onto input 1
//   Arithmetic     values[0..3] k1 to k4 of k1 i0 i1 + k2 i0 + k3 i1 + k4, premultiplied, clamped
//   Blend          values[0] the PrDrawBlendMode; input 0 blends onto input 1 source-over
//   BlurX, BlurY   values[0..3] the rectangle of input 0 beyond which it is transparent; data: the radius r, then the
//                  r + 1 weights of the taps 0 to r pixels from the center, which sum to one over the 2r + 1 taps. An
//                  executor may read the taps in pairs between pixel centers, as long as it weighs each as given
//   Reduce         values[0..1] whether x and y halve; values[2..5] a rectangle of the input's pixels, values[6] the
//                  PrImageEdgeMode by which the input extends beyond it, as a Pad step extends it. A pixel p of the
//                  result weighs the input's 2p - 1 to 2p + 2 by 1, 3, 3, 1, over 8, along each axis that halves
//   Expand         values[0..1] the input's pixels per result pixel along x and y, 1 or 2; read bilinearly between
//                  the input's pixel centers
//   MorphologyX/Y  values[0] the radius in whole pixels, values[1] the PrDrawMorphologyOp
//   Convolution    values[0..6] columns, rows, divisor, bias, target x, target y, whether alpha is kept;
//                  values[7..10] the rectangle of input 0 beyond which it is transparent; data: the kernel by rows,
//                  applied turned by a half turn. A divisor of zero is the kernel's sum, or one if that is zero
//   Turbulence     data: 16 floats: the transform from the surface's pixels to the filter's space (a, b, c, d, e, f),
//                  the base frequency x and y, the octaves, the PrDrawTurbulenceKind, whether stitched, the stitch
//                  tile in the filter's space (4), and the seed, from which prImageNoise makes the noise
//   Pad            values[0..3] a rectangle of input 0, values[4] the PrImageEdgeMode by which it extends beyond it:
//                  each pixel outside reads the rectangle's pixel that the mode maps it to, or is transparent for
//                  None. A filter's edge modes and its tiles are pads, but for a reduced blur's, which its first
//                  Reduce reads
//   Shadow         values[0..1] how far the shadow moves, values[2..5] its color, values[6] whether it lies inside,
//                  values[7..8] the step's pixels per pixel of input 1 along x and y, 1 or 2, values[9] whether it
//                  leaves input 0 out; input 1's alpha read bilinearly between its pixel centers at the pixel moved
//                  back, times the color: with input 0 over it; or inside, over input 0 within input 0's alpha
//                  (source-atop); or alone, the shadow, or inside, the shadow within input 0's alpha (source-in)
//   Displacement   values[0..1] the scales along x and y, values[2..3] the PrDrawChannel of input 1 that moves along
//                  each; input 0 read at the pixel moved by scale times (channel - 1/2)
//   Lighting       data: 20 floats: the PrDrawLightingKind, the surface scale, the constant, the exponent, the
//                  color (3), the PrDrawLightKind, the azimuth, the elevation, the position (3) and the point that it
//                  aims at (3), each x and y in the surface's pixels and z in the filter's units, the spot exponent,
//                  the cosine of the cone's angle (-1 for no cone), and the pixels per unit of the filter's space
//                  along x and y
//   Mix            values[0..1] the alphas of input 2 at which the result is input 0 and input 1, mixed linearly
//   Convert        input 0, decoded from sRGB's encoding into linear light if values[0] is nonzero, and encoded from
//                  linear light otherwise, without clamping
//   Limit          input 0, each pixel whose brightest channel in linear light passes values[0] scaled down to it
//                  (prColorLimit)
enum {
    PrDrawStepOp_Offset,
    PrDrawStepOp_Flood,
    PrDrawStepOp_ColorMatrix,
    PrDrawStepOp_Transfer,
    PrDrawStepOp_Composite,
    PrDrawStepOp_Arithmetic,
    PrDrawStepOp_Blend,
    PrDrawStepOp_BlurX,
    PrDrawStepOp_BlurY,
    PrDrawStepOp_Reduce,
    PrDrawStepOp_Expand,
    PrDrawStepOp_MorphologyX,
    PrDrawStepOp_MorphologyY,
    PrDrawStepOp_Convolution,
    PrDrawStepOp_Turbulence,
    PrDrawStepOp_Pad,
    PrDrawStepOp_Shadow,
    PrDrawStepOp_Displacement,
    PrDrawStepOp_Lighting,
    PrDrawStepOp_Mix,
    PrDrawStepOp_Convert,
    PrDrawStepOp_Limit,
    PrDrawStepOp_Count,
};
typedef uint8_t PrDrawStepOp;

// How a step reads. Within a graph that computes in linear light, surfaces hold premultiplied linear light, which
// Convert steps convert to and from.
enum {
    PrDrawStepFlag_Alpha = 1 << 0,           // reads input 0's alpha alone, and writes black with alpha
};
typedef uint8_t PrDrawStepFlags;

// An input of a step that reads the result of an earlier step of its pass: this plus the earlier step's index in the
// pass.
enum { kPrDrawStepInputEarlier = 1 << 30 };

// The most steps of a pass, and the most views that its steps read, each counted once.
enum { kPrDrawPassMaxSteps = 8 };
enum { kPrDrawPassMaxViews = 3 };

// Returns true if a step of the operation reads its input `input` (0 to 2) at the step's own pixel alone, so that the
// input may be an earlier result of its pass.
bool prDrawStepReadsAtPixel(PrDrawStepOp op, uint32_t input);

// A step: computes `box` of its pass's surface from its inputs, and leaves the rest of the surface transparent. A pass
// may compute several steps in order (PrDrawPlanPass), of which only the last writes the surface: a chain, in which an
// input of the result of the step just before, as kPrDrawStepInputEarlier plus its index in the pass, reads that
// result, transparent outside that step's box, without a surface between them. No step reads a result older than that.
// Only an input that its step reads at the step's own pixel alone takes an earlier result (prDrawStepReadsAtPixel). A
// pass's first step may read its inputs anywhere; a step that reads other pixels than its own (all but Flood,
// ColorMatrix, Transfer, Composite, Arithmetic, Blend, Mix, Convert and Limit) is only ever a pass's first, so that a
// pass is one step that resamples and then steps at each pixel.
typedef struct PrDrawPlanStep {
    PrIRect box;
    float values[16];
    uint32_t inputs[3];             // the plan's views, each as its index plus one, or zero, or an earlier result
    uint32_t data;                  // in the plan's `stepData`, in floats
    uint32_t dataCount;
    PrDrawStepOp op;
    PrDrawStepFlags flags;
} PrDrawPlanStep;

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// What a pass does.
enum {
    PrDrawPassKind_Draw,           // draws its pass of the plan's streams into the surface
    PrDrawPassKind_Step,           // computes a filter step into the surface
    PrDrawPassKind_Copy,           // copies `box` of the surface `from` into the surface: a snapshot
};
typedef uint8_t PrDrawPassKind;

// How a pass begins, and when it runs.
enum {
    PrDrawPassFlag_Clear = 1 << 0,         // clears the surface to transparent first
    PrDrawPassFlag_Beneath = 1 << 1,       // the host first draws what lies beneath into it (PrDrawBeneathFn)

    // Draws into the target while the frame renders, in the caller's pass. Every other pass runs while the frame is
    // prepared. The Render passes are the plan's last.
    PrDrawPassFlag_Render = 1 << 2,
};
typedef uint8_t PrDrawPassFlags;

// A pass into one surface. The plan's passes are in an order that runs: each follows every pass that draws what it
// reads. A pass lists every surface that it reads, through its slots' views, its snapshot and its step's inputs, the
// surfaces under them included, so an executor that reorders passes, merges them into one render pass or runs them on
// several threads keeps each after what it reads and every pass into one surface in plan order.
//
// Only a read of a surface's partial contents, by a backdrop or a snapshot, ends a pass into a surface before the
// surface is complete; a later pass continues it without Clear.
typedef struct PrDrawPlanPass {
    // Draw: names what it draws, its pass `stream` of the plan's streams, so that passes of equal ids draw alike. Its
    // instances read views by slot: slot k reads the plan's view slots[firstSlot + k].
    uint64_t id;
    uint32_t stream;
    uint32_t firstSlot;
    uint32_t slotCount;

    uint32_t surface;
    uint32_t step;                  // Step: the first of the plan's steps that it computes
    uint32_t stepCount;
    uint32_t from;                  // Copy: the surface copied
    PrIRect box;                    // Draw: the union of its instances' boxes; Copy: the pixels copied

    // Draw: the view that its ReadsDestination draws read, plus one, or zero for the surface itself.
    uint32_t snapshot;

    uint32_t firstRead;             // the surfaces that it reads, in the plan's `reads`
    uint32_t readCount;
    PrDrawPassKind kind;
    PrDrawPassFlags flags;
} PrDrawPlanPass;

// ---------------------------------------------------------------------------------------------------------------------
// Plans

// A page of the renderer's atlas: coverage in R8, which an executor reads in place or uploads. A plan holds every page
// of the atlas, in the order of their indices, and a page once made is never removed. `changed` is the region that
// changed while this plan was planned, empty if none: an executor that keeps a copy of a page, having run the plans
// before this one in order, brings it up to date by that region. A page's texels stay unchanged until the renderer
// plans again.
typedef struct PrDrawPlanPage {
    PrPixelView texels;
    PrIRect changed;
    uint32_t id;                    // names the page for the life of the renderer, across its clears
} PrDrawPlanPage;

// The surfaces of a plan that one cause made.
typedef struct PrDrawSurfaceStats {
    uint32_t count;
    uint32_t _pad;
    uint64_t pixels;
} PrDrawSurfaceStats;

// What a plan holds, counted.
typedef struct PrDrawPlanCounts {
    uint32_t passes;                // the plan's passes
    uint32_t splits;                // passes that a read of a surface's partial contents ended
    uint32_t surfaces;              // surfaces that the plan draws into, and their pixels
    uint32_t keptSurfaces;          // Kept surfaces that the plan reads without drawing them
    uint64_t surfacePixels;
    PrDrawSurfaceStats surfaceCauses[PrDrawSurfaceCause_Count];
    uint32_t keptSurfacesDrawn;     // Kept surfaces that the plan draws to keep
    uint32_t draws;
    uint32_t culled;                // draws left out because no pixel of theirs shows
    uint32_t occluded;              // draws and runs left out or cut because later opaque ones hide their pixels
    uint32_t _pad;
} PrDrawPlanCounts;

// A frame's plan.
typedef struct PrDrawPlan {
    uint64_t id;                    // a plan of the same id as the frame's last is the same plan
    PrUVec2 extent;                 // the target's extent in pixels
    PrPixelFormat format;           // the target's format

    const PrDrawPlanSurface* surfaces;     // surface 0 is the target
    uint32_t surfaceCount;
    uint32_t viewCount;
    const PrDrawPlanView* PR_NULLABLE views;
    const PrDrawPlanPass* PR_NULLABLE passes;
    uint32_t passCount;
    uint32_t readCount;
    const uint32_t* PR_NULLABLE reads;      // surfaces read by passes
    const PrDrawStream* PR_NULLABLE stream; // what the Draw passes draw
    uint32_t slotCount;
    const uint32_t* PR_NULLABLE slots;      // Draw passes' slots: view indices
    const PrDrawPlanStep* PR_NULLABLE steps;
    uint32_t stepCount;
    uint32_t stepDataCount;
    const float* PR_NULLABLE stepData;
    const PrDrawPlanPage* PR_NULLABLE pages;
    uint32_t pageCount;

    // The table of each ramp that the plan's streams paint, once each.
    uint32_t rampCount;
    const PrDrawRampTable* PR_NONNULL const* PR_NULLABLE ramps;

    // The keys of Kept surfaces that the frame no longer keeps, whose textures the executor frees. No surface of this
    // plan has one of them.
    uint32_t releaseCount;
    const uint64_t* PR_NULLABLE releases;

    PrDrawPlanCounts counts;
} PrDrawPlan;

// Returns the plan as text, one surface, view, pass, run and instance per line, for tests and diagnostics.
PrRawString prDrawPlanDump(const PrDrawPlan* plan);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// The records and constants of the GPU executor alone, which its shaders read (draw_gpu_programs.slang) and its C++
// writes, beside those of streams (draw_records.h), under the same rules of layout. Both compile this file.

#pragma once

#include "pr/draw_records.h"

#if !defined(__SLANG__)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// The sampler that steps read with (kPrDrawStreamAnisotropicSamplers), which clamps along both axes: the texels that
// they read past a view's box are its gutter's.
PR_CONSTANT uint32_t kDrawGpuStepSampler =
    PrDrawStreamAddress_Clamp * PrDrawStreamAddress_Count + PrDrawStreamAddress_Clamp;

// The steps of a ramp's table from 0 to 1, as the plan holds it (kPrDrawPlanRampSteps).
PR_CONSTANT uint32_t kDrawGpuRampResolution = 256;

// A ramp in the executor's buffer of ramps, which every segment that paints it shares: its cells,
// kDrawGpuRampResolution + 2 pairs of uints (PrDrawRampTable), whose pieces count from the ramp's first piece in the
// segment's ramp pieces (PrDrawStreamRampRecord::pieces).
PR_CONSTANT uint32_t kDrawGpuRampBytes = (kDrawGpuRampResolution + 2) * 8;

// The texture slots of a draw on a device without bindless. A view reads its surface's texture through a slot and the
// texture of the view under it through the slot after it.
enum : uint32_t {
    DrawGpuSlot_Snapshot,              // the snapshot that the pass's destination reads read
    DrawGpuSlot_Coverage,              // the texture of an instance's first cover
    DrawGpuSlot_Paint,                 // an Image paint's image or view, a View paint's view, or a step's first input
    DrawGpuSlot_PaintUnder,            // the view under the paint's
    DrawGpuSlot_Clip,                  // the texture of an instance's second cover, or a step's second input
    DrawGpuSlot_ClipUnder,
    DrawGpuSlot_Mask,                  // the texture of an instance's third cover, or a step's third input
    DrawGpuSlot_MaskUnder,
    DrawGpuSlot_Count,
};
typedef uint32_t DrawGpuSlot;

// How a step reads (PrDrawStepFlags).
enum : uint32_t {
    DrawGpuStepFlag_Alpha = 1 << 0,
};
typedef uint32_t DrawGpuStepFlags;

// The kinds of head of a pass of steps, the step that reads its inputs at other pixels than its own, by which the step
// program is specialized; None for a pass whose steps all read at the pixel.
enum : uint32_t {
    DrawGpuStepHead_None,
    DrawGpuStepHead_Blur,
    DrawGpuStepHead_Reduce,
    DrawGpuStepHead_Expand,
    DrawGpuStepHead_Offset,              // an offset and a shadow: a bilinear read at a point moved
    DrawGpuStepHead_Morphology,
    DrawGpuStepHead_Convolution,
    DrawGpuStepHead_Turbulence,
    DrawGpuStepHead_Pad,
    DrawGpuStepHead_Displacement,
    DrawGpuStepHead_Lighting,
    DrawGpuStepHead_Count,
};
typedef uint32_t DrawGpuStepHead;

// How a pass's draws write: as color, or with alpha alone in the red channel of a surface of one channel.
enum : uint32_t {
    DrawGpuPassFlag_Single = 1 << 0,
};
typedef uint32_t DrawGpuPassFlags;

// The weights of red, green and blue in a color's luminance (kPrColorLuminanceRed and the others).
PR_CONSTANT float kDrawGpuLuminanceRed = 0.2125f;
PR_CONSTANT float kDrawGpuLuminanceGreen = 0.7154f;
PR_CONSTANT float kDrawGpuLuminanceBlue = 0.0721f;

// The values of the public enumerations that steps carry.
PR_DRAW_PUBLIC(PrImageEdgeMode_None, 0)
PR_DRAW_PUBLIC(PrImageEdgeMode_Duplicate, 1)
PR_DRAW_PUBLIC(PrImageEdgeMode_Wrap, 2)
PR_DRAW_PUBLIC(PrImageEdgeMode_Mirror, 3)
PR_DRAW_PUBLIC(PrDrawStepOp_Offset, 0)
PR_DRAW_PUBLIC(PrDrawStepOp_Flood, 1)
PR_DRAW_PUBLIC(PrDrawStepOp_ColorMatrix, 2)
PR_DRAW_PUBLIC(PrDrawStepOp_Transfer, 3)
PR_DRAW_PUBLIC(PrDrawStepOp_Composite, 4)
PR_DRAW_PUBLIC(PrDrawStepOp_Arithmetic, 5)
PR_DRAW_PUBLIC(PrDrawStepOp_Blend, 6)
PR_DRAW_PUBLIC(PrDrawStepOp_BlurX, 7)
PR_DRAW_PUBLIC(PrDrawStepOp_BlurY, 8)
PR_DRAW_PUBLIC(PrDrawStepOp_Reduce, 9)
PR_DRAW_PUBLIC(PrDrawStepOp_Expand, 10)
PR_DRAW_PUBLIC(PrDrawStepOp_MorphologyX, 11)
PR_DRAW_PUBLIC(PrDrawStepOp_MorphologyY, 12)
PR_DRAW_PUBLIC(PrDrawStepOp_Convolution, 13)
PR_DRAW_PUBLIC(PrDrawStepOp_Turbulence, 14)
PR_DRAW_PUBLIC(PrDrawStepOp_Pad, 15)
PR_DRAW_PUBLIC(PrDrawStepOp_Shadow, 16)
PR_DRAW_PUBLIC(PrDrawStepOp_Displacement, 17)
PR_DRAW_PUBLIC(PrDrawStepOp_Lighting, 18)
PR_DRAW_PUBLIC(PrDrawStepOp_Mix, 19)
PR_DRAW_PUBLIC(PrDrawStepOp_Convert, 20)
PR_DRAW_PUBLIC(PrDrawStepOp_Limit, 21)
PR_DRAW_PUBLIC(kPrDrawStepInputEarlier, 1073741824)
PR_DRAW_PUBLIC(kPrDrawPassMaxSteps, 8)
PR_DRAW_PUBLIC(PrDrawStepFlag_Alpha, 1)
PR_DRAW_PUBLIC(PrDrawTransferKind_Table, 1)
PR_DRAW_PUBLIC(PrDrawTransferKind_Discrete, 2)
PR_DRAW_PUBLIC(PrDrawTransferKind_Linear, 3)
PR_DRAW_PUBLIC(PrDrawTransferKind_Gamma, 4)
PR_DRAW_PUBLIC(PrDrawLightKind_Distant, 0)
PR_DRAW_PUBLIC(PrDrawLightKind_Spot, 2)

// A piece of a gradient's ramp (PrDrawRampPiece), its first color in the segment's ramp colors.
PR_NO_PADDING_BEGIN
struct DrawGpuRampPiece {
    float start;
    float end;
    uint32_t first;
    uint32_t count;
};
PR_NO_PADDING_END

// The parts of a segment's buffer, in order. A placement of the segment holds their byte offsets (DrawGpuPlacement).
enum : uint32_t {
    DrawGpuSegmentPart_Instances,
    DrawGpuSegmentPart_RampPieces,     // DrawGpuRampPiece
    DrawGpuSegmentPart_RampColors,     // half4
    DrawGpuSegmentPart_Tiles,          // floats
    DrawGpuSegmentPart_Cells,          // PrDrawStreamTileCell: each coverage texture's, kPrDrawStreamTextureCells apart
    DrawGpuSegmentPart_Shapes,         // the shapes' records (PrDrawStreamShapeFrame)
    DrawGpuSegmentPart_Count,
};
typedef uint32_t DrawGpuSegmentPart;

// A frame's records, which the executor writes into the command buffer's stream for each prepare

// A view of the plan (PrDrawPlanView), as the shaders read it: the texels of its surface over `box`, read over the view
// `under` or over `color`. A pixel p of the surface's space is the texel p - origin + at. A view of one channel holds
// alpha in red. A view that a step reads at other pixels than its own is of one surface over transparency, and its
// texture holds a transparent texel around its box: the executor's gutter.
PR_NO_PADDING_BEGIN
struct DrawGpuView {
    PR_DRAW_TYPE(PrIVec2, int2) origin;
    PR_DRAW_TYPE(PrUVec2, uint2) extent;
    PR_DRAW_TYPE(PrIVec2, int2) at;
    PR_DRAW_TYPE(PrColor16, uint2) color;
    PR_DRAW_TYPE(PrUVec2, uint2) size;      // the texture's extent
    uint32_t texture;                       // the texture's handle, or zero for none
    uint32_t under;                         // the view that it reads over, plus one, or zero
    uint32_t single;                        // whether its texture is of one channel
    uint32_t _pad[3];
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kDrawGpuViewTexture = 40;        // the byte offset of `texture`

// A step (PrDrawPlanStep), as the shaders read it.
PR_NO_PADDING_BEGIN
struct DrawGpuStep {
    PR_DRAW_TYPE(PrIRect, int4) box;          // the pixels that it computes
    float values[16];
    uint32_t inputs[3];             // views plus one, zero, or an earlier result of the pass (kPrDrawStepInputEarlier)
    uint32_t data;                  // in the frame's step data
    uint32_t dataCount;
    uint32_t op;                    // PrDrawStepOp
    uint32_t flags;                 // DrawGpuStepFlag
    uint32_t slots;                 // for each input, two bits: the pair of texture slots that holds its view
};
PR_NO_PADDING_END

// A draw pass's segment as the instances of its draws read it: the pixels that they change, in the surface's pixels, to
// which each instance's quad is cut; the byte offsets of the segment's parts in its buffer (DrawGpuSegmentPart); the
// segment's buffer; and the pass's first slot.
PR_NO_PADDING_BEGIN
struct DrawGpuPlacement {
    PR_DRAW_TYPE(PrIRect, int4) box;
    PR_DRAW_TYPE(PrDrawStreamUint4, uint4) parts[2];
    uint32_t segment;
    uint32_t slots;
    uint32_t _pad[2];
};
PR_NO_PADDING_END

// An atlas page of the frame (DrawGpuFramePart_Pages): its texture and its extent.
PR_NO_PADDING_BEGIN
struct DrawGpuPageView {
    uint32_t texture;
    uint32_t _pad;
    PR_DRAW_TYPE(PrUVec2, uint2) extent;
};
PR_NO_PADDING_END
PR_CONSTANT uint32_t kDrawGpuPageTexture = 0;         // the byte offset of `texture`

// The parts of a frame's data, whose byte offsets the uniforms hold.
enum : uint32_t {
    DrawGpuFramePart_Views,
    DrawGpuFramePart_SlotViews,        // DrawGpuView: the view that each of the plan's slots names, for the runs' slots
    DrawGpuFramePart_Steps,
    DrawGpuFramePart_StepData,         // floats
    DrawGpuFramePart_Pages,            // DrawGpuPageView: the blank texture, then each atlas page
    DrawGpuFramePart_Placements,       // DrawGpuPlacement: the segment of each pass that draws
    DrawGpuFramePart_Count,
};
typedef uint32_t DrawGpuFramePart;

// The uniforms of a frame's draws: each frame part's byte offset (DrawGpuFramePart), the samplers' handles, the frame's
// buffer, and the executor's buffer of ramps. Root data takes no array of scalars (pr/gpu.slang), so the shaders read
// the offsets and the handles as 4-vectors, and its padding is scalars.
PR_NO_PADDING_BEGIN
struct DrawGpuUniforms {
    PR_DRAW_TYPE(PrDrawStreamUint4, uint4) parts[2];
    PR_DRAW_TYPE(PrDrawStreamUint4, uint4) samplers[(kPrDrawStreamSamplers + 3) / 4];
    uint32_t data;
    uint32_t ramps;
    uint32_t _pad0;
    uint32_t _pad1;
};
#if !defined(__SLANG__)
static_assert(DrawGpuFramePart_Count <= 8 && kDrawGpuStepSampler < kPrDrawStreamSamplers);
#endif
PR_NO_PADDING_END

// The push data of a draw: the pass's surface, its pixels' left, top, width and height; what a pixel of the attachment
// adds to be a pixel of the surface; the byte offset of its first instance in its segment's instances as `first`, or
// for the Tiles program, of its first cell in the segment's cells, with the segment's buffer and the byte offsets of
// its parts (DrawGpuSegmentPart); the pass's first step; the view that destination reads read; the pass's
// DrawGpuPassFlag; its steps; and a draw's placement.
PR_NO_PADDING_BEGIN
struct DrawGpuPush {
    PR_DRAW_TYPE(PrDrawStreamFloat4, float4) into;
    PR_DRAW_TYPE(PrVec2, float2) origin;
    uint32_t segment;
    uint32_t first;
    uint32_t step;
    uint32_t snapshot;              // the view that destination reads read from the snapshot slot, plus one, or zero
    uint32_t flags;                 // DrawGpuPassFlag
    uint32_t steps;                 // the pass's steps, from `step`
    uint32_t placement;             // a draw's placement in the frame's placements
    uint32_t form;                  // a draw's run's program, whose form its instances are in
    uint32_t _pad0;                 // scalars, since a constant buffer strides an array by 16 bytes
    uint32_t _pad1;
    PR_DRAW_TYPE(PrDrawStreamUint4, uint4) parts[2];
};
#if !defined(__SLANG__)
static_assert(DrawGpuSegmentPart_Count <= 8);
#endif
PR_NO_PADDING_END

// The records that the executor's shaders load from buffers (PR_DRAW_STREAM_RECORDS): `X(Record)` for each.
#define PR_DRAW_GPU_RECORDS(X) \
    PR_DRAW_STREAM_RECORDS(X) \
    X(DrawGpuRampPiece) \
    X(DrawGpuView) \
    X(DrawGpuStep) \
    X(DrawGpuPlacement) \
    X(DrawGpuPageView)

#if !defined(__SLANG__)

// Each record is a multiple of 16 bytes, with its vectors at the shaders' alignments.
#define PR_DRAW_GPU_SIZE(Record) static_assert(sizeof(Record) % 16 == 0, #Record " is not a multiple of 16 bytes")
#define PR_DRAW_GPU_AT(Record, field, alignment) \
    static_assert(offsetof(Record, field) % (alignment) == 0, #Record "." #field " is not aligned for the shaders")
PR_DRAW_GPU_SIZE(DrawGpuRampPiece);
PR_DRAW_GPU_SIZE(DrawGpuView);
PR_DRAW_GPU_SIZE(DrawGpuStep);
PR_DRAW_GPU_SIZE(DrawGpuPush);
PR_DRAW_GPU_SIZE(DrawGpuPlacement);
PR_DRAW_GPU_SIZE(DrawGpuPageView);
PR_DRAW_GPU_SIZE(DrawGpuUniforms);
PR_DRAW_GPU_AT(DrawGpuPush, origin, 8);
PR_DRAW_GPU_AT(DrawGpuView, color, 8);
static_assert(offsetof(DrawGpuView, texture) == kDrawGpuViewTexture);
static_assert(offsetof(DrawGpuPageView, texture) == kDrawGpuPageTexture);
#undef PR_DRAW_GPU_SIZE
#undef PR_DRAW_GPU_AT

} // namespace pr_impl

PR_ASSUME_NONNULL_END

#endif

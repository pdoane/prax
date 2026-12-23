// The constants that the fragment renderer's frame holds and its shaders name: the enumerations of the frame, which
// this file defines, and the values of the public enumerations that the frame carries. The renderer
// (draw_fragment_frame.h) and the shaders (draw_fragment.slang) both compile this file, so the two agree. C++ checks
// each public value against the header that defines it. The device tests, which compare masks by luminance with the cpu
// backend's, check the luminance weights against color.h's.

#pragma once

#if defined(__SLANG__)

// A constant of the shaders.
#define PR_FRAGMENT_CONSTANT static const

// A public enumeration's value, which the shaders read as a constant.
#define PR_FRAGMENT_PUBLIC(name, value) static const uint32_t name = value;

#else

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_filter.h"
#include "pr/image_process.h"

// A constant of the renderer.
#define PR_FRAGMENT_CONSTANT constexpr

// Checks that a public enumeration's header gives it the value that the shaders read.
#define PR_FRAGMENT_PUBLIC(name, value) static_assert(uint32_t(name) == (value), #name " is not the value of its header");

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

#endif

// How an instance covers a pixel. The kinds from Rect to Shadow read a record from the frame's values, starting at the
// instance's `data`.
enum : uint32_t {
    FragmentCoverage_Solid,           // the whole pixel

    // The area of the pixel inside the record's rectangle: left, top, right and bottom, in the target's pixels.
    FragmentCoverage_Rect,

    FragmentCoverage_Shape,           // a FragmentCornerRect record
    FragmentCoverage_Ring,            // a FragmentRing record
    FragmentCoverage_SidedRing,       // a FragmentSidedRing record, which also gives the color
    FragmentCoverage_Shadow,          // a FragmentShadow record
    FragmentCoverage_Triangle,        // the instance's `coverages`, interpolated between its corners

    // The red channel of the texture that `data` names, an index into the frame's textures plus one, at the pixel's
    // point in local space, which is in the texture's texels.
    FragmentCoverage_Atlas,

    // The byte for the pixel's position in the frame's `coverage`. The quad's bytes start at `data`, in rows of the
    // quad's width.
    FragmentCoverage_Bytes,

    // The tile record at `data` in the frame's `tileData`, under the nonzero or the even-odd rule. A record holds its
    // segment count, the winding at the left of each of the quad's rows, then the start and end x, y of each segment in
    // the quad's pixels. A segment runs in the direction of its edge.
    FragmentCoverage_TilesNonZero,
    FragmentCoverage_TilesEvenOdd,
};
typedef uint8_t FragmentCoverage;

// An instance's coverage, and the flags beside it.
enum : uint32_t {
    FragmentInstanceFlag_Coverage = 0xff,             // its FragmentCoverage
    FragmentInstanceFlag_ReadsDestination = 0x100,    // its paint record composites by reading the destination

    // Its paint replaces the destination with no blending, which its coverage is whole wherever it draws (a Clear
    // within a clip that lets through whole pixels).
    FragmentInstanceFlag_Writes = 0x200,

    // Its paint adds to the destination, which blending by one and one computes: lighter, or plus-lighter into 8 bits,
    // whose format clips the sum at one.
    FragmentInstanceFlag_Adds = 0x400,

    FragmentInstanceFlag_Class = 0xf000,              // its FragmentClass, shifted by kFragmentClassShift
};
typedef uint32_t FragmentInstanceFlags;

// Where an instance's flags hold its FragmentClass.
PR_FRAGMENT_CONSTANT uint32_t kFragmentClassShift = 12;

// The specializations of the fragment shader that blend an instance over the destination, each an entry point of its
// own (fragmentShadeBasic and the others). Each class takes the instances that its comment describes, and renders for
// them exactly what the general entry point renders: it runs the general code, with the code that its instances never
// reach compiled out. An instance's class is the smallest class that takes it, which the builder computes from the
// instance and its records alone (fragmentClassOf). The device draws each run of instances of one class with that
// class's pipeline, which blends source-over, or adds for instances that add (FragmentInstanceFlag_Adds).
//
// An instance that reads or writes the destination (FragmentInstanceFlag_ReadsDestination, FragmentInstanceFlag_Writes)
// is General. The other classes are defined by the records, in these terms:
//
// - Simple coverage: Solid, Rect, Triangle or Atlas.
// - Round coverage: Shape or Ring. A corner of any shape qualifies, since every class evaluates corners with the
//   general code.
// - Shadow coverage: Shadow, outer or inner, of any sigma.
// - An image paint: a FragmentPaint of kind Image whose `read` is Sampler and whose `sampling` is not Cubic, with
//   `pieceCount`, `map` and `limit` zero and no `groupMask`. Its tile modes, spacing, tile flags, alpha, sampler and
//   brush matrix may be any. Texel reads, Cubic sampling, pieces, a mapped stroke, a limit and a group mask are left to
//   General.
// - A layer paint: a FragmentPaint of kind Layer with `map` zero and no `groupMask`, with or without a `matrix`.
// - A rectangular clip: no clip, or a FragmentClip with no shapes and no mask.
// - A clip of one shape: a FragmentClip with one shape, of any corners, transform or inversion, and no mask.
//
// Opaque takes the Basic instances that replace every pixel that they shade (fragmentInstanceIsOpaque): Solid coverage
// over a quad of whole target pixels, of kFragmentOpaqueMinPixels or more, within a rectangular clip's rectangle, with
// no paint record and a color of alpha one, drawn source-over. Its pipeline runs Basic's entry point with blending off,
// which renders those instances exactly as Basic does, so that the device need not read what lies beneath.
//
// Each class but General takes its instances under a rectangular clip. The Clipped form of each but Opaque takes them
// under a rectangular clip or a clip of one shape. A clip with a mask or with two shapes is left to General.
enum : uint32_t {
    FragmentClass_General,          // every instance (fragmentShade)
    FragmentClass_Basic,            // simple coverage and no paint record
    FragmentClass_Layer,            // simple coverage, and no paint record or a layer paint
    FragmentClass_Image,            // simple coverage, and no paint record or an image paint
    FragmentClass_Round,            // simple or round coverage, and no paint record, an image paint or a layer paint
    FragmentClass_Shadow,           // shadow coverage and no paint record
    FragmentClass_BasicClipped,
    FragmentClass_LayerClipped,
    FragmentClass_ImageClipped,
    FragmentClass_RoundClipped,
    FragmentClass_ShadowClipped,
    FragmentClass_Opaque,           // Basic that replaces every pixel that it shades, drawn unblended
    FragmentClass_Count,
};
typedef uint32_t FragmentClass;

// The distance from a class but General to its Clipped form.
PR_FRAGMENT_CONSTANT uint32_t kFragmentClassClipped = FragmentClass_BasicClipped - FragmentClass_Basic;

// What a paint record paints. A gradient reads its parameters from the record's `gradient`, in brush space. It is
// transparent where it has no parameter, and past its ends if it extends by None.
enum : uint32_t {
    FragmentPaintKind_Solid,      // opaque white, which leaves the instance's color unchanged
    FragmentPaintKind_Linear,     // start x, y, end x, y
    FragmentPaintKind_Radial,     // center x, y, radius, focal x, y, focal radius
    FragmentPaintKind_Conic,      // center x, y, and the angle of parameter 0 in radians from +x
    FragmentPaintKind_Diamond,    // center x, y, radii x, y

    FragmentPaintKind_Image,      // the record's texture, tiled

    FragmentPaintKind_Layer,      // the record's texture, a layer, at the pixel
};
typedef uint8_t FragmentPaintKind;

// How a group mask's pixel becomes its value.
enum : uint32_t {
    FragmentMask_None,                // no mask
    FragmentMask_Alpha,               // alpha
    FragmentMask_Luminance,           // the luminance of the premultiplied channels, with color.h's weights
    FragmentMask_LinearLuminance,     // the luminance of the straight channels in linear light, times alpha
};
typedef uint8_t FragmentMask;

// A group mask's kind, and the flags beside it.
enum : uint32_t {
    FragmentMaskFlag_Kind = 0x3,          // its FragmentMask
    FragmentMaskFlag_Invert = 0x4,        // one minus the value
};
typedef uint8_t FragmentMaskFlags;

// How an Image paint reads its texture. Either way, a tap is placed by the tile modes, and is transparent if it lands
// on no texel: beyond a tile that extends by None, or in the spacing between repeated tiles. Pad clamps a tap to the
// texels at the edge of `texels`.
enum : uint32_t {
    // The hardware's sampler filters the texture. The shader places the pixel's point by the tile modes within
    // `texels`, and the filter's taps beyond that point read by the sampler's address modes. Along an axis that
    // `texels` spans whole, a tap past the texture's edge reads as the axis's tile mode places it: clamped for Pad,
    // wrapped for Repeat, mirrored for Reflect, and transparent for None or for tiles with spacing. Along an axis that
    // `texels` spans in part, a tap past `texels` reads whatever texels lie around them (PrDrawSamplingFlag_Gutter),
    // and a tap past the texture's edge is transparent. Pad keeps the point within the centers of the edge texels. The
    // paint's `sampler` holds those address modes.
    //
    // Nearest and Linear read the first level. Mipmap is trilinear and anisotropic, up to 16 taps, along the pixel's
    // footprint: the brush's change in texels from the pixel to its right and to its lower neighbor. Cubic is
    // Catmull-Rom over the sixteen nearest texels, as nine bilinear samples of the first level.
    FragmentImageRead_Sampler,

    // The shader reads each tap's texel within `texels` and filters the taps itself, from the first level or, for
    // Mipmap, anisotropically: from the two levels that the minor axis of the pixel's footprint falls between, with up
    // to 16 taps along its major axis.
    FragmentImageRead_Texels,
};
typedef uint8_t FragmentImageRead;

// An address mode of the samplers along one axis.
enum : uint32_t {
    FragmentAddress_Clamp,
    FragmentAddress_Repeat,
    FragmentAddress_Mirror,

    // Transparent past the texture's edge. On a device without border addressing it clamps, and no read relies on it
    // there (fragmentDeviceAddressesBorder).
    FragmentAddress_Zero,
};
typedef uint8_t FragmentAddress;

// The samplers that Image paints read by FragmentImageRead_Sampler filter with, which a paint's `sampler` indexes: one
// for each pair of FragmentAddress along x and y, at x * 4 + y, filtering bilinearly from the first level, then from
// kFragmentAnisotropicSamplers on, the same pairs filtering trilinearly and anisotropically along the pixel's
// footprint.
PR_FRAGMENT_CONSTANT uint32_t kFragmentAnisotropicSamplers = 16;
PR_FRAGMENT_CONSTANT uint32_t kFragmentSamplers = 32;

// The sampler through which filter steps filter a layer bilinearly: transparent past the texture's edge along both
// axes, on a device with border addressing. A step reads through it as far as the layer's entry says (FragmentReach),
// and reads the texels itself past that.
PR_FRAGMENT_CONSTANT uint32_t kFragmentFilterSampler = FragmentAddress_Zero * 4 + FragmentAddress_Zero;

// How far past a layer's extent a filter step reads the layer's entry through kFragmentFilterSampler, which a read that
// lies farther reads texel by texel, transparent outside the layer.
enum : uint32_t {
    // Within the texture, whose texels past the layer's extent are transparent: the sampler clamps at the texture's
    // edge, on a device without border addressing.
    FragmentReach_Texture,

    // Anywhere: past the texture's edge, the sampler reads transparency.
    FragmentReach_Border,

    // Within the box and its gutter of a shared layer (FragmentAtlas), past which lie other layers.
    FragmentReach_Box,
};
typedef uint32_t FragmentReach;

// The transparent texels around the box of each shared layer in its atlas (FragmentAtlas), through which a bilinear
// read at the box's edge reads transparency.
PR_FRAGMENT_CONSTANT int32_t kFragmentBoxGutter = 1;

// The steps of a gradient's ramp table from 0 to 1, and the colors per unit of the parameter in a ramp's pieces that
// mix nonlinearly (prDrawGradientRamp).
PR_FRAGMENT_CONSTANT uint32_t kFragmentRampResolution = 256;

// On a device without bindless, the Texture slots of a draw, each for one kind of texture that its instances read. A
// run of instances draws in one draw while each slot that they read holds one texture. A layer reads its entry's
// texture through a Layer slot, and the texture of the entry under it, if any, through the Under slot beside it.
// draw_fragment.slang declares the slots by these numbers.
enum : uint32_t {
    FragmentSlot_Snapshot,      // the snapshot of the pass's layer (FragmentPass)
    FragmentSlot_Coverage,      // an Atlas instance's page
    FragmentSlot_Layer0,        // an Image paint's image and sampler, a Layer paint's layer, or a filter's first input
    FragmentSlot_Under0,
    FragmentSlot_Layer1,        // a clip's mask, or a filter step's second input
    FragmentSlot_Under1,
    FragmentSlot_Layer2,        // a group's mask, or a filter step's third input
    FragmentSlot_Under2,
    FragmentSlot_Count,
};
typedef uint32_t FragmentSlot;

// A step of a filter, which a pass carries out over its instances' pixels into its layer. A step's inputs are up to
// three layers, which it reads at pixels of the target. A layer is transparent outside itself. Colors are premultiplied
// unless a step says straight. Each step says what it reads from `values` and `data`.
enum : uint32_t {
    FragmentFilterOp_Offset,          // the first input moved by (values[0], values[1]) pixels, interpolated
    FragmentFilterOp_Flood,           // the premultiplied color in values[0..3]

    // The first input's straight color times a matrix. `data` holds 20 values: a row for each of R, G, B and A, each
    // the weights of straight R, G, B, A and 1.
    FragmentFilterOp_ColorMatrix,

    // A transfer function on each of the first input's straight channels. `data` holds, for R, G, B and A in turn: the
    // PrDrawTransferKind, slope, intercept, amplitude, exponent, offset, a count, then `count` values.
    FragmentFilterOp_Transfer,

    // The first input composited onto the second, by the PrDrawComposite in values[0] and the PrDrawBlendMode in
    // values[1].
    FragmentFilterOp_Composite,

    // k1 a b + k2 a + k3 b + k4, where a is the first input, b the second, and k1 to k4 are values[0..3].
    FragmentFilterOp_Arithmetic,

    // The first input blurred along x or y by a Gaussian of sigma values[0] pixels. A read beyond the rectangle in
    // values[2..5] (left, top, right, bottom) follows the PrImageEdgeMode in values[1]. `data` holds the kernel: its
    // radius r, the weights of the taps at 0 to r pixels from the centre, which sum to one over both sides, then for
    // each pair of taps from the centre out, 2k + 1 and 2k + 2 for k below (r + 1) / 2, their summed weight and the
    // offset of the point between them that a bilinear read weighs them by. A tap past r weighs nothing.
    FragmentFilterOp_BlurX,
    FragmentFilterOp_BlurY,

    // The first input at half its resolution along x if values[0] is 1, and along y if values[1] is 1. A pixel p of the
    // result covers the input's pixels 2p and 2p + 1 along an axis that halves, and is their neighborhood weighted 1,
    // 3, 3, 1 from 2p - 1 to 2p + 2. A read beyond the rectangle in values[3..6] (left, top, right, bottom), in the
    // input's pixels, follows the PrImageEdgeMode in values[2].
    FragmentFilterOp_Reduce,

    // The first input, whose pixels are values[0] by values[1] of the result's pixels, each 1 or 2, interpolated
    // bilinearly between their centers. A read past the input's rectangle takes its edge pixel.
    FragmentFilterOp_Expand,

    // Each channel's smallest or largest value in the first input within values[0] pixels along x or y, as the
    // PrDrawMorphologyOp in values[1] says.
    FragmentFilterOp_MorphologyX,
    FragmentFilterOp_MorphologyY,

    // The first input convolved with the kernel in `data`, by rows. `values` holds the columns, rows, divisor, bias,
    // target x and y, the PrImageEdgeMode, whether to preserve alpha, then the rectangle as for a blur. A divisor of
    // zero means the kernel's sum, or one if the sum is zero.
    FragmentFilterOp_Convolution,

    // Perlin turbulence. `data` holds the transform from the target's pixels to the group's space (6 values), the base
    // frequency x and y, the octaves, the PrDrawTurbulenceKind, whether stitched, the stitch tile in the group's space
    // (left, top, right, bottom), then the seed's PrImageNoise: its lattice, then its gradients.
    FragmentFilterOp_Turbulence,

    FragmentFilterOp_Tile,            // the first input's rectangle in values[0..3] repeated
    FragmentFilterOp_Alpha,           // black with the first input's alpha

    // The first input's alpha in every channel, for a layer of one channel (FragmentLayer::single).
    FragmentFilterOp_AlphaRed,

    // The first input over a shadow: the second input's red channel, an alpha of one channel, read bilinearly at the
    // pixel moved back by (values[0], values[1]) pixels, times the straight color in values[2..5].
    FragmentFilterOp_DropShadow,
    FragmentFilterOp_InverseAlpha,    // black with one minus the first input's alpha
    FragmentFilterOp_Colorize,        // the straight color in values[0..3] times the first input's alpha
    FragmentFilterOp_Over,            // the first input source-over the second
    FragmentFilterOp_Atop,            // the first input source-atop the second
    FragmentFilterOp_Mask,            // the first input times the second's alpha

    // The first input read at the nearest pixel to a displaced point. The point moves along x by values[0] (c - 0.5),
    // where c is the second input's straight channel values[2], from 0 for R to 3 for A. It moves along y likewise, by
    // values[1] and values[3].
    FragmentFilterOp_Displacement,

    // Light on the surface that the first input's alpha gives. `data` holds the PrDrawLightingKind, the surface scale,
    // the constant, the exponent, the color (3), the PrDrawLightKind, the azimuth, the elevation, the position (3) and
    // the point that it aims at (3), each in the target's pixels and a depth in units of the group's space, the spot
    // exponent, the cosine of the cone's angle (-1 for no cone), and the target's pixels per unit of the group's space
    // along x and along y.
    FragmentFilterOp_Lighting,

    // The first input mixed toward the second by t = clamp((a - values[0]) / (values[1] - values[0]), 0, 1), where a is
    // the third input's alpha.
    FragmentFilterOp_Mix,

    FragmentFilterOp_Convert,         // the first input, converted as the flags say

    // A drop shadow's last step: the first input, which holds alpha in its red channel blurred along x (BlurX with
    // FragmentFilterFlag_Alpha), blurred along y as BlurY does with the shift in values[6], tinted by the straight
    // color in values[8..11], and the second input composited over it. The shift of each pass moves the shadow by a
    // fraction of a pixel, as each tap reads between pixels through the sampler.
    FragmentFilterOp_BlurShadow,
};
typedef uint8_t FragmentFilterOp;

// How a filter step converts colors. A layer holds color premultiplied in sRGB's encoding, as every layer of the frame
// does, or premultiplied in linear light, as the layers within a filter graph that computes in linear light do. A step
// converts an input that holds the other kind as it reads it, and its result as it writes it. The third input is never
// converted.
enum : uint32_t {
    FragmentFilterFlag_DecodeFirst = 1 << 0,      // the first input holds encoded color, which is read in linear light
    FragmentFilterFlag_DecodeSecond = 1 << 1,
    FragmentFilterFlag_EncodeFirst = 1 << 2,      // the first input holds linear color, which is read encoded
    FragmentFilterFlag_EncodeSecond = 1 << 3,
    FragmentFilterFlag_EncodeResult = 1 << 4,     // the result is computed in linear light and written encoded
    FragmentFilterFlag_LinearSpace = 1 << 5,      // the step computes in linear light, as a color that it tints by
    FragmentFilterFlag_Alpha = 1 << 6,            // a blur reads its input's alpha, and writes it to red
};
typedef uint8_t FragmentFilterFlags;

// How the texels of an Image paint's texture hold alpha.
enum : uint32_t {
    FragmentAlpha_Premultiplied,
    FragmentAlpha_Straight,
    FragmentAlpha_Opaque,             // every texel is opaque, whatever its alpha channel holds
};
typedef uint32_t FragmentAlpha;

// The weights of the red, green and blue channels in the luminance of a color (kPrColorLuminanceRed and the others).
PR_FRAGMENT_CONSTANT float kFragmentLuminanceRed = 0.2125f;
PR_FRAGMENT_CONSTANT float kFragmentLuminanceGreen = 0.7154f;
PR_FRAGMENT_CONSTANT float kFragmentLuminanceBlue = 0.0721f;

// The values of the public enumerations that the frame carries.
PR_FRAGMENT_PUBLIC(PrDrawExtend_Pad, 0)
PR_FRAGMENT_PUBLIC(PrDrawExtend_Repeat, 1)
PR_FRAGMENT_PUBLIC(PrDrawExtend_Reflect, 2)
PR_FRAGMENT_PUBLIC(PrDrawExtend_None, 3)
PR_FRAGMENT_PUBLIC(PrDrawTileFlag_Clamped, 1)
PR_FRAGMENT_PUBLIC(PrDrawStrokeMapping_Plain, 0)
PR_FRAGMENT_PUBLIC(PrDrawStrokeMapping_Along, 1)
PR_FRAGMENT_PUBLIC(PrDrawStrokeMapping_Across, 2)
PR_FRAGMENT_PUBLIC(PrDrawSampling_Nearest, 0)
PR_FRAGMENT_PUBLIC(PrDrawSampling_Linear, 1)
PR_FRAGMENT_PUBLIC(PrDrawSampling_Cubic, 2)
PR_FRAGMENT_PUBLIC(PrDrawSampling_Mipmap, 3)
PR_FRAGMENT_PUBLIC(PrImageEdgeMode_None, 0)
PR_FRAGMENT_PUBLIC(PrImageEdgeMode_Duplicate, 1)
PR_FRAGMENT_PUBLIC(PrImageEdgeMode_Wrap, 2)
PR_FRAGMENT_PUBLIC(PrImageEdgeMode_Mirror, 3)
PR_FRAGMENT_PUBLIC(PrDrawTransferKind_Identity, 0)
PR_FRAGMENT_PUBLIC(PrDrawTransferKind_Table, 1)
PR_FRAGMENT_PUBLIC(PrDrawTransferKind_Discrete, 2)
PR_FRAGMENT_PUBLIC(PrDrawTransferKind_Linear, 3)
PR_FRAGMENT_PUBLIC(PrDrawTransferKind_Gamma, 4)
PR_FRAGMENT_PUBLIC(PrDrawLightKind_Distant, 0)
PR_FRAGMENT_PUBLIC(PrDrawLightKind_Point, 1)
PR_FRAGMENT_PUBLIC(PrDrawLightKind_Spot, 2)
PR_FRAGMENT_PUBLIC(PrDrawComposite_SourceOver, 0)
PR_FRAGMENT_PUBLIC(PrDrawComposite_Clear, 1)
PR_FRAGMENT_PUBLIC(PrDrawComposite_Copy, 2)
PR_FRAGMENT_PUBLIC(PrDrawComposite_SourceIn, 3)
PR_FRAGMENT_PUBLIC(PrDrawComposite_SourceOut, 4)
PR_FRAGMENT_PUBLIC(PrDrawComposite_SourceAtop, 5)
PR_FRAGMENT_PUBLIC(PrDrawComposite_DestinationOver, 6)
PR_FRAGMENT_PUBLIC(PrDrawComposite_DestinationIn, 7)
PR_FRAGMENT_PUBLIC(PrDrawComposite_DestinationOut, 8)
PR_FRAGMENT_PUBLIC(PrDrawComposite_DestinationAtop, 9)
PR_FRAGMENT_PUBLIC(PrDrawComposite_Xor, 10)
PR_FRAGMENT_PUBLIC(PrDrawComposite_Lighter, 11)
PR_FRAGMENT_PUBLIC(PrDrawComposite_PlusLighter, 12)
PR_FRAGMENT_PUBLIC(PrDrawComposite_PlusDarker, 13)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Normal, 0)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Multiply, 1)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Screen, 2)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Overlay, 3)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Darken, 4)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Lighten, 5)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_ColorDodge, 6)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_ColorBurn, 7)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_HardLight, 8)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_SoftLight, 9)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Difference, 10)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Exclusion, 11)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_HardMix, 12)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Hue, 13)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Saturation, 14)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Color, 15)
PR_FRAGMENT_PUBLIC(PrDrawBlendMode_Luminosity, 16)

#if !defined(__SLANG__)

} // namespace pr_impl

PR_ASSUME_NONNULL_END

#endif

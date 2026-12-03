// What the AVIF codec computes of an image apart from its container and its bitstream: the conversion of planes of
// Y'CbCr to R'G'B', the assembly of a grid's planes from its tiles, and the composition of an image's transforms into
// the window that it stores and the orientation that shows it.

#pragma once

#include "pr/base.h"
#include "pr/heif.h"
#include "pr/image.h"
#include "pr/pixels.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The kinds of the equations that turn Y'CbCr into R'G'B' (Rec. ITU-T H.273, 8.3).
enum {
    AvifMatrixKind_Ycbcr,           // the equations of KR and KB
    AvifMatrixKind_Identity,        // GBR: Y' is G', Cb is B' and Cr is R'
    AvifMatrixKind_Ycgco,           // Y'CgCo, whose chroma planes hold Cg and then Co
};
typedef uint8_t AvifMatrixKind;

// How Y'CbCr turns into R'G'B': the kind of the equations, KR and KB for the kind that has them, and whether the
// samples span their whole range or the range of studio video.
struct AvifYcbcr {
    AvifMatrixKind kind;
    bool fullRange;
    float kr;
    float kb;
};

// Writes the conversion of matrix coefficients `matrix` (Rec. ITU-T H.273, table 4), whose colour primaries are
// `primaries`, and the full range flag to `*out`. Unspecified coefficients are BT.601's, and unspecified primaries
// BT.709's, which MIAF takes as the default (ISO/IEC 23000-22, 7.3.6.4). Returns false for coefficients that the codec
// does not convert: reserved values, the chromaticity-derived system of reserved primaries, and the systems of constant
// luminance, of SMPTE ST 2085 and of ICtCp, which are not a matrix on R'G'B'.
bool avifYcbcrFromCicp(uint8_t matrix, uint8_t primaries, bool fullRange, AvifYcbcr* out);

// Where each chroma sample of a subsampled axis lies among the luma samples that it covers (Rec. ITU-T H.273, figure 2,
// as chroma sample location types name them).
enum {
    AvifChroma_Center,              // halfway between its luma samples on both axes (type 1)
    AvifChroma_Left,                // on its first luma column, and halfway between its rows (type 0)
    AvifChroma_TopLeft,             // on its first luma column and row (type 2)
};
typedef uint8_t AvifChroma;

// Planes of Y'CbCr, as AV1 decodes them: luma and two chroma planes, or luma alone. A chroma plane's extent is the luma
// extent shifted right by the subsampling, rounded up. A sample is `sampleBytes` bytes, 1, or 2 for a uint16_t in the
// machine's byte order whose address is a multiple of 2, and holds a value of `bitDepth` bits; a larger value reads as
// the largest.
struct AvifPlanes {
    const uint8_t* PR_NULLABLE data[3];
    size_t strides[3];              // in bytes
    PrUVec2 extent;                 // of the luma plane
    PrUVec2 subsampling;            // the shifts of the luma extent that give the chroma extent: 0 or 1
    uint8_t bitDepth;               // 8, 10 or 12
    uint8_t sampleBytes;
    uint8_t planeCount;             // 1 or 3
    AvifChroma chroma;
};

// Pixels that a conversion writes: each pixel `channels` samples of `sampleBytes` bytes, 1, or 2 for a uint16_t in the
// machine's byte order whose address is a multiple of 2. A sample spans its whole range, whatever the planes' bit
// depth.
struct AvifOutput {
    PrPixels pixels;
    uint8_t sampleBytes;
    uint8_t channels;
};

// Converts the window of `planes` at `origin`, of the extent of the output's pixels, to R'G'B' by `ycbcr`, into the
// first three channels of each pixel of `output`. R'G'B' of one plane repeats its luma. Subsampled chroma is upsampled
// bilinearly about the position that the planes give its samples, and a sample beyond a plane's edge is the edge's.
// Each channel is clamped to its range and rounded.
void avifConvertColor(const AvifPlanes& planes, const AvifYcbcr& ycbcr, PrUVec2 origin, const AvifOutput& output);

// Converts the window of the luma plane of `planes` at `origin`, of the extent of the output's pixels, into channel
// `channel` of each pixel of `output`, as gray or as alpha. The range of studio video maps as Rec. ITU-T H.273 maps
// luma (8.3), clamped and rounded.
void avifConvertLuma(const AvifPlanes& planes, bool fullRange, PrUVec2 origin, uint32_t channel, const AvifOutput& output);

// Writes opaque alpha of `sample` into the channel `offset` bytes into each pixel of `output`.
void avifFillAlpha(PrImageSample sample, uint32_t offset, uint32_t pixelSize, PrPixels output);

// Planes that the codec assembles from the tiles of a grid (ISO/IEC 23008-12, 6.6.2.3), which it owns.
struct AvifCanvas {
    AvifPlanes planes;                      // a view of the samples
    uint8_t* PR_NULLABLE samples[3];        // each plane's samples, which the tiles are copied into
    uint8_t* PR_NULLABLE storage;
    size_t capacity;                // in bytes
};

// Returns the bytes of the planes of a canvas of `extent`, in the format of `format`.
uint64_t avifCanvasBytes(PrUVec2 extent, const AvifPlanes& format);

// Lays out `canvas` for planes of `extent` in the format of `format`: its bit depth, sample size, plane count,
// subsampling and chroma position. Reuses the canvas's storage if it is large enough. The samples are not initialized.
void avifCanvasLayout(AvifCanvas& canvas, PrUVec2 extent, const AvifPlanes& format);

// Frees the canvas's storage.
void avifCanvasFree(AvifCanvas& canvas);

// Copies `tile` into the canvas with its top left at `origin`, which is a multiple of the subsampling, and drops what
// lies beyond the canvas's extent. The tile is in the canvas's format.
void avifCanvasPlace(AvifCanvas& canvas, const AvifPlanes& tile, PrUVec2 origin);

// The part of a reconstructed image that the codec stores, and how it shows: the window that the image's crops leave,
// and the orientation that its rotations and mirrors compose to.
struct AvifView {
    PrUVec2 origin;                 // of the window, in the reconstructed image
    PrUVec2 extent;                 // of the window, which is the stored image
    PrImageOrientation orientation;
};

// Composes the `count` transforms of an image whose reconstructed image is of `extent`, in order (ISO/IEC 23008-12,
// 6.5.10 to 6.5.12), into `*out`. Each transform applies to the image that the transforms before it make, so a crop
// after a rotation crops the rotated image. Returns false for a crop that does not lie within the image that it crops.
bool avifViewFromTransforms(PrUVec2 extent, const PrHeifTransform* PR_NULLABLE transforms, uint32_t count, AvifView* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

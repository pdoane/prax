// AV1's prediction and reconstruction of a frame's blocks (AV1 7.11.2, 7.11.3, 7.11.4, 7.11.5, 7.12.3, 7.13): the
// processes that tile decoding invokes where the syntax calls predict_intra, predict_inter, predict_palette,
// predict_chroma_from_luma and reconstruct, which write the samples of CurrFrame.
//
// Tile decoding calls them in the specification's order, which is the order in which they must run: each reads the
// samples that the calls before it wrote. None of them affects parsing. Each call's inputs hold what the tile decoder
// knows of the block at that point, so a call reads nothing of the tile decoder's state, and its pointers are valid
// only during the call. Every position and extent is in samples of the call's plane.

#pragma once

#include "pr/base.h"
#include "pr/min_max.h"

#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The subsampled luma of the last chroma area that chroma from luma predicted, less its average (AV1 7.11.5), which
// both chroma planes of an area read: its position and transform size, and the values in rows of its width.
struct Av1CflAc {
    bool valid;
    uint32_t x;
    uint32_t y;
    Av1TxSize txSize;
    int16_t values[32 * 32];        // each within 16 bits: the luma, of 15 bits, less its average
};

// The frame that prediction and reconstruction write, with the headers that describe it. `frame` is CurrFrame: its
// planes cover the frame's mode info grid (MiCols by MiRows, in 4x4 blocks of luma samples) rounded up to whole
// superblocks, and the calls may write any sample of a block that lies within them.
struct Av1Reconstructor {
    Av1FrameBuffer* frame;
    const PrAv1SequenceHeader* sequence;      // BitDepth, subsampling and enable_intra_edge_filter
    const PrAv1FrameHeader* header;           // MiCols, MiRows and the frame's extents

    Av1CflAc cflAc;                         // a reconstructor of a new frame starts without one
};

// An intra prediction of a transform block's area (AV1 7.11.2, predict_intra). It writes the area of 2^log2Width by
// 2^log2Height samples at (x, y) from the reconstructed samples above and to the left, which the edge flags say exist.
// With `useFilterIntra`, which only luma sets, the recursive intra prediction process (AV1 7.11.2.3) predicts with
// `filterIntraMode` and `mode` is DC_PRED.
struct Av1IntraPrediction {
    uint8_t plane;
    uint32_t x;
    uint32_t y;
    uint8_t log2Width;
    uint8_t log2Height;
    Av1PredictionMode mode;                 // an intra mode: chroma's prediction from luma predicts DC_PRED first
    int8_t angleDelta;                      // AngleDeltaY or AngleDeltaUV, in steps of ANGLE_STEP degrees
    bool useFilterIntra;
    Av1FilterIntraMode filterIntraMode;

    // haveLeft, haveAbove, haveAboveRight and haveBelowLeft: whether reconstructed samples exist to the left, above,
    // above and to the right, and below and to the left of the area.
    bool haveLeft;
    bool haveAbove;
    bool haveAboveRight;
    bool haveBelowLeft;

    // The intra filter type (AV1 7.11.2.8, get_filter_type): the block above or to the left of the area's block, in
    // this plane, uses a smooth mode. Only the intra edge filter reads it.
    bool smoothNeighbor;
};

// Predicts an area from the frame's own reconstructed samples (AV1 7.11.2).
void av1PredictIntra(Av1Reconstructor& reconstructor, const Av1IntraPrediction& prediction);

// A palette prediction of a transform block's area (AV1 7.11.4, predict_palette). It writes sample (x + j, y + i), for
// i below the transform's height and j below its width, as `colors[indices[i * stride + j]]`. Every index is below the
// palette's size, and every color is a sample value of the frame's bit depth.
struct Av1PalettePrediction {
    uint8_t plane;
    uint32_t x;
    uint32_t y;
    Av1TxSize txSize;
    const uint16_t* colors;                 // palette_colors_y, palette_colors_u or palette_colors_v
    const uint8_t* indices;                 // ColorMapY or ColorMapUV, from the transform block's first sample
    uint32_t stride;                        // of `indices`
};

// Predicts an area from the block's palette (AV1 7.11.4).
void av1PredictPalette(Av1Reconstructor& reconstructor, const Av1PalettePrediction& prediction);

// A prediction of a chroma transform block's area from the reconstructed luma samples (AV1 7.11.5,
// predict_chroma_from_luma). It adds the scaled luma to the DC prediction that av1PredictIntra wrote to the area just
// before. The luma samples that it reads lie within `maxLumaWidth` by `maxLumaHeight` samples of luma at the frame's
// origin (MaxLumaW and MaxLumaH), which the block's luma transform blocks wrote.
struct Av1CflPrediction {
    uint8_t plane;                          // 1 or 2
    uint32_t x;
    uint32_t y;
    Av1TxSize txSize;
    int8_t alpha;                           // CflAlphaU or CflAlphaV, from -16 to 16
    uint32_t maxLumaWidth;
    uint32_t maxLumaHeight;
};

// Predicts a chroma area from luma (AV1 7.11.5).
void av1PredictChromaFromLuma(Av1Reconstructor& reconstructor, const Av1CflPrediction& prediction);

// A prediction of a block's area in one plane by intra block copy (AV1 7.11.3, predict_inter with use_intrabc): a copy
// of the frame's own samples before any loop filter, displaced by `mv`, through the bilinear filters of both
// directions. The block of `width` by `height` samples at (x, y) is the whole block in this plane. `mv` is the block's
// motion vector (Mvs), in eighths of a luma sample, which is a whole number of luma samples and satisfies is_mv_valid
// (AV1 6.10.25): the area it reads lies within the tile and has been reconstructed. A chroma plane scales it by the
// subsampling, which can leave a half sample.
struct Av1BlockCopy {
    uint8_t plane;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    Av1Mv mv;
};

// Predicts a block's area by intra block copy (AV1 7.11.3).
void av1PredictBlockCopy(Av1Reconstructor& reconstructor, const Av1BlockCopy& copy);

// How the coefficients of a transform block dequantize (AV1 7.12.3, get_dc_quant and get_ac_quant, and the quantizer
// matrix), for av1Dequantize.
struct Av1Dequantization {
    const uint8_t* PR_NULLABLE matrix;      // the weights of the quantizer matrix by position, or null for none
    int64_t dcQuantizer;
    int64_t acQuantizer;
    uint32_t shift;                         // the log2 of dqDenom
    int32_t limit;                          // 1 << (7 + BitDepth), which bounds a coefficient's magnitude
};

// Returns how the coefficients of a transform block of `txSize` and `txType` in `plane` dequantize, with the steps of
// its DC and AC coefficients in the plane, at `bitDepth`. `qmLevel` is the level of the quantizer matrix that weights
// the steps: SegQMLevel of the plane and the block's segment if the frame uses quantizer matrices (using_qmatrix), and
// otherwise 15, which weights none. A transform type from IDTX on is not weighted, whatever the level.
Av1Dequantization av1Dequantization(Av1TxSize txSize, Av1TxType txType, uint32_t plane, uint16_t dcQuantizer,
    uint16_t acQuantizer, uint8_t qmLevel, uint32_t bitDepth);

// Returns Dequant of the coefficient at `pos`, in rows of Min(32, width), whose level is `level`, negated if `negative`
// (AV1 7.12.3).
inline int32_t av1Dequantize(const Av1Dequantization& dequantization, uint32_t pos, uint32_t level, bool negative) {
    int64_t q = pos == 0 ? dequantization.dcQuantizer : dequantization.acQuantizer;
    if (dequantization.matrix != nullptr)
        q = (q * dequantization.matrix[pos] + 16) >> 5;
    const int32_t magnitude = int32_t((int64_t(level) * q) & 0xFFFFFF) >> dequantization.shift;
    // A sign is as likely either way, so it clamps and negates without a branch: a negative coefficient reaches the
    // limit, and a positive one stops below it.
    const int32_t sign = -int32_t(negative);
    const int32_t clamped = min(magnitude, dequantization.limit - 1 - sign);
    return (clamped ^ sign) - sign;
}

// A transform block's residual (AV1 7.12.3, reconstruct): its dequantized coefficients, which it inverse transforms and
// adds to the prediction in the area of the transform at (x, y), clipping each sample to the bit depth.
struct Av1TransformBlock {
    uint8_t plane;
    uint32_t x;
    uint32_t y;
    Av1TxSize txSize;
    Av1TxType txType;                       // PlaneTxType
    bool lossless;                          // Lossless: the Walsh-Hadamard transform of 4x4 blocks

    // Dequant: the dequantized coefficients of the transform's top-left Min(32, width) by Min(32, height) area, in rows
    // of Min(32, width), as av1Dequantize gives them. Those past the first `eob` of the transform's scan are zero, and
    // `eob` is at least 1, as are those past the first `rows` rows.
    const int32_t* coefficients;
    uint32_t eob;
    uint32_t rows;
};

// Dequantizes, inverse transforms and adds a transform block's residual (AV1 7.12.3).
void av1Reconstruct(Av1Reconstructor& reconstructor, const Av1TransformBlock& block);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

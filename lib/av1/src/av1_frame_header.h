// AV1's frame header (AV1 5.9, 6.8): the uncompressed header of a frame that is coded without reference to other
// frames, with the variables that the specification derives from it, such as the tiles' positions and the quantizers of
// each segment.

#pragma once

#include "pr/base.h"
#include "pr/status.h"

#include "av1/src/av1_bits.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The tiles of a frame (AV1 5.9.15, 6.8.14).
struct Av1TileInfo {
    uint32_t cols;                                  // TileCols
    uint32_t rows;                                  // TileRows
    uint32_t colsLog2;                              // TileColsLog2
    uint32_t rowsLog2;                              // TileRowsLog2

    // The first mode info column and row of each tile column and row, followed by MiCols and MiRows.
    uint32_t miColStarts[kAv1MaxTileCols + 1];
    uint32_t miRowStarts[kAv1MaxTileRows + 1];

    uint32_t contextUpdateTileId;                   // the tile whose CDFs the frame saves
    uint8_t tileSizeBytes;                          // TileSizeBytes: the size of a tile's size field
};

// The quantizer indices of a frame (AV1 5.9.12, 6.8.11).
struct Av1QuantizationParams {
    uint8_t baseQIdx;                               // base_q_idx

    // The offsets from a block's quantizer index of each plane's DC and AC coefficients. Luma's AC has none.
    int8_t deltaQYDc;
    int8_t deltaQUDc;
    int8_t deltaQUAc;
    int8_t deltaQVDc;
    int8_t deltaQVAc;

    // The levels of the quantizer matrices of each plane, if usingQmatrix.
    bool usingQmatrix;
    uint8_t qmY;
    uint8_t qmU;
    uint8_t qmV;
};

// The segmentation of a frame (AV1 5.9.14, 6.8.13).
struct Av1SegmentationParams {
    bool enabled;
    bool updateMap;
    bool temporalUpdate;
    bool updateData;

    // The features of each segment: bit j of a mask enables feature j (SEG_LVL_*), whose value is its data.
    uint8_t featureMasks[kAv1MaxSegments];
    int16_t featureData[kAv1MaxSegments][kAv1SegLvlMax];

    bool segIdPreSkip;                              // a segment ID precedes a block's skip flag
    uint8_t lastActiveSegId;
};

// Whether blocks change the quantizer index and the loop filter levels, and the scale of each change (AV1 5.9.17,
// 5.9.18).
struct Av1DeltaParams {
    bool qPresent;                                  // delta_q_present
    uint8_t qRes;                                   // delta_q_res: the log2 of the quantizer index's step
    bool lfPresent;                                 // delta_lf_present
    uint8_t lfRes;                                  // delta_lf_res: the log2 of a loop filter level's step
    bool lfMulti;                                   // delta_lf_multi: one change for each of FRAME_LF_COUNT levels
};

// The loop filter of a frame (AV1 5.9.11, 6.8.10).
struct Av1LoopFilterParams {
    uint8_t levels[4];                              // loop_filter_level: luma's vertical and horizontal edges, U, V
    uint8_t sharpness;
    bool deltaEnabled;
    bool deltaUpdate;
    int8_t refDeltas[kAv1TotalRefsPerFrame];        // loop_filter_ref_deltas, by Av1RefFrame
    int8_t modeDeltas[2];                           // loop_filter_mode_deltas
};

// The CDEF strengths of a frame (AV1 5.9.19, 6.10.14). A block chooses one of 1 << bits presets.
struct Av1CdefParams {
    uint8_t damping;                                // CdefDamping
    uint8_t bits;                                   // cdef_bits
    uint8_t yPrimaryStrengths[8];
    uint8_t ySecondaryStrengths[8];
    uint8_t uvPrimaryStrengths[8];
    uint8_t uvSecondaryStrengths[8];
};

// The loop restoration of a frame (AV1 5.9.20, 6.10.15).
struct Av1RestorationParams {
    Av1RestorationType types[3];                    // FrameRestorationType, by plane
    uint16_t unitSizes[3];                          // LoopRestorationSize, by plane, in samples of the plane
    bool usesLr;                                    // some plane is restored
};

// The film grain of a frame (AV1 5.9.30, 6.8.20), whose synthesis follows the frame's decoding.
struct Av1FilmGrainParams {
    bool applyGrain;
    uint16_t grainSeed;

    // The points of the piecewise linear scaling function of each plane, as values then their scalings.
    uint8_t yPointCount;
    uint8_t yPointValues[14];
    uint8_t yPointScalings[14];
    bool chromaScalingFromLuma;
    uint8_t cbPointCount;
    uint8_t cbPointValues[10];
    uint8_t cbPointScalings[10];
    uint8_t crPointCount;
    uint8_t crPointValues[10];
    uint8_t crPointScalings[10];

    uint8_t grainScalingMinus8;
    uint8_t arCoeffLag;

    // The autoregressive coefficients of each plane: ar_coeffs_*_plus_128 less 128.
    int8_t arCoeffsY[24];
    int8_t arCoeffsCb[25];
    int8_t arCoeffsCr[25];

    uint8_t arCoeffShiftMinus6;
    uint8_t grainScaleShift;
    uint8_t cbMult;
    uint8_t cbLumaMult;
    uint16_t cbOffset;
    uint8_t crMult;
    uint8_t crLumaMult;
    uint16_t crOffset;
    bool overlap;                                   // overlap_flag
    bool clipToRestrictedRange;
};

// The quantizer steps of a block's coefficients (AV1 7.12.2), by plane.
struct Av1Dequantizer {
    uint16_t dc[3];
    uint16_t ac[3];
};

// The uncompressed header of a frame that is coded without reference to other frames, with the variables that the
// specification derives from it.
struct Av1FrameHeader {
    Av1FrameType frameType;
    bool showFrame;
    bool showableFrame;
    bool errorResilientMode;
    bool disableCdfUpdate;
    bool allowScreenContentTools;
    bool forceIntegerMv;
    uint32_t currentFrameId;
    bool frameSizeOverride;                         // frame_size_override_flag
    uint32_t orderHint;
    uint8_t primaryRefFrame;                        // always kAv1PrimaryRefNone, as the frame has no references
    uint8_t refreshFrameFlags;

    // The frame's extents (AV1 5.9.5 to 5.9.9). The frame is coded at frameWidth, and superres upscales it to
    // upscaledWidth.
    uint32_t frameWidth;
    uint32_t frameHeight;
    uint32_t upscaledWidth;
    uint32_t renderWidth;
    uint32_t renderHeight;
    bool useSuperres;
    uint8_t superresDenom;                          // SuperresDenom: kAv1SuperresNum without superres
    uint32_t miCols;
    uint32_t miRows;

    bool allowIntrabc;
    bool disableFrameEndUpdateCdf;
    Av1TileInfo tileInfo;
    Av1QuantizationParams quantization;
    Av1SegmentationParams segmentation;
    Av1DeltaParams delta;

    // Which segments code their blocks losslessly (LosslessArray), whether all do (CodedLossless), and whether the
    // frame is lossless after superres too (AllLossless).
    bool lossless[kAv1MaxSegments];
    bool codedLossless;
    bool allLossless;

    uint8_t segQmLevels[3][kAv1MaxSegments];        // SegQMLevel, by plane and segment, if usingQmatrix

    // The steps of each segment's quantizers at the frame's base quantizer index. A block whose quantizer index the
    // frame lets it change computes its own with av1Dequantizer.
    Av1Dequantizer dequantizers[kAv1MaxSegments];

    Av1LoopFilterParams loopFilter;
    Av1CdefParams cdef;
    Av1RestorationParams restoration;
    Av1TxMode txMode;
    bool reducedTxSet;
    Av1FilmGrainParams filmGrain;
};

// Reads uncompressed_header() (AV1 5.9.2) of a frame of `sequence` from `reader`, and leaves the reader after it. `obu`
// is the header of the OBU that holds it. Returns NotSupported for a frame that predicts from other frames or shows an
// earlier frame, and InvalidData for a header that breaks the specification or ends early.
PrStatus av1FrameHeaderRead(Av1BitReader& reader, const Av1SequenceHeader& sequence, const Av1ObuHeader& obu,
    Av1FrameHeader* out);

// Returns true if `segmentId` has the segmentation feature `feature` (AV1 5.11.14, seg_feature_active_idx).
inline bool av1SegmentFeatureActive(const Av1FrameHeader& header, uint32_t segmentId, uint32_t feature) {
    return header.segmentation.enabled && ((header.segmentation.featureMasks[segmentId] >> feature) & 1) != 0;
}

// Returns the quantizer index of a block of `segmentId` (AV1 7.12.2, get_qindex), where `currentQIndex` is the index
// that the block's superblock sets (CurrentQIndex). With `ignoreDeltaQ`, the index is the frame's.
uint32_t av1QIndex(const Av1FrameHeader& header, uint32_t segmentId, uint32_t currentQIndex, bool ignoreDeltaQ);

// Returns the steps of a block's DC and AC quantizers at `bitDepth` (AV1 7.12.2, dc_q and ac_q). `index` is clipped to
// the quantizer indices.
uint16_t av1DcQ(uint32_t bitDepth, int32_t index);
uint16_t av1AcQ(uint32_t bitDepth, int32_t index);

// Returns the quantizer steps of a block of `segmentId` whose superblock sets `currentQIndex` (AV1 7.12.2, get_dc_quant
// and get_ac_quant).
Av1Dequantizer av1Dequantizer(const Av1FrameHeader& header, uint32_t bitDepth, uint32_t segmentId,
    uint32_t currentQIndex);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

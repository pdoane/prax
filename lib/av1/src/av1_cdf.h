// AV1's CDFs (AV1 8.2.2, 8.3.2): the adaptive probabilities of a tile's symbols, which a tile of an intra frame starts
// from the specification's defaults.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The CDFs that the symbols of an intra frame's tiles read, named as the specification's Tile CDFs are, each in the
// layout of av1SymbolRead. Those of motion vectors are the ones of intra block copy's context (MV_INTRABC_CONTEXT), by
// component, and leave out the fractional and high precision bits, which an intra frame does not code. The coefficient
// CDFs are those of the frame's quantizer context (AV1 6.8.2, init_coeff_cdfs).
struct Av1Cdfs {
    uint16_t intraFrameYMode[kAv1IntraModeContexts][kAv1IntraModeContexts][kAv1IntraModes + 1];
    uint16_t uvModeCflNotAllowed[kAv1IntraModes][kAv1UvIntraModesCflNotAllowed + 1];
    uint16_t uvModeCflAllowed[kAv1IntraModes][kAv1UvIntraModesCflAllowed + 1];
    uint16_t angleDelta[kAv1DirectionalModes][(2 * kAv1MaxAngleDelta + 1) + 1];
    uint16_t intrabc[2 + 1];
    uint16_t partitionW8[kAv1PartitionContexts][5];
    uint16_t partitionW16[kAv1PartitionContexts][11];
    uint16_t partitionW32[kAv1PartitionContexts][11];
    uint16_t partitionW64[kAv1PartitionContexts][11];
    uint16_t partitionW128[kAv1PartitionContexts][9];
    uint16_t segmentId[kAv1SegmentIdContexts][kPrAv1MaxSegments + 1];
    uint16_t tx8x8[kAv1TxSizeContexts][kAv1MaxTxDepth + 1];
    uint16_t tx16x16[kAv1TxSizeContexts][kAv1MaxTxDepth + 2];
    uint16_t tx32x32[kAv1TxSizeContexts][kAv1MaxTxDepth + 2];
    uint16_t tx64x64[kAv1TxSizeContexts][kAv1MaxTxDepth + 2];
    uint16_t txfmSplit[kAv1TxfmPartitionContexts][3];
    uint16_t filterIntraMode[6];
    uint16_t filterIntra[kAv1BlockSizes][3];
    uint16_t skip[kAv1SkipContexts][3];
    uint16_t mvJoint[kAv1MvJoints + 1];
    uint16_t mvSign[2][3];
    uint16_t mvClass[2][kAv1MvClasses + 1];
    uint16_t mvClass0Bit[2][3];
    uint16_t mvBit[2][kAv1MvOffsetBits][3];
    uint16_t paletteYMode[kAv1PaletteBlockSizeContexts][kAv1PaletteYModeContexts][3];
    uint16_t paletteUvMode[kAv1PaletteUvModeContexts][3];
    uint16_t paletteYSize[kAv1PaletteBlockSizeContexts][kAv1PaletteSizes + 1];
    uint16_t paletteUvSize[kAv1PaletteBlockSizeContexts][kAv1PaletteSizes + 1];
    uint16_t paletteSize2YColor[kAv1PaletteColorContexts][3];
    uint16_t paletteSize3YColor[kAv1PaletteColorContexts][4];
    uint16_t paletteSize4YColor[kAv1PaletteColorContexts][5];
    uint16_t paletteSize5YColor[kAv1PaletteColorContexts][6];
    uint16_t paletteSize6YColor[kAv1PaletteColorContexts][7];
    uint16_t paletteSize7YColor[kAv1PaletteColorContexts][8];
    uint16_t paletteSize8YColor[kAv1PaletteColorContexts][9];
    uint16_t paletteSize2UvColor[kAv1PaletteColorContexts][3];
    uint16_t paletteSize3UvColor[kAv1PaletteColorContexts][4];
    uint16_t paletteSize4UvColor[kAv1PaletteColorContexts][5];
    uint16_t paletteSize5UvColor[kAv1PaletteColorContexts][6];
    uint16_t paletteSize6UvColor[kAv1PaletteColorContexts][7];
    uint16_t paletteSize7UvColor[kAv1PaletteColorContexts][8];
    uint16_t paletteSize8UvColor[kAv1PaletteColorContexts][9];
    uint16_t deltaQ[kAv1DeltaQSmall + 2];
    uint16_t deltaLf[kAv1DeltaLfSmall + 2];
    uint16_t deltaLfMulti[kAv1FrameLfCount][kAv1DeltaLfSmall + 2];
    uint16_t intraTxTypeSet1[2][kAv1IntraModes][8];
    uint16_t intraTxTypeSet2[3][kAv1IntraModes][6];
    uint16_t interTxTypeSet1[2][17];
    uint16_t interTxTypeSet2[13];
    uint16_t interTxTypeSet3[4][3];
    uint16_t cflSign[kAv1CflJointSigns + 1];
    uint16_t cflAlpha[kAv1CflAlphaContexts][kAv1CflAlphabetSize + 1];
    uint16_t useWiener[2 + 1];
    uint16_t useSgrproj[2 + 1];
    uint16_t restorationType[PrAv1RestorationType_Switchable + 1];

    uint16_t txbSkip[kAv1TxSizes][kAv1TxbSkipContexts][3];
    uint16_t eobPt16[kAv1PlaneTypes][2][6];
    uint16_t eobPt32[kAv1PlaneTypes][2][7];
    uint16_t eobPt64[kAv1PlaneTypes][2][8];
    uint16_t eobPt128[kAv1PlaneTypes][2][9];
    uint16_t eobPt256[kAv1PlaneTypes][2][10];
    uint16_t eobPt512[kAv1PlaneTypes][11];
    uint16_t eobPt1024[kAv1PlaneTypes][12];
    uint16_t eobExtra[kAv1TxSizes][kAv1PlaneTypes][kAv1EobCoefContexts][3];
    uint16_t dcSign[kAv1PlaneTypes][kAv1DcSignContexts][3];
    uint16_t coeffBaseEob[kAv1TxSizes][kAv1PlaneTypes][kAv1SigCoefContextsEob][4];
    uint16_t coeffBase[kAv1TxSizes][kAv1PlaneTypes][kAv1SigCoefContexts][5];
    uint16_t coeffBr[kAv1TxSizes][kAv1PlaneTypes][kAv1LevelContexts][kAv1BrCdfSize + 1];
};

// Sets `cdfs` to the defaults of a frame whose base_q_idx is `baseQIdx` (AV1 6.8.2, init_non_coeff_cdfs and
// init_coeff_cdfs).
void av1CdfsInit(Av1Cdfs& cdfs, uint32_t baseQIdx);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

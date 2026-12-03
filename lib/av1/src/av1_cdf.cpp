// AV1's CDFs.

#include "av1/src/av1_cdf.h"

#include "pr/mem.h"

namespace pr_impl {

namespace {

// Copies the default CDFs `source` to `destination`, an array of the same shape.
template <typename T>
void copy(T& destination, const T& source) {
    prMemCopy(&destination, &source, sizeof(T));
}

// Copies the default CDF `source` to each of the `N` CDFs of `destination`.
template <typename T, size_t N>
void copyEach(T (&destination)[N], const T& source) {
    for (size_t i = 0; i < N; ++i)
        prMemCopy(&destination[i], &source, sizeof(T));
}

// Returns the quantizer context of the coefficient CDFs for `baseQIdx` (AV1 6.8.2, init_coeff_cdfs).
uint32_t coefficientContext(uint32_t baseQIdx) {
    if (baseQIdx <= 20)
        return 0;
    if (baseQIdx <= 60)
        return 1;
    if (baseQIdx <= 120)
        return 2;
    return 3;
}

} // namespace

void av1CdfsInit(Av1Cdfs& cdfs, uint32_t baseQIdx) {
    copy(cdfs.intraFrameYMode, kAv1DefaultIntraFrameYModeCdf);
    copy(cdfs.uvModeCflNotAllowed, kAv1DefaultUvModeCflNotAllowedCdf);
    copy(cdfs.uvModeCflAllowed, kAv1DefaultUvModeCflAllowedCdf);
    copy(cdfs.angleDelta, kAv1DefaultAngleDeltaCdf);
    copy(cdfs.intrabc, kAv1DefaultIntrabcCdf);
    copy(cdfs.partitionW8, kAv1DefaultPartitionW8Cdf);
    copy(cdfs.partitionW16, kAv1DefaultPartitionW16Cdf);
    copy(cdfs.partitionW32, kAv1DefaultPartitionW32Cdf);
    copy(cdfs.partitionW64, kAv1DefaultPartitionW64Cdf);
    copy(cdfs.partitionW128, kAv1DefaultPartitionW128Cdf);
    copy(cdfs.segmentId, kAv1DefaultSegmentIdCdf);
    copy(cdfs.tx8x8, kAv1DefaultTx8x8Cdf);
    copy(cdfs.tx16x16, kAv1DefaultTx16x16Cdf);
    copy(cdfs.tx32x32, kAv1DefaultTx32x32Cdf);
    copy(cdfs.tx64x64, kAv1DefaultTx64x64Cdf);
    copy(cdfs.txfmSplit, kAv1DefaultTxfmSplitCdf);
    copy(cdfs.filterIntraMode, kAv1DefaultFilterIntraModeCdf);
    copy(cdfs.filterIntra, kAv1DefaultFilterIntraCdf);
    copy(cdfs.skip, kAv1DefaultSkipCdf);
    copy(cdfs.mvJoint, kAv1DefaultMvJointCdf);
    copyEach(cdfs.mvSign, kAv1DefaultMvSignCdf);
    copy(cdfs.mvClass, kAv1DefaultMvClassCdf);
    copyEach(cdfs.mvClass0Bit, kAv1DefaultMvClass0BitCdf);
    copyEach(cdfs.mvBit, kAv1DefaultMvBitCdf);
    copy(cdfs.paletteYMode, kAv1DefaultPaletteYModeCdf);
    copy(cdfs.paletteUvMode, kAv1DefaultPaletteUvModeCdf);
    copy(cdfs.paletteYSize, kAv1DefaultPaletteYSizeCdf);
    copy(cdfs.paletteUvSize, kAv1DefaultPaletteUvSizeCdf);
    copy(cdfs.paletteSize2YColor, kAv1DefaultPaletteSize2YColorCdf);
    copy(cdfs.paletteSize3YColor, kAv1DefaultPaletteSize3YColorCdf);
    copy(cdfs.paletteSize4YColor, kAv1DefaultPaletteSize4YColorCdf);
    copy(cdfs.paletteSize5YColor, kAv1DefaultPaletteSize5YColorCdf);
    copy(cdfs.paletteSize6YColor, kAv1DefaultPaletteSize6YColorCdf);
    copy(cdfs.paletteSize7YColor, kAv1DefaultPaletteSize7YColorCdf);
    copy(cdfs.paletteSize8YColor, kAv1DefaultPaletteSize8YColorCdf);
    copy(cdfs.paletteSize2UvColor, kAv1DefaultPaletteSize2UvColorCdf);
    copy(cdfs.paletteSize3UvColor, kAv1DefaultPaletteSize3UvColorCdf);
    copy(cdfs.paletteSize4UvColor, kAv1DefaultPaletteSize4UvColorCdf);
    copy(cdfs.paletteSize5UvColor, kAv1DefaultPaletteSize5UvColorCdf);
    copy(cdfs.paletteSize6UvColor, kAv1DefaultPaletteSize6UvColorCdf);
    copy(cdfs.paletteSize7UvColor, kAv1DefaultPaletteSize7UvColorCdf);
    copy(cdfs.paletteSize8UvColor, kAv1DefaultPaletteSize8UvColorCdf);
    copy(cdfs.deltaQ, kAv1DefaultDeltaQCdf);
    copy(cdfs.deltaLf, kAv1DefaultDeltaLfCdf);
    copyEach(cdfs.deltaLfMulti, kAv1DefaultDeltaLfCdf);
    copy(cdfs.intraTxTypeSet1, kAv1DefaultIntraTxTypeSet1Cdf);
    copy(cdfs.intraTxTypeSet2, kAv1DefaultIntraTxTypeSet2Cdf);
    copy(cdfs.interTxTypeSet1, kAv1DefaultInterTxTypeSet1Cdf);
    copy(cdfs.interTxTypeSet2, kAv1DefaultInterTxTypeSet2Cdf);
    copy(cdfs.interTxTypeSet3, kAv1DefaultInterTxTypeSet3Cdf);
    copy(cdfs.cflSign, kAv1DefaultCflSignCdf);
    copy(cdfs.cflAlpha, kAv1DefaultCflAlphaCdf);
    copy(cdfs.useWiener, kAv1DefaultUseWienerCdf);
    copy(cdfs.useSgrproj, kAv1DefaultUseSgrprojCdf);
    copy(cdfs.restorationType, kAv1DefaultRestorationTypeCdf);

    const uint32_t q = coefficientContext(baseQIdx);
    copy(cdfs.txbSkip, kAv1DefaultTxbSkipCdf[q]);
    copy(cdfs.eobPt16, kAv1DefaultEobPt16Cdf[q]);
    copy(cdfs.eobPt32, kAv1DefaultEobPt32Cdf[q]);
    copy(cdfs.eobPt64, kAv1DefaultEobPt64Cdf[q]);
    copy(cdfs.eobPt128, kAv1DefaultEobPt128Cdf[q]);
    copy(cdfs.eobPt256, kAv1DefaultEobPt256Cdf[q]);
    copy(cdfs.eobPt512, kAv1DefaultEobPt512Cdf[q]);
    copy(cdfs.eobPt1024, kAv1DefaultEobPt1024Cdf[q]);
    copy(cdfs.eobExtra, kAv1DefaultEobExtraCdf[q]);
    copy(cdfs.dcSign, kAv1DefaultDcSignCdf[q]);
    copy(cdfs.coeffBaseEob, kAv1DefaultCoeffBaseEobCdf[q]);
    copy(cdfs.coeffBase, kAv1DefaultCoeffBaseCdf[q]);
    copy(cdfs.coeffBr, kAv1DefaultCoeffBrCdf[q]);
}

} // namespace pr_impl

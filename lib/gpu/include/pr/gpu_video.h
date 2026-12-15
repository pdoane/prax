// Video decoding on a device whose API decodes video: Direct3D 12 Video and Vulkan Video.
//
// As those APIs do, a device decodes one picture at a time from the syntax that the caller parsed: the parameter sets,
// the picture's own values, and the reference pictures that it predicts from, each in the slot of the decoded picture
// buffer that holds it. The caller keeps the buffer's state, which slot holds which reference picture, and the device
// keeps the pictures. The structures of a codec follow Vulkan's std structures of the codec
// (vulkan_video_codec_h264std.h, vulkan_video_codec_h265std.h, vulkan_video_codec_av1std.h), which hold its syntax
// elements as the codec's standard names them; Direct3D 12 takes the same values in its DXVA structures. Each decoded
// picture is a texture of a planar format of its own, which shaders sample as they sample any planar texture
// (prGpuTexturePlane).

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/gpu.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// H.264 (itu-t-h264)
//
// The structures hold the syntax elements with their offsets and their `_minus1` and `_plus1` resolved. Pictures are
// frames: fields are not decoded.

// The most reference frames of a sequence (max_num_ref_frames).
enum { kPrGpuH264MaxReferences = 16 };

// The scaling lists of a parameter set: six 4x4 lists and six 8x8 lists, of which a 4:2:0 or 4:2:2 picture reads the
// first two, in the order of the syntax: Intra Y, Intra Cb, Intra Cr, Inter Y, Inter Cb and Inter Cr for 4x4, and Intra
// Y, Inter Y, Intra Cb, Inter Cb, Intra Cr and Inter Cr for 8x8. Each list's values are in the zig-zag order of the
// syntax.
typedef struct PrGpuH264ScalingLists {
    uint8_t list4x4[6][16];
    uint8_t list8x8[6][64];
} PrGpuH264ScalingLists;

// The video usability information of a sequence parameter set (itu-t-h264 E.1.1) that a decoder reads: the picture's
// shape, color and timing, and how many pictures the decoding holds back. Its fields are ordered by size, so that it
// has no padding: decoders compare parameter sets as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH264Vui {
    uint32_t numUnitsInTick;
    uint32_t timeScale;
    uint16_t sarWidth;
    uint16_t sarHeight;
    uint8_t aspectRatioIdc;
    uint8_t videoFormat;
    uint8_t colourPrimaries;
    uint8_t transferCharacteristics;
    uint8_t matrixCoefficients;
    uint8_t chromaSampleLocTypeTopField;
    uint8_t chromaSampleLocTypeBottomField;
    uint8_t maxNumReorderFrames;        // when `bitstreamRestriction`
    uint8_t maxDecFrameBuffering;       // when `bitstreamRestriction`
    bool aspectRatioInfoPresent;
    bool overscanInfoPresent;
    bool overscanAppropriate;
    bool videoSignalTypePresent;
    bool videoFullRange;
    bool colourDescriptionPresent;
    bool chromaLocInfoPresent;
    bool timingInfoPresent;
    bool fixedFrameRate;
    bool nalHrdParametersPresent;
    bool vclHrdParametersPresent;
    bool picStructPresent;
    bool bitstreamRestriction;
    PR_PAD(2, 2)
} PrGpuH264Vui;
PR_NO_PADDING_END

// A sequence parameter set (seq_parameter_set_data). Its fields are ordered by size, so that it has no padding.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH264Sps {
    PrGpuH264Vui vui;
    int32_t offsetForNonRefPic;         // when picOrderCntType is 1, as are the other offsets
    int32_t offsetForTopToBottomField;
    int32_t offsetForRefFrame[255];
    uint32_t frameCropLeftOffset;       // in the units that the syntax counts in (itu-t-h264 7.4.2.1.1)
    uint32_t frameCropRightOffset;
    uint32_t frameCropTopOffset;
    uint32_t frameCropBottomOffset;
    uint16_t picWidthInMbs;
    uint16_t picHeightInMapUnits;
    uint16_t scalingListPresent;        // seq_scaling_list_present_flag of list i in bit i
    uint16_t scalingListDefault;        // the lists whose syntax gives the defaults (UseDefaultScalingMatrix)
    PrGpuH264ScalingLists scalingLists; // the lists as coded, which are those present and not default
    uint8_t profileIdc;
    uint8_t constraintFlags;            // constraint_set0_flag in the high bit through constraint_set5_flag
    uint8_t levelIdc;
    uint8_t id;                         // seq_parameter_set_id
    uint8_t chromaFormatIdc;            // 0 for monochrome, 1 for 4:2:0, 2 for 4:2:2 and 3 for 4:4:4
    uint8_t bitDepthLuma;
    uint8_t bitDepthChroma;
    uint8_t log2MaxFrameNum;
    uint8_t picOrderCntType;
    uint8_t log2MaxPicOrderCntLsb;      // when picOrderCntType is 0
    uint8_t numRefFramesInPicOrderCntCycle;
    uint8_t maxNumRefFrames;
    bool separateColourPlane;
    bool qpprimeYZeroTransformBypass;
    bool scalingMatrixPresent;
    bool deltaPicOrderAlwaysZero;       // when picOrderCntType is 1
    bool gapsInFrameNumAllowed;
    bool frameMbsOnly;
    bool mbAdaptiveFrameField;
    bool direct8x8Inference;
    bool frameCropping;
    bool vuiParametersPresent;
    PR_PAD(2, 2)
} PrGpuH264Sps;
PR_NO_PADDING_END

// A picture parameter set (pic_parameter_set_rbsp). Its fields are ordered by size, so that it has no padding.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH264Pps {
    uint16_t scalingListPresent;        // as PrGpuH264Sps::scalingListPresent
    uint16_t scalingListDefault;
    PrGpuH264ScalingLists scalingLists;
    uint8_t id;                         // pic_parameter_set_id
    uint8_t spsId;
    uint8_t numRefIdxL0DefaultActive;
    uint8_t numRefIdxL1DefaultActive;
    uint8_t weightedBipredIdc;
    int8_t picInitQpMinus26;
    int8_t picInitQsMinus26;
    int8_t chromaQpIndexOffset;
    int8_t secondChromaQpIndexOffset;   // chroma_qp_index_offset where the syntax has none
    bool entropyCodingMode;             // CABAC
    bool bottomFieldPicOrderInFramePresent;
    bool weightedPred;
    bool deblockingFilterControlPresent;
    bool constrainedIntraPred;
    bool redundantPicCntPresent;
    bool transform8x8Mode;
    bool scalingMatrixPresent;
    PR_PAD(1, 1)
} PrGpuH264Pps;
PR_NO_PADDING_END

// Writes to `out` the scaling lists that a picture of `sps` and `pps` decodes with, by the fall-back rules (itu-t-h264
// 7.4.2.1.1, 7.4.2.2): flat without matrices, and each list that a set leaves out from the list before it, the default
// list, or the sequence's.
void prGpuH264ScalingListsResolve(const PrGpuH264Sps* sps, const PrGpuH264Pps* pps, PrGpuH264ScalingLists* out);

// The slot of a reference picture that a gap in frame_num left out, which holds no picture (itu-t-h264 8.2.5.2).
enum { kPrGpuH264NoSlot = 0xff };

// A reference picture of the decoded picture buffer.
typedef struct PrGpuH264Reference {
    uint8_t slot;                       // kPrGpuH264NoSlot for a picture that does not exist
    bool longTerm;
    bool nonExisting;
    uint32_t frameNum;                  // FrameNum of a short-term picture, and LongTermFrameIdx of a long-term one
    int32_t topFieldOrderCnt;
    int32_t bottomFieldOrderCnt;
} PrGpuH264Reference;

// A picture to decode: its parameter sets, its own values, the reference pictures of the buffer, and its slices.
typedef struct PrGpuH264Picture {
    const PrGpuH264Sps* sps;
    const PrGpuH264Pps* pps;
    bool idr;
    bool intra;                         // its slices are I or SI slices
    bool reference;                     // nal_ref_idc is nonzero: its slot holds it after its decoding
    bool longTerm;                      // its own marking makes it a long-term reference picture
    uint32_t frameNum;
    uint32_t idrPicId;
    int32_t topFieldOrderCnt;
    int32_t bottomFieldOrderCnt;
    uint8_t slot;                       // that the picture decodes into, which no reference picture holds
    uint32_t referenceCount;
    PrGpuH264Reference references[kPrGpuH264MaxReferences];

    // The picture's slices: their NAL units, each after a start code of three bytes, and the offsets of the start
    // codes.
    PrByteView bitstream;
    const uint32_t* sliceOffsets;
    uint32_t sliceCount;
} PrGpuH264Picture;

// ---------------------------------------------------------------------------------------------------------------------
// H.265 (itu-t-h265)
//
// The structures hold the syntax elements with their offsets and their `_minus1` and `_plus1` resolved, and the values
// that the decoding derives from them where a decoder takes those. Pictures are frames of one layer: fields and the
// layers of the multilayer extensions are not decoded.

// The limits of the syntax that the structures hold.
enum {
    kPrGpuH265MaxSubLayers = 7,
    kPrGpuH265MaxShortTermRefPicSets = 64,  // num_short_term_ref_pic_sets
    kPrGpuH265MaxLongTermRefPicsSps = 32,   // num_long_term_ref_pics_sps
    kPrGpuH265MaxDpbSize = 16,
    kPrGpuH265MaxReferences = 15,           // the reference pictures of a picture, which is in the buffer too
    kPrGpuH265MaxTileColumns = 20,
    kPrGpuH265MaxTileRows = 22,
};

// The scaling lists of a parameter set, as the decoding takes them: each list's values in the up-right diagonal order
// of the syntax, with the lists that the syntax predicts resolved, and the defaults where it gives them (itu-t-h265
// 7.3.4, 7.4.5). The 32x32 lists are those of matrixId 0 and 3, intra and inter luma, as 4:2:0 has them.
typedef struct PrGpuH265ScalingLists {
    uint8_t list4x4[6][16];
    uint8_t list8x8[6][64];
    uint8_t list16x16[6][64];
    uint8_t list32x32[2][64];
    uint8_t dc16x16[6];                 // scaling_list_dc_coef_minus8 + 8, or 16
    uint8_t dc32x32[2];
} PrGpuH265ScalingLists;

// The general profile, tier and level of profile_tier_level (itu-t-h265 7.3.3).
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265ProfileTierLevel {
    uint32_t generalProfileCompatibility;   // general_profile_compatibility_flag[j] in bit j
    uint8_t generalProfileSpace;
    uint8_t generalProfileIdc;
    uint8_t generalLevelIdc;            // 30 times the level
    bool generalTier;                   // the high tier
    bool generalProgressiveSource;
    bool generalInterlacedSource;
    bool generalNonPackedConstraint;
    bool generalFrameOnlyConstraint;
} PrGpuH265ProfileTierLevel;
PR_NO_PADDING_END

// The buffering of each sub-layer, by HighestTid (sps_max_dec_pic_buffering_minus1 and its kin). A sub-layer that the
// syntax leaves out has the values of the highest.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265DecPicBufMgr {
    uint32_t maxLatencyIncreasePlus1[kPrGpuH265MaxSubLayers];
    uint8_t maxDecPicBuffering[kPrGpuH265MaxSubLayers];
    uint8_t maxNumReorderPics[kPrGpuH265MaxSubLayers];
    PR_PAD(2, 2)
} PrGpuH265DecPicBufMgr;
PR_NO_PADDING_END

// A video parameter set (video_parameter_set_rbsp), of what a decoder of the base layer reads.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265Vps {
    PrGpuH265DecPicBufMgr decPicBufMgr;
    PrGpuH265ProfileTierLevel profileTierLevel;
    uint32_t numUnitsInTick;            // when `timingInfoPresent`
    uint32_t timeScale;
    uint32_t numTicksPocDiffOne;        // when `pocProportionalToTiming`
    uint8_t id;                         // vps_video_parameter_set_id
    uint8_t maxSubLayers;
    bool temporalIdNesting;
    bool subLayerOrderingInfoPresent;
    bool timingInfoPresent;
    bool pocProportionalToTiming;
    PR_PAD(2, 2)
} PrGpuH265Vps;
PR_NO_PADDING_END

// The video usability information of a sequence parameter set (itu-t-h265 E.2.1) that a decoder reads: the picture's
// shape, color, window and timing. The hypothetical reference decoder is read past.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265Vui {
    uint32_t defDispWinLeftOffset;      // in the units of the chroma format, as the conformance window's are
    uint32_t defDispWinRightOffset;
    uint32_t defDispWinTopOffset;
    uint32_t defDispWinBottomOffset;
    uint32_t numUnitsInTick;
    uint32_t timeScale;
    uint32_t numTicksPocDiffOne;
    uint16_t sarWidth;
    uint16_t sarHeight;
    uint16_t minSpatialSegmentationIdc;
    uint8_t aspectRatioIdc;
    uint8_t videoFormat;
    uint8_t colourPrimaries;
    uint8_t transferCharacteristics;
    uint8_t matrixCoeffs;
    uint8_t chromaSampleLocTypeTopField;
    uint8_t chromaSampleLocTypeBottomField;
    uint8_t maxBytesPerPicDenom;
    uint8_t maxBitsPerMinCuDenom;
    uint8_t log2MaxMvLengthHorizontal;
    uint8_t log2MaxMvLengthVertical;
    bool aspectRatioInfoPresent;
    bool overscanInfoPresent;
    bool overscanAppropriate;
    bool videoSignalTypePresent;
    bool videoFullRange;
    bool colourDescriptionPresent;
    bool chromaLocInfoPresent;
    bool neutralChromaIndication;
    bool fieldSeq;
    bool frameFieldInfoPresent;
    bool defaultDisplayWindow;
    bool timingInfoPresent;
    bool pocProportionalToTiming;
    bool hrdParametersPresent;
    bool bitstreamRestriction;
    bool tilesFixedStructure;
    bool motionVectorsOverPicBoundaries;
    bool restrictedRefPicLists;
    PR_PAD(1, 1)
} PrGpuH265Vui;
PR_NO_PADDING_END

// A short-term reference picture set (st_ref_pic_set, itu-t-h265 7.3.7, 7.4.8): its syntax, which a decoder that parses
// slice headers reads, and the pictures that it derives, relative to the picture that decodes with it.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265ShortTermRefPicSet {
    // The syntax of a set that the set before it predicts (inter_ref_pic_set_prediction_flag).
    uint32_t deltaIdx;                  // of a set of a slice header: the set it predicts from, counted back
    uint32_t useDelta;                  // use_delta_flag[j] in bit j
    uint32_t usedByCurrPic;             // used_by_curr_pic_flag[j] in bit j
    uint16_t absDeltaRps;

    // The derived sets: the pictures before the picture that decodes (S0), nearest first, and those after it (S1), as
    // differences of picture order count, and whether the picture predicts from each.
    int16_t deltaPocS0[kPrGpuH265MaxDpbSize];
    int16_t deltaPocS1[kPrGpuH265MaxDpbSize];
    uint16_t usedByCurrPicS0;           // UsedByCurrPicS0[i] in bit i
    uint16_t usedByCurrPicS1;
    uint8_t numNegativePics;
    uint8_t numPositivePics;
    bool interRefPicSetPrediction;
    bool deltaRpsSign;
    PR_PAD(2, 2)
} PrGpuH265ShortTermRefPicSet;
PR_NO_PADDING_END

// A sequence parameter set (seq_parameter_set_rbsp). Its fields are ordered by size, so that it has no padding:
// decoders compare parameter sets as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265Sps {
    PrGpuH265ShortTermRefPicSet shortTermRefPicSets[kPrGpuH265MaxShortTermRefPicSets];
    PrGpuH265ScalingLists scalingLists; // when `scalingListEnabled`: as coded, or the defaults
    PrGpuH265Vui vui;
    PrGpuH265DecPicBufMgr decPicBufMgr;
    PrGpuH265ProfileTierLevel profileTierLevel;
    uint32_t ltRefPicPocLsbSps[kPrGpuH265MaxLongTermRefPicsSps];
    uint32_t usedByCurrPicLtSps;        // used_by_curr_pic_lt_sps_flag[i] in bit i
    uint32_t picWidthInLumaSamples;
    uint32_t picHeightInLumaSamples;
    uint32_t confWinLeftOffset;         // in the units of the chroma format, as the syntax counts them
    uint32_t confWinRightOffset;
    uint32_t confWinTopOffset;
    uint32_t confWinBottomOffset;
    uint8_t vpsId;                      // sps_video_parameter_set_id
    uint8_t maxSubLayers;
    uint8_t id;                         // sps_seq_parameter_set_id
    uint8_t chromaFormatIdc;
    uint8_t bitDepthLuma;
    uint8_t bitDepthChroma;
    uint8_t log2MaxPicOrderCntLsb;
    uint8_t log2MinLumaCodingBlockSize;
    uint8_t log2DiffMaxMinLumaCodingBlockSize;
    uint8_t log2MinLumaTransformBlockSize;
    uint8_t log2DiffMaxMinLumaTransformBlockSize;
    uint8_t maxTransformHierarchyDepthInter;
    uint8_t maxTransformHierarchyDepthIntra;
    uint8_t numShortTermRefPicSets;
    uint8_t numLongTermRefPicsSps;
    uint8_t pcmSampleBitDepthLuma;      // when `pcmEnabled`, as are the other sizes of PCM
    uint8_t pcmSampleBitDepthChroma;
    uint8_t log2MinPcmLumaCodingBlockSize;
    uint8_t log2DiffMaxMinPcmLumaCodingBlockSize;
    bool temporalIdNesting;
    bool separateColourPlane;
    bool conformanceWindow;
    bool subLayerOrderingInfoPresent;
    bool scalingListEnabled;
    bool scalingListDataPresent;        // sps_scaling_list_data_present_flag
    bool ampEnabled;
    bool sampleAdaptiveOffsetEnabled;
    bool pcmEnabled;
    bool pcmLoopFilterDisabled;
    bool longTermRefPicsPresent;
    bool temporalMvpEnabled;
    bool strongIntraSmoothingEnabled;
    bool vuiParametersPresent;
    bool extensionPresent;
    bool rangeExtension;                // sps_range_extension_flag, and the flags of the extension
    bool transformSkipRotationEnabled;
    bool transformSkipContextEnabled;
    bool implicitRdpcmEnabled;
    bool explicitRdpcmEnabled;
    bool extendedPrecisionProcessing;
    bool intraSmoothingDisabled;
    bool highPrecisionOffsetsEnabled;
    bool persistentRiceAdaptationEnabled;
    bool cabacBypassAlignmentEnabled;
} PrGpuH265Sps;
PR_NO_PADDING_END

// A picture parameter set (pic_parameter_set_rbsp). Its fields are ordered by size, so that it has no padding.
PR_NO_PADDING_BEGIN
typedef struct PrGpuH265Pps {
    PrGpuH265ScalingLists scalingLists;             // when `scalingListDataPresent`
    uint16_t columnWidth[kPrGpuH265MaxTileColumns]; // in coding tree blocks, when not `uniformSpacing`
    uint16_t rowHeight[kPrGpuH265MaxTileRows];
    uint8_t id;                         // pps_pic_parameter_set_id
    uint8_t spsId;
    uint8_t numExtraSliceHeaderBits;
    uint8_t numRefIdxL0DefaultActive;
    uint8_t numRefIdxL1DefaultActive;
    int8_t initQpMinus26;
    uint8_t diffCuQpDeltaDepth;
    int8_t cbQpOffset;                  // pps_cb_qp_offset
    int8_t crQpOffset;
    int8_t betaOffsetDiv2;              // pps_beta_offset_div2
    int8_t tcOffsetDiv2;
    uint8_t log2ParallelMergeLevel;
    uint8_t numTileColumns;
    uint8_t numTileRows;
    uint8_t log2MaxTransformSkipBlockSize; // of the range extension, as are the fields after it
    uint8_t diffCuChromaQpOffsetDepth;
    uint8_t chromaQpOffsetListLen;
    int8_t cbQpOffsetList[6];
    int8_t crQpOffsetList[6];
    uint8_t log2SaoOffsetScaleLuma;
    uint8_t log2SaoOffsetScaleChroma;
    bool dependentSliceSegmentsEnabled;
    bool outputFlagPresent;
    bool signDataHidingEnabled;
    bool cabacInitPresent;
    bool constrainedIntraPred;
    bool transformSkipEnabled;
    bool cuQpDeltaEnabled;
    bool sliceChromaQpOffsetsPresent;
    bool weightedPred;
    bool weightedBipred;
    bool transquantBypassEnabled;
    bool tilesEnabled;
    bool entropyCodingSyncEnabled;
    bool uniformSpacing;
    bool loopFilterAcrossTilesEnabled;
    bool loopFilterAcrossSlicesEnabled;
    bool deblockingFilterControlPresent;
    bool deblockingFilterOverrideEnabled;
    bool deblockingFilterDisabled;      // pps_deblocking_filter_disabled_flag
    bool scalingListDataPresent;        // pps_scaling_list_data_present_flag
    bool listsModificationPresent;
    bool sliceSegmentHeaderExtensionPresent;
    bool extensionPresent;
    bool rangeExtension;                // pps_range_extension_flag
    bool crossComponentPredictionEnabled;
    bool chromaQpOffsetListEnabled;
    PR_PAD(1, 1)
} PrGpuH265Pps;
PR_NO_PADDING_END

// A reference picture of the decoded picture buffer.
typedef struct PrGpuH265Reference {
    uint8_t slot;
    bool longTerm;
    int32_t picOrderCnt;                // PicOrderCntVal
} PrGpuH265Reference;

// An entry of a reference picture set of a picture that names no reference picture.
enum { kPrGpuH265NoReference = 0xff };

// A picture to decode: its parameter sets, its own values, the reference pictures of the buffer, and its slice
// segments.
typedef struct PrGpuH265Picture {
    const PrGpuH265Vps* vps;
    const PrGpuH265Sps* sps;
    const PrGpuH265Pps* pps;
    bool irap;                                    // IrapPicFlag
    bool idr;                                     // IdrPicFlag
    bool intra;                                   // its slices are I slices
    bool shortTermRefPicSetSps;                   // short_term_ref_pic_set_sps_flag of its slices
    int32_t picOrderCnt;                          // PicOrderCntVal
    uint16_t numBitsForShortTermRefPicSetInSlice; // of the st_ref_pic_set() of its slice headers, without emulation
                                                  // prevention bytes
    uint8_t numDeltaPocsOfRefRpsIdx;              // NumDeltaPocs[RefRpsIdx] of a set of its slice headers that a set
                                                  // predicts
    uint8_t slot;                                 // that the picture decodes into, which no reference picture holds

    // The pictures of the buffer that the picture or the pictures after it predict from: its reference picture set.
    // RefPicSetStCurrBefore, RefPicSetStCurrAfter and RefPicSetLtCurr, the pictures that it predicts from, are indices
    // into `references`, and kPrGpuH265NoReference past their ends.
    uint32_t referenceCount;
    PrGpuH265Reference references[kPrGpuH265MaxReferences];
    uint8_t stCurrBefore[8];
    uint8_t stCurrAfter[8];
    uint8_t ltCurr[8];

    // The picture's slice segments: their NAL units, each after a start code of three bytes, and the offsets of the
    // start codes.
    PrByteView bitstream;
    const uint32_t* sliceOffsets;
    uint32_t sliceCount;
} PrGpuH265Picture;

// ---------------------------------------------------------------------------------------------------------------------
// AV1 (the AV1 Bitstream & Decoding Process Specification)
//
// The structures hold the syntax elements with their `_minus1` and `_plus1` resolved, and the variables that the
// decoding derives from them where a decoder takes those. A frame's reference frames are by AV1's slots of reference
// frames (ref_frame_idx), each in the slot of the decoded picture buffer that holds its frame. Frames that show an
// existing frame are not decoded: the caller shows the picture that it has.

// The limits of the syntax that the structures hold.
enum {
    kPrGpuAv1RefsPerFrame = 7,          // LAST_FRAME to ALTREF_FRAME
    kPrGpuAv1NumRefFrames = 8,          // AV1's slots of reference frames
    kPrGpuAv1TotalRefsPerFrame = 8,     // INTRA_FRAME and the references, which arrays by RefFrame are indexed by
    kPrGpuAv1MaxSegments = 8,
    kPrGpuAv1SegLvlMax = 8,
    kPrGpuAv1MaxTileCols = 64,
    kPrGpuAv1MaxTileRows = 64,
};

// The slot of the buffer of an AV1 slot that holds no frame.
enum { kPrGpuAv1NoSlot = 0xff };

// A sequence header (AV1 5.5), with its color config and timing info. Its fields are ordered by size, so that it has no
// padding: decoders compare sequence headers as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrGpuAv1SequenceHeader {
    uint32_t maxFrameWidth;             // max_frame_width_minus_1 + 1
    uint32_t maxFrameHeight;
    uint32_t numUnitsInDisplayTick;     // when `timingInfoPresent`, as is the time scale
    uint32_t timeScale;
    uint32_t numTicksPerPicture;        // num_ticks_per_picture_minus_1 + 1, when `equalPictureInterval`
    uint8_t profile;                    // seq_profile
    uint8_t frameWidthBits;             // frame_width_bits_minus_1 + 1
    uint8_t frameHeightBits;
    uint8_t deltaFrameIdLength;         // delta_frame_id_length_minus_2 + 2, when `frameIdNumbersPresent`
    uint8_t frameIdLength;              // idLen: the bits of a frame ID, when `frameIdNumbersPresent`
    uint8_t orderHintBits;              // OrderHintBits: zero without order hints
    uint8_t forceScreenContentTools;    // seq_force_screen_content_tools: 0, 1, or 2 where each frame chooses
    uint8_t forceIntegerMv;             // seq_force_integer_mv: 0, 1, or 2 where each frame chooses
    uint8_t bitDepth;                   // BitDepth: 8, 10 or 12
    uint8_t subsamplingX;
    uint8_t subsamplingY;
    uint8_t colorPrimaries;             // the code points of Rec. ITU-T H.273
    uint8_t transferCharacteristics;
    uint8_t matrixCoefficients;
    uint8_t chromaSamplePosition;
    bool stillPicture;
    bool reducedStillPictureHeader;
    bool timingInfoPresent;
    bool equalPictureInterval;
    bool initialDisplayDelayPresent;
    bool frameIdNumbersPresent;
    bool use128x128Superblock;
    bool enableFilterIntra;
    bool enableIntraEdgeFilter;
    bool enableInterintraCompound;
    bool enableMaskedCompound;
    bool enableWarpedMotion;
    bool enableDualFilter;
    bool enableOrderHint;
    bool enableJntComp;
    bool enableRefFrameMvs;
    bool enableSuperres;
    bool enableCdef;
    bool enableRestoration;
    bool filmGrainParamsPresent;
    bool monoChrome;
    bool colorDescriptionPresent;
    bool colorRange;                    // full range
    bool separateUvDeltaQ;
    PR_PAD(1, 1)
} PrGpuAv1SequenceHeader;
PR_NO_PADDING_END

// The tiles of a frame (AV1 5.9.15).
typedef struct PrGpuAv1TileInfo {
    uint8_t cols;                       // TileCols
    uint8_t rows;                       // TileRows
    uint8_t tileSizeBytes;              // TileSizeBytes
    bool uniformTileSpacing;
    uint16_t contextUpdateTileId;

    // The first mode info column and row of each tile column and row, followed by MiCols and MiRows.
    uint16_t miColStarts[kPrGpuAv1MaxTileCols + 1];
    uint16_t miRowStarts[kPrGpuAv1MaxTileRows + 1];
} PrGpuAv1TileInfo;

// The quantizer indices of a frame (AV1 5.9.12).
typedef struct PrGpuAv1Quantization {
    uint8_t baseQIdx;
    int8_t deltaQYDc;                   // DeltaQYDc and the other deltas
    int8_t deltaQUDc;
    int8_t deltaQUAc;
    int8_t deltaQVDc;
    int8_t deltaQVAc;
    bool diffUvDelta;
    bool usingQmatrix;
    uint8_t qmY;                        // when `usingQmatrix`, as are the others
    uint8_t qmU;
    uint8_t qmV;
} PrGpuAv1Quantization;

// The segmentation of a frame (AV1 5.9.14), with the features that it loads from its primary reference frame.
typedef struct PrGpuAv1Segmentation {
    bool enabled;
    bool updateMap;
    bool temporalUpdate;
    bool updateData;
    uint8_t featureEnabled[kPrGpuAv1MaxSegments];       // FeatureEnabled of feature j of a segment in bit j
    int16_t featureData[kPrGpuAv1MaxSegments][kPrGpuAv1SegLvlMax];
} PrGpuAv1Segmentation;

// The loop filter of a frame (AV1 5.9.11), with the deltas that it loads from its primary reference frame.
typedef struct PrGpuAv1LoopFilter {
    uint8_t level[4];                   // loop_filter_level: luma's vertical and horizontal edges, U, V
    uint8_t sharpness;
    bool deltaEnabled;
    bool deltaUpdate;
    uint8_t updateRefDelta;             // update_ref_delta of reference frame i in bit i
    uint8_t updateModeDelta;            // update_mode_delta of mode i in bit i
    int8_t refDeltas[kPrGpuAv1TotalRefsPerFrame];
    int8_t modeDeltas[2];
} PrGpuAv1LoopFilter;

// The CDEF of a frame (AV1 5.9.19). The secondary strengths are as coded, 0 to 3, of which the decoding reads 3 as 4.
typedef struct PrGpuAv1Cdef {
    uint8_t damping;                    // cdef_damping_minus_3 + 3
    uint8_t bits;
    uint8_t yPriStrength[8];
    uint8_t ySecStrength[8];
    uint8_t uvPriStrength[8];
    uint8_t uvSecStrength[8];
} PrGpuAv1Cdef;

// The loop restoration of a frame (AV1 5.9.20).
typedef struct PrGpuAv1LoopRestoration {
    uint8_t type[3];                    // FrameRestorationType, by plane: none, Wiener, self-guided or switchable
    uint16_t size[3];                   // LoopRestorationSize, by plane, in samples of the plane
} PrGpuAv1LoopRestoration;

// The global motion of a reference frame (AV1 5.9.24): its warp's type (GmType) and parameters, of which 2 and 5 are 1
// << 16 for the identity, and whether the warp is valid (AV1 7.11.3.6, warpValid).
typedef struct PrGpuAv1GlobalMotion {
    uint8_t type;                       // identity, translation, rotation and zoom, or affine
    bool valid;
    int32_t params[6];
} PrGpuAv1GlobalMotion;

// The film grain of a frame (AV1 5.9.30), with the parameters that it loads from a reference frame where it does not
// update them. The autoregressive coefficients are signed: ar_coeffs_*_plus_128 less 128.
typedef struct PrGpuAv1FilmGrain {
    bool applyGrain;
    bool updateGrain;
    bool chromaScalingFromLuma;
    bool overlap;                       // overlap_flag
    bool clipToRestrictedRange;
    uint16_t grainSeed;
    uint8_t filmGrainParamsRefIdx;
    uint8_t grainScalingMinus8;
    uint8_t arCoeffLag;
    uint8_t arCoeffShiftMinus6;
    uint8_t grainScaleShift;
    uint8_t numYPoints;
    uint8_t pointYValue[14];
    uint8_t pointYScaling[14];
    uint8_t numCbPoints;
    uint8_t pointCbValue[10];
    uint8_t pointCbScaling[10];
    uint8_t numCrPoints;
    uint8_t pointCrValue[10];
    uint8_t pointCrScaling[10];
    int8_t arCoeffsY[24];
    int8_t arCoeffsCb[25];
    int8_t arCoeffsCr[25];
    uint8_t cbMult;
    uint8_t cbLumaMult;
    uint16_t cbOffset;
    uint8_t crMult;
    uint8_t crLumaMult;
    uint16_t crOffset;
} PrGpuAv1FilmGrain;

// A reference frame in an AV1 slot: the slot of the buffer that holds it, and what the decoding of a frame reads of it
// (AV1 7.20). Its sign biases, order hints and flags are those of the frame's own header.
typedef struct PrGpuAv1Reference {
    uint8_t slot;                                        // of the buffer, or kPrGpuAv1NoSlot for an AV1 slot that holds
                                                         // no frame
    uint8_t frameType;                                   // RefFrameType
    uint8_t orderHint;                                   // RefOrderHint
    uint8_t refFrameSignBias;                            // RefFrameSignBias of RefFrame i in bit i
    uint8_t savedOrderHints[kPrGpuAv1TotalRefsPerFrame]; // SavedOrderHints: OrderHints
    bool disableFrameEndUpdateCdf;
    bool segmentationEnabled;
    uint32_t upscaledWidth;             // RefUpscaledWidth
    uint32_t frameHeight;               // RefFrameHeight
} PrGpuAv1Reference;

// A frame to decode: its sequence header, its own values, its reference frames by AV1 slot, and its tiles.
typedef struct PrGpuAv1Picture {
    const PrGpuAv1SequenceHeader* sequence;

    uint8_t frameType;                  // frame_type: key, inter, intra only or switch
    bool frameIsIntra;                  // FrameIsIntra: a key or intra only frame, which has no reference frames
    bool showFrame;
    bool showableFrame;
    bool errorResilientMode;
    bool disableCdfUpdate;
    bool allowScreenContentTools;
    bool forceIntegerMv;
    bool frameSizeOverride;
    bool bufferRemovalTimePresent;
    bool allowIntrabc;
    bool frameRefsShortSignaling;
    bool allowHighPrecisionMv;
    bool isMotionModeSwitchable;
    bool useRefFrameMvs;
    bool disableFrameEndUpdateCdf;
    bool allowWarpedMotion;
    bool reducedTxSet;
    bool referenceSelect;
    bool skipModePresent;
    bool useSuperres;
    bool renderAndFrameSizeDifferent;
    bool deltaQPresent;
    bool deltaLfPresent;
    bool deltaLfMulti;
    uint32_t currentFrameId;
    uint32_t frameWidth;                // FrameWidth: the coded width, which superres upscales
    uint32_t frameHeight;
    uint32_t upscaledWidth;             // UpscaledWidth
    uint8_t superresDenom;              // SuperresDenom: 8 without superres
    uint8_t orderHint;
    uint8_t primaryRefFrame;                         // an index of refFrameIdx, or 7 for none
    uint8_t refreshFrameFlags;                       // the AV1 slots that the frame refreshes, slot i in bit i
    uint8_t interpolationFilter;                     // 0 to 3, or 4 where each block chooses
    uint8_t txMode;                                  // TxMode
    uint8_t deltaQRes;                               // delta_q_res: the log2 of the step
    uint8_t deltaLfRes;                              // delta_lf_res: the log2 of the step
    uint8_t skipModeFrame[2];                        // SkipModeFrame, by RefFrame, when `skipModePresent`
    uint8_t refFrameSignBias;                        // RefFrameSignBias of RefFrame i in bit i
    uint8_t orderHints[kPrGpuAv1TotalRefsPerFrame];  // OrderHints, by RefFrame
    uint8_t refFrameIdx[kPrGpuAv1RefsPerFrame];      // the AV1 slot of LAST_FRAME to ALTREF_FRAME
    uint32_t expectedFrameId[kPrGpuAv1RefsPerFrame]; // when the sequence has frame IDs
    PrGpuAv1TileInfo tileInfo;
    PrGpuAv1Quantization quantization;
    PrGpuAv1Segmentation segmentation;
    PrGpuAv1LoopFilter loopFilter;
    PrGpuAv1Cdef cdef;
    PrGpuAv1LoopRestoration loopRestoration;
    PrGpuAv1GlobalMotion globalMotion[kPrGpuAv1TotalRefsPerFrame];  // by RefFrame: the identity for INTRA_FRAME
    PrGpuAv1FilmGrain filmGrain;

    uint8_t slot;                                        // that the frame decodes into, which none of its reference
                                                         // frames are in
    PrGpuAv1Reference references[kPrGpuAv1NumRefFrames]; // by AV1 slot

    // The frame's bytes: those of its temporal unit, the offset of the OBU that holds its frame header, and the offsets
    // and sizes of its tiles' data, after their sizes, in tile number order.
    PrByteView bitstream;
    uint32_t frameHeaderOffset;
    const uint32_t* tileOffsets;
    const uint32_t* tileSizes;
    uint32_t tileCount;
} PrGpuAv1Picture;

// ---------------------------------------------------------------------------------------------------------------------
// Decoders

// The codecs that a device may decode.
enum {
    PrGpuVideoCodec_H264 = 1,
    PrGpuVideoCodec_H265,
    PrGpuVideoCodec_Av1,
};
typedef uint8_t PrGpuVideoCodec;

// What a decoder decodes: a codec's profile, as its syntax numbers it, and the chroma format and bit depth of its
// pictures. A device decides whether it decodes a sequence by the profile and the decoder's extent, slots and
// references, rather than by the level that the sequence claims, which not every API reports a limit of.
typedef struct PrGpuVideoProfile {
    PrGpuVideoCodec codec;
    uint8_t profileIdc;
    uint8_t chromaFormatIdc;            // 1 for 4:2:0
    uint8_t bitDepth;
} PrGpuVideoProfile;

// How a decoder is created.
typedef struct PrGpuVideoDecoderDesc {
    PrGpuVideoProfile profile;
    PrUVec2 extent;                     // of the coded pictures: H.264's macroblocks, and H.265's luma samples
    uint32_t slots;                     // of the decoded picture buffer
    uint32_t references;                // the most reference pictures that a picture predicts from
} PrGpuVideoDecoderDesc;

// A decoder of one sequence's pictures on a device, with the decoded picture buffer that holds its reference pictures.
// It is used by one thread at a time.
typedef struct PrGpuVideoDecoder PrGpuVideoDecoder;

// Creates a decoder. Returns NotSupported if the device has no video API, or does not decode the profile at the extent
// with as many slots and references, and Lost if the device is lost. On failure, `*out` is null.
PrStatus prGpuVideoDecoderCreate(PrGpuDevice* device, const PrGpuVideoDecoderDesc* desc,
    PrGpuVideoDecoder* PR_NULLABLE* PR_NONNULL out);

// Frees the decoder. The textures of the pictures that it decoded stay.
void prGpuVideoDecoderDestroy(PrGpuVideoDecoder* PR_NULLABLE decoder);

// Decodes `picture`, of a decoder of H.264, into its slot and into a new 2D texture of a planar format of the decoder's
// bit depth (PrGpuFormat_Gbr8Biplanar420 for 8 bits), sampled, of the decoder's extent, which it writes to `*out` with
// one reference for the caller. The call does not wait for the decode: the device's work submitted after the call waits
// for it on the GPU, and finds the texture in the accesses of PrGpuAccessFlag_ShaderRead. Returns InvalidData if the
// device refuses the picture, Limit if it has run out of memory, NotSupported if the picture's sequence needs another
// decoder, and Lost if the device is lost. On failure, `*out` is zero.
PrStatus prGpuVideoDecodeH264(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out);

// Decodes `picture`, of a decoder of H.265, as prGpuVideoDecodeH264 decodes a picture of H.264, into a texture of
// PrGpuFormat_Gbr8Biplanar420 for 8 bits and PrGpuFormat_Gbr10Biplanar420 for 10.
PrStatus prGpuVideoDecodeH265(PrGpuVideoDecoder* decoder, const PrGpuH265Picture* picture, PrGpuTexture* out);

// Decodes `picture`, of a decoder of AV1, as prGpuVideoDecodeH264 decodes a picture of H.264, into a texture of
// PrGpuFormat_Gbr8Biplanar420 for 8 bits and PrGpuFormat_Gbr10Biplanar420 for 10, with the frame's film grain. The
// frame lies at the texture's origin, at its upscaled width and its height, which are at most the decoder's extent.
PrStatus prGpuVideoDecodeAv1(PrGpuVideoDecoder* decoder, const PrGpuAv1Picture* picture, PrGpuTexture* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

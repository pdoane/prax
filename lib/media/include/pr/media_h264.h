// H.264 bitstreams (itu-t-h264): the syntax of their parameter sets and slice headers, and the part of the decoding
// process that leaves the pictures' samples to another decoder. A video API that decodes pictures on a GPU, such as
// Direct3D 12 Video or Vulkan Video, takes each picture with its parameter sets, its picture order count and the
// reference pictures that it may predict from, and a platform decoder takes the parameter sets alone.
//
// Pictures are frames: a bitstream of field pictures is not supported. The structures hold the syntax elements as the
// standard names them, with their offsets and their `_minus1` and `_plus1` resolved.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/color_ycbcr.h"
#include "pr/geom.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// NAL units (itu-t-h264 7.4.1)

// The kinds of NAL unit that the decoding reads or passes over, by nal_unit_type.
enum {
    PrMediaH264Nal_Slice = 1,               // a slice of a picture other than an IDR picture
    PrMediaH264Nal_Idr = 5,                 // a slice of an IDR picture
    PrMediaH264Nal_Sei = 6,
    PrMediaH264Nal_Sps = 7,
    PrMediaH264Nal_Pps = 8,
    PrMediaH264Nal_AccessUnitDelimiter = 9,
    PrMediaH264Nal_EndOfSequence = 10,
    PrMediaH264Nal_EndOfStream = 11,
};
typedef uint8_t PrMediaH264Nal;

// Returns the nal_unit_type of a NAL unit, or zero for an empty one.
uint8_t prMediaH264NalType(PrByteView nal);

// Returns the nal_ref_idc of a NAL unit: nonzero if it belongs to a reference picture or is a parameter set.
uint8_t prMediaH264NalRefIdc(PrByteView nal);

// ---------------------------------------------------------------------------------------------------------------------
// Decoder configuration records (iso-14496-15 5.3.3.1)

// What an 'avcC' box's AVCDecoderConfigurationRecord says of a track.
typedef struct PrMediaH264Config {
    uint8_t profile;            // AVCProfileIndication
    uint8_t compatibility;      // profile_compatibility
    uint8_t level;              // AVCLevelIndication
    uint8_t lengthSize;         // of the length before each NAL unit of a sample: 1, 2 or 4
} PrMediaH264Config;

// Writes what the record says to `out`, and returns true, or returns false if it is malformed.
bool prMediaH264ConfigParse(PrByteView record, PrMediaH264Config* out);

// Writes up to `capacity` of the record's parameter sets to `out`, its sequence parameter sets and then its picture
// parameter sets, and returns their number, or zero if it is malformed. The views are into `record`.
uint32_t prMediaH264ConfigParameterSets(PrByteView record, PrByteView* PR_NULLABLE out, uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Parameter sets (itu-t-h264 7.3.2.1, 7.3.2.2)

// The parameter sets that a bitstream holds at once, by id, and the most reference frames of a sequence.
enum {
    kPrMediaH264MaxSps = 32,
    kPrMediaH264MaxPps = 256,
    kPrMediaH264MaxReferences = 16,     // max_num_ref_frames
};

// The scaling lists of a parameter set: six 4x4 lists and six 8x8 lists, of which a 4:2:0 or 4:2:2 picture reads the
// first two, in the order of the syntax: Intra Y, Intra Cb, Intra Cr, Inter Y, Inter Cb and Inter Cr for 4x4, and Intra
// Y, Inter Y, Intra Cb, Inter Cb, Intra Cr and Inter Cr for 8x8. Each list's values are in the zig-zag order of the
// syntax. prMediaH264ScalingLists resolves the lists that a picture decodes with.
typedef struct PrMediaH264ScalingLists {
    uint8_t list4x4[6][16];
    uint8_t list8x8[6][64];
} PrMediaH264ScalingLists;

// The video usability information of a sequence parameter set (itu-t-h264 E.1.1) that a decoder reads: the picture's
// shape, color and timing, and how many pictures the decoding holds back.
typedef struct PrMediaH264Vui {
    bool aspectRatioInfoPresent;
    uint8_t aspectRatioIdc;
    uint16_t sarWidth;
    uint16_t sarHeight;
    bool overscanInfoPresent;
    bool overscanAppropriate;
    bool videoSignalTypePresent;
    uint8_t videoFormat;
    bool videoFullRange;
    bool colourDescriptionPresent;
    uint8_t colourPrimaries;
    uint8_t transferCharacteristics;
    uint8_t matrixCoefficients;
    bool chromaLocInfoPresent;
    uint8_t chromaSampleLocTypeTopField;
    uint8_t chromaSampleLocTypeBottomField;
    bool timingInfoPresent;
    uint32_t numUnitsInTick;
    uint32_t timeScale;
    bool fixedFrameRate;
    bool nalHrdParametersPresent;
    bool vclHrdParametersPresent;
    bool picStructPresent;
    bool bitstreamRestriction;
    uint8_t maxNumReorderFrames;        // when `bitstreamRestriction`
    uint8_t maxDecFrameBuffering;       // when `bitstreamRestriction`
} PrMediaH264Vui;

// A sequence parameter set (seq_parameter_set_data).
typedef struct PrMediaH264Sps {
    uint8_t profileIdc;
    uint8_t constraintFlags;            // constraint_set0_flag in the high bit through constraint_set5_flag
    uint8_t levelIdc;
    uint8_t id;                         // seq_parameter_set_id
    uint8_t chromaFormatIdc;            // 0 for monochrome, 1 for 4:2:0, 2 for 4:2:2 and 3 for 4:4:4
    bool separateColourPlane;
    uint8_t bitDepthLuma;
    uint8_t bitDepthChroma;
    bool qpprimeYZeroTransformBypass;
    bool scalingMatrixPresent;
    uint16_t scalingListPresent;          // seq_scaling_list_present_flag of list i in bit i
    uint16_t scalingListDefault;          // the lists that their syntax gives the default values
                                          // (UseDefaultScalingMatrix)
    PrMediaH264ScalingLists scalingLists; // the lists as coded, which are those present and not default
    uint8_t log2MaxFrameNum;
    uint8_t picOrderCntType;
    uint8_t log2MaxPicOrderCntLsb;      // when picOrderCntType is 0
    bool deltaPicOrderAlwaysZero;       // when picOrderCntType is 1, as are the offsets
    int32_t offsetForNonRefPic;
    int32_t offsetForTopToBottomField;
    uint8_t numRefFramesInPicOrderCntCycle;
    int32_t offsetForRefFrame[255];
    uint8_t maxNumRefFrames;
    bool gapsInFrameNumAllowed;
    uint16_t picWidthInMbs;
    uint16_t picHeightInMapUnits;
    bool frameMbsOnly;
    bool mbAdaptiveFrameField;
    bool direct8x8Inference;
    bool frameCropping;
    uint32_t frameCropLeftOffset;       // in the units that the syntax counts in (itu-t-h264 7.4.2.1.1)
    uint32_t frameCropRightOffset;
    uint32_t frameCropTopOffset;
    uint32_t frameCropBottomOffset;
    bool vuiParametersPresent;
    PrMediaH264Vui vui;
} PrMediaH264Sps;

// A picture parameter set (pic_parameter_set_rbsp).
typedef struct PrMediaH264Pps {
    uint8_t id;                         // pic_parameter_set_id
    uint8_t spsId;
    bool entropyCodingMode;             // CABAC
    bool bottomFieldPicOrderInFramePresent;
    uint8_t numRefIdxL0DefaultActive;
    uint8_t numRefIdxL1DefaultActive;
    bool weightedPred;
    uint8_t weightedBipredIdc;
    int8_t picInitQpMinus26;
    int8_t picInitQsMinus26;
    int8_t chromaQpIndexOffset;
    bool deblockingFilterControlPresent;
    bool constrainedIntraPred;
    bool redundantPicCntPresent;
    bool transform8x8Mode;
    bool scalingMatrixPresent;
    uint16_t scalingListPresent;        // as PrMediaH264Sps::scalingListPresent
    uint16_t scalingListDefault;
    PrMediaH264ScalingLists scalingLists;
    int8_t secondChromaQpIndexOffset;   // chroma_qp_index_offset where the syntax has none
} PrMediaH264Pps;

// Writes the sequence parameter set of a NAL unit to `out`, and returns InvalidData if it is malformed. Usability
// information that is cut short is left out (`vuiParametersPresent` is false), as streams in the wild have it.
PrStatus prMediaH264SpsParse(PrByteView nal, PrMediaH264Sps* out);

// Writes the picture parameter set of a NAL unit to `out`, which reads the sequence parameter set that it names from
// `sps`, the table of them by id, whose missing entries are null. Returns InvalidData if it is malformed or names no
// sequence parameter set of the table, and NotSupported if it has slice groups.
PrStatus prMediaH264PpsParse(PrByteView nal, const PrMediaH264Sps* PR_NULLABLE const* PR_NONNULL sps, PrMediaH264Pps* out);

// Returns the extent of a sequence's pictures as they decode: whole macroblocks, of frames.
PrUVec2 prMediaH264CodedExtent(const PrMediaH264Sps* sps);

// Returns the extent that a sequence's pictures display at: their macroblocks less the cropping (itu-t-h264 7.4.2.1.1).
PrUVec2 prMediaH264DisplayExtent(const PrMediaH264Sps* sps);

// Returns how a sequence's samples convert to R'G'B', from its usability information. Unspecified coefficients are
// those of the picture's era: BT.601 for standard definition, and BT.709 above it.
PrColorYcbcr prMediaH264Ycbcr(const PrMediaH264Sps* sps);

// Writes to `out` the scaling lists that a picture of `sps` and `pps` decodes with, by the fall-back rules (itu-t-h264
// 7.4.2.1.1, 7.4.2.2): flat without matrices, and each list that a set leaves out from the list before it, the default
// list, or the sequence's.
void prMediaH264ScalingLists(const PrMediaH264Sps* sps, const PrMediaH264Pps* pps, PrMediaH264ScalingLists* out);

// ---------------------------------------------------------------------------------------------------------------------
// Slice headers (itu-t-h264 7.3.3)

// An operation of adaptive reference picture marking (itu-t-h264 7.4.3.3).
typedef struct PrMediaH264Mmco {
    uint8_t operation;                  // memory_management_control_operation, 1 to 6
    uint32_t differenceOfPicNums;       // for operations 1 and 3
    uint32_t longTermPicNum;            // for operation 2
    uint32_t longTermFrameIdx;          // for operations 3 and 6
    uint32_t maxLongTermFrameIdxPlus1;  // for operation 4
} PrMediaH264Mmco;

// The most operations of adaptive reference picture marking that a slice header holds.
enum { kPrMediaH264MaxMmcos = 32 };

// A slice header (slice_header), with its dec_ref_pic_marking. The reordering of reference lists and the weights of
// prediction, which the decoder of the samples applies, are read past.
typedef struct PrMediaH264SliceHeader {
    uint8_t nalUnitType;
    uint8_t nalRefIdc;
    uint32_t firstMbInSlice;
    uint8_t sliceType;                  // 0 to 4: P, B, I, SP and SI
    uint8_t ppsId;
    uint8_t colourPlaneId;
    uint32_t frameNum;
    uint32_t idrPicId;
    uint32_t picOrderCntLsb;
    int32_t deltaPicOrderCntBottom;
    int32_t deltaPicOrderCnt[2];
    uint8_t redundantPicCnt;
    bool directSpatialMvPred;
    uint8_t numRefIdxActive[2];         // of lists 0 and 1, as overridden or by default

    // dec_ref_pic_marking
    bool noOutputOfPriorPics;
    bool longTermReference;
    bool adaptiveRefPicMarking;
    uint8_t mmcoCount;
    PrMediaH264Mmco mmcos[kPrMediaH264MaxMmcos];

    uint8_t cabacInitIdc;
    int8_t sliceQpDelta;
    uint8_t disableDeblockingFilterIdc;
    int8_t sliceAlphaC0OffsetDiv2;
    int8_t sliceBetaOffsetDiv2;
} PrMediaH264SliceHeader;

// Writes the header of the slice in a NAL unit to `out`, which reads its parameter sets from `sps` and `pps`, the
// tables of them by id, whose missing entries are null. Returns InvalidData if it is malformed or names a parameter set
// that the tables lack, and NotSupported if it is a slice of a field.
PrStatus prMediaH264SliceHeaderParse(PrByteView nal, const PrMediaH264Sps* PR_NULLABLE const* PR_NONNULL sps,
    const PrMediaH264Pps* PR_NULLABLE const* PR_NONNULL pps, PrMediaH264SliceHeader* out);

// ---------------------------------------------------------------------------------------------------------------------
// Decoding (itu-t-h264 8.2.1, 8.2.5)
//
// A decoder takes a bitstream's access units in decoding order, keeps its parameter sets, and gives each picture to
// decode: where it goes, the picture order count that it presents at, and the reference pictures that the decoding
// holds. The pictures live in the slots of a decoded picture buffer that the caller keeps, such as the textures that a
// GPU decodes into. A slot holds a picture while it is a reference picture, and a picture that is not one leaves its
// slot free once it is decoded. The decoder knows nothing of output order, which the pictures' presentation times give.

// A decoder of a bitstream's pictures.
typedef struct PrMediaH264Decoder PrMediaH264Decoder;

// The slot of a reference picture that a gap in frame_num left out, which holds no picture (itu-t-h264 8.2.5.2).
enum { kPrMediaH264NoSlot = 0xff };

// A reference picture of the decoded picture buffer.
typedef struct PrMediaH264Reference {
    uint8_t slot;                       // kPrMediaH264NoSlot for a picture that does not exist
    bool longTerm;
    bool nonExisting;
    uint32_t frameNum;                  // FrameNum of a short-term picture, and LongTermFrameIdx of a long-term one
    int32_t topFieldOrderCnt;
    int32_t bottomFieldOrderCnt;
} PrMediaH264Reference;

// A picture to decode. The views and the pointers are valid until the decoder's next call.
typedef struct PrMediaH264Picture {
    const PrMediaH264Sps* sps;
    const PrMediaH264Pps* pps;
    PrMediaH264SliceHeader header;      // of the first slice
    bool idr;
    bool reference;                     // nal_ref_idc is nonzero: the picture stays in its slot after its decoding
    uint8_t slot;                       // that the picture decodes into, which no reference picture holds
    uint8_t slots;                      // in the decoded picture buffer: max_num_ref_frames, and one for the picture
    int32_t topFieldOrderCnt;
    int32_t bottomFieldOrderCnt;
    int32_t picOrderCnt;                // the lesser of the two
    uint32_t referenceCount;
    PrMediaH264Reference references[kPrMediaH264MaxReferences];

    // The picture's slices: their NAL units, each after a start code of three bytes, and the offsets of the start
    // codes.
    PrByteView bitstream;
    const uint32_t* sliceOffsets;
    uint32_t sliceCount;
} PrMediaH264Picture;

// Creates a decoder, which waits for its parameter sets and an IDR picture, and frees one.
PrMediaH264Decoder* prMediaH264DecoderCreate(void);
void prMediaH264DecoderDestroy(PrMediaH264Decoder* PR_NULLABLE decoder);

// Takes the parameter sets of a decoder configuration record, and returns InvalidData if it is malformed.
PrStatus prMediaH264DecoderConfigure(PrMediaH264Decoder* decoder, PrByteView record);

// Takes an access unit, whose NAL units `lengthSize` frames as prMediaNalNext does, and writes the picture to decode to
// `out`. Returns Ok, with no slices, for an access unit of no picture, and for a picture before the first IDR picture,
// from which the decoding starts. Returns InvalidData if the access unit is malformed or its picture predicts from the
// pictures of a decoding that failed, and NotSupported if its decoding is not supported. After a failure, the decoding
// starts again from the next IDR picture.
PrStatus prMediaH264DecoderDecode(PrMediaH264Decoder* decoder, PrByteView accessUnit, uint32_t lengthSize,
    PrMediaH264Picture* out);

// Forgets the reference pictures, as before a seek, and starts the decoding again from the next IDR picture. The
// parameter sets stay.
void prMediaH264DecoderReset(PrMediaH264Decoder* decoder);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

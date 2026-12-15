// H.265 bitstreams (itu-t-h265): the syntax of their parameter sets and slice segment headers, and the part of the
// decoding process that leaves the pictures' samples to another decoder. A video API that decodes pictures on a GPU,
// such as Direct3D 12 Video or Vulkan Video, takes each picture with its parameter sets, its picture order count and
// its reference picture set, and a platform decoder takes the parameter sets alone.
//
// The decoding is of the base layer's frames: the layers of the multilayer extensions are passed over, and a bitstream
// of fields is decoded as the frames of its fields. The structures hold the syntax elements as the standard names them,
// with their offsets and their `_minus1` and `_plus1` resolved.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/color_ycbcr.h"
#include "pr/geom.h"
#include "pr/gpu_video.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// NAL units (itu-t-h265 7.3.1.2, 7.4.2.2)

// The kinds of NAL unit that the decoding reads or passes over, by nal_unit_type. The types below 32 are of slice
// segments, of which the even types below 16 are of sub-layer non-reference pictures, and 16 to 23 of intra random
// access point (IRAP) pictures.
enum {
    PrMediaH265Nal_TrailN = 0,
    PrMediaH265Nal_TrailR = 1,
    PrMediaH265Nal_TsaN = 2,
    PrMediaH265Nal_TsaR = 3,
    PrMediaH265Nal_StsaN = 4,
    PrMediaH265Nal_StsaR = 5,
    PrMediaH265Nal_RadlN = 6,
    PrMediaH265Nal_RadlR = 7,
    PrMediaH265Nal_RaslN = 8,
    PrMediaH265Nal_RaslR = 9,
    PrMediaH265Nal_BlaWLp = 16,
    PrMediaH265Nal_BlaWRadl = 17,
    PrMediaH265Nal_BlaNLp = 18,
    PrMediaH265Nal_IdrWRadl = 19,
    PrMediaH265Nal_IdrNLp = 20,
    PrMediaH265Nal_Cra = 21,
    PrMediaH265Nal_Vps = 32,
    PrMediaH265Nal_Sps = 33,
    PrMediaH265Nal_Pps = 34,
    PrMediaH265Nal_AccessUnitDelimiter = 35,
    PrMediaH265Nal_EndOfSequence = 36,
    PrMediaH265Nal_EndOfBitstream = 37,
    PrMediaH265Nal_PrefixSei = 39,
    PrMediaH265Nal_SuffixSei = 40,
};
typedef uint8_t PrMediaH265Nal;

// Returns the nal_unit_type of a NAL unit, or 0xff for one shorter than its header.
uint8_t prMediaH265NalType(PrByteView nal);

// Returns the nuh_layer_id of a NAL unit: zero for the base layer.
uint8_t prMediaH265NalLayerId(PrByteView nal);

// Returns the TemporalId of a NAL unit.
uint8_t prMediaH265NalTemporalId(PrByteView nal);

// ---------------------------------------------------------------------------------------------------------------------
// Decoder configuration records (iso-14496-15 8.3.3.1)

// What an 'hvcC' box's HEVCDecoderConfigurationRecord says of a track.
typedef struct PrMediaH265Config {
    uint32_t profileCompatibility;  // general_profile_compatibility_flag[j] in bit j
    uint8_t profileSpace;
    bool tier;
    uint8_t profileIdc;
    uint8_t levelIdc;
    uint8_t chromaFormatIdc;
    uint8_t bitDepthLuma;
    uint8_t bitDepthChroma;
    uint8_t lengthSize;             // of the length before each NAL unit of a sample: 1, 2 or 4
} PrMediaH265Config;

// Writes what the record says to `out`, and returns true, or returns false if it is malformed.
bool prMediaH265ConfigParse(PrByteView record, PrMediaH265Config* out);

// Writes up to `capacity` of the record's NAL units to `out`, in the order of the record, and returns their number, or
// zero if it is malformed. The views are into `record`.
uint32_t prMediaH265ConfigNalUnits(PrByteView record, PrByteView* PR_NULLABLE out, uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Parameter sets (itu-t-h265 7.3.2.1, 7.3.2.2, 7.3.2.3)

// The parameter sets that a bitstream holds at once, by id. Their structures are the device's (pr/gpu_video.h).
enum {
    kPrMediaH265MaxVps = 16,
    kPrMediaH265MaxSps = 16,
    kPrMediaH265MaxPps = 64,
};

// Writes the video parameter set of a NAL unit to `out`, and returns InvalidData if it is malformed.
PrStatus prMediaH265VpsParse(PrByteView nal, PrGpuH265Vps* out);

// Writes the sequence parameter set of a NAL unit to `out`, and returns InvalidData if it is malformed, and
// NotSupported if it is of a layer above the base layer. Usability information that is cut short is left out
// (`vuiParametersPresent` is false), as streams in the wild have it.
PrStatus prMediaH265SpsParse(PrByteView nal, PrGpuH265Sps* out);

// Writes the picture parameter set of a NAL unit to `out`, and returns InvalidData if it is malformed.
PrStatus prMediaH265PpsParse(PrByteView nal, PrGpuH265Pps* out);

// Returns the extent of a sequence's pictures as they decode, in luma samples.
PrUVec2 prMediaH265CodedExtent(const PrGpuH265Sps* sps);

// Returns the extent that a sequence's pictures display at: their samples less the conformance window (itu-t-h265
// 7.4.3.2.1).
PrUVec2 prMediaH265DisplayExtent(const PrGpuH265Sps* sps);

// Returns how a sequence's samples convert to R'G'B', from its usability information. Unspecified coefficients are
// those of the picture's era: BT.601 for standard definition, and BT.709 above it.
PrColorYcbcr prMediaH265Ycbcr(const PrGpuH265Sps* sps);

// ---------------------------------------------------------------------------------------------------------------------
// Slice segment headers (itu-t-h265 7.3.6.1)

// A long-term reference picture that a slice segment header names (itu-t-h265 7.4.7.1).
typedef struct PrMediaH265LongTerm {
    uint32_t pocLsb;                    // PocLsbLt
    uint32_t deltaPocMsbCycle;          // DeltaPocMsbCycleLt, when `deltaPocMsbPresent`
    bool usedByCurrPic;                 // UsedByCurrPicLt
    bool deltaPocMsbPresent;
} PrMediaH265LongTerm;

// The most long-term reference pictures that a slice segment header names.
enum { kPrMediaH265MaxLongTerms = 32 };

// The start of a slice segment header, through what the decoding of reference pictures reads: the rest, which the
// decoder of the samples reads, is read past. A dependent slice segment's header holds its address alone, and takes the
// rest from the slice segment before it.
typedef struct PrMediaH265SliceHeader {
    uint8_t nalUnitType;
    uint8_t temporalId;
    bool firstSliceSegmentInPic;
    bool noOutputOfPriorPics;
    uint8_t ppsId;
    bool dependentSliceSegment;
    uint32_t sliceSegmentAddress;
    uint8_t sliceType;                  // 0 to 2: B, P and I
    bool picOutput;                     // pic_output_flag, or true where the syntax has none
    uint8_t colourPlaneId;
    uint32_t picOrderCntLsb;            // slice_pic_order_cnt_lsb: zero for an IDR picture

    // The short-term reference picture set: one of the sequence's, or the header's own, which takes
    // `shortTermRefPicSetBits` bits of the payload.
    bool shortTermRefPicSetSps;
    uint8_t shortTermRefPicSetIdx;
    uint16_t shortTermRefPicSetBits;
    PrGpuH265ShortTermRefPicSet shortTermRefPicSet;

    uint8_t numLongTermSps;
    uint8_t numLongTerms;               // num_long_term_sps + num_long_term_pics
    PrMediaH265LongTerm longTerms[kPrMediaH265MaxLongTerms];
    bool temporalMvpEnabled;            // slice_temporal_mvp_enabled_flag
} PrMediaH265SliceHeader;

// Writes the header of the slice segment in a NAL unit to `out`, which reads its parameter sets from `sps` and `pps`,
// the tables of them by id, whose missing entries are null. Returns InvalidData if it is malformed or names a parameter
// set that the tables lack.
PrStatus prMediaH265SliceHeaderParse(PrByteView nal, const PrGpuH265Sps* PR_NULLABLE const* PR_NONNULL sps,
    const PrGpuH265Pps* PR_NULLABLE const* PR_NONNULL pps, PrMediaH265SliceHeader* out);

// ---------------------------------------------------------------------------------------------------------------------
// Decoding (itu-t-h265 8.1.3, 8.3.1, 8.3.2)
//
// A decoder takes a bitstream's access units in decoding order, keeps its parameter sets, and gives each picture to
// decode: where it goes, its picture order count, and its reference picture set. The pictures live in the slots of a
// decoded picture buffer that the caller keeps, such as the textures that a GPU decodes into. A slot holds a picture
// while it is a reference picture: from its decoding until the reference picture set of a picture after it leaves it
// out. The decoder knows nothing of output order, which the pictures' presentation times give.

// A decoder of a bitstream's pictures.
typedef struct PrMediaH265Decoder PrMediaH265Decoder;

// A picture to decode: what the device decodes, with the first slice segment's header. The views and the pointers are
// valid until the decoder's next call.
typedef struct PrMediaH265Picture {
    PrGpuH265Picture decode;
    PrMediaH265SliceHeader header;      // of the first slice segment
    uint8_t slots;                      // in the decoded picture buffer: the sequence's sps_max_dec_pic_buffering
} PrMediaH265Picture;

// Creates a decoder, which waits for its parameter sets and an IRAP picture, and frees one.
PrMediaH265Decoder* prMediaH265DecoderCreate(void);
void prMediaH265DecoderDestroy(PrMediaH265Decoder* PR_NULLABLE decoder);

// Takes the parameter sets of a decoder configuration record, and returns InvalidData if it is malformed.
PrStatus prMediaH265DecoderConfigure(PrMediaH265Decoder* decoder, PrByteView record);

// Takes an access unit, whose NAL units `lengthSize` frames as prMediaNalNext does, and writes the picture to decode to
// `out`. Returns Ok, with no slices, for an access unit of no picture, for a picture before the first IRAP picture,
// from which the decoding starts, and for a RASL picture of an IRAP picture that starts the decoding, whose reference
// pictures the decoding lacks. Returns InvalidData if the access unit is malformed or its picture predicts from
// pictures that the buffer lacks, and NotSupported if its decoding is not supported. After a failure, the decoding
// starts again from the next IRAP picture.
PrStatus prMediaH265DecoderDecode(PrMediaH265Decoder* decoder, PrByteView accessUnit, uint32_t lengthSize,
    PrMediaH265Picture* out);

// Forgets the reference pictures, as before a seek, and starts the decoding again from the next IRAP picture. The
// parameter sets stay.
void prMediaH265DecoderReset(PrMediaH265Decoder* decoder);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

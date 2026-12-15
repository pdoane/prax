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
#include "pr/gpu_video.h"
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

// The parameter sets that a bitstream holds at once, by id. Their structures are the device's (pr/gpu_video.h).
enum {
    kPrMediaH264MaxSps = 32,
    kPrMediaH264MaxPps = 256,
};

// Writes the sequence parameter set of a NAL unit to `out`, and returns InvalidData if it is malformed. Usability
// information that is cut short is left out (`vuiParametersPresent` is false), as streams in the wild have it.
PrStatus prMediaH264SpsParse(PrByteView nal, PrGpuH264Sps* out);

// Writes the picture parameter set of a NAL unit to `out`, which reads the sequence parameter set that it names from
// `sps`, the table of them by id, whose missing entries are null. Returns InvalidData if it is malformed or names no
// sequence parameter set of the table, and NotSupported if it has slice groups.
PrStatus prMediaH264PpsParse(PrByteView nal, const PrGpuH264Sps* PR_NULLABLE const* PR_NONNULL sps, PrGpuH264Pps* out);

// Returns the extent of a sequence's pictures as they decode: whole macroblocks, of frames.
PrUVec2 prMediaH264CodedExtent(const PrGpuH264Sps* sps);

// Returns the extent that a sequence's pictures display at: their macroblocks less the cropping (itu-t-h264 7.4.2.1.1).
PrUVec2 prMediaH264DisplayExtent(const PrGpuH264Sps* sps);

// Returns how a sequence's samples convert to R'G'B', from its usability information. Unspecified coefficients are
// those of the picture's era: BT.601 for standard definition, and BT.709 above it.
PrColorYcbcr prMediaH264Ycbcr(const PrGpuH264Sps* sps);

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
PrStatus prMediaH264SliceHeaderParse(PrByteView nal, const PrGpuH264Sps* PR_NULLABLE const* PR_NONNULL sps,
    const PrGpuH264Pps* PR_NULLABLE const* PR_NONNULL pps, PrMediaH264SliceHeader* out);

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

// A picture to decode: what the device decodes, with the first slice's header, and the order that it presents in. The
// views and the pointers are valid until the decoder's next call.
typedef struct PrMediaH264Picture {
    PrGpuH264Picture decode;
    PrMediaH264SliceHeader header;      // of the first slice
    uint8_t slots;                      // in the decoded picture buffer: max_num_ref_frames, and one for the picture
    int32_t picOrderCnt;                // the lesser of the top and bottom field order counts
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

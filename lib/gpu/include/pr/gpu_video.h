// Video decoding on a device whose API decodes video: Direct3D 12 Video and Vulkan Video.
//
// As those APIs do, a device decodes one picture at a time from the syntax that the caller parsed: the parameter sets,
// the picture's own values, and the reference pictures that it predicts from, each in the slot of the decoded picture
// buffer that holds it. The caller keeps the buffer's state, which slot holds which reference picture, and the device
// keeps the pictures. The structures of a codec follow Vulkan's std structures of the codec
// (vulkan_video_codec_h264std.h), which hold its syntax elements as the codec's standard names them; Direct3D 12 takes
// the same values in its DXVA structures. Each decoded picture is a texture of a planar format of its own, which
// shaders sample as they sample any planar texture (prGpuTexturePlane).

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
// Decoders

// The codecs that a device may decode.
enum {
    PrGpuVideoCodec_H264 = 1,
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
    PrUVec2 extent;                     // of the pictures as they are coded: whole macroblocks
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

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

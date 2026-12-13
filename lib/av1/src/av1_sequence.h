// AV1's sequence header (AV1 5.5, 6.4): the features, extents and color of a coded video sequence, and its operating
// points.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most operating points that a sequence header describes.
constexpr uint32_t kAv1MaxOperatingPoints = 32;

// An operating point (AV1 6.4.1): the layers that it decodes, and the level that the sequence meets when it does.
struct Av1OperatingPoint {
    uint16_t idc;                   // operating_point_idc: bit k decodes temporal layer k, bit 8 + k spatial layer k
    uint8_t level;                  // seq_level_idx
    uint8_t tier;                   // seq_tier
    bool hasDecoderModel;           // decoder_model_present_for_this_op
};

// The color config (AV1 5.5.2, 6.4.2).
struct Av1ColorConfig {
    uint8_t bitDepth;               // BitDepth: 8, 10 or 12
    bool monochrome;
    uint8_t planeCount;             // NumPlanes: 1 if monochrome, and 3 otherwise
    Av1ColorPrimaries primaries;
    Av1TransferCharacteristics transfer;
    Av1MatrixCoefficients matrix;
    bool fullRange;                 // color_range
    uint8_t subsamplingX;
    uint8_t subsamplingY;
    Av1ChromaSamplePosition chromaSamplePosition;
    bool separateUvDeltaQ;
};

// A sequence header, with the values that the syntax infers for what it leaves out.
struct Av1SequenceHeader {
    uint8_t profile;                // seq_profile
    bool stillPicture;
    bool reducedStillPictureHeader;

    // The timing and decoder model info that frame headers depend on (AV1 5.5.3, 5.5.4). The rest of it is skipped.
    bool timingInfoPresent;
    bool equalPictureInterval;
    bool decoderModelInfoPresent;
    uint8_t bufferRemovalTimeLength;        // in bits
    uint8_t framePresentationTimeLength;    // in bits

    uint32_t operatingPointCount;
    Av1OperatingPoint operatingPoints[kAv1MaxOperatingPoints];

    uint8_t frameWidthBits;
    uint8_t frameHeightBits;
    uint32_t maxFrameWidth;
    uint32_t maxFrameHeight;

    // The lengths of frame IDs, in bits, if frameIdNumbersPresent.
    bool frameIdNumbersPresent;
    uint8_t deltaFrameIdLength;             // delta_frame_id_length_minus_2 + 2
    uint8_t frameIdLength;                  // idLen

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
    uint8_t forceScreenContentTools;        // seq_force_screen_content_tools: 0, 1, or kAv1SelectScreenContentTools
    uint8_t forceIntegerMv;                 // seq_force_integer_mv: 0, 1, or kAv1SelectIntegerMv
    uint8_t orderHintBits;                  // OrderHintBits
    bool enableSuperres;
    bool enableCdef;
    bool enableRestoration;
    Av1ColorConfig color;
    bool filmGrainParamsPresent;
};

// Reads the sequence header that `payload`, a sequence header OBU's payload, holds, with its trailing bits. Returns
// InvalidData for a header that breaks the specification or that ends early.
PrStatus av1SequenceHeaderRead(PrByteView payload, Av1SequenceHeader* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// AV1's frame header (AV1 5.9, 6.8): the uncompressed header of a frame, with the variables that the specification
// derives from it, such as the tiles' positions, the quantizers of each segment, and the order of its reference frames;
// and what a decoder keeps of each reference frame for the headers of the frames after it (AV1 7.20, 7.21).

#pragma once

#include "pr/av1.h"
#include "pr/base.h"
#include "pr/status.h"

#include "av1/src/av1_bits.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The quantizer steps of a block's coefficients (AV1 7.12.2), by plane.
struct Av1Dequantizer {
    uint16_t dc[3];
    uint16_t ac[3];
};

// What the decoding of a frame's blocks derives from its header for each segment (AV1 5.9.2).
struct Av1Segments {
    bool lossless[kPrAv1MaxSegments];               // LosslessArray: the segments that code their blocks losslessly
    uint8_t qmLevels[3][kPrAv1MaxSegments];         // SegQMLevel, by plane and segment, if usingQmatrix

    // The steps of each segment's quantizers at the frame's base quantizer index. A block whose quantizer index the
    // frame lets it change computes its own with av1Dequantizer.
    Av1Dequantizer dequantizers[kPrAv1MaxSegments];
};

// A slot of reference frames, with what a frame loads from its primary reference frame or its film grain's reference
// frame (AV1 7.20).
struct Av1ReferenceFrame : PrAv1Reference {
    PrAv1GlobalMotion globalMotion[kPrAv1TotalRefsPerFrame];             // SavedGmParams
    int8_t loopFilterRefDeltas[kPrAv1TotalRefsPerFrame];                 // SavedLoopFilterRefDeltas
    int8_t loopFilterModeDeltas[2];                                      // SavedLoopFilterModeDeltas
    uint8_t segmentationFeatureMasks[kPrAv1MaxSegments];                 // SavedFeatureEnabled, a mask of each
                                                                         // segment's features
    int16_t segmentationFeatureData[kPrAv1MaxSegments][kPrAv1SegLvlMax]; // SavedFeatureData
    PrAv1FilmGrain filmGrain;                                            // save_grain_params
};

// The reference frame slots of a decoder, by index (ref_frame_idx and the like).
struct Av1References {
    Av1ReferenceFrame frames[kPrAv1NumRefFrames];
};

// Returns the distance from order hint `b` to `a` in display order, which wraps (AV1 7.12.3, get_relative_dist), or
// zero for a sequence without order hints.
int32_t av1RelativeDistance(const PrAv1SequenceHeader& sequence, uint32_t a, uint32_t b);

// Reads uncompressed_header() (AV1 5.9.2) of a frame of `sequence` from `reader`, and leaves the reader after it. `obu`
// is the header of the OBU that holds it. `references` holds the reference frames that the decoding kept before the
// frame: the header reads their order and extents, and loads its primary reference frame's state from them. A header of
// error resilient mode whose ref_order_hint differs from a slot's marks the slot not valid in `references`, as the
// specification's semantics do (AV1 6.8.2), and so does the marking of reference frames by frame ID (AV1 7.5). Returns
// InvalidState for a header that names a slot that holds no frame, as one does where the decoding starts after the
// frames that it predicts from, and InvalidData for a header that breaks the specification or ends early.
PrStatus av1FrameHeaderRead(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const Av1ObuHeader& obu,
    Av1References& references, PrAv1FrameHeader* out);

// Updates `references` for a frame of `header` once it is decoded: the reference frame update process (AV1 7.20), which
// saves the frame's state into each slot that it refreshes. A header that shows an existing key frame loads that frame
// into every slot first (AV1 7.21), and one that shows any other existing frame changes nothing.
void av1ReferencesUpdate(Av1References& references, const PrAv1SequenceHeader& sequence, const PrAv1FrameHeader& header);

// Returns true if `segmentId` has the segmentation feature `feature` (AV1 5.11.14, seg_feature_active_idx).
inline bool av1SegmentFeatureActive(const PrAv1FrameHeader& header, uint32_t segmentId, uint32_t feature) {
    return header.segmentation.enabled && ((header.segmentation.featureMasks[segmentId] >> feature) & 1) != 0;
}

// Returns the quantizer index of a block of `segmentId` (AV1 7.12.2, get_qindex), where `currentQIndex` is the index
// that the block's superblock sets (CurrentQIndex). With `ignoreDeltaQ`, the index is the frame's.
uint32_t av1QIndex(const PrAv1FrameHeader& header, uint32_t segmentId, uint32_t currentQIndex, bool ignoreDeltaQ);

// Writes to `out` what the blocks of each segment of a frame of `header` decode with.
void av1SegmentsDerive(const PrAv1SequenceHeader& sequence, const PrAv1FrameHeader& header, Av1Segments* out);

// Returns the steps of a block's DC and AC quantizers at `bitDepth` (AV1 7.12.2, dc_q and ac_q). `index` is clipped to
// the quantizer indices.
uint16_t av1DcQ(uint32_t bitDepth, int32_t index);
uint16_t av1AcQ(uint32_t bitDepth, int32_t index);

// Returns the quantizer steps of a block of `segmentId` whose superblock sets `currentQIndex` (AV1 7.12.2, get_dc_quant
// and get_ac_quant).
Av1Dequantizer av1Dequantizer(const PrAv1FrameHeader& header, uint32_t bitDepth, uint32_t segmentId,
    uint32_t currentQIndex);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

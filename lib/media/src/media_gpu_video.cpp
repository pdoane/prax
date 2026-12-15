// A sample decoder of H.264, H.265 and AV1 on a device's video API (pr/gpu_video.h): the bitstream's syntax and
// reference pictures from lib/media's decoding (pr/media_h264.h, pr/media_h265.h) and lib/av1's parser (pr/av1.h), and
// each picture's samples from the device. The device's decoder is of one sequence's extent and slots. A sequence that
// does not fit it gets a decoder of its own, and one that the device does not decode ends the decoding, for the
// decoder's user to replace it.
//
// AV1's frames refer to their reference frames by AV1's slots, of which several may hold one frame. Each frame decodes
// into a slot of the device's buffer that no AV1 slot holds, and the slots that it refreshes then hold it there. The
// decoder keeps the texture of each frame in the buffer, which a frame that shows an existing frame shows again.

#include "pr/media_gpu_video.h"

#include "pr/alloc.h"
#include "pr/av1.h"
#include "pr/color_ycbcr.h"
#include "pr/gpu_video.h"
#include "pr/media_h264.h"
#include "pr/media_h265.h"
#include "pr/media_picture.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

// The slots of the device's buffer of an AV1 decoder: one for each of AV1's slots, and one for the frame that decodes
// while each of them holds another.
constexpr uint32_t kAv1Slots = kPrAv1NumRefFrames + 1;

struct GpuVideo : PrMediaSampleDecoder {
    PrGpuDevice* device;
    PrGpuVideoDecoder* PR_NULLABLE decoder;
    PrGpuVideoCodec codec;
    PrMediaH264Decoder* PR_NULLABLE h264;
    PrMediaH265Decoder* PR_NULLABLE h265;
    uint32_t lengthSize;                // of the length before each NAL unit of a sample
    PrUVec2 coded;                      // of the sequence that the device's decoder decodes
    uint32_t slots;

    // AV1's parser, its copy of the track's configuration OBUs, the slot of the device's buffer that each AV1 slot's
    // frame is in, and the texture of the frame in each slot of the buffer.
    PrAv1Parser* PR_NULLABLE av1;
    RawArray<uint8_t> av1Config;
    RawArray<uint32_t> av1TileOffsets;  // of the frame that decodes, which the decoder keeps from one frame to the next
    RawArray<uint32_t> av1TileSizes;
    uint8_t av1Slots[kPrAv1NumRefFrames];
    PrGpuTexture av1Textures[kAv1Slots];
};

// Forgets AV1's reference frames, and the textures of the frames in the buffer.
void forgetAv1(GpuVideo& v) {
    for (uint8_t& slot : v.av1Slots)
        slot = kPrGpuAv1NoSlot;
    for (PrGpuTexture& texture : v.av1Textures) {
        if (texture.id != 0)
            prGpuTextureRelease(v.device, texture);
        texture = PrGpuTexture{};
    }
}

void videoDestroy(PrMediaSampleDecoder* decoder) {
    GpuVideo* v = static_cast<GpuVideo*>(decoder);
    forgetAv1(*v);
    prAv1ParserDestroy(v->av1);
    v->av1Config.reset();
    v->av1TileOffsets.reset();
    v->av1TileSizes.reset();
    prGpuVideoDecoderDestroy(v->decoder);
    prMediaH264DecoderDestroy(v->h264);
    prMediaH265DecoderDestroy(v->h265);
    prMemoryFree(v);
}

// Gives the sink the picture that the device decoded into `texture`.
void show(GpuVideo& v, PrGpuTexture texture, PrUVec2 extent, const PrColorYcbcr& ycbcr, double presentation,
        const PrMediaSampleSink* sink) {
    const PrTextureSource* shown = prMediaGpuPicture(v.device, texture, extent, &ycbcr);
    if (sink->picture != nullptr)
        sink->picture(sink->context, shown, presentation);
    else
        prTextureSourceRelease(shown);
}

// Writes the decoder that an H.264 sequence needs.
PrStatus describeH264(const PrGpuH264Sps& sps, PrGpuVideoDecoderDesc* desc) {
    if (sps.bitDepthLuma != sps.bitDepthChroma || !sps.frameMbsOnly)
        return PrStatus_NotSupported;
    uint32_t references = sps.maxNumRefFrames > 0 ? sps.maxNumRefFrames : 1u;
    *desc = PrGpuVideoDecoderDesc{
        .profile = PrGpuVideoProfile{
            .codec = PrGpuVideoCodec_H264,
            .profileIdc = sps.profileIdc,
            .chromaFormatIdc = sps.chromaFormatIdc,
            .bitDepth = sps.bitDepthLuma,
        },
        .extent = prMediaH264CodedExtent(&sps),
        .slots = references + 1,
        .references = references,
    };
    return PrStatus_Ok;
}

// Returns the profile of an H.265 sequence, as general_profile_idc names it, or by its compatibility flags where it
// names none of Main, Main 10 or the range extensions.
uint8_t profileOf(const PrGpuH265ProfileTierLevel& ptl) {
    if (ptl.generalProfileIdc >= 1 && ptl.generalProfileIdc <= 4)
        return ptl.generalProfileIdc;
    for (uint8_t profile = 1; profile <= 4; ++profile) {
        if ((ptl.generalProfileCompatibility >> profile) & 1)
            return profile;
    }
    return ptl.generalProfileIdc;
}

// Writes the decoder that an H.265 sequence needs.
PrStatus describeH265(const PrGpuH265Sps& sps, PrGpuVideoDecoderDesc* desc) {
    if (sps.bitDepthLuma != sps.bitDepthChroma || sps.separateColourPlane)
        return PrStatus_NotSupported;
    uint32_t slots = sps.decPicBufMgr.maxDecPicBuffering[sps.maxSubLayers - 1];
    uint32_t references = slots > 1 ? slots - 1 : 1u;
    *desc = PrGpuVideoDecoderDesc{
        .profile = PrGpuVideoProfile{
            .codec = PrGpuVideoCodec_H265,
            .profileIdc = profileOf(sps.profileTierLevel),
            .chromaFormatIdc = sps.chromaFormatIdc,
            .bitDepth = sps.bitDepthLuma,
        },
        .extent = prMediaH265CodedExtent(&sps),
        .slots = references + 1,
        .references = references,
    };
    return PrStatus_Ok;
}

// Returns the chroma_format_idc of an AV1 sequence's color: 0 for monochrome, 1 for 4:2:0, 2 for 4:2:2 and 3 for 4:4:4.
uint8_t chromaFormatOf(const PrAv1ColorConfig& color) {
    if (color.monochrome)
        return 0;
    if (color.subsamplingX != 0)
        return color.subsamplingY != 0 ? 1 : 2;
    return 3;
}

// Writes the decoder that an AV1 sequence needs: one of its largest frame, with a slot for each of AV1's and one more.
PrStatus describeAv1(const PrAv1SequenceHeader& sequence, PrGpuVideoDecoderDesc* desc) {
    *desc = PrGpuVideoDecoderDesc{
        .profile = PrGpuVideoProfile{
            .codec = PrGpuVideoCodec_Av1,
            .profileIdc = sequence.profile,
            .chromaFormatIdc = chromaFormatOf(sequence.color),
            .bitDepth = sequence.color.bitDepth,
        },
        .extent = {sequence.maxFrameWidth, sequence.maxFrameHeight},
        .slots = kAv1Slots,
        .references = kPrAv1RefsPerFrame,
    };
    return PrStatus_Ok;
}

// Returns the conversion of an AV1 sequence's samples: its matrix, primaries and range, where unspecified coefficients
// are BT.709's above standard definition and BT.601's below, and its chroma's siting (AV1 6.4.2: the vertical position
// is H.273's left, and the colocated its top left).
PrColorYcbcr ycbcrOf(const PrAv1SequenceHeader& sequence) {
    const PrAv1ColorConfig& color = sequence.color;
    PrColorYcbcr ycbcr{
        .bitDepth = color.bitDepth,
        .subsamplingX = color.subsamplingX,
        .subsamplingY = color.subsamplingY,
    };
    uint8_t matrix = color.matrix;
    uint8_t primaries = color.primaries == 2 ? 1 : color.primaries;
    if (matrix == 2)
        matrix = sequence.maxFrameHeight > 576 ? 1 : 6;
    if (!prColorYcbcrFromCicp(matrix, primaries, color.fullRange, &ycbcr))
        prColorYcbcrFromCicp(1, 1, color.fullRange, &ycbcr);
    ycbcr.siting = prColorChromaSitingFromCicp(color.chromaSamplePosition == 2 ? 2 : 0);
    return ycbcr;
}

// Makes the device's decoder the one that `desc` describes, of at least `slots` slots, in place of the decoder of the
// sequence before. A new sequence starts at a picture that predicts from none before it, so the decoder before has no
// reference picture that the new one needs, and the pictures that it decoded keep their textures.
PrStatus replaceDecoder(GpuVideo& v, PrGpuVideoDecoderDesc desc, uint32_t slots) {
    if (desc.slots < slots) {
        desc.slots = slots;
        desc.references = slots - 1;
    }
    prGpuVideoDecoderDestroy(v.decoder);
    v.decoder = nullptr;
    PrStatus status = prGpuVideoDecoderCreate(v.device, &desc, &v.decoder);
    if (status == PrStatus_Ok) {
        v.coded = desc.extent;
        v.slots = desc.slots;
    }
    return status;
}

// A sequence of another extent, or of more slots, needs a device decoder of its own.
bool fits(const GpuVideo& v, PrUVec2 coded, uint32_t slots) {
    return v.decoder != nullptr && coded.x == v.coded.x && coded.y == v.coded.y && slots <= v.slots;
}

// Returns the status of a frame whose syntax does not decode: one to pass over, unless memory ran out.
PrStatus syntaxStatus(PrStatus status) {
    return status == PrStatus_Limit ? PrStatus_Limit : PrStatus_InvalidData;
}

PrStatus decodeH264(GpuVideo& v, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    PrMediaH264Picture picture{};
    PrStatus status = prMediaH264DecoderDecode(v.h264, frame->bytes, v.lengthSize, &picture);
    if (status != PrStatus_Ok)
        return syntaxStatus(status);
    if (picture.decode.sliceCount == 0)
        return PrStatus_Ok;
    if (!fits(v, prMediaH264CodedExtent(picture.decode.sps), picture.slots)) {
        PrGpuVideoDecoderDesc desc{};
        status = describeH264(*picture.decode.sps, &desc);
        if (status == PrStatus_Ok)
            status = replaceDecoder(v, desc, picture.slots);
        if (status != PrStatus_Ok)
            return status;
    }
    PrGpuTexture texture{};
    status = prGpuVideoDecodeH264(v.decoder, &picture.decode, &texture);
    if (status != PrStatus_Ok)
        return status;
    show(v, texture, prMediaH264DisplayExtent(picture.decode.sps), prMediaH264Ycbcr(picture.decode.sps),
        frame->presentation, sink);
    return PrStatus_Ok;
}

PrStatus decodeH265(GpuVideo& v, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    PrMediaH265Picture picture{};
    PrStatus status = prMediaH265DecoderDecode(v.h265, frame->bytes, v.lengthSize, &picture);
    if (status != PrStatus_Ok)
        return syntaxStatus(status);
    if (picture.decode.sliceCount == 0)
        return PrStatus_Ok;
    if (!fits(v, prMediaH265CodedExtent(picture.decode.sps), picture.slots)) {
        PrGpuVideoDecoderDesc desc{};
        status = describeH265(*picture.decode.sps, &desc);
        if (status == PrStatus_Ok)
            status = replaceDecoder(v, desc, picture.slots);
        if (status != PrStatus_Ok)
            return status;
    }
    PrGpuTexture texture{};
    status = prGpuVideoDecodeH265(v.decoder, &picture.decode, &texture);
    if (status != PrStatus_Ok)
        return status;
    show(v, texture, prMediaH265DisplayExtent(picture.decode.sps), prMediaH265Ycbcr(picture.decode.sps),
        frame->presentation, sink);
    return PrStatus_Ok;
}

// Returns a slot of the device's buffer that no AV1 slot holds.
uint8_t freeAv1Slot(const GpuVideo& v) {
    for (uint8_t slot = 0; slot < kAv1Slots; ++slot) {
        bool held = false;
        for (uint8_t av1Slot : v.av1Slots)
            held = held || av1Slot == slot;
        if (!held)
            return slot;
    }
    return kPrGpuAv1NoSlot;
}

// Shows the frame in slot `slot` of the buffer, whose texture the decoder keeps.
void showAv1(GpuVideo& v, uint8_t slot, const PrAv1Frame& frame, double presentation, const PrMediaSampleSink* sink) {
    const PrGpuTexture texture = v.av1Textures[slot];
    prGpuTextureRetain(v.device, texture);
    const PrUVec2 extent{frame.header->upscaledWidth, frame.header->frameHeight};
    show(v, texture, extent, ycbcrOf(*frame.sequence), presentation, sink);
}

// Returns the mask of `flags`, flag i in bit i.
uint8_t maskOf(const bool* flags, uint32_t count) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < count; ++i)
        mask |= uint32_t(flags[i]) << i;
    return uint8_t(mask);
}

// Returns an AV1 sequence header as a device decodes it.
PrGpuAv1SequenceHeader gpuSequenceOf(const PrAv1SequenceHeader& s) {
    const PrAv1ColorConfig& c = s.color;
    return PrGpuAv1SequenceHeader{
        .maxFrameWidth = s.maxFrameWidth,
        .maxFrameHeight = s.maxFrameHeight,
        .numUnitsInDisplayTick = s.unitsInDisplayTick,
        .timeScale = s.timeScale,
        .numTicksPerPicture = s.ticksPerPicture,
        .profile = s.profile,
        .frameWidthBits = s.frameWidthBits,
        .frameHeightBits = s.frameHeightBits,
        .deltaFrameIdLength = s.deltaFrameIdLength,
        .frameIdLength = s.frameIdLength,
        .orderHintBits = s.orderHintBits,
        .forceScreenContentTools = s.forceScreenContentTools,
        .forceIntegerMv = s.forceIntegerMv,
        .bitDepth = c.bitDepth,
        .subsamplingX = c.subsamplingX,
        .subsamplingY = c.subsamplingY,
        .colorPrimaries = c.primaries,
        .transferCharacteristics = c.transfer,
        .matrixCoefficients = c.matrix,
        .chromaSamplePosition = c.chromaSamplePosition,
        .stillPicture = s.stillPicture,
        .reducedStillPictureHeader = s.reducedStillPictureHeader,
        .timingInfoPresent = s.timingInfoPresent,
        .equalPictureInterval = s.equalPictureInterval,
        .initialDisplayDelayPresent = s.initialDisplayDelayPresent,
        .frameIdNumbersPresent = s.frameIdNumbersPresent,
        .use128x128Superblock = s.use128x128Superblock,
        .enableFilterIntra = s.enableFilterIntra,
        .enableIntraEdgeFilter = s.enableIntraEdgeFilter,
        .enableInterintraCompound = s.enableInterintraCompound,
        .enableMaskedCompound = s.enableMaskedCompound,
        .enableWarpedMotion = s.enableWarpedMotion,
        .enableDualFilter = s.enableDualFilter,
        .enableOrderHint = s.enableOrderHint,
        .enableJntComp = s.enableJntComp,
        .enableRefFrameMvs = s.enableRefFrameMvs,
        .enableSuperres = s.enableSuperres,
        .enableCdef = s.enableCdef,
        .enableRestoration = s.enableRestoration,
        .filmGrainParamsPresent = s.filmGrainParamsPresent,
        .monoChrome = c.monochrome,
        .colorDescriptionPresent = c.colorDescriptionPresent,
        .colorRange = c.fullRange,
        .separateUvDeltaQ = c.separateUvDeltaQ,
    };
}

// Returns a secondary strength of CDEF as its syntax codes it: the strength 4 has the code 3.
uint8_t cdefCode(uint8_t strength) {
    return strength == 4 ? 3 : strength;
}

// Writes the values of an AV1 frame's header that a device decodes it with.
void gpuFrameOf(const PrAv1FrameHeader& h, PrGpuAv1Picture* out) {
    PrGpuAv1Picture& p = *out;
    p.frameType = h.frameType;
    p.frameIsIntra = h.frameType == PrAv1FrameType_Key || h.frameType == PrAv1FrameType_IntraOnly;
    p.showFrame = h.showFrame;
    p.showableFrame = h.showableFrame;
    p.errorResilientMode = h.errorResilientMode;
    p.disableCdfUpdate = h.disableCdfUpdate;
    p.allowScreenContentTools = h.allowScreenContentTools;
    p.forceIntegerMv = h.forceIntegerMv;
    p.frameSizeOverride = h.frameSizeOverride;
    p.bufferRemovalTimePresent = h.bufferRemovalTimePresent;
    p.allowIntrabc = h.allowIntrabc;
    p.frameRefsShortSignaling = h.frameRefsShortSignaling;
    p.allowHighPrecisionMv = h.allowHighPrecisionMv;
    p.isMotionModeSwitchable = h.isMotionModeSwitchable;
    p.useRefFrameMvs = h.useRefFrameMvs;
    p.disableFrameEndUpdateCdf = h.disableFrameEndUpdateCdf;
    p.allowWarpedMotion = h.allowWarpedMotion;
    p.reducedTxSet = h.reducedTxSet;
    p.referenceSelect = h.referenceSelect;
    p.skipModePresent = h.skipModePresent;
    p.useSuperres = h.useSuperres;
    p.renderAndFrameSizeDifferent = h.renderAndFrameSizeDifferent;
    p.deltaQPresent = h.delta.qPresent;
    p.deltaLfPresent = h.delta.lfPresent;
    p.deltaLfMulti = h.delta.lfMulti;
    p.currentFrameId = h.currentFrameId;
    p.frameWidth = h.frameWidth;
    p.frameHeight = h.frameHeight;
    p.upscaledWidth = h.upscaledWidth;
    p.superresDenom = h.superresDenom;
    p.orderHint = uint8_t(h.orderHint);
    p.primaryRefFrame = h.primaryRefFrame;
    p.refreshFrameFlags = h.refreshFrameFlags;
    p.interpolationFilter = h.interpolationFilter;
    p.txMode = h.txMode;
    p.deltaQRes = h.delta.qRes;
    p.deltaLfRes = h.delta.lfRes;
    p.skipModeFrame[0] = h.skipModeFrames[0];
    p.skipModeFrame[1] = h.skipModeFrames[1];
    p.refFrameSignBias = maskOf(h.refFrameSignBias, kPrAv1TotalRefsPerFrame);
    for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i)
        p.orderHints[i] = h.orderHints[i];
    for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i) {
        p.refFrameIdx[i] = h.refFrameIdx[i];
        p.expectedFrameId[i] = h.expectedFrameIds[i];
    }

    const PrAv1TileInfo& t = h.tileInfo;
    p.tileInfo.cols = uint8_t(t.cols);
    p.tileInfo.rows = uint8_t(t.rows);
    p.tileInfo.tileSizeBytes = t.tileSizeBytes;
    p.tileInfo.uniformTileSpacing = t.uniform;
    p.tileInfo.contextUpdateTileId = uint16_t(t.contextUpdateTileId);
    for (uint32_t i = 0; i <= t.cols; ++i)
        p.tileInfo.miColStarts[i] = uint16_t(t.miColStarts[i]);
    for (uint32_t i = 0; i <= t.rows; ++i)
        p.tileInfo.miRowStarts[i] = uint16_t(t.miRowStarts[i]);

    const PrAv1Quantization& q = h.quantization;
    p.quantization = PrGpuAv1Quantization{
        .baseQIdx = q.baseQIdx,
        .deltaQYDc = q.deltaQYDc,
        .deltaQUDc = q.deltaQUDc,
        .deltaQUAc = q.deltaQUAc,
        .deltaQVDc = q.deltaQVDc,
        .deltaQVAc = q.deltaQVAc,
        .diffUvDelta = q.diffUvDelta,
        .usingQmatrix = q.usingQmatrix,
        .qmY = q.qmY,
        .qmU = q.qmU,
        .qmV = q.qmV,
    };

    const PrAv1Segmentation& seg = h.segmentation;
    p.segmentation.enabled = seg.enabled;
    p.segmentation.updateMap = seg.updateMap;
    p.segmentation.temporalUpdate = seg.temporalUpdate;
    p.segmentation.updateData = seg.updateData;
    for (uint32_t i = 0; i < uint32_t(kPrAv1MaxSegments); ++i) {
        p.segmentation.featureEnabled[i] = seg.featureMasks[i];
        for (uint32_t j = 0; j < uint32_t(kPrAv1SegLvlMax); ++j)
            p.segmentation.featureData[i][j] = seg.featureData[i][j];
    }

    const PrAv1LoopFilter& lf = h.loopFilter;
    for (uint32_t i = 0; i < 4; ++i)
        p.loopFilter.level[i] = lf.levels[i];
    p.loopFilter.sharpness = lf.sharpness;
    p.loopFilter.deltaEnabled = lf.deltaEnabled;
    p.loopFilter.deltaUpdate = lf.deltaUpdate;
    p.loopFilter.updateRefDelta = lf.updateRefDeltas;
    p.loopFilter.updateModeDelta = lf.updateModeDeltas;
    for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i)
        p.loopFilter.refDeltas[i] = lf.refDeltas[i];
    p.loopFilter.modeDeltas[0] = lf.modeDeltas[0];
    p.loopFilter.modeDeltas[1] = lf.modeDeltas[1];

    const PrAv1Cdef& cdef = h.cdef;
    p.cdef.damping = cdef.damping;
    p.cdef.bits = cdef.bits;
    for (uint32_t i = 0; i < 8; ++i) {
        p.cdef.yPriStrength[i] = cdef.yPrimaryStrengths[i];
        p.cdef.ySecStrength[i] = cdefCode(cdef.ySecondaryStrengths[i]);
        p.cdef.uvPriStrength[i] = cdef.uvPrimaryStrengths[i];
        p.cdef.uvSecStrength[i] = cdefCode(cdef.uvSecondaryStrengths[i]);
    }

    for (uint32_t plane = 0; plane < 3; ++plane) {
        p.loopRestoration.type[plane] = h.restoration.types[plane];
        p.loopRestoration.size[plane] = h.restoration.unitSizes[plane];
    }

    for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i) {
        const PrAv1GlobalMotion& gm = h.globalMotion[i];
        p.globalMotion[i].type = gm.type;
        p.globalMotion[i].valid = gm.valid;
        for (uint32_t j = 0; j < 6; ++j)
            p.globalMotion[i].params[j] = gm.params[j];
    }

    const PrAv1FilmGrain& g = h.filmGrain;
    PrGpuAv1FilmGrain& fg = p.filmGrain;
    fg.applyGrain = g.applyGrain;
    fg.updateGrain = g.updateGrain;
    fg.chromaScalingFromLuma = g.chromaScalingFromLuma;
    fg.overlap = g.overlap;
    fg.clipToRestrictedRange = g.clipToRestrictedRange;
    fg.grainSeed = g.grainSeed;
    fg.filmGrainParamsRefIdx = g.paramsRefIdx;
    fg.grainScalingMinus8 = g.grainScalingMinus8;
    fg.arCoeffLag = g.arCoeffLag;
    fg.arCoeffShiftMinus6 = g.arCoeffShiftMinus6;
    fg.grainScaleShift = g.grainScaleShift;
    fg.numYPoints = g.yPointCount;
    for (uint32_t i = 0; i < 14; ++i) {
        fg.pointYValue[i] = g.yPointValues[i];
        fg.pointYScaling[i] = g.yPointScalings[i];
    }
    fg.numCbPoints = g.cbPointCount;
    fg.numCrPoints = g.crPointCount;
    for (uint32_t i = 0; i < 10; ++i) {
        fg.pointCbValue[i] = g.cbPointValues[i];
        fg.pointCbScaling[i] = g.cbPointScalings[i];
        fg.pointCrValue[i] = g.crPointValues[i];
        fg.pointCrScaling[i] = g.crPointScalings[i];
    }
    for (uint32_t i = 0; i < 24; ++i)
        fg.arCoeffsY[i] = g.arCoeffsY[i];
    for (uint32_t i = 0; i < 25; ++i) {
        fg.arCoeffsCb[i] = g.arCoeffsCb[i];
        fg.arCoeffsCr[i] = g.arCoeffsCr[i];
    }
    fg.cbMult = g.cbMult;
    fg.cbLumaMult = g.cbLumaMult;
    fg.cbOffset = g.cbOffset;
    fg.crMult = g.crMult;
    fg.crLumaMult = g.crLumaMult;
    fg.crOffset = g.crOffset;
}

// Returns what a device reads of the reference frame in an AV1 slot, which the buffer's slot `slot` holds.
PrGpuAv1Reference gpuReferenceOf(const PrAv1Reference& r, uint8_t slot) {
    PrGpuAv1Reference out{
        .slot = slot,
        .frameType = r.frameType,
        .orderHint = r.orderHint,
        .refFrameSignBias = maskOf(r.savedSignBias, kPrAv1TotalRefsPerFrame),
        .disableFrameEndUpdateCdf = r.disableFrameEndUpdateCdf,
        .segmentationEnabled = r.segmentationEnabled,
        .upscaledWidth = r.upscaledWidth,
        .frameHeight = r.frameHeight,
    };
    for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i)
        out.savedOrderHints[i] = r.savedOrderHints[i];
    return out;
}

// Decodes a frame that does not show an existing frame into a slot of the buffer that no AV1 slot holds, and has the
// slots that it refreshes hold it.
PrStatus decodeAv1Frame(GpuVideo& v, const PrAv1Frame& frame, PrByteView bitstream, double presentation,
        const PrMediaSampleSink* sink) {
    const PrAv1SequenceHeader& sequence = *frame.sequence;
    if (!fits(v, PrUVec2{sequence.maxFrameWidth, sequence.maxFrameHeight}, kAv1Slots)) {
        // A new sequence starts at a key frame, which refers to no frame of the decoder before.
        PrGpuVideoDecoderDesc desc{};
        PrStatus status = describeAv1(sequence, &desc);
        if (status == PrStatus_Ok)
            status = replaceDecoder(v, desc, kAv1Slots);
        if (status != PrStatus_Ok)
            return status;
        forgetAv1(v);
    }
    const PrGpuAv1SequenceHeader gpuSequence = gpuSequenceOf(sequence);
    PrGpuAv1Picture picture{};
    picture.sequence = &gpuSequence;
    gpuFrameOf(*frame.header, &picture);
    picture.slot = freeAv1Slot(v);
    for (uint32_t i = 0; i < uint32_t(kPrAv1NumRefFrames); ++i) {
        const uint8_t slot = frame.references[i]->valid ? v.av1Slots[i] : kPrGpuAv1NoSlot;
        picture.references[i] = gpuReferenceOf(*frame.references[i], slot);
    }
    // The tiles' data lie within the temporal unit, after their sizes.
    v.av1TileOffsets.clear();
    v.av1TileSizes.clear();
    for (uint32_t i = 0; i < frame.tileCount; ++i) {
        const PrByteView data = frame.tiles[i].data;
        v.av1TileOffsets.push(uint32_t(data.data - bitstream.data));
        v.av1TileSizes.push(uint32_t(data.size));
    }
    picture.bitstream = bitstream;
    picture.frameHeaderOffset = uint32_t(frame.headerOffset);
    picture.tileOffsets = v.av1TileOffsets.data;
    picture.tileSizes = v.av1TileSizes.data;
    picture.tileCount = frame.tileCount;
    PrGpuTexture texture{};
    PrStatus status = prGpuVideoDecodeAv1(v.decoder, &picture, &texture);
    if (status != PrStatus_Ok)
        return status;
    if (v.av1Textures[picture.slot].id != 0)
        prGpuTextureRelease(v.device, v.av1Textures[picture.slot]);
    v.av1Textures[picture.slot] = texture;
    for (uint32_t i = 0; i < uint32_t(kPrAv1NumRefFrames); ++i) {
        if ((frame.header->refreshFrameFlags >> i) & 1)
            v.av1Slots[i] = picture.slot;
    }
    if (frame.header->showFrame)
        showAv1(v, picture.slot, frame, presentation, sink);
    return PrStatus_Ok;
}

// Decodes the frames of a temporal unit. A frame that predicts from a frame that the decoder does not have, as one does
// after a jump on the timeline that did not land on a key frame, passes the unit over.
PrStatus decodeAv1(GpuVideo& v, const PrMediaBufferedFrame* sample, const PrMediaSampleSink* sink) {
    prAv1ParserBegin(v.av1, PrByteView{v.av1Config.data, v.av1Config.count}, sample->bytes, 0);
    for (;;) {
        PrAv1Frame frame{};
        PrStatus status = prAv1ParserNext(v.av1, &frame);
        if (status == PrStatus_NotFound)
            return PrStatus_Ok;
        if (status != PrStatus_Ok)
            return syntaxStatus(status);
        const PrAv1FrameHeader& header = *frame.header;
        if (!header.showExistingFrame) {
            status = decodeAv1Frame(v, frame, sample->bytes, sample->presentation, sink);
            if (status != PrStatus_Ok)
                return status;
            continue;
        }
        // A frame that shows an existing key frame has every slot hold it (AV1 7.21).
        const uint8_t slot = v.av1Slots[header.frameToShowMapIdx];
        if (slot == kPrGpuAv1NoSlot)
            return PrStatus_InvalidData;
        if (header.frameType == PrAv1FrameType_Key) {
            for (uint8_t& av1Slot : v.av1Slots)
                av1Slot = slot;
        }
        showAv1(v, slot, frame, sample->presentation, sink);
    }
}

PrStatus videoDecode(PrMediaSampleDecoder* decoder, const PrMediaBufferedFrame* frame, const PrMediaSampleSink* sink) {
    GpuVideo& v = *static_cast<GpuVideo*>(decoder);
    if (v.codec == PrGpuVideoCodec_Av1)
        return decodeAv1(v, frame, sink);
    return v.codec == PrGpuVideoCodec_H264 ? decodeH264(v, frame, sink) : decodeH265(v, frame, sink);
}

// The pictures decode as they are given, so a jump on the timeline only starts the decoding again.
void videoFlush(PrMediaSampleDecoder* decoder) {
    GpuVideo* v = static_cast<GpuVideo*>(decoder);
    if (v->h264 != nullptr)
        prMediaH264DecoderReset(v->h264);
    if (v->h265 != nullptr)
        prMediaH265DecoderReset(v->h265);
    if (v->av1 != nullptr) {
        prAv1ParserForget(v->av1);
        forgetAv1(*v);
    }
}

// Writes the decoder that an H.264 track's sequence needs: the sequence of the record's first sequence parameter set.
PrStatus describeH264Track(const PrMediaTrackInfo* track, PrGpuVideoDecoderDesc* desc, uint32_t* lengthSize) {
    PrMediaH264Config config{};
    if (!prMediaH264ConfigParse(track->config, &config))
        return PrStatus_InvalidData;
    PrByteView sets[1];
    PrGpuH264Sps sps{};
    if (prMediaH264ConfigParameterSets(track->config, sets, 1) == 0 ||
            prMediaH264SpsParse(sets[0], &sps) != PrStatus_Ok)
        return PrStatus_NotSupported;
    *lengthSize = config.lengthSize;
    return describeH264(sps, desc);
}

// Writes the decoder that an H.265 track's sequence needs: the sequence of the record's first sequence parameter set.
PrStatus describeH265Track(const PrMediaTrackInfo* track, PrGpuVideoDecoderDesc* desc, uint32_t* lengthSize) {
    PrMediaH265Config config{};
    if (!prMediaH265ConfigParse(track->config, &config))
        return PrStatus_InvalidData;
    RawArray<PrByteView> units;
    units.resize(prMediaH265ConfigNalUnits(track->config, nullptr, 0));
    prMediaH265ConfigNalUnits(track->config, units.data, units.count);
    PrStatus status = PrStatus_NotSupported;
    PrGpuH265Sps* sps = allocZeroed<PrGpuH265Sps>();
    for (uint32_t i = 0; i < units.count && status != PrStatus_Ok; ++i) {
        PrByteView unit = units.data[i];
        if (prMediaH265NalType(unit) == PrMediaH265Nal_Sps && prMediaH265NalLayerId(unit) == 0)
            status = prMediaH265SpsParse(unit, sps);
    }
    units.reset();
    if (status == PrStatus_Ok)
        status = describeH265(*sps, desc);
    *lengthSize = config.lengthSize;
    prMemoryFree(sps);
    return status;
}

// Writes the decoder that an AV1 track's sequence needs: the sequence of the sequence header of its record's
// configuration OBUs, which are written to `*config`.
PrStatus describeAv1Track(const PrMediaTrackInfo* track, PrGpuVideoDecoderDesc* desc, PrByteView* config) {
    PrAv1Config record{};
    if (!prAv1ConfigRead(track->config, &record))
        return PrStatus_InvalidData;
    PrAv1SequenceHeader sequence{};
    PrStatus status = prAv1SequenceHeaderRead(record.obus, {}, &sequence);
    if (status != PrStatus_Ok)
        return status == PrStatus_NotFound ? PrStatus_NotSupported : status;
    *config = record.obus;
    return describeAv1(sequence, desc);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prMediaSampleDecoderCreateGpu(const PrMediaTrackInfo* track, PrGpuDevice* device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (track->kind != PrMediaTrackKind_Video)
        return PrStatus_NotSupported;
    bool h264 = prStringStartsWith(track->codec, "avc1") || prStringStartsWith(track->codec, "avc3");
    bool h265 = prStringStartsWith(track->codec, "hvc1") || prStringStartsWith(track->codec, "hev1");
    bool av1 = prStringStartsWith(track->codec, "av01");
    PrGpuVideoDecoderDesc desc{};
    uint32_t lengthSize = 0;
    PrByteView av1Config{};
    PrStatus status = PrStatus_NotSupported;
    if (h264)
        status = describeH264Track(track, &desc, &lengthSize);
    else if (h265)
        status = describeH265Track(track, &desc, &lengthSize);
    else if (av1)
        status = describeAv1Track(track, &desc, &av1Config);
    if (status != PrStatus_Ok)
        return status;
    PrGpuVideoDecoder* decoder = nullptr;
    status = prGpuVideoDecoderCreate(device, &desc, &decoder);
    if (status != PrStatus_Ok)
        return status;
    GpuVideo* v = allocZeroed<GpuVideo>();
    v->name = prGpuDeviceNative(device).kind == PrGpuNativeDeviceKind_D3d12 ? "Direct3D 12 Video" : "Vulkan Video";
    v->destroyFn = videoDestroy;
    v->decodeFn = videoDecode;
    v->flushFn = videoFlush;
    v->device = device;
    v->decoder = decoder;
    v->codec = desc.profile.codec;
    v->lengthSize = lengthSize;
    v->coded = desc.extent;
    v->slots = desc.slots;
    if (h264) {
        v->h264 = prMediaH264DecoderCreate();
        status = prMediaH264DecoderConfigure(v->h264, track->config);
    } else if (h265) {
        v->h265 = prMediaH265DecoderCreate();
        status = prMediaH265DecoderConfigure(v->h265, track->config);
    } else {
        v->av1 = prAv1ParserCreate();
        v->av1Config.append(av1Config.data, uint32_t(av1Config.size));
        forgetAv1(*v);
    }
    if (status != PrStatus_Ok) {
        videoDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

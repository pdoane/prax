// H.265 syntax and the decoding process of picture order counts and reference picture sets (itu-t-h265 7.3, 8.3.1,
// 8.3.2).

#include "pr/media_h265.h"

#include "pr/alloc.h"
#include "pr/media_nal.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"

#include "media/src/media_bits.h"

namespace pr_impl {

using namespace pr;

// A picture of the decoded picture buffer while it is a reference picture.
struct H265Frame {
    uint8_t slot;
    bool longTerm;
    int32_t picOrderCnt;
};

// The state of a decoder (PrMediaH265Decoder).
struct H265Decoder {
    PrGpuH265Vps* PR_NULLABLE vps[kPrMediaH265MaxVps];
    PrGpuH265Sps* PR_NULLABLE sps[kPrMediaH265MaxSps];
    PrGpuH265Pps* PR_NULLABLE pps[kPrMediaH265MaxPps];
    bool started;                       // an IRAP picture began the decoding, and nothing failed since
    bool endOfSequence;                 // the picture after an end of sequence starts the decoding again
    bool skipsRasl;                     // the last IRAP picture started the decoding: its RASL pictures are not decoded

    // The reference pictures, in the order in which they were decoded, and the picture order count of the last picture
    // of TemporalId 0 that was not a RASL, RADL or sub-layer non-reference picture (prevTid0Pic).
    RawArray<H265Frame> frames;
    int32_t prevTid0PicOrderCnt;

    // The last picture's slice segments and parameter sets, which its PrMediaH265Picture points into.
    RawArray<uint8_t> bitstream;
    RawArray<uint32_t> sliceOffsets;
    PrGpuH265Vps activeVps;
    PrGpuH265Sps activeSps;
    PrGpuH265Pps activePps;
};

namespace {

// Returns the bits that a value below `count` takes: Ceil(Log2(count)).
uint32_t ceilLog2(uint32_t count) {
    uint32_t bits = 0;
    while (bits < 32 && (uint64_t(1) << bits) < count)
        ++bits;
    return bits;
}

// ---------------------------------------------------------------------------------------------------------------------
// Profiles, tiers and levels (itu-t-h265 7.3.3)

void readProfileTierLevel(MediaBits& bits, uint32_t maxSubLayersMinus1, PrGpuH265ProfileTierLevel* out) {
    out->generalProfileSpace = uint8_t(bits.u(2));
    out->generalTier = bits.flag();
    out->generalProfileIdc = uint8_t(bits.u(5));
    out->generalProfileCompatibility = 0;
    for (uint32_t j = 0; j < 32; ++j)
        out->generalProfileCompatibility |= bits.read1() << j;
    out->generalProgressiveSource = bits.flag();
    out->generalInterlacedSource = bits.flag();
    out->generalNonPackedConstraint = bits.flag();
    out->generalFrameOnlyConstraint = bits.flag();
    // The constraint flags of the profiles, and general_inbld_flag or its reserved bit.
    bits.u(32);
    bits.u(12);
    out->generalLevelIdc = uint8_t(bits.u(8));
    bool profilePresent[8] = {};
    bool levelPresent[8] = {};
    for (uint32_t i = 0; i < maxSubLayersMinus1; ++i) {
        profilePresent[i] = bits.flag();
        levelPresent[i] = bits.flag();
    }
    if (maxSubLayersMinus1 > 0) {
        for (uint32_t i = maxSubLayersMinus1; i < 8; ++i)
            bits.u(2);
    }
    for (uint32_t i = 0; i < maxSubLayersMinus1; ++i) {
        // A sub-layer's profile is 88 bits, and its level 8.
        if (profilePresent[i]) {
            bits.u(32);
            bits.u(32);
            bits.u(24);
        }
        if (levelPresent[i])
            bits.u(8);
    }
}

// Reads the buffering of the sub-layers (sps_max_dec_pic_buffering_minus1 and its kin), which a sequence or a video
// parameter set gives for each sub-layer or for the highest alone.
void readDecPicBufMgr(MediaBits& bits, uint32_t maxSubLayersMinus1, bool eachSubLayer, PrGpuH265DecPicBufMgr* out) {
    for (uint32_t i = eachSubLayer ? 0 : maxSubLayersMinus1; i <= maxSubLayersMinus1; ++i) {
        out->maxDecPicBuffering[i] = uint8_t(bits.ue(kPrGpuH265MaxDpbSize - 1) + 1);
        out->maxNumReorderPics[i] = uint8_t(bits.ue(kPrGpuH265MaxDpbSize - 1));
        out->maxLatencyIncreasePlus1[i] = bits.ue();
    }
    if (!eachSubLayer) {
        for (uint32_t i = 0; i < maxSubLayersMinus1; ++i) {
            out->maxDecPicBuffering[i] = out->maxDecPicBuffering[maxSubLayersMinus1];
            out->maxNumReorderPics[i] = out->maxNumReorderPics[maxSubLayersMinus1];
            out->maxLatencyIncreasePlus1[i] = out->maxLatencyIncreasePlus1[maxSubLayersMinus1];
        }
    }
}

// Reads past hrd_parameters (itu-t-h265 E.2.2), which the decoding does not use.
void skipHrd(MediaBits& bits, bool commonInfPresent, uint32_t maxSubLayersMinus1) {
    bool nal = false;
    bool vcl = false;
    bool subPic = false;
    if (commonInfPresent) {
        nal = bits.flag();
        vcl = bits.flag();
        if (nal || vcl) {
            subPic = bits.flag();
            if (subPic)
                bits.u(8 + 5 + 1 + 5);
            bits.u(4 + 4);
            if (subPic)
                bits.u(4);
            bits.u(5 + 5 + 5);
        }
    }
    for (uint32_t i = 0; i <= maxSubLayersMinus1 && !bits.failed; ++i) {
        bool fixedGeneral = bits.flag();
        bool fixedWithinCvs = fixedGeneral || bits.flag();
        bool lowDelay = false;
        if (fixedWithinCvs)
            bits.ue();
        else
            lowDelay = bits.flag();
        uint32_t cpbCount = lowDelay ? 1 : bits.ue(31) + 1;
        for (uint32_t layer = 0; layer < uint32_t(nal) + uint32_t(vcl); ++layer) {
            for (uint32_t j = 0; j < cpbCount; ++j) {
                bits.ue();
                bits.ue();
                if (subPic) {
                    bits.ue();
                    bits.ue();
                }
                bits.flag();
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Scaling lists (itu-t-h265 7.3.4, Tables 7-5 and 7-6), in up-right diagonal order

constexpr uint8_t kDefaultIntra[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24,
    22, 22, 24, 24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47,
    65, 70, 65, 88, 88, 115,
};
constexpr uint8_t kDefaultInter[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24,
    24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41,
    54, 54, 54, 71, 71, 91,
};

// Returns list `matrixId` of size `sizeId`, and its DC coefficient for the sizes that have one. The lists of size 3 are
// those of matrixId 0 and 3.
uint8_t* listOf(PrGpuH265ScalingLists& lists, uint32_t sizeId, uint32_t matrixId, uint8_t** dc) {
    *dc = nullptr;
    switch (sizeId) {
        case 0: return lists.list4x4[matrixId];
        case 1: return lists.list8x8[matrixId];
        case 2:
            *dc = &lists.dc16x16[matrixId];
            return lists.list16x16[matrixId];
        default:
            *dc = &lists.dc32x32[matrixId / 3];
            return lists.list32x32[matrixId / 3];
    }
}

// Writes the default list `matrixId` of size `sizeId`: flat for 4x4, and Table 7-6's intra or inter list for the
// others.
void setDefault(PrGpuH265ScalingLists& lists, uint32_t sizeId, uint32_t matrixId) {
    uint8_t* dc = nullptr;
    uint8_t* list = listOf(lists, sizeId, matrixId, &dc);
    if (sizeId == 0)
        prMemFill(list, 16, 16);
    else
        prMemCopy(list, matrixId < 3 ? kDefaultIntra : kDefaultInter, 64);
    if (dc != nullptr)
        *dc = 16;
}

// Writes every default list.
void setDefaults(PrGpuH265ScalingLists* lists) {
    for (uint32_t sizeId = 0; sizeId < 4; ++sizeId) {
        for (uint32_t matrixId = 0; matrixId < 6; matrixId += sizeId == 3 ? 3 : 1)
            setDefault(*lists, sizeId, matrixId);
    }
}

// Reads scaling_list_data, and resolves the lists that it predicts from others or from the defaults.
void readScalingLists(MediaBits& bits, PrGpuH265ScalingLists* lists) {
    for (uint32_t sizeId = 0; sizeId < 4; ++sizeId) {
        uint32_t step = sizeId == 3 ? 3 : 1;
        for (uint32_t matrixId = 0; matrixId < 6 && !bits.failed; matrixId += step) {
            uint8_t* dc = nullptr;
            uint8_t* list = listOf(*lists, sizeId, matrixId, &dc);
            uint32_t count = sizeId == 0 ? 16 : 64;
            if (!bits.flag()) {
                // A delta of zero takes the default list, and another the list `delta` lists back.
                uint32_t delta = bits.ue(matrixId / step);
                if (delta == 0) {
                    setDefault(*lists, sizeId, matrixId);
                } else {
                    uint8_t* refDc = nullptr;
                    const uint8_t* ref = listOf(*lists, sizeId, matrixId - delta * step, &refDc);
                    prMemCopy(list, ref, count);
                    if (dc != nullptr)
                        *dc = *refDc;
                }
                continue;
            }
            int32_t next = 8;
            if (sizeId > 1) {
                next = bits.se(-7, 247) + 8;
                *dc = uint8_t(next);
            }
            for (uint32_t i = 0; i < count; ++i) {
                next = (next + bits.se(-128, 127) + 256) % 256;
                list[i] = uint8_t(next);
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Short-term reference picture sets (itu-t-h265 7.3.7, 7.4.8)

// Reads st_ref_pic_set(stRpsIdx), and derives its pictures. `sets` holds the sequence's sets before it, of which a set
// that the set before it predicts reads one; `count` is num_short_term_ref_pic_sets, which a slice header's own set has
// as its index.
void readShortTermRefPicSet(MediaBits& bits, uint32_t stRpsIdx, uint32_t count, const PrGpuH265ShortTermRefPicSet* sets,
        PrGpuH265ShortTermRefPicSet* out) {
    *out = PrGpuH265ShortTermRefPicSet{};
    out->interRefPicSetPrediction = stRpsIdx != 0 && bits.flag();
    if (!out->interRefPicSetPrediction) {
        uint32_t negatives = bits.ue(kPrGpuH265MaxDpbSize);
        uint32_t positives = bits.ue(kPrGpuH265MaxDpbSize);
        if (negatives + positives > kPrGpuH265MaxDpbSize) {
            bits.failed = true;
            return;
        }
        int32_t poc = 0;
        for (uint32_t i = 0; i < negatives; ++i) {
            poc -= int32_t(bits.ue(32767)) + 1;
            out->deltaPocS0[i] = int16_t(poc < -32768 ? -32768 : poc);
            out->usedByCurrPicS0 = uint16_t(out->usedByCurrPicS0 | (bits.read1() << i));
        }
        poc = 0;
        for (uint32_t i = 0; i < positives; ++i) {
            poc += int32_t(bits.ue(32767)) + 1;
            out->deltaPocS1[i] = int16_t(poc > 32767 ? 32767 : poc);
            out->usedByCurrPicS1 = uint16_t(out->usedByCurrPicS1 | (bits.read1() << i));
        }
        out->numNegativePics = uint8_t(negatives);
        out->numPositivePics = uint8_t(positives);
        return;
    }
    out->deltaIdx = stRpsIdx == count ? bits.ue(stRpsIdx - 1) + 1 : 1;
    out->deltaRpsSign = bits.flag();
    out->absDeltaRps = uint16_t(bits.ue(32767) + 1);
    const PrGpuH265ShortTermRefPicSet& ref = sets[stRpsIdx - out->deltaIdx];
    uint32_t refNegatives = ref.numNegativePics;
    uint32_t refPics = refNegatives + ref.numPositivePics;
    // Picture j of the reference set, of the negatives and then the positives, and the reference set's picture itself
    // as picture refPics.
    for (uint32_t j = 0; j <= refPics; ++j) {
        bool used = bits.flag();
        bool useDelta = used || bits.flag();
        out->usedByCurrPic |= uint32_t(used) << j;
        out->useDelta |= uint32_t(useDelta) << j;
    }
    auto used = [&](uint32_t j) { return (out->usedByCurrPic >> j) & 1; };
    auto useDelta = [&](uint32_t j) { return ((out->useDelta >> j) & 1) != 0; };
    int32_t deltaRps = (out->deltaRpsSign ? -1 : 1) * int32_t(out->absDeltaRps);
    uint32_t i = 0;
    auto addS0 = [&](int32_t poc, uint32_t usedBit) {
        if (i < kPrGpuH265MaxDpbSize) {
            out->deltaPocS0[i] = int16_t(poc);
            out->usedByCurrPicS0 = uint16_t(out->usedByCurrPicS0 | (usedBit << i));
        }
        ++i;
    };
    for (int32_t j = int32_t(ref.numPositivePics) - 1; j >= 0; --j) {
        int32_t poc = ref.deltaPocS1[j] + deltaRps;
        if (poc < 0 && useDelta(refNegatives + uint32_t(j)))
            addS0(poc, used(refNegatives + uint32_t(j)));
    }
    if (deltaRps < 0 && useDelta(refPics))
        addS0(deltaRps, used(refPics));
    for (uint32_t j = 0; j < refNegatives; ++j) {
        int32_t poc = ref.deltaPocS0[j] + deltaRps;
        if (poc < 0 && useDelta(j))
            addS0(poc, used(j));
    }
    uint32_t negatives = i;
    i = 0;
    auto addS1 = [&](int32_t poc, uint32_t usedBit) {
        if (i < kPrGpuH265MaxDpbSize) {
            out->deltaPocS1[i] = int16_t(poc);
            out->usedByCurrPicS1 = uint16_t(out->usedByCurrPicS1 | (usedBit << i));
        }
        ++i;
    };
    for (int32_t j = int32_t(refNegatives) - 1; j >= 0; --j) {
        int32_t poc = ref.deltaPocS0[j] + deltaRps;
        if (poc > 0 && useDelta(uint32_t(j)))
            addS1(poc, used(uint32_t(j)));
    }
    if (deltaRps > 0 && useDelta(refPics))
        addS1(deltaRps, used(refPics));
    for (uint32_t j = 0; j < ref.numPositivePics; ++j) {
        int32_t poc = ref.deltaPocS1[j] + deltaRps;
        if (poc > 0 && useDelta(refNegatives + j))
            addS1(poc, used(refNegatives + j));
    }
    if (negatives + i > kPrGpuH265MaxDpbSize) {
        bits.failed = true;
        return;
    }
    out->numNegativePics = uint8_t(negatives);
    out->numPositivePics = uint8_t(i);
}

// ---------------------------------------------------------------------------------------------------------------------
// Usability information (itu-t-h265 E.2.1)

void readVui(MediaBits& bits, uint32_t maxSubLayersMinus1, PrGpuH265Vui* vui) {
    vui->aspectRatioInfoPresent = bits.flag();
    if (vui->aspectRatioInfoPresent) {
        vui->aspectRatioIdc = uint8_t(bits.u(8));
        if (vui->aspectRatioIdc == 255) {
            vui->sarWidth = uint16_t(bits.u(16));
            vui->sarHeight = uint16_t(bits.u(16));
        }
    }
    vui->overscanInfoPresent = bits.flag();
    if (vui->overscanInfoPresent)
        vui->overscanAppropriate = bits.flag();
    vui->videoFormat = 5;
    vui->colourPrimaries = 2;
    vui->transferCharacteristics = 2;
    vui->matrixCoeffs = 2;
    vui->videoSignalTypePresent = bits.flag();
    if (vui->videoSignalTypePresent) {
        vui->videoFormat = uint8_t(bits.u(3));
        vui->videoFullRange = bits.flag();
        vui->colourDescriptionPresent = bits.flag();
        if (vui->colourDescriptionPresent) {
            vui->colourPrimaries = uint8_t(bits.u(8));
            vui->transferCharacteristics = uint8_t(bits.u(8));
            vui->matrixCoeffs = uint8_t(bits.u(8));
        }
    }
    vui->chromaLocInfoPresent = bits.flag();
    if (vui->chromaLocInfoPresent) {
        vui->chromaSampleLocTypeTopField = uint8_t(bits.ue(5));
        vui->chromaSampleLocTypeBottomField = uint8_t(bits.ue(5));
    }
    vui->neutralChromaIndication = bits.flag();
    vui->fieldSeq = bits.flag();
    vui->frameFieldInfoPresent = bits.flag();
    vui->defaultDisplayWindow = bits.flag();
    if (vui->defaultDisplayWindow) {
        vui->defDispWinLeftOffset = bits.ue();
        vui->defDispWinRightOffset = bits.ue();
        vui->defDispWinTopOffset = bits.ue();
        vui->defDispWinBottomOffset = bits.ue();
    }
    vui->timingInfoPresent = bits.flag();
    if (vui->timingInfoPresent) {
        vui->numUnitsInTick = bits.u(32);
        vui->timeScale = bits.u(32);
        vui->pocProportionalToTiming = bits.flag();
        if (vui->pocProportionalToTiming)
            vui->numTicksPocDiffOne = bits.ue() + 1;
        vui->hrdParametersPresent = bits.flag();
        if (vui->hrdParametersPresent)
            skipHrd(bits, true, maxSubLayersMinus1);
    }
    vui->bitstreamRestriction = bits.flag();
    if (vui->bitstreamRestriction) {
        vui->tilesFixedStructure = bits.flag();
        vui->motionVectorsOverPicBoundaries = bits.flag();
        vui->restrictedRefPicLists = bits.flag();
        vui->minSpatialSegmentationIdc = uint16_t(bits.ue(4095));
        vui->maxBytesPerPicDenom = uint8_t(bits.ue(16));
        vui->maxBitsPerMinCuDenom = uint8_t(bits.ue(16));
        vui->log2MaxMvLengthHorizontal = uint8_t(bits.ue(15));
        vui->log2MaxMvLengthVertical = uint8_t(bits.ue(15));
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoding

// Returns true for the types of an IRAP picture.
bool isIrap(uint8_t type) {
    return type >= PrMediaH265Nal_BlaWLp && type <= 23;
}

bool isIdr(uint8_t type) {
    return type == PrMediaH265Nal_IdrWRadl || type == PrMediaH265Nal_IdrNLp;
}

// Returns true for the types of the slice segments that the decoding takes: those of the standard's pictures, and none
// of the reserved types.
bool isPicture(uint8_t type) {
    return type <= PrMediaH265Nal_RaslR || (type >= PrMediaH265Nal_BlaWLp && type <= PrMediaH265Nal_Cra);
}

// Returns the tables of a decoder's parameter sets, as the parsers take them.
const PrGpuH265Sps* PR_NULLABLE const* spsTable(const H265Decoder* d) {
    return const_cast<const PrGpuH265Sps* PR_NULLABLE const*>(d->sps);
}

const PrGpuH265Pps* PR_NULLABLE const* ppsTable(const H265Decoder* d) {
    return const_cast<const PrGpuH265Pps* PR_NULLABLE const*>(d->pps);
}

// Forgets the reference pictures and the counts' state, so that the decoding starts from the next IRAP picture.
void restart(H265Decoder* d) {
    d->frames.clear();
    d->started = false;
    d->endOfSequence = false;
    d->skipsRasl = false;
    d->prevTid0PicOrderCnt = 0;
}

// Holds `set` under its id in `table`.
template <typename Set>
void hold(Set* PR_NULLABLE& held, const Set& set) {
    if (held == nullptr)
        held = allocZeroed<Set>();
    *held = set;
}

// Takes a parameter set NAL unit into the decoder's tables.
PrStatus takeParameterSet(H265Decoder* d, PrByteView nal) {
    uint8_t type = prMediaH265NalType(nal);
    PrStatus status = PrStatus_Ok;
    if (type == PrMediaH265Nal_Vps) {
        PrGpuH265Vps parsed{};
        status = prMediaH265VpsParse(nal, &parsed);
        if (status == PrStatus_Ok)
            hold(d->vps[parsed.id], parsed);
    } else if (type == PrMediaH265Nal_Sps) {
        PrGpuH265Sps* parsed = allocZeroed<PrGpuH265Sps>();
        status = prMediaH265SpsParse(nal, parsed);
        if (status == PrStatus_Ok)
            hold(d->sps[parsed->id], *parsed);
        prMemoryFree(parsed);
    } else {
        PrGpuH265Pps parsed{};
        status = prMediaH265PpsParse(nal, &parsed);
        if (status == PrStatus_Ok)
            hold(d->pps[parsed.id], parsed);
    }
    return status;
}

// Gathers the access unit's slice segments into the decoder's bitstream, and writes the first one's header and whether
// every slice is an I slice. Returns Ok with no slices for an access unit of no picture.
PrStatus gatherSlices(H265Decoder* d, PrByteView accessUnit, uint32_t lengthSize, PrMediaH265SliceHeader* first, bool* intra) {
    d->bitstream.clear();
    d->sliceOffsets.clear();
    *intra = true;
    size_t offset = 0;
    PrByteView nal{};
    while (prMediaNalNext(accessUnit, lengthSize, &offset, &nal)) {
        uint8_t type = prMediaH265NalType(nal);
        // The layers above the base layer are of the multilayer extensions, which the decoding passes over.
        if (type == 0xff || prMediaH265NalLayerId(nal) != 0)
            continue;
        if (type == PrMediaH265Nal_Vps || type == PrMediaH265Nal_Sps || type == PrMediaH265Nal_Pps) {
            PrStatus status = takeParameterSet(d, nal);
            if (status != PrStatus_Ok)
                return status;
            continue;
        }
        if (type == PrMediaH265Nal_EndOfSequence || type == PrMediaH265Nal_EndOfBitstream) {
            d->endOfSequence = true;
            continue;
        }
        if (!isPicture(type))
            continue;
        PrMediaH265SliceHeader header{};
        PrStatus status = prMediaH265SliceHeaderParse(nal, spsTable(d), ppsTable(d), &header);
        if (status != PrStatus_Ok)
            return status;
        if (d->sliceOffsets.count == 0) {
            if (!header.firstSliceSegmentInPic)
                return PrStatus_InvalidData;
            *first = header;
        }
        // A dependent slice segment is of the slice before it.
        if (!header.dependentSliceSegment && header.sliceType != 2)
            *intra = false;
        d->sliceOffsets.push(d->bitstream.count);
        const uint8_t startCode[3] = {0, 0, 1};
        d->bitstream.append(startCode, 3);
        d->bitstream.append(nal.data, uint32_t(nal.size));
    }
    return PrStatus_Ok;
}

// Returns the index of the reference frame of picture order count `poc`, or of its LSBs `mask` alone, that is not
// long-term if `shortTerm`, or UINT32_MAX.
uint32_t frameOf(const H265Decoder* d, int32_t poc, uint32_t mask, bool shortTerm) {
    for (uint32_t i = 0; i < d->frames.count; ++i) {
        const H265Frame& f = d->frames.data[i];
        if ((uint32_t(f.picOrderCnt) & mask) == (uint32_t(poc) & mask) && !(shortTerm && f.longTerm))
            return i;
    }
    return UINT32_MAX;
}

// Returns a slot that no reference frame holds, or kPrGpuH265NoReference if all `slots` are held.
uint8_t freeSlot(const H265Decoder* d, uint32_t slots) {
    for (uint32_t slot = 0; slot < slots; ++slot) {
        bool held = false;
        for (uint32_t i = 0; i < d->frames.count && !held; ++i)
            held = d->frames.data[i].slot == slot;
        if (!held)
            return uint8_t(slot);
    }
    return kPrGpuH265NoReference;
}

// A list of a reference picture set: the frames' indices, before the frames that the set leaves out go.
struct RpsList {
    uint32_t frames[kPrGpuH265MaxDpbSize];
    uint32_t count;
};

// Decodes the access unit's picture. Called with the slices gathered.
PrStatus decodePicture(H265Decoder* d, const PrMediaH265SliceHeader& h, bool intra, PrMediaH265Picture* out) {
    const PrGpuH265Pps& pps = *d->pps[h.ppsId];
    const PrGpuH265Sps& sps = *d->sps[pps.spsId];
    const PrGpuH265Vps* vps = d->vps[sps.vpsId];
    if (vps == nullptr)
        return PrStatus_InvalidData;
    uint8_t type = h.nalUnitType;
    bool irap = isIrap(type);
    bool idr = isIdr(type);
    bool bla = type >= PrMediaH265Nal_BlaWLp && type <= PrMediaH265Nal_BlaNLp;
    if (!d->started && !irap)
        return PrStatus_Ok;
    // NoRaslOutputFlag (8.1.3): an IRAP picture that starts the decoding has none of the pictures that its RASL
    // pictures predict from.
    bool noRaslOutput = idr || bla || !d->started || d->endOfSequence;
    if (irap) {
        d->skipsRasl = noRaslOutput;
        d->started = true;
        d->endOfSequence = false;
    }
    bool rasl = type == PrMediaH265Nal_RaslN || type == PrMediaH265Nal_RaslR;
    if (rasl && d->skipsRasl)
        return PrStatus_Ok;

    // The picture order count (8.3.1).
    uint32_t maxLsb = 1u << sps.log2MaxPicOrderCntLsb;
    int32_t msb = 0;
    if (!irap || !noRaslOutput) {
        int32_t prevLsb = int32_t(uint32_t(d->prevTid0PicOrderCnt) & (maxLsb - 1));
        int32_t prevMsb = d->prevTid0PicOrderCnt - prevLsb;
        int32_t lsb = int32_t(h.picOrderCntLsb);
        int32_t half = int32_t(maxLsb / 2);
        msb = prevMsb;
        if (lsb < prevLsb && prevLsb - lsb >= half)
            msb = prevMsb + int32_t(maxLsb);
        else if (lsb > prevLsb && lsb - prevLsb > half)
            msb = prevMsb - int32_t(maxLsb);
    }
    int32_t poc = msb + int32_t(h.picOrderCntLsb);

    // The reference picture set (8.3.2): the frames that it names, of which the picture predicts from those of the Curr
    // lists, and those of the Foll lists that the pictures after it may. Every other frame goes.
    if (irap && noRaslOutput)
        d->frames.clear();
    RpsList stCurrBefore{};
    RpsList stCurrAfter{};
    RpsList ltCurr{};
    bool keep[kPrGpuH265MaxDpbSize + 1] = {};
    if (!idr) {
        const PrGpuH265ShortTermRefPicSet& st =
            h.shortTermRefPicSetSps ? sps.shortTermRefPicSets[h.shortTermRefPicSetIdx] : h.shortTermRefPicSet;
        // The long-term pictures first, which a short-term picture of the same count does not take.
        for (uint32_t i = 0; i < h.numLongTerms; ++i) {
            const PrMediaH265LongTerm& lt = h.longTerms[i];
            int32_t ltPoc = int32_t(lt.pocLsb);
            uint32_t mask = maxLsb - 1;
            if (lt.deltaPocMsbPresent) {
                ltPoc += poc - int32_t(lt.deltaPocMsbCycle * maxLsb) - int32_t(uint32_t(poc) & (maxLsb - 1));
                mask = UINT32_MAX;
            }
            uint32_t frame = frameOf(d, ltPoc, mask, false);
            if (frame == UINT32_MAX) {
                if (lt.usedByCurrPic)
                    return PrStatus_InvalidData;
                continue;
            }
            d->frames.data[frame].longTerm = true;
            keep[frame] = true;
            if (lt.usedByCurrPic && ltCurr.count < 8)
                ltCurr.frames[ltCurr.count++] = frame;
        }
        for (uint32_t i = 0; i < uint32_t(st.numNegativePics) + st.numPositivePics; ++i) {
            bool negative = i < st.numNegativePics;
            uint32_t j = negative ? i : i - st.numNegativePics;
            int32_t delta = negative ? st.deltaPocS0[j] : st.deltaPocS1[j];
            bool used = (((negative ? st.usedByCurrPicS0 : st.usedByCurrPicS1) >> j) & 1) != 0;
            uint32_t frame = frameOf(d, poc + delta, UINT32_MAX, true);
            if (frame == UINT32_MAX) {
                if (used)
                    return PrStatus_InvalidData;
                continue;
            }
            keep[frame] = true;
            RpsList& list = negative ? stCurrBefore : stCurrAfter;
            if (used && list.count < 8)
                list.frames[list.count++] = frame;
        }
    }

    // The frames that the set keeps, in the order of the buffer, and the lists as indices of them.
    uint8_t indexOf[kPrGpuH265MaxDpbSize + 1];
    uint32_t kept = 0;
    for (uint32_t i = 0; i < d->frames.count; ++i) {
        if (keep[i]) {
            indexOf[i] = uint8_t(kept);
            d->frames.data[kept++] = d->frames.data[i];
        }
    }
    d->frames.resize(kept);
    uint32_t slots = sps.decPicBufMgr.maxDecPicBuffering[sps.maxSubLayers - 1];
    if (kept >= slots || kept > kPrGpuH265MaxReferences)
        return PrStatus_InvalidData;
    uint8_t slot = freeSlot(d, slots);
    if (slot == kPrGpuH265NoReference)
        return PrStatus_InvalidData;

    d->activeVps = *vps;
    d->activeSps = sps;
    d->activePps = pps;
    uint16_t stBits = 0;
    uint8_t refDeltaPocs = 0;
    if (!h.shortTermRefPicSetSps && !idr) {
        stBits = h.shortTermRefPicSetBits;
        if (h.shortTermRefPicSet.interRefPicSetPrediction) {
            const PrGpuH265ShortTermRefPicSet& ref =
                sps.shortTermRefPicSets[sps.numShortTermRefPicSets - h.shortTermRefPicSet.deltaIdx];
            refDeltaPocs = uint8_t(ref.numNegativePics + ref.numPositivePics);
        }
    }
    *out = PrMediaH265Picture{
        .decode = PrGpuH265Picture{
            .vps = &d->activeVps,
            .sps = &d->activeSps,
            .pps = &d->activePps,
            .irap = irap,
            .idr = idr,
            .intra = intra,
            .shortTermRefPicSetSps = h.shortTermRefPicSetSps,
            .picOrderCnt = poc,
            .numBitsForShortTermRefPicSetInSlice = stBits,
            .numDeltaPocsOfRefRpsIdx = refDeltaPocs,
            .slot = slot,
            .bitstream = PrByteView{d->bitstream.data, d->bitstream.count},
            .sliceOffsets = d->sliceOffsets.data,
            .sliceCount = d->sliceOffsets.count,
        },
        .header = h,
        .slots = uint8_t(slots),
    };
    PrGpuH265Picture& decode = out->decode;
    for (uint32_t i = 0; i < kept; ++i) {
        const H265Frame& f = d->frames.data[i];
        decode.references[decode.referenceCount++] =
            PrGpuH265Reference{.slot = f.slot, .longTerm = f.longTerm, .picOrderCnt = f.picOrderCnt};
    }
    prMemFill(decode.stCurrBefore, kPrGpuH265NoReference, sizeof(decode.stCurrBefore));
    prMemFill(decode.stCurrAfter, kPrGpuH265NoReference, sizeof(decode.stCurrAfter));
    prMemFill(decode.ltCurr, kPrGpuH265NoReference, sizeof(decode.ltCurr));
    for (uint32_t i = 0; i < stCurrBefore.count; ++i)
        decode.stCurrBefore[i] = indexOf[stCurrBefore.frames[i]];
    for (uint32_t i = 0; i < stCurrAfter.count; ++i)
        decode.stCurrAfter[i] = indexOf[stCurrAfter.frames[i]];
    for (uint32_t i = 0; i < ltCurr.count; ++i)
        decode.ltCurr[i] = indexOf[ltCurr.frames[i]];

    // The picture is a short-term reference picture once it is decoded (8.3.2), and the counts of the pictures after it
    // follow it where it is of TemporalId 0 and no RASL, RADL or sub-layer non-reference picture.
    d->frames.push(H265Frame{.slot = slot, .longTerm = false, .picOrderCnt = poc});
    bool subLayerNonReference = type <= 14 && type % 2 == 0;
    bool leading = type >= PrMediaH265Nal_RadlN && type <= PrMediaH265Nal_RaslR;
    if (h.temporalId == 0 && !subLayerNonReference && !leading)
        d->prevTid0PicOrderCnt = poc;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr;
using namespace pr_impl;

// The decoder is its state.
struct PrMediaH265Decoder : H265Decoder {};

// ---------------------------------------------------------------------------------------------------------------------
// NAL units

uint8_t prMediaH265NalType(PrByteView nal) {
    return nal.size >= 2 ? uint8_t((nal.data[0] >> 1) & 0x3f) : uint8_t(0xff);
}

uint8_t prMediaH265NalLayerId(PrByteView nal) {
    return nal.size >= 2 ? uint8_t(((nal.data[0] & 1) << 5) | (nal.data[1] >> 3)) : uint8_t(0);
}

uint8_t prMediaH265NalTemporalId(PrByteView nal) {
    uint8_t plus1 = nal.size >= 2 ? uint8_t(nal.data[1] & 7) : uint8_t(1);
    return plus1 != 0 ? uint8_t(plus1 - 1) : uint8_t(0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoder configuration records

bool prMediaH265ConfigParse(PrByteView record, PrMediaH265Config* out) {
    *out = PrMediaH265Config{};
    const uint8_t* b = record.data;
    if (record.size < 23 || b[0] != 1)
        return false;
    uint32_t compatibility = uint32_t(b[2]) << 24 | uint32_t(b[3]) << 16 | uint32_t(b[4]) << 8 | b[5];
    for (uint32_t j = 0; j < 32; ++j)
        out->profileCompatibility |= ((compatibility >> (31 - j)) & 1) << j;
    out->profileSpace = uint8_t(b[1] >> 6);
    out->tier = (b[1] & 0x20) != 0;
    out->profileIdc = uint8_t(b[1] & 0x1f);
    out->levelIdc = b[12];
    out->chromaFormatIdc = uint8_t(b[16] & 3);
    out->bitDepthLuma = uint8_t((b[17] & 7) + 8);
    out->bitDepthChroma = uint8_t((b[18] & 7) + 8);
    out->lengthSize = uint8_t((b[21] & 3) + 1);
    return out->lengthSize != 3 && prMediaH265ConfigNalUnits(record, nullptr, 0) != 0;
}

uint32_t prMediaH265ConfigNalUnits(PrByteView record, PrByteView* PR_NULLABLE out, uint32_t capacity) {
    if (record.size < 23)
        return 0;
    const uint8_t* b = record.data;
    size_t at = 23;
    uint32_t count = 0;
    for (uint32_t array = 0; array < b[22]; ++array) {
        if (at + 3 > record.size)
            return 0;
        uint32_t units = uint32_t(b[at + 1]) << 8 | b[at + 2];
        at += 3;
        for (uint32_t i = 0; i < units; ++i) {
            if (at + 2 > record.size)
                return 0;
            size_t size = size_t(b[at]) << 8 | b[at + 1];
            at += 2;
            if (at + size > record.size)
                return 0;
            if (out != nullptr && count < capacity)
                out[count] = PrByteView{b + at, size};
            ++count;
            at += size;
        }
    }
    return count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Parameter sets

PrStatus prMediaH265VpsParse(PrByteView nal, PrGpuH265Vps* out) {
    *out = PrGpuH265Vps{};
    if (prMediaH265NalType(nal) != PrMediaH265Nal_Vps)
        return PrStatus_InvalidData;
    MediaBits bits(nal, 2);
    out->id = uint8_t(bits.u(4));
    bits.u(2);                          // vps_base_layer_internal_flag, vps_base_layer_available_flag
    bits.u(6);                          // vps_max_layers_minus1
    uint32_t maxSubLayersMinus1 = bits.u(3);
    if (maxSubLayersMinus1 >= kPrGpuH265MaxSubLayers)
        return PrStatus_InvalidData;
    out->maxSubLayers = uint8_t(maxSubLayersMinus1 + 1);
    out->temporalIdNesting = bits.flag();
    bits.u(16);                         // vps_reserved_0xffff_16bits
    readProfileTierLevel(bits, maxSubLayersMinus1, &out->profileTierLevel);
    out->subLayerOrderingInfoPresent = bits.flag();
    readDecPicBufMgr(bits, maxSubLayersMinus1, out->subLayerOrderingInfoPresent, &out->decPicBufMgr);
    uint32_t maxLayerId = bits.u(6);
    uint32_t layerSets = bits.ue(1023) + 1;
    for (uint32_t i = 1; i < layerSets && !bits.failed; ++i) {
        for (uint32_t j = 0; j <= maxLayerId; ++j)
            bits.flag();
    }
    out->timingInfoPresent = bits.flag();
    if (out->timingInfoPresent) {
        out->numUnitsInTick = bits.u(32);
        out->timeScale = bits.u(32);
        out->pocProportionalToTiming = bits.flag();
        if (out->pocProportionalToTiming)
            out->numTicksPocDiffOne = bits.ue() + 1;
        // The hypothetical reference decoders that follow are not read.
    }
    return bits.failed ? PrStatus_InvalidData : PrStatus_Ok;
}

PrStatus prMediaH265SpsParse(PrByteView nal, PrGpuH265Sps* out) {
    *out = PrGpuH265Sps{};
    if (prMediaH265NalType(nal) != PrMediaH265Nal_Sps)
        return PrStatus_InvalidData;
    if (prMediaH265NalLayerId(nal) != 0)
        return PrStatus_NotSupported;
    MediaBits bits(nal, 2);
    out->vpsId = uint8_t(bits.u(4));
    uint32_t maxSubLayersMinus1 = bits.u(3);
    if (maxSubLayersMinus1 >= kPrGpuH265MaxSubLayers)
        return PrStatus_InvalidData;
    out->maxSubLayers = uint8_t(maxSubLayersMinus1 + 1);
    out->temporalIdNesting = bits.flag();
    readProfileTierLevel(bits, maxSubLayersMinus1, &out->profileTierLevel);
    out->id = uint8_t(bits.ue(kPrMediaH265MaxSps - 1));
    out->chromaFormatIdc = uint8_t(bits.ue(3));
    if (out->chromaFormatIdc == 3)
        out->separateColourPlane = bits.flag();
    out->picWidthInLumaSamples = bits.ue(16888);
    out->picHeightInLumaSamples = bits.ue(16888);
    out->conformanceWindow = bits.flag();
    if (out->conformanceWindow) {
        out->confWinLeftOffset = bits.ue();
        out->confWinRightOffset = bits.ue();
        out->confWinTopOffset = bits.ue();
        out->confWinBottomOffset = bits.ue();
    }
    out->bitDepthLuma = uint8_t(bits.ue(8) + 8);
    out->bitDepthChroma = uint8_t(bits.ue(8) + 8);
    out->log2MaxPicOrderCntLsb = uint8_t(bits.ue(12) + 4);
    out->subLayerOrderingInfoPresent = bits.flag();
    readDecPicBufMgr(bits, maxSubLayersMinus1, out->subLayerOrderingInfoPresent, &out->decPicBufMgr);
    out->log2MinLumaCodingBlockSize = uint8_t(bits.ue(3) + 3);
    out->log2DiffMaxMinLumaCodingBlockSize = uint8_t(bits.ue(3));
    out->log2MinLumaTransformBlockSize = uint8_t(bits.ue(3) + 2);
    out->log2DiffMaxMinLumaTransformBlockSize = uint8_t(bits.ue(3));
    out->maxTransformHierarchyDepthInter = uint8_t(bits.ue(4));
    out->maxTransformHierarchyDepthIntra = uint8_t(bits.ue(4));
    out->scalingListEnabled = bits.flag();
    if (out->scalingListEnabled) {
        setDefaults(&out->scalingLists);
        out->scalingListDataPresent = bits.flag();
        if (out->scalingListDataPresent)
            readScalingLists(bits, &out->scalingLists);
    }
    out->ampEnabled = bits.flag();
    out->sampleAdaptiveOffsetEnabled = bits.flag();
    out->pcmEnabled = bits.flag();
    if (out->pcmEnabled) {
        out->pcmSampleBitDepthLuma = uint8_t(bits.u(4) + 1);
        out->pcmSampleBitDepthChroma = uint8_t(bits.u(4) + 1);
        out->log2MinPcmLumaCodingBlockSize = uint8_t(bits.ue(2) + 3);
        out->log2DiffMaxMinPcmLumaCodingBlockSize = uint8_t(bits.ue(2));
        out->pcmLoopFilterDisabled = bits.flag();
    }
    uint32_t sets = bits.ue(kPrGpuH265MaxShortTermRefPicSets);
    out->numShortTermRefPicSets = uint8_t(sets);
    for (uint32_t i = 0; i < sets && !bits.failed; ++i)
        readShortTermRefPicSet(bits, i, sets, out->shortTermRefPicSets, &out->shortTermRefPicSets[i]);
    out->longTermRefPicsPresent = bits.flag();
    if (out->longTermRefPicsPresent) {
        out->numLongTermRefPicsSps = uint8_t(bits.ue(kPrGpuH265MaxLongTermRefPicsSps));
        for (uint32_t i = 0; i < out->numLongTermRefPicsSps; ++i) {
            out->ltRefPicPocLsbSps[i] = bits.u(out->log2MaxPicOrderCntLsb);
            out->usedByCurrPicLtSps |= bits.read1() << i;
        }
    }
    out->temporalMvpEnabled = bits.flag();
    out->strongIntraSmoothingEnabled = bits.flag();
    if (bits.failed)
        return PrStatus_InvalidData;
    // Usability information that is cut short is left out, as the decoding reads none of it.
    out->vuiParametersPresent = bits.flag();
    if (out->vuiParametersPresent) {
        readVui(bits, maxSubLayersMinus1, &out->vui);
        if (bits.failed) {
            out->vuiParametersPresent = false;
            out->vui = PrGpuH265Vui{};
            return PrStatus_Ok;
        }
    }
    out->extensionPresent = bits.flag();
    if (out->extensionPresent) {
        out->rangeExtension = bits.flag();
        bits.u(7);                      // the multilayer, 3D and screen content flags, and sps_extension_4bits
        if (out->rangeExtension) {
            out->transformSkipRotationEnabled = bits.flag();
            out->transformSkipContextEnabled = bits.flag();
            out->implicitRdpcmEnabled = bits.flag();
            out->explicitRdpcmEnabled = bits.flag();
            out->extendedPrecisionProcessing = bits.flag();
            out->intraSmoothingDisabled = bits.flag();
            out->highPrecisionOffsetsEnabled = bits.flag();
            out->persistentRiceAdaptationEnabled = bits.flag();
            out->cabacBypassAlignmentEnabled = bits.flag();
        }
    }
    if (bits.failed)
        return PrStatus_InvalidData;
    return out->picWidthInLumaSamples != 0 && out->picHeightInLumaSamples != 0 ? PrStatus_Ok : PrStatus_InvalidData;
}

PrStatus prMediaH265PpsParse(PrByteView nal, PrGpuH265Pps* out) {
    *out = PrGpuH265Pps{};
    if (prMediaH265NalType(nal) != PrMediaH265Nal_Pps)
        return PrStatus_InvalidData;
    MediaBits bits(nal, 2);
    out->id = uint8_t(bits.ue(kPrMediaH265MaxPps - 1));
    out->spsId = uint8_t(bits.ue(kPrMediaH265MaxSps - 1));
    out->dependentSliceSegmentsEnabled = bits.flag();
    out->outputFlagPresent = bits.flag();
    out->numExtraSliceHeaderBits = uint8_t(bits.u(3));
    out->signDataHidingEnabled = bits.flag();
    out->cabacInitPresent = bits.flag();
    out->numRefIdxL0DefaultActive = uint8_t(bits.ue(14) + 1);
    out->numRefIdxL1DefaultActive = uint8_t(bits.ue(14) + 1);
    out->initQpMinus26 = int8_t(bits.se(-62, 25));
    out->constrainedIntraPred = bits.flag();
    out->transformSkipEnabled = bits.flag();
    out->cuQpDeltaEnabled = bits.flag();
    if (out->cuQpDeltaEnabled)
        out->diffCuQpDeltaDepth = uint8_t(bits.ue(6));
    out->cbQpOffset = int8_t(bits.se(-12, 12));
    out->crQpOffset = int8_t(bits.se(-12, 12));
    out->sliceChromaQpOffsetsPresent = bits.flag();
    out->weightedPred = bits.flag();
    out->weightedBipred = bits.flag();
    out->transquantBypassEnabled = bits.flag();
    out->tilesEnabled = bits.flag();
    out->entropyCodingSyncEnabled = bits.flag();
    out->numTileColumns = 1;
    out->numTileRows = 1;
    out->loopFilterAcrossTilesEnabled = true;
    out->uniformSpacing = true;
    if (out->tilesEnabled) {
        out->numTileColumns = uint8_t(bits.ue(kPrGpuH265MaxTileColumns - 1) + 1);
        out->numTileRows = uint8_t(bits.ue(kPrGpuH265MaxTileRows - 1) + 1);
        out->uniformSpacing = bits.flag();
        if (!out->uniformSpacing) {
            for (uint32_t i = 0; i + 1 < out->numTileColumns; ++i)
                out->columnWidth[i] = uint16_t(bits.ue(65534) + 1);
            for (uint32_t i = 0; i + 1 < out->numTileRows; ++i)
                out->rowHeight[i] = uint16_t(bits.ue(65534) + 1);
        }
        out->loopFilterAcrossTilesEnabled = bits.flag();
    }
    out->loopFilterAcrossSlicesEnabled = bits.flag();
    out->deblockingFilterControlPresent = bits.flag();
    if (out->deblockingFilterControlPresent) {
        out->deblockingFilterOverrideEnabled = bits.flag();
        out->deblockingFilterDisabled = bits.flag();
        if (!out->deblockingFilterDisabled) {
            out->betaOffsetDiv2 = int8_t(bits.se(-6, 6));
            out->tcOffsetDiv2 = int8_t(bits.se(-6, 6));
        }
    }
    out->scalingListDataPresent = bits.flag();
    if (out->scalingListDataPresent) {
        setDefaults(&out->scalingLists);
        readScalingLists(bits, &out->scalingLists);
    }
    out->listsModificationPresent = bits.flag();
    out->log2ParallelMergeLevel = uint8_t(bits.ue(4) + 2);
    out->sliceSegmentHeaderExtensionPresent = bits.flag();
    out->extensionPresent = bits.flag();
    if (out->extensionPresent) {
        out->rangeExtension = bits.flag();
        bits.u(7);                      // the multilayer, 3D and screen content flags, and pps_extension_4bits
        if (out->rangeExtension) {
            if (out->transformSkipEnabled)
                out->log2MaxTransformSkipBlockSize = uint8_t(bits.ue(3) + 2);
            out->crossComponentPredictionEnabled = bits.flag();
            out->chromaQpOffsetListEnabled = bits.flag();
            if (out->chromaQpOffsetListEnabled) {
                out->diffCuChromaQpOffsetDepth = uint8_t(bits.ue(4));
                out->chromaQpOffsetListLen = uint8_t(bits.ue(5) + 1);
                for (uint32_t i = 0; i < out->chromaQpOffsetListLen; ++i) {
                    out->cbQpOffsetList[i] = int8_t(bits.se(-12, 12));
                    out->crQpOffsetList[i] = int8_t(bits.se(-12, 12));
                }
            }
            out->log2SaoOffsetScaleLuma = uint8_t(bits.ue(6));
            out->log2SaoOffsetScaleChroma = uint8_t(bits.ue(6));
        }
    }
    return bits.failed ? PrStatus_InvalidData : PrStatus_Ok;
}

PrUVec2 prMediaH265CodedExtent(const PrGpuH265Sps* sps) {
    return PrUVec2{sps->picWidthInLumaSamples, sps->picHeightInLumaSamples};
}

PrUVec2 prMediaH265DisplayExtent(const PrGpuH265Sps* sps) {
    PrUVec2 coded = prMediaH265CodedExtent(sps);
    if (!sps->conformanceWindow)
        return coded;
    // The window counts in chroma samples (SubWidthC and SubHeightC).
    uint32_t unitX = 1;
    uint32_t unitY = 1;
    if (!sps->separateColourPlane && sps->chromaFormatIdc != 0) {
        unitX = sps->chromaFormatIdc == 3 ? 1 : 2;
        unitY = sps->chromaFormatIdc == 1 ? 2 : 1;
    }
    uint64_t cropX = uint64_t(unitX) * (uint64_t(sps->confWinLeftOffset) + sps->confWinRightOffset);
    uint64_t cropY = uint64_t(unitY) * (uint64_t(sps->confWinTopOffset) + sps->confWinBottomOffset);
    if (cropX >= coded.x || cropY >= coded.y)
        return coded;
    return PrUVec2{coded.x - uint32_t(cropX), coded.y - uint32_t(cropY)};
}

PrColorYcbcr prMediaH265Ycbcr(const PrGpuH265Sps* sps) {
    PrColorYcbcr ycbcr{
        .bitDepth = sps->bitDepthLuma,
        .subsamplingX = uint8_t(sps->chromaFormatIdc == 3 ? 0 : 1),
        .subsamplingY = uint8_t(sps->chromaFormatIdc == 1 ? 1 : 0),
    };
    const PrGpuH265Vui& vui = sps->vui;
    bool described = sps->vuiParametersPresent && vui.videoSignalTypePresent && vui.colourDescriptionPresent;
    uint8_t matrix = described ? vui.matrixCoeffs : 2;
    uint8_t primaries = described ? vui.colourPrimaries : 1;
    bool full = sps->vuiParametersPresent && vui.videoSignalTypePresent && vui.videoFullRange;
    if (matrix == 2)
        matrix = prMediaH265DisplayExtent(sps).y > 576 ? 1 : 6;
    if (!prColorYcbcrFromCicp(matrix, primaries, full, &ycbcr))
        prColorYcbcrFromCicp(1, 1, full, &ycbcr);
    uint8_t location = sps->vuiParametersPresent && vui.chromaLocInfoPresent ? vui.chromaSampleLocTypeTopField : 0;
    ycbcr.siting = prColorChromaSitingFromCicp(location);
    return ycbcr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Slice segment headers

PrStatus prMediaH265SliceHeaderParse(PrByteView nal, const PrGpuH265Sps* PR_NULLABLE const* PR_NONNULL sps,
        const PrGpuH265Pps* PR_NULLABLE const* PR_NONNULL pps, PrMediaH265SliceHeader* out) {
    *out = PrMediaH265SliceHeader{};
    uint8_t type = prMediaH265NalType(nal);
    if (type > 23)
        return PrStatus_InvalidData;
    out->nalUnitType = type;
    out->temporalId = prMediaH265NalTemporalId(nal);
    out->picOutput = true;
    MediaBits bits(nal, 2);
    out->firstSliceSegmentInPic = bits.flag();
    if (isIrap(type))
        out->noOutputOfPriorPics = bits.flag();
    out->ppsId = uint8_t(bits.ue(kPrMediaH265MaxPps - 1));
    const PrGpuH265Pps* p = pps[out->ppsId];
    const PrGpuH265Sps* s = p != nullptr ? sps[p->spsId] : nullptr;
    if (bits.failed || s == nullptr)
        return PrStatus_InvalidData;
    if (!out->firstSliceSegmentInPic) {
        if (p->dependentSliceSegmentsEnabled)
            out->dependentSliceSegment = bits.flag();
        uint32_t ctbLog2 = uint32_t(s->log2MinLumaCodingBlockSize) + s->log2DiffMaxMinLumaCodingBlockSize;
        uint32_t ctb = 1u << ctbLog2;
        uint32_t ctbs = ((s->picWidthInLumaSamples + ctb - 1) >> ctbLog2) * ((s->picHeightInLumaSamples + ctb - 1) >> ctbLog2);
        out->sliceSegmentAddress = bits.u(ceilLog2(ctbs));
    }
    if (out->dependentSliceSegment)
        return bits.failed ? PrStatus_InvalidData : PrStatus_Ok;
    bits.u(p->numExtraSliceHeaderBits);
    out->sliceType = uint8_t(bits.ue(2));
    if (p->outputFlagPresent)
        out->picOutput = bits.flag();
    if (s->separateColourPlane)
        out->colourPlaneId = uint8_t(bits.u(2));
    if (!isIdr(type)) {
        out->picOrderCntLsb = bits.u(s->log2MaxPicOrderCntLsb);
        out->shortTermRefPicSetSps = bits.flag();
        if (!out->shortTermRefPicSetSps) {
            uint32_t before = bits.read;
            readShortTermRefPicSet(bits, s->numShortTermRefPicSets, s->numShortTermRefPicSets, s->shortTermRefPicSets,
                &out->shortTermRefPicSet);
            out->shortTermRefPicSetBits = uint16_t(bits.read - before);
        } else {
            if (s->numShortTermRefPicSets == 0)
                return PrStatus_InvalidData;
            if (s->numShortTermRefPicSets > 1)
                out->shortTermRefPicSetIdx = uint8_t(bits.u(ceilLog2(s->numShortTermRefPicSets)));
            if (out->shortTermRefPicSetIdx >= s->numShortTermRefPicSets)
                return PrStatus_InvalidData;
        }
        if (s->longTermRefPicsPresent) {
            if (s->numLongTermRefPicsSps > 0)
                out->numLongTermSps = uint8_t(bits.ue(s->numLongTermRefPicsSps));
            uint32_t pics = bits.ue(kPrMediaH265MaxLongTerms);
            if (out->numLongTermSps + pics > kPrMediaH265MaxLongTerms)
                return PrStatus_InvalidData;
            out->numLongTerms = uint8_t(out->numLongTermSps + pics);
            for (uint32_t i = 0; i < out->numLongTerms && !bits.failed; ++i) {
                PrMediaH265LongTerm& lt = out->longTerms[i];
                if (i < out->numLongTermSps) {
                    uint32_t idx = s->numLongTermRefPicsSps > 1 ? bits.u(ceilLog2(s->numLongTermRefPicsSps)) : 0;
                    if (idx >= s->numLongTermRefPicsSps)
                        return PrStatus_InvalidData;
                    lt.pocLsb = s->ltRefPicPocLsbSps[idx];
                    lt.usedByCurrPic = ((s->usedByCurrPicLtSps >> idx) & 1) != 0;
                } else {
                    lt.pocLsb = bits.u(s->log2MaxPicOrderCntLsb);
                    lt.usedByCurrPic = bits.flag();
                }
                lt.deltaPocMsbPresent = bits.flag();
                if (lt.deltaPocMsbPresent) {
                    // DeltaPocMsbCycleLt accumulates within the pictures of the sequence's list and within the others.
                    uint32_t cycle = bits.ue();
                    bool restarts = i == 0 || i == out->numLongTermSps;
                    lt.deltaPocMsbCycle = restarts ? cycle : cycle + out->longTerms[i - 1].deltaPocMsbCycle;
                }
            }
        }
        if (s->temporalMvpEnabled)
            out->temporalMvpEnabled = bits.flag();
    }
    return bits.failed ? PrStatus_InvalidData : PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoding

PrMediaH265Decoder* prMediaH265DecoderCreate(void) {
    PrMediaH265Decoder* d = allocZeroed<PrMediaH265Decoder>();
    restart(d);
    return d;
}

void prMediaH265DecoderDestroy(PrMediaH265Decoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    for (PrGpuH265Vps* v : decoder->vps)
        prMemoryFree(v);
    for (PrGpuH265Sps* s : decoder->sps)
        prMemoryFree(s);
    for (PrGpuH265Pps* p : decoder->pps)
        prMemoryFree(p);
    decoder->frames.reset();
    decoder->bitstream.reset();
    decoder->sliceOffsets.reset();
    prMemoryFree(decoder);
}

PrStatus prMediaH265DecoderConfigure(PrMediaH265Decoder* decoder, PrByteView record) {
    PrMediaH265Config config{};
    if (!prMediaH265ConfigParse(record, &config))
        return PrStatus_InvalidData;
    RawArray<PrByteView> units;
    units.resize(prMediaH265ConfigNalUnits(record, nullptr, 0));
    prMediaH265ConfigNalUnits(record, units.data, units.count);
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < units.count && status == PrStatus_Ok; ++i) {
        uint8_t type = prMediaH265NalType(units.data[i]);
        bool set = type == PrMediaH265Nal_Vps || type == PrMediaH265Nal_Sps || type == PrMediaH265Nal_Pps;
        if (set && prMediaH265NalLayerId(units.data[i]) == 0)
            status = takeParameterSet(decoder, units.data[i]);
    }
    units.reset();
    return status;
}

PrStatus prMediaH265DecoderDecode(PrMediaH265Decoder* decoder, PrByteView accessUnit, uint32_t lengthSize,
        PrMediaH265Picture* out) {
    *out = PrMediaH265Picture{};
    PrMediaH265SliceHeader first{};
    bool intra = true;
    PrStatus status = gatherSlices(decoder, accessUnit, lengthSize, &first, &intra);
    if (status == PrStatus_Ok && decoder->sliceOffsets.count != 0)
        status = decodePicture(decoder, first, intra, out);
    if (status != PrStatus_Ok) {
        restart(decoder);
        *out = PrMediaH265Picture{};
    }
    return status;
}

void prMediaH265DecoderReset(PrMediaH265Decoder* decoder) {
    restart(decoder);
}

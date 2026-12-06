// H.264 syntax and the decoding process of picture order counts and reference pictures (itu-t-h264 7.3, 8.2.1, 8.2.5).

#include "pr/media_h264.h"

#include "pr/alloc.h"
#include "pr/media_nal.h"
#include "pr/memory.h"
#include "pr/raw_array.h"

namespace pr_impl {

using namespace pr;

// A picture of the decoded picture buffer while it is a reference picture.
struct DpbFrame {
    uint8_t slot;
    bool longTerm;
    bool nonExisting;
    uint32_t frameNum;
    uint32_t longTermFrameIdx;
    int32_t top;
    int32_t bottom;
};

// The state of a decoder (PrMediaH264Decoder).
struct H264Decoder {
    PrMediaH264Sps* PR_NULLABLE sps[kPrMediaH264MaxSps];
    PrMediaH264Pps* PR_NULLABLE pps[kPrMediaH264MaxPps];
    bool started;                       // an IDR picture began the decoding, and nothing failed since

    // The reference pictures, in the order in which they were marked.
    RawArray<DpbFrame> frames;
    int32_t maxLongTermFrameIdx;        // -1 for "no long-term frame indices"

    // The state of the picture order counts (itu-t-h264 8.2.1) and of the gaps in frame_num (8.2.5.2).
    int32_t prevPicOrderCntMsb;
    int32_t prevPicOrderCntLsb;
    uint32_t prevFrameNumOffset;
    uint32_t prevFrameNum;
    uint32_t prevRefFrameNum;

    // The last picture's slices, which its PrMediaH264Picture points into.
    RawArray<uint8_t> bitstream;
    RawArray<uint32_t> sliceOffsets;
    PrMediaH264Sps activeSps;
    PrMediaH264Pps activePps;
};

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Bits

// Reads the bits of a NAL unit's payload, which drops the emulation prevention bytes that the unit holds: each 3 after
// two zero bytes (itu-t-h264 7.4.1). A read past the end reads zeros and fails the reader, as does a value out of the
// range that its syntax allows.
struct Bits {
    const uint8_t* bytes;
    size_t size;
    size_t next;                // the next byte of the unit to read
    uint32_t zeros = 0;         // the zero bytes of the payload just read
    uint8_t current = 0;        // the byte whose bits are read
    uint32_t bit = 8;           // the next bit of `current`, from the high bit; 8 once they are all read
    bool failed = false;

    Bits(PrByteView nal, size_t header) : bytes(nal.data), size(nal.size), next(header) {}

    // Reads the next byte of the payload, past an emulation prevention byte. Returns false at the end.
    bool nextByte() {
        if (zeros >= 2 && next < size && bytes[next] == 3) {
            ++next;
            zeros = 0;
        }
        if (next >= size) {
            failed = true;
            return false;
        }
        current = bytes[next++];
        zeros = current == 0 ? zeros + 1 : 0;
        bit = 0;
        return true;
    }

    uint32_t read1() {
        if (bit == 8 && !nextByte())
            return 0;
        return (uint32_t(current) >> (7 - bit++)) & 1;
    }

    uint32_t u(uint32_t count) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < count; ++i)
            value = (value << 1) | read1();
        return value;
    }

    bool flag() {
        return read1() != 0;
    }

    // ue(v): an Exp-Golomb code of at most 32 bits of value.
    uint32_t ue() {
        uint32_t leading = 0;
        while (read1() == 0) {
            if (failed || ++leading > 31) {
                failed = true;
                return 0;
            }
        }
        if (leading == 0)
            return 0;
        return uint32_t((uint64_t(1) << leading) - 1 + u(leading));
    }

    // ue(v) of at most `max`.
    uint32_t ue(uint32_t max) {
        uint32_t value = ue();
        if (value > max)
            failed = true;
        return value <= max ? value : 0;
    }

    // se(v): a signed Exp-Golomb code.
    int32_t se() {
        uint32_t code = ue();
        int64_t magnitude = (int64_t(code) + 1) / 2;
        return int32_t((code & 1) != 0 ? magnitude : -magnitude);
    }

    // se(v) from `min` to `max`.
    int32_t se(int32_t min, int32_t max) {
        int32_t value = se();
        if (value < min || value > max)
            failed = true;
        return value >= min && value <= max ? value : 0;
    }

    // more_rbsp_data(): true if a bit of 1 follows the next bits before the stop bit, the last bit of 1.
    bool moreRbspData() const {
        Bits ahead = *this;
        uint32_t ones = 0;
        while (ones < 2) {
            uint32_t value = ahead.read1();
            if (ahead.failed)
                break;
            ones += value;
        }
        return ones >= 2;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Scaling lists (itu-t-h264 7.3.2.1.1.1, Tables 7-3 and 7-4), in zig-zag order

constexpr uint8_t kDefault4x4Intra[16] = {6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42};
constexpr uint8_t kDefault4x4Inter[16] = {10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34};
constexpr uint8_t kDefault8x8Intra[64] = {
    6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27,
    27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36,
    38, 38, 38, 40, 40, 42,
};
constexpr uint8_t kDefault8x8Inter[64] = {
    9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24,
    24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30,
    32, 32, 32, 33, 33, 35,
};

// Returns the values of list `i` of a set's twelve, of which the first six are 4x4 and the others 8x8.
uint8_t* listOf(PrMediaH264ScalingLists& lists, uint32_t i) {
    return i < 6 ? lists.list4x4[i] : lists.list8x8[i - 6];
}

// Returns the default values of list `i`: intra for Y, Cb and Cr of 4x4 and the even lists of 8x8.
const uint8_t* defaultOf(uint32_t i) {
    if (i < 6)
        return i < 3 ? kDefault4x4Intra : kDefault4x4Inter;
    return (i - 6) % 2 == 0 ? kDefault8x8Intra : kDefault8x8Inter;
}

// Reads scaling_list() into `list`. Returns true if its syntax asks for the default list.
bool readScalingList(Bits& bits, uint8_t* list, uint32_t size) {
    int32_t last = 8;
    int32_t next = 8;
    bool useDefault = false;
    for (uint32_t j = 0; j < size; ++j) {
        if (next != 0) {
            int32_t delta = bits.se(-128, 127);
            next = (last + delta + 256) % 256;
            useDefault = j == 0 && next == 0;
        }
        list[j] = uint8_t(next == 0 ? last : next);
        last = list[j];
    }
    return useDefault;
}

// Reads the `count` scaling lists of a parameter set.
void readScalingLists(Bits& bits, uint32_t count, uint16_t* present, uint16_t* useDefault, PrMediaH264ScalingLists* lists) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!bits.flag())
            continue;
        *present = uint16_t(*present | (1u << i));
        if (readScalingList(bits, listOf(*lists, i), i < 6 ? 16 : 64))
            *useDefault = uint16_t(*useDefault | (1u << i));
    }
}

// Resolves the lists of a set: those present and not default as coded, and the others by fall-back rule A, or rule B
// where `fallback` gives the sequence's lists (itu-t-h264 Table 7-2).
void resolveLists(uint16_t present, uint16_t useDefault, const PrMediaH264ScalingLists& coded,
        const PrMediaH264ScalingLists* PR_NULLABLE fallback, PrMediaH264ScalingLists* out) {
    for (uint32_t i = 0; i < 12; ++i) {
        uint32_t size = i < 6 ? 16 : 64;
        uint8_t* to = listOf(*out, i);
        if ((present & (1u << i)) != 0) {
            const uint8_t* from = listOf(const_cast<PrMediaH264ScalingLists&>(coded), i);
            if ((useDefault & (1u << i)) != 0)
                from = defaultOf(i);
            prMemCopy(to, from, size);
            continue;
        }
        // The first of each kind falls back to the default or the sequence's; the others to the list of their kind
        // before them: the 4x4 list before, and the 8x8 list of the same intra or inter two before.
        bool first = i == 0 || i == 3 || i == 6 || i == 7;
        if (first && fallback != nullptr)
            prMemCopy(to, listOf(const_cast<PrMediaH264ScalingLists&>(*fallback), i), size);
        else if (first)
            prMemCopy(to, defaultOf(i), size);
        else
            prMemCopy(to, listOf(*out, i < 6 ? i - 1 : i - 2), size);
    }
}

// Makes every list of a set flat: 16 throughout.
void flatten(PrMediaH264ScalingLists* lists) {
    for (uint32_t i = 0; i < 12; ++i) {
        uint8_t* list = listOf(*lists, i);
        for (uint32_t j = 0; j < (i < 6 ? 16u : 64u); ++j)
            list[j] = 16;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Video usability information (itu-t-h264 E.1.1, E.1.2)

void readHrd(Bits& bits) {
    uint32_t count = bits.ue(31) + 1;
    bits.u(4);      // bit_rate_scale
    bits.u(4);      // cpb_size_scale
    for (uint32_t i = 0; i < count && !bits.failed; ++i) {
        bits.ue();  // bit_rate_value_minus1
        bits.ue();  // cpb_size_value_minus1
        bits.flag();
    }
    bits.u(5);      // initial_cpb_removal_delay_length_minus1
    bits.u(5);      // cpb_removal_delay_length_minus1
    bits.u(5);      // dpb_output_delay_length_minus1
    bits.u(5);      // time_offset_length
}

void readVui(Bits& bits, PrMediaH264Vui* vui) {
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
    vui->videoSignalTypePresent = bits.flag();
    if (vui->videoSignalTypePresent) {
        vui->videoFormat = uint8_t(bits.u(3));
        vui->videoFullRange = bits.flag();
        vui->colourDescriptionPresent = bits.flag();
        if (vui->colourDescriptionPresent) {
            vui->colourPrimaries = uint8_t(bits.u(8));
            vui->transferCharacteristics = uint8_t(bits.u(8));
            vui->matrixCoefficients = uint8_t(bits.u(8));
        }
    }
    vui->chromaLocInfoPresent = bits.flag();
    if (vui->chromaLocInfoPresent) {
        vui->chromaSampleLocTypeTopField = uint8_t(bits.ue(5));
        vui->chromaSampleLocTypeBottomField = uint8_t(bits.ue(5));
    }
    vui->timingInfoPresent = bits.flag();
    if (vui->timingInfoPresent) {
        vui->numUnitsInTick = bits.u(32);
        vui->timeScale = bits.u(32);
        vui->fixedFrameRate = bits.flag();
    }
    vui->nalHrdParametersPresent = bits.flag();
    if (vui->nalHrdParametersPresent)
        readHrd(bits);
    vui->vclHrdParametersPresent = bits.flag();
    if (vui->vclHrdParametersPresent)
        readHrd(bits);
    if (vui->nalHrdParametersPresent || vui->vclHrdParametersPresent)
        bits.flag();    // low_delay_hrd_flag
    vui->picStructPresent = bits.flag();
    vui->bitstreamRestriction = bits.flag();
    if (vui->bitstreamRestriction) {
        bits.flag();    // motion_vectors_over_pic_boundaries_flag
        bits.ue();      // max_bytes_per_pic_denom
        bits.ue();      // max_bits_per_mb_denom
        bits.ue();      // log2_max_mv_length_horizontal
        bits.ue();      // log2_max_mv_length_vertical
        vui->maxNumReorderFrames = uint8_t(bits.ue(16));
        vui->maxDecFrameBuffering = uint8_t(bits.ue(16));
    }
}

// The profiles whose sequence parameter sets carry the chroma format, the bit depths and the scaling matrix.
bool hasChromaFormat(uint8_t profile) {
    switch (profile) {
        case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139:
        case 134: case 135:
            return true;
        default:
            return false;
    }
}

// Returns the ChromaArrayType of a sequence: its chroma format, or 0 if its colour planes are coded apart.
uint8_t chromaArrayType(const PrMediaH264Sps& sps) {
    return sps.separateColourPlane ? 0 : sps.chromaFormatIdc;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoding

// Returns the table of a decoder's sequence parameter sets, as the parsers take it.
const PrMediaH264Sps* PR_NULLABLE const* spsTable(const H264Decoder* d) {
    return const_cast<const PrMediaH264Sps* PR_NULLABLE const*>(d->sps);
}

const PrMediaH264Pps* PR_NULLABLE const* ppsTable(const H264Decoder* d) {
    return const_cast<const PrMediaH264Pps* PR_NULLABLE const*>(d->pps);
}

// Forgets the reference pictures and the counts' state, so that the decoding starts from the next IDR picture.
void restart(H264Decoder* d) {
    d->frames.clear();
    d->started = false;
    d->maxLongTermFrameIdx = -1;
    d->prevPicOrderCntMsb = 0;
    d->prevPicOrderCntLsb = 0;
    d->prevFrameNumOffset = 0;
    d->prevFrameNum = 0;
    d->prevRefFrameNum = 0;
}

// Takes a parameter set NAL unit into the decoder's tables.
PrStatus takeParameterSet(H264Decoder* d, PrByteView nal) {
    uint8_t type = prMediaH264NalType(nal);
    if (type == PrMediaH264Nal_Sps) {
        PrMediaH264Sps parsed{};
        PrStatus status = prMediaH264SpsParse(nal, &parsed);
        if (status != PrStatus_Ok)
            return status;
        if (d->sps[parsed.id] == nullptr)
            d->sps[parsed.id] = allocZeroed<PrMediaH264Sps>();
        *d->sps[parsed.id] = parsed;
        return PrStatus_Ok;
    }
    PrMediaH264Pps parsed{};
    PrStatus status = prMediaH264PpsParse(nal, spsTable(d), &parsed);
    if (status != PrStatus_Ok)
        return status;
    if (d->pps[parsed.id] == nullptr)
        d->pps[parsed.id] = allocZeroed<PrMediaH264Pps>();
    *d->pps[parsed.id] = parsed;
    return PrStatus_Ok;
}

// Returns FrameNumWrap of a short-term reference frame, by the frame_num of the picture that decodes (itu-t-h264
// 8.2.4.1).
int64_t frameNumWrap(const DpbFrame& frame, uint32_t frameNum, uint32_t maxFrameNum) {
    return frame.frameNum > frameNum ? int64_t(frame.frameNum) - int64_t(maxFrameNum) : int64_t(frame.frameNum);
}

// Marks a reference frame unused for reference.
void unmark(H264Decoder* d, uint32_t index) {
    d->frames.data[index] = d->frames.data[d->frames.count - 1];
    --d->frames.count;
}

// The sliding window (itu-t-h264 8.2.5.3): with the buffer full, the short-term frame decoded longest ago goes.
void slidingWindow(H264Decoder* d, uint32_t capacity, uint32_t frameNum, uint32_t maxFrameNum) {
    while (d->frames.count >= capacity) {
        uint32_t oldest = UINT32_MAX;
        for (uint32_t i = 0; i < d->frames.count; ++i) {
            const DpbFrame& f = d->frames.data[i];
            if (f.longTerm)
                continue;
            if (oldest == UINT32_MAX || frameNumWrap(f, frameNum, maxFrameNum) <
                    frameNumWrap(d->frames.data[oldest], frameNum, maxFrameNum))
                oldest = i;
        }
        if (oldest == UINT32_MAX)
            return;
        unmark(d, oldest);
    }
}

// Returns the index of the short-term frame of PicNum `picNum`, or UINT32_MAX.
uint32_t shortTermOf(const H264Decoder* d, int64_t picNum, uint32_t frameNum, uint32_t maxFrameNum) {
    for (uint32_t i = 0; i < d->frames.count; ++i) {
        const DpbFrame& f = d->frames.data[i];
        if (!f.longTerm && frameNumWrap(f, frameNum, maxFrameNum) == picNum)
            return i;
    }
    return UINT32_MAX;
}

// Returns the index of the long-term frame of LongTermFrameIdx `index`, or UINT32_MAX.
uint32_t longTermOf(const H264Decoder* d, uint32_t index) {
    for (uint32_t i = 0; i < d->frames.count; ++i) {
        if (d->frames.data[i].longTerm && d->frames.data[i].longTermFrameIdx == index)
            return i;
    }
    return UINT32_MAX;
}

// Runs the operations of adaptive reference picture marking (itu-t-h264 8.2.5.4). Returns true if one marked the
// current picture long-term, whose LongTermFrameIdx it writes to `currentIndex`, and sets `*reset` if one was 5.
bool adaptiveMarking(H264Decoder* d, const PrMediaH264SliceHeader& h, uint32_t maxFrameNum,
        uint32_t* currentIndex, bool* reset) {
    bool current = false;
    for (uint32_t m = 0; m < h.mmcoCount; ++m) {
        const PrMediaH264Mmco& op = h.mmcos[m];
        int64_t picNumX = int64_t(h.frameNum) - int64_t(op.differenceOfPicNums);
        switch (op.operation) {
            case 1: {
                uint32_t i = shortTermOf(d, picNumX, h.frameNum, maxFrameNum);
                if (i != UINT32_MAX)
                    unmark(d, i);
                break;
            }
            case 2: {
                uint32_t i = longTermOf(d, op.longTermPicNum);
                if (i != UINT32_MAX)
                    unmark(d, i);
                break;
            }
            case 3: {
                uint32_t target = shortTermOf(d, picNumX, h.frameNum, maxFrameNum);
                uint32_t held = longTermOf(d, op.longTermFrameIdx);
                if (held != UINT32_MAX && held != target) {
                    unmark(d, held);
                    target = shortTermOf(d, picNumX, h.frameNum, maxFrameNum);
                }
                if (target != UINT32_MAX) {
                    d->frames.data[target].longTerm = true;
                    d->frames.data[target].longTermFrameIdx = op.longTermFrameIdx;
                }
                break;
            }
            case 4: {
                d->maxLongTermFrameIdx = int32_t(op.maxLongTermFrameIdxPlus1) - 1;
                for (uint32_t i = d->frames.count; i-- > 0;) {
                    const DpbFrame& f = d->frames.data[i];
                    if (f.longTerm && int64_t(f.longTermFrameIdx) > int64_t(d->maxLongTermFrameIdx))
                        unmark(d, i);
                }
                break;
            }
            case 5:
                d->frames.clear();
                d->maxLongTermFrameIdx = -1;
                *reset = true;
                break;
            case 6: {
                uint32_t held = longTermOf(d, op.longTermFrameIdx);
                if (held != UINT32_MAX)
                    unmark(d, held);
                current = true;
                *currentIndex = op.longTermFrameIdx;
                break;
            }
            default:
                break;
        }
    }
    return current;
}

// The picture order count of a picture, and what the next picture's derivation takes from it (itu-t-h264 8.2.1).
struct PicOrderCnt {
    int32_t top;
    int32_t bottom;
    int32_t msb;                        // PicOrderCntMsb, of type 0
    uint32_t frameNumOffset;            // FrameNumOffset, of types 1 and 2
};

PicOrderCnt picOrderCntOf(const H264Decoder* d, const PrMediaH264Sps& sps, const PrMediaH264SliceHeader& h, bool idr) {
    PicOrderCnt out{};
    uint32_t maxFrameNum = 1u << sps.log2MaxFrameNum;
    if (sps.picOrderCntType == 0) {
        int64_t maxLsb = int64_t(1) << sps.log2MaxPicOrderCntLsb;
        int64_t prevMsb = idr ? 0 : d->prevPicOrderCntMsb;
        int64_t prevLsb = idr ? 0 : d->prevPicOrderCntLsb;
        int64_t lsb = h.picOrderCntLsb;
        int64_t msb = prevMsb;
        if (lsb < prevLsb && prevLsb - lsb >= maxLsb / 2)
            msb = prevMsb + maxLsb;
        else if (lsb > prevLsb && lsb - prevLsb > maxLsb / 2)
            msb = prevMsb - maxLsb;
        out.msb = int32_t(msb);
        out.top = int32_t(msb + lsb);
        out.bottom = out.top + h.deltaPicOrderCntBottom;
        return out;
    }
    if (idr)
        out.frameNumOffset = 0;
    else if (d->prevFrameNum > h.frameNum)
        out.frameNumOffset = d->prevFrameNumOffset + maxFrameNum;
    else
        out.frameNumOffset = d->prevFrameNumOffset;
    if (sps.picOrderCntType == 1) {
        int64_t absFrameNum = sps.numRefFramesInPicOrderCntCycle != 0 ? int64_t(out.frameNumOffset) + h.frameNum : 0;
        if (h.nalRefIdc == 0 && absFrameNum > 0)
            --absFrameNum;
        int64_t expected = 0;
        if (absFrameNum > 0) {
            int64_t deltaCycle = 0;
            for (uint32_t i = 0; i < sps.numRefFramesInPicOrderCntCycle; ++i)
                deltaCycle += sps.offsetForRefFrame[i];
            int64_t cycle = (absFrameNum - 1) / sps.numRefFramesInPicOrderCntCycle;
            int64_t inCycle = (absFrameNum - 1) % sps.numRefFramesInPicOrderCntCycle;
            expected = cycle * deltaCycle;
            for (int64_t i = 0; i <= inCycle; ++i)
                expected += sps.offsetForRefFrame[i];
        }
        if (h.nalRefIdc == 0)
            expected += sps.offsetForNonRefPic;
        out.top = int32_t(expected + h.deltaPicOrderCnt[0]);
        out.bottom = int32_t(int64_t(out.top) + sps.offsetForTopToBottomField + h.deltaPicOrderCnt[1]);
        return out;
    }
    int64_t temp = 0;
    if (!idr)
        temp = 2 * (int64_t(out.frameNumOffset) + h.frameNum) - (h.nalRefIdc == 0 ? 1 : 0);
    out.top = int32_t(temp);
    out.bottom = int32_t(temp);
    return out;
}

// Fills the frames that a gap in frame_num leaves out, as non-existing short-term frames (itu-t-h264 8.2.5.2).
void fillFrameNumGap(H264Decoder* d, const PrMediaH264Sps& sps, uint32_t frameNum, uint32_t capacity) {
    uint32_t maxFrameNum = 1u << sps.log2MaxFrameNum;
    uint32_t unused = (d->prevRefFrameNum + 1) % maxFrameNum;
    for (uint32_t n = 0; unused != frameNum && n < maxFrameNum; ++n) {
        slidingWindow(d, capacity, unused, maxFrameNum);
        d->frames.push(DpbFrame{.slot = kPrMediaH264NoSlot, .nonExisting = true, .frameNum = unused});
        // The frame counts as decoded for the derivation of the next picture's FrameNumOffset.
        if (d->prevFrameNum > unused)
            d->prevFrameNumOffset += maxFrameNum;
        d->prevFrameNum = unused;
        d->prevRefFrameNum = unused;
        unused = (unused + 1) % maxFrameNum;
    }
}

// Returns a slot that no reference frame holds, or kPrMediaH264NoSlot if all `slots` are held.
uint8_t freeSlot(const H264Decoder* d, uint32_t slots) {
    for (uint32_t slot = 0; slot < slots; ++slot) {
        bool held = false;
        for (uint32_t i = 0; i < d->frames.count && !held; ++i)
            held = d->frames.data[i].slot == slot;
        if (!held)
            return uint8_t(slot);
    }
    return kPrMediaH264NoSlot;
}

// Gathers the access unit's slices into the decoder's bitstream, and writes the first slice's header. Returns Ok with
// no slices for an access unit of no picture.
PrStatus gatherSlices(H264Decoder* d, PrByteView accessUnit, uint32_t lengthSize, PrMediaH264SliceHeader* first) {
    d->bitstream.clear();
    d->sliceOffsets.clear();
    size_t offset = 0;
    PrByteView nal{};
    while (prMediaNalNext(accessUnit, lengthSize, &offset, &nal)) {
        uint8_t type = prMediaH264NalType(nal);
        if (type == PrMediaH264Nal_Sps || type == PrMediaH264Nal_Pps) {
            PrStatus status = takeParameterSet(d, nal);
            if (status != PrStatus_Ok)
                return status;
            continue;
        }
        // Data partitions are of the extended profile, which the decoding does not support.
        if (type >= 2 && type <= 4)
            return PrStatus_NotSupported;
        if (type != PrMediaH264Nal_Slice && type != PrMediaH264Nal_Idr)
            continue;
        PrMediaH264SliceHeader header{};
        PrStatus status = prMediaH264SliceHeaderParse(nal, spsTable(d), ppsTable(d), &header);
        if (status != PrStatus_Ok)
            return status;
        // A redundant coded picture repeats the primary one, which the decoding takes alone.
        if (header.redundantPicCnt != 0)
            continue;
        if (d->sliceOffsets.count == 0)
            *first = header;
        d->sliceOffsets.push(d->bitstream.count);
        const uint8_t startCode[3] = {0, 0, 1};
        d->bitstream.append(startCode, 3);
        d->bitstream.append(nal.data, uint32_t(nal.size));
    }
    return PrStatus_Ok;
}

// Decodes the access unit's picture. Called with the slices gathered.
PrStatus decodePicture(H264Decoder* d, const PrMediaH264SliceHeader& h, PrMediaH264Picture* out) {
    const PrMediaH264Pps& pps = *d->pps[h.ppsId];
    const PrMediaH264Sps& sps = *d->sps[pps.spsId];
    bool idr = h.nalUnitType == PrMediaH264Nal_Idr;
    if (!d->started && !idr)
        return PrStatus_Ok;
    uint32_t maxFrameNum = 1u << sps.log2MaxFrameNum;
    uint32_t capacity = sps.maxNumRefFrames > 0 ? sps.maxNumRefFrames : 1;
    uint32_t slots = capacity + 1;
    if (idr) {
        d->frames.clear();
        d->maxLongTermFrameIdx = -1;
        d->started = true;
    } else if (h.frameNum != d->prevRefFrameNum && h.frameNum != (d->prevRefFrameNum + 1) % maxFrameNum) {
        fillFrameNumGap(d, sps, h.frameNum, capacity);
    }
    PicOrderCnt poc = picOrderCntOf(d, sps, h, idr);
    uint8_t slot = freeSlot(d, slots);
    if (slot == kPrMediaH264NoSlot)
        return PrStatus_InvalidData;

    // The picture predicts from the reference frames as they are before its own marking.
    d->activeSps = sps;
    d->activePps = pps;
    *out = PrMediaH264Picture{
        .sps = &d->activeSps,
        .pps = &d->activePps,
        .header = h,
        .idr = idr,
        .reference = h.nalRefIdc != 0,
        .slot = slot,
        .slots = uint8_t(slots),
        .topFieldOrderCnt = poc.top,
        .bottomFieldOrderCnt = poc.bottom,
        .picOrderCnt = poc.top < poc.bottom ? poc.top : poc.bottom,
        .bitstream = PrByteView{d->bitstream.data, d->bitstream.count},
        .sliceOffsets = d->sliceOffsets.data,
        .sliceCount = d->sliceOffsets.count,
    };
    for (uint32_t i = 0; i < d->frames.count && i < kPrMediaH264MaxReferences; ++i) {
        const DpbFrame& f = d->frames.data[i];
        out->references[out->referenceCount++] = PrMediaH264Reference{
            .slot = f.slot,
            .longTerm = f.longTerm,
            .nonExisting = f.nonExisting,
            .frameNum = f.longTerm ? f.longTermFrameIdx : f.frameNum,
            .topFieldOrderCnt = f.top,
            .bottomFieldOrderCnt = f.bottom,
        };
    }

    // The marking of the picture once it is decoded (itu-t-h264 8.2.5.1).
    bool reset = false;
    if (h.nalRefIdc != 0) {
        DpbFrame current{.slot = slot, .frameNum = h.frameNum, .top = poc.top, .bottom = poc.bottom};
        if (idr) {
            current.longTerm = h.longTermReference;
            d->maxLongTermFrameIdx = h.longTermReference ? 0 : -1;
        } else if (h.adaptiveRefPicMarking) {
            uint32_t index = 0;
            if (adaptiveMarking(d, h, maxFrameNum, &index, &reset)) {
                current.longTerm = true;
                current.longTermFrameIdx = index;
            }
        } else {
            slidingWindow(d, capacity, h.frameNum, maxFrameNum);
        }
        if (reset) {
            // A picture that resets the counts presents first among those after it, and is frame 0 to them.
            int32_t least = current.top < current.bottom ? current.top : current.bottom;
            current.top -= least;
            current.bottom -= least;
            current.frameNum = 0;
        }
        // A bitstream that holds more reference frames than it says loses its oldest.
        if (!current.longTerm)
            slidingWindow(d, capacity, h.frameNum, maxFrameNum);
        d->frames.push(current);
        d->prevRefFrameNum = reset ? 0 : h.frameNum;
        d->prevPicOrderCntMsb = reset ? 0 : poc.msb;
        d->prevPicOrderCntLsb = reset ? current.top : int32_t(h.picOrderCntLsb);
    }
    d->prevFrameNumOffset = reset ? 0 : poc.frameNumOffset;
    d->prevFrameNum = reset ? 0 : h.frameNum;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr;
using namespace pr_impl;

// The decoder is its state.
struct PrMediaH264Decoder : H264Decoder {};

// ---------------------------------------------------------------------------------------------------------------------
// NAL units

uint8_t prMediaH264NalType(PrByteView nal) {
    return nal.size != 0 ? uint8_t(nal.data[0] & 0x1f) : 0;
}

uint8_t prMediaH264NalRefIdc(PrByteView nal) {
    return nal.size != 0 ? uint8_t((nal.data[0] >> 5) & 3) : 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoder configuration records

bool prMediaH264ConfigParse(PrByteView record, PrMediaH264Config* out) {
    *out = PrMediaH264Config{};
    if (record.size < 7 || record.data[0] != 1 || (record.data[4] & 3) == 2)
        return false;
    *out = PrMediaH264Config{
        .profile = record.data[1],
        .compatibility = record.data[2],
        .level = record.data[3],
        .lengthSize = uint8_t((record.data[4] & 3) + 1),
    };
    return prMediaH264ConfigParameterSets(record, nullptr, 0) != 0;
}

uint32_t prMediaH264ConfigParameterSets(PrByteView record, PrByteView* PR_NULLABLE out, uint32_t capacity) {
    if (record.size < 7 || record.data[0] != 1)
        return 0;
    const uint8_t* bytes = record.data;
    size_t at = 5;
    uint32_t total = 0;
    // The sequence parameter sets, whose count is the low 5 bits of their byte, and then the picture parameter sets.
    for (uint32_t kind = 0; kind < 2; ++kind) {
        if (at >= record.size)
            return 0;
        uint32_t count = kind == 0 ? uint32_t(bytes[at] & 0x1f) : bytes[at];
        ++at;
        for (uint32_t i = 0; i < count; ++i) {
            if (record.size - at < 2)
                return 0;
            size_t length = size_t(bytes[at]) << 8 | bytes[at + 1];
            at += 2;
            if (record.size - at < length)
                return 0;
            if (out != nullptr && total < capacity)
                out[total] = PrByteView{bytes + at, length};
            ++total;
            at += length;
        }
    }
    return total;
}

// ---------------------------------------------------------------------------------------------------------------------
// Parameter sets

PrStatus prMediaH264SpsParse(PrByteView nal, PrMediaH264Sps* out) {
    *out = PrMediaH264Sps{};
    if (prMediaH264NalType(nal) != PrMediaH264Nal_Sps)
        return PrStatus_InvalidData;
    Bits bits(nal, 1);
    PrMediaH264Sps& s = *out;
    s.profileIdc = uint8_t(bits.u(8));
    s.constraintFlags = uint8_t(bits.u(8) & 0xfc);
    s.levelIdc = uint8_t(bits.u(8));
    s.id = uint8_t(bits.ue(kPrMediaH264MaxSps - 1));
    s.chromaFormatIdc = 1;
    s.bitDepthLuma = 8;
    s.bitDepthChroma = 8;
    if (hasChromaFormat(s.profileIdc)) {
        s.chromaFormatIdc = uint8_t(bits.ue(3));
        if (s.chromaFormatIdc == 3)
            s.separateColourPlane = bits.flag();
        s.bitDepthLuma = uint8_t(bits.ue(6) + 8);
        s.bitDepthChroma = uint8_t(bits.ue(6) + 8);
        s.qpprimeYZeroTransformBypass = bits.flag();
        s.scalingMatrixPresent = bits.flag();
        if (s.scalingMatrixPresent)
            readScalingLists(bits, s.chromaFormatIdc != 3 ? 8 : 12, &s.scalingListPresent, &s.scalingListDefault,
                &s.scalingLists);
    }
    s.log2MaxFrameNum = uint8_t(bits.ue(12) + 4);
    s.picOrderCntType = uint8_t(bits.ue(2));
    if (s.picOrderCntType == 0) {
        s.log2MaxPicOrderCntLsb = uint8_t(bits.ue(12) + 4);
    } else if (s.picOrderCntType == 1) {
        s.deltaPicOrderAlwaysZero = bits.flag();
        s.offsetForNonRefPic = bits.se();
        s.offsetForTopToBottomField = bits.se();
        s.numRefFramesInPicOrderCntCycle = uint8_t(bits.ue(255));
        for (uint32_t i = 0; i < s.numRefFramesInPicOrderCntCycle; ++i)
            s.offsetForRefFrame[i] = bits.se();
    }
    s.maxNumRefFrames = uint8_t(bits.ue(kPrMediaH264MaxReferences));
    s.gapsInFrameNumAllowed = bits.flag();
    s.picWidthInMbs = uint16_t(bits.ue(1023) + 1);
    s.picHeightInMapUnits = uint16_t(bits.ue(1023) + 1);
    s.frameMbsOnly = bits.flag();
    if (!s.frameMbsOnly)
        s.mbAdaptiveFrameField = bits.flag();
    s.direct8x8Inference = bits.flag();
    s.frameCropping = bits.flag();
    if (s.frameCropping) {
        s.frameCropLeftOffset = bits.ue();
        s.frameCropRightOffset = bits.ue();
        s.frameCropTopOffset = bits.ue();
        s.frameCropBottomOffset = bits.ue();
    }
    if (bits.failed)
        return PrStatus_InvalidData;
    s.vuiParametersPresent = bits.flag();
    if (s.vuiParametersPresent) {
        // Streams in the wild cut their usability information short. The sequence decodes without it.
        Bits vui = bits;
        readVui(vui, &s.vui);
        if (vui.failed) {
            s.vuiParametersPresent = false;
            s.vui = PrMediaH264Vui{};
        }
    }
    return PrStatus_Ok;
}

PrStatus prMediaH264PpsParse(PrByteView nal, const PrMediaH264Sps* PR_NULLABLE const* PR_NONNULL sps, PrMediaH264Pps* out) {
    *out = PrMediaH264Pps{};
    if (prMediaH264NalType(nal) != PrMediaH264Nal_Pps)
        return PrStatus_InvalidData;
    Bits bits(nal, 1);
    PrMediaH264Pps& p = *out;
    p.id = uint8_t(bits.ue(kPrMediaH264MaxPps - 1));
    p.spsId = uint8_t(bits.ue(kPrMediaH264MaxSps - 1));
    if (bits.failed || sps[p.spsId] == nullptr)
        return PrStatus_InvalidData;
    const PrMediaH264Sps& s = *sps[p.spsId];
    p.entropyCodingMode = bits.flag();
    p.bottomFieldPicOrderInFramePresent = bits.flag();
    // Slice groups are of the baseline profile's flexible macroblock order, which video APIs do not decode.
    if (bits.ue() != 0)
        return bits.failed ? PrStatus_InvalidData : PrStatus_NotSupported;
    p.numRefIdxL0DefaultActive = uint8_t(bits.ue(31) + 1);
    p.numRefIdxL1DefaultActive = uint8_t(bits.ue(31) + 1);
    p.weightedPred = bits.flag();
    p.weightedBipredIdc = uint8_t(bits.u(2));
    int32_t qpRange = 6 * (s.bitDepthLuma - 8);
    p.picInitQpMinus26 = int8_t(bits.se(-26 - qpRange, 25));
    p.picInitQsMinus26 = int8_t(bits.se(-26, 25));
    p.chromaQpIndexOffset = int8_t(bits.se(-12, 12));
    p.deblockingFilterControlPresent = bits.flag();
    p.constrainedIntraPred = bits.flag();
    p.redundantPicCntPresent = bits.flag();
    p.secondChromaQpIndexOffset = p.chromaQpIndexOffset;
    if (!bits.failed && bits.moreRbspData()) {
        p.transform8x8Mode = bits.flag();
        p.scalingMatrixPresent = bits.flag();
        if (p.scalingMatrixPresent) {
            uint32_t count = 6 + (p.transform8x8Mode ? (s.chromaFormatIdc != 3 ? 2u : 6u) : 0u);
            readScalingLists(bits, count, &p.scalingListPresent, &p.scalingListDefault, &p.scalingLists);
        }
        p.secondChromaQpIndexOffset = int8_t(bits.se(-12, 12));
    }
    return bits.failed ? PrStatus_InvalidData : PrStatus_Ok;
}

PrUVec2 prMediaH264CodedExtent(const PrMediaH264Sps* sps) {
    uint32_t fieldRows = sps->frameMbsOnly ? 1 : 2;
    return PrUVec2{uint32_t(sps->picWidthInMbs) * 16, fieldRows * sps->picHeightInMapUnits * 16};
}

PrUVec2 prMediaH264DisplayExtent(const PrMediaH264Sps* sps) {
    PrUVec2 coded = prMediaH264CodedExtent(sps);
    if (!sps->frameCropping)
        return coded;
    // The cropping counts in chroma samples, and in pairs of rows for a sequence of fields.
    uint32_t fieldRows = sps->frameMbsOnly ? 1 : 2;
    uint32_t unitX = 1;
    uint32_t unitY = fieldRows;
    if (!sps->separateColourPlane && sps->chromaFormatIdc != 0) {
        unitX = sps->chromaFormatIdc == 3 ? 1 : 2;
        unitY = (sps->chromaFormatIdc == 1 ? 2 : 1) * fieldRows;
    }
    uint64_t cropX = uint64_t(unitX) * (uint64_t(sps->frameCropLeftOffset) + sps->frameCropRightOffset);
    uint64_t cropY = uint64_t(unitY) * (uint64_t(sps->frameCropTopOffset) + sps->frameCropBottomOffset);
    if (cropX >= coded.x || cropY >= coded.y)
        return coded;
    return PrUVec2{coded.x - uint32_t(cropX), coded.y - uint32_t(cropY)};
}

PrColorYcbcr prMediaH264Ycbcr(const PrMediaH264Sps* sps) {
    PrColorYcbcr ycbcr{
        .bitDepth = sps->bitDepthLuma,
        .subsamplingX = uint8_t(sps->chromaFormatIdc == 3 ? 0 : 1),
        .subsamplingY = uint8_t(sps->chromaFormatIdc == 1 ? 1 : 0),
    };
    const PrMediaH264Vui& vui = sps->vui;
    bool described = sps->vuiParametersPresent && vui.videoSignalTypePresent && vui.colourDescriptionPresent;
    uint8_t matrix = described ? vui.matrixCoefficients : 2;
    uint8_t primaries = described ? vui.colourPrimaries : 1;
    bool full = sps->vuiParametersPresent && vui.videoSignalTypePresent && vui.videoFullRange;
    if (matrix == 2)
        matrix = prMediaH264DisplayExtent(sps).y > 576 ? 1 : 6;
    if (!prColorYcbcrFromCicp(matrix, primaries, full, &ycbcr))
        prColorYcbcrFromCicp(1, 1, full, &ycbcr);
    uint8_t location = sps->vuiParametersPresent && vui.chromaLocInfoPresent ? vui.chromaSampleLocTypeTopField : 0;
    ycbcr.siting = prColorChromaSitingFromCicp(location);
    return ycbcr;
}

void prMediaH264ScalingLists(const PrMediaH264Sps* sps, const PrMediaH264Pps* pps, PrMediaH264ScalingLists* out) {
    PrMediaH264ScalingLists sequence;
    if (sps->scalingMatrixPresent)
        resolveLists(sps->scalingListPresent, sps->scalingListDefault, sps->scalingLists, nullptr, &sequence);
    else
        flatten(&sequence);
    if (!pps->scalingMatrixPresent) {
        *out = sequence;
        return;
    }
    // Rule B falls back to the sequence's lists where the sequence has a matrix, and rule A to the defaults.
    resolveLists(pps->scalingListPresent, pps->scalingListDefault, pps->scalingLists,
        sps->scalingMatrixPresent ? &sequence : nullptr, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Slice headers

PrStatus prMediaH264SliceHeaderParse(PrByteView nal, const PrMediaH264Sps* PR_NULLABLE const* PR_NONNULL sps,
        const PrMediaH264Pps* PR_NULLABLE const* PR_NONNULL pps, PrMediaH264SliceHeader* out) {
    *out = PrMediaH264SliceHeader{};
    uint8_t type = prMediaH264NalType(nal);
    if (type != PrMediaH264Nal_Slice && type != PrMediaH264Nal_Idr)
        return PrStatus_InvalidData;
    Bits bits(nal, 1);
    PrMediaH264SliceHeader& h = *out;
    h.nalUnitType = type;
    h.nalRefIdc = prMediaH264NalRefIdc(nal);
    h.firstMbInSlice = bits.ue();
    h.sliceType = uint8_t(bits.ue(9) % 5);
    h.ppsId = uint8_t(bits.ue(kPrMediaH264MaxPps - 1));
    if (bits.failed || pps[h.ppsId] == nullptr || sps[pps[h.ppsId]->spsId] == nullptr)
        return PrStatus_InvalidData;
    const PrMediaH264Pps& p = *pps[h.ppsId];
    const PrMediaH264Sps& s = *sps[p.spsId];
    bool idr = type == PrMediaH264Nal_Idr;
    bool b = h.sliceType == 1;
    bool p_ = h.sliceType == 0 || h.sliceType == 3;
    bool intra = h.sliceType == 2 || h.sliceType == 4;
    if (s.separateColourPlane)
        h.colourPlaneId = uint8_t(bits.u(2));
    h.frameNum = bits.u(s.log2MaxFrameNum);
    if (!s.frameMbsOnly && bits.flag())
        return bits.failed ? PrStatus_InvalidData : PrStatus_NotSupported;
    if (idr)
        h.idrPicId = bits.ue(65535);
    if (s.picOrderCntType == 0) {
        h.picOrderCntLsb = bits.u(s.log2MaxPicOrderCntLsb);
        if (p.bottomFieldPicOrderInFramePresent)
            h.deltaPicOrderCntBottom = bits.se();
    }
    if (s.picOrderCntType == 1 && !s.deltaPicOrderAlwaysZero) {
        h.deltaPicOrderCnt[0] = bits.se();
        if (p.bottomFieldPicOrderInFramePresent)
            h.deltaPicOrderCnt[1] = bits.se();
    }
    if (p.redundantPicCntPresent)
        h.redundantPicCnt = uint8_t(bits.ue(127));
    if (b)
        h.directSpatialMvPred = bits.flag();
    h.numRefIdxActive[0] = p.numRefIdxL0DefaultActive;
    h.numRefIdxActive[1] = p.numRefIdxL1DefaultActive;
    if ((p_ || b) && bits.flag()) {
        h.numRefIdxActive[0] = uint8_t(bits.ue(31) + 1);
        if (b)
            h.numRefIdxActive[1] = uint8_t(bits.ue(31) + 1);
    }
    // ref_pic_list_modification(), which the decoder of the samples applies.
    for (uint32_t list = 0; list < (b ? 2u : intra ? 0u : 1u); ++list) {
        if (!bits.flag())
            continue;
        for (uint32_t n = 0;; ++n) {
            uint32_t idc = bits.ue(3);
            if (idc == 3 || bits.failed || n > 32)
                break;
            bits.ue();  // abs_diff_pic_num_minus1 or long_term_pic_num
        }
    }
    // pred_weight_table(), which the decoder of the samples applies.
    if ((p.weightedPred && p_) || (p.weightedBipredIdc == 1 && b)) {
        bool chroma = chromaArrayType(s) != 0;
        bits.ue(7);     // luma_log2_weight_denom
        if (chroma)
            bits.ue(7); // chroma_log2_weight_denom
        for (uint32_t list = 0; list < (b ? 2u : 1u); ++list) {
            for (uint32_t i = 0; i < h.numRefIdxActive[list] && !bits.failed; ++i) {
                if (bits.flag()) {
                    bits.se();
                    bits.se();
                }
                if (chroma && bits.flag()) {
                    for (uint32_t j = 0; j < 4; ++j)
                        bits.se();
                }
            }
        }
    }
    if (h.nalRefIdc != 0) {
        if (idr) {
            h.noOutputOfPriorPics = bits.flag();
            h.longTermReference = bits.flag();
        } else {
            h.adaptiveRefPicMarking = bits.flag();
            while (h.adaptiveRefPicMarking && !bits.failed) {
                uint32_t operation = bits.ue(6);
                if (operation == 0)
                    break;
                if (h.mmcoCount == kPrMediaH264MaxMmcos)
                    return PrStatus_InvalidData;
                PrMediaH264Mmco& op = h.mmcos[h.mmcoCount++];
                op.operation = uint8_t(operation);
                if (operation == 1 || operation == 3)
                    op.differenceOfPicNums = bits.ue() + 1;
                if (operation == 2)
                    op.longTermPicNum = bits.ue();
                if (operation == 3 || operation == 6)
                    op.longTermFrameIdx = bits.ue();
                if (operation == 4)
                    op.maxLongTermFrameIdxPlus1 = bits.ue();
            }
        }
    }
    if (p.entropyCodingMode && !intra)
        h.cabacInitIdc = uint8_t(bits.ue(2));
    h.sliceQpDelta = int8_t(bits.se(-87, 77));
    if (h.sliceType == 3 || h.sliceType == 4) {
        if (h.sliceType == 3)
            bits.flag();    // sp_for_switch_flag
        bits.se();          // slice_qs_delta
    }
    if (p.deblockingFilterControlPresent) {
        h.disableDeblockingFilterIdc = uint8_t(bits.ue(2));
        if (h.disableDeblockingFilterIdc != 1) {
            h.sliceAlphaC0OffsetDiv2 = int8_t(bits.se(-6, 6));
            h.sliceBetaOffsetDiv2 = int8_t(bits.se(-6, 6));
        }
    }
    return bits.failed ? PrStatus_InvalidData : PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoding

PrMediaH264Decoder* prMediaH264DecoderCreate(void) {
    PrMediaH264Decoder* d = allocZeroed<PrMediaH264Decoder>();
    restart(d);
    return d;
}

void prMediaH264DecoderDestroy(PrMediaH264Decoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    for (PrMediaH264Sps* s : decoder->sps)
        prMemoryFree(s);
    for (PrMediaH264Pps* p : decoder->pps)
        prMemoryFree(p);
    decoder->frames.reset();
    decoder->bitstream.reset();
    decoder->sliceOffsets.reset();
    prMemoryFree(decoder);
}

PrStatus prMediaH264DecoderConfigure(PrMediaH264Decoder* decoder, PrByteView record) {
    PrMediaH264Config config{};
    if (!prMediaH264ConfigParse(record, &config))
        return PrStatus_InvalidData;
    RawArray<PrByteView> sets;
    sets.resize(prMediaH264ConfigParameterSets(record, nullptr, 0));
    prMediaH264ConfigParameterSets(record, sets.data, sets.count);
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < sets.count && status == PrStatus_Ok; ++i)
        status = takeParameterSet(decoder, sets.data[i]);
    sets.reset();
    return status;
}

PrStatus prMediaH264DecoderDecode(PrMediaH264Decoder* decoder, PrByteView accessUnit, uint32_t lengthSize,
        PrMediaH264Picture* out) {
    *out = PrMediaH264Picture{};
    PrMediaH264SliceHeader first{};
    PrStatus status = gatherSlices(decoder, accessUnit, lengthSize, &first);
    if (status == PrStatus_Ok && decoder->sliceOffsets.count != 0)
        status = decodePicture(decoder, first, out);
    if (status != PrStatus_Ok) {
        restart(decoder);
        *out = PrMediaH264Picture{};
    }
    return status;
}

void prMediaH264DecoderReset(PrMediaH264Decoder* decoder) {
    restart(decoder);
}

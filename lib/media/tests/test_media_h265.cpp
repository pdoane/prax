// The tests of H.265 syntax and decoding, on byte streams of two encoders (data/h265), whose expectations FFmpeg's
// decoder and its trace of their headers give, and on parameter sets and slice headers that the tests write:
//
// - x265.h265: 96 frames of 64 x 48 that x265 encoded, with a pyramid of B frames, four reference pictures, an IDR
//   picture and then CRA pictures every 16 frames with their RASL pictures, a picture order count of 6 bits that
//   wraps, and scaling lists that the sequence codes in each way: explicit values, copies and defaults.
// - vt.h265: 24 frames that VideoToolbox encoded, of two IDR pictures, whose sequence holds reference picture sets.
//
// The written bitstream holds what neither encoder writes: reference picture sets that predict from the sets before
// them, slices that take the sequence's sets, and long-term reference pictures.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/count_of.h"
#include "pr/media_h265.h"
#include "pr/media_nal.h"
#include "pr/resource.h"
#include "pr/span.h"

#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// A byte stream of the test data, with its NAL units grouped into access units.
struct Stream {
    Array<uint8_t> bytes;
    Array<PrByteView> accessUnits;

    explicit Stream(const char* name) {
        const PrBlob* blob = prResourcesOpen(programResources(), name);
        REQUIRE(blob != nullptr);
        bytes.append(prBlobBytes(blob));
        prBlobRelease(blob);
        // An access unit starts at a delimiter, a parameter set or a prefix SEI message after a slice segment, and at
        // the first slice segment of a picture after a slice segment: first_slice_segment_in_pic_flag is the first bit
        // after the header.
        PrByteView stream{bytes.data(), bytes.count()};
        size_t offset = 0;
        size_t start = 0;
        bool slices = false;
        PrByteView nal{};
        while (true) {
            size_t before = offset;
            if (!prMediaNalNext(stream, 0, &offset, &nal))
                break;
            uint8_t type = prMediaH265NalType(nal);
            bool slice = type < 32;
            bool begins = (slice && nal.size > 2 && (nal.data[2] & 0x80) != 0) ||
                (type >= PrMediaH265Nal_Vps && type <= PrMediaH265Nal_AccessUnitDelimiter) ||
                type == PrMediaH265Nal_PrefixSei;
            if (begins && slices) {
                accessUnits.push(PrByteView{bytes.data() + start, before - start});
                start = before;
                slices = false;
            }
            slices = slices || slice;
        }
        if (slices)
            accessUnits.push(PrByteView{bytes.data() + start, bytes.count() - start});
    }
};

// What the decoding gives of each picture.
struct Decoded {
    int32_t poc;
    uint8_t slot;
    uint16_t stBits;
};

// Decodes every access unit of `stream`, and checks that each picture's reference pictures are pictures that the
// decoding gave before it, in the slots that it gave them, and that the picture's own slot holds none of them.
Array<Decoded> decodeAll(const Stream& stream) {
    PrMediaH265Decoder* decoder = prMediaH265DecoderCreate();
    Array<Decoded> decoded;
    int32_t slotPoc[kPrGpuH265MaxDpbSize];
    for (int32_t& poc : slotPoc)
        poc = INT32_MIN;
    for (PrByteView unit : stream.accessUnits) {
        PrMediaH265Picture picture{};
        REQUIRE(prMediaH265DecoderDecode(decoder, unit, 0, &picture) == PrStatus_Ok);
        const PrGpuH265Picture& p = picture.decode;
        if (p.sliceCount == 0)
            continue;
        REQUIRE(p.slot < picture.slots);
        for (uint32_t i = 0; i < p.referenceCount; ++i) {
            const PrGpuH265Reference& r = p.references[i];
            CHECK(r.slot != p.slot);
            CHECK(slotPoc[r.slot] == r.picOrderCnt);
        }
        for (uint8_t index : p.stCurrBefore) {
            if (index != kPrGpuH265NoReference) {
                REQUIRE(index < p.referenceCount);
                CHECK(p.references[index].picOrderCnt < p.picOrderCnt);
            }
        }
        for (uint8_t index : p.stCurrAfter) {
            if (index != kPrGpuH265NoReference) {
                REQUIRE(index < p.referenceCount);
                CHECK(p.references[index].picOrderCnt > p.picOrderCnt);
            }
        }
        slotPoc[p.slot] = p.picOrderCnt;
        decoded.push(Decoded{p.picOrderCnt, p.slot, p.numBitsForShortTermRefPicSetInSlice});
    }
    prMediaH265DecoderDestroy(decoder);
    return decoded;
}

// The positions of the up-right diagonal scan of a block of `size` x `size` (itu-t-h265 6.5.3), as raster indices.
Array<uint32_t> diagonalScan(uint32_t size) {
    Array<uint32_t> scan;
    int32_t x = 0;
    int32_t y = 0;
    while (scan.count() < size * size) {
        while (y >= 0) {
            if (x < int32_t(size) && y < int32_t(size))
                scan.push(uint32_t(y) * size + uint32_t(x));
            --y;
            ++x;
        }
        y = x;
        x = 0;
    }
    return scan;
}

// Writes the bits of a NAL unit's payload, and the unit with its emulation prevention bytes.
struct BitWriter {
    Array<uint8_t> bytes;
    uint32_t bits = 0;

    void u(uint32_t count, uint32_t value) {
        for (uint32_t i = count; i-- > 0;) {
            if (bits % 8 == 0)
                bytes.push(0);
            bytes[bytes.count() - 1] = uint8_t(bytes[bytes.count() - 1] | (((value >> i) & 1) << (7 - bits % 8)));
            ++bits;
        }
    }

    void flag(bool value) {
        u(1, value ? 1 : 0);
    }

    void ue(uint32_t value) {
        uint64_t code = uint64_t(value) + 1;
        uint32_t length = 0;
        while ((code >> length) > 1)
            ++length;
        u(length, 0);
        u(length + 1, uint32_t(code));
    }

    void se(int32_t value) {
        ue(value > 0 ? uint32_t(2 * value - 1) : uint32_t(-2 * value));
    }

    // Returns the NAL unit of `type`, of this payload and its stop bit.
    Array<uint8_t> nal(uint8_t type) {
        u(1, 1);
        while (bits % 8 != 0)
            u(1, 0);
        Array<uint8_t> out;
        out.push(uint8_t(type << 1));
        out.push(1);
        uint32_t zeros = 0;
        for (uint8_t b : bytes) {
            if (zeros >= 2 && b <= 3) {
                out.push(3);
                zeros = 0;
            }
            out.push(b);
            zeros = b == 0 ? zeros + 1 : 0;
        }
        return out;
    }
};

// Writes profile_tier_level of Main, level 3, for a sequence of one sub-layer.
void writeProfile(BitWriter& w) {
    w.u(2, 0);
    w.flag(false);
    w.u(5, 1);
    w.u(32, 0x60000000);
    w.u(4, 0x9);
    w.u(32, 0);
    w.u(12, 0);
    w.u(8, 90);
}

// Appends a NAL unit to an access unit, after a start code.
void append(Array<uint8_t>& unit, const Array<uint8_t>& nal) {
    unit.push(0);
    unit.push(0);
    unit.push(1);
    unit.append(PrByteView{nal.data(), nal.count()});
}

// The parameter sets of the written bitstream: a sequence of 64 x 64 of six pictures of buffer, of a picture order
// count of 8 bits, three reference picture sets, and two long-term pictures.
Array<uint8_t> writtenParameterSets() {
    Array<uint8_t> unit;
    BitWriter vps;
    vps.u(4, 0);
    vps.u(2, 3);
    vps.u(6, 0);
    vps.u(3, 0);
    vps.flag(true);
    vps.u(16, 0xffff);
    writeProfile(vps);
    vps.flag(true);
    vps.ue(5);
    vps.ue(2);
    vps.ue(0);
    vps.u(6, 0);
    vps.ue(0);
    vps.flag(false);
    vps.flag(false);
    append(unit, vps.nal(PrMediaH265Nal_Vps));

    BitWriter sps;
    sps.u(4, 0);
    sps.u(3, 0);
    sps.flag(true);
    writeProfile(sps);
    sps.ue(0);                          // sps_seq_parameter_set_id
    sps.ue(1);                          // 4:2:0
    sps.ue(64);
    sps.ue(64);
    sps.flag(false);
    sps.ue(0);
    sps.ue(0);
    sps.ue(4);                          // log2_max_pic_order_cnt_lsb_minus4
    sps.flag(true);
    sps.ue(5);
    sps.ue(2);
    sps.ue(0);
    sps.ue(0);
    sps.ue(3);
    sps.ue(0);
    sps.ue(3);
    sps.ue(1);
    sps.ue(1);
    sps.flag(false);                    // scaling_list_enabled_flag
    sps.flag(false);
    sps.flag(false);
    sps.flag(false);                    // pcm_enabled_flag
    sps.ue(3);                          // num_short_term_ref_pic_sets

    // Set 0: -1 and -3, both used.
    sps.ue(2);
    sps.ue(0);
    sps.ue(0);
    sps.flag(true);
    sps.ue(1);
    sps.flag(true);
    // Set 1 predicts from set 0 by -1: its pictures -1, -3 and the set's own picture move to -2, -4 and -1, of which -4
    // is not used.
    sps.flag(true);
    sps.flag(true);
    sps.ue(0);
    sps.flag(true);
    sps.flag(false);
    sps.flag(true);
    sps.flag(true);
    // Set 1's pictures -1, -2 and -4, and the set's own picture, move by +2 to 1, 0, -2 and 2. 0 is not used, nor kept,
    // and -2 is kept but not used.
    sps.flag(true);
    sps.flag(false);
    sps.ue(1);
    sps.flag(true);
    sps.flag(false);
    sps.flag(false);
    sps.flag(false);
    sps.flag(true);
    sps.flag(true);
    sps.flag(true);                     // long_term_ref_pics_present_flag
    sps.ue(2);
    sps.u(8, 0);
    sps.flag(true);
    sps.u(8, 4);
    sps.flag(false);
    sps.flag(false);
    sps.flag(false);
    sps.flag(false);
    sps.flag(false);
    append(unit, sps.nal(PrMediaH265Nal_Sps));

    BitWriter pps;
    pps.ue(0);
    pps.ue(0);
    pps.flag(false);
    pps.flag(false);
    pps.u(3, 0);
    pps.flag(false);
    pps.flag(false);
    pps.ue(0);
    pps.ue(0);
    pps.se(0);
    for (int i = 0; i < 3; ++i)
        pps.flag(false);
    pps.se(0);
    pps.se(0);
    // From pps_slice_chroma_qp_offsets_present_flag through lists_modification_present_flag.
    for (int i = 0; i < 10; ++i)
        pps.flag(false);
    pps.ue(0);
    pps.flag(false);
    pps.flag(false);
    append(unit, pps.nal(PrMediaH265Nal_Pps));
    return unit;
}

// A long-term picture that a written slice header names: by the sequence's list, or by its own count.
struct WrittenLongTerm {
    bool fromSps;
    uint32_t value;                     // lt_idx_sps, or poc_lsb_lt
    bool used;
    bool msbPresent;
    uint32_t msbCycle;
};

// Writes the slice segment header of a P slice of picture order count `poc`, which takes the sequence's set `spsSet`,
// or with a negative `spsSet`, its own set of the pictures `negatives` before it, all used, and the long-term pictures
// `longTerms`.
Array<uint8_t> writtenSlice(uint32_t poc, int32_t spsSet, Span<const uint32_t> negatives,
        Span<const WrittenLongTerm> longTerms) {
    BitWriter w;
    w.flag(true);
    w.ue(0);
    w.ue(1);
    w.u(8, poc);
    w.flag(spsSet >= 0);
    if (spsSet >= 0) {
        w.u(2, uint32_t(spsSet));
    } else {
        w.flag(false);
        w.ue(negatives.count());
        w.ue(0);
        uint32_t last = 0;
        for (uint32_t delta : negatives) {
            w.ue(delta - last - 1);
            w.flag(true);
            last = delta;
        }
    }
    uint32_t fromSps = 0;
    for (const WrittenLongTerm& lt : longTerms)
        fromSps += lt.fromSps ? 1 : 0;
    w.ue(fromSps);
    w.ue(longTerms.count() - fromSps);
    for (const WrittenLongTerm& lt : longTerms) {
        if (lt.fromSps) {
            w.u(1, lt.value);
        } else {
            w.u(8, lt.value);
            w.flag(lt.used);
        }
        w.flag(lt.msbPresent);
        if (lt.msbPresent)
            w.ue(lt.msbCycle);
    }
    w.u(8, 0xa5);                       // what follows the header, which the parse does not read
    Array<uint8_t> unit;
    append(unit, w.nal(PrMediaH265Nal_TrailR));
    return unit;
}

// Returns the picture order counts of the pictures of a reference picture set's list.
Array<int32_t> pocsOf(const PrGpuH265Picture& p, const uint8_t (&list)[8]) {
    Array<int32_t> pocs;
    for (uint8_t index : list) {
        if (index != kPrGpuH265NoReference)
            pocs.push(p.references[index].picOrderCnt);
    }
    return pocs;
}

// Returns the picture order counts of the picture's reference pictures, and whether each is long-term.
Array<int32_t> referencePocs(const PrGpuH265Picture& p, bool longTerm) {
    Array<int32_t> pocs;
    for (uint32_t i = 0; i < p.referenceCount; ++i) {
        if (p.references[i].longTerm == longTerm)
            pocs.push(p.references[i].picOrderCnt);
    }
    return pocs;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an H.265 sequence parameter set holds its syntax, and its scaling lists as the decoding takes them") {
    Stream stream("h265/x265.h265");
    PrByteView nal{};
    size_t offset = 0;
    PrGpuH265Sps sps{};
    while (prMediaNalNext(stream.accessUnits[0], 0, &offset, &nal)) {
        if (prMediaH265NalType(nal) == PrMediaH265Nal_Sps)
            REQUIRE(prMediaH265SpsParse(nal, &sps) == PrStatus_Ok);
    }
    CHECK(sps.picWidthInLumaSamples == 64);
    CHECK(sps.picHeightInLumaSamples == 48);
    CHECK(prMediaH265DisplayExtent(&sps) == PrUVec2{64, 48});
    CHECK(sps.profileTierLevel.generalProfileIdc == 1);
    CHECK(sps.chromaFormatIdc == 1);
    CHECK(sps.bitDepthLuma == 8);
    CHECK(sps.log2MaxPicOrderCntLsb == 6);
    CHECK(sps.decPicBufMgr.maxDecPicBuffering[0] == 5);
    REQUIRE(sps.scalingListEnabled);
    REQUIRE(sps.scalingListDataPresent);
    // The lists that the list file gave x265 in raster order, in the order of the syntax: explicit, copied and default.
    Array<uint32_t> scan4 = diagonalScan(4);
    Array<uint32_t> scan8 = diagonalScan(8);
    auto ramp4 = [](uint32_t i) { return uint8_t(8 + 3 * i); };
    auto ramp4b = [](uint32_t i) { return uint8_t(40 - 2 * i); };
    auto ramp8 = [](uint32_t i) { return uint8_t(10 + i); };
    auto ramp8b = [](uint32_t i) { return uint8_t(80 - i); };
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(sps.scalingLists.list4x4[0][i] == ramp4(scan4[i]));
        CHECK(sps.scalingLists.list4x4[1][i] == ramp4(scan4[i]));
        CHECK(sps.scalingLists.list4x4[2][i] == 16);
        CHECK(sps.scalingLists.list4x4[3][i] == ramp4b(scan4[i]));
        CHECK(sps.scalingLists.list4x4[4][i] == ramp4(scan4[i]));
    }
    for (uint32_t i = 0; i < 64; ++i) {
        CHECK(sps.scalingLists.list8x8[1][i] == ramp8(scan8[i]));
        CHECK(sps.scalingLists.list8x8[5][i] == ramp8(scan8[i]));
        CHECK(sps.scalingLists.list16x16[1][i] == ramp8(scan8[i]));
        CHECK(sps.scalingLists.list16x16[2][i] == ramp8b(scan8[i]));
        CHECK(sps.scalingLists.list32x32[0][i] == ramp8b(scan8[i]));
        CHECK(sps.scalingLists.list32x32[1][i] == ramp8b(scan8[i]));
    }
    // x265 codes the inter lists as copies of the intra lists of the same values, whose DC coefficients they take
    // (itu-t-h265 7.4.5), though the list file gave them others.
    const uint8_t dc16[6] = {20, 20, 30, 30, 20, 20};
    for (uint32_t i = 0; i < 6; ++i)
        CHECK(sps.scalingLists.dc16x16[i] == dc16[i]);
    CHECK(sps.scalingLists.dc32x32[0] == 18);
    CHECK(sps.scalingLists.dc32x32[1] == 18);
}

TEST_CASE("H.265 pictures count in presentation order as FFmpeg counts them, through wraps and CRA pictures") {
    // The counts that FFmpeg's decoder gives each picture, in decoding order.
    const int32_t x265[] = {
        0, 3, 2, 1, 6, 5, 4, 10, 8, 7, 9, 12, 11, 16, 14, 13, 15, 19, 18, 17, 23, 21, 20, 22, 26, 25, 24, 28, 27, 32, 30,
        29, 31, 36, 34, 33, 35, 40, 38, 37, 39, 43, 42, 41, 45, 44, 48, 47, 46, 51, 50, 49, 54, 53, 52, 56, 55, 59, 58,
        57, 61, 60, 64, 63, 62, 68, 66, 65, 67, 69, 73, 71, 70, 72, 76, 75, 74, 80, 78, 77, 79, 84, 82, 81, 83, 86, 85,
        90, 88, 87, 89, 92, 91, 95, 94, 93,
    };
    // The bits of each slice header's own reference picture set, by the positions of FFmpeg's trace of the headers.
    const uint16_t x265Bits[] = {
        0, 8, 12, 12, 16, 20, 14, 20, 22, 16, 18, 20, 20, 24, 24, 20, 22, 8, 12, 12, 18, 22, 16, 18, 20, 22, 16, 20,
        20, 24, 22, 18, 20, 10, 14, 14, 14, 20, 24, 18, 20, 22, 24, 16, 20, 20, 22, 20, 16, 8, 12, 12, 16, 20, 14, 18,
        18, 20, 20, 16, 20, 18, 20, 20, 16, 10, 14, 14, 14, 16, 22, 22, 18, 20, 22, 22, 16, 22, 24, 16, 18, 10, 14, 14,
        14, 18, 20, 24, 24, 20, 22, 24, 20, 22, 22, 18,
    };
    Array<Decoded> decoded = decodeAll(Stream("h265/x265.h265"));
    REQUIRE(decoded.count() == countOf(x265));
    for (uint32_t i = 0; i < decoded.count(); ++i) {
        CAPTURE(i);
        CHECK(decoded[i].poc == x265[i]);
        CHECK(decoded[i].stBits == x265Bits[i]);
    }

    const int32_t vt[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const uint16_t vtBits[] = {0, 7, 9, 7, 9, 7, 9, 7, 9, 7, 9, 7, 0, 7, 9, 7, 9, 7, 9, 7, 9, 7, 9, 7};
    decoded = decodeAll(Stream("h265/vt.h265"));
    REQUIRE(decoded.count() == countOf(vt));
    for (uint32_t i = 0; i < decoded.count(); ++i) {
        CAPTURE(i);
        CHECK(decoded[i].poc == vt[i]);
        CHECK(decoded[i].stBits == vtBits[i]);
    }
}

TEST_CASE("a stream decodes from a CRA picture without its RASL pictures, and again from the next IRAP after a reset") {
    Stream stream("h265/x265.h265");
    PrMediaH265Decoder* decoder = prMediaH265DecoderCreate();
    // From the CRA picture of count 16, the 14th access unit, the RASL pictures 14, 13 and 15 have nothing to predict
    // from, and the decoding passes over them.
    Array<int32_t> pocs;
    for (uint32_t i = 13; i < 20; ++i) {
        PrMediaH265Picture picture{};
        REQUIRE(prMediaH265DecoderDecode(decoder, stream.accessUnits[i], 0, &picture) == PrStatus_Ok);
        if (picture.decode.sliceCount != 0)
            pocs.push(picture.decode.picOrderCnt);
    }
    CHECK(pocs == Array<int32_t>({16, 19, 18, 17}));
    // After a reset, the pictures before the next IRAP picture are passed over.
    prMediaH265DecoderReset(decoder);
    pocs.clear();
    for (uint32_t i = 20; i < 32; ++i) {
        PrMediaH265Picture picture{};
        REQUIRE(prMediaH265DecoderDecode(decoder, stream.accessUnits[i], 0, &picture) == PrStatus_Ok);
        if (picture.decode.sliceCount != 0)
            pocs.push(picture.decode.picOrderCnt);
    }
    CHECK(pocs == Array<int32_t>({32}));
    prMediaH265DecoderDestroy(decoder);
}

TEST_CASE("reference picture sets that predict from the sets before them derive their pictures as the standard does") {
    Array<uint8_t> sets = writtenParameterSets();
    PrByteView nal{};
    size_t offset = 0;
    PrGpuH265Sps sps{};
    while (prMediaNalNext(PrByteView{sets.data(), sets.count()}, 0, &offset, &nal)) {
        if (prMediaH265NalType(nal) == PrMediaH265Nal_Sps)
            REQUIRE(prMediaH265SpsParse(nal, &sps) == PrStatus_Ok);
    }
    REQUIRE(sps.numShortTermRefPicSets == 3);
    const PrGpuH265ShortTermRefPicSet& set1 = sps.shortTermRefPicSets[1];
    CHECK(set1.interRefPicSetPrediction);
    CHECK(set1.numNegativePics == 3);
    CHECK(set1.numPositivePics == 0);
    CHECK(set1.deltaPocS0[0] == -1);
    CHECK(set1.deltaPocS0[1] == -2);
    CHECK(set1.deltaPocS0[2] == -4);
    CHECK(set1.usedByCurrPicS0 == 0b011);
    const PrGpuH265ShortTermRefPicSet& set2 = sps.shortTermRefPicSets[2];
    CHECK(set2.numNegativePics == 1);
    CHECK(set2.numPositivePics == 2);
    CHECK(set2.deltaPocS0[0] == -2);
    CHECK(set2.usedByCurrPicS0 == 0);
    CHECK(set2.deltaPocS1[0] == 1);
    CHECK(set2.deltaPocS1[1] == 2);
    CHECK(set2.usedByCurrPicS1 == 0b11);
    CHECK(sps.numLongTermRefPicsSps == 2);
    CHECK(sps.ltRefPicPocLsbSps[1] == 4);
    CHECK(sps.usedByCurrPicLtSps == 0b01);
}

TEST_CASE("slices take the sequence's sets and their own, and long-term pictures stay until a set leaves them out") {
    PrMediaH265Decoder* decoder = prMediaH265DecoderCreate();
    // An IDR picture, with the parameter sets.
    Array<uint8_t> idr = writtenParameterSets();
    BitWriter w;
    w.flag(true);
    w.flag(false);
    w.ue(0);
    w.ue(2);
    w.u(8, 0xa5);
    append(idr, w.nal(PrMediaH265Nal_IdrNLp));
    PrMediaH265Picture picture{};
    REQUIRE(prMediaH265DecoderDecode(decoder, PrByteView{idr.data(), idr.count()}, 0, &picture) == PrStatus_Ok);
    CHECK(picture.decode.idr);
    CHECK(picture.decode.picOrderCnt == 0);
    CHECK(picture.slots == 6);

    auto decode = [&](const Array<uint8_t>& unit) {
        picture = PrMediaH265Picture{};
        REQUIRE(prMediaH265DecoderDecode(decoder, PrByteView{unit.data(), unit.count()}, 0, &picture) == PrStatus_Ok);
        REQUIRE(picture.decode.sliceCount == 1);
        return picture.decode;
    };
    const uint32_t previous[] = {1};
    const uint32_t previousTwo[] = {1, 2};
    const uint32_t threeBack[] = {3};
    const WrittenLongTerm byList[] = {{.fromSps = true, .value = 0}};
    const WrittenLongTerm byCount[] = {{.fromSps = false, .value = 0, .used = false, .msbPresent = true}};
    // Pictures 1 and 2 take their own sets, of 7 and 9 bits.
    PrGpuH265Picture p = decode(writtenSlice(1, -1, previous, {}));
    CHECK(pocsOf(p, p.stCurrBefore) == Array<int32_t>({0}));
    CHECK(p.numBitsForShortTermRefPicSetInSlice == 7);
    p = decode(writtenSlice(2, -1, previousTwo, {}));
    CHECK(pocsOf(p, p.stCurrBefore) == Array<int32_t>({1, 0}));
    CHECK(p.numBitsForShortTermRefPicSetInSlice == 9);
    // Picture 3 takes set 0, of -1 and -3, which leaves out picture 1.
    p = decode(writtenSlice(3, 0, {}, {}));
    CHECK(p.shortTermRefPicSetSps);
    CHECK(p.numBitsForShortTermRefPicSetInSlice == 0);
    CHECK(pocsOf(p, p.stCurrBefore) == Array<int32_t>({2, 0}));
    CHECK(referencePocs(p, false) == Array<int32_t>({0, 2}));
    // Picture 4 takes set 1, of -1, -2 and -4, of which -4, picture 0, stays without being used.
    p = decode(writtenSlice(4, 1, {}, {}));
    CHECK(pocsOf(p, p.stCurrBefore) == Array<int32_t>({3, 2}));
    CHECK(referencePocs(p, false) == Array<int32_t>({0, 2, 3}));
    // Picture 5 makes picture 0 long-term, by the LSBs of the sequence's first long-term picture, and uses it.
    p = decode(writtenSlice(5, -1, previous, byList));
    CHECK(pocsOf(p, p.ltCurr) == Array<int32_t>({0}));
    CHECK(referencePocs(p, true) == Array<int32_t>({0}));
    CHECK(referencePocs(p, false) == Array<int32_t>({4}));
    // Picture 6 keeps it by its whole count, without using it.
    p = decode(writtenSlice(6, -1, previous, byCount));
    CHECK(pocsOf(p, p.ltCurr).count() == 0);
    CHECK(referencePocs(p, true) == Array<int32_t>({0}));
    // Picture 7 leaves it out, and it goes.
    p = decode(writtenSlice(7, -1, previous, {}));
    CHECK(referencePocs(p, true).count() == 0);
    CHECK(referencePocs(p, false) == Array<int32_t>({6}));
    // A picture that uses a picture that the buffer lacks fails, and the decoding waits for an IRAP picture.
    Array<uint8_t> missing = writtenSlice(8, -1, threeBack, {});
    CHECK(prMediaH265DecoderDecode(decoder, PrByteView{missing.data(), missing.count()}, 0, &picture) ==
        PrStatus_InvalidData);
    prMediaH265DecoderDestroy(decoder);
}

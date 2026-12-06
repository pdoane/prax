// The tests of H.264 syntax and decoding, on byte streams that x264 encoded (data/h264):
//
// - b.h264: 12 frames of 64 x 48 at High profile, with two B frames and a pyramid of reference B frames, three
//   reference frames, IDR pictures every 8 frames, reordered reference lists, and adaptive reference marking.
// - p.h264: 6 frames at Baseline profile, without B frames, two reference frames, IDR pictures every 4 frames.
// - long.h264: 48 frames as b.h264 with one IDR picture, whose frame_num and pic_order_cnt_lsb wrap.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/media_h264.h"
#include "pr/media_nal.h"
#include "pr/resource.h"
#include "pr/sort.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace pr;

namespace {

// A byte stream of the test data, with its NAL units grouped into access units.
struct Stream {
    Array<uint8_t> bytes;
    Array<PrByteView> accessUnits;

    explicit Stream(const char* name) {
        PrBlob* blob = prResourceOpen(name);
        REQUIRE(blob != nullptr);
        bytes.append(prBlobBytes(blob));
        prBlobRelease(blob);
        // An access unit starts at a delimiter, a parameter set or an SEI message after a slice, and at the first slice
        // of a picture after a slice: one whose first_mb_in_slice, its first ue(v), is 0, a code of a single 1.
        PrByteView stream{bytes.data(), bytes.count()};
        size_t offset = 0;
        size_t start = 0;
        bool slices = false;
        PrByteView nal{};
        while (true) {
            size_t before = offset;
            if (!prMediaNalNext(stream, 0, &offset, &nal))
                break;
            uint8_t type = prMediaH264NalType(nal);
            bool slice = type == PrMediaH264Nal_Slice || type == PrMediaH264Nal_Idr;
            bool begins = (slice && nal.size > 1 && (nal.data[1] & 0x80) != 0) || type == PrMediaH264Nal_Sps ||
                type == PrMediaH264Nal_Pps || type == PrMediaH264Nal_Sei || type == PrMediaH264Nal_AccessUnitDelimiter;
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
    uint32_t frameNum;
    int32_t picOrderCnt;
    bool reference;
    Array<uint32_t> referenceFrameNums;     // in ascending order
};

// Decodes every access unit of a stream, and checks what holds of every picture: it decodes into a slot that no
// reference picture holds, its reference pictures hold slots of their own, and its slices are its NAL units after start
// codes.
Array<Decoded> decodeAll(const Stream& stream) {
    PrMediaH264Decoder* decoder = prMediaH264DecoderCreate();
    Array<Decoded> out;
    for (PrByteView unit : stream.accessUnits) {
        PrMediaH264Picture picture{};
        REQUIRE(prMediaH264DecoderDecode(decoder, unit, 0, &picture) == PrStatus_Ok);
        REQUIRE(picture.sliceCount != 0);
        CHECK(picture.slot < picture.slots);
        CHECK(picture.slots == picture.sps->maxNumRefFrames + 1);
        Decoded d{
            .frameNum = picture.header.frameNum,
            .picOrderCnt = picture.picOrderCnt,
            .reference = picture.reference,
        };
        for (uint32_t i = 0; i < picture.referenceCount; ++i) {
            const PrMediaH264Reference& r = picture.references[i];
            CHECK(r.slot != picture.slot);
            CHECK(r.slot < picture.slots);
            for (uint32_t j = 0; j < i; ++j)
                CHECK(picture.references[j].slot != r.slot);
            d.referenceFrameNums.push(r.frameNum);
        }
        sortItems(d.referenceFrameNums.span(), [](uint32_t a, uint32_t b) { return a < b; });
        for (uint32_t i = 0; i < picture.sliceCount; ++i) {
            const uint8_t* at = picture.bitstream.data + picture.sliceOffsets[i];
            CHECK((at[0] == 0 && at[1] == 0 && at[2] == 1));
            uint8_t type = prMediaH264NalType(PrByteView{at + 3, 1});
            CHECK((type == PrMediaH264Nal_Slice || type == PrMediaH264Nal_Idr));
        }
        out.push(static_cast<Decoded&&>(d));
    }
    prMediaH264DecoderDestroy(decoder);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a byte stream's NAL units follow start codes of three or four bytes, and leave out the zeros after them") {
    const uint8_t bytes[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3, 0, 0, 1, 0x65, 4, 0, 0};
    PrByteView stream{bytes, sizeof(bytes)};
    size_t offset = 0;
    PrByteView nal{};
    REQUIRE(prMediaNalNext(stream, 0, &offset, &nal));
    CHECK(nal.size == 3);
    CHECK(prMediaH264NalType(nal) == PrMediaH264Nal_Sps);
    REQUIRE(prMediaNalNext(stream, 0, &offset, &nal));
    CHECK(nal.size == 2);
    CHECK(prMediaH264NalType(nal) == PrMediaH264Nal_Pps);
    REQUIRE(prMediaNalNext(stream, 0, &offset, &nal));
    CHECK(nal.size == 2);
    CHECK(prMediaH264NalType(nal) == PrMediaH264Nal_Idr);
    CHECK(prMediaH264NalRefIdc(nal) == 3);
    CHECK_FALSE(prMediaNalNext(stream, 0, &offset, &nal));
    CHECK(nal.size == 0);
}

TEST_CASE("a sample's NAL units follow their lengths, and one whose length runs past the sample ends it") {
    const uint8_t bytes[] = {0, 2, 0x67, 1, 0, 1, 0x68, 0, 9, 0x65};
    PrByteView sample{bytes, sizeof(bytes)};
    size_t offset = 0;
    PrByteView nal{};
    REQUIRE(prMediaNalNext(sample, 2, &offset, &nal));
    CHECK(nal.size == 2);
    REQUIRE(prMediaNalNext(sample, 2, &offset, &nal));
    CHECK(nal.size == 1);
    CHECK(prMediaH264NalType(nal) == PrMediaH264Nal_Pps);
    CHECK_FALSE(prMediaNalNext(sample, 2, &offset, &nal));
}

TEST_CASE("a sequence parameter set holds its syntax, with its usability information") {
    Stream stream("h264/b.h264");
    size_t offset = 0;
    PrByteView nal{};
    REQUIRE(prMediaNalNext(PrByteView{stream.bytes.data(), stream.bytes.count()}, 0, &offset, &nal));
    PrMediaH264Sps sps{};
    REQUIRE(prMediaH264SpsParse(nal, &sps) == PrStatus_Ok);
    CHECK(sps.profileIdc == 100);
    CHECK(sps.levelIdc == 10);
    CHECK(sps.id == 0);
    CHECK(sps.chromaFormatIdc == 1);
    CHECK(sps.bitDepthLuma == 8);
    CHECK_FALSE(sps.scalingMatrixPresent);
    CHECK(sps.log2MaxFrameNum == 4);
    CHECK(sps.picOrderCntType == 0);
    CHECK(sps.log2MaxPicOrderCntLsb == 6);
    CHECK(sps.maxNumRefFrames == 4);
    CHECK(sps.picWidthInMbs == 4);
    CHECK(sps.picHeightInMapUnits == 3);
    CHECK(sps.frameMbsOnly);
    CHECK(sps.direct8x8Inference);
    CHECK_FALSE(sps.frameCropping);
    REQUIRE(sps.vuiParametersPresent);
    CHECK(sps.vui.aspectRatioIdc == 1);
    CHECK(sps.vui.numUnitsInTick == 1);
    CHECK(sps.vui.timeScale == 20);
    REQUIRE(sps.vui.bitstreamRestriction);
    CHECK(sps.vui.maxNumReorderFrames == 2);
    CHECK(sps.vui.maxDecFrameBuffering == 4);

    // The picture parameter set names it, and has the syntax of the High profile after its base.
    REQUIRE(prMediaNalNext(PrByteView{stream.bytes.data(), stream.bytes.count()}, 0, &offset, &nal));
    const PrMediaH264Sps* table[kPrMediaH264MaxSps] = {&sps};
    PrMediaH264Pps pps{};
    REQUIRE(prMediaH264PpsParse(nal, table, &pps) == PrStatus_Ok);
    CHECK(pps.entropyCodingMode);
    CHECK(pps.numRefIdxL0DefaultActive == 3);
    CHECK(pps.numRefIdxL1DefaultActive == 1);
    CHECK(pps.weightedPred);
    CHECK(pps.weightedBipredIdc == 2);
    CHECK(pps.picInitQpMinus26 == -3);
    CHECK(pps.chromaQpIndexOffset == -2);
    CHECK(pps.deblockingFilterControlPresent);
    CHECK(pps.transform8x8Mode);
    CHECK(pps.secondChromaQpIndexOffset == -2);

    // A picture parameter set of a sequence that the table lacks is malformed.
    const PrMediaH264Sps* none[kPrMediaH264MaxSps] = {};
    CHECK(prMediaH264PpsParse(nal, none, &pps) == PrStatus_InvalidData);
}

TEST_CASE("the decoding counts pictures in presentation order, and holds the reference frames that marking leaves") {
    Stream stream("h264/b.h264");
    REQUIRE(stream.accessUnits.count() == 12);
    Array<Decoded> pictures = decodeAll(stream);
    // In decoding order: I P B b P B b P, then an IDR picture again. The lower-case b are not reference pictures.
    const int32_t orders[] = {0, 6, 2, 4, 12, 8, 10, 14, 0, 6, 2, 4};
    const bool references[] = {true, true, true, false, true, true, false, true, true, true, true, false};
    for (uint32_t i = 0; i < 12; ++i) {
        CAPTURE(i);
        CHECK(pictures[i].picOrderCnt == orders[i]);
        CHECK(pictures[i].reference == references[i]);
    }
    // Before the fifth P frame (frame_num 3), the buffer holds its 3 earlier references.
    CHECK(pictures[4].referenceFrameNums == Array<uint32_t>({0, 1, 2}));
    // The B frame of frame_num 4 marks frames 0 and 2 unused (memory_management_control_operation 1), so the B frame
    // after it holds 1, 3 and 4.
    CHECK(pictures[5].referenceFrameNums == Array<uint32_t>({0, 1, 2, 3}));
    CHECK(pictures[6].referenceFrameNums == Array<uint32_t>({1, 3, 4}));
    CHECK(pictures[7].referenceFrameNums == Array<uint32_t>({1, 3, 4}));
    // An IDR picture forgets them.
    CHECK(pictures[8].referenceFrameNums.isEmpty());
    CHECK(pictures[9].referenceFrameNums == Array<uint32_t>({0}));
}

TEST_CASE("the sliding window keeps the latest reference frames, and type 2 counts follow frame_num") {
    Stream stream("h264/p.h264");
    REQUIRE(stream.accessUnits.count() == 6);
    Array<Decoded> pictures = decodeAll(stream);
    const int32_t orders[] = {0, 2, 4, 6, 0, 2};
    for (uint32_t i = 0; i < 6; ++i) {
        CAPTURE(i);
        CHECK(pictures[i].picOrderCnt == orders[i]);
    }
    CHECK(pictures[2].referenceFrameNums == Array<uint32_t>({0, 1}));
    CHECK(pictures[3].referenceFrameNums == Array<uint32_t>({1, 2}));
    CHECK(pictures[5].referenceFrameNums == Array<uint32_t>({0}));
}

TEST_CASE("picture order counts and frame numbers wrap, and the counts still give each picture its place") {
    Stream stream("h264/long.h264");
    REQUIRE(stream.accessUnits.count() == 48);
    Array<Decoded> pictures = decodeAll(stream);
    // x264 counts two a frame: in presentation order, the counts are 0, 2, 4 and on, past the 64 of the counts' least
    // significant bits and the 16 of frame_num.
    Array<int32_t> orders;
    for (const Decoded& d : pictures)
        orders.push(d.picOrderCnt);
    sortItems(orders.span(), [](int32_t a, int32_t b) { return a < b; });
    for (uint32_t i = 0; i < orders.count(); ++i)
        CHECK(orders[i] == int32_t(2 * i));
}

TEST_CASE("a stream decodes from its first IDR picture, and again from the next after a reset") {
    Stream stream("h264/b.h264");
    PrMediaH264Decoder* decoder = prMediaH264DecoderCreate();
    PrMediaH264Picture picture{};
    // The parameter sets come before the first picture, in its access unit.
    REQUIRE(prMediaH264DecoderDecode(decoder, stream.accessUnits[0], 0, &picture) == PrStatus_Ok);
    CHECK(picture.idr);
    prMediaH264DecoderReset(decoder);
    // A picture before the next IDR picture gives nothing to decode.
    REQUIRE(prMediaH264DecoderDecode(decoder, stream.accessUnits[1], 0, &picture) == PrStatus_Ok);
    CHECK(picture.sliceCount == 0);
    REQUIRE(prMediaH264DecoderDecode(decoder, stream.accessUnits[8], 0, &picture) == PrStatus_Ok);
    CHECK(picture.idr);
    CHECK(picture.referenceCount == 0);
    prMediaH264DecoderDestroy(decoder);
}

TEST_CASE("scaling lists fall back to the defaults, to the list before them, and to the sequence's") {
    PrMediaH264Sps sps{};
    PrMediaH264Pps pps{};
    PrMediaH264ScalingLists lists{};
    // Without matrices, every list is flat.
    prMediaH264ScalingLists(&sps, &pps, &lists);
    CHECK(lists.list4x4[5][15] == 16);
    CHECK(lists.list8x8[1][63] == 16);
    // A sequence that codes its first 4x4 list: the next two copy it, the inter lists take their default, and the first
    // two 8x8 lists theirs.
    sps.scalingMatrixPresent = true;
    sps.scalingListPresent = 1;
    for (uint32_t j = 0; j < 16; ++j)
        sps.scalingLists.list4x4[0][j] = uint8_t(j + 1);
    prMediaH264ScalingLists(&sps, &pps, &lists);
    CHECK(lists.list4x4[2][15] == 16);
    CHECK(lists.list4x4[3][0] == 10);
    CHECK(lists.list4x4[5][15] == 34);
    CHECK(lists.list8x8[0][0] == 6);
    CHECK(lists.list8x8[1][63] == 35);
    // A picture's set that codes none of its lists takes the sequence's by fall-back rule B, and a list that asks for
    // the default takes it.
    pps.scalingMatrixPresent = true;
    pps.scalingListPresent = 1u << 3;
    pps.scalingListDefault = 1u << 3;
    prMediaH264ScalingLists(&sps, &pps, &lists);
    CHECK(lists.list4x4[1][15] == 16);
    CHECK(lists.list4x4[3][15] == 34);
}

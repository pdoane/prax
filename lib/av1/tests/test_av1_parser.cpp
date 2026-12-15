// The tests of the parser of frames, through the public API alone, on the streams of inter frames that SVT-AV1 encoded
// (test_av1_headers.cpp describes them), each split into its temporal units as a container gives them.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/resource.h"

#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// The OBU types of a sequence header, a temporal delimiter, a frame header and a frame (AV1 6.2.2).
constexpr uint32_t kSequenceHeader = 1;
constexpr uint32_t kTemporalDelimiter = 2;
constexpr uint32_t kFrameHeader = 3;
constexpr uint32_t kFrame = 6;

// A stream and its temporal units, each from its temporal delimiter.
struct Stream {
    BlobRef blob;
    PrByteView bytes;
    Array<PrByteView> units;
};

// Returns the type of the OBU at `at` of `bytes`, and moves `at` past it.
uint32_t nextObu(PrByteView bytes, size_t* at) {
    const uint8_t header = bytes.data[*at];
    size_t p = *at + 1 + ((header >> 2) & 1);
    uint64_t size = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint8_t byte = bytes.data[p++];
        size |= uint64_t(byte & 0x7F) << (7 * i);
        if ((byte & 0x80) == 0)
            break;
    }
    *at = p + size_t(size);
    return (header >> 3) & 0xF;
}

Stream openStream(const char* name) {
    Stream stream;
    stream.blob = BlobRef::adopt(prResourcesOpen(programResources(), name));
    REQUIRE(stream.blob != nullptr);
    stream.bytes = prBlobBytes(stream.blob.get());
    size_t start = 0;
    size_t at = 0;
    while (at < stream.bytes.size) {
        const size_t obu = at;
        if (nextObu(stream.bytes, &at) == kTemporalDelimiter && obu != 0) {
            stream.units.push({stream.bytes.data + start, obu - start});
            start = obu;
        }
    }
    stream.units.push({stream.bytes.data + start, stream.bytes.size - start});
    return stream;
}

// What the frames of a stream add up to.
struct Totals {
    uint32_t frames;
    uint32_t shownExisting;
    uint32_t interFrames;
    uint32_t warps;                     // of global motion that is not the identity
};

// Returns the first sequence header OBU of `stream`, whole.
PrByteView sequenceHeaderObu(const Stream& stream) {
    size_t at = 0;
    while (at < stream.bytes.size) {
        const size_t obu = at;
        if (nextObu(stream.bytes, &at) == kSequenceHeader)
            return {stream.bytes.data + obu, at - obu};
    }
    FAIL("no sequence header");
    return {};
}

// Parses each temporal unit of `stream`, after the configuration OBUs `config`, and checks each frame against the
// references that the parser gives with it: an inter frame's references hold frames, of the order hints that its header
// gives them, and each frame lies within its temporal unit.
Totals parseStream(PrAv1Parser* parser, const Stream& stream, PrByteView config = {}) {
    Totals totals = {};
    for (PrByteView unit : stream.units) {
        prAv1ParserBegin(parser, config, unit, 0);
        PrAv1Frame frame = {};
        PrStatus status = PrStatus_Ok;
        while ((status = prAv1ParserNext(parser, &frame)) == PrStatus_Ok) {
            ++totals.frames;
            const PrAv1FrameHeader& header = *frame.header;
            REQUIRE(frame.headerOffset < unit.size);
            size_t at = frame.headerOffset;
            const uint32_t type = nextObu(unit, &at);
            CHECK((type == kFrameHeader || type == kFrame));
            if (header.showExistingFrame) {
                ++totals.shownExisting;
                CHECK(frame.tileCount == 0);
                CHECK(frame.references[header.frameToShowMapIdx]->valid);
                continue;
            }
            CHECK(frame.tileCount == header.tileInfo.cols * header.tileInfo.rows);
            for (uint32_t i = 0; i < frame.tileCount; ++i) {
                const PrAv1Tile& tile = frame.tiles[i];
                CHECK(tile.data.size > 0);
                CHECK(tile.data.data >= unit.data + frame.headerOffset);
                CHECK(tile.data.data + tile.data.size <= unit.data + unit.size);
                CHECK(tile.miColEnd == header.tileInfo.miColStarts[i % header.tileInfo.cols + 1]);
            }
            if (header.frameType == PrAv1FrameType_Key || header.frameType == PrAv1FrameType_IntraOnly)
                continue;
            ++totals.interFrames;
            for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i) {
                const PrAv1Reference& reference = *frame.references[header.refFrameIdx[i]];
                CHECK(reference.valid);
                CHECK(reference.orderHint == header.orderHints[PrAv1RefFrame_Last + i]);
                const PrAv1GlobalMotion& motion = header.globalMotion[PrAv1RefFrame_Last + i];
                if (motion.type != PrAv1Warp_Identity) {
                    ++totals.warps;
                    CHECK(motion.valid);
                }
            }
        }
        CHECK(status == PrStatus_NotFound);
    }
    return totals;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a parser walks temporal units' frames with the references that the frames before them leave") {
    const Stream stream = openStream("av1/ra.obu");
    PrAv1Parser* parser = prAv1ParserCreate();
    const Totals totals = parseStream(parser, stream);
    // The frames that FFmpeg's trace counts: 48 that it codes, and 9 that show frames it coded before.
    CHECK(totals.frames == 57);
    CHECK(totals.shownExisting == 9);
    CHECK(totals.interFrames == 45);
    prAv1ParserDestroy(parser);
}

TEST_CASE("a parser takes the bitstream's sequence header over its configuration's, in the units after it too") {
    // A configuration whose sequence header is another stream's, of 10 bits and low delay, as a container's copy may
    // differ from the bitstream's. The units that hold no sequence header parse with the bitstream's last one.
    const Stream stream = openStream("av1/ra.obu");
    const Stream other = openStream("av1/ld.obu");
    PrAv1Parser* parser = prAv1ParserCreate();
    const Totals totals = parseStream(parser, stream, sequenceHeaderObu(other));
    CHECK(totals.frames == 57);
    CHECK(totals.shownExisting == 9);
    CHECK(totals.interFrames == 45);
    prAv1ParserDestroy(parser);
}

TEST_CASE("a parser gives the sequence header of a stream of 10 bits, and its frames") {
    const Stream stream = openStream("av1/ld.obu");
    PrAv1Parser* parser = prAv1ParserCreate();
    prAv1ParserBegin(parser, {}, stream.units[0], 0);
    PrAv1Frame frame = {};
    REQUIRE(prAv1ParserNext(parser, &frame) == PrStatus_Ok);
    CHECK(frame.sequence->color.bitDepth == 10);
    CHECK(frame.sequence->maxFrameWidth == 128);
    CHECK(frame.header->frameType == PrAv1FrameType_Key);
    prAv1ParserForget(parser);
    CHECK(parseStream(parser, stream).frames == 30);
    prAv1ParserDestroy(parser);
}

TEST_CASE("a parser gives frames' global motion, whose warps are valid") {
    PrAv1Parser* parser = prAv1ParserCreate();
    CHECK(parseStream(parser, openStream("av1/zoom.obu")).warps > 0);
    prAv1ParserForget(parser);
    CHECK(parseStream(parser, openStream("av1/rotate.obu")).warps > 0);
    prAv1ParserDestroy(parser);
}

TEST_CASE("a parser that forgets its references refuses frames that predict, and resumes at a key frame") {
    const Stream stream = openStream("av1/ra.obu");
    PrAv1Parser* parser = prAv1ParserCreate();
    PrAv1Frame frame = {};
    prAv1ParserBegin(parser, {}, stream.units[0], 0);
    REQUIRE(prAv1ParserNext(parser, &frame) == PrStatus_Ok);
    REQUIRE(prAv1ParserNext(parser, &frame) == PrStatus_NotFound);
    // A seek: the next unit's frames predict from frames that the parser forgot.
    prAv1ParserForget(parser);
    prAv1ParserBegin(parser, {}, stream.units[2], 0);
    CHECK(prAv1ParserNext(parser, &frame) == PrStatus_InvalidState);
    prAv1ParserForget(parser);
    prAv1ParserBegin(parser, {}, stream.units[0], 0);
    REQUIRE(prAv1ParserNext(parser, &frame) == PrStatus_Ok);
    CHECK(frame.header->frameType == PrAv1FrameType_Key);
    for (uint32_t i = 0; i < uint32_t(kPrAv1NumRefFrames); ++i)
        CHECK_FALSE(frame.references[i]->valid);
    prAv1ParserDestroy(parser);
}

TEST_CASE("a temporal unit that ends inside a frame is truncated") {
    const Stream stream = openStream("av1/ra.obu");
    PrAv1Parser* parser = prAv1ParserCreate();
    PrByteView unit = stream.units[0];
    unit.size -= 1;
    prAv1ParserBegin(parser, {}, unit, 0);
    PrAv1Frame frame = {};
    CHECK(prAv1ParserNext(parser, &frame) == PrStatus_Truncated);
    prAv1ParserDestroy(parser);
}

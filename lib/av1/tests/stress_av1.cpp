// lib/av1's stress test (./dev.sh stress av1): each of aomenc's bitstreams (tools/harness/av1_vectors.h) with each byte
// flipped and each proper prefix, which the decoder fails or decodes to a picture, and never reads or writes past what
// it was given. What the cases cannot see, a read or a write out of bounds, the sanitizer build sees: `./dev.sh stress
// asan av1`.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/string.h"

#include "tools/harness/av1_vectors.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr uint8_t kFlips[] = {0x01, 0x80, 0xff};

// A bitstream of the vectors, and whether it is one picture, whose every proper prefix fails.
struct Vector {
    const char* name;
    PrByteView obus;
    bool whole;
};

// aomenc's two frames are a key frame and an inter frame, and a prefix that holds the key frame decodes it.
const Vector kVectors[] = {
    {"still", {kStillObus, sizeof(kStillObus)}, true},
    {"tiled grain", {kTiledGrainObus, sizeof(kTiledGrainObus)}, true},
    {"two frames", {kTwoFramesObus, sizeof(kTwoFramesObus)}, false},
    {"superres", {kSuperresObus, sizeof(kSuperresObus)}, true},
};

// A copy of exactly `bytes`, so that a read past them is a read past the allocation.
Array<uint8_t> copyOf(PrByteView bytes) {
    Array<uint8_t> out;
    out.append(bytes.data, uint32_t(bytes.size));
    return out;
}

// Decodes `obus`, and reads every sample of its picture. A changed byte can claim a far larger frame than the
// bitstream's own: past a million pixels, the frame is refused.
PrStatus av1Read(PrByteView obus) {
    PrAv1Limits limits = prAv1LimitsDefault();
    limits.pixels = 1u << 20;
    PrAv1Decoder* decoder = prAv1DecoderCreate(&limits);
    PrAv1Picture picture = {};
    const PrStatus status = prAv1DecoderDecode(decoder, {}, obus, 0, &picture);
    if (status == PrStatus_Ok) {
        uint32_t sum = 0;
        for (const PrAv1Plane& plane : picture.planes) {
            for (uint32_t y = 0; y < plane.extent.y; ++y) {
                for (size_t x = 0; x < plane.extent.x * size_t(picture.sampleBytes); ++x)
                    sum += plane.bytes[y * plane.stride + x];
            }
        }
        (void)sum;
    }
    prAv1DecoderDestroy(decoder);
    return status;
}

String av1Flips(PrByteView obus) {
    if (av1Read(obus) != PrStatus_Ok)
        return "the bitstream does not decode";
    for (uint32_t at = 0; at < obus.size; ++at) {
        for (uint8_t flip : kFlips) {
            Array<uint8_t> bytes = copyOf(obus);
            bytes[at] ^= flip;
            av1Read(PrByteView{bytes.data(), bytes.count()});
        }
    }
    return {};
}

String av1Cut(PrByteView obus, bool whole) {
    for (size_t size = 0; size < obus.size; ++size) {
        Array<uint8_t> bytes = copyOf(PrByteView{obus.data, size});
        if (av1Read(PrByteView{bytes.data(), bytes.count()}) == PrStatus_Ok && whole)
            return format("the prefix of {} bytes decodes", size);
    }
    return {};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("av1: a bitstream with any byte flipped decodes or fails, and never past what it was given") {
    for (const Vector& vector : kVectors) {
        CAPTURE(vector.name);
        CHECK(av1Flips(vector.obus) == "");
    }
}

TEST_CASE("av1: no proper prefix of a picture's bitstream decodes, and none is read past its end") {
    for (const Vector& vector : kVectors) {
        CAPTURE(vector.name);
        CHECK(av1Cut(vector.obus, vector.whole) == "");
    }
}

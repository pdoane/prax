// AV1's filters after reconstruction: the loop filter's levels, limits and masks, and its filter across an edge between
// two flat blocks; CDEF's direction of synthetic blocks, and its filter of a frame with its skip rules and the edges of
// the frame; superres upscaling of flat and ramped rows; loop restoration's samples at the boundaries of its stripes;
// and film grain's clipping to the restricted range.

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/min_max.h"

#include "av1/src/av1_cdef.h"
#include "av1/src/av1_film_grain.h"
#include "av1/src/av1_frame.h"
#include "av1/src/av1_frame_state.h"
#include "av1/src/av1_loop_filter.h"
#include "av1/src/av1_restoration.h"
#include "av1/src/av1_superres.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The format of an 8-bit monochrome frame, whose samples are a byte each.
constexpr Av1FrameFormat kMono8 = {.planeCount = 1, .sampleBytes = 1};

// A frame of one 8-bit plane of 16x16 samples, all `value`, with its frame state: 8x8 intra blocks, each with an 8x8
// transform, none skipped.
struct TestFrame {
    Av1Budget budget = {.limit = 1u << 20};
    Av1FrameBuffer frame = {};
    Av1FrameState state = {};
    PrAv1FrameHeader header = {};
    PrAv1ColorConfig color = {};

    explicit TestFrame(uint8_t value) {
        color.bitDepth = 8;
        color.planeCount = 1;
        color.monochrome = true;
        header.frameWidth = 16;
        header.frameHeight = 16;
        header.upscaledWidth = 16;
        header.miCols = 4;
        header.miRows = 4;
        REQUIRE(av1FrameAllocate(frame, 16, 16, kMono8, budget) == PrStatus_Ok);
        REQUIRE(av1FrameStateAllocate(state, header, color, budget) == PrStatus_Ok);
        // Each 4x4 block's mode info, as decoding writes it whole: of an intra 8x8 block with an 8x8 transform.
        for (uint32_t i = 0; i < 16; ++i) {
            state.modeInfo[i] = Av1ModeInfo{
                .blockSize = Av1BlockSize_8x8,
                .txSize = Av1TxSize_8x8,
                .interTxSize = Av1TxSize_8x8,
            };
            state.loopFilterTxExtents[0][i] = av1LoopFilterTxExtents(Av1TxSize_8x8);
        }
        for (uint32_t y = 0; y < 16; ++y) {
            for (uint32_t x = 0; x < 16; ++x)
                sample(x, y) = value;
        }
    }

    ~TestFrame() {
        av1FrameStateFree(state, budget);
        av1FrameFree(frame, budget);
    }

    uint8_t& sample(uint32_t x, uint32_t y) {
        return frame.planes[0].bytes[size_t(y) * frame.planes[0].stride + x];
    }
};

// An 8x8 block of luma samples whose value at row i and column j is `value(i, j)`, in rows of 8.
template <typename Fn>
void fillBlock(uint16_t (&block)[64], Fn value) {
    for (uint32_t i = 0; i < 8; ++i) {
        for (uint32_t j = 0; j < 8; ++j)
            block[i * 8 + j] = uint16_t(value(int32_t(i), int32_t(j)));
    }
}

// The samples across an edge, from p6 to q6, with p0 and q0 on either side of it.
struct EdgeSamples {
    uint16_t samples[14];

    const uint16_t* q0() const {
        return samples + 7;
    }
};

EdgeSamples edgeOf(uint16_t p, uint16_t q) {
    EdgeSamples edge = {};
    for (uint32_t i = 0; i < 7; ++i) {
        edge.samples[i] = p;
        edge.samples[7 + i] = q;
    }
    return edge;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a loop filter level adds the block's delta, its segment's feature and the intra reference's delta") {
    PrAv1FrameHeader header = {};
    header.loopFilter.levels[0] = 10;
    header.loopFilter.levels[1] = 20;
    header.loopFilter.levels[2] = 30;
    header.loopFilter.levels[3] = 40;
    int8_t deltaLf[kAv1FrameLfCount] = {};
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 0, 0) == 10);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 0, 1) == 20);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 1, 0) == 30);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 2, 1) == 40);

    // The intra reference's delta is scaled by 2 from level 32.
    header.loopFilter.deltaEnabled = true;
    header.loopFilter.refDeltas[PrAv1RefFrame_Intra] = 1;
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 0, 0) == 11);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 2, 0) == 42);
    header.loopFilter.deltaEnabled = false;

    // Without delta_lf_multi, the first delta applies to every level.
    deltaLf[0] = 5;
    deltaLf[3] = -50;
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 0, 1) == 25);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 2, 0) == 45);
    header.delta.lfMulti = true;
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 0, 0) == 15);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 0, 1) == 20);
    CHECK(av1LoopFilterLevel(header, 0, deltaLf, 2, 0) == 0);

    // A segment's feature adds to the level after the delta, and the sum is clipped.
    header.delta.lfMulti = false;
    deltaLf[0] = 0;
    header.segmentation.enabled = true;
    header.segmentation.featureMasks[3] = uint8_t(1u << (kAv1SegLvlAltLfYV + 1));
    header.segmentation.featureData[3][kAv1SegLvlAltLfYV + 1] = 60;
    CHECK(av1LoopFilterLevel(header, 3, deltaLf, 0, 0) == 10);
    CHECK(av1LoopFilterLevel(header, 3, deltaLf, 0, 1) == 63);
}

TEST_CASE("a loop filter's limits follow its level and sharpness, scaled to the bit depth") {
    const Av1EdgeLimits soft = av1EdgeLimits(32, 0, 8);
    CHECK(soft.limit == 32);
    CHECK(soft.blimit == 2 * 34 + 32);
    CHECK(soft.thresh == 2);
    const Av1EdgeLimits sharp = av1EdgeLimits(32, 5, 8);
    CHECK(sharp.limit == 4);
    CHECK(sharp.blimit == 2 * 34 + 4);
    const Av1EdgeLimits deep = av1EdgeLimits(32, 0, 10);
    CHECK(deep.limit == 32 * 4);
    CHECK(deep.blimit == (2 * 34 + 32) * 4);
    CHECK(deep.thresh == 2 * 4);
    CHECK(av1EdgeLimits(0, 0, 8).limit == 1);
}

TEST_CASE("the filter masks tell a small step between flat sides from a large one") {
    const Av1EdgeLimits limits = av1EdgeLimits(32, 0, 8);
    const EdgeSamples small = edgeOf(100, 104);
    const Av1EdgeMasks masks = av1EdgeMasks(small.q0(), 1, 16, false, limits, 8);
    CHECK(masks.filter);
    CHECK(masks.flat);
    CHECK(masks.flat2);
    CHECK(!masks.hev);

    // A step of 80 exceeds blimit.
    const EdgeSamples large = edgeOf(100, 180);
    CHECK(!av1EdgeMasks(large.q0(), 1, 16, false, limits, 8).filter);

    // A side that varies by more than 1 is not flat, though it is within the limits.
    EdgeSamples ramp = edgeOf(100, 100);
    ramp.samples[7 + 2] = 103;
    const Av1EdgeMasks rampMasks = av1EdgeMasks(ramp.q0(), 1, 8, false, limits, 8);
    CHECK(rampMasks.filter);
    CHECK(!rampMasks.flat);

    // Only luma's filter of 8 or more reads p3 and q3, and only a filter of 16 reads past them.
    EdgeSamples far = edgeOf(100, 100);
    far.samples[7 + 3] = 140;
    far.samples[7 + 5] = 140;
    CHECK(!av1EdgeMasks(far.q0(), 1, 8, false, limits, 8).filter);
    const Av1EdgeMasks chroma = av1EdgeMasks(far.q0(), 1, 8, true, limits, 8);
    CHECK(chroma.filter);
    CHECK(chroma.flat);
    EdgeSamples farther = edgeOf(100, 100);
    farther.samples[7 + 5] = 140;
    const Av1EdgeMasks wide = av1EdgeMasks(farther.q0(), 1, 16, false, limits, 8);
    CHECK(wide.flat);
    CHECK(!wide.flat2);

    // High edge variance compares with thresh.
    EdgeSamples varied = edgeOf(100, 100);
    varied.samples[7 - 2] = 103;
    CHECK(av1EdgeMasks(varied.q0(), 1, 4, false, limits, 8).hev);
}

TEST_CASE("the loop filter smooths a step between flat blocks across their transform edge") {
    TestFrame test(100);
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 8; x < 16; ++x)
            test.sample(x, y) = 104;
    }
    test.header.loopFilter.levels[0] = 32;
    test.header.loopFilter.levels[1] = 32;
    REQUIRE(av1LoopFilterIsOn(test.header));
    av1LoopFilter(test.frame, test.state, test.header, test.color);
    // The 8-tap filter of luma (AV1 7.14.6.4) changes three samples on each side.
    const uint16_t expected[16] = {100, 100, 100, 100, 100, 101, 101, 102, 103, 103, 104, 104, 104, 104, 104, 104};
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            CAPTURE(x);
            CAPTURE(y);
            CHECK(test.sample(x, y) == expected[x]);
        }
    }
}

TEST_CASE("CDEF finds the direction of lines in a block") {
    uint16_t block[64];
    fillBlock(block, [](int32_t, int32_t) { return 90; });
    Av1CdefDirection direction = av1CdefDirection(block, 8, 8);
    CHECK(direction.direction == 0);
    CHECK(direction.variance == 0);

    // Lines of constant i + j, i, i - j and j.
    fillBlock(block, [](int32_t i, int32_t j) { return ((i + j) * 29) % 200; });
    CHECK(av1CdefDirection(block, 8, 8).direction == 0);
    fillBlock(block, [](int32_t i, int32_t) { return (i * 29) % 200; });
    direction = av1CdefDirection(block, 8, 8);
    CHECK(direction.direction == 2);
    CHECK(direction.variance > 0);
    fillBlock(block, [](int32_t i, int32_t j) { return ((i - j + 7) * 29) % 200; });
    CHECK(av1CdefDirection(block, 8, 8).direction == 4);
    fillBlock(block, [](int32_t, int32_t j) { return (j * 29) % 200; });
    CHECK(av1CdefDirection(block, 8, 8).direction == 6);

    // Samples of a greater bit depth are measured at 8 bits.
    uint16_t deep[64];
    for (uint32_t i = 0; i < 64; ++i)
        deep[i] = uint16_t(block[i] << 2);
    const Av1CdefDirection deepDirection = av1CdefDirection(deep, 8, 10);
    CHECK(deepDirection.direction == 6);
    CHECK(deepDirection.variance == av1CdefDirection(block, 8, 8).variance);
}

TEST_CASE("CDEF filters a block's samples toward their neighbors, except at the frame's edge and in skipped blocks") {
    TestFrame test(100);
    test.header.cdef.damping = 6;
    test.header.cdef.ySecondaryStrengths[0] = 2;
    REQUIRE(av1CdefIsOn(test.header, 1));
    test.sample(0, 0) = 140;
    test.sample(4, 4) = 140;
    test.sample(12, 4) = 140;
    test.sample(4, 12) = 140;
    test.state.cdefIndices[0] = 0;
    // The 8x8 block at the top right is skipped.
    for (uint32_t row = 0; row < 2; ++row) {
        for (uint32_t col = 2; col < 4; ++col)
            test.state.modeInfo[row * 4 + col].skip = true;
    }

    SUBCASE("in a 64x64 block with a preset") {
        av1Cdef(test.frame, test.state, test.header, test.color);
        // Each of the secondary filter's 12 taps constrains a difference of 40 to 1, which moves the sample by 1. At
        // the frame's corner, only 6 taps are available, which round to no change.
        CHECK(test.sample(4, 4) == 139);
        CHECK(test.sample(4, 12) == 139);
        CHECK(test.sample(0, 0) == 140);
        CHECK(test.sample(12, 4) == 140);
        CHECK(test.sample(8, 8) == 100);
    }

    SUBCASE("in a 64x64 block without one") {
        test.state.cdefIndices[0] = -1;
        av1Cdef(test.frame, test.state, test.header, test.color);
        CHECK(test.sample(4, 4) == 140);
        CHECK(test.sample(4, 12) == 140);
    }
}

TEST_CASE("superres keeps a flat row flat, and upscales a ramp to a ramp of twice its length") {
    PrAv1FrameHeader header = {};
    header.useSuperres = true;
    header.upscaledWidth = 96;
    header.frameWidth = 48;
    header.miCols = 12;
    const Av1SuperresPlane plane = av1SuperresPlane(header, 0);
    CHECK(plane.width == 96);
    CHECK(plane.stepX == 1 << (kAv1SuperresScaleBits - 1));
    CHECK(plane.maxX == 47);

    // Each filter's taps sum to 128, and the columns past the mode info clamp to its last.
    uint16_t row[48];
    uint16_t out[96];
    for (uint32_t x = 0; x < 48; ++x)
        row[x] = 517;
    av1SuperresUpscaleRow(out, row, plane, 10);
    for (uint32_t x = 0; x < 96; ++x) {
        CAPTURE(x);
        CHECK(out[x] == 517);
    }

    // Away from the edges, each output sample of a ramp of 4 per sample lies on a ramp of 2 per sample.
    for (uint32_t x = 0; x < 48; ++x)
        row[x] = uint16_t(40 + 4 * x);
    av1SuperresUpscaleRow(out, row, plane, 8);
    for (uint32_t x = 8; x < 88; ++x) {
        CAPTURE(x);
        CHECK(out[x + 1] - out[x] == 2);
    }
}

TEST_CASE("loop restoration reads the frame before CDEF above and below each stripe") {
    // A frame of one 8-bit plane, 16 by 128 samples: 100 after CDEF, and 200 before it. The stripes are its rows 0 to
    // 55, 56 to 119, and 120 to 127.
    Av1Budget budget = {.limit = 1u << 20};
    PrAv1ColorConfig color = {.bitDepth = 8, .monochrome = true, .planeCount = 1};
    PrAv1FrameHeader header = {};
    header.frameWidth = 16;
    header.upscaledWidth = 16;
    header.frameHeight = 128;
    header.miCols = 4;
    header.miRows = 32;
    header.restoration.types[0] = PrAv1RestorationType_Wiener;
    header.restoration.unitSizes[0] = 64;
    header.restoration.usesLr = true;
    Av1FrameBuffer deblocked = {};
    Av1FrameBuffer cdef = {};
    Av1FrameBuffer boundaries = {};
    Av1FrameState state = {};
    REQUIRE(av1FrameAllocate(deblocked, 16, 128, kMono8, budget) == PrStatus_Ok);
    REQUIRE(av1FrameAllocate(cdef, 16, 128, kMono8, budget) == PrStatus_Ok);
    REQUIRE(av1RestorationBoundaryRows(header) == 8);
    REQUIRE(av1FrameAllocate(boundaries, 16, 8, kMono8, budget) == PrStatus_Ok);
    REQUIRE(av1FrameStateAllocate(state, header, color, budget) == PrStatus_Ok);
    REQUIRE(state.restorationRows[0] == 2);
    REQUIRE(state.restorationCols[0] == 1);
    for (uint32_t y = 0; y < 128; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            deblocked.planes[0].bytes[y * deblocked.planes[0].stride + x] = 200;
            cdef.planes[0].bytes[y * cdef.planes[0].stride + x] = 100;
        }
    }
    // A vertical filter of taps 16, 96 and 16, and no horizontal filter.
    for (uint32_t i = 0; i < 2; ++i) {
        Av1RestorationUnit& unit = state.restorationUnits[0][i];
        unit.type = PrAv1RestorationType_Wiener;
        unit.wiener[0][2] = 16;
    }
    Av1RestorationScratch* scratch = alloc<Av1RestorationScratch>();
    av1RestorationSaveBoundaries(boundaries, deblocked, header, color);
    av1Restoration(cdef, boundaries, state, header, color, *scratch);
    prMemoryFree(scratch);

    // A row next to a stripe's boundary weighs the row across it from the frame before CDEF: (16 * 200 + 112 * 100) /
    // 128, rounded. The frame's top and bottom rows clamp to rows of their own stripe.
    for (uint32_t y = 0; y < 128; ++y) {
        const bool atBoundary = y == 55 || y == 56 || y == 119 || y == 120;
        for (uint32_t x = 0; x < 16; ++x) {
            CAPTURE(x);
            CAPTURE(y);
            CHECK(cdef.planes[0].bytes[y * cdef.planes[0].stride + x] == (atBoundary ? 113 : 100));
        }
    }
    av1FrameStateFree(state, budget);
    av1FrameFree(boundaries, budget);
    av1FrameFree(cdef, budget);
    av1FrameFree(deblocked, budget);
}

TEST_CASE("film grain clips luma to the restricted range, though its noise is scaled to nothing") {
    Av1Budget budget = {.limit = 1u << 20};
    PrAv1ColorConfig color = {.bitDepth = 8, .monochrome = true, .planeCount = 1};
    PrAv1FrameHeader header = {};
    header.upscaledWidth = 64;
    header.frameHeight = 4;
    PrAv1FilmGrain& grain = header.filmGrain;
    grain.applyGrain = true;
    grain.grainSeed = 1234;
    grain.yPointCount = 1;
    grain.clipToRestrictedRange = true;
    REQUIRE(av1FilmGrainIsOn(header, color));
    Av1FrameBuffer frame = {};
    REQUIRE(av1FrameAllocate(frame, 64, 4, kMono8, budget) == PrStatus_Ok);
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 64; ++x)
            frame.planes[0].bytes[y * frame.planes[0].stride + x] = uint8_t(x * 4);
    }
    Av1FilmGrainScratch* scratch = alloc<Av1FilmGrainScratch>();
    av1FilmGrain(frame, header, color, *scratch);
    prMemoryFree(scratch);
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            CAPTURE(x);
            CHECK(frame.planes[0].bytes[y * frame.planes[0].stride + x] == clamp(uint16_t(x * 4), uint16_t(16),
                uint16_t(235)));
        }
    }
    av1FrameFree(frame, budget);

    // A frame that applies grain to no plane is not changed.
    grain.yPointCount = 0;
    CHECK_FALSE(av1FilmGrainIsOn(header, color));
}

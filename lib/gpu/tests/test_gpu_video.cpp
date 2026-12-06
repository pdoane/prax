// The tests of video decoding's entry points and of the codecs' rules that every backend applies alike. The decoding of
// pictures is tested where a bitstream's syntax is parsed, in lib/media (test_media_gpu_video.cpp).

#include "pr/gpu.h"
#include "pr/gpu_video.h"

#include "gpu/tests/gpu_fixture.h"

#include "tools/harness/test.h"

using namespace pr_impl;

TEST_CASE("a device without a video API decodes no video, and one with it refuses what it does not decode") {
    onEachBackend([](Fixture& f) {
        // No device decodes 4:4:4 of 14 bits, nor H.264 past its macroblocks' limits.
        PrGpuVideoDecoderDesc desc{
            .profile = PrGpuVideoProfile{
                .codec = PrGpuVideoCodec_H264,
                .profileIdc = 244,
                .levelIdc = 62,
                .chromaFormatIdc = 3,
                .bitDepth = 14,
            },
            .extent = PrUVec2{65536, 65536},
            .slots = 17,
            .references = 16,
        };
        PrGpuVideoDecoder* decoder = nullptr;
        CHECK(prGpuVideoDecoderCreate(f.device, &desc, &decoder) == PrStatus_NotSupported);
        CHECK(decoder == nullptr);
    });
}

TEST_CASE("scaling lists fall back to the defaults, to the list before them, and to the sequence's") {
    PrGpuH264Sps sps{};
    PrGpuH264Pps pps{};
    PrGpuH264ScalingLists lists{};
    // Without matrices, every list is flat.
    prGpuH264ScalingListsResolve(&sps, &pps, &lists);
    CHECK(lists.list4x4[5][15] == 16);
    CHECK(lists.list8x8[1][63] == 16);
    // A sequence that codes its first 4x4 list: the next two copy it, the inter lists take their default, and the first
    // two 8x8 lists theirs.
    sps.scalingMatrixPresent = true;
    sps.scalingListPresent = 1;
    for (uint32_t j = 0; j < 16; ++j)
        sps.scalingLists.list4x4[0][j] = uint8_t(j + 1);
    prGpuH264ScalingListsResolve(&sps, &pps, &lists);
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
    prGpuH264ScalingListsResolve(&sps, &pps, &lists);
    CHECK(lists.list4x4[1][15] == 16);
    CHECK(lists.list4x4[3][15] == 34);
}

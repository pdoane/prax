// The built-in codec's JBIG2 files: what lib/jbig2's adapter reports of them, and how they read through a decoder.

#include "tools/harness/image_test.h"

#include "tools/harness/test.h"

using namespace harness;

TEST_CASE("a jbig2 file reads as gray of its first page") {
    // A file of one page of 16 × 2, whose generic region codes with MMR a row of 8 black pixels and 8 white, and a
    // white row.
    const uint8_t file[] = {
        0x97, 0x4A, 0x42, 0x32, 0x0D, 0x0A, 0x1A, 0x0A, 0x01, 0, 0, 0, 1,
        // The page information.
        0, 0, 0, 0, 48, 0, 1, 0, 0, 0, 19,
        0, 0, 0, 16, 0, 0, 0, 2, 0, 0, 0x0B, 0x22, 0, 0, 0x0B, 0x22, 0, 0, 0,
        // The region.
        0, 0, 0, 1, 38, 0, 1, 0, 0, 0, 21,
        0, 0, 0, 16, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0x26, 0xA2, 0xC6,
    };
    CHECK(prImageCodecSetSupportsType(testCodec(), "image/x-jbig2"));
    PrImageDecoder* decoder = testImageOpen(file, sizeof(file));
    REQUIRE(decoder != nullptr);
    const PrImageInfo& info = *prImageDecoderInfo(decoder);
    CHECK(info.extent == PrUVec2{16, 2});
    CHECK(info.format.model == PrColorModel_Gray);
    CHECK(info.pixelsPerMeter.x == 2850.0f);
    uint8_t pixels[16 * 2 * 4];
    REQUIRE(testReadRgba8(decoder, 0, false, PrImageAlpha_Straight, pixels, sizeof(pixels)) == PrStatus_Ok);
    for (uint32_t x = 0; x < 16; ++x) {
        CHECK(pixels[x * 4] == (x < 8 ? 0 : 255));
        CHECK(pixels[(16 + x) * 4] == 255);
    }
    prImageDecoderDestroy(decoder);
}

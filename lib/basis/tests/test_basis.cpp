// Tests of the Basis Universal library: ETC1S global data, and UASTC blocks of each mode against what the reference
// transcoder gives. The tests of lib/ktx read both formats through KTX 2.0, against the reference's pixels.

#include "pr/basis_etc1s.h"
#include "pr/basis_uastc.h"
#include "pr/mem.h"
#include "pr/xxh64.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A UASTC block of each of the format's modes, as the reference encoder of Basis Universal 1.50 wrote it, and the
// digest (prXxh64, seed 0) of the 64 bytes of texels that lib/basis decodes it to, followed by the 16 bytes of the BC7
// block and the 16 bytes of the ASTC block that it transcodes it to. Each digest was taken while all three equaled the
// reference transcoder's.
struct Golden {
    const char* what;
    uint64_t digest;
    uint8_t block[16];
};

constexpr Golden kGolden[] = {
    {
        "mode 0", 0x528bff339530d54dull,
        {0x81, 0x52, 0xb3, 0x45, 0x90, 0x05, 0x59, 0x90, 0x31, 0x85, 0x53, 0xa8, 0x85, 0xda, 0xa8, 0xfd},
    },
    {
        "mode 1", 0x60751a3c38228fdfull,
        {0xf5, 0x00, 0x28, 0x21, 0xd8, 0xd7, 0x00, 0x08, 0x1f, 0x0f, 0x0f, 0x0f, 0x0f, 0x00, 0x00, 0x00},
    },
    {
        "mode 2", 0xce572439b7a72d57ull,
        {0x1d, 0x13, 0x39, 0x5c, 0x03, 0xae, 0x38, 0x65, 0x6e, 0x94, 0x49, 0x51, 0x7a, 0x3a, 0x36, 0x00},
    },
    {
        "mode 3", 0x064e3f4af55b5509ull,
        {0x03, 0x36, 0xa3, 0xbc, 0x87, 0xde, 0x59, 0x16, 0xd5, 0xd5, 0x11, 0x7d, 0xe8, 0x4f, 0x01, 0x00},
    },
    {
        "mode 4", 0x81305c9953886a8bull,
        {0x13, 0x13, 0x70, 0x9c, 0x0f, 0x00, 0x20, 0x49, 0x92, 0xae, 0xeb, 0xe4, 0x39, 0xc7, 0x71, 0x00},
    },
    {
        "mode 5", 0x0a9b2d0042a59f72ull,
        {0x4b, 0x81, 0x36, 0xf9, 0x3a, 0xf9, 0x3a, 0xf9, 0x4a, 0xb4, 0x68, 0xd4, 0xd8, 0xb1, 0x06, 0x00},
    },
    {
        "mode 6", 0x0a53dbf15929fda7ull,
        {0x5b, 0x81, 0xce, 0xe4, 0x9b, 0x4a, 0x09, 0xf1, 0x01, 0xec, 0xd0, 0xba, 0x5d, 0x5d, 0x8b, 0xe7},
    },
    {
        "mode 7", 0x5020fb8927c0fad7ull,
        {0xc7, 0x17, 0x22, 0xbb, 0x89, 0xf2, 0x19, 0x20, 0x04, 0x89, 0x00, 0x68, 0x0e, 0x33, 0x71, 0x00},
    },
    {
        "mode 8", 0x4c021aa5d92bccdbull,
        {0x37, 0x2c, 0x2c, 0xec, 0x5f, 0x32, 0xc6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    },
    {
        "mode 9", 0xbf35e83de3839305ull,
        {0xcf, 0xb2, 0xbe, 0x7c, 0xfc, 0xfd, 0xfd, 0x3b, 0xb8, 0xb9, 0xb9, 0xc7, 0xc9, 0x21, 0xe2, 0x62},
    },
    {
        "mode 10", 0xccac118c95bdee01ull,
        {0x22, 0xb0, 0xca, 0x84, 0x89, 0x32, 0xdd, 0x65, 0x16, 0xae, 0xf0, 0x7b, 0x0f, 0x26, 0xb8, 0x35},
    },
    {
        "mode 11", 0x5851daba954693efull,
        {0x00, 0xc0, 0x98, 0x87, 0x46, 0x44, 0x44, 0x00, 0x54, 0xe9, 0x61, 0xfb, 0x61, 0xd9, 0x62, 0xd9},
    },
    {
        "mode 12", 0xe97ef9ef72046bf3ull,
        {0x26, 0xb0, 0x6c, 0xac, 0x59, 0x76, 0x9a, 0x50, 0x74, 0x50, 0xa0, 0x3c, 0x66, 0x3b, 0x0a, 0xf8},
    },
    {
        "mode 13", 0x443a634a86567079ull,
        {0x7f, 0x00, 0xd4, 0x21, 0x00, 0xdc, 0x7f, 0xe4, 0xd1, 0xbf, 0x8c, 0x0c, 0x0f, 0x0f, 0x0f, 0x0f},
    },
    {
        "mode 14", 0x6552608665346731ull,
        {0x0d, 0x81, 0x64, 0x06, 0x00, 0x10, 0x10, 0xa0, 0xa7, 0x07, 0x90, 0x27, 0x27, 0x27, 0x27, 0x07},
    },
    {
        "mode 15", 0x65d0cdc79e1cdf58ull,
        {0x05, 0x0c, 0x5b, 0x47, 0xea, 0x7f, 0x47, 0x07, 0xe0, 0x1f, 0xe0, 0x1f, 0xe0, 0x1f, 0xe0, 0x1f},
    },
    {
        "mode 16", 0x2f0e037d5de6fa2full,
        {0x15, 0x2a, 0xa0, 0x23, 0x85, 0xff, 0xff, 0xff, 0xeb, 0x36, 0xff, 0xff, 0x9b, 0xe3, 0xf8, 0xfe},
    },
    {
        "mode 17", 0x77b5f8f993c05f17ull,
        {0xe5, 0x07, 0xbb, 0x05, 0x77, 0x14, 0x80, 0x04, 0x42, 0x16, 0x5b, 0x97, 0xdb, 0x17, 0xd3, 0x07},
    },
    {
        "mode 18", 0x07dc8fde57036adfull,
        {0xf9, 0x4a, 0x3f, 0xee, 0xb8, 0xe3, 0xe6, 0x67, 0x30, 0xa7, 0x75, 0xa2, 0xb1, 0xbc, 0x90, 0x80},
    },
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

extern "C" int prTestBasisCApi(void);

TEST_CASE("creating an ETC1S decoder from invalid global data fails") {
    PrBasisEtc1s* etc1s = nullptr;
    const uint8_t nothing[4] = {};
    CHECK(prBasisEtc1sCreate(PrByteView{nothing, sizeof(nothing)}, 1, &etc1s) == PrStatus_InvalidData);
    CHECK(etc1s == nullptr);
    prBasisEtc1sDestroy(etc1s);
}

TEST_CASE("basis transcodes a single-color UASTC block to a BC7 block of mode 5 or 6, and refuses the reserved mode") {
    // A mode 8 block of red 10, green 20, blue 30 and alpha 40. BC7 mode 5 makes that color with every color index 1.
    uint8_t block[16] = {};
    uint64_t bits = 0x17 | uint64_t(10) << 5 | uint64_t(20) << 13 | uint64_t(30) << 21 | uint64_t(40) << 29;
    for (int k = 0; k < 8; ++k)
        block[k] = uint8_t(bits >> (8 * k));
    uint8_t bc7[16] = {};
    REQUIRE(prBasisUastcTranscodeBc7(block, bc7));
    // The block is mode 5 or mode 6, so the mode bit is the sixth or the seventh bit.
    CHECK((bc7[0] == 0x20 || (bc7[0] & 0x7F) == 0x40));
    block[0] = 0x45;
    CHECK(!prBasisUastcTranscodeBc7(block, bc7));
}

TEST_CASE("basis transcodes a single-color UASTC block to a constant-color ASTC block with 16 bits per channel") {
    uint8_t block[16] = {};
    uint64_t bits = 0x17 | uint64_t(10) << 5 | uint64_t(20) << 13 | uint64_t(30) << 21 | uint64_t(40) << 29;
    for (int k = 0; k < 8; ++k)
        block[k] = uint8_t(bits >> (8 * k));
    uint8_t astc[16] = {};
    REQUIRE(prBasisUastcTranscodeAstc(block, astc));
    // The block mode of a constant color with 16-bit values. The block has no extent, so those bits are all ones.
    CHECK(prMemReadLeU64(astc) == 0xFFFFFFFFFFFFFDFCull);
    CHECK(prMemReadLeU16(astc + 8) == 10 * 0x101);
    CHECK(prMemReadLeU16(astc + 10) == 20 * 0x101);
    CHECK(prMemReadLeU16(astc + 12) == 30 * 0x101);
    CHECK(prMemReadLeU16(astc + 14) == 40 * 0x101);
    block[0] = 0x45;
    CHECK(!prBasisUastcTranscodeAstc(block, astc));
}

TEST_CASE("basis decodes a single-color UASTC block, and refuses the mode that UASTC reserves") {
    // Mode 8 has the code 0x17 in five bits. Red, green, blue and alpha follow.
    uint8_t block[16] = {};
    uint64_t bits = 0x17 | uint64_t(10) << 5 | uint64_t(20) << 13 | uint64_t(30) << 21 | uint64_t(40) << 29;
    for (int k = 0; k < 8; ++k)
        block[k] = uint8_t(bits >> (8 * k));
    uint8_t texels[64] = {};
    REQUIRE(prBasisUastcDecodeBlock(block, texels));
    for (int i = 0; i < 16; ++i) {
        CHECK(texels[i * 4] == 10);
        CHECK(texels[i * 4 + 1] == 20);
        CHECK(texels[i * 4 + 2] == 30);
        CHECK(texels[i * 4 + 3] == 40);
    }
    // Mode 19 has the code 0x45 in seven bits.
    block[0] = 0x45;
    CHECK(!prBasisUastcDecodeBlock(block, texels));
}

TEST_CASE("a UASTC block of each mode decodes and transcodes to BC7 and ASTC as the reference transcoder does") {
    for (const Golden& golden : kGolden) {
        CAPTURE(golden.what);
        uint8_t out[96];
        REQUIRE(prBasisUastcDecodeBlock(golden.block, out));
        REQUIRE(prBasisUastcTranscodeBc7(golden.block, out + 64));
        REQUIRE(prBasisUastcTranscodeAstc(golden.block, out + 80));
        CHECK(prXxh64(PrByteView{out, sizeof(out)}, 0) == golden.digest);
    }
}

TEST_CASE("Basis Universal's public headers compile as C") {
    CHECK(prTestBasisCApi() == 0);
}

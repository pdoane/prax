// Tests of lib/etc2: the formats that decode, the modes that ETC2 adds to ETC1, and blocks of ETC1's modes and EAC's
// multipliers and tables, against what the reference unpackers give.

#include "pr/etc2.h"
#include "pr/xxh64.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A block that reaches a mode of ETC1, as ETC2's color holds it, or a multiplier and a table of EAC, and the digest
// (prXxh64, seed 0) of the 64 bytes of 8-bit texels that lib/etc2 decodes it to. Each digest was taken while the decode
// equaled, in the channels of the format, what the reference unpackers of Basis Universal 1.50 decode the block to. The
// modes that ETC2 adds to ETC1 are checked against the specification's examples instead.
struct Golden {
    PrEtc2Format format;
    const char* what;
    uint64_t digest;
    uint8_t block[16];
};

constexpr Golden kGolden[] = {
    {PrEtc2Format_Rgb8, "individual, flip 0", 0x4bbcb3e76c2b067bull, {0x11, 0x11, 0x66, 0x10, 0x2d, 0x33, 0x8a, 0x84}},
    {PrEtc2Format_Rgb8, "individual, flip 1", 0x0e5068ac6d2aa89bull, {0x6f, 0xcd, 0xac, 0x65, 0xbb, 0x83, 0xda, 0x08}},
    {
        PrEtc2Format_Rgb8, "differential, flip 0", 0xb9feac719de7115eull,
        {0x8e, 0x81, 0x39, 0x2e, 0xa5, 0xbe, 0xd3, 0x60},
    },
    {
        PrEtc2Format_Rgb8, "differential, flip 1", 0xe5575e1b92a7cfa5ull,
        {0xec, 0x97, 0xf4, 0x8b, 0x8a, 0xbf, 0xba, 0x91},
    },
    {
        PrEtc2Format_R11, "multiplier 0, table 0", 0x73e8fb85ff823f3aull,
        {0xb0, 0x00, 0xb2, 0xe3, 0xa9, 0x70, 0x11, 0xfd},
    },
    {PrEtc2Format_R11, "table 1", 0x8e293b6fe14dadecull, {0xc4, 0x81, 0x8c, 0x18, 0xc1, 0xec, 0x10, 0x2c}},
    {PrEtc2Format_R11, "table 2", 0x76f8dc797f3b5bafull, {0x27, 0x02, 0x9f, 0xcc, 0x47, 0x65, 0x32, 0xb7}},
    {PrEtc2Format_R11, "table 3", 0xb45a58a8d00c77cdull, {0x8c, 0xd3, 0xd2, 0xa0, 0xd0, 0x0d, 0x7b, 0x1c}},
    {PrEtc2Format_R11, "table 4", 0xb6728054da0b7a2dull, {0xde, 0x84, 0x9b, 0x07, 0xe8, 0x03, 0xce, 0xe9}},
    {PrEtc2Format_R11, "table 5", 0x1fa563890cff39daull, {0xdf, 0xe5, 0xd3, 0xe0, 0x75, 0x6b, 0xb2, 0x64}},
    {PrEtc2Format_R11, "table 6", 0x3fe4b820f6772277ull, {0xc5, 0x46, 0x33, 0x94, 0x52, 0xcb, 0xb1, 0x84}},
    {PrEtc2Format_R11, "table 7", 0xa04e10e62b57af43ull, {0x9c, 0x17, 0x21, 0x92, 0xd8, 0xd4, 0x8c, 0xed}},
    {PrEtc2Format_R11, "table 8", 0xe7498e54a2cdafedull, {0x85, 0xa8, 0x65, 0xc9, 0xe9, 0xdb, 0x66, 0xa0}},
    {PrEtc2Format_R11, "table 9", 0x71aa11a11b31c1daull, {0x81, 0xa9, 0x14, 0xb3, 0x7b, 0x3f, 0x25, 0x3c}},
    {PrEtc2Format_R11, "table 10", 0x8557c2fa5e1ef088ull, {0x61, 0xca, 0x72, 0x26, 0xb2, 0x2f, 0xaa, 0xfa}},
    {PrEtc2Format_R11, "table 11", 0x053a238b19de5922ull, {0x38, 0xdb, 0x50, 0x1b, 0x14, 0x6a, 0x4d, 0xc2}},
    {PrEtc2Format_R11, "table 12", 0xf44976e365e8e6f5ull, {0xdb, 0xdc, 0x58, 0xf9, 0xc6, 0xf2, 0x37, 0x12}},
    {PrEtc2Format_R11, "table 13", 0x51d8233e247009e3ull, {0x9e, 0xbd, 0x8f, 0x71, 0x40, 0x81, 0x57, 0x4f}},
    {PrEtc2Format_R11, "table 14", 0xd58761577741b40full, {0xda, 0x5e, 0x5c, 0xa8, 0x16, 0xda, 0x98, 0x4e}},
    {PrEtc2Format_R11, "table 15", 0xf8485a202e90cd0dull, {0x53, 0x3f, 0x15, 0x51, 0x26, 0x7a, 0xc1, 0x57}},
    {
        PrEtc2Format_Rgba8, "alpha and color", 0xafbc8b69b9b48094ull,
        {0x2c, 0x25, 0xf7, 0x90, 0x22, 0xc2, 0x0a, 0xcf, 0xc8, 0x2d, 0xbe, 0xd5, 0xa9, 0xe4, 0xbf, 0x31},
    },
    {
        PrEtc2Format_Rgba8, "more alpha and color", 0xcbd5aaf93023a65dull,
        {0xe4, 0x72, 0x35, 0x8e, 0xbe, 0x92, 0xde, 0x2a, 0x91, 0x89, 0x77, 0x90, 0x06, 0xbd, 0x57, 0xfa},
    },
    {
        PrEtc2Format_Rg11, "red and green", 0x2f0905945c78bb95ull,
        {0xc9, 0x96, 0x61, 0x64, 0x4a, 0x0f, 0x04, 0x24, 0x17, 0x0e, 0x28, 0xbc, 0xdc, 0x4e, 0x74, 0x65},
    },
    {
        PrEtc2Format_Rg11, "more red and green", 0x8099376ee28c4f2cull,
        {0x12, 0x0b, 0x7e, 0x4a, 0x2c, 0xf7, 0xa4, 0xfc, 0x81, 0x76, 0xda, 0x31, 0x93, 0x4a, 0x98, 0xbd},
    },
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

extern "C" int prTestEtc2CApi(void);

TEST_CASE("ETC2 and EAC decode to 8-bit texels, and the signed formats of EAC to floats") {
    CHECK(prEtc2FormatTexels(PrEtc2Format_Rgb8) == PrEtc2Texels_U8);
    CHECK(prEtc2FormatTexels(PrEtc2Format_Rgba8) == PrEtc2Texels_U8);
    CHECK(prEtc2FormatTexels(PrEtc2Format_Rg11) == PrEtc2Texels_U8);
    CHECK(prEtc2FormatTexels(PrEtc2Format_R11Snorm) == PrEtc2Texels_F32);
    CHECK(prEtc2FormatTexels(PrEtc2Format_Rg11Snorm) == PrEtc2Texels_F32);
    CHECK(prEtc2FormatDecodes(PrEtc2Format_Rg11Snorm));
}

TEST_CASE("signed EAC blocks decode to their 11-bit values over 1023, clamped") {
    // A base of 100 with a multiplier of zero: every texel is 800 plus its modifier, of table 0 and index 0, -3.
    const uint8_t block[8] = {100, 0x00, 0, 0, 0, 0, 0, 0};
    float texels[64];
    prEtc2DecodeF32(PrEtc2Format_R11Snorm, block, texels);
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(texels[i * 4] == float(800 - 3) / 1023.0f);
        CHECK(texels[i * 4 + 1] == 0.0f);
        CHECK(texels[i * 4 + 3] == 1.0f);
    }
    // A base of -128 reads as -127. With a multiplier of 15 and modifier -3, the value clamps to -1023. The second
    // channel's base of 127 and modifier -3 at a multiplier of one is 1016 - 24.
    const uint8_t two[16] = {0x80, 0xf0, 0, 0, 0, 0, 0, 0, 0x7f, 0x10, 0, 0, 0, 0, 0, 0};
    prEtc2DecodeF32(PrEtc2Format_Rg11Snorm, two, texels);
    CHECK(texels[0] == -1.0f);
    CHECK(texels[1] == float(1016 - 24) / 1023.0f);
    CHECK(texels[2] == 0.0f);
}

TEST_CASE("the modes that ETC2 adds to ETC1 decode to the colors that the ETC2 specification gives") {
    uint8_t texels[64];
    // T mode. The first color is (15, 0, 0). The second is (0, 15, 0), with the two colors at a distance of 3 to either
    // side of it. Every texel has the second of the four colors.
    const uint8_t kT[8] = {0xFB, 0x00, 0x0F, 0x02, 0x00, 0x00, 0xFF, 0xFF};
    prEtc2Decode(PrEtc2Format_Rgb8, kT, texels);
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(texels[i * 4] == 3);
        CHECK(texels[i * 4 + 1] == 255);
        CHECK(texels[i * 4 + 2] == 3);
        CHECK(texels[i * 4 + 3] == 255);
    }
    // H mode. The colors are those at a distance of 6 to either side of (8, 1, 10) and of (0, 0, 15). Every texel has
    // the last of the four colors.
    const uint8_t kH[8] = {0x40, 0xF9, 0x00, 0x7A, 0xFF, 0xFF, 0xFF, 0xFF};
    prEtc2Decode(PrEtc2Format_Rgb8, kH, texels);
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(texels[i * 4] == 0);
        CHECK(texels[i * 4 + 1] == 0);
        CHECK(texels[i * 4 + 2] == 249);
    }
    const uint8_t kHFirst[8] = {0x40, 0xF9, 0x00, 0x7A, 0x00, 0x00, 0x00, 0x00};
    prEtc2Decode(PrEtc2Format_Rgb8, kHFirst, texels);
    CHECK(texels[0] == 142);
    CHECK(texels[1] == 23);
    CHECK(texels[2] == 176);
    // Planar mode. Blue is 105 at the origin and along the rows, and 255 four texels down.
    const uint8_t kPlanar[8] = {0x00, 0x00, 0xF9, 0x02, 0x00, 0xD0, 0x00, 0x3F};
    prEtc2Decode(PrEtc2Format_Rgb8, kPlanar, texels);
    const uint8_t kBlues[4] = {105, 143, 180, 218};
    for (uint32_t i = 0; i < 16; ++i) {
        CHECK(texels[i * 4] == 0);
        CHECK(texels[i * 4 + 1] == 0);
        CHECK(texels[i * 4 + 2] == kBlues[i / 4]);
    }
    // In the format with one bit of alpha, texels with the third index are transparent, in this mode and in the ETC1
    // modes.
    const uint8_t kTransparent[8] = {0xFB, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0x00, 0x00};
    prEtc2Decode(PrEtc2Format_Rgb8A1, kTransparent, texels);
    for (uint32_t i = 0; i < 64; ++i)
        CHECK(texels[i] == 0);
    const uint8_t kPunched[8] = {0xF8, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00};
    prEtc2Decode(PrEtc2Format_Rgb8A1, kPunched, texels);
    for (uint32_t i = 0; i < 64; ++i)
        CHECK(texels[i] == 0);
    const uint8_t kUnmodified[8] = {0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    prEtc2Decode(PrEtc2Format_Rgb8A1, kUnmodified, texels);
    CHECK(texels[0] == 255);
    CHECK(texels[1] == 0);
    CHECK(texels[3] == 255);
}

TEST_CASE("ETC1's modes and EAC's multipliers and tables decode to what the reference decoders give") {
    for (const Golden& golden : kGolden) {
        CAPTURE(golden.what);
        CAPTURE(int(golden.format));
        uint8_t texels[64];
        prEtc2Decode(golden.format, golden.block, texels);
        CHECK(prXxh64(PrByteView{texels, sizeof(texels)}, 0) == golden.digest);
    }
}

TEST_CASE("the etc2 header compiles as C") {
    CHECK(prTestEtc2CApi() == 0);
}

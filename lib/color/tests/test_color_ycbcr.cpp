#include "pr/color_space.h"
#include "pr/color_ycbcr.h"
#include "pr/float.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns the R'G'B' that `matrix` makes of samples read as luma, Cb and Cr.
PrVec3 apply(const float matrix[12], float luma, float cb, float cr) {
    float out[3];
    for (uint32_t row = 0; row < 3; ++row)
        out[row] = matrix[row * 4] * luma + matrix[row * 4 + 1] * cb + matrix[row * 4 + 2] * cr + matrix[row * 4 + 3];
    return PrVec3{out[0], out[1], out[2]};
}

// Returns a code of `bitDepth` bits as a sampler reads it from `sampleBits` bits that hold it in their high bits.
float read(uint32_t code, uint32_t bitDepth, uint32_t sampleBits) {
    return float(code << (sampleBits - bitDepth)) / float((1u << sampleBits) - 1);
}

bool near(PrVec3 a, PrVec3 b, float tolerance = 1e-4f) {
    return prF32Abs(a.x - b.x) <= tolerance && prF32Abs(a.y - b.y) <= tolerance && prF32Abs(a.z - b.z) <= tolerance;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("BT.709 of studio range maps black and white codes to 0 and 1 at each bit depth and sample size") {
    PrColorYcbcr ycbcr{};
    REQUIRE(prColorYcbcrFromCicp(1, 1, false, &ycbcr));
    CHECK(ycbcr.kind == PrColorYcbcrKind_Ycbcr);
    struct Case {
        uint32_t bitDepth;
        uint32_t sampleBits;
    } cases[] = {{8, 8}, {10, 16}, {12, 16}, {16, 16}};
    for (const Case& c : cases) {
        CAPTURE(c.bitDepth);
        ycbcr.bitDepth = uint8_t(c.bitDepth);
        float matrix[12];
        prColorYcbcrMatrix(&ycbcr, c.sampleBits, matrix);
        const uint32_t shift = c.bitDepth - 8;
        const float neutral = read(128u << shift, c.bitDepth, c.sampleBits);
        CHECK(near(apply(matrix, read(16u << shift, c.bitDepth, c.sampleBits), neutral, neutral), {0, 0, 0}));
        CHECK(near(apply(matrix, read(235u << shift, c.bitDepth, c.sampleBits), neutral, neutral), {1, 1, 1}));
    }
}

TEST_CASE("full range BT.601 turns the primaries' codes back into the primaries") {
    PrColorYcbcr ycbcr{.bitDepth = 8};
    REQUIRE(prColorYcbcrFromCicp(6, 6, true, &ycbcr));
    float matrix[12];
    prColorYcbcrMatrix(&ycbcr, 8, matrix);
    // Red: Y' = KR, Cb = -KR / (2 (1 - KB)), Cr = 1/2, coded at full range about 128 of 255.
    const float kr = 0.299f;
    const float kb = 0.114f;
    const float y = kr;
    const float cb = -kr / (2 * (1 - kb));
    const float cr = 0.5f;
    auto code = [](float value, float bias) { return (value * 255 + bias) / 255; };
    CHECK(near(apply(matrix, code(y, 0), code(cb, 128), code(cr, 128)), {1, 0, 0}, 2e-3f));
}

TEST_CASE("identity holds G', B' and R' in luma, Cb and Cr, and YCgCo inverts its equations") {
    PrColorYcbcr ycbcr{.bitDepth = 8};
    REQUIRE(prColorYcbcrFromCicp(0, 1, true, &ycbcr));
    CHECK(ycbcr.kind == PrColorYcbcrKind_Identity);
    float matrix[12];
    prColorYcbcrMatrix(&ycbcr, 8, matrix);
    CHECK(near(apply(matrix, 0.25f, 0.5f, 0.75f), {0.75f, 0.25f, 0.5f}));
    REQUIRE(prColorYcbcrFromCicp(8, 1, true, &ycbcr));
    CHECK(ycbcr.kind == PrColorYcbcrKind_Ycgco);
    prColorYcbcrMatrix(&ycbcr, 8, matrix);
    // R' = 0.6, G' = 0.4, B' = 0.2: Y = 0.4, Cg = 0, Co = 0.2, chroma coded about 128 of 255.
    const float half = 128.0f / 255;
    CHECK(near(apply(matrix, 0.4f, half, 0.2f + half), {0.6f, 0.4f, 0.2f}, 1e-3f));
}

TEST_CASE("the chromaticity-derived system takes KR and KB from the primaries' luminance") {
    PrColorYcbcr derived{};
    PrColorYcbcr bt2020{};
    REQUIRE(prColorYcbcrFromCicp(12, 9, false, &derived));
    REQUIRE(prColorYcbcrFromCicp(9, 9, false, &bt2020));
    CHECK(prF32Abs(derived.kr - bt2020.kr) < 1e-3f);
    CHECK(prF32Abs(derived.kb - bt2020.kb) < 1e-3f);
    PrColorYcbcr none{};
    CHECK_FALSE(prColorYcbcrFromCicp(12, 2, false, &none));
    CHECK_FALSE(prColorYcbcrFromCicp(10, 1, false, &none));
    CHECK_FALSE(prColorYcbcrFromCicp(14, 1, false, &none));
}

TEST_CASE("chroma shifts a quarter of a chroma texel toward a cosited sample, and not along an axis at full size") {
    PrColorYcbcr ycbcr{.siting = PrColorChromaSiting_Left, .subsamplingX = 1, .subsamplingY = 1};
    PrVec2 shift = prColorYcbcrChromaShift(&ycbcr);
    CHECK(shift.x == 0.25f);
    CHECK(shift.y == 0.0f);
    ycbcr.siting = PrColorChromaSiting_TopLeft;
    shift = prColorYcbcrChromaShift(&ycbcr);
    CHECK(shift.x == 0.25f);
    CHECK(shift.y == 0.25f);
    ycbcr.siting = PrColorChromaSiting_Bottom;
    shift = prColorYcbcrChromaShift(&ycbcr);
    CHECK(shift.x == 0.0f);
    CHECK(shift.y == -0.25f);
    ycbcr.subsamplingY = 0;
    CHECK(prColorYcbcrChromaShift(&ycbcr).y == 0.0f);
    CHECK(prColorChromaSitingFromCicp(2) == PrColorChromaSiting_TopLeft);
    CHECK(prColorChromaSitingFromCicp(6) == PrColorChromaSiting_Count);
}

TEST_CASE("CICP names the spaces that lib/color has") {
    CHECK(prColorSpaceFromCicp(1, 13) == PrColorSpace_Srgb);
    CHECK(prColorSpaceFromCicp(9, 16) == PrColorSpace_Rec2100Pq);
    CHECK(prColorSpaceFromCicp(9, 1) == PrColorSpace_Rec2020);
    CHECK(prColorSpaceFromCicp(1, 1) == PrColorSpace_Count);
    PrColorChromaticities chromaticities{};
    REQUIRE(prColorChromaticitiesFromCicp(12, &chromaticities));
    CHECK(prColorPrimariesFromChromaticities(&chromaticities, 1e-3f) == PrColorPrimaries_DisplayP3);
    CHECK_FALSE(prColorChromaticitiesFromCicp(2, &chromaticities));
}

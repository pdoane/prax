#include "pr/color.h"
#include "pr/color_ramp.h"
#include "pr/color_space.h"
#include "pr/float.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns the color's OKLCH channels.
void oklchOf(PrColor color, double out[3]) {
    const double in[3] = {double(color.r), double(color.g), double(color.b)};
    prColorConvert(PrColorSpace_Srgb, PrColorSpace_Oklch, in, out);
}

// Returns the color's OKLCH lightness.
double lightnessOf(PrColor color) {
    double lch[3];
    oklchOf(color, lch);
    return lch[0];
}

// Returns the color's OKLCH chroma.
double chromaOf(PrColor color) {
    double lch[3];
    oklchOf(color, lch);
    return lch[1];
}

// Checks that each channel of the color, as 8 bits, lies within `tolerance` of the hex color's.
void checkNear(PrColor color, uint32_t hex, int tolerance) {
    PrColor expected = prColorFromHex(hex);
    CHECK(prF32Abs(color.r - expected.r) * 255 <= float(tolerance));
    CHECK(prF32Abs(color.g - expected.g) * 255 <= float(tolerance));
    CHECK(prF32Abs(color.b - expected.b) * 255 <= float(tolerance));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a tonal ramp reproduces a ramp made by hand: hue 77 with a peak chroma of 0.13") {
    PrColor ramp[kPrColorTonalDefaultCount];
    prColorTonalRamp(77, 0.13f, prColorTonalLadderDefault(), PrColorSpace_Srgb, ramp);
    checkNear(ramp[0], 0xfaf4ec, 3);
    checkNear(ramp[5], 0xb88011, 3);
    checkNear(ramp[10], 0x332309, 3);
}

TEST_CASE("a tonal ramp's lightness follows its ladder down, which gamut mapping keeps") {
    PrColorTonalLadder ladder = prColorTonalLadderDefault();
    PrColor ramp[kPrColorTonalDefaultCount];
    prColorTonalRamp(145, 0.3f, ladder, PrColorSpace_Srgb, ramp);
    for (uint32_t i = 0; i < ladder.count; ++i) {
        CAPTURE(i);
        CHECK(lightnessOf(ramp[i]) == doctest::Approx(ladder.steps[i].lightness).epsilon(0.02));
        if (i > 0)
            CHECK(lightnessOf(ramp[i]) < lightnessOf(ramp[i - 1]));
    }
}

TEST_CASE("a tonal ramp's chroma peaks in the middle tones") {
    PrColor ramp[kPrColorTonalDefaultCount];
    prColorTonalRamp(28, 0.15f, prColorTonalLadderDefault(), PrColorSpace_Srgb, ramp);
    CHECK(chromaOf(ramp[5]) > chromaOf(ramp[0]));
    CHECK(chromaOf(ramp[5]) > chromaOf(ramp[10]));
}

TEST_CASE("a tonal ramp lies within its gamut, and a wider gamut holds more of a vivid hue's chroma") {
    PrColorTonalLadder ladder = prColorTonalLadderDefault();
    PrColor srgb[kPrColorTonalDefaultCount];
    PrColor p3[kPrColorTonalDefaultCount];
    prColorTonalRamp(145, 0.4f, ladder, PrColorSpace_Srgb, srgb);
    prColorTonalRamp(145, 0.4f, ladder, PrColorSpace_DisplayP3, p3);
    for (uint32_t i = 0; i < ladder.count; ++i) {
        CAPTURE(i);
        CHECK(srgb[i].r >= -1e-4f);
        CHECK(srgb[i].g <= 1 + 1e-4f);
        CHECK(srgb[i].b >= -1e-4f);
        CHECK(srgb[i].a == 1);
    }
    CHECK(chromaOf(p3[5]) > chromaOf(srgb[5]) + 0.01);
}

TEST_CASE("the peak chroma of a hue keeps the ladder's peak step just within the gamut") {
    PrColorTonalLadder ladder = prColorTonalLadderDefault();
    float peak = prColorTonalPeakChroma(ladder, PrColorSpace_Srgb, 264);
    CHECK(peak > 0.1f);
    CHECK(peak < 0.4f);

    // At the peak, the peak step keeps its chroma; past it, gamut mapping trims the step.
    PrColor ramp[kPrColorTonalDefaultCount];
    prColorTonalRamp(264, peak, ladder, PrColorSpace_Srgb, ramp);
    CHECK(chromaOf(ramp[5]) == doctest::Approx(peak).epsilon(0.01));
    prColorTonalRamp(264, peak * 1.5f, ladder, PrColorSpace_Srgb, ramp);
    CHECK(chromaOf(ramp[5]) < peak * 1.2f);

    // A wider gamut holds more, and a ladder without chroma has no peak.
    CHECK(prColorTonalPeakChroma(ladder, PrColorSpace_DisplayP3, 264) > peak);
    const PrColorTonalStep grays[] = {{0.9f, 0}, {0.5f, 0}};
    CHECK(prColorTonalPeakChroma(PrColorTonalLadder{.steps = grays, .count = 2}, PrColorSpace_Srgb, 264) == 0);
}

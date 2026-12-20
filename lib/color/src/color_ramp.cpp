#include "pr/color_ramp.h"

#include "pr/color_space.h"
#include "pr/count_of.h"

namespace pr_impl {

namespace {

// Lightness in nearly even steps from near white to near black. Chroma peaks in the upper middle tones and tapers
// toward both ends, where a gamut holds the least.
constexpr PrColorTonalStep kDefaultSteps[] = {
    {0.97f, 0.10f},
    {0.93f, 0.22f},
    {0.87f, 0.42f},
    {0.80f, 0.65f},
    {0.71f, 0.90f},
    {0.64f, 1.00f},
    {0.58f, 0.97f},
    {0.51f, 0.85f},
    {0.45f, 0.70f},
    {0.39f, 0.55f},
    {0.27f, 0.35f},
};
static_assert(countOf(kDefaultSteps) == kPrColorTonalDefaultCount);

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrColorTonalLadder prColorTonalLadderDefault(void) {
    return PrColorTonalLadder{.steps = kDefaultSteps, .count = countOf(kDefaultSteps)};
}

void prColorTonalRamp(float hue, float peakChroma, PrColorTonalLadder ladder, PrColorSpace gamut, PrColor* out) {
    for (uint32_t i = 0; i < ladder.count; ++i) {
        const PrColorTonalStep& step = ladder.steps[i];
        const double lch[3] = {double(step.lightness), double(peakChroma * step.chroma), double(hue)};
        double srgb[3];
        prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, lch, srgb);
        PrColor color{float(srgb[0]), float(srgb[1]), float(srgb[2]), 1};
        out[i] = prColorGamutMap(color, gamut, 1);
    }
}

float prColorTonalPeakChroma(PrColorTonalLadder ladder, PrColorSpace gamut, float hue) {
    const PrColorTonalStep* peak = nullptr;
    for (uint32_t i = 0; i < ladder.count; ++i) {
        if (ladder.steps[i].chroma > 0 && (!peak || ladder.steps[i].chroma > peak->chroma))
            peak = &ladder.steps[i];
    }
    if (!peak)
        return 0;
    return prColorGamutMaxChroma(gamut, peak->lightness, hue) / peak->chroma;
}

// Tonal ramps: one OKLCH hue spread over a ladder of lightness steps, with chroma that rises through the middle tones
// and tapers toward the light and dark ends, each step mapped into a gamut.

#pragma once

#include "pr/base.h"
#include "pr/color.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A step of a tonal ladder: its OKLCH lightness, in [0, 1], and its chroma as a fraction of the ramp's peak chroma.
typedef struct PrColorTonalStep {
    float lightness;
    float chroma;
} PrColorTonalStep;

// A ladder of tonal steps, lightest first.
typedef struct PrColorTonalLadder {
    const PrColorTonalStep* steps;
    uint32_t count;
} PrColorTonalLadder;

// The number of steps in the default tonal ladder.
enum { kPrColorTonalDefaultCount = 11 };

// Returns the default tonal ladder: kPrColorTonalDefaultCount steps of lightness from near white to near black, with
// chroma at its peak in the upper middle tones.
PrColorTonalLadder prColorTonalLadderDefault(void);

// Writes a ramp of `ladder.count` colors to `out`, one for each step of `ladder`: the OKLCH color of the step's
// lightness, the step's fraction of `peakChroma`, and `hue` in degrees, mapped into the RGB space `gamut` as
// prColorGamutMap does with SDR white as its white. The colors are opaque extended sRGB.
void prColorTonalRamp(float hue, float peakChroma, PrColorTonalLadder ladder, PrColorSpace gamut, PrColor* PR_NONNULL out);

// Returns the most peak chroma at `hue`, in degrees, that keeps the ladder's peak step, the first step with the
// greatest chroma, within the RGB space `gamut`: a starting value for a ramp's peak chroma, which gamut mapping trims
// at the steps that would otherwise fall outside. A ladder whose steps have no chroma returns 0.
float prColorTonalPeakChroma(PrColorTonalLadder ladder, PrColorSpace gamut, float hue);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

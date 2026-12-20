#include "pr/color_profile.h"
#include "pr/color_ramp.h"
#include "pr/color_space.h"
#include "pr/color_ycbcr.h"

int prTestColorCApi(void);

// The public headers compile as C. White converts to itself, sRGB is named, and a tonal ramp fills every step.
int prTestColorCApi(void) {
    double white[3] = {1, 1, 1};
    prColorConvert(PrColorSpace_Srgb, PrColorSpace_SrgbLinear, white, white);
    PrStringView name = prColorSpaceName(PrColorSpace_Srgb);
    PrColor ramp[kPrColorTonalDefaultCount];
    PrColorTonalLadder ladder = prColorTonalLadderDefault();
    prColorTonalRamp(250, prColorTonalPeakChroma(ladder, PrColorSpace_Srgb, 250), ladder, PrColorSpace_Srgb, ramp);
    return white[0] < 0.999 || white[0] > 1.001 || name.size != 4 || ramp[0].r < ramp[10].r;
}

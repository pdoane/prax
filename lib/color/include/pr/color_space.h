// Color spaces: their channels and transfer functions, conversion between them, HDR colors resolved for a display, and
// gamut mapping.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/geom.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns the color model of `space`, or PrColorModel_Count if `space` is not a color space.
PrColorModel prColorSpaceModel(PrColorSpace space);

// Returns the index of the channel that holds the hue in `space`, or 3 if the space has no hue.
uint32_t prColorSpaceHueChannel(PrColorSpace space);

// Returns the transfer function of `space`, which must be a color space.
PrColorTransfer prColorSpaceTransfer(PrColorSpace space);

// Converts a channel encoded by `transfer` to linear light, or linear light to its encoding. The float forms run sRGB's
// in floats, and the double forms run every function in doubles.
float prColorTransferDecode(PrColorTransfer transfer, float encoded);
float prColorTransferEncode(PrColorTransfer transfer, float linear);
double prColorTransferDecodeDouble(PrColorTransfer transfer, double encoded);
double prColorTransferEncodeDouble(PrColorTransfer transfer, double linear);

// Returns the name of `space`, or the null view if `space` is not a color space.
PrStringView prColorSpaceName(PrColorSpace space);

// Returns `degrees` normalized to [0, 360). Returns NaN if `degrees` is infinite.
double prColorHue(double degrees);

// Returns the sRGB color of an HSL color, with `hue` in degrees and `saturation` and `lightness` in [0, 100]. Values
// outside that range give channels outside [0, 1].
PrColor prColorFromHsl(double hue, double saturation, double lightness, double alpha);

// Returns the sRGB color of an HWB color, with `hue` in degrees and `whiteness` and `blackness` in [0, 100]. If
// `whiteness` and `blackness` sum to 100 or more, they are scaled to sum to 100, and the result is a gray.
PrColor prColorFromHwb(double hue, double whiteness, double blackness, double alpha);

// Converts the three channels at `in` from space `from` to space `to`, and writes them to `out`. Channels are in the
// units that PrColorSpace gives. Nothing is clamped, so a color outside the gamut of `to` keeps channels outside its
// range. An RGB transfer function extends to negative values by mirroring. XYZ D50, Lab, LCH and ProPhoto are relative
// to D50, and the other spaces to D65, with Bradford adaptation between the two. A hue is 0 if the chroma leaves it
// undefined. `in` and `out` may be the same.
void prColorConvert(PrColorSpace from, PrColorSpace to, const double in[PR_NONNULL 3], double out[PR_NONNULL 3]);

// Returns the chromaticities of `primaries`.
PrColorChromaticities prColorPrimariesChromaticities(PrColorPrimaries primaries);

// Returns the primaries of the RGB space `space`, or PrColorPrimaries_Count if `space` is not RGB. The Rec2100 spaces
// have Rec2020's.
PrColorPrimaries prColorSpacePrimaries(PrColorSpace space);

// Writes the chromaticities of colour primaries `primaries` (Rec. ITU-T H.273, table 2) to `out` and returns true, or
// returns false, writing nothing, for reserved and unspecified primaries.
bool prColorChromaticitiesFromCicp(uint8_t primaries, PrColorChromaticities* out);

// Returns the RGB space of colour primaries `primaries` and transfer characteristics `transfer` (Rec. ITU-T H.273,
// tables 2 and 3), or PrColorSpace_Count if no space has both. BT.709's and BT.2020's transfer characteristics, which
// are the same function, name Rec2020 with BT.2020's primaries and nothing with any others.
PrColorSpace prColorSpaceFromCicp(uint8_t primaries, uint8_t transfer);

// Returns the primaries whose chromaticities each lie within `tolerance` of those of `chromaticities` in x and in y, or
// PrColorPrimaries_Count if none do.
PrColorPrimaries prColorPrimariesFromChromaticities(const PrColorChromaticities* chromaticities, float tolerance);

// Writes the matrix that converts the linear RGB of `chromaticities` to CIE XYZ relative to their own white, which it
// takes to XYZ with a Y of 1. Its middle row is the luminance of each primary. Returns false, and writes nothing, for
// chromaticities that are not finite, whose white has no luminance, or whose primaries are collinear in xy.
bool prColorChromaticitiesToXyz(const PrColorChromaticities* chromaticities, PrDMatrix3* out);

// Writes the matrix that converts the linear RGB of `from` to the linear RGB of `to`, adapting the white of `from` to
// that of `to` by the Bradford transform. Returns false, and writes nothing, if either is degenerate as
// prColorChromaticitiesToXyz describes.
bool prColorChromaticitiesMatrix(const PrColorChromaticities* from, const PrColorChromaticities* to, PrDMatrix3* out);

// What a display can show of color, which mapping colors to it depends on: its headroom, its gamut, and the luminance
// it shows SDR white at. A platform's display reports one (PrAppDisplay's color), and a renderer maps to it.
PR_NO_PADDING_BEGIN
typedef struct PrColorDisplay {
    // The brightest color that the display can show, as a multiple of SDR white in linear light. `headroom` is the
    // current value, and `potentialHeadroom` is the maximum as the display's brightness changes. An SDR display has a
    // headroom of 1.
    float headroom;
    float potentialHeadroom;

    // The luminance in cd/m² that the display shows SDR white at, where the platform says: on Windows the user's
    // setting for a display in HDR mode ("SDR content brightness"). 0 where it does not, as on Apple's platforms, whose
    // EDR keeps colors relative to SDR white. prGpuSdrWhite converts it to a swap chain's values.
    float sdrWhite;

    PrColorSpace gamut;         // the RGB space closest to the display's primaries: Srgb, DisplayP3 or Rec2020
    uint8_t _pad[3];
    PR_EQUALITY(PrColorDisplay)
} PrColorDisplay;
PR_NO_PADDING_END

// Returns the color for a display of `headroom` stops: the first color at or below the first color's headroom, the
// second at or above the second's, and between them the two colors' weighted geometric mean in absolute XYZ, with SDR
// white at 203 cd/m² (Rec. ITU-R BT.2408). Alpha mixes by the same weights. Equal headrooms give the first color. An
// infinite headroom gives the color of the larger headroom.
PrColor prColorHdrResolve(const PrColorHdr* color, float headroom);

// Returns the extended sRGB color scaled down in linear light so that no channel exceeds `limit` times SDR white, which
// keeps its hue. A color within the limit, and a limit that is not above zero, leave it unchanged. Alpha is unchanged.
PrColor prColorLimit(PrColor color, float limit);

// Returns the extended sRGB color tone mapped for a display of `headroom`. A color whose luminance in linear light
// exceeds the knee, halfway from SDR white to the headroom, is scaled toward the headroom without reaching it, which
// keeps its hue. A color below the knee is unchanged. A headroom below 1 is 1. Alpha is unchanged.
PrColor prColorToneMap(PrColor color, float headroom);

// Returns the extended sRGB color mapped into the gamut of the RGB space `gamut`, whose white is `limit` times SDR
// white: a color whose channels in `gamut` lie in linear light within [0, `limit`]. A color within the gamut is
// unchanged. Any other keeps its OKLCH lightness and hue and loses chroma: a binary search on chroma finds the color
// whose clip to the gamut lies within a just noticeable difference of it, 0.02 in OKLab, and the result is that clip. A
// color at least as light as the gamut's white maps to that white, and one no lighter than black to black. A limit
// below 1 is 1. The rec2100 spaces name Rec. 2020's primaries. Alpha is unchanged.
PrColor prColorGamutMap(PrColor color, PrColorSpace gamut, float limit);

// Returns the most OKLCH chroma that the RGB space `gamut` holds at `lightness`, in [0, 1], and `hue` in degrees: the
// chroma of the gamut's surface there. A gamut whose white is `limit` times SDR white holds the chroma that this
// returns for lightness / cbrt(limit), times cbrt(limit), since OKLab scales by the cube root of linear light.
float prColorGamutMaxChroma(PrColorSpace gamut, float lightness, float hue);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

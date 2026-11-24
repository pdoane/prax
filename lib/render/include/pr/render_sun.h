// Suns in images of radiance: a small, bright source that an environment's image holds, found and taken out of the
// image so that a renderer can light with it as a directional light that casts shadows.
//
// An image's sun lights a surface through a small solid angle, so its light is sharp: a shadow's edge and a mirror's
// disc. What integrates an environment without visibility smears it: the spherical harmonics of the diffuse light, the
// filtered levels of the specular lobe, and a probe volume's irradiance. Taking the sun out of the image and lighting
// with it as a light is the practice of Blender's EEVEE (its world's sun threshold, which turns the light above the
// threshold into a sun light) and of Unreal's sky light beside a directional light. Debevec's median cut ("A Median Cut
// Algorithm for Light Probe Sampling", SIGGRAPH 2005 poster) finds such lights by the image's energy, and Stumpfel et
// al. treat the captured sun as a directional light beside the sky ("Direct HDR Capture of the Sun and Sky", Afrigraph
// 2004).
//
// The functions read and write memory alone, on the calling thread, and are thread-safe.

#pragma once

#include "pr/base.h"
#include "pr/pixels.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An image of radiance: rows of pixels of `channels` 32-bit floats each, `pixels.stride` bytes apart, whose first three
// floats are red, green and blue in linear sRGB. `channels` is 3 or 4. A value that is negative or not a number is read
// as zero, and a value above the largest half float as that float.
typedef struct PrRenderRadianceImage {
    PrPixelView pixels;
    uint32_t channels;
} PrRenderRadianceImage;

// How prRenderSunFind decides that an image has a sun, and what of the image the sun takes. Luminance is that of linear
// sRGB (ITU-R BT.709's weights), and each pixel is weighed by its solid angle.
//
// An image has a sun if its brightest pixel is at least `peakRatio` times the image's median luminance, and if the
// light that the sun takes is at least `minShare` of the image's light, luminance times solid angle. The sky beside the
// sun is the median luminance of the ring from `maxAngularRadius` to twice that about the brightest pixel. The sun
// takes light within `maxAngularRadius` of the brightest pixel, from each pixel brighter than `ringRatio` times the sky
// beside it: what the pixel holds above that sky.
typedef struct PrRenderSunOptions {
    float peakRatio;
    float minShare;
    float maxAngularRadius;     // in radians, or 0 to find no sun
    float ringRatio;
} PrRenderSunOptions;

// Returns a peak ratio of 100, a least share of a tenth, a largest radius of 0.1 radians, and a ring ratio of 4.
//
// A clear sky's sun in a capture is 10^3 to 10^5 times the sky's median, and an overcast sky's brightest part a few
// times it, so a peak ratio of 100 lies between them. A sun that lights a scene visibly holds a large part of the
// light: the sun of a clear day is four fifths of a level surface's light and more than half of the sky's light. A
// radius of 0.1 radians, about 6 degrees, holds the sun's glare in the captures of a camera.
PrRenderSunOptions prRenderSunOptionsDefault(void);

// A sun that an image holds: the light that prRenderSunFind takes out of the image.
typedef struct PrRenderSun {
    PrVec3 direction;           // the unit direction toward the middle of the sun's light, in the image's space

    // The angle from the middle of a disc to its edge, in radians: the disc whose light has the spread of the sun's
    // about its direction (the square root of twice the mean of the squared angle), and at least the size of the
    // brightest pixel. It is the size of the source of a directional light that stands for the sun.
    float angularRadius;

    // The irradiance of the sun's light on a plane that faces `direction`, in linear sRGB: the radiance that the sun
    // takes times the cosine to `direction` times the solid angle, summed over the image.
    PrVec3 irradiance;

    float share;                // the part of the image's light, luminance times solid angle, that the sun takes
} PrRenderSun;

// Finds the image's sun, if it has one, and writes it to `out`. The image is equirectangular, as
// prRenderEnvironmentSetEquirect takes it (pr/render_environment.h). A null `options` means the defaults.
//
// If `residual` is not null, it receives the image without the sun: width times height pixels of red, green and blue
// floats, row by row. The residual and the sun's radiance sum to the image's radiance at every pixel, once the image's
// values are read as the description of PrRenderRadianceImage says, so the two hold the image's light between them. The
// sun takes the same part of each channel of a pixel, so the residual keeps the pixel's color. An image without a sun
// is its own residual.
//
// Returns false, with a zeroed `out`, if the image has no sun. Finding the sun takes a few passes over the pixels.
bool prRenderSunFind(const PrRenderRadianceImage* image, const PrRenderSunOptions* PR_NULLABLE options,
    PrRenderSun* out, float* PR_NULLABLE residual);

// Finds the sun of a cube's six faces, as prRenderEnvironmentSetCube takes them, as prRenderSunFind finds an image's.
// `residual` receives six faces of red, green and blue floats, face by face and row by row.
bool prRenderSunFindCube(const PrRenderRadianceImage* faces, const PrRenderSunOptions* PR_NULLABLE options,
    PrRenderSun* out, float* PR_NULLABLE residual);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

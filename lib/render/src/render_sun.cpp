// Suns in images of radiance. The image's texels are read once into floats, each with its direction and its solid
// angle, and every later pass reads that copy, which becomes the residual.

#include "pr/render_sun.h"

#include "pr/assert.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/memory.h"

#include "render/src/render_environment.h"

namespace pr_impl {

namespace {

constexpr double kPi = 3.14159265358979323846;

// The largest radiance that an image is read as, which is the largest half float.
constexpr float kMaxRadiance = 65504;

// The bins of the histograms of luminance that the medians are read from: kBinsPerStop to a doubling, from 2^kLowStop
// to 2^-kLowStop. A darker texel counts in the first bin.
constexpr int32_t kLowStop = -40;
constexpr uint32_t kBinsPerStop = 8;
constexpr uint32_t kBins = uint32_t(-2 * kLowStop) * kBinsPerStop;

float luminanceOf(const float* rgb) {
    return 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
}

float readRadiance(float value) {
    if (!(value > 0))
        return 0;
    return value < kMaxRadiance ? value : kMaxRadiance;
}

// The texels of an image as the search reads them: red, green and blue, a unit direction and a solid angle each.
struct SunTexels {
    uint32_t count;
    float* rgb;                 // by texel, three floats each, which become the residual
    PrVec3* directions;         // by texel
    float* solidAngles;         // by texel, in steradians
};

void texelsReset(SunTexels* texels) {
    prMemoryFree(texels->directions);
    prMemoryFree(texels->solidAngles);
}

void texelsAlloc(SunTexels* texels, uint32_t count, float* rgb) {
    texels->count = count;
    texels->rgb = rgb;
    texels->directions = static_cast<PrVec3*>(prMemoryAlloc(size_t(count) * sizeof(PrVec3)));
    texels->solidAngles = static_cast<float*>(prMemoryAlloc(size_t(count) * sizeof(float)));
}

void readRow(const PrRenderRadianceImage& image, uint32_t y, float* out) {
    const uint8_t* row = image.pixels.data + size_t(y) * image.pixels.stride;
    for (uint32_t x = 0; x < image.pixels.extent.x; ++x) {
        float pixel[3];
        prMemCopy(pixel, row + size_t(x) * image.channels * sizeof(float), sizeof(pixel));
        for (uint32_t channel = 0; channel < 3; ++channel)
            out[size_t(x) * 3 + channel] = readRadiance(pixel[channel]);
    }
}

// Reads an equirectangular image. A pixel's solid angle is exact: its width in longitude times the difference of the
// sines of the latitudes of its top and bottom edges.
void texelsFromEquirect(const PrRenderRadianceImage& image, float* rgb, SunTexels* out) {
    uint32_t width = image.pixels.extent.x;
    uint32_t height = image.pixels.extent.y;
    texelsAlloc(out, width * height, rgb);
    double columnAngle = 2 * kPi / double(width);
    for (uint32_t y = 0; y < height; ++y) {
        readRow(image, y, rgb + size_t(y) * width * 3);
        double top = kPi / 2 - kPi * double(y) / double(height);
        double bottom = kPi / 2 - kPi * double(y + 1) / double(height);
        double middle = (top + bottom) / 2;
        float solidAngle = float(columnAngle * (prF64Sin(top) - prF64Sin(bottom)));
        for (uint32_t x = 0; x < width; ++x) {
            double longitude = kPi - (double(x) + 0.5) * columnAngle;
            uint32_t i = y * width + x;
            out->directions[i] = PrVec3{
                float(prF64Sin(longitude) * prF64Cos(middle)), float(prF64Sin(middle)),
                float(prF64Cos(longitude) * prF64Cos(middle)),
            };
            out->solidAngles[i] = solidAngle;
        }
    }
}

// Returns the solid angle that a face of a cube subtends between its center and the point (u, v) of the face.
double cubeCornerAngle(double u, double v) {
    return prF64Atan2(u * v, prF64Sqrt(u * u + v * v + 1));
}

// Reads a cube's six faces. A texel's solid angle is exact, from the solid angles of its corners' rectangles.
void texelsFromCube(const PrRenderRadianceImage* faces, float* rgb, SunTexels* out) {
    uint32_t size = faces[0].pixels.extent.x;
    texelsAlloc(out, 6 * size * size, rgb);
    for (uint32_t face = 0; face < 6; ++face) {
        for (uint32_t y = 0; y < size; ++y) {
            readRow(faces[face], y, rgb + (size_t(face) * size + y) * size * 3);
            double v0 = double(y) / double(size) * 2 - 1;
            double v1 = double(y + 1) / double(size) * 2 - 1;
            for (uint32_t x = 0; x < size; ++x) {
                double u0 = double(x) / double(size) * 2 - 1;
                double u1 = double(x + 1) / double(size) * 2 - 1;
                uint32_t i = (face * size + y) * size + x;
                PrVec3 d = renderEnvironmentFaceDirection(face, float((u0 + u1) / 2), float((v0 + v1) / 2));
                out->directions[i] = prVec3Normalize(d);
                out->solidAngles[i] = float(cubeCornerAngle(u1, v1) - cubeCornerAngle(u0, v1) -
                    cubeCornerAngle(u1, v0) + cubeCornerAngle(u0, v0));
            }
        }
    }
}

// A histogram of luminance, each texel weighed by its solid angle, from which a median is read.
struct SunHistogram {
    double bins[kBins];
    double total;
};

void histogramAdd(SunHistogram* histogram, float luminance, float weight) {
    int32_t bin = 0;
    if (luminance > 0)
        bin = int32_t(prF32Floor((prF32Log2(luminance) - float(kLowStop)) * float(kBinsPerStop)));
    bin = bin < 0 ? 0 : bin;
    bin = bin >= int32_t(kBins) ? int32_t(kBins) - 1 : bin;
    histogram->bins[bin] += double(weight);
    histogram->total += double(weight);
}

// Returns the luminance below which half the histogram's weight lies, at the middle of its bin.
float histogramMedian(const SunHistogram& histogram) {
    double half = histogram.total / 2;
    double sum = 0;
    for (uint32_t bin = 0; bin < kBins; ++bin) {
        sum += histogram.bins[bin];
        if (sum >= half && histogram.total > 0)
            return prF32Exp2(float(kLowStop) + (float(bin) + 0.5f) / float(kBinsPerStop));
    }
    return 0;
}

// Returns the angle between two unit directions, in radians, accurate near zero.
float angleBetween(PrVec3 a, PrVec3 b) {
    return prF32Atan2(prVec3Length(prVec3Cross(a, b)), prVec3Dot(a, b));
}

// Finds the sun of `texels`. The residual replaces `texels.rgb` if the image has a sun and `remove` is set.
bool sunFind(const SunTexels& texels, const PrRenderSunOptions& options, PrRenderSun* out, bool remove) {
    *out = PrRenderSun{};
    if (!(options.maxAngularRadius > 0) || texels.count == 0)
        return false;
    SunHistogram* all = static_cast<SunHistogram*>(prMemoryAllocZeroed(sizeof(SunHistogram)));
    double light = 0;
    uint32_t peak = 0;
    float peakLuminance = -1;
    for (uint32_t i = 0; i < texels.count; ++i) {
        float luminance = luminanceOf(texels.rgb + size_t(i) * 3);
        histogramAdd(all, luminance, texels.solidAngles[i]);
        light += double(luminance) * double(texels.solidAngles[i]);
        if (luminance > peakLuminance) {
            peakLuminance = luminance;
            peak = i;
        }
    }
    float median = histogramMedian(*all);
    prMemoryFree(all);
    if (!(light > 0) || !(peakLuminance >= options.peakRatio * median) || !(peakLuminance > 0))
        return false;

    // The sky beside the sun: the ring from the largest radius to twice it about the brightest texel.
    PrVec3 center = texels.directions[peak];
    float radius = options.maxAngularRadius;
    SunHistogram* ring = static_cast<SunHistogram*>(prMemoryAllocZeroed(sizeof(SunHistogram)));
    for (uint32_t i = 0; i < texels.count; ++i) {
        float angle = angleBetween(texels.directions[i], center);
        if (angle >= radius && angle < 2 * radius)
            histogramAdd(ring, luminanceOf(texels.rgb + size_t(i) * 3), texels.solidAngles[i]);
    }
    float sky = histogramMedian(*ring);
    float threshold = options.ringRatio * sky;
    prMemoryFree(ring);

    // The sun takes what a texel near it that is brighter than the threshold holds above the sky beside the sun, in the
    // same part of each channel, so the texel keeps its color.
    double taken = 0;
    PrDVec3 weighted{0, 0, 0};
    for (uint32_t i = 0; i < texels.count; ++i) {
        float luminance = luminanceOf(texels.rgb + size_t(i) * 3);
        if (luminance <= threshold || angleBetween(texels.directions[i], center) > radius)
            continue;
        double part = double(luminance - sky) * double(texels.solidAngles[i]);
        taken += part;
        PrVec3 d = texels.directions[i];
        weighted = PrDVec3{
            weighted.x + part * double(d.x),
            weighted.y + part * double(d.y),
            weighted.z + part * double(d.z),
        };
    }
    float share = float(taken / light);
    if (!(share >= options.minShare))
        return false;
    double length = prF64Sqrt(weighted.x * weighted.x + weighted.y * weighted.y + weighted.z * weighted.z);
    PrVec3 direction{float(weighted.x / length), float(weighted.y / length), float(weighted.z / length)};

    double spread = 0;
    double irradiance[3] = {0, 0, 0};
    for (uint32_t i = 0; i < texels.count; ++i) {
        float* rgb = texels.rgb + size_t(i) * 3;
        float luminance = luminanceOf(rgb);
        if (luminance <= threshold || angleBetween(texels.directions[i], center) > radius)
            continue;
        float part = 1 - sky / luminance;
        double solidAngle = double(texels.solidAngles[i]);
        float angle = angleBetween(texels.directions[i], direction);
        spread += double(luminance - sky) * solidAngle * double(angle) * double(angle);
        double cosine = double(prF32Max(prVec3Dot(texels.directions[i], direction), 0));
        for (uint32_t channel = 0; channel < 3; ++channel) {
            float sun = rgb[channel] * part;
            irradiance[channel] += double(sun) * cosine * solidAngle;
            if (remove)
                rgb[channel] -= sun;
        }
    }
    // A disc of radius r has a mean squared angle of r^2 / 2 about its middle.
    float disc = float(prF64Sqrt(2 * spread / taken));
    float least = prF32Sqrt(texels.solidAngles[peak] / float(kPi));
    *out = PrRenderSun{
        .direction = direction,
        .angularRadius = prF32Max(disc, least),
        .irradiance = {float(irradiance[0]), float(irradiance[1]), float(irradiance[2])},
        .share = share,
    };
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrRenderSunOptions prRenderSunOptionsDefault(void) {
    return PrRenderSunOptions{.peakRatio = 100, .minShare = 0.1f, .maxAngularRadius = 0.1f, .ringRatio = 4};
}

bool prRenderSunFind(const PrRenderRadianceImage* image, const PrRenderSunOptions* PR_NULLABLE options,
        PrRenderSun* out, float* PR_NULLABLE residual) {
    PR_ASSERT(image->channels == 3 || image->channels == 4);
    PrRenderSunOptions chosen = options != nullptr ? *options : prRenderSunOptionsDefault();
    size_t floats = size_t(image->pixels.extent.x) * image->pixels.extent.y * 3;
    float* rgb = residual != nullptr ? residual : static_cast<float*>(prMemoryAlloc(floats * sizeof(float)));
    SunTexels texels{};
    texelsFromEquirect(*image, rgb, &texels);
    bool found = sunFind(texels, chosen, out, residual != nullptr);
    texelsReset(&texels);
    if (residual == nullptr)
        prMemoryFree(rgb);
    return found;
}

bool prRenderSunFindCube(const PrRenderRadianceImage* faces, const PrRenderSunOptions* PR_NULLABLE options,
        PrRenderSun* out, float* PR_NULLABLE residual) {
    uint32_t size = faces[0].pixels.extent.x;
    for (uint32_t face = 0; face < 6; ++face) {
        PR_ASSERT(faces[face].pixels.extent.x == size && faces[face].pixels.extent.y == size);
        PR_ASSERT(faces[face].channels == 3 || faces[face].channels == 4);
    }
    PrRenderSunOptions chosen = options != nullptr ? *options : prRenderSunOptionsDefault();
    size_t floats = size_t(6) * size * size * 3;
    float* rgb = residual != nullptr ? residual : static_cast<float*>(prMemoryAlloc(floats * sizeof(float)));
    SunTexels texels{};
    texelsFromCube(faces, rgb, &texels);
    bool found = sunFind(texels, chosen, out, residual != nullptr);
    texelsReset(&texels);
    if (residual == nullptr)
        prMemoryFree(rgb);
    return found;
}

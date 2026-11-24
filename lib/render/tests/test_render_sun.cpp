// Suns in images of radiance (pr/render_sun.h), against the sun that a synthetic sky was given: its direction, its
// irradiance and its size, the light that the residual keeps, and the sum of the two, by integration over the sphere.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/render_sun.h"
#include "pr/vec.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

constexpr double kPi = 3.14159265358979323846;

// An equirectangular image of red, green and blue floats, as prRenderSunFind reads it.
struct Image {
    uint32_t width;
    uint32_t height;
    Array<float> rgb;

    PrRenderRadianceImage view() const {
        return PrRenderRadianceImage{
            .pixels = {
                reinterpret_cast<const uint8_t*>(rgb.begin()), size_t(width) * 3 * sizeof(float),
                {width, height},
            },
            .channels = 3,
        };
    }
};

// Returns the direction at the middle of a pixel of an equirectangular image (pr/render_environment.h), and writes its
// solid angle.
PrVec3 pixelDirection(uint32_t width, uint32_t height, uint32_t x, uint32_t y, double* solidAngle) {
    double top = kPi / 2 - kPi * double(y) / double(height);
    double bottom = kPi / 2 - kPi * double(y + 1) / double(height);
    double latitude = (top + bottom) / 2;
    double longitude = kPi - (double(x) + 0.5) * 2 * kPi / double(width);
    *solidAngle = 2 * kPi / double(width) * (prF64Sin(top) - prF64Sin(bottom));
    return PrVec3{
        float(prF64Sin(longitude) * prF64Cos(latitude)), float(prF64Sin(latitude)),
        float(prF64Cos(longitude) * prF64Cos(latitude)),
    };
}

PrVec3 directionFromAngles(double elevation, double azimuth) {
    return PrVec3{
        float(prF64Sin(azimuth) * prF64Cos(elevation)), float(prF64Sin(elevation)),
        float(prF64Cos(azimuth) * prF64Cos(elevation)),
    };
}

// A sky that brightens toward the horizon over a darker ground, of a pale blue. A capture holds the sun at most at the
// largest half float, so the sky is scaled as a capture's exposure scales it, about 10^4 times dimmer than the sun.
PrVec3 skyRadiance(PrVec3 direction) {
    if (direction.y < 0)
        return PrVec3{0.4f, 0.4f, 0.4f};
    float toward = 1 - direction.y;
    return PrVec3{2 + 3 * toward, 3 + 3 * toward, 5 + 2 * toward};
}

// The sun of the synthetic sky: a disc of even radiance.
struct SyntheticSun {
    PrVec3 direction;
    float angularRadius;
    PrVec3 radiance;
};

// Returns a sky with `sun` over it, or without one if its radiance is zero. `irradiance` receives the planted sun's
// irradiance on a plane that faces it, summed over the image's own pixels, which is what a perfect search returns.
Image skyImage(uint32_t width, uint32_t height, const SyntheticSun& sun, PrVec3* irradiance) {
    Image image{width, height, Array<float>(size_t(width) * height * 3)};
    PrDVec3 sum{0, 0, 0};
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            double solidAngle = 0;
            PrVec3 d = pixelDirection(width, height, x, y, &solidAngle);
            PrVec3 radiance = skyRadiance(d);
            float angle = prF32Acos(prF32Clamp(prVec3Dot(d, sun.direction), -1, 1));
            if (angle <= sun.angularRadius) {
                radiance = radiance + sun.radiance;
                double cosine = double(prVec3Dot(d, sun.direction)) * solidAngle;
                sum = PrDVec3{
                    sum.x + double(sun.radiance.x) * cosine, sum.y + double(sun.radiance.y) * cosine,
                    sum.z + double(sun.radiance.z) * cosine,
                };
            }
            float* to = &image.rgb[(y * width + x) * 3];
            to[0] = radiance.x;
            to[1] = radiance.y;
            to[2] = radiance.z;
        }
    }
    *irradiance = PrVec3{float(sum.x), float(sum.y), float(sum.z)};
    return image;
}

// Returns the irradiance of red light that an image gives a plane with the unit normal `normal`.
double planeIrradiance(uint32_t width, uint32_t height, const float* rgb, PrVec3 normal) {
    double sum = 0;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            double solidAngle = 0;
            PrVec3 d = pixelDirection(width, height, x, y, &solidAngle);
            double cosine = double(prF32Max(prVec3Dot(d, normal), 0));
            sum += double(rgb[(y * width + x) * 3]) * cosine * solidAngle;
        }
    }
    return sum;
}

bool find(const Image& image, const PrRenderSunOptions* PR_NULLABLE options, PrRenderSun* out,
        float* PR_NULLABLE residual) {
    PrRenderRadianceImage view = image.view();
    return prRenderSunFind(&view, options, out, residual);
}

double degrees(double radians) {
    return radians * 180 / kPi;
}

double relative(double value, double expected) {
    return prF64Abs(value - expected) / expected;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render_sun");

TEST_CASE("a disc of sun over a sky is found where it is, with its light and its size") {
    // The sun's disc is two degrees across, as a capture's glare makes it, at 40 degrees up, and 10^4 times as bright
    // as the sky: three fifths of the image's light.
    SyntheticSun planted{
        .direction = directionFromAngles(0.7, 0.5),
        .angularRadius = 0.0175f,
        .radiance = {60000, 58000, 54000},
    };
    PrVec3 expected{};
    Image image = skyImage(2048, 1024, planted, &expected);
    Array<float> residual(image.rgb.count());
    PrRenderSun sun{};
    REQUIRE(find(image, nullptr, &sun, residual.begin()));

    double off = degrees(double(prF32Acos(prF32Clamp(prVec3Dot(sun.direction, planted.direction), -1, 1))));
    double irradianceError = relative(double(sun.irradiance.x), double(expected.x));
    double radiusError = relative(double(sun.angularRadius), double(planted.angularRadius));
    MESSAGE("direction off by " << off << " degrees, irradiance off by " << irradianceError * 100 << "%, radius " <<
        sun.angularRadius << " against " << planted.angularRadius << ", share " << sun.share);
    CHECK(off < 0.05);
    CHECK(irradianceError < 0.01);
    CHECK(relative(double(sun.irradiance.z), double(expected.z)) < 0.01);
    CHECK(radiusError < 0.05);

    // The residual holds the sky's light: the image's less the planted sun's, on planes facing every axis and the sun.
    PrVec3 normals[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, planted.direction};
    PrVec3 none{};
    Image sky = skyImage(2048, 1024, SyntheticSun{.direction = planted.direction}, &none);
    for (PrVec3 normal : normals) {
        double kept = planeIrradiance(image.width, image.height, residual.begin(), normal);
        double truth = planeIrradiance(sky.width, sky.height, sky.rgb.begin(), normal);
        CHECK(relative(kept, truth) < 0.002);
    }
}

TEST_CASE("the residual and the sun's light sum to the image's light on every plane") {
    SyntheticSun planted{
        .direction = directionFromAngles(0.25, -2.0),
        .angularRadius = 0.03f,
        .radiance = {65000, 52000, 30000},
    };
    PrVec3 expected{};
    Image image = skyImage(1024, 512, planted, &expected);
    Array<float> residual(image.rgb.count());
    PrRenderSun sun{};
    REQUIRE(find(image, nullptr, &sun, residual.begin()));
    // The residual is never brighter than the image, and equals it away from the sun.
    for (uint32_t i = 0; i < image.rgb.count(); ++i)
        CHECK_LE(residual[i], image.rgb[i]);
    // The sun's light is the image's less the residual: on a plane of normal n, its irradiance times the cosine of n to
    // the sun's direction, to within the cosine's change across the disc.
    PrVec3 normals[] = {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}, prVec3Normalize(PrVec3{1, 1, -1}), sun.direction};
    for (PrVec3 normal : normals) {
        double whole = planeIrradiance(image.width, image.height, image.rgb.begin(), normal);
        double kept = planeIrradiance(image.width, image.height, residual.begin(), normal);
        double cosine = double(prF32Max(prVec3Dot(normal, sun.direction), 0));
        double sum = kept + double(sun.irradiance.x) * cosine;
        CHECK(relative(sum, whole) < 0.002);
    }
}

TEST_CASE("an overcast sky has no sun") {
    // The CIE standard overcast sky (ISO 15469): the zenith three times as bright as the horizon, over a ground.
    Image image{512, 256, Array<float>(size_t(512) * 256 * 3)};
    for (uint32_t y = 0; y < image.height; ++y) {
        for (uint32_t x = 0; x < image.width; ++x) {
            double solidAngle = 0;
            PrVec3 d = pixelDirection(image.width, image.height, x, y, &solidAngle);
            float radiance = d.y > 0 ? 3 * (1 + 2 * d.y) / 3 : 0.6f;
            for (uint32_t channel = 0; channel < 3; ++channel)
                image.rgb[(y * image.width + x) * 3 + channel] = radiance;
        }
    }
    Array<float> residual(image.rgb.count());
    PrRenderSun sun{};
    CHECK_FALSE(find(image, nullptr, &sun, residual.begin()));
    CHECK(sun.share == 0);
    for (uint32_t i = 0; i < image.rgb.count(); ++i)
        CHECK(residual[i] == image.rgb[i]);
}

TEST_CASE("a sun too faint to light much, or too spread, is left in the image") {
    // A small bright spot that holds a twentieth of the light is below the least share.
    SyntheticSun faint{.direction = directionFromAngles(0.6, 1.0), .angularRadius = 0.003f, .radiance = {60000, 60000, 60000}};
    PrVec3 expected{};
    Image image = skyImage(1024, 512, faint, &expected);
    PrRenderSun sun{};
    CHECK_FALSE(find(image, nullptr, &sun, nullptr));
    // No search finds a sun with a largest radius of zero.
    SyntheticSun bright{.direction = directionFromAngles(0.6, 1.0), .angularRadius = 0.03f, .radiance = {60000, 60000, 60000}};
    image = skyImage(1024, 512, bright, &expected);
    PrRenderSunOptions none = prRenderSunOptionsDefault();
    none.maxAngularRadius = 0;
    CHECK(find(image, nullptr, &sun, nullptr));
    CHECK_FALSE(find(image, &none, &sun, nullptr));
}

TEST_CASE("a cube's sun is found as an image's is") {
    SyntheticSun planted{
        .direction = prVec3Normalize(PrVec3{0.4f, 0.7f, -0.3f}),
        .angularRadius = 0.03f,
        .radiance = {60000, 60000, 60000},
    };
    // The faces of a cube of 256 texels, filled along each texel's direction (pr/render_environment.h's layout).
    constexpr uint32_t kSize = 256;
    Array<float> faces[6];
    PrRenderRadianceImage views[6];
    for (uint32_t face = 0; face < 6; ++face) {
        faces[face] = Array<float>(size_t(kSize) * kSize * 3);
        for (uint32_t y = 0; y < kSize; ++y) {
            for (uint32_t x = 0; x < kSize; ++x) {
                float u = (float(x) + 0.5f) / kSize * 2 - 1;
                float v = (float(y) + 0.5f) / kSize * 2 - 1;
                PrVec3 d{};
                switch (face) {
                    case 0: d = {1, -v, -u}; break;
                    case 1: d = {-1, -v, u}; break;
                    case 2: d = {u, 1, v}; break;
                    case 3: d = {u, -1, -v}; break;
                    case 4: d = {u, -v, 1}; break;
                    default: d = {-u, -v, -1}; break;
                }
                d = prVec3Normalize(d);
                PrVec3 radiance = skyRadiance(d);
                if (prF32Acos(prF32Clamp(prVec3Dot(d, planted.direction), -1, 1)) <= planted.angularRadius)
                    radiance = radiance + planted.radiance;
                float* to = &faces[face][(y * kSize + x) * 3];
                to[0] = radiance.x;
                to[1] = radiance.y;
                to[2] = radiance.z;
            }
        }
        views[face] = PrRenderRadianceImage{
            .pixels = {reinterpret_cast<const uint8_t*>(faces[face].begin()), kSize * 3 * sizeof(float), {kSize, kSize}},
            .channels = 3,
        };
    }
    PrRenderSun sun{};
    REQUIRE(prRenderSunFindCube(views, nullptr, &sun, nullptr));
    double off = degrees(double(prF32Acos(prF32Clamp(prVec3Dot(sun.direction, planted.direction), -1, 1))));
    double disc = 60000 * kPi * double(planted.angularRadius) * double(planted.angularRadius);
    MESSAGE("direction off by " << off << " degrees, irradiance " << sun.irradiance.x << " against " << disc);
    CHECK(off < 0.1);
    CHECK(relative(double(sun.irradiance.x), disc) < 0.03);
    CHECK(relative(double(sun.angularRadius), double(planted.angularRadius)) < 0.1);
}

TEST_SUITE_END();

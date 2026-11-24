// Lights of an area against the truth: the radiance that each frame renderer draws at a point of a plane lit by a
// rectangle, a disk, a sphere or a cylinder, compared with the integral over the light's surface of the same BRDF,
// computed here by brute force. The library integrates each lobe by linearly transformed cosines
// (pr/render_light_shapes.slang), so these cases measure the error of that method and of its tables, and would see a
// lobe that the library or a model integrates wrongly.

#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/print.h"
#include "pr/render.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------------------------------------------------
// Vectors in double precision, which the brute-force integral sums in

struct Vec {
    double x;
    double y;
    double z;
};

Vec operator+(Vec a, Vec b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
Vec operator-(Vec a, Vec b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
Vec operator*(Vec a, double s) {
    return {a.x * s, a.y * s, a.z * s};
}
double dot(Vec a, Vec b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
Vec cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(Vec a) {
    return prF64Sqrt(dot(a, a));
}
Vec unit(Vec a) {
    return a * (1 / length(a));
}
PrVec3 single(Vec a) {
    return {float(a.x), float(a.y), float(a.z)};
}

// ---------------------------------------------------------------------------------------------------------------------
// The BRDF of the planes, as the library's Khronos PBR model has it (pr/render_brdf.slang)

// What a plane is made of: a white Lambertian surface without gloss, or a metal of a color and a roughness, whose
// Fresnel term is Schlick's from the color at normal incidence to 1 at a grazing angle.
struct Plane {
    PrStringView name;
    bool diffuse;
    double color;
    double roughness;
};

constexpr Plane kPlanes[] = {
    {"diffuse", true, 1, 1},
    {"GGX 0.1", false, 1, 0.1},
    {"GGX 0.2", false, 1, 0.2},
    {"GGX 0.4", false, 1, 0.4},
    {"GGX 0.7", false, 1, 0.7},
    {"GGX 1.0", false, 1, 1.0},
    {"metal 0.3 at 0.4", false, 0.3, 0.4},
};
constexpr uint32_t kPlaneCount = countOf(kPlanes);

// Returns the BRDF of a plane whose normal is +z, times the cosine of the light's angle, for unit directions toward the
// eye and the light: GGX with the height-correlated Smith visibility (glTF 2.0, appendix B.3.2).
double brdfCosine(const Plane& plane, Vec toEye, Vec toLight) {
    double nl = toLight.z;
    if (nl <= 0)
        return 0;
    if (plane.diffuse)
        return plane.color / kPi * nl;
    double nv = toEye.z;
    Vec h = unit(toEye + toLight);
    double alpha = plane.roughness * plane.roughness;
    alpha = alpha < 0.002 ? 0.002 : alpha;
    double a2 = alpha * alpha;
    double d = h.z * h.z * (a2 - 1) + 1;
    double distribution = a2 / (kPi * d * d);
    double visibility = 0.5 / (nl * prF64Sqrt(nv * nv * (1 - a2) + a2) + nv * prF64Sqrt(nl * nl * (1 - a2) + a2));
    double vh = dot(toEye, h);
    double schlick = prF64Pow(1 - (vh < 0 ? 0 : vh), 5);
    double fresnel = plane.color + (1 - plane.color) * schlick;
    return fresnel * distribution * visibility * nl;
}

// ---------------------------------------------------------------------------------------------------------------------
// Lights and their integrals

// A light of an area, in the frame of the plane, which is z = 0 with its normal along +z.
struct Light {
    PrStringView name;
    PrRenderLightKind kind;
    Vec center;
    Vec axes[2];        // a rectangle's or a disk's half-axes, or a cylinder's half axis in the first
    Vec direction;      // the side toward which a rectangle or a disk emits
    double radius;      // a sphere's or a cylinder's
};

// The number of steps along each of the two coordinates of a light's surface that the integral sums.
constexpr uint32_t kSteps = 768;

// Returns the integral over a light's surface of a luminance of 1 times the plane's BRDF and cosine at the origin, for
// a unit direction toward the eye: the sum over small patches of the surface of the BRDF toward the patch times the
// solid angle that the patch spans, dA cos(emitter) / d^2, by the midpoint rule.
double integral(const Light& light, const Plane& plane, Vec toEye) {
    double sum = 0;
    auto patch = [&](Vec point, Vec normal, double area, bool oneSided) {
        double d2 = dot(point, point);
        Vec toLight = point * (1 / prF64Sqrt(d2));
        double emitted = -dot(normal, toLight);
        if (emitted <= 0) {
            if (oneSided)
                return;
            emitted = 0;
        }
        sum += brdfCosine(plane, toEye, toLight) * emitted * area / d2;
    };
    double step = 1.0 / kSteps;
    switch (light.kind) {
        case PrRenderLightKind_Rect: {
            Vec normal = unit(cross(light.axes[0], light.axes[1]));
            if (dot(normal, light.direction) < 0)
                normal = normal * -1;
            double area = length(cross(light.axes[0], light.axes[1])) * 4 * step * step;
            for (uint32_t i = 0; i < kSteps; ++i) {
                for (uint32_t j = 0; j < kSteps; ++j) {
                    double u = (i + 0.5) * step * 2 - 1;
                    double v = (j + 0.5) * step * 2 - 1;
                    patch(light.center + light.axes[0] * u + light.axes[1] * v, normal, area, true);
                }
            }
            break;
        }
        case PrRenderLightKind_Disk: {
            Vec normal = unit(cross(light.axes[0], light.axes[1]));
            if (dot(normal, light.direction) < 0)
                normal = normal * -1;
            double scale = length(cross(light.axes[0], light.axes[1]));
            for (uint32_t i = 0; i < kSteps; ++i) {
                for (uint32_t j = 0; j < kSteps; ++j) {
                    double s = (i + 0.5) * step;
                    double angle = (j + 0.5) * step * 2 * kPi;
                    Vec point = light.center + light.axes[0] * (s * prF64Cos(angle)) +
                        light.axes[1] * (s * prF64Sin(angle));
                    patch(point, normal, scale * s * step * step * 2 * kPi, true);
                }
            }
            break;
        }
        case PrRenderLightKind_Sphere: {
            double r = light.radius;
            for (uint32_t i = 0; i < kSteps; ++i) {
                for (uint32_t j = 0; j < kSteps; ++j) {
                    // Even steps of the cosine of the polar angle, so that each patch has the same area.
                    double c = 1 - (i + 0.5) * step * 2;
                    double s = prF64Sqrt(1 - c * c);
                    double angle = (j + 0.5) * step * 2 * kPi;
                    Vec normal{s * prF64Cos(angle), s * prF64Sin(angle), c};
                    patch(light.center + normal * r, normal, 4 * kPi * r * r * step * step, true);
                }
            }
            break;
        }
        case PrRenderLightKind_Cylinder: {
            Vec axis = light.axes[0];
            Vec along = unit(axis);
            Vec e1 = unit(cross(along, prF64Abs(along.x) < 0.9 ? Vec{1, 0, 0} : Vec{0, 1, 0}));
            Vec e2 = cross(along, e1);
            double r = light.radius;
            double area = 2 * length(axis) * 2 * kPi * r * step * step;
            for (uint32_t i = 0; i < kSteps; ++i) {
                for (uint32_t j = 0; j < kSteps; ++j) {
                    double t = (i + 0.5) * step * 2 - 1;
                    double angle = (j + 0.5) * step * 2 * kPi;
                    Vec normal = e1 * prF64Cos(angle) + e2 * prF64Sin(angle);
                    patch(light.center + axis * t + normal * r, normal, area, true);
                }
            }
            break;
        }
        default:
            break;
    }
    return sum;
}

// Returns a light of the scene for a light of the test, of a luminance.
PrRenderLightDesc descOf(const Light& light, float luminance) {
    PrRenderLightDesc desc = prRenderLightDescDefault();
    desc.kind = light.kind;
    desc.intensity = luminance;
    desc.position = single(light.center);
    desc.direction = single(light.direction);
    desc.axes[0] = single(light.axes[0]);
    desc.axes[1] = single(light.axes[1]);
    desc.radius = float(light.radius);
    return desc;
}

// Returns the unit vector at an elevation above the plane and an azimuth about its normal, in degrees.
Vec toward(double elevation, double azimuth) {
    double e = elevation * kPi / 180;
    double a = azimuth * kPi / 180;
    return {prF64Cos(e) * prF64Cos(a), prF64Cos(e) * prF64Sin(a), prF64Sin(e)};
}

// Returns half-axes that face the origin from `center`, turned by `tilt` degrees about the first, of the lengths `x`
// and `y`.
void facing(Vec center, double tilt, double x, double y, Vec* axes, Vec* direction) {
    Vec forward = unit(center * -1);
    Vec side = unit(cross(forward, prF64Abs(forward.z) < 0.9 ? Vec{0, 0, 1} : Vec{1, 0, 0}));
    Vec up = cross(side, forward);
    double t = tilt * kPi / 180;
    Vec turnedUp = up * prF64Cos(t) + forward * prF64Sin(t);
    Vec turnedForward = forward * prF64Cos(t) - up * prF64Sin(t);
    axes[0] = side * x;
    axes[1] = turnedUp * y;
    *direction = turnedForward;
}

// The eye, which looks at the origin from 45 degrees above the plane, along -y.
constexpr double kEyeDistance = 4;
Vec eyeDirection() {
    return toward(45, -90);
}

// The places of the lights: the direction of the mirror image of the eye at two distances, where the GGX lobes see the
// light, overhead, and low enough that the light crosses the plane's horizon. Each is facing the origin, or tilted.
//
// Each placement has the tolerance that its cases assert: how far a drawn radiance may lie from the integral, relative
// to the integral, or to a floor of a hundredth of the luminance where the light gives the plane less. Linearly
// transformed cosines fit the GGX lobe closely about its peak and less closely in its tail, and least closely for light
// that arrives near the horizon, where the lobe's shadowing falls to zero and the fitted cosine does not.
struct Placement {
    PrStringView name;
    double elevation;
    double azimuth;
    double distance;
    double tilt;
    double tolerance;
};

constexpr Placement kPlacements[] = {
    {"mirror, near", 45, 90, 2, 0, 0.05},
    {"mirror, far, tilted", 45, 90, 5, 40, 0.05},
    {"overhead", 90, 0, 1.5, 0, 0.1},
    {"aside, tilted", 50, 20, 2, -35, 0.3},
    {"low, crossing the horizon", 6, 60, 1.6, 0, 0.8},
};
constexpr uint32_t kPlacementCount = countOf(kPlacements);

// The shapes, which a placement puts in place.
constexpr PrRenderLightKind kShapes[] = {
    PrRenderLightKind_Rect,
    PrRenderLightKind_Disk,
    PrRenderLightKind_Sphere,
    PrRenderLightKind_Cylinder,
};
constexpr PrStringView kShapeNames[] = {"rect", "disk", "sphere", "cylinder"};
constexpr uint32_t kShapeCount = 4;

Light place(uint32_t shape, const Placement& placement) {
    Light light{};
    light.name = kShapeNames[shape];
    light.kind = kShapes[shape];
    light.center = toward(placement.elevation, placement.azimuth) * placement.distance;
    switch (light.kind) {
        case PrRenderLightKind_Rect:
            facing(light.center, placement.tilt, 0.5, 0.35, light.axes, &light.direction);
            break;
        case PrRenderLightKind_Disk:
            facing(light.center, placement.tilt, 0.4, 0.4, light.axes, &light.direction);
            break;
        case PrRenderLightKind_Sphere:
            light.radius = 0.3;
            break;
        case PrRenderLightKind_Cylinder:
            facing(light.center, placement.tilt, 0.6, 0.1, light.axes, &light.direction);
            light.radius = 0.1;
            break;
        default:
            break;
    }
    return light;
}

// ---------------------------------------------------------------------------------------------------------------------
// The renderers' pictures

// A plane of 40 by 40 about the origin, with z up, of a material that a case sets.
struct Ground {
    PrRenderScene scene;
    PrRenderMaterial material;
    PrRenderLight light;
};

Ground createGround(Fixture& f) {
    Ground ground{};
    ground.scene = prRenderSceneCreate(f.render);
    ground.material = prRenderMaterialCreate(f.render);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, ground.scene);
    addInstance(update, createQuad(f), ground.material, placed({0, 0, 0}, {20, 20, 1}));
    PrRenderLightDesc none = prRenderLightDescDefault();
    none.intensity = 0;
    ground.light = prRenderLightAdd(update, &none);
    prRenderUpdateCommit(update);
    return ground;
}

void setPlane(Fixture& f, const Ground& ground, const Plane& plane) {
    PrRenderKhronosPbrMaterial material = prRenderKhronosPbrMaterialDefault();
    float color = float(plane.color);
    material.baseColor = {color, color, color, 1};
    material.metallic = plane.diffuse ? 0 : 1;
    material.roughness = float(plane.roughness);
    material.specular = plane.diffuse ? 0 : 1;
    setGltf(f.render, ground.material, &material);
}

void setLight(Fixture& f, const Ground& ground, const PrRenderLightDesc& desc) {
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, ground.scene);
    prRenderLightSet(update, ground.light, &desc);
    prRenderUpdateCommit(update);
}

// Returns the radiance that a technique draws at the origin, which the middle pixel of the view shows.
double drawn(Fixture& f, const Ground& ground, Technique technique) {
    ViewDesc view = viewDescDefault(ground.scene);
    Vec eye = eyeDirection() * kEyeDistance;
    view.camera = prCameraLookAt(single(eye), {0, 0, 0}, prCameraPerspective(0.5f, 1, 0.1f));
    view.extent = kExtent;
    view.samples = 1;
    view.shadows = false;
    view.technique = technique;
    Image image = f.view(view);
    const float* texel = image.at(kCenter, kCenter);
    return double(texel[1]);
}

// The luminance of the lights, which keeps the pictures' values about 1.
constexpr float kLuminance = 4;

// The floor of the relative error (Placement::tolerance).
constexpr double kFloor = 0.01 * double(kLuminance);

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render area lights" * doctest::skip(!gpuTests()));

TEST_CASE("an area light lights a plane as the integral of the plane's BRDF over the light's surface") {
    // The truth of each case, computed once for every device.
    static double truth[kShapeCount][kPlacementCount][kPlaneCount];
    Vec toEye = eyeDirection();
    for (uint32_t s = 0; s < kShapeCount; ++s) {
        for (uint32_t p = 0; p < kPlacementCount; ++p) {
            Light light = place(s, kPlacements[p]);
            for (uint32_t m = 0; m < kPlaneCount; ++m)
                truth[s][p][m] = integral(light, kPlanes[m], toEye) * double(kLuminance);
        }
    }
    bool printed = false;
    onEachDevice([&](Fixture& f) {
        Ground ground = createGround(f);
        for (Technique technique : techniques(f)) {
            CAPTURE(technique);
            double errors[kShapeCount][kPlacementCount][kPlaneCount] = {};
            for (uint32_t m = 0; m < kPlaneCount; ++m) {
                setPlane(f, ground, kPlanes[m]);
                for (uint32_t s = 0; s < kShapeCount; ++s) {
                    for (uint32_t p = 0; p < kPlacementCount; ++p) {
                        CAPTURE(kShapeNames[s]);
                        CAPTURE(kPlacements[p].name);
                        CAPTURE(kPlanes[m].name);
                        setLight(f, ground, descOf(place(s, kPlacements[p]), kLuminance));
                        double value = drawn(f, ground, technique);
                        double expected = truth[s][p][m];
                        double error = (value - expected) / (expected > kFloor ? expected : kFloor);
                        CAPTURE(value);
                        CAPTURE(expected);
                        CHECK(prF64Abs(error) <= kPlacements[p].tolerance);
                        errors[s][p][m] = error;
                    }
                }
            }
            if (!printed) {
                printed = true;
                print("area lights: the error against the integral in percent, by shape, placement and plane\n");
                for (uint32_t s = 0; s < kShapeCount; ++s) {
                    for (uint32_t p = 0; p < kPlacementCount; ++p) {
                        print("  {} / {}:", kShapeNames[s], kPlacements[p].name);
                        for (uint32_t m = 0; m < kPlaneCount; ++m)
                            print("  {} {}", kPlanes[m].name, float(errors[s][p][m] * 100));
                        print("\n");
                    }
                }
            }
        }
    });
}

TEST_CASE("a small, far area light lights a plane as the punctual light of its intensity") {
    // A rectangle of 0.1 by 0.1, 20 away, facing the origin, has an intensity toward the origin of its luminance times
    // its area. A sphere's is its luminance times the area of its outline. The light lies where the eye's mirror image
    // does, at the peak of each GGX lobe. There a small light reads the fitted cosine at its peak, which lies 4% below
    // the GGX lobe of roughness 0.1 and within 1% of the others.
    constexpr double kConverged = 0.05;
    Vec center = toward(45, 90) * 20;
    Light rect{};
    rect.kind = PrRenderLightKind_Rect;
    rect.center = center;
    facing(center, 0, 0.05, 0.05, rect.axes, &rect.direction);
    Light sphere{};
    sphere.kind = PrRenderLightKind_Sphere;
    sphere.center = center;
    sphere.radius = 0.05;
    float luminance = 4000;
    float rectIntensity = luminance * 0.1f * 0.1f;
    float sphereIntensity = luminance * float(kPi) * 0.05f * 0.05f;
    onEachDevice([&](Fixture& f) {
        Ground ground = createGround(f);
        for (Technique technique : techniques(f)) {
            CAPTURE(technique);
            for (const Plane& plane : kPlanes) {
                CAPTURE(plane.name);
                setPlane(f, ground, plane);
                PrRenderLightDesc point = prRenderLightDescDefault();
                point.kind = PrRenderLightKind_Point;
                point.position = single(center);
                point.intensity = rectIntensity;
                setLight(f, ground, point);
                double punctual = drawn(f, ground, technique);
                setLight(f, ground, descOf(rect, luminance));
                CHECK(drawn(f, ground, technique) == doctest::Approx(punctual).epsilon(kConverged));
                point.intensity = sphereIntensity;
                setLight(f, ground, point);
                punctual = drawn(f, ground, technique);
                setLight(f, ground, descOf(sphere, luminance));
                CHECK(drawn(f, ground, technique) == doctest::Approx(punctual).epsilon(kConverged));
            }
        }
    });
}

TEST_CASE("a meter reads the illuminance that an area light gives the plane that faces it") {
    // Each shape overhead, which lights the plane under it most. The integral of a white Lambertian plane's BRDF is the
    // illuminance over pi.
    Plane white{"diffuse", true, 1, 1};
    Vec toEye = eyeDirection();
    onEachDevice([&](Fixture& f) {
        for (uint32_t s = 0; s < kShapeCount; ++s) {
            CAPTURE(kShapeNames[s]);
            Light light = place(s, kPlacements[2]);
            PrRenderLightDesc desc = descOf(light, kLuminance);
            double expected = integral(light, white, toEye) * kPi * double(kLuminance);
            double read = double(prRenderIlluminance(f.render, &desc, 1, nullptr, {0, 0, 0}));
            // The meter integrates a disk and a sphere as polygons of 32 corners of the same area, and a cylinder as
            // the shaders do.
            CHECK(read == doctest::Approx(expected).epsilon(s == 3 ? 0.06 : 0.005));
        }
    });
}

TEST_SUITE_END();

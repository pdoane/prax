// The tests of traced shadows of the lights of an area (pr/render_ray_shadows.h) and of motion
// (pr/render_reproject.slang) against what is true: the closed form of a camera's and an instance's motion, a
// brute-force integral of the light that reaches each point past a blocker, computed here, and the path tracer's
// converged image. They live beside the path tracer, which is their reference.
//
// A shadow's error is measured in the units of the ratio: the difference of a pixel's irradiance from the truth over
// the irradiance that the light gives the point without a shadow. Pixels are classed by the truth's ratio: lit above
// 0.98, umbra below 0.02, and penumbra between.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_select.h"
#include "pr/print.h"
#include "pr/render.h"
#include "pr/render_pathtrace.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/render_view.h"
#include "pr/render_visbuffer.h"

#include "tools/suite/render/tests/render_check.h"

#include "tools/harness/test.h"

using namespace harness;
using namespace pr;

namespace {

constexpr double kShadowPi = 3.14159265358979323846;

// The view of the tests: the camera of frontView, whose square of side 2 about the origin in the plane z = 0 fills a
// view of 128 by 128 pixels.
constexpr PrUVec2 kShadowExtent{128, 128};

// The frames that a test draws before it reads a converged shadow: four times the denoiser's longest history.
constexpr uint32_t kConvergeFrames = 128;

// A box that blocks the light: its center and its half extents.
struct Blocker {
    PrVec3 center;
    PrVec3 half;
};

// A light of an area of the tests, which faces down, toward -z: a rectangle or a disk of the half-axes `x` and `y`, or
// a sphere of `radius`, about `center`.
struct ShadowLight {
    PrRenderLightKind kind;
    PrVec3 center;
    PrVec3 x;
    PrVec3 y;
    float radius;
};

// A fixture whose renderer keeps a ray scene: a white Lambertian plane at z = 0 and a blocker over it, a path tracer
// and a view.
struct ShadowWorld {
    GpuFixture f;
    PrRenderPathtrace* pathtrace = nullptr;
    PrRenderView* view = nullptr;
    PrRenderRayScene* rays = nullptr;
    PrRenderScene scene{};
    PrRenderMesh quad{};
    PrRenderMaterial white{};
    PrRenderInstance blocker[6]{};
    PrAffine3 blockerWorld[6]{};

    ShadowWorld(const TestDevice& device, PrRenderRayTracing tracing) : f(device, {}, {}, tracing) {
        REQUIRE(prRenderPathtraceCreate(f.render, nullptr, &pathtrace) == PrStatus_Ok);
        view = prRenderViewCreate(f.render);
        scene = prRenderSceneCreate(f.render);
        REQUIRE(prRenderRaySceneCreate(f.render, scene, &rays) == PrStatus_Ok);
        quad = createQuad(f);
        PrRenderKhronosPbrMaterial lambert = prRenderKhronosPbrMaterialDefault();
        lambert.metallic = 0;
        lambert.roughness = 1;
        lambert.specular = 0;
        white = createGltf(f, lambert);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        addInstance(update, quad, white, placed({0, 0, 0}, {3, 3, 1}));
        prRenderUpdateCommit(update);
    }

    ~ShadowWorld() {
        prGpuDeviceWaitIdle(f.device);
        prRenderRaySceneDestroy(rays);
        prRenderViewDestroy(view);
        prRenderPathtraceDestroy(pathtrace);
    }

    // Adds the blocker's six faces, each a quad that faces out.
    void addBlocker(const Blocker& box) {
        struct Face {
            PrVec3 normal;
            PrVec3 tangent;
        };
        const Face faces[6] = {
            {{0, 0, 1}, {1, 0, 0}}, {{0, 0, -1}, {-1, 0, 0}}, {{1, 0, 0}, {0, 0, -1}},
            {{-1, 0, 0}, {0, 0, 1}}, {{0, 1, 0}, {1, 0, 0}}, {{0, -1, 0}, {1, 0, 0}},
        };
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        for (uint32_t i = 0; i < 6; ++i) {
            const Face& face = faces[i];
            PrVec3 b = prVec3Cross(face.normal, face.tangent);
            PrVec3 h = box.half;
            float along = prF32Abs(face.normal.x) * h.x + prF32Abs(face.normal.y) * h.y + prF32Abs(face.normal.z) * h.z;
            PrVec3 c = box.center + face.normal * along;
            float th = prF32Abs(face.tangent.x) * h.x + prF32Abs(face.tangent.y) * h.y + prF32Abs(face.tangent.z) * h.z;
            float bh = prF32Abs(b.x) * h.x + prF32Abs(b.y) * h.y + prF32Abs(b.z) * h.z;
            blockerWorld[i] = PrAffine3{
                {
                    {face.tangent.x * th, b.x * bh, face.normal.x, c.x},
                    {face.tangent.y * th, b.y * bh, face.normal.y, c.y},
                    {face.tangent.z * th, b.z * bh, face.normal.z, c.z},
                },
            };
            blocker[i] = addInstance(update, quad, white, blockerWorld[i]);
        }
        prRenderUpdateCommit(update);
    }

    // Moves the blocker by `offset` from where it was added.
    void moveBlocker(PrVec3 offset) {
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        for (uint32_t i = 0; i < 6; ++i) {
            PrAffine3 world = blockerWorld[i];
            world.m[0][3] += offset.x;
            world.m[1][3] += offset.y;
            world.m[2][3] += offset.z;
            prRenderInstanceSetTransform(update, blocker[i], &world);
        }
        prRenderUpdateCommit(update);
    }

    void addLight(const ShadowLight& light) {
        PrRenderLightDesc desc = prRenderLightDescDefault();
        desc.kind = light.kind;
        desc.intensity = 1;
        desc.position = light.center;
        desc.direction = {0, 0, -1};
        desc.axes[0] = light.x;
        desc.axes[1] = light.y;
        desc.radius = light.radius;
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        prRenderLightAdd(update, &desc);
        prRenderUpdateCommit(update);
    }

    // Draws one frame of the view by `technique` with traced shadows, from `camera`, and reads what it shows into
    // `image` if it is not null.
    void drawFrame(Technique technique, const PrCamera& camera, uint8_t show, Image* PR_NULLABLE image) {
        f.frame();
        ViewDesc desc = viewDescDefault(scene);
        desc.camera = camera;
        desc.extent = kShadowExtent;
        desc.technique = technique;
        desc.samples = 1;
        desc.shadows = false;
        desc.areaShadows = true;
        desc.show = show;
        const Fixture::SceneFrame& frame = f.sceneFrame(scene, &desc);
        desc.rays = prRenderRaySceneFrame(rays, f.graph, frame.contents[0]);
        PrRenderViewFrameDesc viewDesc = prRenderViewFrameDescDefault();
        viewDesc.camera = camera;
        viewDesc.extent = kShadowExtent;
        desc.frame = prRenderViewFrame(view, f.graph, &viewDesc);
        ViewTextures textures = f.addView(desc);
        REQUIRE(textures.color.id != 0);
        if (image != nullptr)
            f.addRead(textures.color, image);
        f.record();
    }

    // Draws `frames` frames of a still view, and returns the last.
    Image converge(Technique technique, const PrCamera& camera, uint32_t frames, uint8_t show = 0) {
        prRenderViewReset(view);
        Image image;
        for (uint32_t i = 0; i < frames; ++i)
            drawFrame(technique, camera, show, i + 1 == frames ? &image : nullptr);
        return image;
    }

    // Returns the path tracer's image of the view with `samples` samples of each pixel.
    Image trace(const PrCamera& camera, uint32_t samples) {
        PrRenderView* traced = prRenderViewCreate(f.render);
        Image image;
        for (uint32_t done = 0; done < samples;) {
            f.frame();
            ViewDesc desc = viewDescDefault(scene);
            const Fixture::SceneFrame& frame = f.sceneFrame(scene, &desc);
            PrRenderViewFrameDesc viewDesc = prRenderViewFrameDescDefault();
            viewDesc.camera = camera;
            viewDesc.extent = kShadowExtent;
            PrRenderPathtraceViewDesc tracedView = prRenderPathtraceViewDescDefault();
            tracedView.frame = prRenderViewFrame(traced, f.graph, &viewDesc);
            tracedView.samples = samples - done < 64 ? samples - done : 64;
            PrRenderPathtraceDesc desc2 = prRenderPathtraceDescDefault();
            desc2.rays = prRenderRaySceneFrame(rays, f.graph, frame.contents[0]);
            desc2.lights = scene;
            desc2.environment = frame.environment;
            desc2.views = &tracedView;
            desc2.viewCount = 1;
            PrRenderPathtraceViewResult result{};
            prRenderPathtraceAdd(pathtrace, f.graph, &desc2, &result);
            done += tracedView.samples;
            if (done >= samples)
                f.addRead(result.color, &image);
            f.record();
        }
        prGpuDeviceWaitIdle(f.device);
        prRenderViewDestroy(traced);
        return image;
    }
};

// The camera of the tests, moved across by `offset`.
PrCamera shadowCamera(PrVec3 offset = {0, 0, 0}) {
    PrVec3 eye{offset.x, offset.y, kCameraDistance + offset.z};
    return prCameraLookAt(eye, eye - PrVec3{0, 0, 1}, prCameraPerspective(2 * prF32Atan(1 / kCameraDistance), 1, 0.1f));
}

// Returns the point of the plane z = 0 that the pixel (x, y) shows at its center from the unmoved camera.
PrVec3 shadowPlanePoint(double x, double y) {
    return {float((x + 0.5) / kShadowExtent.x * 2 - 1), float(1 - (y + 0.5) / kShadowExtent.y * 2), 0};
}

// Returns the place in the view of a point of the world, seen by `camera`, in pixels.
PrVec2 shadowPixelOf(const PrCamera& camera, PrVec3 point) {
    PrMatrix4 m = prMatrix4Concat(&camera.view, &camera.projection);
    float clip[4];
    for (uint32_t row = 0; row < 4; ++row)
        clip[row] = m.m[row][0] * point.x + m.m[row][1] * point.y + m.m[row][2] * point.z + m.m[row][3];
    return PrVec2{
        (clip[0] / clip[3] * 0.5f + 0.5f) * float(kShadowExtent.x),
        (0.5f - clip[1] / clip[3] * 0.5f) * float(kShadowExtent.y),
    };
}

// Returns true if the segment from `a` to `b` passes through the box, by the slabs of its axes.
bool segmentHitsBox(PrVec3 a, PrVec3 b, const Blocker& box) {
    double t0 = 0;
    double t1 = 1;
    const float from[3] = {a.x, a.y, a.z};
    const float to[3] = {b.x, b.y, b.z};
    const float center[3] = {box.center.x, box.center.y, box.center.z};
    const float half[3] = {box.half.x, box.half.y, box.half.z};
    for (uint32_t axis = 0; axis < 3; ++axis) {
        double d = double(to[axis]) - double(from[axis]);
        double low = double(center[axis] - half[axis]) - double(from[axis]);
        double high = double(center[axis] + half[axis]) - double(from[axis]);
        if (prF64Abs(d) < 1e-12) {
            if (low > 0 || high < 0)
                return false;
            continue;
        }
        double ta = low / d;
        double tb = high / d;
        if (ta > tb) {
            double swap = ta;
            ta = tb;
            tb = swap;
        }
        t0 = ta > t0 ? ta : t0;
        t1 = tb < t1 ? tb : t1;
        if (t0 > t1)
            return false;
    }
    return true;
}

// The irradiance that a light of luminance 1 gives a point of the plane, with and without the blocker's shadow.
struct Irradiance {
    double shadowed;
    double open;
};

// Returns the irradiance at `p`, a point of the plane z = 0 whose normal is +z, by an integral over the light's surface
// on a fine grid, each element tested against the blocker.
Irradiance bruteIrradiance(PrVec3 p, const ShadowLight& light, const Blocker& box) {
    constexpr uint32_t kSteps = 160;
    Irradiance sum{};
    auto add = [&](PrVec3 q, PrVec3 normal, double area) {
        PrVec3 d = q - p;
        double r2 = double(prVec3Dot(d, d));
        double r = prF64Sqrt(r2);
        double cosSurface = double(d.z) / r;
        double cosLight = -double(prVec3Dot(normal, d)) / r;
        if (cosSurface <= 0 || cosLight <= 0)
            return;
        double e = cosSurface * cosLight / r2 * area;
        sum.open += e;
        if (!segmentHitsBox(p, q, box))
            sum.shadowed += e;
    };
    if (light.kind == PrRenderLightKind_Sphere) {
        // The sphere's surface by its polar angle and its turn, each element facing out.
        double r = double(light.radius);
        for (uint32_t i = 0; i < kSteps; ++i) {
            double theta = (i + 0.5) / kSteps * kShadowPi;
            for (uint32_t j = 0; j < 2 * kSteps; ++j) {
                double phi = (j + 0.5) / (2 * kSteps) * 2 * kShadowPi;
                PrVec3 n{
                    float(prF64Sin(theta) * prF64Cos(phi)), float(prF64Sin(theta) * prF64Sin(phi)),
                    float(prF64Cos(theta)),
                };
                double area = r * r * prF64Sin(theta) * (kShadowPi / kSteps) * (kShadowPi / kSteps);
                add(light.center + n * light.radius, n, area);
            }
        }
        return sum;
    }
    PrVec3 across = prVec3Cross(light.x, light.y);
    double element = double(prVec3Length(across)) * 4.0 / (double(kSteps) * kSteps);
    for (uint32_t i = 0; i < kSteps; ++i) {
        for (uint32_t j = 0; j < kSteps; ++j) {
            double u = (i + 0.5) / kSteps * 2 - 1;
            double v = (j + 0.5) / kSteps * 2 - 1;
            if (light.kind == PrRenderLightKind_Disk && u * u + v * v > 1)
                continue;
            add(light.center + light.x * float(u) + light.y * float(v), {0, 0, -1}, element);
        }
    }
    return sum;
}

// The errors of a region of pixels, in the units of the ratio: their mean and the worst.
struct RegionError {
    double sum;
    double worst;
    uint32_t count;
};

// The regions of a shadow, by the truth's ratio.
enum {
    ShadowRegion_Lit,
    ShadowRegion_Penumbra,
    ShadowRegion_Umbra,
    ShadowRegion_Count,
};
typedef uint32_t ShadowRegion;

const char* const kRegionNames[ShadowRegion_Count] = {"lit", "penumbra", "umbra"};

// The errors of an image of the plane's irradiance against the truth, by region.
struct ShadowErrors {
    RegionError regions[ShadowRegion_Count];

    double mean(uint32_t region) const {
        return regions[region].count != 0 ? regions[region].sum / regions[region].count : 0;
    }
};

// The truth of each pixel of the view: whether it shows the plane, and its irradiance.
struct ShadowTruth {
    Array<Irradiance> pixels;
    Array<bool> plane;
    double brightest = 0;
};

ShadowTruth computeTruth(const ShadowLight& light, const Blocker& box) {
    ShadowTruth truth;
    uint32_t count = kShadowExtent.x * kShadowExtent.y;
    truth.pixels.resize(count);
    truth.plane.resize(count);
    PrVec3 eye{0, 0, kCameraDistance};
    for (uint32_t y = 0; y < kShadowExtent.y; ++y) {
        for (uint32_t x = 0; x < kShadowExtent.x; ++x) {
            PrVec3 p = shadowPlanePoint(x, y);
            uint32_t i = y * kShadowExtent.x + x;
            // A pixel shows the plane where its ray meets neither the blocker nor a sphere's light, with a pixel's
            // margin so that no edge of either is counted.
            bool shows = true;
            for (int dy = -1; dy <= 1 && shows; ++dy) {
                for (int dx = -1; dx <= 1 && shows; ++dx) {
                    PrVec3 q = shadowPlanePoint(double(x) + dx, double(y) + dy);
                    if (segmentHitsBox(eye, q, box))
                        shows = false;
                    if (light.kind == PrRenderLightKind_Sphere) {
                        PrVec3 d = prVec3Normalize(q - eye);
                        PrVec3 o = light.center - eye;
                        float along = prVec3Dot(o, d);
                        if (prVec3Length(o - d * along) < light.radius * 1.1f)
                            shows = false;
                    }
                }
            }
            truth.plane[i] = shows;
            truth.pixels[i] = bruteIrradiance(p, light, box);
            if (truth.pixels[i].open > truth.brightest)
                truth.brightest = truth.pixels[i].open;
        }
    }
    return truth;
}

// Returns the truth of a light and a blocker, which the checks compare every device's and every tracing's images with.
// Each is computed once, by brute force on the CPU, and kept for the run.
const ShadowTruth& truthOf(const ShadowLight& light, const Blocker& box) {
    struct Known {
        ShadowLight light;
        Blocker box;
        ShadowTruth truth;
    };
    static Array<Known> known;
    auto same = [](PrVec3 a, PrVec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    for (const Known& k : known) {
        if (k.light.kind == light.kind && same(k.light.center, light.center) && same(k.light.x, light.x) &&
                same(k.light.y, light.y) && k.light.radius == light.radius && same(k.box.center, box.center) &&
                same(k.box.half, box.half))
            return k.truth;
    }
    known.push(Known{light, box, computeTruth(light, box)});
    return known[known.count() - 1].truth;
}

// Returns the errors of an image of a white Lambertian plane, whose radiance is its irradiance over pi, against the
// truth, over the pixels that show the plane and that the light gives a tenth of its brightest irradiance or more.
ShadowErrors errorsOf(const Image& image, const ShadowTruth& truth) {
    ShadowErrors errors{};
    for (uint32_t i = 0; i < truth.pixels.count(); ++i) {
        const Irradiance& e = truth.pixels[i];
        if (!truth.plane[i] || e.open < truth.brightest * 0.1)
            continue;
        double ratio = e.shadowed / e.open;
        uint32_t region = ratio > 0.98 ? ShadowRegion_Lit : ratio < 0.02 ? ShadowRegion_Umbra : ShadowRegion_Penumbra;
        double drawn = double(image.texels[i * 4]) * kShadowPi;
        double error = prF64Abs(drawn - e.shadowed) / e.open;
        RegionError& r = errors.regions[region];
        r.sum += error;
        r.worst = error > r.worst ? error : r.worst;
        ++r.count;
    }
    return errors;
}

// Prints a row of the table of errors.
void report(PrStringView what, PrStringView light, const ShadowErrors& errors) {
    for (uint32_t region = 0; region < ShadowRegion_Count; ++region) {
        print("render shadows: {} {} {}: mean {} worst {} of {} pixels\n", what, light, kRegionNames[region],
            errors.mean(region), errors.regions[region].worst, errors.regions[region].count);
    }
}

// Runs `test` on a world of each device with bindless, by the device's ray queries where it has them and by the scene
// in buffers.
template <typename Test>
void onEachShadowWorld(Test test) {
    for (const TestDevice& device : testDevices()) {
        if ((prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        const PrRenderRayTracing tracings[] = {PrRenderRayTracing_Auto, PrRenderRayTracing_Software};
        for (PrRenderRayTracing tracing : tracings) {
            CAPTURE(tracing);
            ShadowWorld w(device, tracing);
            test(w, backend, tracing);
        }
        CHECK(validationErrors(device) == errors);
    }
}

// Returns the length of a vector of the plane.
double length2d(PrVec2 v) {
    return prF64Sqrt(double(v.x) * double(v.x) + double(v.y) * double(v.y));
}

// The motion that the visibility buffer shows: x and y about one half, at 1/32 for each pixel.
PrVec2 shownMotion(const Image& image, uint32_t x, uint32_t y) {
    const float* texel = &image.texels[(y * image.extent.x + x) * 4];
    return PrVec2{(texel[0] - 0.5f) * 32, (texel[1] - 0.5f) * 32};
}

const Blocker kBlocker{{0, 0, 0.3f}, {0.2f, 0.15f, 0.05f}};

const ShadowLight kLights[] = {
    {PrRenderLightKind_Rect, {0.1f, 0.05f, 0.8f}, {0.4f, 0, 0}, {0, 0.25f, 0}, 0},
    {PrRenderLightKind_Disk, {-0.1f, 0.1f, 0.9f}, {0.3f, 0, 0}, {0, 0.3f, 0}, 0},
    {PrRenderLightKind_Sphere, {0.15f, -0.1f, 0.9f}, {}, {}, 0.2f},
};

const char* const kLightNames[] = {"rect", "disk", "sphere"};

} // namespace

TEST_SUITE_BEGIN("render_pathtrace");

// The camera moves across a still plane, and a box moves over it. A pixel's motion is where its point was in the frame
// before less where it is, which the closed form of the projection gives: for the plane, the camera's step, and for the
// box, the box's step too. Where the camera's step uncovers the plane behind the box, the denoiser's history does not
// continue the pixel.
TEST_CASE("motion and disocclusion follow the closed form of a moving camera and box") {
    onEachShadowWorld([](ShadowWorld& w, PrStringView, PrRenderRayTracing tracing) {
        if (tracing != PrRenderRayTracing_Auto)
            return;
        w.addLight(kLights[0]);
        w.addBlocker(kBlocker);
        PrVec3 step{0.05f, -0.03f, 0};
        PrVec3 boxStep{-0.04f, 0.02f, 0};
        PrCamera before = shadowCamera();
        PrCamera after = shadowCamera(step);
        prRenderViewReset(w.view);
        for (uint32_t i = 0; i < 4; ++i)
            w.drawFrame(Technique_Visbuffer, before, 0, nullptr);
        w.moveBlocker(boxStep);
        Image motion;
        w.drawFrame(Technique_Visbuffer, after, PrRenderVisbufferShow_Motion, &motion);
        REQUIRE(motion.texels.count() != 0);
        double worstPlane = 0;
        double worstBox = 0;
        uint32_t planeCount = 0;
        uint32_t boxCount = 0;
        PrVec3 topBefore = kBlocker.center + PrVec3{0, 0, kBlocker.half.z};
        for (uint32_t y = 2; y + 2 < kShadowExtent.y; ++y) {
            for (uint32_t x = 2; x + 2 < kShadowExtent.x; ++x) {
                PrVec2 shown = shownMotion(motion, x, y);
                // The pixel's center, as the moved camera sees it, on the plane or on the box's top.
                PrVec2 center{float(x) + 0.5f, float(y) + 0.5f};
                PrCameraRay ray{};
                prCameraRayAt(&after, center, PrVec2{float(kShadowExtent.x), float(kShadowExtent.y)}, &ray);
                float tTop = (topBefore.z - ray.origin.z) / ray.direction.z;
                PrVec3 onTop = ray.origin + ray.direction * tTop;
                PrVec3 boxNow = kBlocker.center + boxStep;
                bool top = prF32Abs(onTop.x - boxNow.x) < kBlocker.half.x - 0.02f &&
                    prF32Abs(onTop.y - boxNow.y) < kBlocker.half.y - 0.02f;
                float tPlane = -ray.origin.z / ray.direction.z;
                PrVec3 onPlane = ray.origin + ray.direction * tPlane;
                bool nearBox = prF32Abs(onPlane.x - boxNow.x) < kBlocker.half.x + 0.15f &&
                    prF32Abs(onPlane.y - boxNow.y) < kBlocker.half.y + 0.15f;
                if (top) {
                    PrVec2 expected = shadowPixelOf(before, onTop - boxStep) - shadowPixelOf(after, onTop);
                    double error = length2d(shown - expected);
                    worstBox = error > worstBox ? error : worstBox;
                    ++boxCount;
                } else if (!nearBox) {
                    PrVec2 expected = shadowPixelOf(before, onPlane) - shadowPixelOf(after, onPlane);
                    double error = length2d(shown - expected);
                    worstPlane = error > worstPlane ? error : worstPlane;
                    ++planeCount;
                }
            }
        }
        print("render shadows: motion: plane worst {} px of {}, box worst {} px of {}\n", worstPlane, planeCount,
            worstBox, boxCount);
        CHECK(planeCount > 1000);
        CHECK(boxCount > 50);
        // The view shows the motion in half floats at 1/32 for each pixel: 2^-11 of 16 pixels rounds by 0.008.
        CHECK(worstPlane < 0.02);
        CHECK(worstBox < 0.02);

        // The camera moves to one side of the box and then to the other, and the box stays. The plane that the box hid
        // from the camera before, and that the camera sees now, has no history; the plane far from the box keeps its
        // history.
        PrVec3 aside{0.5f, 0, 0};
        w.drawFrame(Technique_Visbuffer, shadowCamera(aside), 0, nullptr);
        PrCamera previous = shadowCamera(aside);
        PrCamera next = shadowCamera(PrVec3{-0.3f, 0, 0});
        Image disocclusion;
        w.drawFrame(Technique_Visbuffer, next, PrRenderVisbufferShow_Disocclusion, &disocclusion);
        uint32_t uncovered = 0;
        uint32_t uncoveredRed = 0;
        uint32_t kept = 0;
        uint32_t keptRed = 0;
        PrVec3 boxNow = kBlocker.center + boxStep;
        PrVec3 eyeBefore{aside.x, aside.y, kCameraDistance};
        for (uint32_t y = 6; y + 6 < kShadowExtent.y; ++y) {
            for (uint32_t x = 6; x + 6 < kShadowExtent.x; ++x) {
                PrCameraRay ray{};
                prCameraRayAt(&next, {float(x) + 0.5f, float(y) + 0.5f},
                    PrVec2{float(kShadowExtent.x), float(kShadowExtent.y)}, &ray);
                PrVec3 onPlane = ray.origin + ray.direction * (-ray.origin.z / ray.direction.z);
                if (segmentHitsBox(ray.origin, onPlane, Blocker{boxNow, kBlocker.half + PrVec3{0.02f, 0.02f, 0}}))
                    continue;
                // A point that the frame before did not show has no history.
                PrVec2 was = shadowPixelOf(previous, onPlane);
                if (was.x < 2 || was.y < 2 || was.x > float(kShadowExtent.x) - 2 || was.y > float(kShadowExtent.y) - 2)
                    continue;
                // Hidden before, with a margin of a pixel's width on the plane, or open before by the same margin.
                bool hidden = segmentHitsBox(eyeBefore, onPlane, Blocker{boxNow, kBlocker.half - PrVec3{0.02f, 0.02f, 0}});
                bool open = !segmentHitsBox(eyeBefore, onPlane, Blocker{boxNow, kBlocker.half + PrVec3{0.03f, 0.03f, 0}});
                bool red = disocclusion.texels[(y * disocclusion.extent.x + x) * 4] > 0.5f;
                if (hidden) {
                    ++uncovered;
                    uncoveredRed += red ? 1 : 0;
                } else if (open) {
                    ++kept;
                    keptRed += red ? 1 : 0;
                }
            }
        }
        print("render shadows: disocclusion: {} of {} uncovered pixels, {} of {} kept pixels\n", uncoveredRed,
            uncovered, keptRed, kept);
        CHECK(uncovered > 10);
        CHECK(uncoveredRed == uncovered);
        CHECK(keptRed == 0);
    });
}

// A rectangle, a disk and a sphere light a white Lambertian plane past a box. Each renderer's converged shadow, and the
// path tracer's, are compared with the brute-force integral, by region. The traced shadows of the two paths of rays
// agree within the Monte Carlo error of the denoised estimate.
TEST_CASE("traced shadows of a rectangle, a disk and a sphere converge to the integral and to the path tracer") {
    Array<Image> hardware;
    onEachShadowWorld([&](ShadowWorld& w, PrStringView backend, PrRenderRayTracing tracing) {
        for (uint32_t l = 0; l < 3; ++l) {
            const ShadowLight& light = kLights[l];
            CAPTURE(kLightNames[l]);
            ShadowWorld* world = &w;
            // Each light lights a scene of its own.
            if (l != 0) {
                world->scene = prRenderSceneCreate(world->f.render);
                prRenderRaySceneDestroy(world->rays);
                REQUIRE(prRenderRaySceneCreate(world->f.render, world->scene, &world->rays) == PrStatus_Ok);
                PrRenderUpdate* update = prRenderUpdateBegin(world->f.render, world->scene);
                addInstance(update, world->quad, world->white, placed({0, 0, 0}, {3, 3, 1}));
                prRenderUpdateCommit(update);
            }
            world->addLight(light);
            world->addBlocker(kBlocker);
            const ShadowTruth& truth = truthOf(light, kBlocker);
            PrCamera camera = shadowCamera();
            Image visbuffer = world->converge(Technique_Visbuffer, camera, kConvergeFrames);
            Image gbuffer = world->converge(Technique_Gbuffer, camera, kConvergeFrames);
            ShadowErrors v = errorsOf(visbuffer, truth);
            ShadowErrors g = errorsOf(gbuffer, truth);
            String tag(backend);
            tag.append(tracing == PrRenderRayTracing_Software ? " software" : " auto");
            report(String(tag).append(" visbuffer").view(), kLightNames[l], v);
            report(String(tag).append(" deferred").view(), kLightNames[l], g);
            if (tracing == PrRenderRayTracing_Auto) {
                Image traced = world->trace(camera, 1024);
                ShadowErrors p = errorsOf(traced, truth);
                report(String(tag).append(" pathtrace").view(), kLightNames[l], p);
                // The path tracer is the reference. Its error against the integral is its Monte Carlo error, and the
                // rasterizers' denoised shadows are within that of it in each region, and a margin.
                CHECK(p.mean(ShadowRegion_Lit) < 0.02);
                CHECK(p.mean(ShadowRegion_Penumbra) < 0.06);
                CHECK(p.mean(ShadowRegion_Umbra) < 0.1);
                for (uint32_t region = 0; region < ShadowRegion_Count; ++region) {
                    CAPTURE(kRegionNames[region]);
                    CHECK(v.mean(region) <= p.mean(region) + 0.02);
                    CHECK(g.mean(region) <= p.mean(region) + 0.02);
                }
                // The rasterizers against the path tracer's image.
                double sum = 0;
                double worst = 0;
                uint32_t count = 0;
                for (uint32_t i = 0; i < truth.pixels.count(); ++i) {
                    if (!truth.plane[i] || truth.pixels[i].open < truth.brightest * 0.1)
                        continue;
                    double d = prF64Abs(double(visbuffer.texels[i * 4]) - double(traced.texels[i * 4])) * kShadowPi /
                        truth.pixels[i].open;
                    sum += d;
                    worst = d > worst ? d : worst;
                    ++count;
                }
                print("render shadows: {} visbuffer against the path tracer {}: mean {} worst {}\n", tag,
                    kLightNames[l], sum / count, worst);
                CHECK(sum / count < 0.05);
                hardware.push(visbuffer);
            } else if (hardware.count() > l) {
                // The two paths of rays meet the same triangles, so their denoised images agree closely.
                double sum = 0;
                uint32_t count = 0;
                const Image& other = hardware[hardware.count() - 3 + l];
                for (uint32_t i = 0; i < truth.pixels.count(); ++i) {
                    if (!truth.plane[i] || truth.pixels[i].open < truth.brightest * 0.1)
                        continue;
                    sum += prF64Abs(double(visbuffer.texels[i * 4]) - double(other.texels[i * 4])) * kShadowPi /
                        truth.pixels[i].open;
                    ++count;
                }
                print("render shadows: {} visbuffer against ray queries {}: mean {}\n", tag, kLightNames[l], sum / count);
                CHECK(sum / count < 0.01);
            }
            // Against the integral: where the light is whole, the ratio is exactly 1, and the error is the analytic
            // light's. In a penumbra the filter blurs within its footprint.
            CHECK(v.mean(ShadowRegion_Lit) < 0.005);
            CHECK(g.mean(ShadowRegion_Lit) < 0.005);
            CHECK(v.mean(ShadowRegion_Penumbra) < 0.06);
            CHECK(g.mean(ShadowRegion_Penumbra) < 0.06);
            CHECK(v.regions[ShadowRegion_Penumbra].count > 1000);
        }
    });
}

// With nothing moving, the denoised shadow converges: its change from one frame to the next falls below a bound. After
// the blocker moves, the frames until the shadow is within a bound of the new truth are the denoiser's lag.
TEST_CASE("a still shadow settles, and a moved blocker's shadow follows within a few frames") {
    onEachShadowWorld([](ShadowWorld& w, PrStringView backend, PrRenderRayTracing tracing) {
        if (tracing != PrRenderRayTracing_Auto)
            return;
        w.addLight(kLights[0]);
        w.addBlocker(kBlocker);
        PrCamera camera = shadowCamera();
        prRenderViewReset(w.view);
        Image last;
        Image current;
        double change = 0;
        for (uint32_t i = 0; i < kConvergeFrames; ++i) {
            Image* read = i + 2 >= kConvergeFrames ? (i + 2 == kConvergeFrames ? &last : &current) : nullptr;
            w.drawFrame(Technique_Visbuffer, camera, PrRenderVisbufferShow_ShadowRatio, read);
        }
        for (uint32_t i = 0; i < kShadowExtent.x * kShadowExtent.y; ++i)
            change += prF64Abs(double(current.texels[i * 4]) - double(last.texels[i * 4]));
        change /= kShadowExtent.x * kShadowExtent.y;
        print("render shadows: {}: mean change of the ratio between two settled frames {}\n", backend, change);
        CHECK(change < 0.005);

        // The blocker moves by a third of its width, and the shadow follows.
        PrVec3 offset{0.15f, 0, 0};
        w.moveBlocker(offset);
        const ShadowTruth& truth = truthOf(kLights[0], Blocker{kBlocker.center + offset, kBlocker.half});
        uint32_t lag = 0;
        for (uint32_t frame = 1; frame <= 64; ++frame) {
            Image image;
            w.drawFrame(Technique_Visbuffer, camera, 0, &image);
            ShadowErrors errors = errorsOf(image, truth);
            double mean = (errors.regions[ShadowRegion_Lit].sum + errors.regions[ShadowRegion_Umbra].sum +
                errors.regions[ShadowRegion_Penumbra].sum) / (errors.regions[ShadowRegion_Lit].count +
                    errors.regions[ShadowRegion_Umbra].count + errors.regions[ShadowRegion_Penumbra].count);
            if (mean < 0.02) {
                lag = frame;
                break;
            }
        }
        print("render shadows: {}: frames until a moved blocker's shadow is within 0.02: {}\n", backend, lag);
        CHECK(lag != 0);
        CHECK(lag <= 32);
    });
}

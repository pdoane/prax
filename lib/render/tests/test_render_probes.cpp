// The tests of probe volumes (pr/render_probes.h) on each device with bindless: scenes of quads of the tests' matte
// model (test_render_materials.slang), whose light has a closed form, lit through a volume and measured on a surface
// that the volume's rays do not see.
//
// - In an even environment with nothing in the way, a probe holds the environment's radiance.
// - Inside a closed box of walls that emit Le and reflect a share rho of what arrives, the radiance converges to the
//   furnace value Le / (1 - rho): each bounce adds rho times the last, and the sum of the series is that.
// - A white wall lit by a directional light of irradiance E sends a facing point the irradiance E F, where F is the
//   form factor from the point to the wall.
// - A thin wall between a lit cell and a dark one leaks little light into the dark one, less with the depth test.
// - With static content the probes converge and then stay within a bound. After a light goes out, each update keeps
//   the hysteresis's part of the irradiance.
// - The device's ray queries and the scene in buffers give the same probes, and every renderer reads them alike.

#include "pr/array.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_select.h"
#include "pr/print.h"
#include "pr/render.h"
#include "pr/render_mesh_content.h"
#include "pr/render_probes.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/time.h"

#include "render/tests/test_render_materials.h"
#include "render_forward_shaders/TestRenderForwardShaders.h"
#include "render_gbuffer_shaders/TestRenderGbufferShaders.h"
#include "render_shaders/TestRenderProbeShaders.h"
#include "render_shaders/TestRenderShaders.h"
#include "render_visbuffer_shaders/TestRenderVisbufferShaders.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// The visibility bit of what the volume's rays see, and of a sensor: a surface that the rays do not see, which a view
// measures the volume's light on. Neither casts a shadow unless its mask has kPrRenderVisibilityShadow.
constexpr uint32_t kSeen = 0x1;
constexpr uint32_t kSensor = 0x2;

void fillRamp(void* PR_NULLABLE context, PrUVec2 extent, float* texels) {
    (void)context;
    for (uint32_t i = 0; i < extent.x * extent.y * 4; ++i)
        texels[i] = 0.5f;
}

void fillFlat(void* PR_NULLABLE context, PrUVec2 extent, float* texels) {
    (void)context;
    for (uint32_t i = 0; i < extent.x * extent.y * 4; ++i)
        texels[i] = 0.75f;
}

const PrRenderTableSource kTables[] = {
    {.table = kTestRenderTableRamp, .fill = fillRamp},
    {.table = kTestRenderTableFlat, .fill = fillFlat},
};

FrameShaders testShaders() {
    return FrameShaders{testRenderForwardShaders(), testRenderVisbufferShaders(), testRenderGbufferShaders()};
}

// Returns the transform that puts the fixture's quad, a square of side 2 in the plane z = 0 that faces along z, at
// `center`, with its x along `u` times `halfU` and its y along `v` times `halfV`. It faces along u x v.
PrAffine3 wall(PrVec3 center, PrVec3 u, PrVec3 v, float halfU, float halfV) {
    PrVec3 n = prVec3Cross(u, v);
    return PrAffine3{
        {
            {u.x * halfU, v.x * halfV, n.x, center.x},
            {u.y * halfU, v.y * halfV, n.y, center.y},
            {u.z * halfU, v.z * halfV, n.z, center.z},
        },
    };
}

// Creates a material of the matte model.
PrRenderMaterial matte(Fixture& f, float albedo, float emission) {
    TestMatteParameters parameters{
        .albedo = {albedo, albedo, albedo, 1},
        .emission = {emission, emission, emission, 0},
    };
    return createMaterial(f, prRenderMaterialDescDefault(kTestRenderMaterialMatte, &parameters, sizeof(parameters)));
}

// Adds an instance of `mesh` with one material, seen by the views of `visibility`.
PrRenderInstance addSeen(PrRenderUpdate* update, PrRenderMesh mesh, PrRenderMaterial material, const PrAffine3& world,
        uint32_t visibility) {
    PrRenderInstanceDesc desc = prRenderInstanceDescDefault(mesh);
    desc.materials = &material;
    desc.materialCount = 1;
    desc.world = world;
    desc.visibility = visibility;
    return prRenderInstanceAdd(update, &desc);
}

// Adds the six walls of a box from `low` to `high`, each facing inward, of `material`, seen by the volume's rays.
void addBox(PrRenderUpdate* update, PrRenderMesh quad, PrRenderMaterial material, PrVec3 low, PrVec3 high) {
    PrVec3 c{(low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f, (low.z + high.z) * 0.5f};
    PrVec3 h{(high.x - low.x) * 0.5f, (high.y - low.y) * 0.5f, (high.z - low.z) * 0.5f};
    uint32_t seen = kSeen | kPrRenderVisibilityShadow;
    addSeen(update, quad, material, wall({low.x, c.y, c.z}, {0, 1, 0}, {0, 0, 1}, h.y, h.z), seen);
    addSeen(update, quad, material, wall({high.x, c.y, c.z}, {0, 0, 1}, {0, 1, 0}, h.z, h.y), seen);
    addSeen(update, quad, material, wall({c.x, low.y, c.z}, {1, 0, 0}, {0, 0, -1}, h.x, h.z), seen);
    addSeen(update, quad, material, wall({c.x, high.y, c.z}, {1, 0, 0}, {0, 0, 1}, h.x, h.z), seen);
    addSeen(update, quad, material, wall({c.x, c.y, low.z}, {1, 0, 0}, {0, 1, 0}, h.x, h.y), seen);
    addSeen(update, quad, material, wall({c.x, c.y, high.z}, {0, 1, 0}, {1, 0, 0}, h.y, h.x), seen);
}

// A scene with a ray scene and a probe volume, which a test runs frames of.
struct ProbeScene {
    Fixture* f;
    PrRenderScene scene{};
    PrRenderRayScene* rays = nullptr;
    PrRenderProbeVolume* volume = nullptr;

    explicit ProbeScene(Fixture& fixture) : f(&fixture) {
        scene = prRenderSceneCreate(fixture.render);
    }

    ~ProbeScene() {
        prGpuDeviceWaitIdle(f->device);
        prRenderProbeVolumeDestroy(volume);
        prRenderRaySceneDestroy(rays);
        prRenderSceneDestroy(f->render, scene);
    }

    // Creates the ray scene and the volume, once the scene's instances are committed.
    void begin(const PrRenderProbeVolumeDesc& desc, const PrRenderProbeOptions& options) {
        REQUIRE(prRenderRaySceneCreate(f->render, scene, &rays) == PrStatus_Ok);
        REQUIRE(prRenderProbeVolumeCreate(f->render, testRenderProbeShaders(), &desc, &options, &volume) ==
            PrStatus_Ok);
    }

    // Runs a frame that updates the volume, and if `view` is not null, draws it lit by the volume and reads its color.
    void frame(const ViewDesc* PR_NULLABLE view = nullptr, Image* PR_NULLABLE image = nullptr) {
        f->frame();
        const Fixture::SceneFrame& frameOf = f->sceneFrame(scene);
        const PrRenderRayFrame* rayFrame = prRenderRaySceneFrame(rays, f->graph, frameOf.contents[0]);
        PrRenderProbeFrameDesc desc = prRenderProbeFrameDescDefault();
        desc.rays = rayFrame;
        desc.lights = scene;
        desc.environment = frameOf.environment;
        const PrRenderProbeFrame* probes = prRenderProbeVolumeFrame(volume, f->graph, &desc);
        if (view != nullptr) {
            ViewDesc lit = *view;
            lit.probes = probes;
            f->addRead(f->addView(lit).color, image);
        }
        f->record();
    }

    void frames(uint32_t count) {
        for (uint32_t i = 0; i < count; ++i)
            frame();
    }

    // Returns the probes' states, read back.
    Array<PrRenderProbeState> states() {
        PrRenderProbeVolumeInfo info = prRenderProbeVolumeInfo(volume);
        uint64_t size = uint64_t(info.probes) * sizeof(PrRenderProbeState);
        PrGpuBufferDesc readDesc{.size = size, .memory = PrGpuMemory_Readback};
        PrGpuBuffer readback{};
        REQUIRE(prGpuBufferCreate(f->device, &readDesc, &readback) == PrStatus_Ok);
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(f->device, nullptr, &commands));
        prGpuCommandsCopyBuffer(commands, info.states, 0, readback, 0, size);
        gpuSubmitAndWait(commands);
        Array<PrRenderProbeState> out(info.probes);
        prMemCopy(out.data(), prGpuBufferMap(f->device, readback), size_t(size));
        prGpuBufferRelease(f->device, readback);
        return out;
    }

    // Returns the atlas of irradiance, read back.
    Image irradiance() {
        Image image;
        PrGpuCommands* commands = nullptr;
        REQUIRE(prGpuCommandsBegin(f->device, nullptr, &commands));
        prGpuCommandsReadTexture(commands, prRenderProbeVolumeInfo(volume).irradiance, PrGpuAccessFlag_ShaderRead,
            readHalves, &image);
        gpuSubmitAndWait(commands);
        return image;
    }

    // Returns the color of the view's center after a frame that updates the volume.
    float measure(const ViewDesc& view) {
        Image image;
        frame(&view, &image);
        return image.at(view.extent.x / 2, view.extent.y / 2)[1];
    }
};

// Returns a view from `eye` toward `target`, of 33 by 33 pixels across `fov` radians, with one sample, that does not
// shadow.
ViewDesc lookAt(PrRenderScene scene, PrVec3 eye, PrVec3 target, float fov) {
    ViewDesc view = viewDescDefault(scene);
    view.camera = prCameraLookAt(eye, target, prCameraPerspective(fov, 1, 0.01f));
    view.extent = kExtent;
    view.samples = 1;
    return view;
}

// The options of the tests: the relocation and the classification, without the fast convergence or the settling, so
// that a texel's change follows the hysteresis.
PrRenderProbeOptions testOptions(float hysteresis) {
    PrRenderProbeOptions options = prRenderProbeOptionsDefault();
    options.hysteresis = hysteresis;
    options.flags = PrRenderProbeFlag_Relocate | PrRenderProbeFlag_Classify;
    options.mask = kSeen;
    return options;
}

// Returns the form factor from a point to a square of half-side `half` that faces it from `distance` away along the
// point's normal, centered on the normal: four times that of the corner of a rectangle (Howell's catalog of
// configuration factors, C-11), (1 / 2 pi) (X / sqrt(1 + X^2) atan(Y / sqrt(1 + X^2)) + Y / sqrt(1 + Y^2) atan(X /
// sqrt(1 + Y^2))) with X = Y = half / distance.
double squareFormFactor(double half, double distance) {
    double x = half / distance;
    double root = prF64Sqrt(1 + x * x);
    return 4 / (2 * 3.141592653589793) * 2 * (x / root * prF64Atan(x / root));
}

// The devices with bindless, which a volume needs.
template <typename Test>
void onBindlessDevices(PrRenderRayTracing mode, Test test) {
    for (const TestDevice& device : testDevices()) {
        bool bindless = (prGpuDeviceInfo(device.device).features & PrGpuFeatureFlag_Bindless) != 0;
        if (!bindless)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        uint32_t errors = validationErrors(device);
        {
            Fixture f(device, testShaders(), kTables, mode);
            test(f);
        }
        CHECK(validationErrors(device) == errors);
    }
}

// The furnace: a closed box whose walls emit 1 and reflect half of what arrives.
constexpr float kFurnaceEmission = 1;
constexpr float kFurnaceAlbedo = 0.5f;

void buildFurnace(ProbeScene& s, float hysteresis) {
    Fixture& f = *s.f;
    PrRenderMesh quad = createQuad(f);
    PrRenderMaterial walls = matte(f, kFurnaceAlbedo, kFurnaceEmission);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
    addBox(update, quad, walls, {-2, -2, -2}, {2, 2, 2});
    prRenderUpdateCommit(update);
    s.begin(prRenderProbeVolumeDescFromBox(PrBox3{{-2, -2, -2}, {2, 2, 2}}, 0.9f, 4096), testOptions(hysteresis));
}

// Two facing walls: an emitter at z = 0 that faces +z, lit head on by a directional light of irradiance pi, and a black
// wall at z = 2 that faces it and casts no shadow. A sensor at z = 1.9 faces the emitter. Returns the sensor's view.
ViewDesc buildFacing(ProbeScene& s, float hysteresis, PrRenderLight* light) {
    Fixture& f = *s.f;
    PrRenderMesh quad = createQuad(f);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
    addSeen(update, quad, matte(f, 1, 0), wall({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, 4, 4),
        kSeen | kPrRenderVisibilityShadow);
    addSeen(update, quad, matte(f, 0, 0), wall({0, 0, 2}, {0, 1, 0}, {1, 0, 0}, 4, 4), kSeen);
    addSeen(update, quad, matte(f, 1, 0), wall({0, 0, 1.9f}, {0, 1, 0}, {1, 0, 0}, 0.5f, 0.5f), kSensor);
    PrRenderLightDesc sun = prRenderLightDescDefault();
    sun.kind = PrRenderLightKind_Directional;
    sun.color = PrVec3{1, 1, 1};
    sun.intensity = 3.14159265f;
    sun.direction = PrVec3{0, 0, -1};
    *light = prRenderLightAdd(update, &sun);
    prRenderUpdateCommit(update);
    s.begin(prRenderProbeVolumeDescFromBox(PrBox3{{-4, -4, 0}, {4, 4, 2}}, 0.6f, 8192), testOptions(hysteresis));
    return lookAt(s.scene, {0, 0, 0.5f}, {0, 0, 1.9f}, 0.3f);
}

// A room from x = -2 to 2, split at x = 0 by a wall 0.1 thick, whose faces each face into a cell. The left cell's
// ceiling glows. A sensor lies on the floor of each cell, 0.3 from the middle of the wall. Probes 1 apart put a plane
// of them inside the wall, at x = 0, and lie half a spacing from every other wall.
void buildRoom(ProbeScene& s, const PrRenderProbeOptions& options) {
    Fixture& f = *s.f;
    PrRenderMesh quad = createQuad(f);
    PrRenderMaterial grey = matte(f, 0.5f, 0);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
    addBox(update, quad, grey, {-2, 0, -1}, {2, 2, 1});
    uint32_t seen = kSeen | kPrRenderVisibilityShadow;
    addSeen(update, quad, grey, wall({-0.05f, 1, 0}, {0, 0, 1}, {0, 1, 0}, 1, 1), seen);
    addSeen(update, quad, grey, wall({0.05f, 1, 0}, {0, 1, 0}, {0, 0, 1}, 1, 1), seen);
    addSeen(update, quad, matte(f, 0, 4), wall({-1, 1.99f, 0}, {1, 0, 0}, {0, 0, 1}, 0.8f, 0.8f), seen);
    addSeen(update, quad, matte(f, 1, 0), wall({-0.3f, 0.01f, 0}, {1, 0, 0}, {0, 0, -1}, 0.1f, 0.1f), kSensor);
    addSeen(update, quad, matte(f, 1, 0), wall({0.3f, 0.01f, 0}, {1, 0, 0}, {0, 0, -1}, 0.1f, 0.1f), kSensor);
    prRenderUpdateCommit(update);
    s.begin(PrRenderProbeVolumeDesc{.origin = {-3, -1.5f, -2.5f}, .spacing = {1, 1, 1}, .counts = {7, 6, 6}}, options);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render probes" * doctest::skip(!gpuTests()));

TEST_CASE("a probe in an even environment holds the environment's radiance") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        ProbeScene s(f);
        PrRenderMesh quad = createQuad(f);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
        addSeen(update, quad, matte(f, 1, 0), wall({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, 1, 1), kSensor);
        prRenderUpdateCommit(update);
        setEnvironment(f, s.scene, createEvenEnvironment(f, PrVec3{0.75f, 0.75f, 0.75f}));
        PrRenderProbeOptions options = testOptions(0.9f);
        // With nothing near, the classification would put every probe to sleep.
        options.flags = PrRenderProbeFlag_Relocate;
        s.begin(prRenderProbeVolumeDescFromBox(PrBox3{{-1, -1, -1}, {1, 1, 1}}, 1, 512), options);
        s.frames(8);
        float measured = s.measure(frontView(s.scene));
        MESSAGE("even environment of 0.75: the sensor shows " << measured);
        CHECK(measured == doctest::Approx(0.75).epsilon(0.01));
    });
}

TEST_CASE("a closed box of emitting walls converges to the furnace value") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        ProbeScene s(f);
        buildFurnace(s, 0.5f);
        s.frames(60);
        // A wall seen from the middle shows its emission plus its albedo times the irradiance over pi, which in the
        // furnace is the same radiance everywhere: L = Le + rho L, so L = Le / (1 - rho).
        ViewDesc view = lookAt(s.scene, {0, 0, 0}, {0, 0, -2}, 0.5f);
        float measured = s.measure(view);
        double expected = double(kFurnaceEmission) / (1 - double(kFurnaceAlbedo));
        MESSAGE("furnace: the wall shows " << measured << ", and Le / (1 - rho) is " << expected);
        CHECK(measured == doctest::Approx(expected).epsilon(0.03));
    });
}

TEST_CASE("a lit wall sends a facing point the irradiance of its form factor") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        ProbeScene s(f);
        PrRenderLight light{};
        ViewDesc view = buildFacing(s, 0.5f, &light);
        s.frames(30);
        float measured = s.measure(view);
        // The emitter's radiance is rho E / pi = 1. The sensor's is its albedo times the irradiance over pi, which is
        // the emitter's radiance times the form factor. The probes nearest the sensor lie 0.3 nearer the emitter, where
        // the form factor is larger, so the bound is 10%.
        double expected = squareFormFactor(4, 1.9);
        MESSAGE("facing walls: the sensor shows " << measured << ", and the form factor is " << expected <<
            " (" << squareFormFactor(4, 1.6) << " at the probes' plane)");
        CHECK(measured == doctest::Approx(expected).epsilon(0.1));
    });
}

TEST_CASE("a probe's ray shadows a light of an area at the surface that it meets") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        // A white wall at z = 0 that faces +z, lit by a square light of luminance 1 and half-side 4 at z = 1.5 that
        // faces it, and a sensor at z = 1.4 that faces the wall, with the light behind it. The wall's radiance is the
        // light's luminance times the form factor from the wall to the light, and the sensor's is the wall's times the
        // form factor from the sensor to the wall. A blocker at z = 1.45, which casts shadows and which the rays do not
        // see, puts the wall in the light's shadow, so the sensor is dark.
        float shown[2] = {};
        for (uint32_t blocked = 0; blocked < 2; ++blocked) {
            ProbeScene s(f);
            PrRenderMesh quad = createQuad(f);
            PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
            addSeen(update, quad, matte(f, 1, 0), wall({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, 4, 4),
                kSeen | kPrRenderVisibilityShadow);
            addSeen(update, quad, matte(f, 1, 0), wall({0, 0, 1.4f}, {0, 1, 0}, {1, 0, 0}, 0.5f, 0.5f), kSensor);
            if (blocked != 0) {
                addSeen(update, quad, matte(f, 0, 0), wall({0, 0, 1.45f}, {0, 1, 0}, {1, 0, 0}, 5, 5),
                    kPrRenderVisibilityShadow);
            }
            PrRenderLightDesc light = prRenderLightDescDefault();
            light.kind = PrRenderLightKind_Rect;
            light.color = PrVec3{1, 1, 1};
            light.intensity = 1;
            light.position = PrVec3{0, 0, 1.5f};
            light.direction = PrVec3{0, 0, -1};
            light.axes[0] = PrVec3{4, 0, 0};
            light.axes[1] = PrVec3{0, 4, 0};
            prRenderLightAdd(update, &light);
            prRenderUpdateCommit(update);
            // The rays do not see the sensor, so the classification would put the probes about it to sleep: they lie a
            // cell's diagonal from the wall, the nearest surface that the rays see.
            PrRenderProbeOptions options = testOptions(0.8f);
            options.flags = PrRenderProbeFlag_Relocate;
            s.begin(prRenderProbeVolumeDescFromBox(PrBox3{{-4, -4, 0}, {4, 4, 1.5f}}, 0.6f, 8192), options);
            s.frames(60);
            shown[blocked] = s.measure(lookAt(s.scene, {0, 0, 0.5f}, {0, 0, 1.4f}, 0.3f));
        }
        double expected = squareFormFactor(4, 1.5) * squareFormFactor(4, 1.4);
        MESSAGE("area light on a wall: the sensor shows " << shown[0] << " in the light and " << shown[1] <<
            " in the blocker's shadow, and the form factors give " << expected);
        // The probes about the sensor lie nearer the wall and farther from it, whose form factors differ from its own.
        CHECK(shown[0] == doctest::Approx(expected).epsilon(0.1));
        CHECK(shown[1] < 0.02f * shown[0]);
    });
}

TEST_CASE("a thin wall between a lit cell and a dark one leaks little light") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        struct Variant {
            const char* name;
            uint32_t readFlags;
            PrRenderProbeFlags flags;
        };
        const Variant variants[] = {
            {"depth test and relocation", 0, PrRenderProbeFlag_Relocate | PrRenderProbeFlag_Classify},
            {"no depth test", kPrRenderProbeNoVisibility, PrRenderProbeFlag_Relocate | PrRenderProbeFlag_Classify},
            {"depth test without relocation", 0, PrRenderProbeFlag_Classify},
            {"neither", kPrRenderProbeNoVisibility, PrRenderProbeFlag_Classify},
        };
        float leaks[4] = {};
        for (uint32_t i = 0; i < 4; ++i) {
            ProbeScene s(f);
            PrRenderProbeOptions options = testOptions(0.5f);
            options.flags = variants[i].flags;
            options.readFlags = variants[i].readFlags;
            buildRoom(s, options);
            s.frames(30);
            float lit = s.measure(lookAt(s.scene, {-0.3f, 1, 0.5f}, {-0.3f, 0.01f, 0}, 0.05f));
            float dark = s.measure(lookAt(s.scene, {0.3f, 1, 0.5f}, {0.3f, 0.01f, 0}, 0.05f));
            leaks[i] = dark / prF32Max(lit, 1e-6f);
            MESSAGE("thin wall, " << doctest::String(variants[i].name) << ": lit side " << lit << ", dark side " << dark <<
                ", leak " << leaks[i]);
        }
        // No light reaches the dark cell, so the reference is zero.
        CHECK(leaks[0] < 0.05f);
        CHECK(leaks[0] <= leaks[1]);
    });
}

TEST_CASE("static probes converge and stay put, and go dark at the rate of their hysteresis") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        // A panel that emits 1 and reflects nothing, a black wall that faces it, and a sensor before the black wall.
        // Nothing reflects light, so once the panel goes dark every ray finds none.
        ProbeScene s(f);
        PrRenderMesh quad = createQuad(f);
        PrRenderMaterial panel = matte(f, 0, 1);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
        addSeen(update, quad, panel, wall({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, 4, 4), kSeen | kPrRenderVisibilityShadow);
        addSeen(update, quad, matte(f, 0, 0), wall({0, 0, 2}, {0, 1, 0}, {1, 0, 0}, 4, 4), kSeen);
        addSeen(update, quad, matte(f, 1, 0), wall({0, 0, 1.9f}, {0, 1, 0}, {1, 0, 0}, 0.5f, 0.5f), kSensor);
        prRenderUpdateCommit(update);
        constexpr float kHysteresis = 0.9f;
        s.begin(prRenderProbeVolumeDescFromBox(PrBox3{{-4, -4, 0}, {4, 4, 2}}, 0.6f, 8192), testOptions(kHysteresis));
        ViewDesc view = lookAt(s.scene, {0, 0, 0.5f}, {0, 0, 1.9f}, 0.3f);
        s.frames(60);
        // Converged: each frame turns the rays, so the probes move by their sampling noise alone.
        float previous = s.measure(view);
        float largest = 0;
        for (uint32_t i = 0; i < 10; ++i) {
            float now = s.measure(view);
            largest = prF32Max(largest, prF32Abs(now - previous) / previous);
            previous = now;
        }
        MESSAGE("converged: the sensor shows " << previous << ", and the largest change of a frame is " << largest);
        CHECK(largest < 0.01f);
        // The panel goes dark. Each update then blends zero into the probes, which keep `hysteresis` of their
        // irradiance.
        TestMatteParameters dark{.albedo = {0, 0, 0, 1}, .emission = {0, 0, 0, 0}};
        PrRenderMaterialDesc desc = prRenderMaterialDescDefault(kTestRenderMaterialMatte, &dark, sizeof(dark));
        prRenderMaterialSet(f.render, panel, &desc);
        Array<float> after;
        after.push(previous);
        for (uint32_t i = 0; i < 6; ++i)
            after.push(s.measure(view));
        double expected = double(kHysteresis);
        for (uint32_t i = 1; i < after.count(); ++i) {
            double ratio = double(after[i]) / double(after[i - 1]);
            MESSAGE("after the panel went dark, update " << i << " kept " << ratio << " of the irradiance, and " <<
                "the hysteresis is " << expected);
            CHECK(ratio == doctest::Approx(expected).epsilon(0.02));
        }
    });
}

// A probe moves away from the front faces only if one is too near for the self-shadow bias. Inside a closed room, every
// probe sees front faces in every direction. A probe that moved toward the farthest of them on every placing update
// drifted half a spacing from its place, so the points beside a wall were lit by probes a cell and a half away, and the
// probes outside the wall gained weight: in the sun's room of the render features example, the walls in shade were 1.55
// times the path tracer's light.
TEST_CASE("probes inside a closed room, away from its walls, stay at their places") {
    onBindlessDevices(PrRenderRayTracing_Auto, [](Fixture& f) {
        ProbeScene s(f);
        PrRenderMesh quad = createQuad(f);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
        addBox(update, quad, matte(f, 0.5f, 0.1f), {0, 0, 0}, {4, 4, 4});
        prRenderUpdateCommit(update);
        PrRenderProbeVolumeDesc desc = prRenderProbeVolumeDescFromBox(PrBox3{{0, 0, 0}, {4, 4, 4}}, 1, 512);
        s.begin(desc, testOptions(0.9f));
        s.frames(2 * kPrRenderProbePlacingUpdates);
        Array<PrRenderProbeState> states = s.states();
        uint32_t inside = 0;
        float farthest = 0;
        for (uint32_t z = 0; z < desc.counts[2]; ++z) {
            for (uint32_t y = 0; y < desc.counts[1]; ++y) {
                for (uint32_t x = 0; x < desc.counts[0]; ++x) {
                    PrVec3 place = desc.origin + PrVec3{float(x), float(y), float(z)} * desc.spacing;
                    bool within = place.x > 0 && place.y > 0 && place.z > 0 && place.x < 4 && place.y < 4 && place.z < 4;
                    if (!within)
                        continue;
                    const PrRenderProbeState& state = states[(z * desc.counts[1] + y) * desc.counts[0] + x];
                    PrVec3 offset{state.offsetX, state.offsetY, state.offsetZ};
                    farthest = prF32Max(farthest, prVec3Length(offset));
                    ++inside;
                }
            }
        }
        MESSAGE(inside << " probes inside the room, of which the farthest moved " << farthest << " from its place");
        CHECK(inside > 0);
        CHECK(farthest == 0);
    });
}

TEST_CASE("ray queries and the scene in buffers give the same probes, and every renderer reads them alike") {
    for (const TestDevice& device : testDevices()) {
        PrGpuFeatureFlags features = prGpuDeviceInfo(device.device).features;
        if ((features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        Array<Image> images;
        const PrRenderRayTracing modes[] = {PrRenderRayTracing_Auto, PrRenderRayTracing_Software};
        for (PrRenderRayTracing mode : modes) {
            if (mode == PrRenderRayTracing_Software && (features & PrGpuFeatureFlag_RayQuery) == 0)
                continue;
            Fixture f(device, testShaders(), kTables, mode);
            ProbeScene s(f);
            buildRoom(s, testOptions(0.5f));
            s.frames(30);
            ViewDesc view = lookAt(s.scene, {1.9f, 1.8f, 0.9f}, {-1, 0.2f, -0.5f}, 1.4f);
            bool hardware = mode == PrRenderRayTracing_Auto && (features & PrGpuFeatureFlag_RayQuery) != 0;
            CHECK(prRenderRaySceneInfo(s.rays).hardware == hardware);
            MESSAGE("probes traced " << doctest::String(hardware ? "by ray queries" : "in buffers"));
            for (Technique technique : techniques(f)) {
                CAPTURE(technique);
                view.technique = technique;
                Image image;
                s.frame(&view, &image);
                images.push(move(image));
            }
        }
        // Every image against the first: the forward renderer's on the device's own form of the scene. The renderers
        // read the same probes, though each frame's update moves them by their sampling noise, and so do the two forms
        // of the scene. The renderers differ by design at the edges of triangles, where they give a material other
        // derivatives, so a few pixels there differ more.
        for (uint32_t i = 1; i < images.count(); ++i) {
            CAPTURE(i);
            Difference difference = compare(images[0], images[i], 0.05f);
            uint32_t pixels = images[0].extent.x * images[0].extent.y;
            MESSAGE("image " << i << " against the first: largest " << difference.largest << ", mean " <<
                difference.mean << ", pixels past 0.05: " << difference.over << " of " << pixels);
            CHECK(difference.mean < 0.005);
            CHECK(difference.over * 50 <= pixels);
        }
    }
}

TEST_CASE("the cost of a frame's update of every probe, by ray queries and in buffers") {
    for (const TestDevice& device : testDevices()) {
        PrGpuFeatureFlags features = prGpuDeviceInfo(device.device).features;
        if ((features & PrGpuFeatureFlag_Bindless) == 0)
            continue;
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        const PrRenderRayTracing modes[] = {PrRenderRayTracing_Auto, PrRenderRayTracing_Software};
        for (PrRenderRayTracing mode : modes) {
            if (mode == PrRenderRayTracing_Software && (features & PrGpuFeatureFlag_RayQuery) == 0)
                continue;
            Fixture f(device, testShaders(), kTables, mode);
            ProbeScene s(f);
            buildRoom(s, testOptions(0.97f));
            // A volume of 2299 probes over the room, 0.25 apart, each of which traces 128 rays in every frame.
            prRenderProbeVolumeDestroy(s.volume);
            PrRenderProbeVolumeDesc desc = prRenderProbeVolumeDescFromBox(PrBox3{{-2, 0, -1}, {2, 2, 1}}, 0.25f, 4096);
            PrRenderProbeOptions options = testOptions(0.97f);
            REQUIRE(prRenderProbeVolumeCreate(f.render, testRenderProbeShaders(), &desc, &options, &s.volume) ==
                PrStatus_Ok);
            s.frames(10);
            constexpr uint32_t kFrames = 20;
            PrTimePerf began = prTimePerfNow();
            s.frames(kFrames);
            double updating = prTimePerfMilliseconds(began, prTimePerfNow()) / kFrames;
            // The same frames without the volume's update: the ray scene's step alone.
            began = prTimePerfNow();
            for (uint32_t i = 0; i < kFrames; ++i) {
                f.frame();
                const Fixture::SceneFrame& frameOf = f.sceneFrame(s.scene);
                const PrRenderRayFrame* rayFrame = prRenderRaySceneFrame(s.rays, f.graph, frameOf.contents[0]);
                (void)rayFrame;
                f.record();
            }
            double bare = prTimePerfMilliseconds(began, prTimePerfNow()) / kFrames;
            PrRenderProbeVolumeInfo info = prRenderProbeVolumeInfo(s.volume);
            const char* traced = "in buffers";
            if (prRenderRaySceneInfo(s.rays).hardware)
                traced = "by ray queries";
            MESSAGE(info.probes << " probes of 128 rays, " << doctest::String(traced) << ": " << updating - bare <<
                " ms a frame (" << updating << " with the update, " << bare << " without)");
        }
    }
}

TEST_SUITE_END();

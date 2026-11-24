#include "pr/gpu_select.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_visbuffer.h"

#include "render_gbuffer_shaders/RenderGbufferTestGbufferShaders.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderGbufferCApi(void);

namespace pr_impl {

using namespace harness;

namespace {

// The materials of the tests' scene, which each test draws or replaces.
struct Materials {
    PrRenderMaterial ground;    // the core glTF type, opaque
    PrRenderMaterial rough;     // the core type, a rough dielectric
    PrRenderMaterial metal;     // the core type, a smooth metal with emission
    PrRenderMaterial unlit;     // the unlit type, opaque
    PrRenderMaterial glass;     // the layered type, which transmits, and so reads the scene behind it
    PrRenderMaterial veil;      // the unlit type, blended
};

// The tests' scene: spheres of each material on a ground, under a sun that casts shadows and an environment that
// differs in every direction, and a blended veil in front of the left ones.
struct Scene {
    PrRenderScene scene;
    Materials materials;
    ViewDesc view;
};

Scene createScene(Fixture& f) {
    Scene s{};
    s.scene = prRenderSceneCreate(f.render);
    PrRenderKhronosPbrMaterial ground = prRenderKhronosPbrMaterialDefault();
    ground.baseColor = {0.6f, 0.6f, 0.55f, 1};
    ground.metallic = 0;
    ground.roughness = 0.8f;
    s.materials.ground = createMaterial(f, ground);
    PrRenderKhronosPbrMaterial rough = prRenderKhronosPbrMaterialDefault();
    rough.baseColor = {0.8f, 0.3f, 0.2f, 1};
    rough.metallic = 0;
    rough.roughness = 0.6f;
    s.materials.rough = createMaterial(f, rough);
    PrRenderKhronosPbrMaterial metal = prRenderKhronosPbrMaterialDefault();
    metal.baseColor = {0.9f, 0.7f, 0.3f, 1};
    metal.metallic = 1;
    metal.roughness = 0.25f;
    metal.emissive = {0.1f, 0.2f, 0.4f};
    s.materials.metal = createMaterial(f, metal);
    s.materials.unlit = createUnlit(f, PrColor{0.2f, 0.7f, 0.4f, 1});
    PrRenderKhronosPbrMaterial glass = prRenderKhronosPbrMaterialDefault();
    glass.baseColor = {0.9f, 0.95f, 1, 1};
    glass.metallic = 0;
    glass.roughness = 0.1f;
    glass.transmission = 1;
    glass.thickness = 0.3f;
    s.materials.glass = createMaterial(f, glass);
    s.materials.veil = createUnlit(f, PrColor{0.9f, 0.9f, 1, 0.4f}, PrRenderAlphaMode_Blend);

    PrRenderMesh sphere = createSphere(f, 24);
    PrRenderMesh quad = createQuad(f);
    PrRenderUpdate* update = prRenderUpdateBegin(f.render, s.scene);
    addInstance(update, quad, s.materials.ground, facingUp({0, -0.3f, 0}, 1.5f));
    const PrRenderMaterial spheres[] = {s.materials.rough, s.materials.metal, s.materials.unlit, s.materials.glass};
    for (uint32_t i = 0; i < 4; ++i)
        addInstance(update, sphere, spheres[i], placed({(float(i) - 1.5f) * 0.45f, 0, 0}, {0.2f, 0.2f, 0.2f}));
    // The veil casts no shadow: a blended draw's shadow is a pattern of single texels (renderAlphaStopsLight), and the
    // deferred renderer's position, which it reconstructs from the depth, finds another texel of it at a few pixels.
    PrRenderInstance veil = addInstance(update, quad, s.materials.veil, placed({-0.45f, 0.1f, 0.4f}, {0.4f, 0.3f, 1}));
    prRenderInstanceSetMasks(update, veil, PrRenderMobilityFlag_Static, ~kPrRenderVisibilityShadow);
    PrRenderLightDesc sun = prRenderLightDescDefault();
    sun.direction = {-0.4f, -0.8f, -0.6f};
    sun.intensity = 3;
    sun.castsShadows = true;
    prRenderLightAdd(update, &sun);
    prRenderUpdateCommit(update);
    setEnvironment(f, s.scene, createEnvironment(f, cubeOf(16, [](PrVec3 d) {
        float height = d.y * 0.5f + 0.5f;
        return PrVec3{0.2f + 0.6f * height, 0.25f + 0.5f * height, 0.3f + 0.9f * height * (d.x * 0.5f + 0.5f)};
    })));
    s.view = frontView(s.scene);
    s.view.camera = prCameraLookAt({0, 0.6f, 3}, {0, 0, 0}, prCameraPerspective(0.6f, 1, 0.1f));
    s.view.extent = {128, 128};
    return s;
}

// Draws a view of a scene by a deferred renderer of the test's own, and returns its color, as `show` says.
Image drawGbuffer(Fixture& f, PrRenderGbuffer* gbuffer, const ViewDesc& desc,
        PrRenderGbufferShow show = PrRenderGbufferShow_Lit, uint8_t target = 0,
        PrRenderGbufferViewTextures* PR_NULLABLE textures = nullptr) {
    Image image;
    f.frame();
    PrRenderGbufferViewDesc view = prRenderGbufferViewDescDefault();
    view.camera = desc.camera;
    view.extent = desc.extent;
    view.show = show;
    view.showTarget = target;
    const Fixture::SceneFrame& frame = f.sceneFrame(desc.scene);
    PrRenderGbufferDesc scene = prRenderGbufferDescDefault();
    scene.contents = frame.contents.begin();
    scene.contentCount = frame.contents.count();
    scene.lights = desc.scene;
    scene.environment = frame.environment;
    scene.time = frame.time;
    scene.shadowMapSize = kShadowMapSize;
    scene.views = &view;
    scene.viewCount = 1;
    PrRenderGbufferViewTextures drawn{};
    prRenderGbufferAdd(gbuffer, f.graph, &scene, &drawn);
    f.addRead(drawn.color, &image);
    f.record();
    if (textures != nullptr)
        *textures = drawn;
    return image;
}

// Returns the forward renderer's view at one sample per pixel, which shades each pixel's surface once as the deferred
// renderer does.
Image drawForward(Fixture& f, ViewDesc view) {
    view.technique = Technique_Forward;
    view.samples = 1;
    return f.view(view);
}

// Returns the pixels of two images whose colors differ by more than `tolerance` in a channel, relative to the larger.
uint32_t relativeOver(const Image& a, const Image& b, float tolerance) {
    uint32_t over = 0;
    for (uint32_t i = 0; i < a.extent.x * a.extent.y; ++i) {
        for (uint32_t channel = 0; channel < 3; ++channel) {
            float x = a.texels[i * 4 + channel];
            float y = b.texels[i * 4 + channel];
            if (prF32Abs(x - y) > tolerance * prF32Max(1, prF32Max(x, y))) {
                ++over;
                break;
            }
        }
    }
    return over;
}

// Returns the pixel of a view that shows the front of the sphere `index` of the tests' scene.
PrUVec2 spherePixel(const ViewDesc& view, uint32_t index) {
    return pixelOf(view, PrVec3{(float(index) - 1.5f) * 0.45f, 0, 0.2f});
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("render_gbuffer");

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRenderGbufferCApi() == 0);
}

TEST_CASE("the defaults are the ones that the header states") {
    PrRenderGbufferDesc desc = prRenderGbufferDescDefault();
    CHECK(desc.contentCount == 0);
    CHECK(desc.lights.id == 0);
    CHECK(desc.shadowMapSize == 2048);
    CHECK(desc.viewCount == 0);
    PrRenderGbufferViewDesc view = prRenderGbufferViewDescDefault();
    CHECK(view.mask == 0xffffffffu);
    CHECK(view.exposure == 1);
    CHECK(view.shadows);
    CHECK_FALSE(view.keepsDepth);
    CHECK(view.show == PrRenderGbufferShow_Lit);
    CHECK(view.camera.view.m[0][0] == 1);
    CHECK(view.camera.projection.m[3][3] == 1);
}

TEST_CASE("a layout's shaders name its targets and the variants of the types that it stores") {
    const PrRenderGbufferShaders* shaders = renderGbufferTestGbufferShaders();
    const PrRenderShaderSet* set = shaders->set;
    REQUIRE(set == prRenderShaderSetLibrary());
    REQUIRE(shaders->targetCount == 5);
    CHECK(shaders->targetFormats[0] == PrGpuFormat_Rgba8Srgb);
    CHECK(shaders->targetFormats[1] == PrGpuFormat_Rg16);
    CHECK(shaders->targetFormats[2] == PrGpuFormat_Rg16);
    CHECK(shaders->targetFormats[3] == PrGpuFormat_Rgba8);
    CHECK(shaders->targetFormats[4] == PrGpuFormat_Rgba16F);
    // The layout stores the core glTF type alone: its variants have G-buffer shaders, and every other variant is drawn
    // forward.
    for (uint32_t variant = 0; variant < set->variantCount; ++variant) {
        PrStringView name = set->materialTypes[set->variants[variant].type].name;
        CAPTURE(name);
        CHECK((shaders->geometryFragment[variant].size != 0) == (name == "KhronosPbr"));
        CHECK(shaders->surfaceFragment[variant].size != 0);
    }
}

TEST_CASE("a renderer is made only on a device with bindless" * doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        PrRenderGbuffer* gbuffer = nullptr;
        PrStatus status = prRenderGbufferCreate(f.render, nullptr, &gbuffer);
        CHECK(status == (f.bindless ? PrStatus_Ok : PrStatus_NotSupported));
        CHECK((gbuffer != nullptr) == f.bindless);
        prRenderGbufferDestroy(gbuffer);
    });
}

TEST_CASE("a frame draws no view of an empty extent, and the background of contents without draws" *
        doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        if (f.gbuffer == nullptr)
            return;
        PrRenderScene scene = prRenderSceneCreate(f.render);
        f.frame();
        PrRenderGbufferViewDesc views[2] = {prRenderGbufferViewDescDefault(), prRenderGbufferViewDescDefault()};
        views[1].extent = kExtent;
        views[1].keepsDepth = true;
        PrRenderGbufferViewTextures textures[2];
        // A scene that does not exist, and one without instances, are contents without draws.
        PrRenderContent* const meshes[] = {
            prRenderMeshContentCreate(f.render, PrRenderScene{}),
            prRenderMeshContentCreate(f.render, scene),
        };
        PrRenderContentFrame* const contents[] = {
            prRenderContentPrepare(meshes[0], f.graph, nullptr, 0),
            prRenderContentPrepare(meshes[1], f.graph, nullptr, 0),
        };
        CHECK(prRenderMeshContentDeformed(contents[1]).vertices.id == 0);
        PrRenderGbufferDesc desc = prRenderGbufferDescDefault();
        desc.contents = contents;
        desc.contentCount = 2;
        desc.views = views;
        desc.viewCount = 2;
        prRenderGbufferAdd(f.gbuffer, f.graph, &desc, textures);
        CHECK(textures[0].color.id == 0);
        CHECK(textures[1].color.id != 0);
        CHECK((textures[1].depth.id != 0) == true);
        // The wide layout's four targets.
        REQUIRE(textures[1].targetCount == 4);
        for (uint32_t i = 0; i < 4; ++i)
            CHECK(textures[1].targets[i].id != 0);
        Image image;
        f.addRead(textures[1].color, &image);
        f.record();
        for (PrRenderContent* mesh : meshes)
            prRenderContentDestroy(mesh);
        CHECK(near(image.at(kCenter, kCenter), {0, 0, 0}, 0));
        prRenderSceneDestroy(f.render, scene);
    });
}

// How far the wide layout's lighting may draw a channel from the forward renderer's, relative to the larger value: two
// steps of the half float that the color holds. The two shade the same surface with the same functions, and differ in
// the point's position, which the lighting reconstructs from the depth, and in the order of the arithmetic, which each
// compiler fuses differently. Measured on Metal and Vulkan: the mean difference of a channel was 9e-8 and 4e-7, and one
// pixel of 16384 differed, by one step of its half float.
constexpr float kWideTolerance = 1.0f / 512;

TEST_CASE("the wide layout lights each surface as the forward renderer shades it, under the forward surfaces" *
        doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        if (f.gbuffer == nullptr)
            return;
        // The scene has every kind of draw: opaque surfaces of stored types, a blended one, and one that reads the
        // scene behind it, which the renderer draws forward over the lit color.
        Scene s = createScene(f);
        Image forward = drawForward(f, s.view);
        s.view.technique = Technique_Gbuffer;
        Image deferred = f.view(s.view);
        Difference difference = compare(forward, deferred, 0);
        CAPTURE(difference.largest);
        CAPTURE(difference.mean);
        CHECK(relativeOver(forward, deferred, kWideTolerance) == 0);
        CHECK(difference.mean < 1e-6);
    });
}

// How far the default layout's lighting may draw a channel from the forward renderer's. The layout holds the base color
// in 8 bits of sRGB, the roughness, the occlusion and the specular in 8 bits, and each normal in two channels of 16
// bits. Measured on Metal and Vulkan: the mean difference of a channel was 1.4e-3, one pixel of 16384 differed by more
// than 1% of the larger value, and none by more than 2%.
constexpr double kCompactMean = 3e-3;
constexpr float kCompactTolerance = 0.02f;
constexpr uint32_t kCompactOver = 2;

TEST_CASE("the default layout lights each surface near the forward renderer" * doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        if (!f.bindless)
            return;
        PrRenderGbuffer* gbuffer = nullptr;
        REQUIRE(prRenderGbufferCreate(f.render, nullptr, &gbuffer) == PrStatus_Ok);
        Scene s = createScene(f);
        Image forward = drawForward(f, s.view);
        Image deferred = drawGbuffer(f, gbuffer, s.view);
        Difference difference = compare(forward, deferred, 0);
        CAPTURE(difference.largest);
        CHECK(difference.mean < kCompactMean);
        CHECK(relativeOver(forward, deferred, kCompactTolerance) <= kCompactOver);
        prGpuDeviceWaitIdle(f.device);
        prRenderGbufferDestroy(gbuffer);
    });
}

TEST_CASE("a layout that stores one type draws the others forward, over the lit color" * doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        if (!f.bindless)
            return;
        // The default layout storing the core glTF type alone: the unlit sphere is drawn forward, among the blended and
        // transmitting draws.
        PrRenderGbuffer* gbuffer = nullptr;
        REQUIRE(prRenderGbufferCreate(f.render, renderGbufferTestGbufferShaders(), &gbuffer) == PrStatus_Ok);
        Scene s = createScene(f);
        Image forward = drawForward(f, s.view);
        Image deferred = drawGbuffer(f, gbuffer, s.view);
        Difference difference = compare(forward, deferred, 0);
        CAPTURE(difference.largest);
        CHECK(difference.mean < kCompactMean);
        CHECK(relativeOver(forward, deferred, kCompactTolerance) <= kCompactOver);
        // The unlit sphere shows its color, which only the forward pass draws.
        PrUVec2 unlit = spherePixel(s.view, 2);
        CHECK(near(deferred.at(unlit.x, unlit.y), {0.2f, 0.7f, 0.4f}, 2e-3f));

        // The G-buffer holds the sphere of the stored type, and no surface where the unlit sphere is: there a view of a
        // target shows the environment behind it, as where nothing is drawn.
        Image stored = drawGbuffer(f, gbuffer, s.view, PrRenderGbufferShow_Target, 0);
        PrUVec2 rough = spherePixel(s.view, 0);
        CHECK(near(stored.at(rough.x, rough.y), {0.8f, 0.3f, 0.2f}, 4e-3f));
        Image lit = drawGbuffer(f, gbuffer, s.view, PrRenderGbufferShow_Lit);
        CHECK_FALSE(near(stored.at(unlit.x, unlit.y), {0.2f, 0.7f, 0.4f}, 0.05f));
        CHECK(near(lit.at(unlit.x, unlit.y), {0.2f, 0.7f, 0.4f}, 2e-3f));
        prGpuDeviceWaitIdle(f.device);
        prRenderGbufferDestroy(gbuffer);
    });
}

TEST_CASE("a view shows a target of the G-buffer, or the normals that the layout restores" * doctest::skip(!gpuTests())) {
    onEachDevice([](Fixture& f) {
        if (!f.bindless)
            return;
        PrRenderGbuffer* gbuffer = nullptr;
        REQUIRE(prRenderGbufferCreate(f.render, nullptr, &gbuffer) == PrStatus_Ok);
        Scene s = createScene(f);
        PrUVec2 metal = spherePixel(s.view, 1);
        PrRenderGbufferViewTextures textures{};
        // The default layout's first target holds the base color, in sRGB, and the metallic, and its fourth the
        // roughness, the occlusion, the specular and the model.
        Image color = drawGbuffer(f, gbuffer, s.view, PrRenderGbufferShow_Target, 0, &textures);
        CHECK(textures.targetCount == 5);
        // Half a step of 8-bit sRGB at 0.9 is 4.5e-3 of linear light.
        CHECK(near(color.at(metal.x, metal.y), {0.9f, 0.7f, 0.3f}, 5e-3f));
        CHECK(color.at(metal.x, metal.y)[3] == doctest::Approx(1));
        Image material = drawGbuffer(f, gbuffer, s.view, PrRenderGbufferShow_Target, 3);
        CHECK(near(material.at(metal.x, metal.y), {0.25f, 1, 1}, 3e-3f));
        CHECK(material.at(metal.x, metal.y)[3] == 0);
        // The emission, times its factor.
        Image emission = drawGbuffer(f, gbuffer, s.view, PrRenderGbufferShow_Target, 4);
        CHECK(near(emission.at(metal.x, metal.y), {0.1f, 0.2f, 0.4f}, 1e-3f));
        // The front of a sphere faces the camera, which looks down a little.
        Image normals = drawGbuffer(f, gbuffer, s.view, PrRenderGbufferShow_Normal);
        const float* normal = normals.at(metal.x, metal.y);
        CHECK(normal[2] > 0.95f);
        CHECK(prF32Abs(normal[0] - 0.5f) < 0.05f);
        prGpuDeviceWaitIdle(f.device);
        prRenderGbufferDestroy(gbuffer);
    });
}

TEST_SUITE_END();

#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/gpu.h"
#include "pr/render.h"
#include "pr/render_environment.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/span.h"
#include "pr/thread.h"

#include "tools/harness/harness_gpu.h"
#include "tools/suite/render/tests/render_check.h"

#include "tools/harness/test.h"

extern "C" int prTestRenderCApi(void);

using namespace harness;
using namespace pr;

namespace {

// What a producer thread adds to a scene.
struct Producer {
    PrRender* render;
    PrRenderScene scene;
    uint32_t updates;           // the updates that the thread commits
    uint32_t instances;         // the instances that each update adds
    Atomic<bool> done;
};

} // namespace

TEST_SUITE_BEGIN("render" * doctest::skip(!gpuTests()));

TEST_CASE("a view's exposure scales its surfaces and its background before they are stored, and no unlit color") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderMesh quad = createQuad(f);
        // A black surface that emits 2000 nits, exposed by one thousandth, and beside it an unlit color, whose values
        // are the view's and which the exposure leaves as they are.
        PrRenderKhronosPbrMaterial glowing = prRenderKhronosPbrMaterialDefault();
        glowing.baseColor = {0, 0, 0, 1};
        glowing.metallic = 0;
        glowing.emissive = {2000, 1000, 500};
        PrRenderMaterial bright = createGltf(f, glowing);
        PrRenderMaterial unlit = createUnlit(f, {0.25f, 0.5f, 1, 1});
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        addInstance(update, quad, bright, placed({0, 0, 0}, {0.25f, 0.25f, 1}));
        addInstance(update, quad, unlit, placed({0.5f, 0, 0}, {0.25f, 0.25f, 1}));
        prRenderUpdateCommit(update);
        PrRenderEnvironment even = createEvenEnvironment(f, {4000, 4000, 4000});
        ViewDesc view = frontView(scene);
        view.exposure = 0.001f;
        const Technique techniques[] = {Technique_Forward, Technique_Visbuffer, Technique_Gbuffer};
        // The surfaces in the dark, and then the background of an even environment, which the black surface would
        // reflect.
        const bool lits[] = {false, true};
        for (bool lit : lits) {
            if (lit)
                setEnvironment(f, scene, even);
            for (Technique technique : techniques) {
                if (!f.supports(technique))
                    continue;
                CAPTURE(lit);
                CAPTURE(int(technique));
                view.technique = technique;
                Image image = f.view(view);
                if (lit) {
                    CHECK(near(image.at(1, 1), {4, 4, 4}, 4e-3f));
                } else {
                    CHECK(near(image.at(kCenter, kCenter), {2, 1, 0.5f}, 2e-3f));
                    CHECK(near(image.at(kCenter + 8, kCenter), {0.25f, 0.5f, 1}, 1e-3f));
                }
            }
        }
        prRenderEnvironmentDestroy(f.render, even);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("an emission is luminance under the view's exposure, or the view's own value at any exposure") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderMesh quad = createQuad(f);
        // Black surfaces that emit the same numbers: a glTF material, with a strength, and a preview surface, each in
        // both units. Three quads lie across the top row and three across the bottom.
        PrRenderKhronosPbrMaterial gltf = prRenderKhronosPbrMaterialDefault();
        gltf.baseColor = {0, 0, 0, 1};
        gltf.metallic = 0;
        gltf.emissive = {0.25f, 0.125f, 0.5f};
        gltf.emissiveStrength = 2;
        PrRenderUsdPreviewMaterial preview = prRenderUsdPreviewMaterialDefault();
        preview.diffuseColor = {0, 0, 0};
        preview.emissiveColor = {0.5f, 0.25f, 1};
        PrRenderMaterial materials[2][2];
        for (PrRenderEmission emission = 0; emission < PrRenderEmission_Count; ++emission) {
            gltf.emission = emission;
            preview.emission = emission;
            materials[emission][0] = createGltf(f, gltf);
            materials[emission][1] = prRenderMaterialCreate(f.render);
            prRenderMaterialSetUsdPreview(f.render, materials[emission][1], &preview);
        }
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        for (uint32_t emission = 0; emission < 2; ++emission) {
            for (uint32_t kind = 0; kind < 2; ++kind) {
                PrVec3 at{kind == 0 ? -0.5f : 0.5f, emission == 0 ? 0.5f : -0.5f, 0};
                addInstance(update, quad, materials[emission][kind], placed(at, {0.25f, 0.25f, 1}));
            }
        }
        prRenderUpdateCommit(update);
        ViewDesc view = frontView(scene);
        const Technique techniques[] = {Technique_Forward, Technique_Visbuffer, Technique_Gbuffer};
        const float exposures[] = {1, 0.001f, 50};
        for (Technique technique : techniques) {
            if (!f.supports(technique))
                continue;
            for (float exposure : exposures) {
                CAPTURE(int(technique));
                CAPTURE(exposure);
                view.technique = technique;
                view.exposure = exposure;
                Image image = f.view(view);
                // Nits are scaled by the exposure, and the view's values are kept as they are.
                PrVec3 nits = PrVec3{0.5f, 0.25f, 1} * exposure;
                float tolerance = 2e-3f * prF32Max(1, exposure);
                for (uint32_t kind = 0; kind < 2; ++kind) {
                    PrUVec2 luminance = pixelOf(view, {kind == 0 ? -0.5f : 0.5f, 0.5f, 0});
                    PrUVec2 shown = pixelOf(view, {kind == 0 ? -0.5f : 0.5f, -0.5f, 0});
                    CHECK(near(image.at(luminance.x, luminance.y), nits, tolerance));
                    CHECK(near(image.at(shown.x, shown.y), {0.5f, 0.25f, 1}, 2e-3f));
                }
            }
        }
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a meter reads the luminance that a view shows, whatever its exposure, and leaves out what has no light") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderMesh quad = createQuad(f);
        // Black surfaces that emit 100 and 1600 nits, whose logarithms' mean is that of 400 nits.
        PrRenderKhronosPbrMaterial gltf = prRenderKhronosPbrMaterialDefault();
        gltf.baseColor = {0, 0, 0, 1};
        gltf.metallic = 0;
        gltf.emissive = {100, 100, 100};
        PrRenderMaterial dim = createGltf(f, gltf);
        gltf.emissive = {1600, 1600, 1600};
        PrRenderMaterial bright = createGltf(f, gltf);
        PrRenderMeter meter = prRenderMeterCreate(f.render);
        CHECK(prRenderMeterRead(f.render, meter).serial == 0);
        // The view's pixels are the meter's cells, so each half of the view is half of the cells.
        ViewDesc view = frontView(scene);
        view.extent = {kPrRenderMeterGrid, kPrRenderMeterGrid};
        view.meter = meter;

        SUBCASE("halves") {
            PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
            addInstance(update, quad, dim, placed({-0.5f, 0, 0}, {0.5f, 1, 1}));
            addInstance(update, quad, bright, placed({0.5f, 0, 0}, {0.5f, 1, 1}));
            prRenderUpdateCommit(update);
            const float exposures[] = {1.0f / 400, 1.0f / 40000, 0.1f};
            uint64_t serial = 0;
            for (float exposure : exposures) {
                CAPTURE(exposure);
                view.exposure = exposure;
                f.view(view);
                PrRenderMeterReading reading = prRenderMeterRead(f.render, meter);
                CHECK(reading.serial == serial + 1);
                serial = reading.serial;
                CHECK(reading.exposure == exposure);
                CHECK(reading.coverage == doctest::Approx(1));
                CHECK(reading.luminance == doctest::Approx(400).epsilon(0.01));
                CHECK(reading.ev100 == doctest::Approx(prRenderEv100FromLuminance(400)).epsilon(0.002));
            }
        }
        SUBCASE("the background has no light, and the brightest tenth does not count") {
            // A quad of 100 nits over a quarter of the view, and a sliver of 1600 nits that is a sixteenth of it,
            // against no environment.
            PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
            addInstance(update, quad, dim, placed({0, 0, 0}, {0.5f, 0.5f, 1}));
            addInstance(update, quad, bright, placed({0.5f, 0.75f, 0.1f}, {0.5f, 0.125f, 1}));
            prRenderUpdateCommit(update);
            view.exposure = 1.0f / 100;
            f.view(view);
            PrRenderMeterReading reading = prRenderMeterRead(f.render, meter);
            // The sliver lies outside the quad, so a fifth of what has light is bright, which is more than a tenth:
            // part of it counts. A quarter plus a sixteenth of the view has light.
            CHECK(reading.coverage == doctest::Approx(0.25 + 0.0625).epsilon(0.02));
            double brightShare = 0.0625 / 0.3125;
            double counted = brightShare - 0.1;
            double expected = (0.7 * 6.643856 + counted * 10.643856) / (0.7 + counted);
            CHECK(prF32Log2(reading.luminance) == doctest::Approx(expected).epsilon(0.005));
        }
        SUBCASE("a view of nothing") {
            view.exposure = 1;
            f.view(view);
            PrRenderMeterReading reading = prRenderMeterRead(f.render, meter);
            CHECK(reading.serial == 1);
            CHECK(reading.coverage == 0);
            CHECK(reading.luminance == 0);
        }
        prRenderMeterDestroy(f.render, meter);
        prRenderSceneDestroy(f.render, scene);
        // A destroyed meter has no reading.
        f.frame();
        CHECK(prRenderMeterRead(f.render, meter).serial == 0);
    });
}

TEST_CASE("a frame renders with resources whose data has not arrived") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrRenderMesh mesh = prRenderMeshCreate(f.render);
        PrRenderTexture texture = prRenderTextureCreate(f.render);
        f.samplers.set(texture.id, prGpuSamplerDescDefault(PrGpuFilter_Nearest, PrGpuAddress_Repeat));
        PrRenderMaterial material = prRenderMaterialCreate(f.render);
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        addInstance(update, mesh, material, placed({0, 0, 0}));
        prRenderUpdateCommit(update);
        PrRenderEnvironment environment = prRenderEnvironmentCreate(f.render);
        setEnvironment(f, scene, environment);
        ViewDesc view = frontView(scene);

        // The instance exists, and is not drawn while its mesh has no data. The environment has no light yet, so the
        // view shows black.
        Image dark = f.view(view);
        CHECK(prRenderSceneInstanceCount(f.render, scene) == 1);
        CHECK_FALSE(prRenderMeshIsReady(f.render, mesh));
        CHECK_FALSE(prRenderEnvironmentIsReady(f.render, environment));
        CHECK(prRenderEnvironmentInfo(f.render, environment).texture.id == 0);
        CHECK(near(dark.at(kCenter, kCenter), {0, 0, 0}, 0));

        // With light, the environment is the view's background.
        CubeTexels even = cubeOf(1, [](PrVec3) { return PrVec3{0.5f, 0.5f, 0.5f}; });
        PrRenderRadianceImage faces[6];
        for (uint32_t face = 0; face < 6; ++face) {
            const uint8_t* data = reinterpret_cast<const uint8_t*>(even.at(face, 0, 0));
            faces[face] = {.pixels = {data, 3 * sizeof(float), {1, 1}}, .channels = 3};
        }
        REQUIRE(prRenderEnvironmentSetCube(f.render, environment, faces) == PrStatus_Ok);
        CHECK_FALSE(prRenderEnvironmentIsReady(f.render, environment));
        Image empty = f.view(view);
        CHECK(prRenderEnvironmentIsReady(f.render, environment));
        CHECK(near(empty.at(kCenter, kCenter), {0.5f, 0.5f, 0.5f}, 1e-4f));

        // With data, the mesh is drawn with the neutral material, since its own is not set: a rough gray under the
        // environment.
        Array<FixtureVertex> vertices;
        for (uint32_t i = 0; i < 4; ++i) {
            FixtureVertex v;
            v.position = {i % 2 == 0 ? -1.0f : 1.0f, i < 2 ? 1.0f : -1.0f, 0};
            v.normal = {0, 0, 1};
            v.uv0 = {float(i % 2), float(i / 2)};
            vertices.push(v);
        }
        const uint32_t kSquare[6] = {0, 2, 3, 0, 3, 1};
        Array<uint32_t> indices;
        for (uint32_t index : kSquare)
            indices.push(index);
        PrRenderMeshPart part{.indexCount = 6};
        setMesh(f, mesh, vertices, indices, &part, 1);
        Image neutral = f.view(view);
        CHECK(prRenderMeshIsReady(f.render, mesh));
        const float* gray = neutral.at(kCenter, kCenter);
        CHECK(gray[0] > 0.2f);
        CHECK(gray[0] < 0.3f);
        CHECK(gray[0] == gray[1]);

        // A material whose texture has no texels reads the texture as white, and shows the texture's color once it has
        // texels.
        PrRenderUnlitMaterial unlit = prRenderUnlitMaterialDefault();
        unlit.color = {1, 0.5f, 0.25f, 1};
        unlit.colorTexture = useOf(f, texture);
        prRenderMaterialSetUnlit(f.render, material, &unlit);
        Image untextured = f.view(view);
        CHECK_FALSE(prRenderTextureIsReady(f.render, texture));
        CHECK(near(untextured.at(kCenter, kCenter), {1, 0.5f, 0.25f}, 1e-3f));
        const uint8_t texel[4] = {0, 255, 255, 255};
        PrRenderTextureData texels{.format = PrGpuFormat_Rgba8, .extent = {1, 1}, .levelCount = 1, .levels = {{texel, 0}}};
        REQUIRE(prRenderTextureSetData(f.render, texture, &texels) == PrStatus_Ok);
        Image textured = f.view(view);
        CHECK(prRenderTextureIsReady(f.render, texture));
        CHECK(near(textured.at(kCenter, kCenter), {0, 0.5f, 0.25f}, 1e-3f));

        // Destroyed resources stop being drawn, and the frame still renders.
        prRenderTextureDestroy(f.render, texture);
        CHECK(near(f.view(view).at(kCenter, kCenter), {1, 0.5f, 0.25f}, 1e-3f));
        prRenderMaterialDestroy(f.render, material);
        CHECK(f.view(view).at(kCenter, kCenter)[0] < 0.3f);
        prRenderMeshDestroy(f.render, mesh);
        CHECK(near(f.view(view).at(kCenter, kCenter), {0.5f, 0.5f, 0.5f}, 0));
    });
}

TEST_SUITE_END();

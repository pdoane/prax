// Stages: their sphere, their ground, their light and their exposure, on each of the tests' devices.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/float.h"
#include "pr/gltf.h"
#include "pr/gpu_select.h"
#include "pr/model.h"
#include "pr/model_gltf.h"
#include "pr/render.h"
#include "pr/render_exposure.h"
#include "pr/render_forward.h"
#include "pr/render_frame.h"
#include "pr/render_gbuffer.h"
#include "pr/render_scene.h"
#include "pr/render_visbuffer.h"
#include "pr/stage.h"
#include "pr/texture.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A triangle from (-1, 0, 0) to (1, 0, 0) and (0, 2, 0), as glTF JSON with its buffer in a data URI. With `lit`, a
// point light of 100 candela stands 3 meters above the origin.
String triangleAsset(bool lit = false) {
    String json(R"({"asset":{"version":"2.0"},"scene":0,)");
    if (lit) {
        json.append(R"("scenes":[{"nodes":[0,1]}],"nodes":[{"mesh":0},)");
        json.append(R"({"translation":[0,3,0],"extensions":{"KHR_lights_punctual":{"light":0}}}],)");
        json.append(R"("extensionsUsed":["KHR_lights_punctual"],)");
        json.append(R"("extensions":{"KHR_lights_punctual":{"lights":[{"type":"point","intensity":100}]}},)");
    } else {
        json.append(R"("scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)");
    }
    json.append(R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],)");
    json.append(R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)");
    json.append(R"("min":[-1,0,0],"max":[1,2,0]}],"bufferViews":[{"buffer":0,"byteLength":36}],)");
    json.append(R"("buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,)");
    json.append(R"(AACAvwAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAEAAAAAA"}]})");
    return json;
}

// A model of `json`, its glTF document, and one placement of it in `scene`.
struct Asset {
    PrGltf* gltf = nullptr;
    PrModel* model = nullptr;
    PrModelPlacement* placement = nullptr;

    Asset(Fixture& f, PrRenderScene scene, PrStringView json) {
        PrBlob* blob = prBlobCopy(PrByteView{reinterpret_cast<const uint8_t*>(json.data), json.size});
        REQUIRE(prGltfCreate(blob, nullptr, &gltf) == PrStatus_Ok);
        prBlobRelease(blob);
        model = prModelCreate(prModelGltfSourceCreate(gltf, nullptr), nullptr);
        prModelPopulate(model, f.render);
        PrModelPlacementDesc desc = prModelPlacementDescDefault(scene);
        placement = prModelPlacementCreate(model, &desc);
        prModelWait(model);
        prModelUpdate(model);
    }

    ~Asset() {
        prModelPlacementDestroy(placement);
        prModelDestroy(model);
        prGltfDestroy(gltf);
    }
};

// Returns an equirectangular image of Rgba32F with a sky of radiance 2 and, toward `toSun`, a sun of radiance 60000 and
// an angular radius of 0.03, which holds about three quarters of the image's light. `irradiance` receives the light
// that the sun's pixels hold above the sky on a plane that faces the sun, summed over the image.
const PrTextureSource* sunnySky(PrVec3 toSun, float* irradiance) {
    constexpr uint32_t kWidth = 512;
    constexpr uint32_t kHeight = 256;
    constexpr double kPi = 3.14159265358979323846;
    Array<float> texels(kWidth * kHeight * 4);
    double sum = 0;
    for (uint32_t y = 0; y < kHeight; ++y) {
        double latitude = kPi / 2 - kPi * (double(y) + 0.5) / kHeight;
        double solidAngle = 2 * kPi / kWidth *
            (prF64Sin(kPi / 2 - kPi * double(y) / kHeight) - prF64Sin(kPi / 2 - kPi * double(y + 1) / kHeight));
        for (uint32_t x = 0; x < kWidth; ++x) {
            double longitude = kPi - (double(x) + 0.5) * 2 * kPi / kWidth;
            PrVec3 d{
                float(prF64Sin(longitude) * prF64Cos(latitude)), float(prF64Sin(latitude)),
                float(prF64Cos(longitude) * prF64Cos(latitude)),
            };
            bool sun = prF32Acos(prF32Clamp(prVec3Dot(d, toSun), -1, 1)) <= 0.03f;
            float radiance = sun ? 60000.0f : 2.0f;
            if (sun)
                sum += 59998 * double(prVec3Dot(d, toSun)) * solidAngle;
            float* to = &texels[(y * kWidth + x) * 4];
            to[0] = radiance;
            to[1] = radiance;
            to[2] = radiance;
            to[3] = 1;
        }
    }
    *irradiance = float(sum);
    PrTextureDesc desc = prTextureDesc2d(PrGpuFormat_Rgba32F, {kWidth, kHeight}, PrTextureAlpha_None);
    return prTextureSourceCreatePixels(&desc,
        PrPixelView{reinterpret_cast<const uint8_t*>(texels.begin()), kWidth * 4 * sizeof(float), {kWidth, kHeight}});
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("stage" * doctest::skip(!gpuTests()));

TEST_CASE("a stage frames what it presents, puts the ground under it, and lights it by the sky") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrStage* stage = prStageCreate(f.render, scene, nullptr);
        PrSphere sphere{};
        CHECK_FALSE(prStageSphere(stage, &sphere));
        uint64_t revision = prStageRevision(stage);
        {
            Asset asset(f, scene, triangleAsset());
            prStageAdd(stage, asset.placement);
            prStageUpdate(stage, 0);
            REQUIRE(prStageSphere(stage, &sphere));
            CHECK(prStageRevision(stage) != revision);
            // The box from (-1, 0, 0) to (1, 2, 0) has its center at (0, 1, 0) and half its diagonal as the radius.
            CHECK(prF32Abs(sphere.center.y - 1) < 1e-5f);
            CHECK(prF32Abs(sphere.radius - prF32Sqrt(2)) < 1e-5f);
            // A revision stays while the sphere does.
            revision = prStageRevision(stage);
            prStageUpdate(stage, 0);
            CHECK(prStageRevision(stage) == revision);
            // The asset brings no light, so the stage lights it by the sky, whose sun casts the shadows.
            CHECK(prStageEnvironment(stage) == PrStageEnvironment_Stage);
            CHECK(prStageEmission(stage) == PrRenderEmission_Display);
            f.view(frontView(scene));
            PrStageFrame frame{};
            prStageFrame(stage, f.graph, nullptr, &frame);
            // The stage's scene is the light set, which holds the sun.
            CHECK(frame.lights.id == scene.id);
            PrRenderFrameLights lights = prRenderSceneFrameLights(f.render, frame.lights);
            REQUIRE(lights.count == 1);
            CHECK(lights.lights[0].castsShadows);
            CHECK(lights.shadowCaster == 0);
            CHECK(frame.environment.levels > 1);
            // A clear day's daylight exposes about as photographers' sunny sixteen says, at EV100 15.
            CHECK(frame.ev100 > 13);
            CHECK(frame.ev100 < 16.5f);
            CHECK(prF32Abs(frame.exposure - prRenderExposureFromEv100(frame.ev100)) < 1e-6f);
            // The scene holds the model's triangle and the ground.
            CHECK(prRenderSceneInstanceCount(f.render, scene) == 2);
            // A manual exposure is the lighting's, and no environment lights nothing.
            PrStageLighting lighting = prStageLightingDefault();
            lighting.exposure = PrStageExposure_Manual;
            lighting.ev100 = 9;
            lighting.environment = PrStageEnvironment_None;
            prStageSetLighting(stage, &lighting);
            prStageUpdate(stage, 0);
            f.view(frontView(scene));
            prStageFrame(stage, f.graph, nullptr, &frame);
            CHECK(frame.ev100 == 9);
            CHECK(prRenderSceneFrameLights(f.render, frame.lights).count == 0);
            prStageRemove(stage, asset.placement);
        }
        prStageDestroy(stage);
        f.view(frontView(scene));
        CHECK(prRenderSceneInstanceCount(f.render, scene) == 0);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a stage lights an asset that brings lights by them, and exposes the view by their light") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrStage* stage = prStageCreate(f.render, scene, nullptr);
        {
            Asset asset(f, scene, triangleAsset(true));
            prStageAdd(stage, asset.placement);
            prStageUpdate(stage, 0);
            // The asset's light is all that lights it, in its own unit, with no environment and no sun.
            CHECK(prStageEnvironment(stage) == PrStageEnvironment_None);
            CHECK(prStageEmission(stage) == PrRenderEmission_Luminance);
            f.view(frontView(scene));
            PrStageFrame frame{};
            prStageFrame(stage, f.graph, nullptr, &frame);
            PrRenderFrameLights lights = prRenderSceneFrameLights(f.render, frame.lights);
            REQUIRE(lights.count == 1);
            CHECK_FALSE(lights.lights[0].castsShadows);
            CHECK(lights.shadowCaster == kPrRenderNoLight);
            // The light is 2 meters from the sphere's center, so it gives 25 lux there.
            CHECK(prF32Abs(frame.ev100 - prRenderEv100FromIlluminance(25)) < 0.1f);
            // Its scale follows the lighting's stops.
            PrStageLighting lighting = prStageLightingDefault();
            lighting.lightStops = 1;
            prStageSetLighting(stage, &lighting);
            prStageUpdate(stage, 0);
            prModelUpdate(asset.model);
            f.view(frontView(scene));
            prStageFrame(stage, f.graph, nullptr, &frame);
            CHECK(prF32Abs(frame.ev100 - prRenderEv100FromIlluminance(50)) < 0.1f);
            prStageRemove(stage, asset.placement);
        }
        prStageDestroy(stage);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a stage exposes the view by the light that a light of an area gives the plane that faces it") {
    // A square of 1 m by 1 m of 100 nits, 1 m above the middle of the stage's sphere and facing down, gives the plane
    // under it its luminance times the integral of the cosines over the distance squared, which the test sums.
    constexpr double kLuminance = 100;
    constexpr uint32_t kSteps = 400;
    double illuminance = 0;
    for (uint32_t i = 0; i < kSteps; ++i) {
        for (uint32_t j = 0; j < kSteps; ++j) {
            double x = (i + 0.5) / kSteps - 0.5;
            double z = (j + 0.5) / kSteps - 0.5;
            double d2 = x * x + 1 + z * z;
            illuminance += kLuminance / (d2 * d2) / (kSteps * kSteps);
        }
    }
    onEachDevice([&](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrStage* stage = prStageCreate(f.render, scene, nullptr);
        {
            Asset asset(f, scene, triangleAsset(true));
            prStageAdd(stage, asset.placement);
            PrRenderLightDesc square = prRenderLightDescDefault();
            square.kind = PrRenderLightKind_Rect;
            square.intensity = float(kLuminance);
            square.position = {0, 2, 0};
            square.direction = {0, -1, 0};
            square.axes[0] = {0.5f, 0, 0};
            square.axes[1] = {0, 0, 0.5f};
            PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
            PrRenderLight light = prRenderLightAdd(update, &square);
            prRenderUpdateCommit(update);
            prStageUpdate(stage, 0);
            f.view(frontView(scene));
            PrStageFrame frame{};
            prStageFrame(stage, f.graph, nullptr, &frame);
            // The asset's point light gives the same plane 25 lux.
            CHECK(prF32Abs(frame.ev100 - prRenderEv100FromIlluminance(float(25 + illuminance))) < 0.01f);
            update = prRenderUpdateBegin(f.render, scene);
            prRenderLightRemove(update, light);
            prRenderUpdateCommit(update);
            prStageRemove(stage, asset.placement);
        }
        prStageDestroy(stage);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_CASE("a stage lights with the sun of an environment's image as a light, and hands a tracer the whole image") {
    onEachDevice([](Fixture& f) {
        PrRenderScene scene = prRenderSceneCreate(f.render);
        PrStage* stage = prStageCreate(f.render, scene, nullptr);
        Asset asset(f, scene, triangleAsset());
        prStageAdd(stage, asset.placement);
        PrVec3 toSun = prVec3Normalize(PrVec3{0.3f, 0.8f, 0.5f});
        float expected = 0;
        const PrTextureSource* sky = sunnySky(toSun, &expected);
        prStageSetEnvironment(stage, sky);
        prTextureSourceRelease(sky);
        // The environment arrives in a frame, and the sun's light in the frame after the update that sees it.
        for (uint32_t i = 0; i < 3; ++i) {
            prStageUpdate(stage, 0);
            f.view(frontView(scene));
        }
        PrStageFrame frame{};
        prStageFrame(stage, f.graph, nullptr, &frame);
        // The light set is the stage's own: the sun, which casts the shadows, before the scene's lights.
        CHECK(frame.lights.id != scene.id);
        PrRenderFrameLights lights = prRenderSceneFrameLights(f.render, frame.lights);
        REQUIRE(lights.count == 1);
        CHECK(lights.shadowCaster == 0);
        CHECK(prVec3Dot(prVec3Normalize(lights.lights[0].direction), toSun) < -0.9999f);
        CHECK(prF32Abs(lights.lights[0].angularRadius - 0.03f) < 0.006f);
        // The sun's irradiance: what its pixels hold above the sky, which the residual keeps there.
        CHECK(prF32Abs(lights.lights[0].color.x - expected) < expected * 0.01f);
        // The frame lights with the residual, whose background draws the sun's disc, and a tracer takes the whole image
        // and the scene's lights, which hold no sun.
        CHECK(frame.environment.sunSine > 0);
        CHECK(frame.environment.irradiance[0].x < frame.tracedEnvironment.irradiance[0].x * 0.5f);
        CHECK(frame.tracedEnvironment.sunSine == 0);
        CHECK(frame.tracedLights.id == scene.id);
        CHECK(prRenderSceneFrameLights(f.render, frame.tracedLights).count == 0);
        // A light that the scene gains is in the stage's light set from the next frame, after the sun.
        PrRenderUpdate* update = prRenderUpdateBegin(f.render, scene);
        PrRenderLightDesc point = prRenderLightDescDefault();
        point.kind = PrRenderLightKind_Point;
        PrRenderLight added = prRenderLightAdd(update, &point);
        prRenderUpdateCommit(update);
        f.view(frontView(scene));
        lights = prRenderSceneFrameLights(f.render, frame.lights);
        REQUIRE(lights.count == 2);
        CHECK(lights.lights[1].kind == PrRenderLightKind_Point);
        update = prRenderUpdateBegin(f.render, scene);
        prRenderLightRemove(update, added);
        prRenderUpdateCommit(update);
        // Without the environment's sun, the frame lights with the whole image and the scene's lights.
        PrStageLighting lighting = prStageLightingDefault();
        lighting.environmentSun = false;
        prStageSetLighting(stage, &lighting);
        prStageUpdate(stage, 0);
        f.view(frontView(scene));
        prStageFrame(stage, f.graph, nullptr, &frame);
        CHECK(frame.lights.id == scene.id);
        CHECK(frame.environment.sunSine == 0);
        CHECK(frame.environment.irradiance[0].x == frame.tracedEnvironment.irradiance[0].x);
        prStageRemove(stage, asset.placement);
        prStageDestroy(stage);
        prRenderSceneDestroy(f.render, scene);
    });
}

TEST_SUITE_END();

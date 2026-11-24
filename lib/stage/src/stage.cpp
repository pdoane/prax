// Stages: the ground, the light, the exposure and the sphere of a presentation of models.

#include "pr/stage.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/render_environment.h"
#include "pr/render_exposure.h"
#include "pr/render_probes.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"

namespace pr_impl {

namespace {

// How far the ground reaches to each side of what the stage presents, as a multiple of the sphere's radius: far enough
// that its edge lies within a few pixels of the horizon, where the sky's own ground of the same albedo takes over.
constexpr float kGroundReach = 300;

// The probe volume that a stage fits to what it presents: probes about a sixteenth of the box's longest side apart, at
// most kMaxProbes of them, of which each frame updates kProbeBudget with kProbeRays rays each. Every probe is then
// updated once in each ceil(probes / kProbeBudget) frames, a few frames for a model and up to a dozen for a room. While
// the volume settles, each frame updates kProbeSettleBudget: on the OpenPBR playground, a frame that updated all 8192
// probes took 115 ms of the GPU.
constexpr uint32_t kMaxProbes = 8192;
constexpr uint32_t kProbeBudget = 1024;
constexpr uint32_t kProbeSettleBudget = 2048;
constexpr uint32_t kProbeRays = 128;

// How fast a metered exposure moves toward its reading: the seconds in which it closes half the difference. It is
// settled once it is within kSettledEv of the reading.
constexpr float kAdaptHalfLife = 0.25f;
constexpr float kSettledEv = 1.0f / 32;

// A placement that the stage presents, and whether its model was described when the stage last framed it.
struct StagePlacement {
    PrModelPlacement* placement;
    bool described;
};

struct Stage {
    PrRender* render;
    PrRenderScene scene;
    PrStageDesc desc;
    PrStageLighting lighting;
    RawArray<StagePlacement> placements;
    bool reframe;                   // a placement came or went, or a model was described

    // The stage's own environment: the sky, or a source in its place.
    PrRenderEnvironment environment;
    bool hasSource;

    // The sky's sun in the scene while the sky lights the stage, or none, and the light that it was set to.
    PrRenderLight sun;
    PrRenderLightDesc sunDesc;

    // The light set of a frame lit with the environment's sun: a scene of the stage's own that includes the lights of
    // `scene`, and the sun's light in it while the environment has a sun, or none, with the light that it was set to.
    PrRenderScene sunLights;
    PrRenderLight environmentSun;
    PrRenderLightDesc environmentSunDesc;

    // The ground's mesh, its material and its instance in the scene.
    PrRenderMesh ground;
    PrRenderMaterial groundMaterial;
    PrRenderInstance groundInstance;
    bool showsGround;
    bool groundDirty;

    // What frames the placements: the box of their bounds, the sphere about it, the height of the ground, and the
    // revision of the sphere.
    PrBox3 bounds;
    PrSphere sphere;
    bool framed;
    float floorY;
    uint64_t revision;

    // The metered exposure: the meter, the EV100 that the stage shows, the reading it moves toward, and the serial of
    // the last reading that it took.
    PrRenderMeter meter;
    float ev100;
    float target;
    bool read;
    uint64_t readSerial;

    // The ray scene of the stage's scene, or none for a renderer that keeps no meshes for rays, which `raysFailed`
    // says.
    PrRenderRayScene* PR_NULLABLE rays;
    bool raysFailed;

    // The probe volume fitted to the bounds as of `probeRevision`, or none. A renderer without a ray scene, or a device
    // without bindless, has none, and `probesFailed` says so.
    PrRenderProbeVolume* PR_NULLABLE volume;
    uint64_t probeRevision;
    bool probesFailed;
};

PrRenderSkyDesc skyOf(const PrStageDesc& desc) {
    PrRenderSkyDesc sky = prRenderSkyDescDefault();
    sky.sunDirection = desc.toSun;
    sky.groundAlbedo = {desc.groundAlbedo, desc.groundAlbedo, desc.groundAlbedo};
    return sky;
}

// Returns what the assets bring of their own light.
PrModelLightingFlags broughtLight(const Stage& s) {
    PrModelLightingFlags flags = 0;
    for (const StagePlacement& p : s.placements.span())
        flags |= prModelLighting(prModelPlacementModel(p.placement));
    return flags;
}

PrStageEnvironment environmentOf(const Stage& s) {
    if (s.lighting.environment != PrStageEnvironment_Auto)
        return s.lighting.environment;
    PrModelLightingFlags brings = broughtLight(s);
    if ((brings & PrModelLightingFlag_Environment) != 0)
        return PrStageEnvironment_Asset;
    if ((brings & PrModelLightingFlag_Lights) != 0)
        return PrStageEnvironment_None;
    return PrStageEnvironment_Stage;
}

PrRenderEmission emissionOf(const Stage& s) {
    if (s.lighting.emission == PrStageEmission_Luminance)
        return PrRenderEmission_Luminance;
    if (s.lighting.emission == PrStageEmission_Display)
        return PrRenderEmission_Display;
    PrModelLightingFlags brings = broughtLight(s);
    bool own = (brings & (PrModelLightingFlag_Environment | PrModelLightingFlag_Lights)) != 0;
    return own ? PrRenderEmission(PrRenderEmission_Luminance) : PrRenderEmission(PrRenderEmission_Display);
}

// Returns true if the sky lights the stage, with its sun.
bool showsSky(const Stage& s) {
    return environmentOf(s) == PrStageEnvironment_Stage && !s.hasSource;
}

// Returns the environment that the frame takes, at the lighting's scale.
PrRenderSceneEnvironment sceneEnvironment(Stage& s) {
    PrRenderSceneEnvironment environment = prRenderSceneEnvironmentDefault(PrRenderEnvironment{});
    PrStageEnvironment chosen = environmentOf(s);
    if (chosen == PrStageEnvironment_Stage)
        environment = prRenderSceneEnvironmentDefault(s.environment);
    for (uint32_t i = 0; chosen == PrStageEnvironment_Asset && i < s.placements.count; ++i) {
        if (prModelPlacementEnvironment(s.placements.data[i].placement, &environment))
            break;
    }
    environment.scale = environment.scale * prF32Exp2(s.lighting.environmentStops);
    return environment;
}

// Frames the placements: the sphere of their bounds through every animation, and the ground's height under them.
void frame(Stage& s) {
    s.reframe = false;
    PrBox3 all{};
    bool any = false;
    for (StagePlacement& p : s.placements.span()) {
        PrBox3 box{};
        if (!prModelPlacementAnimationBounds(p.placement, kPrModelAnimationAll, &box))
            continue;
        all = any ? prBox3Union(all, box) : box;
        any = true;
    }
    PrSphere sphere{{0, 0, 0}, 1};
    if (any)
        sphere = PrSphere{(all.min + all.max) * 0.5f, prF32Max(prVec3Length((all.max - all.min) * 0.5f), 1e-6f)};
    bool changed = any != s.framed || sphere.radius != s.sphere.radius || sphere.center != s.sphere.center;
    s.framed = any;
    s.bounds = all;
    s.sphere = sphere;
    s.floorY = any ? all.min.y : 0;
    if (changed) {
        ++s.revision;
        s.groundDirty = true;
    }
}

// Gives the ground its data: a square under the placements.
void setGround(Stage& s) {
    s.groundDirty = false;
    float reach = s.sphere.radius * kGroundReach;
    PrVec3 c = s.sphere.center;
    PrRenderGeometryVertex vertices[4];
    for (uint32_t i = 0; i < 4; ++i) {
        PrVec3 corner{c.x + (i % 2 == 0 ? -reach : reach), s.floorY, c.z + (i < 2 ? -reach : reach)};
        vertices[i] = prRenderGeometryVertexPack(corner, {0, 1, 0}, {0, 0, 0}, 1);
    }
    const uint32_t indices[6] = {0, 2, 1, 1, 2, 3};
    PrRenderMeshPart part{.indexCount = 6};
    // The ground's material samples no texture, so the ground has no attributes, and its draw reads their fallbacks.
    PrRenderMeshData data{
        .geometry = vertices,
        .vertexCount = 4,
        .indices = indices,
        .indexCount = 6,
        .parts = &part,
        .partCount = 1,
    };
    prRenderMeshSetData(s.render, s.ground, &data);
}

// The ground receives the shadows and casts none, so the shadow map covers what the stage presents alone.
uint32_t groundVisibility(const Stage& s) {
    return s.showsGround && s.framed ? ~kPrRenderVisibilityShadow : 0;
}

void setGroundMask(Stage& s) {
    PrRenderUpdate* update = prRenderUpdateBegin(s.render, s.scene);
    prRenderInstanceSetMasks(update, s.groundInstance, PrRenderMobilityFlags(0), groundVisibility(s));
    prRenderUpdateCommit(update);
}

// Returns the sky's sun as a light, at the environment's scale.
PrRenderLightDesc sunOf(const Stage& s) {
    PrRenderSkyDesc sky = skyOf(s.desc);
    PrRenderLightDesc sun = prRenderLightDescDefault();
    sun.direction = -prVec3Normalize(s.desc.toSun);
    sun.color = prRenderSkySunIrradiance(&sky);
    sun.intensity = prF32Exp2(s.lighting.environmentStops);
    if ((s.lighting.excluded & PrStageSourceFlag_Sun) != 0)
        sun.intensity = 0;
    sun.castsShadows = true;
    return sun;
}

// Puts the sky's sun in the scene while the sky lights the stage, with its light at the lighting's scale, and takes it
// out otherwise.
void setSun(Stage& s) {
    bool shown = showsSky(s);
    PrRenderLightDesc sun = sunOf(s);
    bool same = sun.direction == s.sunDesc.direction && sun.color == s.sunDesc.color &&
        sun.intensity == s.sunDesc.intensity;
    if (shown && s.sun.id != 0 && same)
        return;
    if (!shown && s.sun.id == 0)
        return;
    PrRenderUpdate* update = prRenderUpdateBegin(s.render, s.scene);
    if (!shown) {
        prRenderLightRemove(update, s.sun);
        s.sun = PrRenderLight{};
    } else if (s.sun.id == 0) {
        s.sun = prRenderLightAdd(update, &sun);
    } else {
        prRenderLightSet(update, s.sun, &sun);
    }
    s.sunDesc = sun;
    prRenderUpdateCommit(update);
}

// Puts the environment's sun in the stage's light set while the lighting asks for it and the environment has one, with
// its light at the environment's scale, and takes it out otherwise.
void setEnvironmentSun(Stage& s) {
    PrRenderSceneEnvironment environment = sceneEnvironment(s);
    PrRenderSun sun{};
    bool shown = s.lighting.environmentSun && environment.environment.id != 0 &&
        prRenderEnvironmentSun(s.render, environment.environment, &sun);
    PrRenderLightDesc light = shown ? prRenderLightDescFromSun(&sun, &environment) : PrRenderLightDesc{};
    if ((s.lighting.excluded & PrStageSourceFlag_Sun) != 0)
        light.intensity = 0;
    const PrRenderLightDesc& was = s.environmentSunDesc;
    bool same = light.direction == was.direction && light.color == was.color &&
        light.angularRadius == was.angularRadius && light.intensity == was.intensity;
    if (shown == (s.environmentSun.id != 0) && same)
        return;
    PrRenderUpdate* update = prRenderUpdateBegin(s.render, s.sunLights);
    if (!shown) {
        prRenderLightRemove(update, s.environmentSun);
        s.environmentSun = PrRenderLight{};
    } else if (s.environmentSun.id == 0) {
        s.environmentSun = prRenderLightAdd(update, &light);
    } else {
        prRenderLightSet(update, s.environmentSun, &light);
    }
    s.environmentSunDesc = light;
    prRenderUpdateCommit(update);
}

// Returns the frame's ray scene, which the call makes the first time, or null if the renderer keeps no meshes for rays.
const PrRenderRayFrame* PR_NULLABLE rayFrame(Stage& s, PrGpuGraph* graph, const PrRenderContentFrame* PR_NULLABLE meshes) {
    if (s.raysFailed)
        return nullptr;
    if (s.rays == nullptr && prRenderRaySceneCreate(s.render, s.scene, &s.rays) != PrStatus_Ok) {
        s.raysFailed = true;
        return nullptr;
    }
    return prRenderRaySceneFrame(s.rays, graph, meshes);
}

// Returns the frame's probe volume, which the call fits to the placements again if their bounds changed, or null if the
// lighting turns it off or the renderer and the device allow none.
const PrRenderProbeFrame* PR_NULLABLE probeFrame(Stage& s, PrGpuGraph* graph, const PrStageFrame& frame) {
    if (!s.lighting.probes || !s.framed || s.probesFailed || frame.rays == nullptr)
        return nullptr;
    if (s.volume == nullptr || s.probeRevision != s.revision) {
        prRenderProbeVolumeDestroy(s.volume);
        s.volume = nullptr;
        PrVec3 size = s.bounds.max - s.bounds.min;
        float longest = prF32Max(prF32Max(size.x, size.y), prF32Max(size.z, 1e-3f));
        PrRenderProbeVolumeDesc desc = prRenderProbeVolumeDescFromBox(s.bounds, longest / 16, kMaxProbes);
        PrRenderProbeOptions options = prRenderProbeOptionsDefault();
        options.budget = kProbeBudget;
        options.settleBudget = kProbeSettleBudget;
        options.rays = kProbeRays;
        if (prRenderProbeVolumeCreate(s.render, s.desc.probeShaders, &desc, &options, &s.volume) != PrStatus_Ok) {
            s.probesFailed = true;
            return nullptr;
        }
        s.probeRevision = s.revision;
    }
    PrRenderProbeFrameDesc desc = prRenderProbeFrameDescDefault();
    desc.rays = frame.rays;
    desc.lights = frame.lights;
    desc.environment = frame.environment;
    desc.time = frame.time;
    desc.exposure = frame.exposure;
    return prRenderProbeVolumeFrame(s.volume, graph, &desc);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrStage : Stage {};

PrStageLighting prStageLightingDefault(void) {
    return PrStageLighting{.ev100 = 15, .probes = true, .environmentSun = true};
}

PrStageDesc prStageDescDefault(void) {
    return PrStageDesc{.toSun = {0.6f, 0.9f, 0.7f}, .showsGround = true, .groundAlbedo = kPrStageGroundAlbedo};
}

PrStage* prStageCreate(PrRender* render, PrRenderScene scene, const PrStageDesc* PR_NULLABLE desc) {
    PrStage* stage = allocZeroed<PrStage>();
    Stage& s = *stage;
    s.render = render;
    s.scene = scene;
    s.desc = desc != nullptr ? *desc : prStageDescDefault();
    s.lighting = prStageLightingDefault();
    s.showsGround = s.desc.showsGround;
    s.sphere = PrSphere{{0, 0, 0}, 1};
    s.environment = prRenderEnvironmentCreate(render);
    PrRenderSkyDesc sky = skyOf(s.desc);
    prRenderEnvironmentSetSky(render, s.environment, &sky);
    s.ground = prRenderMeshCreate(render);
    s.groundMaterial = prRenderMaterialCreate(render);
    PrRenderKhronosPbrMaterial matte = prRenderKhronosPbrMaterialDefault();
    float albedo = s.desc.groundAlbedo;
    matte.baseColor = {albedo, albedo, albedo, 1};
    matte.metallic = 0;
    prRenderMaterialSetKhronosPbr(render, s.groundMaterial, &matte);
    s.sunLights = prRenderSceneCreate(render);
    PrRenderUpdate* included = prRenderUpdateBegin(render, s.sunLights);
    prRenderSceneIncludeLights(included, scene);
    prRenderUpdateCommit(included);
    PrRenderUpdate* update = prRenderUpdateBegin(render, scene);
    PrRenderInstanceDesc ground = prRenderInstanceDescDefault(s.ground);
    ground.materials = &s.groundMaterial;
    ground.materialCount = 1;
    ground.visibility = 0;
    s.groundInstance = prRenderInstanceAdd(update, &ground);
    prRenderUpdateCommit(update);
    s.reframe = true;
    return stage;
}

void prStageDestroy(PrStage* PR_NULLABLE stage) {
    if (stage == nullptr)
        return;
    Stage& s = *stage;
    prRenderProbeVolumeDestroy(s.volume);
    prRenderRaySceneDestroy(s.rays);
    PrRenderUpdate* update = prRenderUpdateBegin(s.render, s.scene);
    prRenderInstanceRemove(update, s.groundInstance);
    if (s.sun.id != 0)
        prRenderLightRemove(update, s.sun);
    prRenderUpdateCommit(update);
    prRenderMeshDestroy(s.render, s.ground);
    prRenderMaterialDestroy(s.render, s.groundMaterial);
    prRenderEnvironmentDestroy(s.render, s.environment);
    prRenderSceneDestroy(s.render, s.sunLights);
    s.placements.reset();
    prMemoryFree(stage);
}

void prStageAdd(PrStage* stage, PrModelPlacement* placement) {
    stage->placements.push(StagePlacement{.placement = placement});
    stage->reframe = true;
}

void prStageRemove(PrStage* stage, PrModelPlacement* placement) {
    for (uint32_t i = 0; i < stage->placements.count; ++i) {
        if (stage->placements.data[i].placement == placement) {
            stage->placements.erase(i);
            stage->reframe = true;
            return;
        }
    }
}

void prStageSetLighting(PrStage* stage, const PrStageLighting* lighting) {
    PR_ASSERT(lighting->environment < PrStageEnvironment_Count && lighting->exposure < PrStageExposure_Count);
    PR_ASSERT(lighting->emission < PrStageEmission_Count);
    // A metered exposure starts again from the light when it is chosen.
    if (lighting->exposure != stage->lighting.exposure)
        stage->read = false;
    stage->lighting = *lighting;
}

PrStageLighting prStageLighting(const PrStage* stage) {
    return stage->lighting;
}

PrStageEnvironment prStageEnvironment(const PrStage* stage) {
    return environmentOf(*stage);
}

PrRenderEmission prStageEmission(const PrStage* stage) {
    return emissionOf(*stage);
}

void prStageSetEnvironment(PrStage* stage, const PrTextureSource* PR_NULLABLE source) {
    Stage& s = *stage;
    s.hasSource = source != nullptr;
    if (source != nullptr) {
        prRenderEnvironmentSetSource(s.render, s.environment, source);
        return;
    }
    PrRenderSkyDesc sky = skyOf(s.desc);
    prRenderEnvironmentSetSky(s.render, s.environment, &sky);
}

void prStageSetGround(PrStage* stage, bool shows) {
    if (stage->showsGround == shows)
        return;
    stage->showsGround = shows;
    setGroundMask(*stage);
}

void prStageSetMeter(PrStage* stage, PrRenderMeter meter) {
    stage->meter = meter;
    stage->read = false;
    stage->readSerial = 0;
}

void prStageUpdate(PrStage* stage, float seconds) {
    Stage& s = *stage;
    for (StagePlacement& p : s.placements.span()) {
        bool described = prModelSource(prModelPlacementModel(p.placement)) != nullptr;
        s.reframe = s.reframe || described != p.described;
        p.described = described;
    }
    bool wasFramed = s.framed;
    if (s.reframe)
        frame(s);
    if (s.groundDirty && s.framed)
        setGround(s);
    if (wasFramed != s.framed)
        setGroundMask(s);
    setSun(s);
    setEnvironmentSun(s);
    // The models' emission and the assets' lights follow the lighting.
    PrRenderEmission emission = emissionOf(s);
    float scale = (s.lighting.excluded & PrStageSourceFlag_Lights) != 0 ? 0 : prF32Exp2(s.lighting.lightStops);
    for (const StagePlacement& p : s.placements.span()) {
        PrModel* model = prModelPlacementModel(p.placement);
        prModelSetEmission(model, emission);
        for (uint32_t i = 0; i < prModelLightCount(model); ++i)
            prModelPlacementSetLightScale(p.placement, i, scale);
    }
    // A metered exposure takes each new reading, and moves toward it.
    if (s.lighting.exposure != PrStageExposure_Meter || s.meter.id == 0)
        return;
    PrRenderMeterReading reading = prRenderMeterRead(s.render, s.meter);
    if (reading.serial > s.readSerial) {
        s.readSerial = reading.serial;
        // A view of nothing that has light keeps the exposure that it had.
        if (reading.coverage > 0) {
            if (!s.read)
                s.ev100 = reading.ev100;
            s.target = reading.ev100;
            s.read = true;
        }
    }
    if (s.read) {
        float ev100 = prRenderEv100Adapt(s.ev100, s.target, seconds, kAdaptHalfLife);
        s.ev100 = prF32Abs(ev100 - s.target) < kSettledEv ? s.target : ev100;
    }
}

void prStageFrame(PrStage* stage, PrGpuGraph* graph, const PrRenderContentFrame* PR_NULLABLE meshes, PrStageFrame* out) {
    Stage& s = *stage;
    *out = PrStageFrame{.lights = s.scene, .tracedLights = s.scene};
    PrRenderFrameLights lights = prRenderSceneFrameLights(s.render, s.scene);
    PrRenderSceneEnvironment environment = sceneEnvironment(s);
    out->tracedEnvironment = prRenderFrameEnvironmentFromScene(s.render, &environment, PrRenderEnvironmentPart_Whole);
    out->environment = out->tracedEnvironment;
    // The light set holds the sun from the frame on which its light was set, and the residual goes with it.
    if (s.environmentSun.id != 0 && prRenderSceneLightCount(s.render, s.sunLights) != 0) {
        out->lights = s.sunLights;
        out->environment = prRenderFrameEnvironmentFromScene(s.render, &environment, PrRenderEnvironmentPart_Residual);
    }
    if ((s.lighting.excluded & PrStageSourceFlag_Environment) != 0)
        out->environment = prRenderFrameEnvironmentBlack(s.render);
    if ((s.lighting.excluded & (PrStageSourceFlag_Sun | PrStageSourceFlag_Environment)) != 0) {
        out->tracedLights = out->lights;
        out->tracedEnvironment = out->environment;
    }
    out->time = prRenderSceneTime(s.render, s.scene);
    // The meter reads the whole environment and the scene's lights, which hold the sun's light as the split does.
    float light = prRenderEv100FromIlluminance(
        prRenderIlluminance(s.render, lights.lights, lights.count, &environment, s.sphere.center));
    out->ev100 = light;
    if (s.lighting.exposure == PrStageExposure_Manual)
        out->ev100 = s.lighting.ev100;
    else if (s.lighting.exposure == PrStageExposure_Meter && s.read)
        out->ev100 = s.ev100;
    // A meter that has not read yet starts from the light.
    if (s.lighting.exposure == PrStageExposure_Meter && !s.read)
        s.ev100 = light;
    out->exposure = prRenderExposureFromEv100(out->ev100);
    out->rays = rayFrame(s, graph, meshes);
    out->probes = probeFrame(s, graph, *out);
}

PrStageProbeInfo prStageProbeInfo(const PrStage* stage) {
    if (stage->volume == nullptr)
        return PrStageProbeInfo{};
    return PrStageProbeInfo{
        .active = true,
        .volume = prRenderProbeVolumeInfo(stage->volume),
        .convergence = prRenderProbeVolumeConvergence(stage->volume),
    };
}

bool prStageAdapting(const PrStage* stage) {
    const Stage& s = *stage;
    if (s.volume != nullptr && !prRenderProbeVolumeConvergence(s.volume).converged)
        return true;
    if (s.lighting.exposure != PrStageExposure_Meter || s.meter.id == 0)
        return false;
    PrRenderMeterReading reading = prRenderMeterRead(s.render, s.meter);
    return !s.read || reading.serial > s.readSerial || prF32Abs(s.ev100 - s.target) >= kSettledEv;
}

bool prStageSphere(const PrStage* stage, PrSphere* out) {
    *out = stage->sphere;
    return stage->framed;
}

uint64_t prStageRevision(const PrStage* stage) {
    return stage->revision;
}

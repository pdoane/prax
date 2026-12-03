// What a frame renderer reads of a renderer: its records and their buffers, a scene's draws, lights and uniforms, and
// the passes that every frame renderer shares.

#include "pr/render_frame.h"

#include "pr/float.h"

#include "render/src/render.h"
#include "render/src/render_deform.h"
#include "render/src/render_environment.h"
#include "render/src/render_meter.h"

namespace pr_impl {

namespace {

// Returns the point of the world that a camera's matrix from the world to clip space maps to a point of clip space with
// a w of 1. `inverse` is the inverse of that matrix.
PrVec3 unproject(const PrMatrix4& inverse, float x, float y, float z) {
    const float (*m)[4] = inverse.m;
    float w = m[3][0] * x + m[3][1] * y + m[3][2] * z + m[3][3];
    return PrVec3{
        (m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3]) / w,
        (m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3]) / w,
        (m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3]) / w,
    };
}

// Writes the matrix that maps a point of a camera's target to the direction that the camera sees there. The direction
// at a point runs from the point's place at a depth of one half toward its place at a depth of 1, the near plane. It is
// linear in the point for a perspective and constant for an orthographic camera, so its values at three points give the
// matrix. A camera whose matrix has no inverse sees along -z everywhere.
void setBackgroundRay(PrRenderCameraRecord* record, const PrCamera& camera) {
    PrMatrix4 viewProjection = prMatrix4Concat(&camera.view, &camera.projection);
    PrMatrix4 inverse{};
    PrVec3 middle{0, 0, -1};
    PrVec3 right{};
    PrVec3 up{};
    if (prMatrix4Invert(&viewProjection, &inverse)) {
        middle = unproject(inverse, 0, 0, 0.5f) - unproject(inverse, 0, 0, 1);
        right = unproject(inverse, 1, 0, 0.5f) - unproject(inverse, 1, 0, 1) - middle;
        up = unproject(inverse, 0, 1, 0.5f) - unproject(inverse, 0, 1, 1) - middle;
    }
    record->backgroundRay[0] = {right.x, up.x, middle.x, 0};
    record->backgroundRay[1] = {right.y, up.y, middle.y, 0};
    record->backgroundRay[2] = {right.z, up.z, middle.z, 0};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint32_t prRenderPartCount(const PrRender* render) {
    return render->parts.count;
}

const PrRenderPartRecord* PR_NULLABLE prRenderParts(const PrRender* render) {
    return render->parts.data;
}

PrGpuBuffer prRenderPartBuffer(const PrRender* render) {
    return render->partBuffer.buffer;
}

uint32_t prRenderMaterialRecordCount(const PrRender* render) {
    return render->materialRecords.count;
}

const PrRenderMaterialRecord* PR_NULLABLE prRenderMaterialRecords(const PrRender* render) {
    return render->materialRecords.data;
}

PrGpuBuffer prRenderMaterialBuffer(const PrRender* render) {
    return render->materialBuffer.buffer;
}

PrByteView prRenderMaterialBytes(const PrRender* render) {
    return PrByteView{render->materialBytes.data, render->materialBytes.count};
}

const PrRenderMaterialSlots* PR_NULLABLE prRenderMaterialSlots(const PrRender* render, PrRenderMaterial material) {
    if (render->bindless || material.id >= render->materialSlots.count)
        return nullptr;
    return &render->materialSlots.data[material.id];
}

void prRenderMaterialSlotsBind(const PrRender* render, PrGpuCommands* commands,
        const PrRenderContentSlots* PR_NULLABLE slots, PrRenderMaterial material, PrGpuTexture behind,
        PrGpuSampler behindSampler) {
    const PrRenderMaterialSlots* bound = prRenderMaterialSlots(render, material);
    if (slots == nullptr || bound == nullptr)
        return;
    // A type whose textures fit the pass's slots reads each in the slot of its index, and a larger type's material
    // reads the textures that it names in order (pr/render_material.slang).
    uint32_t count = slots->materialTextureCount;
    bool indexed = bound->textureCount <= count;
    const PrGpuTexture* textures = indexed ? bound->textures : bound->named;
    const PrGpuSampler* samplers = indexed ? bound->samplers : bound->namedSamplers;
    for (uint32_t i = 0; i < count; ++i)
        prGpuCommandsSetTexture(commands, slots->materialTextures[i], textures[i], samplers[i]);
    if (bound->readsBehind && behind.id != 0 && count != 0)
        prGpuCommandsSetTexture(commands, slots->materialTextures[count - 1], behind, behindSampler);
}

void prRenderMaterialSlotsUnbind(PrGpuCommands* commands, const PrRenderContentSlots* PR_NULLABLE slots) {
    if (slots == nullptr)
        return;
    for (uint32_t i = 0; i < slots->materialTextureCount; ++i)
        prGpuCommandsSetTexture(commands, slots->materialTextures[i], PrGpuTexture{}, PrGpuSampler{});
}

PrGpuTexture prRenderTableTexture(const PrRender* render) {
    return render->tables;
}

bool prRenderSceneExists(const PrRender* render, PrRenderScene scene) {
    return renderSceneFind(render, scene.id) != nullptr;
}

uint32_t prRenderSceneInstanceRecordCount(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    return s != nullptr ? s->records.count : 0;
}

const PrRenderInstanceRecord* PR_NULLABLE prRenderSceneInstanceRecords(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    return s != nullptr ? s->records.data : nullptr;
}

PrGpuBuffer prRenderSceneInstanceBuffer(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    return s != nullptr ? s->instanceBuffer.buffer : PrGpuBuffer{};
}

PrRenderSceneDraws prRenderSceneDraws(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    PrRenderSceneDraws draws{};
    if (s == nullptr)
        return draws;
    draws.draws = s->draws.data;
    draws.count = s->draws.count;
    draws.buffer = s->drawBuffer.buffer;
    for (uint32_t i = 0; i <= kPrRenderDrawBucketCount; ++i)
        draws.bucketFirst[i] = s->bucketFirst[i];
    draws.behindCount = s->behindDraws;
    return draws;
}

PrRenderFrameLights prRenderSceneFrameLights(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    PrRenderFrameLights lights{.shadowCaster = kPrRenderNoLight};
    if (s == nullptr)
        return lights;
    lights.buffer = s->lightBuffer.buffer;
    lights.count = s->lightDescs.count;
    lights.lights = s->lightDescs.data;
    lights.records = s->lightRecords.data;
    for (uint32_t i = 0; i < lights.count; ++i) {
        const PrRenderLightDesc& light = s->lightDescs.data[i];
        bool caster = light.kind == PrRenderLightKind_Directional && light.castsShadows;
        if (caster && lights.shadowCaster == kPrRenderNoLight)
            lights.shadowCaster = i;
        if (light.kind >= PrRenderLightKind_Sphere)
            ++lights.areaCount;
    }
    return lights;
}

PrRenderShadingClass prRenderShadingClass(const PrRenderFrameLights* lights) {
    return lights->areaCount == 0 ? PrRenderShadingClass_Punctual : PrRenderShadingClass_General;
}

PrRenderLightRecord prRenderLightRecordFromDesc(const PrRenderLightDesc* desc) {
    const PrRenderLightDesc& light = *desc;
    PrVec3 direction = light.direction;
    float length = prVec3Length(direction);
    direction = length > 0 ? direction / length : PrVec3{0, -1, 0};
    // glTF's lightAngleScale and lightAngleOffset.
    PrVec3 color = light.color * light.intensity;
    PrRenderVec4 position{light.position.x, light.position.y, light.position.z, light.range};
    float kind = float(light.kind);
    switch (light.kind) {
        case PrRenderLightKind_Sphere:
            return PrRenderLightRecord{
                .position = position,
                .direction = {0, 0, 0, kind},
                .color = {color.x, color.y, color.z, prF32Max(light.radius, 0)},
            };
        case PrRenderLightKind_Cylinder: {
            PrVec3 axis = light.axes[0];
            return PrRenderLightRecord{
                .position = position,
                .direction = {axis.x, axis.y, axis.z, kind},
                .color = {color.x, color.y, color.z, prF32Max(light.radius, 0)},
            };
        }
        case PrRenderLightKind_Rect:
        case PrRenderLightKind_Disk: {
            // The shaders take the side that the shape emits on from the order of its half-axes.
            PrVec3 x = light.axes[0];
            PrVec3 y = light.axes[1];
            if (prVec3Dot(prVec3Cross(x, y), direction) < 0)
                y = -y;
            return PrRenderLightRecord{
                .position = position,
                .direction = {x.x, x.y, x.z, kind},
                .color = {color.x, color.y, color.z, 0},
                .cone = {y.x, y.y, y.z, 0},
            };
        }
        default:
            break;
    }
    float outer = prF32Cos(light.outerConeAngle);
    float scale = 1 / prF32Max(0.001f, prF32Cos(light.innerConeAngle) - outer);
    return PrRenderLightRecord{
        .position = position,
        .direction = {direction.x, direction.y, direction.z, kind},
        .color = {color.x, color.y, color.z, 0},
        .cone = {
            scale,
            -outer * scale,
            light.kind == PrRenderLightKind_Directional ? light.angularRadius : light.radius,
            0,
        },
    };
}

float prRenderSceneTime(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    return s != nullptr ? s->time : 0;
}

PrRenderFrameEnvironment prRenderSceneFrameEnvironment(const PrRender* render, PrRenderScene scene) {
    const RenderSceneState* s = renderSceneFind(render, scene.id);
    PrRenderSceneEnvironment environment = s != nullptr ? s->environment : prRenderSceneEnvironmentDefault({});
    return renderEnvironmentInfo(render, environment, PrRenderEnvironmentPart_Whole);
}

PrRenderFrameEnvironment prRenderFrameEnvironmentFromScene(const PrRender* render,
        const PrRenderSceneEnvironment* environment, PrRenderEnvironmentPart part) {
    PR_ASSERT(part < PrRenderEnvironmentPart_Count);
    return renderEnvironmentInfo(render, *environment, part);
}

PrRenderFrameEnvironment prRenderFrameEnvironmentBlack(const PrRender* render) {
    return renderEnvironmentInfo(render, prRenderSceneEnvironmentDefault({}), PrRenderEnvironmentPart_Whole);
}

PrRenderViewRecord prRenderViewRecordFromMatrix(const PrMatrix4* worldToClip) {
    PrRenderViewRecord view{};
    const float (*m)[4] = worldToClip->m;
    for (uint32_t row = 0; row < 4; ++row)
        view.viewProjection[row] = {m[row][0], m[row][1], m[row][2], m[row][3]};
    float planes[kPrRenderViewPlanes][4];
    for (uint32_t i = 0; i < 4; ++i) {
        planes[0][i] = m[3][i] + m[0][i];
        planes[1][i] = m[3][i] - m[0][i];
        planes[2][i] = m[3][i] + m[1][i];
        planes[3][i] = m[3][i] - m[1][i];
        planes[4][i] = m[2][i];
        planes[5][i] = m[3][i] - m[2][i];
    }
    for (uint32_t i = 0; i < kPrRenderViewPlanes; ++i) {
        const float* p = planes[i];
        float length = prF32Sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        // A plane without a normal bounds nothing. The far plane of a view that has none is such a plane.
        PrRenderVec4 plane{0, 0, 0, 1};
        if (length >= 1e-12f)
            plane = {p[0] / length, p[1] / length, p[2] / length, p[3] / length};
        view.planes[i] = plane;
    }
    return view;
}

PrRenderCameraRecord prRenderCameraRecordFromCamera(const PrCamera* camera, PrUVec2 extent, float exposure) {
    PrRenderCameraRecord record{};
    PrMatrix4 worldToClip = prMatrix4Concat(&camera->view, &camera->projection);
    record.view = prRenderViewRecordFromMatrix(&worldToClip);
    PrVec3 position = prCameraPosition(camera);
    record.position = {position.x, position.y, position.z, 1};
    record.targetExtent = {float(extent.x), float(extent.y), 0, 0};
    setBackgroundRay(&record, *camera);
    // The background's ray is its middle column at the target's middle, and moves by its first column from there to the
    // target's right edge.
    const PrRenderVec4* ray = record.backgroundRay;
    float across = prF32Sqrt(ray[0].x * ray[0].x + ray[1].x * ray[1].x + ray[2].x * ray[2].x);
    float ahead = prF32Sqrt(ray[0].z * ray[0].z + ray[1].z * ray[1].z + ray[2].z * ray[2].z);
    record.pixelSpread = ahead > 0 ? across / ahead * 2 / float(extent.x) : 0;
    record.exposure = exposure;
    return record;
}

PrRenderEnvironmentRecord prRenderEnvironmentRecordFromFrame(const PrRenderFrameEnvironment* environment) {
    PrRenderEnvironmentRecord record{
        .scale = {environment->scale.x, environment->scale.y, environment->scale.z, 0},
        .cube = environment->cube.id,
        .sampler = environment->sampler.id,
        .lastLevel = float(environment->levels - 1),
        .sampling = environment->sampling.id,
        .samplingCells = environment->samplingCells,
    };
    for (uint32_t row = 0; row < 3; ++row) {
        PrVec3 turn = environment->toEnvironment[row];
        record.rotation[row] = {turn.x, turn.y, turn.z, 0};
    }
    for (uint32_t k = 0; k < kPrRenderEnvironmentHarmonics; ++k) {
        PrVec3 c = environment->irradiance[k];
        record.irradiance[k] = {c.x, c.y, c.z, 0};
    }
    PrVec3 sun = environment->sunDirection;
    PrVec3 radiance = environment->sunRadiance;
    record.sun = {sun.x, sun.y, sun.z, environment->sunSine};
    record.sunRadiance = {radiance.x, radiance.y, radiance.z, 0};
    return record;
}

void prRenderMeterAdd(PrRender* render, PrGpuGraph* graph, PrRenderMeter meter, PrGpuGraphTexture color, PrUVec2 extent,
        float exposure) {
    if (meter.id != 0)
        renderMeterAdd(render, graph, meter.id, color, extent, exposure);
}

// The debug renderer's shading: a dispatch that traces a ray through each pixel's center and shades what it meets with
// the scene's materials and the light set, by the functions that every renderer calls, with the shadow of one
// directional light traced by a ray toward it. A hit becomes a point of a surface through its geometry's triangles
// (IRenderTriangles::rayInputs), with the derivatives of its texture coordinates from the ray's differentials to the
// pixel's neighbors. A masked material's alpha decides each candidate that a ray meets, and a blended material is not
// met. pr_render_pass_shaders compiles it with a shader set, for a device with bindless, and with RAYS for one with ray
// queries (render_trace_shaders.cmake).

#include "pr/render_rays.slang"

#include "render_trace_uniforms.h"

PR_GPU_UNIFORMS(RenderTraceUniforms, frame);

uint renderFrameMaterials() {
    return frame.materials;
}

uint renderFrameView() {
    return kPrRenderViewCamera;
}

PrRenderCameraRecord renderFrameCamera() {
    return frame.camera;
}

PrRenderShadowRecord renderFrameShadow() {
    return frame.shadow;
}

uint renderFrameTables() {
    return frame.tables;
}

float renderFrameTime() {
    return frame.time;
}

// Returns the words of the ray scene's mesh content, which its triangles read (renderMeshRecords).
uint4 traceWords() {
    return uint4(0, frame.rays.scene.instances, frame.rays.scene.draws, frame.rays.scene.parts);
}

// Decides a candidate by the material of its draw: a masked material's alpha at the candidate against its cutoff, as a
// pass that draws the material tests it. A blended material is not met, as it casts no shadow in any renderer. The
// candidate's texture coordinates take no derivatives, so its alpha is sampled at the finest level.
struct TraceMaskFilter : IPrGpuRayFilter {
    float3 origin;
    float3 direction;

    bool accepts(PrGpuRayHit candidate) {
        uint draw = renderRayDraw(frame.rays, candidate);
        PrRenderDrawRecord record = renderDraw(frame.rays.scene, draw);
        if ((record.flags & kPrRenderDrawBlend) != 0)
            return false;
        if ((record.flags & kPrRenderDrawMask) == 0)
            return true;
        RenderRayPoint point;
        point.barycentrics = candidate.barycentrics;
        point.isFront = candidate.front;
        point.origin = origin;
        point.direction = direction;
        point.originDx = float3(0, 0, 0);
        point.originDy = float3(0, 0, 0);
        point.directionDx = float3(0, 0, 0);
        point.directionDy = float3(0, 0, 0);
        RenderTriangles0.Corners corners;
        RenderSurfaceInputs inputs = RenderTriangles0.rayInputs(traceWords(), draw, candidate.primitive, point, corners);
        PrRenderMaterialRecord material = renderMaterial(inputs.material);
        return RenderTriangles0.alpha(material, inputs, corners) >= material.alphaCutoff;
    }
}

// The light set at a point of a surface, with the shadow of the light `shadowLight` traced by a ray from the point
// toward the light. A light in the shadow arrives with no color.
struct TraceShadowedLights : IRenderLights {
    RenderLightList lights;
    float3 position;
    float3 normal;              // the surface's own, of unit length

    uint count() {
        return lights.count();
    }

    uint index(uint i) {
        return lights.index(i);
    }

    PrRenderLightRecord light(uint index) {
        PrRenderLightRecord record = lights.light(index);
        if (index != frame.shadowLight || uint(record.direction.w) != kPrRenderLightDirectional)
            return record;
        float3 toLight = -normalize(record.direction.xyz);
        float3 facing = dot(normal, toLight) < 0 ? -normal : normal;
        PrGpuRay ray = {renderRayOffset(position, facing), 0, toLight, 3.0e38};
        TraceMaskFilter filter = {ray.origin, ray.direction};
        if (renderRayScene(frame.rays).anyHit(ray, kRenderRayCasters, 0, filter))
            record.color = float4(0, 0, 0, 0);
        return record;
    }
}

// Returns the radiance that leaves the point where a ray meets the triangle `triangle` of the draw `draw` toward the
// ray's origin, of a kind of geometry whose triangles are T.
float4 traceShadeOf<T : IRenderTriangles>(uint4 words, uint draw, uint triangle, RenderRayPoint point) {
    T.Corners corners;
    RenderSurfaceInputs inputs = T.rayInputs(words, draw, triangle, point, corners);
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    TraceShadowedLights lights;
    lights.lights.buffer = frame.clusters.lights;
    lights.lights.lightCount = frame.clusters.lightCount;
    lights.position = inputs.position;
    lights.normal = inputs.geometricNormal;
    float3 toEye = renderShadingToEye(frame.camera, inputs);
    RenderSurroundings surroundings = renderSurroundings(frame.environment, frame.behind, frame.camera, frame.probes,
        inputs, toEye);
    return T.radiance(material, inputs, corners, toEye, lights, surroundings);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void traceShade(uint3 id : SV_DispatchThreadID) {
    if (id.x >= frame.width || id.y >= frame.height)
        return;
    float2 pixel = float2(id.xy) + 0.5;
    RenderRayPoint point = renderRayCameraPoint(frame.camera, pixel);
    PrGpuRay ray = {point.origin, 0, point.direction, 3.0e38};
    TraceMaskFilter filter = {ray.origin, ray.direction};
    PrGpuRayHit hit = renderRayScene(frame.rays).nearestHit(ray, frame.mask, 0, filter);
    float3 color;
    if (hit.hits()) {
        point.barycentrics = hit.barycentrics;
        point.isFront = hit.front;
        color = traceShadeContent(0, traceWords(), renderRayDraw(frame.rays, hit), hit.primitive, point).rgb;
    } else {
        color = renderEnvironmentBackground(frame.environment, frame.camera, pixel);
    }
    prGpuGet<RWTexture2D<float4>>(frame.color)[id.xy] = float4(color * frame.camera.exposure, 1);
}

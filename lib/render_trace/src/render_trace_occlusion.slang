// The debug renderer's occlusion: a dispatch that traces a ray through each pixel's center, then rays from what it
// meets in directions about the surface's normal, distributed by the cosine to it, and accumulates the share of them
// that meet nothing within the view's radius over the frames. Every triangle is opaque to these rays: the pass calls no
// material. It compiles on its own, for both binding tiers and for ray queries (lib/render_trace/CMakeLists.txt), since
// it needs no shader set.
//
// A hit's normal is its triangle's in the world. The scene in buffers holds the triangle, which the traversal reads
// (RenderRayBvh::nearestHitNormal). A device's structures hold none, so with ray queries the pass finds the triangle in
// the scene's records, as every pass with bindless can.
//
// With PR_RENDER_SLOTS defined, the pass reaches the view's color and accumulation and the scene in buffers through the
// slots of render_trace_uniforms.h.

#include "render_trace_uniforms.h"

#include "pr/render_rays.slang"

#if defined(PR_RENDER_RAYS_HARDWARE) && defined(PR_GPU_RAY_QUERY)
#include "pr/render_mesh.slang"
#endif

PR_GPU_UNIFORMS(RenderTraceUniforms, frame);

#if defined(PR_RENDER_SLOTS)

PR_GPU_RW_TEXTURE(WTexture2D<float4>, traceSlotColor, RENDER_TRACE_SLOT_COLOR);
PR_GPU_RW_TEXTURE(RWTexture2D<float>, traceSlotAccumulation, RENDER_TRACE_SLOT_ACCUMULATION);

void traceWrite(uint2 pixel, float open) {
    traceSlotColor.Store(pixel, float4(open, open, open, 1));
}

float traceAccumulated(uint2 pixel) {
    return traceSlotAccumulation[pixel];
}

void traceAccumulate(uint2 pixel, float mean) {
    traceSlotAccumulation[pixel] = mean;
}

#else

void traceWrite(uint2 pixel, float open) {
    prGpuGet<RWTexture2D<float4>>(frame.color)[pixel] = float4(open, open, open, 1);
}

float traceAccumulated(uint2 pixel) {
    return prGpuGet<RWTexture2D<float>>(frame.accumulation)[pixel];
}

void traceAccumulate(uint2 pixel, float mean) {
    prGpuGet<RWTexture2D<float>>(frame.accumulation)[pixel] = mean;
}

#endif

#if defined(PR_RENDER_RAYS_HARDWARE) && defined(PR_GPU_RAY_QUERY)

// The scene's records hold the triangle of a hit, for the bindless frame functions that the mesh's triangles call.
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

// Returns the nearest hit of a ray, and writes its triangle's normal in the world, from the scene's records.
PrGpuRayHit traceNearest(PrGpuRay ray, out float3 normal) {
    PrGpuRayHit hit = renderRayScene(frame.rays).nearestHit(ray, frame.mask, kPrGpuRayOpaque, PrGpuRayAcceptAll());
    normal = float3(0, 0, 1);
    if (!hit.hits())
        return hit;
    PrRenderDrawRecord draw = renderDraw(frame.rays.scene, renderRayDraw(frame.rays, hit));
    PrRenderInstanceRecord instance = renderInstance(frame.rays.scene, draw.instance);
    RenderMeshTriangle triangle = renderMeshTriangle(instance, renderPart(frame.rays.scene, draw.part), hit.primitive);
    normal = cross(triangle.position[1] - triangle.position[0], triangle.position[2] - triangle.position[0]);
    return hit;
}

#else

PrGpuRayHit traceNearest(PrGpuRay ray, out float3 normal) {
    return renderRayScene(frame.rays).nearestHitNormal(ray, frame.mask, kPrGpuRayOpaque, PrGpuRayAcceptAll(), normal);
}

#endif

// Returns a number from 0 to 1 that depends on three words, by the PCG hash (Jarzynski and Olano, Hash Functions for
// GPU Rendering, 2020).
float traceRandom(uint a, uint b, uint c) {
    uint state = a * 747796405u + b * 2891336453u + c * 277803737u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    word = (word >> 22u) ^ word;
    return float(word >> 8) * (1.0 / 16777216.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void traceOcclusion(uint3 id : SV_DispatchThreadID) {
    if (id.x >= frame.width || id.y >= frame.height)
        return;
    float2 pixel = float2(id.xy) + 0.5;
    float2 p = float2(pixel.x / float(frame.width) * 2 - 1, 1 - pixel.y / float(frame.height) * 2);
    float3 direction = float3(dot(frame.camera.backgroundRay[0].xyz, float3(p, 1)),
        dot(frame.camera.backgroundRay[1].xyz, float3(p, 1)), dot(frame.camera.backgroundRay[2].xyz, float3(p, 1)));
    PrGpuRay ray = {frame.camera.position.xyz, 0, direction, 3.0e38};
    float3 normal;
    PrGpuRayHit hit = traceNearest(ray, normal);
    float open = 1;
    if (hit.hits()) {
        float3 position = ray.origin + ray.direction * hit.t;
        normal = normalize(normal);
        if (dot(normal, ray.direction) > 0)
            normal = -normal;
        float3 tangent = normalize(abs(normal.x) > 0.5 ? cross(normal, float3(0, 1, 0)) : cross(normal, float3(1, 0, 0)));
        float3 bitangent = cross(normal, tangent);
        float3 origin = renderRayOffset(position, normal);
        uint openRays = 0;
        for (uint i = 0; i < frame.samples; ++i) {
            float u = traceRandom(id.x * 4099u + id.y, frame.sample, i * 2);
            float v = traceRandom(id.x * 4099u + id.y, frame.sample, i * 2 + 1);
            // A direction of the hemisphere about the normal, distributed by the cosine to it (Malley's method).
            float radius = sqrt(u);
            float angle = 6.2831853 * v;
            float3 toward = tangent * (radius * cos(angle)) + bitangent * (radius * sin(angle)) +
                normal * sqrt(max(0.0, 1 - u));
            PrGpuRay probe = {origin, 0, toward, frame.radius};
            if (!renderRayScene(frame.rays).anyHit(probe, frame.mask, kPrGpuRayOpaque, PrGpuRayAcceptAll()))
                ++openRays;
        }
        open = frame.samples != 0 ? float(openRays) / float(frame.samples) : 1;
    }
    // The mean of the frames' shares: the first frame's alone, then each frame weighs one more.
    float mean = open;
    if (frame.sample != 0) {
        float before = traceAccumulated(id.xy);
        mean = before + (open - before) / float(frame.sample + 1);
    }
    traceAccumulate(id.xy, mean);
    traceWrite(id.xy, mean);
}

// The trace of a view's shadows of the lights of an area (prRenderShadowsTrace): a dispatch with a thread for each
// pixel, which traces one shadow ray toward a point of one of the pixel's lights and writes the two sums of the ratio
// estimator of Heitz, Hill and McGuire, "Combining Analytic Direct Illumination and Stochastic Shadows" (I3D 2018).
//
// The renderer shades a light of an area without its shadow, by linearly transformed cosines. The shadowed light is
// that times the ratio of the light that reaches the point past what stands in its way to all of its light. Both are
// estimated with the same samples, so the noise of the sampling cancels where nothing stands in the way, and a denoiser
// filters the two sums apart before it divides them. The pass weighs the sums by the diffuse lobe: a sample's weight is
// the light's radiance times the cosine at the point over the sample's density. So the ratio is the shadowed part of
// the point's diffuse irradiance from its lights of an area, and a pixel lit by several lights has one ratio for all of
// them.
//
// A pixel chooses one of its cluster's lights of an area with a probability in proportion to the irradiance that the
// light gives a plane that faces it, times the cosine at the point (shadowWeight), and samples a point of the light by
// the path tracer's sampling (renderLightSample). The samples of a pixel over the view's frames follow Burley's
// scrambled Sobol' sequence (renderNumbers), seeded by the pixel. Each pixel writes the sums over the sum of the
// weights, so the unshadowed sum has a mean near 1. A pixel without such light writes 1 for both.
//
// The ray meets the instances that cast shadows. A blended draw casts no shadow, as in the shadow map, and a draw of a
// masked material is opaque: the pass reads no material. The point and its normal are found from the view's depth.
//
// The pass compiles for a device with bindless that traces the scene in buffers, and with PR_RENDER_RAYS_HARDWARE for
// one with ray queries.

#include "pr/render_light_sample.slang"
#include "pr/render_lights.slang"
#include "pr/render_rays.slang"
#include "pr/render_reproject.slang"
#include "pr/render_shading.slang"

#include "render/src/render_ray_shadow_uniforms.h"

PR_GPU_UNIFORMS(RenderShadowTraceUniforms, trace);

// The frame functions of the shading library, which the diffuse lobe of a light reads its tables through.
uint renderFrameTables() {
    return trace.tables;
}

uint renderFrameMaterials() {
    return 0;
}

uint renderFrameView() {
    return kPrRenderViewCamera;
}

PrRenderCameraRecord renderFrameCamera() {
    PrRenderCameraRecord camera = {};
    return camera;
}

PrRenderShadowRecord renderFrameShadow() {
    PrRenderShadowRecord shadow = {};
    shadow.light = kPrRenderNoLight;
    return shadow;
}

float renderFrameTime() {
    return 0;
}

// Passes the triangles of blended draws, which cast no shadow.
struct ShadowTraceFilter : IPrGpuRayFilter {
    bool accepts(PrGpuRayHit candidate) {
        uint draw = renderRayDraw(trace.rays, candidate);
        return (renderDraw(trace.rays.scene, draw).flags & kPrRenderDrawBlend) == 0;
    }
}

// Returns the luminance of a color in linear sRGB.
float shadowLuminance(float3 color) {
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// Returns the weight with which a pixel chooses a light of an area: the irradiance that the light gives a plane that
// faces it at the point, as luminance, times the cosine of the light's middle to the normal, widened by the light's
// angular radius so that a light partly above the horizon has a weight. Zero is a light that cannot reach the point.
float shadowWeight(PrRenderLightRecord record, RenderSurfaceInputs inputs) {
    RenderShadingLight light = renderShadingLight(record, false, renderFrameShadow(), renderFrameCamera(), inputs, true);
    if (light.surface.kind == kRenderLightSurfaceNone)
        return 0;
    float facing = saturate(dot(inputs.normal, light.toLight) + sin(light.angularRadius));
    return shadowLuminance(light.irradiance) * facing;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void shadowTrace(uint3 id : SV_DispatchThreadID) {
    RenderShadowView view = trace.view;
    if (id.x >= view.width || id.y >= view.height)
        return;
    WTexture2D<float2> samples = prGpuGet<WTexture2D<float2>>(trace.samples);
    float depth = prGpuGet<Texture2D<float>>(trace.depth).Load(int3(id.xy, 0));
    if (depth == 0) {
        samples.Store(id.xy, float2(1, 1));
        return;
    }
    float2 extent = float2(view.width, view.height);
    float3 eye = view.position.xyz;
    RenderSurfaceInputs inputs;
    inputs.position = renderReprojectPosition(view.clipToWorld, extent, float2(id.xy) + 0.5, depth);
    inputs.normal = renderReprojectDepthNormal(trace.depth, view.clipToWorld, extent, int2(id.xy), eye);
    inputs.geometricNormal = inputs.normal;
    inputs.tangent = float4(0, 0, 0, 1);
    inputs.worldScale = 1;
    inputs.material = 0;

    // One light, chosen in proportion to its weight in one pass over the cluster's lights by one number, which is
    // scaled back into 0 to 1 after each decision (weighted reservoir sampling of one item).
    RenderClusterLights lights = renderClusterLightsAt(trace.clusters, inputs.position);
    uint pixel = id.y * view.width + id.x;
    float4 u = renderNumbers(trace.index, renderHash(pixel ^ renderHash(trace.seed)));
    float pick = u.x;
    float total = 0;
    float chosenWeight = 0;
    PrRenderLightRecord chosen = {};
    for (uint i = 0; i < lights.count(); ++i) {
        PrRenderLightRecord record = lights.light(lights.index(i));
        if (uint(record.direction.w) < kPrRenderLightSphere)
            continue;
        float weight = shadowWeight(record, inputs);
        if (!(weight > 0))
            continue;
        total += weight;
        float p = weight / total;
        if (pick < p) {
            chosen = record;
            chosenWeight = weight;
            pick = pick / p;
        } else {
            pick = (pick - p) / (1 - p);
        }
    }
    if (!(chosenWeight > 0)) {
        samples.Store(id.xy, float2(1, 1));
        return;
    }
    RenderLightSample sample = renderLightSample(chosen, inputs.position, u.yzw);
    float cosine = dot(inputs.normal, sample.toLight);
    if (!sample.valid || !(cosine > 0)) {
        // The sample falls below the point's horizon: it adds nothing to either sum.
        samples.Store(id.xy, float2(0, 0));
        return;
    }
    // The sample's irradiance over the probability of its light, over the sum of the weights, which is the weight of
    // the chosen light alone. Its mean is near 1. A rare sample of a point that the light's sampling seldom chooses is
    // kept within what a half float holds.
    float weight = min(shadowLuminance(sample.light) * cosine / chosenWeight, 256.0);
    PrGpuRay ray = {renderRayOffset(inputs.position, inputs.normal), 0, sample.toLight, sample.distance * 0.999};
    ShadowTraceFilter filter;
    bool blocked = renderRayScene(trace.rays).anyHit(ray, kRenderRayCasters, 0, filter);
    samples.Store(id.xy, float2(blocked ? 0 : weight, weight));
}

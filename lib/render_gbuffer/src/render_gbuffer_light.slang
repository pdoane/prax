// The deferred renderer's lighting: a draw over the whole view that shades each pixel once from what the G-buffer
// holds, by the shading model that the pixel holds, and draws the environment where the view's depth holds no surface.
// pr_render_pass_shaders compiles it with a shader set and a layout, with lightModel and lightPunctualModel, dispatches
// over the models of the stored types, which call lightOf and lightPunctualOf for the pixel's model
// (render_gbuffer_shaders.cmake).

#include "pr/render_gbuffer.slang"
#include "pr/render_whole.slang"

#include "render_gbuffer_frame.slang"

// What the view's color shows (PrRenderGbufferShow).
static const uint kLightShowTarget = 1;
static const uint kLightShowNormal = 2;
static const uint kLightShowShadowSamples = 3;
static const uint kLightShowShadowRatio = 4;
static const uint kLightShowMotion = 5;
static const uint kLightShowDisocclusion = 6;

// The frames of a history that the view shows as white.
static const float kLightShowFrames = 32;

// Returns what the view shows at a pixel of what its traced shadows are made from, from the texture that it shows. A
// ratio is gray from black to white, motion is red and green about a middle gray at a step of 1/32 for each pixel, a
// pixel that its history does not continue is red, and a history's frames are gray up to kLightShowFrames.
float4 lightShow(int2 pixel) {
    if (frame.shown == 0)
        return float4(1, 0, 1, 1);
    float4 value = prGpuGet<Texture2D<float4>>(frame.shown).Load(int3(pixel, 0));
    switch (frame.show) {
        case kLightShowShadowSamples: {
            float ratio = value.y > 1e-4 ? saturate(value.x / value.y) : 1.0;
            return float4(ratio, ratio, ratio, 1);
        }
        case kLightShowShadowRatio:
            return float4(value.x, value.x, value.x, 1);
        case kLightShowMotion:
            return float4(saturate(value.xy / 32 + 0.5), 0.5, 1);
        case kLightShowDisocclusion:
            return value.w <= 1 ? float4(1, 0, 0, 1) : float4(0, 0, 0, 1);
        default: {
            float frames = saturate(value.w / kLightShowFrames);
            return float4(frames, frames, frames, 1);
        }
    }
}

// Returns the radiance that leaves the surface of the model S that `stored` holds, at the point that `inputs` describe,
// which the view's pixel `pixel` shows, toward the camera, as scene-referred linear sRGB times the view's exposure, or
// what the view shows of the surface in its place, for a frame of the shading class whose lights have no area if
// `Punctual` (PrRenderShadingClass).
float4 lightWith<S : IRenderGbufferSurface, let Punctual : bool>(RenderGbufferLayout stored, RenderSurfaceInputs inputs,
    int2 pixel) {
    float emission;
    S surface = S.unpack(stored, inputs, emission);
    if (frame.show == kLightShowNormal)
        return float4(inputs.normal * 0.5 + 0.5, 1);
    float3 toEye = renderShadingToEye(frame.camera, inputs);
    RenderClusterLights lights = gbufferLightsAt(inputs.position);
    if (frame.areaShadows != 0)
        lights.areaVisibility = prGpuGet<Texture2D<float>>(frame.areaShadows).Load(int3(pixel, 0));
    RenderSurroundings surroundings = gbufferSurroundingsAt(inputs, toEye);
    float3 radiance = Punctual ?
        renderShade(surface, inputs, toEye, emission, renderPunctualLights(lights), surroundings) :
        renderShade(surface, inputs, toEye, emission, lights, surroundings);
    return float4(radiance * frame.camera.exposure, 1);
}

// The lighting of each class (PrRenderShadingClass), which the pass dispatches over the models (lightModel and
// lightPunctualModel).
float4 lightOf<S : IRenderGbufferSurface>(RenderGbufferLayout stored, RenderSurfaceInputs inputs, int2 pixel) {
    return lightWith<S, false>(stored, inputs, pixel);
}

float4 lightPunctualOf<S : IRenderGbufferSurface>(RenderGbufferLayout stored, RenderSurfaceInputs inputs, int2 pixel) {
    return lightWith<S, true>(stored, inputs, pixel);
}

// Returns the point of the world that the camera's target shows at `pixel` at the depth `depth`.
float3 lightPosition(float2 pixel, float depth) {
    // The target's y runs down, and clip space's runs up.
    float2 extent = frame.camera.targetExtent.xy;
    float4 clip = float4(pixel.x / extent.x * 2 - 1, 1 - pixel.y / extent.y * 2, depth, 1);
    float4 world = float4(dot(frame.clipToWorld[0], clip), dot(frame.clipToWorld[1], clip),
        dot(frame.clipToWorld[2], clip), dot(frame.clipToWorld[3], clip));
    return world.xyz / world.w;
}

[shader("vertex")]
float4 lightVertex(uint id : SV_VertexID) : SV_Position {
    return renderWholeTriangle(id);
}

// Returns the radiance of what the pixel shows, as scene-referred linear sRGB times the view's exposure: the
// environment's where it shows no surface, and a surface lit by the dispatch over the models of the class of shading
// whose lights have no area if `Punctual`.
float4 lightPixelWith<let Punctual : bool>(float4 position) {
    int2 pixel = int2(position.xy);
    float depth = prGpuGet<Texture2D<float>>(frame.depth).Load(int3(pixel, 0));
    if (frame.show >= kLightShowShadowSamples)
        return lightShow(pixel);
    if (depth == 0) {
        float3 background = renderEnvironmentBackground(frame.environment, frame.camera, position.xy);
        return float4(background * frame.camera.exposure, 1);
    }
    if (frame.show == kLightShowTarget)
        return renderGbufferTarget(frame.showTarget, pixel);
    // The layout restores the normals of the point. The rest of the inputs are for a material, which the lighting does
    // not compute.
    RenderSurfaceInputs inputs;
    inputs.position = lightPosition(position.xy, depth);
    inputs.normal = float3(0, 0, 1);
    inputs.geometricNormal = float3(0, 0, 1);
    inputs.tangent = float4(1, 0, 0, 1);
    inputs.worldScale = 1;
    inputs.material = 0;
    RenderGbufferLayout stored = renderGbufferLoad(pixel);
    uint model = renderGbufferModel(stored);
    return Punctual ? lightPunctualModel(model, stored, inputs, pixel) : lightModel(model, stored, inputs, pixel);
}

// The pass's entry point for each class (PrRenderShadingClass).
[shader("fragment")]
float4 lightPixel(float4 position : SV_Position) : SV_Target {
    return lightPixelWith<false>(position);
}

[shader("fragment")]
float4 lightPunctualPixel(float4 position : SV_Position) : SV_Target {
    return lightPixelWith<true>(position);
}

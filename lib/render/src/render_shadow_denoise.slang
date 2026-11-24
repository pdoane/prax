// The motion of a view whose surfaces did not move (prRenderMotionAdd), and the denoiser of traced shadows
// (prRenderShadowsDenoise): a temporal pass, and iterations of a spatial filter. Each is a dispatch with a thread for
// each pixel.
//
// The denoiser filters the two sums of the ratio estimator apart (render_shadow_trace.slang), so a pixel's ratio is the
// filtered shadowed sum over the filtered unshadowed sum. It follows Schied et al., "Spatiotemporal Variance-Guided
// Filtering" (HPG 2017):
//
// - The temporal pass finds each pixel's history in the frame before (renderReproject) and mixes the pixel's samples
//   into it with a weight of 1 over the frames that the history holds, up to a limit. It also keeps the first two
//   moments of the ratio, whose difference is the ratio's variance over time. A history that holds few frames takes
//   the variance of its neighborhood instead, as SVGF does below four frames, and as FidelityFX's shadow denoiser
//   boosts it below sixteen.
// - Before it mixes, the pass keeps the history's ratio within a number of standard deviations of the mean of the
//   ratio of this frame's samples about the pixel, as FidelityFX's shadow denoiser clamps its history. A shadow that
//   moves with nothing under it moving, as a blocker's over a still floor, has no motion that finds where its history
//   went, and the clamp limits how long the old shadow stays.
// - The spatial filter is SVGF's edge-avoiding a-trous wavelet: 5 by 5 taps of the B3 spline, spread by a step that
//   doubles at each iteration. A tap's weight falls with the distance from the pixel's plane, with the angle between
//   the normals, and with the difference of the ratios over the pixel's standard deviation. The variance is filtered
//   by the squares of the weights. Where a shadow's edge is sharp the variance is small and the edge stays. In a
//   penumbra the variance is large and the filter spreads.
//
// Unlike SVGF, the history is the temporal pass's own sums, not the first iteration's.

#include "pr/gpu.slang"
#include "pr/render_reproject.slang"

#include "render/src/render_ray_shadow_uniforms.h"

PR_GPU_UNIFORMS(RenderShadowUniforms, shade);

// The weights of the B3 spline's taps from the middle outward.
static const float kShadowSpline[3] = {3.0 / 8.0, 1.0 / 4.0, 1.0 / 16.0};

// The half width of the neighborhood whose samples clamp a history and give a short history its variance.
static const int kShadowNeighborhood = 2;

// The frames below which a history's variance is its neighborhood's.
static const float kShadowShortHistory = 4;

float2 shadowExtent(RenderShadowView view) {
    return float2(view.width, view.height);
}

// Returns the ratio of a pixel's two sums, or 1 for a pixel without light of an area.
float shadowRatio(float2 sums) {
    return sums.y > 1e-4 ? saturate(sums.x / sums.y) : 1.0;
}

// Returns the distance along a view's axis of a point.
float shadowDistance(float4 axis, float3 position) {
    return dot(axis.xyz, position) + axis.w;
}

// ---------------------------------------------------------------------------------------------------------------------
// Motion

[shader("compute")]
[numthreads(8, 8, 1)]
void motionStatic(uint3 id : SV_DispatchThreadID) {
    RenderShadowView view = shade.view;
    if (id.x >= view.width || id.y >= view.height)
        return;
    float2 extent = shadowExtent(view);
    float depth = prGpuGet<Texture2D<float>>(shade.depth).Load(int3(id.xy, 0));
    // The background lies infinitely far: its points move with the camera's turn alone.
    float3 position = renderReprojectPosition(view.clipToWorld, extent, float2(id.xy) + 0.5, max(depth, 1e-7));
    float2 moved = renderReprojectStatic(view.previous, view.current, extent, position);
    prGpuGet<WTexture2D<float2>>(shade.motion).Store(id.xy, moved);
}

// ---------------------------------------------------------------------------------------------------------------------
// The temporal pass

[shader("compute")]
[numthreads(8, 8, 1)]
void shadowTemporal(uint3 id : SV_DispatchThreadID) {
    RenderShadowView view = shade.view;
    if (id.x >= view.width || id.y >= view.height)
        return;
    int2 pixel = int2(id.xy);
    float2 extent = shadowExtent(view);
    WTexture2D<float4> next = prGpuGet<WTexture2D<float4>>(shade.next);
    WTexture2D<float4> nextSurfaces = prGpuGet<WTexture2D<float4>>(shade.nextSurfaces);
    float depth = prGpuGet<Texture2D<float>>(shade.depth).Load(int3(pixel, 0));
    if (depth == 0) {
        next.Store(pixel, float4(1, 1, 1, 0));
        nextSurfaces.Store(pixel, float4(0, 0, 0, 0));
        return;
    }
    float2 middle = float2(pixel) + 0.5;
    float3 eye = view.position.xyz;
    float3 position = renderReprojectPosition(view.clipToWorld, extent, middle, depth);
    float3 normal = renderReprojectDepthNormal(shade.depth, view.clipToWorld, extent, pixel, eye);
    uint id = shade.ids != 0 ? prGpuGet<Texture2D<uint4>>(shade.ids).Load(int3(pixel, 0)).x : 0;
    nextSurfaces.Store(pixel, renderReprojectSurface(normal, shadowDistance(view.axis, position), id));

    // The mean and the variance of the ratio of this frame's samples about the pixel.
    Texture2D<float2> samples = prGpuGet<Texture2D<float2>>(shade.samples);
    float2 current = samples.Load(int3(pixel, 0));
    float mean = 0;
    float square = 0;
    float count = 0;
    for (int y = -kShadowNeighborhood; y <= kShadowNeighborhood; ++y) {
        for (int x = -kShadowNeighborhood; x <= kShadowNeighborhood; ++x) {
            int2 at = clamp(pixel + int2(x, y), int2(0, 0), int2(extent) - 1);
            float2 sums = samples.Load(int3(at, 0));
            if (sums.y <= 0)
                continue;
            float r = shadowRatio(sums);
            mean += r;
            square += r * r;
            count += 1;
        }
    }
    mean = count > 0 ? mean / count : 1;
    float spread = count > 0 ? max(square / count - mean * mean, 0) : 0;

    // The history of the pixel's surface.
    float4 history = float4(0, 0, 0, 0);
    if (shade.previous != 0 && shade.previousSurfaces != 0) {
        float2 moved = prGpuGet<Texture2D<float2>>(shade.motion).Load(int3(pixel, 0));
        float cosine = dot(normal, normalize(eye - position));
        RenderReprojection found = renderReproject(shade.previousSurfaces, extent, middle, moved,
            float2(view.jitterX, view.jitterY), shadowDistance(view.previousAxis, position), normal, cosine, id);
        Texture2D<float4> previous = prGpuGet<Texture2D<float4>>(shade.previous);
        for (uint i = 0; i < 4; ++i) {
            if (found.weights[i] > 0)
                history += previous.Load(int3(found.texel + int2(i & 1, i >> 1), 0)) * found.weights[i];
        }
    }

    // The history's ratio within the neighborhood's deviations, kept as a scale of its shadowed sum.
    float frames = history.w;
    if (frames > 0 && history.y > 1e-4) {
        float deviation = sqrt(spread);
        float ratio = history.x / history.y;
        float kept = clamp(ratio, mean - shade.clamp * deviation, mean + shade.clamp * deviation);
        history.x = kept * history.y;
        history.z = min(history.z, kept * kept + spread);
    }
    frames = min(frames + 1, shade.maxFrames);
    float alpha = 1 / frames;
    float4 mixed;
    mixed.xy = lerp(history.xy, current, alpha);
    // A sample below the horizon adds nothing to either sum, and has no ratio of its own.
    float r = current.y > 0 ? shadowRatio(current) : shadowRatio(mixed.xy);
    mixed.z = lerp(history.z, r * r, alpha);
    mixed.w = frames;
    // A short history's variance is its neighborhood's.
    if (frames < kShadowShortHistory) {
        float mixedRatio = shadowRatio(mixed.xy);
        mixed.z = mixedRatio * mixedRatio + spread;
    }
    next.Store(pixel, mixed);
}

// ---------------------------------------------------------------------------------------------------------------------
// The spatial filter

// Returns a pixel's variance from its sums: over time if its history holds enough frames, and spread over its neighbors
// otherwise.
float shadowVariance(float4 sums) {
    float ratio = shadowRatio(sums.xy);
    return max(sums.z - ratio * ratio, 0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void shadowFilter(uint3 id : SV_DispatchThreadID) {
    RenderShadowView view = shade.view;
    if (id.x >= view.width || id.y >= view.height)
        return;
    int2 pixel = int2(id.xy);
    float2 extent = shadowExtent(view);
    Texture2D<float4> input = prGpuGet<Texture2D<float4>>(shade.input);
    Texture2D<float4> surfaces = prGpuGet<Texture2D<float4>>(shade.surfaces);
    Texture2D<float> depths = prGpuGet<Texture2D<float>>(shade.depth);
    float4 center = input.Load(int3(pixel, 0));
    float4 surface = surfaces.Load(int3(pixel, 0));
    if (surface.z <= 0) {
        if (shade.last != 0)
            prGpuGet<WTexture2D<float>>(shade.output).Store(pixel, 1);
        else
            prGpuGet<WTexture2D<float4>>(shade.output).Store(pixel, center);
        return;
    }
    float3 normal = renderReprojectDecodeNormal(surface.xy);
    float3 position = renderReprojectPosition(view.clipToWorld, extent, float2(pixel) + 0.5,
        depths.Load(int3(pixel, 0)));
    float ratio = shadowRatio(center.xy);

    // The pixel's deviation, from its variance blurred over its 3 by 3 neighbors, as SVGF blurs it.
    float variance = 0;
    float total = 0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            int2 at = clamp(pixel + int2(x, y), int2(0, 0), int2(extent) - 1);
            float k = (x == 0 ? 0.5 : 0.25) * (y == 0 ? 0.5 : 0.25);
            variance += shadowVariance(input.Load(int3(at, 0))) * k;
            total += k;
        }
    }
    float deviation = sqrt(variance / total);
    // A step's distance in the world at the pixel, which a tap's distance from the plane is measured against.
    float scale = surface.z * 0.01 * float(shade.step);

    float2 sums = float2(0, 0);
    float moment = 0;
    float weights = 0;
    int step = int(shade.step);
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            int2 at = pixel + int2(x, y) * step;
            if (any(at < 0) || any(float2(at) >= extent))
                continue;
            float4 tap = input.Load(int3(at, 0));
            float4 tapSurface = surfaces.Load(int3(at, 0));
            if (tapSurface.z <= 0)
                continue;
            float3 tapPosition = renderReprojectPosition(view.clipToWorld, extent, float2(at) + 0.5,
                depths.Load(int3(at, 0)));
            float plane = abs(dot(normal, tapPosition - position));
            float wz = exp(-plane / max(scale, 1e-6));
            float wn = pow(saturate(dot(normal, renderReprojectDecodeNormal(tapSurface.xy))), 128);
            float wl = exp(-abs(shadowRatio(tap.xy) - ratio) / (shade.variance * deviation + 1e-3));
            float w = kShadowSpline[abs(x)] * kShadowSpline[abs(y)] * wz * wn * wl;
            sums += tap.xy * w;
            moment += tap.z * w;
            weights += w;
        }
    }
    sums /= max(weights, 1e-6);
    moment /= max(weights, 1e-6);
    if (shade.last != 0)
        prGpuGet<WTexture2D<float>>(shade.output).Store(pixel, shadowRatio(sums));
    else
        prGpuGet<WTexture2D<float4>>(shade.output).Store(pixel, float4(sums, moment, center.w));
}

// Reprojection: how a pixel finds where its surface was in a view's frame before (pr/render_view.h), and whether the
// history there shows the same surface. A temporal pass of any renderer, such as a denoiser or an antialiasing resolve,
// finds its history with these functions. Each takes what it reads as parameters.
//
// A pixel's motion is the change of its surface's place in the target from the frame before to this frame, read
// backward: the place in the frame before minus the place now, in pixels, x to the right and y down, without the
// frames' jitter. A renderer that knows each pixel's surface computes it exactly. One that knows only the depth assumes
// that the surface did not move (renderReprojectStatic).
//
// A history's texel holds what a pass stored of the surface that it showed: its unit normal, its distance along the
// camera's axis and a number that names it, such as its instance (renderReprojectSurface). A texel of the history
// continues a pixel if it is the same surface: the distance that the frame before saw it at is within a part of the
// distance that the pixel's point lies at in that frame, the normals agree, and the numbers are equal. The tolerance of
// the distance grows where the camera grazes the surface, as FidelityFX's shadow denoiser adapts its 1% (AMD,
// "FidelityFX Shadow Denoiser", FidelityFX SDK).
//
// The file declares no slots.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_records.h"

// Returns the point of clip space that a point of the world maps to by the four rows of a matrix.
float4 renderReprojectClip(float4 rows[4], float3 position) {
    float4 p = float4(position, 1);
    return float4(dot(rows[0], p), dot(rows[1], p), dot(rows[2], p), dot(rows[3], p));
}

// Returns the place in a target of `extent` that a point of clip space shows, in pixels, with y down.
float2 renderReprojectPixel(float4 clip, float2 extent) {
    float2 ndc = clip.xy / clip.w;
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * extent;
}

// Returns the point of the world that a target of `extent` shows at `pixel`, at the reversed depth `depth`, by the four
// rows of the matrix that maps clip space to the world.
float3 renderReprojectPosition(float4 clipToWorld[4], float2 extent, float2 pixel, float depth) {
    float4 clip = float4(pixel.x / extent.x * 2 - 1, 1 - pixel.y / extent.y * 2, depth, 1);
    float4 world = float4(dot(clipToWorld[0], clip), dot(clipToWorld[1], clip), dot(clipToWorld[2], clip),
        dot(clipToWorld[3], clip));
    return world.xyz / world.w;
}

// Returns the motion of a point of the world that did not move: its place in the frame before by `previous`, the rows
// of that frame's matrix from the world to clip space without jitter, minus its place by `current`, this frame's
// without jitter.
float2 renderReprojectStatic(float4 previous[4], float4 current[4], float2 extent, float3 position) {
    return renderReprojectPixel(renderReprojectClip(previous, position), extent) -
        renderReprojectPixel(renderReprojectClip(current, position), extent);
}

// Returns a unit vector folded onto the octahedron and flattened into the square from -1 to 1.
float2 renderReprojectEncodeNormal(float3 n) {
    float2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0)
        p = (1 - abs(p.yx)) * select(p >= 0, float2(1, 1), float2(-1, -1));
    return p;
}

// Returns the unit vector that renderReprojectEncodeNormal folded into `p`.
float3 renderReprojectDecodeNormal(float2 p) {
    float3 n = float3(p, 1 - abs(p.x) - abs(p.y));
    float fold = saturate(-n.z);
    n.xy += select(n.xy >= 0, float2(-fold, -fold), float2(fold, fold));
    return normalize(n);
}

// The most a number that names a surface may be in a history's texel: a half float holds every whole number up to it.
static const uint kRenderReprojectMaxId = 2047;

// Returns a history's texel of a surface: the unit normal, the distance along the camera's axis, which is above zero,
// and a number that names the surface, folded to kRenderReprojectMaxId. A texel of no surface has a distance of zero.
float4 renderReprojectSurface(float3 normal, float distance, uint id) {
    return float4(renderReprojectEncodeNormal(normal), distance, float(id % (kRenderReprojectMaxId + 1)));
}

// The texels of a history that continue a pixel: the first of the 2 by 2 texels about its place in the frame before,
// and the bilinear weight of each that shows the pixel's surface, in the order (0, 0), (1, 0), (0, 1), (1, 1), which
// sum to 1, or to 0 if none does.
struct RenderReprojection {
    int2 texel;
    float4 weights;
};

// Returns the texels of the history whose surfaces are in `surfaces`, a texture of renderReprojectSurface's texels of
// the frame before at `extent`, that continue the pixel at `pixel`. The pixel's surface has the unit normal `normal`
// and the number `id`, it moved by `motion`, and the frame before saw its point at the distance `distance` along that
// frame's camera axis. `cosine` is the cosine of the angle between the camera's ray and the normal, and `jitter` the
// jitter of the frame before minus this frame's, which a history of jittered samples is found at.
RenderReprojection renderReproject(uint surfaces, float2 extent, float2 pixel, float2 motion, float2 jitter,
    float distance, float3 normal, float cosine, uint id) {
    RenderReprojection result;
    float2 at = pixel + motion + jitter - 0.5;
    result.texel = int2(floor(at));
    float2 f = at - float2(result.texel);
    float4 bilinear = float4((1 - f.x) * (1 - f.y), f.x * (1 - f.y), (1 - f.x) * f.y, f.x * f.y);
    // A part of 1% of the distance, more where the camera grazes the surface.
    float tolerance = 0.01 * distance / max(abs(cosine), 0.1);
    Texture2D<float4> held = prGpuGet<Texture2D<float4>>(surfaces);
    float folded = float(id % (kRenderReprojectMaxId + 1));
    float sum = 0;
    for (uint i = 0; i < 4; ++i) {
        int2 texel = result.texel + int2(i & 1, i >> 1);
        float weight = 0;
        if (all(texel >= 0) && all(float2(texel) < extent)) {
            float4 surface = held.Load(int3(texel, 0));
            bool same = surface.z > 0 && abs(surface.z - distance) <= tolerance && surface.w == folded &&
                dot(renderReprojectDecodeNormal(surface.xy), normal) > 0.9;
            weight = same ? bilinear[i] : 0;
        }
        result.weights[i] = weight;
        sum += weight;
    }
    result.weights = sum > 1e-3 ? result.weights / sum : float4(0, 0, 0, 0);
    return result;
}

// Returns the unit normal of the surface that a target of `extent` shows at the texel `texel` of `depth`, a texture of
// reversed depths, toward the camera at `eye`, from the points of the texel and its neighbors. Along each axis it takes
// the neighbor whose depth is nearer the texel's, so that an edge between two surfaces gives the normal of the texel's
// own. The normal is that of the surface's triangles, faceted, as the texels sample it.
float3 renderReprojectDepthNormal(uint depth, float4 clipToWorld[4], float2 extent, int2 texel, float3 eye) {
    Texture2D<float> depths = prGpuGet<Texture2D<float>>(depth);
    int2 last = int2(extent) - 1;
    float center = depths.Load(int3(texel, 0));
    int2 left = int2(max(texel.x - 1, 0), texel.y);
    int2 right = int2(min(texel.x + 1, last.x), texel.y);
    int2 up = int2(texel.x, max(texel.y - 1, 0));
    int2 down = int2(texel.x, min(texel.y + 1, last.y));
    float dl = depths.Load(int3(left, 0));
    float dr = depths.Load(int3(right, 0));
    float du = depths.Load(int3(up, 0));
    float dd = depths.Load(int3(down, 0));
    float2 middle = float2(texel) + 0.5;
    float3 p = renderReprojectPosition(clipToWorld, extent, middle, center);
    bool useRight = abs(dr - center) < abs(dl - center) && dr > 0;
    bool useDown = abs(dd - center) < abs(du - center) && dd > 0;
    int2 hx = useRight ? right : left;
    int2 hy = useDown ? down : up;
    float3 px = renderReprojectPosition(clipToWorld, extent, float2(hx) + 0.5, useRight ? dr : dl);
    float3 py = renderReprojectPosition(clipToWorld, extent, float2(hy) + 0.5, useDown ? dd : du);
    float3 n = cross(px - p, py - p);
    float length2 = dot(n, n);
    if (!(length2 > 0))
        return normalize(eye - p);
    n *= rsqrt(length2);
    return dot(n, eye - p) < 0 ? -n : n;
}

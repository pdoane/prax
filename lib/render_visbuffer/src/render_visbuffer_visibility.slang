// The visibility buffer renderer's visibility and shading: a pass that first draws which triangle each pixel shows, and
// one that then shades each pixel once. The shading pass finds the pixel's point on its triangle again from the words
// that the triangle's geometry gave it (IRenderGeometryTriangles, pr/render_geometry.slang), with the derivatives of
// what it interpolates there, and calls the materials and the shading models that every pass calls.
//
// The shading has a fragment shader for each shader of the set on a kind of geometry with triangles: one material type
// on one geometry, with its shading model. The visibility pass writes each pixel's shader to the stencil, and the
// shading draws each shader where the stencil holds it. pr_render_pass_shaders compiles the passes with a shader set
// (render_visbuffer_shaders.cmake).
//
// A pixel's visibility names its content, of the frame's contents in the renderer's order, in the top 8 bits of its
// first word, below them the draw plus one, so that zero is nothing, and the triangle's word of its geometry in its
// second.

#include "pr/render_reproject.slang"
#include "pr/render_whole.slang"

#include "render_visbuffer_frame.slang"

// Returns the words of the triangles of the content `content` (PrRenderContentViewInfo).
uint4 visibilityWords(uint content) {
    return frame.contentWords[content];
}

// Returns what a pixel of a triangle of the visibility pass's content shows.
uint2 visibilityOf<T : IRenderTriangles>(RenderTriangleVaryings input) {
    return uint2(frame.content << 24 | (input.draw + 1), input.triangle);
}

// Returns what a pixel of a masked material shows, as visibilityOf does, where its alpha reaches its cutoff. The
// pixel's point and the attributes of its material there are found from the triangle, as the shading finds them, so the
// alpha is the one that the shading would compute.
uint2 visibilityMaskOf<T : IRenderTriangles>(RenderTriangleVaryings input) {
    T.Corners corners;
    RenderSurfaceInputs inputs =
        T.inputs(visibilityWords(frame.content), input.draw, input.triangle, input.clip.xy, corners);
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    if (T.alpha(material, inputs, corners) < material.alphaCutoff)
        discard;
    return uint2(frame.content << 24 | (input.draw + 1), input.triangle);
}

// What the view shows in place of its color (PrRenderVisbufferShow).
static const uint kVisbufferShowNone = 0;
static const uint kVisbufferShowShadowSamples = 1;
static const uint kVisbufferShowShadowRatio = 2;
static const uint kVisbufferShowMotion = 3;
static const uint kVisbufferShowDisocclusion = 4;
static const uint kVisbufferShowHistory = 5;

// The frames of a history that the view shows as white.
static const float kVisbufferShowFrames = 32;

// Returns what the view shows at a pixel in place of its color, from the texture that it shows. A ratio is gray from
// black to white, motion is red and green about a middle gray at a step of 1/32 for each pixel, a pixel that its
// history does not continue is red, and a history's frames are gray up to kVisbufferShowFrames.
float4 visbufferShow(int2 pixel) {
    if (frame.shown == 0)
        return float4(1, 0, 1, 1);
    float4 value = prGpuGet<Texture2D<float4>>(frame.shown).Load(int3(pixel, 0));
    switch (frame.show) {
        case kVisbufferShowShadowSamples: {
            float ratio = value.y > 1e-4 ? saturate(value.x / value.y) : 1.0;
            return float4(ratio, ratio, ratio, 1);
        }
        case kVisbufferShowShadowRatio:
            return float4(value.x, value.x, value.x, 1);
        case kVisbufferShowMotion:
            return float4(saturate(value.xy / 32 + 0.5), 0.5, 1);
        case kVisbufferShowDisocclusion:
            return value.w <= 1 ? float4(1, 0, 0, 1) : float4(0, 0, 0, 1);
        default: {
            float frames = saturate(value.w / kVisbufferShowFrames);
            return float4(frames, frames, frames, 1);
        }
    }
}

// Returns the radiance of a pixel of a triangle of T, the triangles of a kind of geometry whose materials are of one
// shader of the set, as scene-referred linear sRGB times the view's exposure, for a frame of the shading class whose
// lights have no area if `Punctual` (PrRenderShadingClass). The stencil test runs the fragment shader only where the
// visibility pass drew a triangle of that shader.
float4 shadeWith<T : IRenderTriangles, let Punctual : bool>(float4 position) {
    uint2 shown = prGpuGet<Texture2D<uint2>>(frame.visibility).Load(int3(int2(position.xy), 0));
    uint content = shown.x >> 24;
    T.Corners corners;
    RenderSurfaceInputs inputs = T.inputs(visibilityWords(content), (shown.x & 0xffffff) - 1, shown.y, position.xy,
        corners);
    PrRenderMaterialRecord material = renderMaterial(inputs.material);
    float3 toEye = renderShadingToEye(frame.camera, inputs);
    if (frame.show != kVisbufferShowNone)
        return visbufferShow(int2(position.xy));
    RenderClusterLights lights = visbufferShadowedLightsAt(inputs.position, int2(position.xy));
    RenderSurroundings surroundings = visbufferSurroundingsAt(inputs, toEye);
    float4 radiance = Punctual ?
        T.radiance(material, inputs, corners, toEye, renderPunctualLights(lights), surroundings) :
        T.radiance(material, inputs, corners, toEye, lights, surroundings);
    return float4(radiance.rgb * frame.camera.exposure, 1);
}

// The shading of each class (PrRenderShadingClass), which the pass compiles for each shader.
float4 shadeOf<T : IRenderTriangles>(float4 position) {
    return shadeWith<T, false>(position);
}

float4 shadePunctualOf<T : IRenderTriangles>(float4 position) {
    return shadeWith<T, true>(position);
}

[shader("vertex")]
float4 shadeVertex(uint id : SV_VertexID) : SV_Position {
    return renderWholeTriangle(id);
}

// Returns the environment's radiance along the pixel's direction, as scene-referred linear sRGB times the view's
// exposure, where the pixel shows no surface.
[shader("fragment")]
float4 shadeBackground(float4 position : SV_Position) : SV_Target {
    if (frame.show != kVisbufferShowNone)
        return visbufferShow(int2(position.xy));
    float3 background = renderEnvironmentBackground(frame.environment, frame.camera, position.xy);
    return float4(background * frame.camera.exposure, 1);
}

// Returns the place in the view's target of a point of the world, by the four rows of a matrix to clip space.
float2 visbufferPixelOf(float4 rows[4], float3 position) {
    return renderReprojectPixel(renderReprojectClip(rows, position), frame.camera.targetExtent.xy);
}

// Writes the motion of each pixel of the view (pr/render_reproject.slang). A pixel of a mesh's triangle moves exactly
// as its point of the triangle moved: by the instance's previous matrix and its vertices' previous positions. A pixel
// of another kind of geometry, and of the background, moves as a point that did not move, which its depth gives.
[shader("compute")]
[numthreads(8, 8, 1)]
void visibilityMotion(uint3 id : SV_DispatchThreadID) {
    float2 extent = frame.camera.targetExtent.xy;
    if (float(id.x) >= extent.x || float(id.y) >= extent.y)
        return;
    float2 pixel = float2(id.xy) + 0.5;
    uint2 shown = prGpuGet<Texture2D<uint2>>(frame.visibility).Load(int3(int2(id.xy), 0));
    uint content = shown.x >> 24;
    float3 position;
    float3 previous;
    if (shown.x != 0 && frame.contentKinds[content / 4][content % 4] == 0) {
        RenderTriangles0.Corners corners;
        uint4 words = visibilityWords(content);
        RenderSurfaceInputs inputs = RenderTriangles0.inputs(words, (shown.x & 0xffffff) - 1, shown.y, pixel, corners);
        position = inputs.position;
        previous = renderMeshPreviousPosition(words, corners);
    } else {
        float depth = prGpuGet<Texture2D<float>>(frame.depth).Load(int3(int2(id.xy), 0));
        position = renderReprojectPosition(frame.clipToWorld, extent, pixel, max(depth, 1e-7));
        previous = position;
    }
    float2 moved = visbufferPixelOf(frame.previous, previous) - visbufferPixelOf(frame.current, position);
    prGpuGet<WTexture2D<float2>>(frame.motion).Store(id.xy, moved);
}

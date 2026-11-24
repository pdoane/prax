// The contract between the deferred renderer (pr/render_gbuffer.h) and a layout of its G-buffer: what a layout's source
// defines, which pr_render_gbuffer_shaders compiles with the renderer's passes (render_gbuffer_shaders.cmake).
//
// A layout is a structure whose fields are the G-buffer's targets, in order: each field is a float4 with the semantic
// SV_Target<index>, and the build names each target's format. The build makes RenderGbufferLayout the layout's
// structure. For each shading model that the layout stores, the layout's source makes the model's surface implement
// IRenderGbufferSurface, usually by an extension of the surface's structure. It defines renderGbufferModel and
// renderGbufferLoad, and reads the targets through renderGbufferTarget, which the renderer defines.
//
// A surface packs what its model's shading reads of it, and the parts of the point of the surface that shading reads
// beside it (RenderSurfaceInputs::normal). What a layout does not store of a surface is lost: a layout stores only the
// material types whose surfaces it holds whole (STORES), and the renderer draws every other type forward.

#pragma once

#include "pr/render_shading.slang"

// The shading model of a surface, as a layout stores it.
interface IRenderGbufferSurface : IRenderSurface {
    // Returns what the layout's targets hold of the surface, at the point that `inputs` describe, of the shading model
    // of index `model` (renderVariantModel), with `emission`, the factor that takes the surface's emission to luminance
    // (renderMaterialEmission).
    RenderGbufferLayout pack(RenderSurfaceInputs inputs, uint model, float emission);

    // Returns the surface that `stored` holds, and writes what it holds of the point of the surface to `inputs`, whose
    // position the renderer has reconstructed, and the factor of its emission to `emission`.
    static This unpack(RenderGbufferLayout stored, inout RenderSurfaceInputs inputs, out float emission);
}

// Returns the index of the shading model that `stored` holds (renderVariantModel). The layout defines it.
uint renderGbufferModel(RenderGbufferLayout stored);

// Returns what the layout's targets hold at a pixel of the view. The layout defines it, from renderGbufferTarget.
RenderGbufferLayout renderGbufferLoad(int2 pixel);

// Returns the four channels of target `target` at a pixel of the view, as its format reads them. The renderer defines
// it.
float4 renderGbufferTarget(uint target, int2 pixel);

// Returns a unit vector folded onto the octahedron and flattened into the square from -1 to 1, which two channels hold
// to their precision, for a layout's normals.
float2 renderGbufferEncodeNormal(float3 n) {
    float2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    if (n.z < 0)
        p = (1 - abs(p.yx)) * select(p >= 0, float2(1, 1), float2(-1, -1));
    return p;
}

// Returns the unit vector that renderGbufferEncodeNormal folded into `p`.
float3 renderGbufferDecodeNormal(float2 p) {
    float3 n = float3(p, 1 - abs(p.x) - abs(p.y));
    float fold = saturate(-n.z);
    n.xy += select(n.xy >= 0, float2(-fold, -fold), float2(fold, fold));
    return normalize(n);
}

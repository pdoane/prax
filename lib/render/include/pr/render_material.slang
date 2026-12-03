// What lib/render gives a material type: the material's textures, sampled with explicit derivatives, and the operations
// that most materials share. The file also holds what the passes call of a material type.
//
// A material type implements IRenderMaterial (pr/render_surface.slang). Its `surface` computes the surface of the
// type's shading model from a point of a mesh, the attributes that the type declares, the type's parameter record and
// the material's textures, such as a RenderPbrSurface for the model that the library ships (pr/render_brdf.slang).
//
// A material samples only through the functions of this file. A technique that shades a pixel away from the triangle's
// own draw, such as a visibility buffer, has no implicit derivatives to sample with. A material declares no slots: its
// textures are the ones that its material names. A device without bindless binds them for each draw, in the slots that
// this file declares.
//
// This file's slots are the Texture slots that a pass gives a draw's material (pr/render_scene.slang). The pipeline
// defines PR_RENDER_SLOT_MATERIAL_TEXTURES, how many it gives, at most kPrRenderMaterialMaxTextureSlots, and the number
// of each, PR_RENDER_SLOT_MATERIAL_TEXTURE_0 and after.

#pragma once

#include "pr/render_scene.slang"
#include "pr/render_surface.slang"

// ---------------------------------------------------------------------------------------------------------------------
// Textures

// Returns the record of a texture of the material.
PrRenderMaterialTextureRecord renderMaterialTextureRecord(RenderTexture texture) {
    return renderMaterialLoad<PrRenderMaterialTextureRecord>(texture.record);
}

#if defined(PR_RENDER_SLOTS)

#if !defined(PR_RENDER_SLOT_MATERIAL_TEXTURES)
#error "a pipeline defines PR_RENDER_SLOT_MATERIAL_TEXTURES and the number of each slot before pr/render_material.slang"
#elif PR_RENDER_SLOT_MATERIAL_TEXTURES > 16
#error "PR_RENDER_SLOT_MATERIAL_TEXTURES is at most kPrRenderMaterialMaxTextureSlots"
#endif

// The number of the Texture slots that the pass gives a draw's material.
static const uint kRenderMaterialTextureSlots = PR_RENDER_SLOT_MATERIAL_TEXTURES;

// Declares the material's texture slot `n` at the number that the pipeline gives it.
#define RENDER_MATERIAL_TEXTURE_SLOT(n) \
    PR_GPU_TEXTURE(Texture2D<float4>, renderSlotMaterialTexture##n, PR_RENDER_SLOT_MATERIAL_TEXTURE_##n)

// The textures of the draw's material that the draw samples, by their slot.
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 0
RENDER_MATERIAL_TEXTURE_SLOT(0);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 1
RENDER_MATERIAL_TEXTURE_SLOT(1);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 2
RENDER_MATERIAL_TEXTURE_SLOT(2);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 3
RENDER_MATERIAL_TEXTURE_SLOT(3);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 4
RENDER_MATERIAL_TEXTURE_SLOT(4);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 5
RENDER_MATERIAL_TEXTURE_SLOT(5);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 6
RENDER_MATERIAL_TEXTURE_SLOT(6);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 7
RENDER_MATERIAL_TEXTURE_SLOT(7);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 8
RENDER_MATERIAL_TEXTURE_SLOT(8);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 9
RENDER_MATERIAL_TEXTURE_SLOT(9);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 10
RENDER_MATERIAL_TEXTURE_SLOT(10);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 11
RENDER_MATERIAL_TEXTURE_SLOT(11);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 12
RENDER_MATERIAL_TEXTURE_SLOT(12);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 13
RENDER_MATERIAL_TEXTURE_SLOT(13);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 14
RENDER_MATERIAL_TEXTURE_SLOT(14);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 15
RENDER_MATERIAL_TEXTURE_SLOT(15);
#endif

// A read of a texture of the draw's material through its slot.
interface IRenderMaterialSlotRead {
    float4 read(Texture2D<float4> texture, SamplerState sampler);
}

// Returns `read` of the texture in the material's texture slot `slot`, or `otherwise` for a slot that the pass does not
// give.
float4 renderMaterialSlotRead<R : IRenderMaterialSlotRead>(uint slot, R read, float4 otherwise) {
    switch (slot) {
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 0
        case 0:
            return read.read(renderSlotMaterialTexture0, renderSlotMaterialTexture0Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 1
        case 1:
            return read.read(renderSlotMaterialTexture1, renderSlotMaterialTexture1Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 2
        case 2:
            return read.read(renderSlotMaterialTexture2, renderSlotMaterialTexture2Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 3
        case 3:
            return read.read(renderSlotMaterialTexture3, renderSlotMaterialTexture3Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 4
        case 4:
            return read.read(renderSlotMaterialTexture4, renderSlotMaterialTexture4Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 5
        case 5:
            return read.read(renderSlotMaterialTexture5, renderSlotMaterialTexture5Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 6
        case 6:
            return read.read(renderSlotMaterialTexture6, renderSlotMaterialTexture6Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 7
        case 7:
            return read.read(renderSlotMaterialTexture7, renderSlotMaterialTexture7Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 8
        case 8:
            return read.read(renderSlotMaterialTexture8, renderSlotMaterialTexture8Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 9
        case 9:
            return read.read(renderSlotMaterialTexture9, renderSlotMaterialTexture9Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 10
        case 10:
            return read.read(renderSlotMaterialTexture10, renderSlotMaterialTexture10Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 11
        case 11:
            return read.read(renderSlotMaterialTexture11, renderSlotMaterialTexture11Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 12
        case 12:
            return read.read(renderSlotMaterialTexture12, renderSlotMaterialTexture12Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 13
        case 13:
            return read.read(renderSlotMaterialTexture13, renderSlotMaterialTexture13Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 14
        case 14:
            return read.read(renderSlotMaterialTexture14, renderSlotMaterialTexture14Sampler);
#endif
#if PR_RENDER_SLOT_MATERIAL_TEXTURES > 15
        case 15:
            return read.read(renderSlotMaterialTexture15, renderSlotMaterialTexture15Sampler);
#endif
        default:
            return otherwise;
    }
}

// A read at `uv`, filtered for the derivatives of `uv` across one pixel to the right (`dx`) and one pixel down (`dy`).
struct RenderMaterialSlotGrad : IRenderMaterialSlotRead {
    float2 uv;
    float2 dx;
    float2 dy;

    float4 read(Texture2D<float4> texture, SamplerState sampler) {
        return texture.SampleGrad(sampler, uv, dx, dy);
    }
}

// A read at `uv` and a level of detail.
struct RenderMaterialSlotLevel : IRenderMaterialSlotRead {
    float2 uv;
    float level;

    float4 read(Texture2D<float4> texture, SamplerState sampler) {
        return texture.SampleLevel(sampler, uv, level);
    }
}

// Returns the value of a texture of the draw's material, whose record is `record`, at `uv`, filtered for the
// derivatives of `uv` across one pixel to the right (`dx`) and one pixel down (`dy`). A texture that no slot of the
// pass holds for the material reads as its record's value.
float4 renderMaterialTextureValue(RenderTexture texture, PrRenderMaterialTextureRecord record, float2 uv, float2 dx,
    float2 dy) {
    uint slot = texture.slotIsIndex ? texture.index : record.slot;
    if (slot >= texture.slots)
        return record.value;
    RenderMaterialSlotGrad read = {uv, dx, dy};
    return renderMaterialSlotRead(slot, read, record.value);
}

#else

// A device with bindless samples every texture of a material.
static const uint kRenderMaterialTextureSlots = 0xffffffff;

float4 renderMaterialTextureValue(RenderTexture texture, PrRenderMaterialTextureRecord record, float2 uv, float2 dx,
    float2 dy) {
    Texture2D<float4> sampled = prGpuGet<Texture2D<float4>>(record.texture);
    return sampled.SampleGrad(prGpuGet<SamplerState>(record.sampler), uv, dx, dy);
}

#endif

// Returns the texture of index `index` of a material whose type declares `textureCount` textures, as the build fills a
// type's Textures. A type that declares no more textures than the pass gives a material has each in the slot of its
// index. A material that reads the scene behind its surfaces gives the last of the pass's slots to that scene.
RenderTexture renderMaterialTexture(PrRenderMaterialRecord material, uint index, uint textureCount) {
    RenderTexture texture;
    texture.record = material.textures + index * kPrRenderMaterialTextureBytes;
    texture.index = index;
    texture.slotIsIndex = textureCount <= kRenderMaterialTextureSlots;
    bool behind = (material.flags & kPrRenderMaterialBehind) != 0 && kRenderMaterialTextureSlots != 0;
    texture.slots = kRenderMaterialTextureSlots - (behind ? 1 : 0);
    return texture;
}

// Returns true if the material names the texture, whether or not its texels have arrived.
bool renderMaterialHasTexture(RenderTexture texture) {
    return (renderMaterialTextureRecord(texture).flags & kPrRenderTextureNamed) != 0;
}

// Returns the value of a texture of the material at a set of coordinates, through the texture's transform, and its
// scale and bias: the texel times the scale plus the bias. A texture that the material does not name is white, and one
// whose texels have not arrived is the stand-in that the type declares for it, scaled and biased alike.
float4 renderMaterialSample(RenderTexture texture, RenderTexCoord coordinates) {
    PrRenderMaterialTextureRecord record = renderMaterialTextureRecord(texture);
    float2 at = coordinates.value;
    float2 dx = coordinates.dx;
    float2 dy = coordinates.dy;
    if ((record.flags & kPrRenderTextureTransformed) != 0) {
        // The rows are read here alone, the record's first field, so that a texture without a transform loads none.
        float4 row0 = renderMaterialLoad<float4>(texture.record);
        float4 row1 = renderMaterialLoad<float4>(texture.record + 16);
        at = float2(dot(row0.xy, at) + row0.z, dot(row1.xy, at) + row1.z);
        dx = float2(dot(row0.xy, dx), dot(row1.xy, dx));
        dy = float2(dot(row0.xy, dy), dot(row1.xy, dy));
    }
    return renderMaterialTextureValue(texture, record, at, dx, dy) * record.scale + record.bias;
}

// Returns the value of a texture of the material at the set of coordinates that the material names for it, of the
// type's `N` sets, as renderMaterialSample does. A set past the type's reads the last.
float4 renderMaterialSample<let N : int>(RenderTexture texture, RenderTexCoord sets[N]) {
    uint set = (renderMaterialTextureRecord(texture).flags >> kPrRenderTextureSetShift) & 0xff;
    // The set is chosen by a select of each, not by indexing the array with it: Metal's compiler reads a local array of
    // structures that a value indexes wrongly, where the sets interpolate with their derivatives.
    RenderTexCoord chosen = sets[0];
    [ForceUnroll]
    for (int i = 1; i < N; ++i)
        if (set >= uint(i))
            chosen = sets[i];
    return renderMaterialSample(texture, chosen);
}

// Returns the scalar that a texture gives an input: the channel of its value that the material names for it.
float renderMaterialScalar(RenderTexture texture, RenderTexCoord coordinates) {
    uint channel = (renderMaterialTextureRecord(texture).flags >> kPrRenderTextureChannelShift) & 3;
    return renderMaterialSample(texture, coordinates)[channel];
}

float renderMaterialScalar<let N : int>(RenderTexture texture, RenderTexCoord sets[N]) {
    uint channel = (renderMaterialTextureRecord(texture).flags >> kPrRenderTextureChannelShift) & 3;
    return renderMaterialSample(texture, sets)[channel];
}

// ---------------------------------------------------------------------------------------------------------------------
// Normals

// Returns the unit normal that a tangent-space normal gives a point of a surface, in the surface's frame, or the
// surface's own normal if the mesh has no tangents or the normal has no direction.
float3 renderMaterialFrameNormal(RenderSurfaceInputs inputs, float3 normal, float3 mapped) {
    float3 t = inputs.tangent.xyz - normal * dot(normal, inputs.tangent.xyz);
    float length2 = dot(t, t);
    if (length2 < 1e-12)
        return normal;
    t *= rsqrt(length2);
    float3 b = cross(normal, t) * inputs.tangent.w;
    float3 n = t * mapped.x + b * mapped.y + normal * mapped.z;
    return dot(n, n) > 1e-12 ? normalize(n) : normal;
}

// Returns the unit normal that a normal texture of the material gives a point of a surface: the texture's tangent-space
// normal, with its x and y scaled by `scale`, in the surface's frame. The texture holds each component of the normal
// mapped from [-1, 1] to [0, 1], as glTF's normal textures do. Returns the surface's own normal if the material lacks
// the texture or the mesh has no tangents.
float3 renderMaterialNormal<let N : int>(RenderTexture texture, float scale, RenderSurfaceInputs inputs,
    RenderTexCoord sets[N]) {
    if (!renderMaterialHasTexture(texture))
        return inputs.normal;
    float3 mapped = renderMaterialSample(texture, sets).xyz * 2 - 1;
    return renderMaterialFrameNormal(inputs, inputs.normal, float3(mapped.xy * scale, mapped.z));
}

// Returns the unit direction of the surface that the mesh's tangent gives, perpendicular to the unit normal `normal`
// and turned counterclockwise about it by `rotation` radians: the direction along which a material stretches an
// anisotropic lobe. A mesh without tangents gives a direction that is perpendicular to the normal and otherwise
// arbitrary.
float3 renderMaterialTangent(RenderSurfaceInputs inputs, float3 normal, float rotation) {
    float3 t = inputs.tangent.xyz - normal * dot(normal, inputs.tangent.xyz);
    float length2 = dot(t, t);
    if (length2 < 1e-12) {
        t = cross(normal, abs(normal.x) < 0.9 ? float3(1, 0, 0) : float3(0, 1, 0));
        length2 = dot(t, t);
    }
    t *= rsqrt(length2);
    float3 b = cross(normal, t) * (inputs.tangent.w < 0 ? -1.0 : 1.0);
    return t * cos(rotation) + b * sin(rotation);
}

// ---------------------------------------------------------------------------------------------------------------------
// A material type, as a pass calls it

// Returns the surface of `material`, a material of the type M, at a point of a mesh, with the attributes and the
// textures that the build filled for the type.
M.Surface renderMaterialSurface<M : IRenderMaterial>(PrRenderMaterialRecord material, RenderSurfaceInputs inputs,
    M.Attributes attributes, M.Textures textures) {
    return M.surface(inputs, attributes, renderMaterialLoad<M.Parameters>(material.parameters), textures);
}

// Returns the factor that takes what the surface of `material` emits to luminance in nits: 1 for an emission that is
// luminance, and the reciprocal of the view's exposure for one that is the view's (kPrRenderMaterialDisplayEmission),
// which the view's exposure then brings back to the value that the material gives.
float renderMaterialEmission(PrRenderMaterialRecord material) {
    return (material.flags & kPrRenderMaterialDisplayEmission) != 0 ? 1 / renderViewExposure() : 1;
}

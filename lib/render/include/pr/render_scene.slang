// lib/render's scene, as shaders read it: the records of the instances, draws, mesh parts and materials, a mesh's
// geometry and the formats of its attributes, and the transforms between a mesh, the world and a view.
//
// The shaders compile for two binding tiers. By default they reach the scene's resources by the handles that the
// functions take (pr/render_records.h) and that the records hold. With PR_RENDER_SLOTS defined, for a device without
// bindless, they reach them through slots: a function then reads the slot that its file declares, and does not read the
// handle of the parameter that names the same resource. Only the accessors differ, so the functions that call them
// serve both tiers.
//
// A file declares only the slots that its own functions read, and every entry point of a source has every slot that the
// source declares (pr/gpu.h). So each pass's entry points are a source of their own, which includes the files whose
// functions it calls. A file names the resources that its slots hold, and the pipeline that includes it gives each slot
// its number: before the include, the pipeline's header defines the macro that each file's top comment lists, as a
// literal. The pipeline's C code binds at the same macros. A file that misses one of its macros does not compile.
//
// This file's slots are Buffer slots: PR_RENDER_SLOT_INSTANCES, PR_RENDER_SLOT_DRAWS, PR_RENDER_SLOT_PARTS and
// PR_RENDER_SLOT_MATERIALS, for the records of the scene's instances and draws and of the renderer's parts and
// materials.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_frame.slang"
#include "pr/render_records.h"
#include "pr/render_surface.slang"

// ---------------------------------------------------------------------------------------------------------------------
// Records

#if defined(PR_RENDER_SLOTS)

#if !defined(PR_RENDER_SLOT_INSTANCES) || !defined(PR_RENDER_SLOT_DRAWS) || !defined(PR_RENDER_SLOT_PARTS) || \
    !defined(PR_RENDER_SLOT_MATERIALS)
#error "a pipeline defines PR_RENDER_SLOT_INSTANCES, _DRAWS, _PARTS and _MATERIALS before pr/render_scene.slang"
#endif

PR_GPU_BUFFER(ByteAddressBuffer, renderSlotInstances, PR_RENDER_SLOT_INSTANCES);
PR_GPU_BUFFER(ByteAddressBuffer, renderSlotDraws, PR_RENDER_SLOT_DRAWS);
PR_GPU_BUFFER(ByteAddressBuffer, renderSlotParts, PR_RENDER_SLOT_PARTS);
PR_GPU_BUFFER(ByteAddressBuffer, renderSlotMaterials, PR_RENDER_SLOT_MATERIALS);

// Return the record at an index of the scene's instances and draws, and of the renderer's parts and materials, in the
// buffers of `scene`.
PrRenderInstanceRecord renderInstance(PrRenderSceneRecord scene, uint index) {
    return renderSlotInstances.Load<PrRenderInstanceRecord>(index * kPrRenderInstanceBytes);
}

PrRenderDrawRecord renderDraw(PrRenderSceneRecord scene, uint index) {
    return renderSlotDraws.Load<PrRenderDrawRecord>(index * kPrRenderDrawBytes);
}

PrRenderPartRecord renderPart(PrRenderSceneRecord scene, uint index) {
    return renderSlotParts.Load<PrRenderPartRecord>(index * kPrRenderPartBytes);
}

PrRenderMaterialRecord renderMaterial(PrRenderSceneRecord scene, uint index) {
    return renderSlotMaterials.Load<PrRenderMaterialRecord>(index * kPrRenderMaterialBytes);
}

// Returns what the materials' buffer of `scene` holds at an offset in bytes, which a material's record names: the
// material's parameter record, as the structure that its type defines for it, or one of its textures.
T renderMaterialLoad<T>(PrRenderSceneRecord scene, uint offset) {
    return renderSlotMaterials.Load<T>(offset);
}

#else

PrRenderInstanceRecord renderInstance(PrRenderSceneRecord scene, uint index) {
    return prGpuLoad<PrRenderInstanceRecord>(scene.instances, index * kPrRenderInstanceBytes);
}

PrRenderDrawRecord renderDraw(PrRenderSceneRecord scene, uint index) {
    return prGpuLoad<PrRenderDrawRecord>(scene.draws, index * kPrRenderDrawBytes);
}

PrRenderPartRecord renderPart(PrRenderSceneRecord scene, uint index) {
    return prGpuLoad<PrRenderPartRecord>(scene.parts, index * kPrRenderPartBytes);
}

PrRenderMaterialRecord renderMaterial(PrRenderSceneRecord scene, uint index) {
    return prGpuLoad<PrRenderMaterialRecord>(scene.materials, index * kPrRenderMaterialBytes);
}

T renderMaterialLoad<T>(PrRenderSceneRecord scene, uint offset) {
    return prGpuLoad<T>(scene.materials, offset);
}

#endif

// Returns a material's record, and what the materials' buffer holds at an offset, in the frame's materials
// (renderFrameMaterials).
PrRenderMaterialRecord renderMaterial(uint index) {
    PrRenderSceneRecord records = {};
    records.materials = renderFrameMaterials();
    return renderMaterial(records, index);
}

// Returns true if a material's surface of `alpha` stops a ray of light, for a number `random` from 0 to 1. A masked
// surface stops it where its alpha reaches the cutoff. A blended surface stops it where its alpha is above `random`, so
// that with numbers spread evenly it passes the part of the light that it does not cover, 1 - alpha, as a tracer passes
// it (Enderton et al., "Stochastic Transparency", I3D 2010). A material that reads the scene behind it transmits the
// light that it passes, and stops none. An opaque surface stops every ray.
bool renderAlphaStopsLight(PrRenderMaterialRecord material, float alpha, float random) {
    if ((material.flags & kPrRenderMaterialBehind) != 0)
        return false;
    uint mode = material.flags & kPrRenderMaterialAlphaMode;
    if (mode == kPrRenderMaterialBlend)
        return alpha > random;
    return mode != kPrRenderMaterialMask || alpha >= material.alphaCutoff;
}

T renderMaterialLoad<T>(uint offset) {
    PrRenderSceneRecord records = {};
    records.materials = renderFrameMaterials();
    return renderMaterialLoad<T>(records, offset);
}

// Returns the frame's time in seconds, which the application gives the renderer. A material that changes with time
// reads it here, so that every pass of a frame computes the material at one time.
float renderSceneTime() {
    return renderFrameTime();
}

// Returns the factor that scales the scene's luminance into the values of the view's color, for a material whose values
// are the view's and not the scene's. It is 1 in a pass that stores no color.
float renderViewExposure() {
    return renderFrameCamera().exposure;
}

// ---------------------------------------------------------------------------------------------------------------------
// Vertices

// A vertex of a mesh's geometry: what a layout's vertex shader fetches from a buffer of PrRenderGeometryRecord at
// locations 0 to 2 (RenderLayoutVertex), or what a pass pulls from the mesh's buffers (renderVertexPull). It is a value
// that a shader builds, not a shader's input, so its fields carry no locations: the WGSL that Slang emits for such a
// structure gives every field location 0, which WebGPU rejects. The attributes that a material reads follow the
// geometry at the next locations, from a buffer of the layout that its type declares.
struct RenderVertex {
    float3 position;
    float4 normal;      // xyz, of unit length
    float4 tangent;     // xyz, of unit length or zero, and the handedness in w
};

// The first location of the attributes that a material reads.
static const uint kRenderAttributeLocation = 3;

// Return the values of words as a vertex layout reads them in each format of lib/gpu (PrGpuVertexFormat): signed
// normalized values map their largest to 1 and nothing below -1, unsigned normalized ones their largest to 1, and
// halves are IEEE 754 binary16.
float4 renderSnorm16x4(uint low, uint high) {
    int4 values = int4(int(low << 16) >> 16, int(low) >> 16, int(high << 16) >> 16, int(high) >> 16);
    return max(float4(values) / 32767.0, -1.0);
}

float2 renderSnorm16x2(uint word) {
    int2 values = int2(int(word << 16) >> 16, int(word) >> 16);
    return max(float2(values) / 32767.0, -1.0);
}

float4 renderUnorm16x4(uint low, uint high) {
    return float4(uint4(low, low >> 16, high, high >> 16) & 0xffff) / 65535.0;
}

float2 renderUnorm16x2(uint word) {
    return float2(uint2(word, word >> 16) & 0xffff) / 65535.0;
}

float4 renderUnorm8x4(uint word) {
    uint4 values = uint4(word, word >> 8, word >> 16, word >> 24) & 0xff;
    return float4(values) / 255.0;
}

float4 renderSnorm8x4(uint word) {
    int4 values = int4(int(word << 24) >> 24, int(word << 16) >> 24, int(word << 8) >> 24, int(word) >> 24);
    return max(float4(values) / 127.0, -1.0);
}

uint4 renderUint8x4(uint word) {
    return uint4(word, word >> 8, word >> 16, word >> 24) & 0xff;
}

float2 renderHalf2(uint word) {
    return f16tof32(uint2(word, word >> 16));
}

float4 renderHalf4(uint low, uint high) {
    return f16tof32(uint4(low, low >> 16, high, high >> 16));
}

// Returns a set of texture coordinates without derivatives, for a pass that samples no texture by them.
RenderTexCoord renderTexCoordAt(float2 value) {
    RenderTexCoord coordinates;
    coordinates.value = value;
    coordinates.dx = float2(0, 0);
    coordinates.dy = float2(0, 0);
    return coordinates;
}

#if !defined(PR_RENDER_SLOTS)

// Returns the index of the vertex that the index at `ordinal` of a part's indices names.
uint renderIndexPull(PrRenderPartRecord part, uint ordinal) {
    return prGpuLoad<uint>(part.indices, (part.firstIndex + ordinal) * kPrRenderIndexBytes);
}

// Returns the vertex of a part's geometry that the index `index` names, as a vertex layout would fetch it. A shader
// that pulls its vertices calls it, which needs a device with bindless.
RenderVertex renderVertexPull(PrRenderPartRecord part, uint index) {
    PrRenderGeometryRecord stored =
        prGpuLoad<PrRenderGeometryRecord>(part.geometry, (part.firstVertex + index) * kPrRenderGeometryBytes);
    RenderVertex vertex;
    vertex.position = float3(stored.position[0], stored.position[1], stored.position[2]);
    vertex.normal = renderSnorm16x4(stored.normal[0], stored.normal[1]);
    vertex.tangent = renderSnorm16x4(stored.tangent[0], stored.tangent[1]);
    return vertex;
}

// The corners of a triangle of a draw at a point of the triangle, from which a technique that shades away from the
// triangle's draw interpolates the attributes that a material reads: the indices of the corners' vertices, their
// weights at the point, and the derivatives of the weights across one pixel to the right and one pixel down.
struct RenderCorners {
    PrRenderDrawRecord draw;
    uint index[3];
    float3 weights;
    float3 weightsDx;
    float3 weightsDy;
};

// Returns the word at `offset` bytes into the vertex `index` of a draw's attributes, whose vertices are `stride` bytes.
uint renderAttributeWord(PrRenderDrawRecord draw, uint index, uint stride, uint offset) {
    return prGpuLoad<uint>(draw.attributes, (draw.firstAttribute + index) * stride + offset);
}

#endif

// ---------------------------------------------------------------------------------------------------------------------
// Transforms

// Returns a mesh's point in the world.
float3 renderWorldPoint(PrRenderInstanceRecord instance, float3 point) {
    float4 p = float4(point, 1);
    return float3(dot(instance.world[0], p), dot(instance.world[1], p), dot(instance.world[2], p));
}

// Returns a mesh's direction in the world, such as a tangent, not of unit length.
float3 renderWorldDirection(PrRenderInstanceRecord instance, float3 direction) {
    return float3(dot(instance.world[0].xyz, direction), dot(instance.world[1].xyz, direction),
        dot(instance.world[2].xyz, direction));
}

// Returns -1 if the instance's matrix reflects, which reverses the winding of its triangles, and 1 otherwise.
float renderWorldSign(PrRenderInstanceRecord instance) {
    return dot(cross(instance.world[0].xyz, instance.world[1].xyz), instance.world[2].xyz) < 0 ? -1.0 : 1.0;
}

// Returns a mesh's normal in the world, not of unit length. It is the normal times the cofactors of the instance's
// matrix, which keeps it perpendicular to its surface under any scale. The cofactors of a matrix that reflects turn the
// normal to the surface's inner side, so the sign of the matrix turns it back.
float3 renderWorldNormal(PrRenderInstanceRecord instance, float3 normal) {
    float3 r0 = instance.world[0].xyz;
    float3 r1 = instance.world[1].xyz;
    float3 r2 = instance.world[2].xyz;
    float3 cofactors = float3(dot(cross(r1, r2), normal), dot(cross(r2, r0), normal), dot(cross(r0, r1), normal));
    return cofactors * renderWorldSign(instance);
}

// Returns the largest factor by which the instance scales a length along one of the mesh's axes.
float renderWorldScale(PrRenderInstanceRecord instance) {
    float3 x = float3(instance.world[0].x, instance.world[1].x, instance.world[2].x);
    float3 y = float3(instance.world[0].y, instance.world[1].y, instance.world[2].y);
    float3 z = float3(instance.world[0].z, instance.world[1].z, instance.world[2].z);
    return sqrt(max(dot(x, x), max(dot(y, y), dot(z, z))));
}

// Returns the world's point in a view's clip space.
float4 renderClipPoint(PrRenderViewRecord view, float3 point) {
    float4 p = float4(point, 1);
    return float4(dot(view.viewProjection[0], p), dot(view.viewProjection[1], p), dot(view.viewProjection[2], p),
        dot(view.viewProjection[3], p));
}

// Returns the world's point in the clip space of the frame's camera (kPrRenderViewCamera) or of the light that casts
// its shadow (kPrRenderViewLight).
float4 renderClipPoint(uint view, float3 point) {
    if (view == kPrRenderViewLight)
        return renderClipPoint(renderFrameShadow().view, point);
    return renderClipPoint(renderFrameCamera().view, point);
}

// Returns a number from 0 to 1 for the texel of the frame's shadow map that holds a point of the world: Jimenez's
// interleaved gradient noise of the texel ("Next Generation Post Processing in Call of Duty: Advanced Warfare",
// SIGGRAPH 2014). Its numbers are spread evenly over any few texels, so a filter of the map over a blended surface
// whose draws stop light by them (renderAlphaStopsLight) passes the part of the light that the surface does not cover.
float renderShadowDither(float3 point) {
    PrRenderShadowRecord shadow = renderFrameShadow();
    float4 clip = renderClipPoint(shadow.view, point);
    float2 texel = floor((clip.xy / clip.w * 0.5 + 0.5) * shadow.size);
    return frac(52.9829189 * frac(dot(texel, float2(0.06711056, 0.00583715))));
}

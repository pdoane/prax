// lib/render's mesh geometry (pr/render_geometry.slang): instances of meshes, whose draws are lib/render's mesh
// content's (pr/render_content.h). What a draw carries from its vertex shader to its fragment shader of the mesh's
// vertices, the point of the surface that a fragment offers a material, and a triangle of a draw found again from its
// records. The attributes that a material's type declares travel beside them, in varyings that the build generates for
// each layout of a vertex, and the build makes the geometry of each layout from them (render_shaders_check.cmake).
//
// A draw's push data (PrRenderDrawPush) names the draw and the buffers of the records of its scene: `data0` the
// instances', `data1` the draws' and `data2` the parts'. The materials' are the frame's (renderFrameMaterials).

#pragma once

#include "pr/render_geometry.slang"
#include "pr/render_scene.slang"
#include "pr/render_surface.slang"

struct RenderVaryings {
    float4 clip : SV_Position;
    float3 position : TEXCOORD0;    // in the world
    float3 normal : TEXCOORD1;      // in the world, not of unit length
    float4 tangent : TEXCOORD2;     // in the world, not of unit length, and the handedness in the world in w
    nointerpolation uint instance : TEXCOORD3;
    nointerpolation uint material : TEXCOORD4;
    nointerpolation uint flags : TEXCOORD5;     // the draw's flags
};

// The first TEXCOORD of the attributes that a material's type declares.
static const uint kRenderAttributeVarying = 8;

// Returns the records of a mesh content's scene from the words that name their buffers: `data0` to `data2` of a draw's
// push data, or of a content's words (PrRenderContent).
PrRenderSceneRecord renderMeshRecords(uint instances, uint draws, uint parts) {
    PrRenderSceneRecord records;
    records.instances = instances;
    records.draws = draws;
    records.parts = parts;
    records.materials = renderFrameMaterials();
    return records;
}

// Returns the records of the scene of the push data's draw.
PrRenderSceneRecord renderMeshScene() {
    return renderMeshRecords(renderPush.data0, renderPush.data1, renderPush.data2);
}

// Returns what a vertex of the draw `index` of `scene` carries of its geometry, at its place in the frame's view.
RenderVaryings renderVaryings(RenderVertex vertex, PrRenderSceneRecord scene, uint index) {
    PrRenderDrawRecord draw = renderDraw(scene, index);
    PrRenderInstanceRecord instance = renderInstance(scene, draw.instance);
    RenderVaryings out;
    out.position = renderWorldPoint(instance, vertex.position);
    out.normal = renderWorldNormal(instance, vertex.normal.xyz);
    float handedness = vertex.tangent.w * renderWorldSign(instance);
    out.tangent = float4(renderWorldDirection(instance, vertex.tangent.xyz), handedness);
    out.instance = draw.instance;
    out.material = draw.material;
    out.flags = draw.flags;
    out.clip = renderClipPoint(renderFrameView(), out.position);
    return out;
}

// Returns the point of a surface that a fragment shows. `isFront` is false on a triangle's back face, which only a
// double-sided material draws, and whose frame is reversed. The function takes derivatives of the fragment's position,
// so a fragment shader calls it before any branch. They are the fine derivatives, which every device computes alike.
RenderSurfaceInputs renderVaryingInputs(RenderVaryings input, bool isFront) {
    float facing = isFront ? 1.0 : -1.0;
    RenderSurfaceInputs inputs;
    inputs.position = input.position;
    inputs.normal = normalize(input.normal) * facing;
    // The triangle is flat, so the differences of its position between neighboring pixels lie in its plane.
    float3 across = cross(prGpuDdxFine(input.position), prGpuDdyFine(input.position));
    inputs.geometricNormal = normalize(dot(across, inputs.normal) < 0 ? -across : across);
    inputs.tangent = float4(input.tangent.xyz * facing, input.tangent.w);
    inputs.worldScale = renderWorldScale(renderInstance(renderMeshScene(), input.instance));
    inputs.material = input.material;
    return inputs;
}

#if !defined(PR_RENDER_SLOTS)

// ---------------------------------------------------------------------------------------------------------------------
// Triangles

// The corners of a triangle of an instance's mesh: their positions in the world, their normals and tangents in the
// mesh, which are linear in the corners and are taken to the world once at a point of the triangle, and the indices of
// their vertices in the mesh.
struct RenderMeshTriangle {
    float3 position[3];
    float3 normal[3];
    float4 tangent[3];      // the handedness in the mesh in w
    uint index[3];
};

// Returns the triangle `primitive` of a part of an instance's mesh.
RenderMeshTriangle renderMeshTriangle(PrRenderInstanceRecord instance, PrRenderPartRecord part, uint primitive) {
    RenderMeshTriangle triangle;
    for (uint corner = 0; corner < 3; ++corner) {
        uint index = renderIndexPull(part, primitive * 3 + corner);
        RenderVertex vertex = renderVertexPull(part, index);
        triangle.index[corner] = index;
        triangle.position[corner] = renderWorldPoint(instance, vertex.position);
        triangle.normal[corner] = vertex.normal.xyz;
        triangle.tangent[corner] = vertex.tangent;
    }
    return triangle;
}

// Returns what the vertex `id` of a draw that is not indexed and starts at vertex zero carries to a pass that records
// which triangle each pixel shows. `id` then counts the part's indices on every device, so the shader pulls the vertex
// itself and knows its triangle without asking the device for it.
RenderTriangleVaryings renderMeshTriangleVertex(uint id) {
    PrRenderSceneRecord scene = renderMeshScene();
    PrRenderDrawRecord draw = renderDraw(scene, renderPush.draw);
    PrRenderPartRecord part = renderPart(scene, draw.part);
    RenderTriangleVaryings out;
    out.clip = renderVaryings(renderVertexPull(part, renderIndexPull(part, id)), scene, renderPush.draw).clip;
    out.draw = renderPush.draw;
    out.triangle = id / 3;
    return out;
}

// Returns the point of a surface that the pixel at `pixel` shows of the triangle `primitive` of the draw `index` of the
// scene whose records `words` name (renderMeshRecords: y the instances', z the draws', w the parts'), and writes the
// triangle's corners at that point to `corners`, from which a material's attributes are interpolated with their
// derivatives.
RenderSurfaceInputs renderMeshTriangleInputs(uint4 words, uint index, uint primitive, float2 pixel,
    out RenderCorners corners) {
    PrRenderSceneRecord scene = renderMeshRecords(words.y, words.z, words.w);
    PrRenderDrawRecord draw = renderDraw(scene, index);
    PrRenderInstanceRecord instance = renderInstance(scene, draw.instance);
    RenderMeshTriangle triangle = renderMeshTriangle(instance, renderPart(scene, draw.part), primitive);
    RenderTrianglePoint point = renderTrianglePoint(triangle.position[0], triangle.position[1], triangle.position[2],
        pixel, (draw.flags & kPrRenderDrawMirrored) != 0);
    return renderMeshPointInputs(draw, instance, triangle, point, corners);
}

// Returns the point of a surface where a ray meets the triangle `primitive` of the draw `index` of the scene whose
// records `words` name, at `point`, and writes the triangle's corners at that point to `corners`, with the derivatives
// of their weights by the ray's steps.
RenderSurfaceInputs renderMeshRayInputs(uint4 words, uint index, uint primitive, RenderRayPoint point,
    out RenderCorners corners) {
    PrRenderSceneRecord scene = renderMeshRecords(words.y, words.z, words.w);
    PrRenderDrawRecord draw = renderDraw(scene, index);
    PrRenderInstanceRecord instance = renderInstance(scene, draw.instance);
    RenderMeshTriangle triangle = renderMeshTriangle(instance, renderPart(scene, draw.part), primitive);
    RenderTrianglePoint weights = renderRayTrianglePoint(triangle.position[0], triangle.position[1],
        triangle.position[2], point);
    return renderMeshPointInputs(draw, instance, triangle, weights, corners);
}

// Returns where the point of a triangle's corners, at their weights, was in the world one frame earlier: the corners'
// previous positions of an instance that deforms, or their positions, through the instance's previous matrix. `words`
// name the scene's records, as renderMeshTriangleInputs takes them.
float3 renderMeshPreviousPosition(uint4 words, RenderCorners corners) {
    PrRenderSceneRecord scene = renderMeshRecords(words.y, words.z, words.w);
    PrRenderInstanceRecord instance = renderInstance(scene, corners.draw.instance);
    PrRenderPartRecord part = renderPart(scene, corners.draw.part);
    float3 local = float3(0, 0, 0);
    for (uint corner = 0; corner < 3; ++corner) {
        uint index = corners.index[corner];
        float3 position;
        if (instance.previousPositions != 0) {
            uint at = (index + part.firstVertex) * kPrRenderPositionBytes;
            position = asfloat(uint3(prGpuLoad<uint>(instance.previousPositions, at),
                prGpuLoad<uint>(instance.previousPositions, at + 4), prGpuLoad<uint>(instance.previousPositions, at + 8)));
        } else {
            position = renderVertexPull(part, index).position;
        }
        local += position * corners.weights[corner];
    }
    float4 p = float4(local, 1);
    return float3(dot(instance.previousWorld[0], p), dot(instance.previousWorld[1], p),
        dot(instance.previousWorld[2], p));
}

// Returns the point of a surface at the weights of a triangle's corners, and writes the corners at that point.
RenderSurfaceInputs renderMeshPointInputs(PrRenderDrawRecord draw, PrRenderInstanceRecord instance,
    RenderMeshTriangle triangle, RenderTrianglePoint point, out RenderCorners corners) {
    float3 w = point.weights;
    float facing = point.isFront ? 1.0 : -1.0;

    float3 normal = triangle.normal[0] * w.x + triangle.normal[1] * w.y + triangle.normal[2] * w.z;
    float3 tangent = triangle.tangent[0].xyz * w.x + triangle.tangent[1].xyz * w.y + triangle.tangent[2].xyz * w.z;
    RenderSurfaceInputs inputs;
    inputs.position = triangle.position[0] * w.x + triangle.position[1] * w.y + triangle.position[2] * w.z;
    inputs.normal = normalize(renderWorldNormal(instance, normal)) * facing;
    float3 across = cross(triangle.position[1] - triangle.position[0], triangle.position[2] - triangle.position[0]);
    inputs.geometricNormal = normalize(dot(across, inputs.normal) < 0 ? -across : across);
    inputs.tangent = float4(renderWorldDirection(instance, tangent) * facing,
        triangle.tangent[0].w * renderWorldSign(instance));
    inputs.worldScale = renderWorldScale(instance);
    inputs.material = draw.material;
    corners.draw = draw;
    corners.index = triangle.index;
    corners.weights = w;
    corners.weightsDx = point.weightsDx;
    corners.weightsDy = point.weightsDy;
    return inputs;
}

#endif

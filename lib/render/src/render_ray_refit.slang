// lib/render's refit of a deforming instance's bottom level in a ray scene in buffers (pr/render_ray_records.h): one
// dispatch writes the corners of the level's triangles from the instance's deformed vertices, and a second, after a
// barrier, the box of each node from the triangles of its subtree, which are consecutive. The tree keeps its shape, so
// a refit is as correct as a build, and slower to traverse as the vertices move farther from where it was built.
//
// With PR_RENDER_SLOTS defined, for a device without bindless, the dispatches reach their buffers through slots: the
// slots of render_ray_refit_slots.h.

#include "pr/gpu.slang"
#include "pr/render_ray_records.h"
#include "pr/render_records.h"

#include "render/src/render_ray_refit_slots.h"

// What one refit reads: where the level's triangles, nodes and ranges lie in the scene's buffer, in bytes, how many
// there are, and, by geometry of the level, the first index of the part in the mesh's indices and the first vertex of
// the instance's in the deformed vertices, two words for each geometry.
struct RefitPush {
    uint data;              // the storage handle of the scene's buffer
    uint vertices;          // the storage handle of the deformed vertices
    uint indices;           // the handle of the mesh's indices
    uint triangles;
    uint triangleCount;
    uint nodes;
    uint nodeCount;
    uint ranges;
    uint geometries;
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
PR_GPU_PUSH(RefitPush, push);

#if defined(PR_RENDER_SLOTS)

PR_GPU_RW_BUFFER(RWByteAddressBuffer, refitSlotData, RENDER_RAY_REFIT_SLOT_DATA);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, refitSlotVertices, RENDER_RAY_REFIT_SLOT_VERTICES);
PR_GPU_BUFFER(ByteAddressBuffer, refitSlotIndices, RENDER_RAY_REFIT_SLOT_INDICES);

RWByteAddressBuffer refitData() {
    return refitSlotData;
}

float3 refitVertex(uint index) {
    uint at = index * kPrRenderGeometryBytes;
    return asfloat(uint3(refitSlotVertices.Load(at), refitSlotVertices.Load(at + 4), refitSlotVertices.Load(at + 8)));
}

uint refitIndex(uint ordinal) {
    return refitSlotIndices.Load(ordinal * kPrRenderIndexBytes);
}

#else

RWByteAddressBuffer refitData() {
    return prGpuGet<RWByteAddressBuffer>(push.data);
}

float3 refitVertex(uint index) {
    RWByteAddressBuffer vertices = prGpuGet<RWByteAddressBuffer>(push.vertices);
    uint at = index * kPrRenderGeometryBytes;
    return asfloat(uint3(vertices.Load(at), vertices.Load(at + 4), vertices.Load(at + 8)));
}

uint refitIndex(uint ordinal) {
    return prGpuLoad<uint>(push.indices, ordinal * kPrRenderIndexBytes);
}

#endif

// Writes the corners of one triangle of the level from the deformed vertices that its part's indices name.
[shader("compute")]
[numthreads(64, 1, 1)]
void refitTriangles(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.triangleCount)
        return;
    RWByteAddressBuffer data = refitData();
    uint at = push.triangles + id.x * kPrRenderRayTriangleBytes;
    uint geometry = data.Load(at + 12) & ~kPrRenderRayOpaque;
    uint primitive = data.Load(at + 28);
    uint firstIndex = data.Load(push.geometries + geometry * 8);
    uint firstVertex = data.Load(push.geometries + geometry * 8 + 4);
    for (uint corner = 0; corner < 3; ++corner) {
        float3 p = refitVertex(firstVertex + refitIndex(firstIndex + primitive * 3 + corner));
        data.Store3(at + corner * 16, asuint(p));
    }
}

// Writes the box of one node from the triangles of its subtree.
[shader("compute")]
[numthreads(64, 1, 1)]
void refitNodes(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.nodeCount)
        return;
    RWByteAddressBuffer data = refitData();
    uint first = data.Load(push.ranges + id.x * 8);
    uint count = data.Load(push.ranges + id.x * 8 + 4);
    float3 low = float3(3.0e38, 3.0e38, 3.0e38);
    float3 high = -low;
    for (uint k = 0; k < count; ++k) {
        uint at = push.triangles + (first + k) * kPrRenderRayTriangleBytes;
        for (uint corner = 0; corner < 3; ++corner) {
            float3 p = asfloat(data.Load3(at + corner * 16));
            low = min(low, p);
            high = max(high, p);
        }
    }
    uint node = push.nodes + id.x * kPrRenderRayNodeBytes;
    data.Store3(node, asuint(low));
    data.Store3(node + 16, asuint(high));
}

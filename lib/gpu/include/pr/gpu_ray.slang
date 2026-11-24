// The shaders' side of pr/gpu_ray.h: rays traced through a scene from compute and fragment shaders.
//
// A scene is any structure that implements IPrGpuRayScene. A device with PrGpuFeatureFlag_RayQuery traces through its
// top-level acceleration structures (PrGpuStructureScene), on the targets whose APIs have ray queries. A device without
// it traces through a scene that a library keeps in buffers and traverses in the shader, behind the same interface, as
// lib/render's ray scene does (pr/render_rays.slang). A shader written against the interface traces either.
//
// A ray meets a triangle of an opaque geometry as a hit. It meets a triangle of a geometry that is not opaque as a
// candidate, which the trace hands to the shader's filter (IPrGpuRayFilter) as it meets it, in no particular order. A
// candidate that the filter accepts is a hit. An alpha-masked material is a filter that samples its alpha at the
// candidate. A filter may be called for a candidate that lies beyond the nearest hit, and its answer then changes
// nothing.

#pragma once

#include "pr/gpu.slang"

// A ray, and the part of it that a trace searches: the points origin + t * direction for t from tMin to tMax. The
// direction need not have unit length, and t is measured in its lengths. Its 3-vectors make it no layout of a buffer
// (pr/gpu.slang), so a shader that reads rays from a buffer reads two 4-vectors.
struct PrGpuRay {
    float3 origin;
    float tMin;
    float3 direction;
    float tMax;
};

// What a trace skips.
static const uint kPrGpuRayOpaque = 1u << 0;        // every triangle is opaque, and the filter is never called
static const uint kPrGpuRayCullBack = 1u << 1;      // a triangle that the ray meets from behind is skipped
static const uint kPrGpuRayCullFront = 1u << 2;     // a triangle that the ray meets from the front is skipped

// The flags of an instance (pr/gpu_ray.h's PrGpuInstanceFlags), which a scene that a shader traverses reads.
static const uint PrGpuInstanceFlag_ForceOpaque = 1u << 0;
static const uint PrGpuInstanceFlag_ForceCandidate = 1u << 1;
static const uint PrGpuInstanceFlag_FlipFacing = 1u << 2;

// The instance of a hit that is a miss.
static const uint kPrGpuRayMiss = 0xffffffffu;

// Where a ray meets a triangle: a hit, or a candidate that a filter decides.
struct PrGpuRayHit {
    float t;
    uint instance;          // the instance's id (PrGpuInstance::id), or kPrGpuRayMiss
    uint geometry;          // the geometry of the instance's bottom level
    uint primitive;         // the triangle in its geometry

    // The weights of the triangle's second and third vertices at the point. The first vertex's weight is one minus
    // both.
    float2 barycentrics;

    // The ray meets the triangle's front face, the side from which its vertices run counterclockwise in the space of
    // its mesh.
    bool front;

    // Returns true if the ray met a triangle.
    bool hits() {
        return instance != kPrGpuRayMiss;
    }
}

// Returns the hit of a ray that meets nothing.
PrGpuRayHit prGpuRayMissed() {
    PrGpuRayHit hit;
    hit.t = 0;
    hit.instance = kPrGpuRayMiss;
    hit.geometry = 0;
    hit.primitive = 0;
    hit.barycentrics = float2(0, 0);
    hit.front = false;
    return hit;
}

// Decides whether a candidate is a hit.
interface IPrGpuRayFilter {
    // Returns true if `candidate`, a triangle that is not opaque, is hit.
    bool accepts(PrGpuRayHit candidate);
}

// A filter that accepts every candidate, which treats every triangle as opaque.
struct PrGpuRayAcceptAll : IPrGpuRayFilter {
    bool accepts(PrGpuRayHit candidate) {
        return true;
    }
}

// A scene that rays are traced through. `mask` selects the instances whose masks share a bit with it, and `flags` are
// the kPrGpuRay flags.
interface IPrGpuRayScene {
    // Returns the nearest hit along the ray, or a miss.
    PrGpuRayHit nearestHit<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter);

    // Returns true if the ray hits anything, and stops at the first hit that it finds. It suits a shadow, which needs
    // no hit's details.
    bool anyHit<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter);
}

#if defined(PR_GPU_METAL) || defined(PR_GPU_VULKAN) || defined(PR_GPU_D3D12)

// The targets that have ray queries define PR_GPU_RAY_QUERY. WebGPU and Direct3D 11 have none.
#define PR_GPU_RAY_QUERY 1

#if defined(PR_GPU_METAL)

// The resource heap's entry of a structure is its MTLResourceID, which Metal reads as an acceleration structure.
RaytracingAccelerationStructure prGpuStructureLoad(ByteAddressBuffer heap, uint handle) {
    __target_switch {
    case metal:
        __intrinsic_asm "(reinterpret_cast<metal::raytracing::instance_acceleration_structure const device*>($0))[$1]";
    }
}

// Returns the top-level structure that a handle names.
RaytracingAccelerationStructure prGpuStructure(uint handle) {
    return prGpuStructureLoad(prGpuResourceHeap, handle);
}

#elif defined(PR_GPU_VULKAN)

// Returns the top-level structure that a handle names. A structure's slot of the bindless set holds a buffer of its
// device address, which SPIR-V turns into the structure (OpConvertUToAccelerationStructureKHR).
RaytracingAccelerationStructure prGpuStructure(uint handle) {
    uint2 address = prGpuLoad<uint2>(handle, 0);
    return RaytracingAccelerationStructure((uint64_t(address.y) << 32) | uint64_t(address.x));
}

#else

// Returns the top-level structure that a handle names: its shader resource view in the heap.
RaytracingAccelerationStructure prGpuStructure(uint handle) {
    return prGpuGet<RaytracingAccelerationStructure>(handle);
}

#endif

// Returns the API's ray flags for kPrGpuRay flags.
uint prGpuRayQueryFlags(uint flags) {
    uint query = 0;
    if ((flags & kPrGpuRayOpaque) != 0)
        query |= RAY_FLAG_FORCE_OPAQUE;
    if ((flags & kPrGpuRayCullBack) != 0)
        query |= RAY_FLAG_CULL_BACK_FACING_TRIANGLES;
    if ((flags & kPrGpuRayCullFront) != 0)
        query |= RAY_FLAG_CULL_FRONT_FACING_TRIANGLES;
    return query;
}

// A scene of a device's top-level acceleration structure, which the hardware traverses.
struct PrGpuStructureScene : IPrGpuRayScene {
    uint handle;            // the top-level structure's

    PrGpuRayHit nearestHit<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter) {
        RayDesc desc = {ray.origin, ray.tMin, ray.direction, ray.tMax};
        RayQuery<RAY_FLAG_NONE> query;
        query.TraceRayInline(prGpuStructure(handle), prGpuRayQueryFlags(flags), mask & 0xff, desc);
        while (query.Proceed()) {
            if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
                continue;
            PrGpuRayHit candidate;
            candidate.t = query.CandidateTriangleRayT();
            candidate.instance = query.CandidateInstanceID();
            candidate.geometry = query.CandidateGeometryIndex();
            candidate.primitive = query.CandidatePrimitiveIndex();
            candidate.barycentrics = query.CandidateTriangleBarycentrics();
            candidate.front = query.CandidateTriangleFrontFace();
            if (filter.accepts(candidate))
                query.CommitNonOpaqueTriangleHit();
        }
        if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            return prGpuRayMissed();
        PrGpuRayHit hit;
        hit.t = query.CommittedRayT();
        hit.instance = query.CommittedInstanceID();
        hit.geometry = query.CommittedGeometryIndex();
        hit.primitive = query.CommittedPrimitiveIndex();
        hit.barycentrics = query.CommittedTriangleBarycentrics();
        hit.front = query.CommittedTriangleFrontFace();
        return hit;
    }

    bool anyHit<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter) {
        RayDesc desc = {ray.origin, ray.tMin, ray.direction, ray.tMax};
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
        query.TraceRayInline(prGpuStructure(handle), prGpuRayQueryFlags(flags), mask & 0xff, desc);
        while (query.Proceed()) {
            if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
                continue;
            PrGpuRayHit candidate;
            candidate.t = query.CandidateTriangleRayT();
            candidate.instance = query.CandidateInstanceID();
            candidate.geometry = query.CandidateGeometryIndex();
            candidate.primitive = query.CandidatePrimitiveIndex();
            candidate.barycentrics = query.CandidateTriangleBarycentrics();
            candidate.front = query.CandidateTriangleFrontFace();
            if (filter.accepts(candidate)) {
                query.CommitNonOpaqueTriangleHit();
                query.Abort();
            }
        }
        return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }
}

#endif

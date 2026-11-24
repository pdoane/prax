// The shaders of lib/gpu's tests of ray queries: rays from a buffer traced through a top-level structure, from a
// compute shader and from a fragment shader, with the hits written to a buffer.

#include "pr/gpu_ray.slang"

struct Push {
    uint scene;             // the top-level structure
    uint rays;              // PrGpuRay by ray
    uint hits;              // the storage handle of the hits' buffer: eight words by ray
    uint count;
    uint mask;
    uint flags;             // kPrGpuRay flags
    uint any;               // nonzero to ask only whether each ray hits
    uint filter;            // nonzero to accept only candidates of even primitives
    uint width;             // the fragment shader's rays by row
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
PR_GPU_PUSH(Push, push);

// Accepts the candidates of even primitives, which stands in for an alpha mask whose answer the test knows.
struct EvenFilter : IPrGpuRayFilter {
    bool accepts(PrGpuRayHit candidate) {
        return (candidate.primitive & 1) == 0;
    }
}

// Traces one ray and returns its hit, as the push data asks. A target without ray queries misses every ray, and no
// device of it runs the shaders.
PrGpuRayHit trace(PrGpuRay ray) {
#if !defined(PR_GPU_RAY_QUERY)
    return prGpuRayMissed();
#else
    PrGpuStructureScene scene = {push.scene};
    if (push.any != 0) {
        bool hits = false;
        if (push.filter != 0)
            hits = scene.anyHit(ray, push.mask, push.flags, EvenFilter());
        else
            hits = scene.anyHit(ray, push.mask, push.flags, PrGpuRayAcceptAll());
        PrGpuRayHit hit = prGpuRayMissed();
        hit.instance = hits ? 0 : kPrGpuRayMiss;
        return hit;
    }
    if (push.filter != 0)
        return scene.nearestHit(ray, push.mask, push.flags, EvenFilter());
    return scene.nearestHit(ray, push.mask, push.flags, PrGpuRayAcceptAll());
#endif
}

// Returns ray `index` of the push data's rays, as two 4-vectors, since a 3-vector is not a layout of a buffer.
PrGpuRay loadRay(uint index) {
    float4 first = prGpuLoad<float4>(push.rays, index * 32);
    float4 second = prGpuLoad<float4>(push.rays, index * 32 + 16);
    PrGpuRay ray = {first.xyz, first.w, second.xyz, second.w};
    return ray;
}

// Writes a hit as eight words: t, the instance, the geometry, the primitive, the barycentrics and whether it faces.
void write(uint index, PrGpuRayHit hit) {
    RWByteAddressBuffer hits = prGpuGet<RWByteAddressBuffer>(push.hits);
    uint4 first = uint4(asuint(hit.t), hit.instance, hit.geometry, hit.primitive);
    uint4 second = uint4(asuint(hit.barycentrics.x), asuint(hit.barycentrics.y), hit.front ? 1 : 0, 0);
    hits.Store4(index * 32, first);
    hits.Store4(index * 32 + 16, second);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void traceCompute(uint3 id : SV_DispatchThreadID) {
    if (id.x >= push.count)
        return;
    write(id.x, trace(loadRay(id.x)));
}

// A triangle over the whole target.
[shader("vertex")]
float4 coverVertex(uint corner : SV_VertexID) : SV_Position {
    float2 uv = float2((corner << 1) & 2, corner & 2);
    return float4(uv * 2 - 1, 0, 1);
}

// Traces the ray of the fragment's pixel, by row, and writes its hit. The target's color is the hit's instance.
[shader("fragment")]
float4 traceFragment(float4 position : SV_Position) : SV_Target {
    uint index = uint(position.y) * push.width + uint(position.x);
    if (index >= push.count)
        return float4(0, 0, 0, 0);
    PrGpuRayHit hit = trace(loadRay(index));
    write(index, hit);
    return float4(hit.hits() ? 1 : 0, 0, 0, 1);
}

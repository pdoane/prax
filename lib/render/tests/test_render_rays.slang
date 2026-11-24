// The shader of lib/render's tests of ray scenes: rays from a buffer traced through a frame's ray scene, with the hits
// and the draws that they meet written to a buffer. It compiles for the scene in buffers, by handle and through slots,
// and with PR_RENDER_RAYS_HARDWARE for ray queries.

#include "render/tests/test_render_rays_slots.h"

#include "pr/render_rays.slang"

struct TestRaysUniforms {
    PrRenderRayRecord rays;
    uint input;             // PrGpuRay by ray, as two 4-vectors
    uint output;            // the storage handle of eight words by ray
    uint count;
    uint mask;
    uint flags;
    uint filter;            // nonzero to accept only the candidates of even primitives
    uint _pad0;
    uint _pad1;
};
PR_GPU_UNIFORMS(TestRaysUniforms, test);

#if defined(PR_RENDER_SLOTS)

PR_GPU_BUFFER(ByteAddressBuffer, testSlotInput, TEST_RAYS_SLOT_INPUT);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, testSlotOutput, TEST_RAYS_SLOT_OUTPUT);

float4 testLoad(uint offset) {
    return testSlotInput.Load<float4>(offset);
}

void testStore(uint offset, uint4 words) {
    testSlotOutput.Store4(offset, words);
}

#else

float4 testLoad(uint offset) {
    return prGpuLoad<float4>(test.input, offset);
}

void testStore(uint offset, uint4 words) {
    prGpuGet<RWByteAddressBuffer>(test.output).Store4(offset, words);
}

#endif

// Accepts the candidates of even primitives, which stands in for an alpha mask whose answer the test knows.
struct EvenFilter : IPrGpuRayFilter {
    bool accepts(PrGpuRayHit candidate) {
        return (candidate.primitive & 1) == 0;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void traceRays(uint3 id : SV_DispatchThreadID) {
    if (id.x >= test.count)
        return;
    float4 first = testLoad(id.x * 32);
    float4 second = testLoad(id.x * 32 + 16);
    PrGpuRay ray = {first.xyz, first.w, second.xyz, second.w};
    RenderRayScene scene = renderRayScene(test.rays);
    PrGpuRayHit hit;
    if (test.filter != 0)
        hit = scene.nearestHit(ray, test.mask, test.flags, EvenFilter());
    else
        hit = scene.nearestHit(ray, test.mask, test.flags, PrGpuRayAcceptAll());
    uint draw = hit.hits() ? renderRayDraw(test.rays, hit) : 0xffffffffu;
    testStore(id.x * 32, uint4(asuint(hit.t), draw, hit.geometry, hit.primitive));
    testStore(id.x * 32 + 16, uint4(asuint(hit.barycentrics.x), asuint(hit.barycentrics.y), hit.front ? 1 : 0,
        hit.instance));
}

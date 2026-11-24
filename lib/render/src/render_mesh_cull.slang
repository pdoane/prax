// The mesh content's cull: a dispatch that writes the indirect arguments of a view's draws, one for each of the scene's
// draws (pr/render_content.h).

#include "render/src/render_mesh_cull.h"

#include "pr/gpu.slang"
#include "pr/render_scene.slang"

PR_GPU_UNIFORMS(RenderMeshCullUniforms, cull);

#if defined(PR_RENDER_SLOTS)

PR_GPU_RW_BUFFER(RWByteAddressBuffer, renderSlotArguments, RENDER_MESH_CULL_SLOT_ARGUMENTS);

// Writes a word of the draws' arguments at a byte offset.
void meshStoreArgument(uint offset, uint value) {
    renderSlotArguments.Store(offset, value);
}

#else

void meshStoreArgument(uint offset, uint value) {
    prGpuGet<RWByteAddressBuffer>(cull.arguments).Store(offset, value);
}

#endif

// Returns true if any of a sphere in the world lies inside a view's frustum.
bool meshViewSeesSphere(PrRenderViewRecord view, float3 center, float radius) {
    bool sees = true;
    for (uint i = 0; i < kPrRenderViewPlanes; ++i) {
        float4 plane = view.planes[i];
        sees = sees && dot(plane.xyz, center) + plane.w >= -radius;
    }
    return sees;
}

// Writes the arguments of a draw for the view. The draw has one instance of the part if the view's mask shares a bit
// with the instance's and the view sees the part's bounds, and none otherwise. A draw whose material reads the scene
// behind it transmits the light that it passes and casts no shadow, so a view of casters never has it. A blended draw
// that does not casts the shadow of what it covers (renderAlphaStopsLight).
//
// The arguments are those of an indexed draw of the part's indices from the first, which the draw's index buffer starts
// at. A draw that is not indexed reads their first four words, which then start at vertex zero: such a draw pulls its
// vertices, and counts them from zero on every device only if its first vertex is zero.
void meshWriteDraw(uint index) {
    PrRenderDrawRecord draw = renderDraw(cull.scene, index);
    PrRenderInstanceRecord instance = renderInstance(cull.scene, draw.instance);
    PrRenderPartRecord part = renderPart(cull.scene, draw.part);
    bool transmits = (draw.flags & kPrRenderDrawBehind) != 0;
    float3 center = renderWorldPoint(instance, part.bounds.xyz);
    bool sees = (instance.visibility & cull.mask) != 0 && !(transmits && cull.casters != 0) &&
        meshViewSeesSphere(cull.view, center, part.bounds.w * renderWorldScale(instance));
    uint at = index * kPrRenderArgumentsBytes;
    meshStoreArgument(at, part.indexCount);
    meshStoreArgument(at + 4, sees ? 1 : 0);
    meshStoreArgument(at + 8, 0);
    meshStoreArgument(at + 12, 0);
    meshStoreArgument(at + 16, 0);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cullDraws(uint3 id : SV_DispatchThreadID) {
    if (id.x < cull.drawCount)
        meshWriteDraw(id.x);
}

// The shaders of lib/gpu's tests.

#include "pr/gpu.slang"

struct Push {
    float4 color;
    uint texture;           // sampled by `sampled`
    uint sampler;
    uint buffer;            // read by `pulled` and `doubled`, or followed by `followed`
    uint output;            // written by `doubled`
    float4 rect;            // the quad's left, top, right and bottom in clip space
    uint2 structure;        // the top level that `traced` traces through
    uint2 unused;
};
PR_GPU_PUSH(Push, push);

struct Uniforms {
    float4 tint;
};
PR_GPU_UNIFORMS(Uniforms, uniforms);

struct VertexOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

// A quad over the push data's rectangle, as a strip, with uv from (0, 0) at its first corner.
[shader("vertex")]
VertexOut quadVertex(uint corner : SV_VertexID) {
    float2 uv = float2(corner & 1, corner >> 1);
    VertexOut out;
    out.position = float4(lerp(push.rect.xy, push.rect.zw, uv), 0, 1);
    out.uv = uv;
    return out;
}

// A triangle whose corners are read from the buffer, two floats each, by the vertex index.
[shader("vertex")]
VertexOut pulled(uint vertex : SV_VertexID) {
    ByteAddressBuffer corners = prGpuGet<ByteAddressBuffer>(push.buffer);
    VertexOut out;
    out.position = float4(corners.Load<float2>(vertex * 8), 0, 1);
    out.uv = 0;
    return out;
}

// A vertex that the pipeline's vertex layout fetches: its position and color, and its instance's offset.
struct FetchedVertex {
    PR_GPU_ATTRIBUTE(float2, position, 0);
    PR_GPU_ATTRIBUTE(float4, color, 1);
    PR_GPU_ATTRIBUTE(float2, offset, 2);
};

struct ColoredOut {
    float4 position : SV_Position;
    float4 color : COLOR0;
};

[shader("vertex")]
ColoredOut fetched(FetchedVertex vertex) {
    ColoredOut out;
    out.position = float4(vertex.position + vertex.offset, 0, 1);
    out.color = vertex.color;
    return out;
}

[shader("fragment")]
float4 colored(ColoredOut input) : SV_Target {
    return input.color;
}

[shader("fragment")]
float4 solid(VertexOut input) : SV_Target {
    return push.color;
}

[shader("fragment")]
float4 tinted(VertexOut input) : SV_Target {
    return push.color * uniforms.tint;
}

[shader("fragment")]
float4 sampled(VertexOut input) : SV_Target {
    Texture2D<float4> texture = prGpuGet<Texture2D<float4>>(push.texture);
    SamplerState sampler = prGpuGet<SamplerState>(push.sampler);
    return texture.SampleLevel(sampler, input.uv, 0);
}

// The cube that the push data names, sampled along the direction in the push data's color, at the level of detail in
// that color's alpha.
[shader("fragment")]
float4 cubeSampled(VertexOut input) : SV_Target {
    TextureCube<float4> cube = prGpuGet<TextureCube<float4>>(push.texture);
    return cube.SampleLevel(prGpuGet<SamplerState>(push.sampler), push.color.xyz, push.color.w);
}

// The color that the buffer names, through a second buffer: the first buffer holds the handle of a buffer and the
// offset of the color's four floats in it.
[shader("fragment")]
float4 followed(VertexOut input) : SV_Target {
    uint2 at = prGpuGet<ByteAddressBuffer>(push.buffer).Load<uint2>(0);
    return prGpuGet<ByteAddressBuffer>(at.x).Load<float4>(at.y);
}

// The target's color inverted, which reads what the draws before left.
[shader("fragment")]
float4 inverted(VertexOut input PR_GPU_TARGET_PARAM) : SV_Target {
    float4 target = prGpuTarget(input.position);
    return float4(target.a - target.rgb, target.a);
}

// Each word of the buffer, doubled, into the output.
[shader("compute")]
[numthreads(64, 1, 1)]
void doubled(uint3 id : SV_DispatchThreadID) {
    ByteAddressBuffer input = prGpuGet<ByteAddressBuffer>(push.buffer);
    RWByteAddressBuffer output = prGpuGet<RWByteAddressBuffer>(push.output);
    output.Store(id.x * 4, input.Load(id.x * 4) * 2);
}

// A ray down -z from x = id.x - 2 at y = 0.25 through the top level that `structure` names: the hit instance's id plus
// one into the output, or zero for a miss.
[shader("compute")]
[numthreads(8, 1, 1)]
#if defined(PR_GPU_VULKAN)
[require(spvRayQueryKHR)]
#endif
void traced(uint3 id : SV_DispatchThreadID) {
    RWByteAddressBuffer output = prGpuGet<RWByteAddressBuffer>(push.output);
#if defined(PR_GPU_D3D11) || defined(PR_GPU_WEBGPU)
    output.Store(id.x * 4, 0u);
#else
    RayDesc ray;
    ray.Origin = float3(float(id.x) - 2.0 + 0.25, 0.25, 10.0);
    ray.Direction = float3(0, 0, -1);
    ray.TMin = 0.0;
    ray.TMax = 100.0;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(prGpuGetAccelerationStructure(push.structure), RAY_FLAG_NONE, 0xff, ray);
    q.Proceed();
    uint hit = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedInstanceID() + 1u : 0u;
    output.Store(id.x * 4, hit);
#endif
}

// The same shaders over slots, which every device has. The slots are not the first of their kinds, so that a backend
// that places them at the wrong index fails.
PR_GPU_BUFFER(ByteAddressBuffer, slotCorners, 1);
PR_GPU_TEXTURE(Texture2D<float4>, slotImage, 2);
PR_GPU_BUFFER(ByteAddressBuffer, slotInput, 3);
PR_GPU_RW_BUFFER(RWByteAddressBuffer, slotOutput, 1);
PR_GPU_RW_TEXTURE(WTexture2D<float4>, slotWritten, 2);
PR_GPU_TEXTURE(TextureCube<float4>, slotCube, 5);

// A triangle whose corners are read from a Buffer slot.
[shader("vertex")]
VertexOut slotPulled(uint vertex : SV_VertexID) {
    VertexOut out;
    out.position = float4(slotCorners.Load<float2>(vertex * 8), 0, 1);
    out.uv = 0;
    return out;
}

// The Texture slot, with its sampler.
[shader("fragment")]
float4 slotSampled(VertexOut input) : SV_Target {
    return slotImage.SampleLevel(slotImageSampler, input.uv, 0);
}

// A cube in a Texture slot, sampled as `cubeSampled` samples its cube.
[shader("fragment")]
float4 slotCubeSampled(VertexOut input) : SV_Target {
    return slotCube.SampleLevel(slotCubeSampler, push.color.xyz, push.color.w);
}

// Each word of a Buffer slot, doubled, into an RwBuffer slot.
[shader("compute")]
[numthreads(64, 1, 1)]
void slotDoubled(uint3 id : SV_DispatchThreadID) {
    slotOutput.Store(id.x * 4, slotInput.Load(id.x * 4) * 2);
}

// Each word of a Buffer slot, times the pipeline's specialization word 0 plus its word 3, into an RwBuffer slot.
PR_GPU_SPECIALIZED(factor, 0)
PR_GPU_SPECIALIZED(addend, 3)

[shader("compute")]
[numthreads(64, 1, 1)]
void slotSpecialized(uint3 id : SV_DispatchThreadID) {
    slotOutput.Store(id.x * 4, slotInput.Load(id.x * 4) * factor() + addend());
}

// The push data's color, over the RwTexture slot, which it only writes.
[shader("compute")]
[numthreads(8, 8, 1)]
void slotFilled(uint3 id : SV_DispatchThreadID) {
    slotWritten.Store(id.xy, push.color);
}

struct ViewOut {
    float4 position : SV_Position;
    nointerpolation uint view : VIEW;
    PR_GPU_VIEW_OUTPUT
};

// The push data's quad, drawn for each view of the pass.
[shader("vertex")]
ViewOut viewQuad(uint corner : SV_VertexID PR_GPU_VIEW_PARAM) {
    float2 uv = float2(corner & 1, corner >> 1);
    ViewOut out;
    out.position = float4(lerp(push.rect.xy, push.rect.zw, uv), 0, 1);
    out.view = prGpuView();
    prGpuViewOutput(out);
    return out;
}

// The push data's color, with the view in thirds in red.
[shader("fragment")]
float4 viewColor(ViewOut input) : SV_Target {
    return float4(float(input.view) / 3, push.color.gba);
}

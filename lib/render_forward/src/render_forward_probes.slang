// The forward renderer's view of a probe volume, for debugging (PrRenderForwardProbeView): a sphere at each probe,
// drawn as a square that faces the camera and cut to the sphere in the fragment shader, which writes the sphere's
// depth. A sphere shows its probe's irradiance toward each of its normals, or the probe's kind. A probe that relocation
// moved is drawn where it moved to. The renderer draws it with the opaque surfaces, on a device with bindless.

#include "render_forward_frame.slang"

#include "pr/render_probes.slang"
#include "pr/render_scene.slang"

struct ProbeVaryings {
    float4 clip : SV_Position;
    float3 world : WORLD;
    nointerpolation float3 center : CENTER;
    nointerpolation uint probe : PROBE;
};

// The probes' sphere: a square of six vertices about each probe, wide enough to hold the sphere's outline from any
// place outside it.
[shader("vertex")]
ProbeVaryings probesVertex(uint id : SV_VertexID, uint probe : SV_InstanceID) {
    PrRenderProbeRecord volume = frame.probes;
    PrRenderProbeState state = renderProbeState(volume, probe);
    float3 center = renderProbePosition(volume, renderProbeCoordinates(volume, probe), state);
    float3 forward = normalize(center - frame.camera.position.xyz);
    float3 side = normalize(cross(forward, abs(forward.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0)));
    float3 up = cross(side, forward);
    const float2 corners[6] = {float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1),
        float2(-1, 1)};
    float2 corner = corners[id % 6] * (frame.probeRadius * 1.5);
    ProbeVaryings out;
    out.world = center + side * corner.x + up * corner.y - forward * frame.probeRadius;
    out.clip = renderClipPoint(frame.camera.view, out.world);
    out.center = center;
    out.probe = probe;
    return out;
}

struct ProbePixel {
    float4 color : SV_Target;
    float depth : SV_Depth;
};

// The color of each kind of probe: new probes blue, awake ones green, asleep ones yellow, and those off red.
float3 probeKindColor(uint kind) {
    if (kind == kPrRenderProbeAwake)
        return float3(0.1, 0.8, 0.1);
    if (kind == kPrRenderProbeAsleep)
        return float3(0.9, 0.8, 0.1);
    if (kind == kPrRenderProbeOff)
        return float3(0.9, 0.1, 0.1);
    return float3(0.1, 0.3, 0.9);
}

[shader("fragment")]
ProbePixel probesPixel(ProbeVaryings input) {
    float3 eye = frame.camera.position.xyz;
    float3 ray = normalize(input.world - eye);
    float3 toCenter = input.center - eye;
    float along = dot(toCenter, ray);
    float apart2 = dot(toCenter, toCenter) - along * along;
    float radius2 = frame.probeRadius * frame.probeRadius;
    if (apart2 > radius2)
        discard;
    float3 hit = eye + ray * (along - sqrt(radius2 - apart2));
    float3 normal = normalize(hit - input.center);
    PrRenderProbeRecord volume = frame.probes;
    float3 color;
    PrRenderProbeState state = renderProbeState(volume, input.probe);
    float shade = 0.4 + 0.6 * saturate(dot(normal, -ray));
    if (frame.probeView == kRenderForwardProbeViewKinds) {
        color = probeKindColor(state.kind) * shade / frame.camera.exposure;
    } else if (frame.probeView == kRenderForwardProbeViewOffsets) {
        float3 offset = abs(float3(state.offsetX, state.offsetY, state.offsetZ)) / (volume.spacing.xyz * 0.5);
        color = float3(1, 1, 1) * max(max(offset.x, offset.y), offset.z) * shade / frame.camera.exposure;
    } else if (frame.probeView == kRenderForwardProbeViewResiduals) {
        float part = saturate(abs(state.residual) / 0.25);
        float3 toward = state.residual > 0 ? float3(1, 0.1, 0.05) : float3(0.05, 0.2, 1);
        color = state.kind == kPrRenderProbeAwake ? lerp(float3(0.9, 0.9, 0.9), toward, part) : float3(0.3, 0.3, 0.3);
        color *= shade / frame.camera.exposure;
    } else {
        Texture2D<float4> atlas = prGpuGet<Texture2D<float4>>(volume.irradiance);
        float2 at = renderProbeAtlasPlace(volume, input.probe, kPrRenderProbeIrradianceTexels, normal);
        float3 stored = atlas.SampleLevel(prGpuGet<SamplerState>(volume.sampler),
            at / renderProbeAtlasExtent(volume, kPrRenderProbeIrradianceTexels), 0).rgb;
        color = max(stored, 0);
    }
    ProbePixel pixel;
    pixel.color = float4(color * frame.camera.exposure, 1);
    float4 clip = renderClipPoint(frame.camera.view, hit);
    pixel.depth = clip.z / clip.w;
    return pixel;
}

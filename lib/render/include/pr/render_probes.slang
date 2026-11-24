// A probe volume as shaders read it (pr/render_probes.h, pr/render_probe_records.h): the irradiance that the volume's
// probes give a point of a surface, and the share of that light that comes from the environment, by the method of
// Majercik et al., "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields" (JCGT 2019), with the
// changes of Majercik et al., "Scaling Probe-Based Real-Time Dynamic Global Illumination for Production" (JCGT 2021).
//
// A volume reaches its atlases and its probes' states by handle, so a point reads it only on a device with bindless.
// Compiled with PR_RENDER_SLOTS, a read gives no light and a weight of zero, which is the read of no volume.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_probe_records.h"

static const float kRenderProbePi = 3.14159265358979;

// ---------------------------------------------------------------------------------------------------------------------
// The octahedral layout (Cigolle et al., "A Survey of Efficient Representations for Independent Unit Vectors", JCGT
// 2014, section 3.3)

// Returns the sign of each component, with zero as positive.
float2 renderProbeSign(float2 value) {
    return float2(value.x >= 0 ? 1.0 : -1.0, value.y >= 0 ? 1.0 : -1.0);
}

// Returns the place of a unit direction on the octahedral square, from -1 to 1 on each axis.
float2 renderProbeOctahedral(float3 direction) {
    float3 d = direction / (abs(direction.x) + abs(direction.y) + abs(direction.z));
    if (d.z < 0)
        return (1 - abs(d.yx)) * renderProbeSign(d.xy);
    return d.xy;
}

// Returns the unit direction at a place of the octahedral square.
float3 renderProbeDirection(float2 place) {
    float3 d = float3(place, 1 - abs(place.x) - abs(place.y));
    if (d.z < 0)
        d.xy = (1 - abs(d.yx)) * renderProbeSign(d.xy);
    return normalize(d);
}

// ---------------------------------------------------------------------------------------------------------------------
// Probes

// Returns the number of a volume's probes.
uint renderProbeCount(PrRenderProbeRecord volume) {
    return volume.countX * volume.countY * volume.countZ;
}

// Returns the grid coordinates of the probe of index `probe`.
uint3 renderProbeCoordinates(PrRenderProbeRecord volume, uint probe) {
    uint x = probe % volume.countX;
    uint y = (probe / volume.countX) % volume.countY;
    return uint3(x, y, probe / (volume.countX * volume.countY));
}

// Returns the index of the probe at grid coordinates `coordinates`.
uint renderProbeIndex(PrRenderProbeRecord volume, uint3 coordinates) {
    return coordinates.x + volume.countX * (coordinates.y + volume.countY * coordinates.z);
}

#if !defined(PR_RENDER_SLOTS)

// Returns the state of the probe of index `probe`.
PrRenderProbeState renderProbeState(PrRenderProbeRecord volume, uint probe) {
    return prGpuLoad<PrRenderProbeState>(volume.states, probe * kPrRenderProbeStateBytes);
}

#endif

// Returns the position in the world of a probe at grid coordinates `coordinates` whose state is `state`: its place on
// the grid, moved by its offset.
float3 renderProbePosition(PrRenderProbeRecord volume, uint3 coordinates, PrRenderProbeState state) {
    return volume.origin.xyz + volume.spacing.xyz * float3(coordinates) +
        float3(state.offsetX, state.offsetY, state.offsetZ);
}

// Returns the place in an atlas, in texels from its corner, of the texel center of a probe's map that holds a
// direction, for a map of `texels` across without its border.
float2 renderProbeAtlasPlace(PrRenderProbeRecord volume, uint probe, uint texels, float3 direction) {
    float tile = float(texels + 2);
    float2 corner = float2(float(probe % volume.columns), float(probe / volume.columns)) * tile + 1;
    return corner + (renderProbeOctahedral(direction) * 0.5 + 0.5) * float(texels);
}

// Returns the size of an atlas in texels, for maps of `texels` across without their border.
float2 renderProbeAtlasExtent(PrRenderProbeRecord volume, uint texels) {
    return float2(float(volume.columns), float(volume.rows)) * float(texels + 2);
}

// ---------------------------------------------------------------------------------------------------------------------
// A point's read

// What a volume gives a point of a surface for one direction: the irradiance, divided by pi as an environment's diffuse
// light is (renderEnvironmentIrradiance), the part of it that the environment sends past the scene's surfaces, and the
// weight of the volume at the point, from 0 outside it to 1 within its probes' second planes from each face.
struct RenderProbeLight {
    float3 irradiance;
    float visibility;
    float weight;
};

// Returns the weight of a volume at a point: 1 from the second plane of probes inward from each face, falling linearly
// to 0 at the outer plane, and 0 outside (Majercik et al. 2021, section 7.4). A volume blends into the light of what
// lies outside it over its outer cells.
float renderProbeVolumeWeight(PrRenderProbeRecord volume, float3 position) {
    float3 grid = (position - volume.origin.xyz) / volume.spacing.xyz;
    float3 last = float3(float(volume.countX), float(volume.countY), float(volume.countZ)) - 1;
    float3 inside = saturate(min(grid, last - grid));
    return inside.x * inside.y * inside.z;
}

// The weight below which the weight of a probe falls faster than linearly, which keeps a probe that the point barely
// sees from lighting it: the perceptual weighting of Majercik et al. 2019, section 5.2, applied to weights below 5%.
static const float kRenderProbeCrush = 0.05;

// The eight probes about a point of a surface, with what weighs each whatever the direction that the point reads: the
// cell's first probe, and each probe's trilinear weight times the part of it that sees the point, zero for a probe that
// lights nothing. A renderer finds them once for a point (renderProbeCage) and reads them for each direction that a
// shading model asks for (renderProbeCageRead). The loops over the probes are unrolled, so the weights stay in
// registers.
struct RenderProbeCage {
    float3 position;                // the point
    uint3 base;                     // the grid coordinates of the cell's first probe
    float weights[8];               // by corner: x in bit 0, y in bit 1, z in bit 2
    float weight;                   // of the volume at the point (renderProbeVolumeWeight)
};

// Returns the cage of probes about a point at `position`, of a surface whose normal is `surfaceNormal`, seen from
// `toEye`. The point moves off its surface by the self-shadow bias (Majercik et al. 2021, equation 2), and each probe
// is weighed by:
//
// - its trilinear weight;
// - whether it sees the point: the one-sided Chebyshev bound on the part of the probe's depth that lies beyond the
//   point, from the mean and the variance of the depth that its map holds toward the point (Majercik et al. 2019,
//   section 5.2, after Donnelly and Lauritzen's variance shadow maps);
// - its kind: only an awake probe lights a point.
RenderProbeCage renderProbeCage(PrRenderProbeRecord volume, float3 position, float3 surfaceNormal, float3 toEye) {
    RenderProbeCage cage;
    cage.position = position;
    cage.base = uint3(0, 0, 0);
    cage.weight = 0;
    [unroll]
    for (uint corner = 0; corner < 8; ++corner)
        cage.weights[corner] = 0;
#if !defined(PR_RENDER_SLOTS)
    if (volume.countX == 0)
        return cage;
    float3 moved = position + (surfaceNormal * 0.2 + toEye * 0.8) * volume.bias;
    cage.weight = renderProbeVolumeWeight(volume, moved);
    if (cage.weight <= 0)
        return cage;
    float3 grid = clamp((moved - volume.origin.xyz) / volume.spacing.xyz, float3(0, 0, 0),
        float3(float(volume.countX), float(volume.countY), float(volume.countZ)) - 1);
    uint3 base = min(uint3(grid), uint3(volume.countX, volume.countY, volume.countZ) - 2);
    cage.base = base;
    float3 along = saturate(grid - float3(base));
    Texture2D<float4> depthAtlas = prGpuGet<Texture2D<float4>>(volume.depth);
    SamplerState sampler = prGpuGet<SamplerState>(volume.sampler);
    float2 depthExtent = renderProbeAtlasExtent(volume, kPrRenderProbeDepthTexels);
    [unroll]
    for (uint corner = 0; corner < 8; ++corner) {
        uint3 step = uint3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
        uint3 coordinates = base + step;
        uint probe = renderProbeIndex(volume, coordinates);
        PrRenderProbeState state = renderProbeState(volume, probe);
        if (state.kind != kPrRenderProbeAwake)
            continue;
        float3 probePosition = renderProbePosition(volume, coordinates, state);
        float3 trilinear = lerp(1 - along, along, float3(step));
        float weight = trilinear.x * trilinear.y * trilinear.z;
        if ((volume.flags & kPrRenderProbeNoVisibility) == 0) {
            float3 fromProbe = moved - probePosition;
            float distance = length(fromProbe);
            float2 at = renderProbeAtlasPlace(volume, probe, kPrRenderProbeDepthTexels, fromProbe / max(distance, 1e-6));
            float2 moments = depthAtlas.SampleLevel(sampler, at / depthExtent, 0).xy;
            float seen = 1;
            if (distance > moments.x) {
                float variance = abs(moments.y - moments.x * moments.x);
                float beyond = distance - moments.x;
                seen = variance / max(variance + beyond * beyond, 1e-12);
            }
            weight *= max(seen, 0);
        }
        // A probe that lights the point keeps a least weight, so that a point that no probe sees is lit by them all.
        cage.weights[corner] = max(weight, 1e-6);
    }
#endif
    return cage;
}

// Returns the light that a cage of probes gives its point for a plane with the normal `normal`. Each probe's weight is
// the cage's times which side of the plane the probe lies on: a smooth falloff as the probe sinks toward the plane, and
// a floor that keeps every probe of the cell in reach (Majercik et al. 2019, section 5.2, the first weighting term),
// and a weight below kRenderProbeCrush falls as its cube. The probes' irradiance is blended as its square root, and
// squared after (Majercik et al. 2021, Listing 2), which keeps a bright probe from spreading its light over a dark
// corner as far as a linear blend would.
RenderProbeLight renderProbeCageRead(PrRenderProbeRecord volume, RenderProbeCage cage, float3 normal) {
    RenderProbeLight light;
    light.irradiance = float3(0, 0, 0);
    light.visibility = 0;
    light.weight = cage.weight;
#if !defined(PR_RENDER_SLOTS)
    if (cage.weight <= 0)
        return light;
    Texture2D<float4> irradianceAtlas = prGpuGet<Texture2D<float4>>(volume.irradiance);
    SamplerState sampler = prGpuGet<SamplerState>(volume.sampler);
    float2 extent = renderProbeAtlasExtent(volume, kPrRenderProbeIrradianceTexels);
    float3 sum = float3(0, 0, 0);
    float visible = 0;
    float total = 0;
    [unroll]
    for (uint corner = 0; corner < 8; ++corner) {
        float weight = cage.weights[corner];
        if (weight <= 0)
            continue;
        uint3 coordinates = cage.base + uint3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
        uint probe = renderProbeIndex(volume, coordinates);
        if ((volume.flags & kPrRenderProbeNoBackface) == 0) {
            float3 probePosition = renderProbePosition(volume, coordinates, renderProbeState(volume, probe));
            // A probe at the point itself lies on neither side.
            float3 toProbe = probePosition - cage.position;
            float facing = (dot(toProbe, normal) * rsqrt(max(dot(toProbe, toProbe), 1e-12)) + 1) * 0.5;
            weight *= facing * facing + 0.2;
        }
        if (weight < kRenderProbeCrush)
            weight *= weight * weight / (kRenderProbeCrush * kRenderProbeCrush);
        float2 at = renderProbeAtlasPlace(volume, probe, kPrRenderProbeIrradianceTexels, normal);
        float4 stored = irradianceAtlas.SampleLevel(sampler, at / extent, 0);
        sum += sqrt(max(stored.rgb, 0)) * weight;
        visible += stored.a * weight;
        total += weight;
    }
    if (total <= 0) {
        // No awake probe surrounds the point. A point in a cell of probes that are asleep or off has no light from the
        // volume, which is darker than the environment and so leaks nothing.
        return light;
    }
    float3 root = sum / total;
    light.irradiance = root * root;
    light.visibility = visible / total;
#endif
    return light;
}

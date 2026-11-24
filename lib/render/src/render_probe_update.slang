// A probe volume's update after its trace (pr/render_probes.h): the blend of what each probe's rays found into its maps
// of irradiance and of depth, and the placing and the classification of a new probe. The passes call no material, so
// they compile once for every shader set, for a device with bindless.
//
// Every texel of a map's tile, its border too, computes the value of the texel of the map that it shows: a texel of the
// border repeats the texel of the map's edge that lies across the octahedral square's fold (Majercik et al. 2021,
// figure 9a). So the border needs no second pass, at the cost of computing those texels twice.

#include "pr/render_probes.slang"

#include "render_probe_uniforms.h"

PR_GPU_UNIFORMS(RenderProbeUniforms, frame);

// The most rays of a probe that a blend reads, which its group's memory holds.
static const uint kProbeMaxRays = 512;

groupshared float4 probeRayLight[kProbeMaxRays];
groupshared float3 probeRayDirections[kProbeMaxRays];

// Returns direction `index` of `count` of a spherical Fibonacci set (Marques et al. 2013, equation 2), turned by the
// frame's rotation, as the trace computes it.
float3 probeRayDirection(uint index, uint count) {
    float z = 1 - (2 * float(index) + 1) / float(count);
    float r = sqrt(saturate(1 - z * z));
    float phi = 2.39996322972865 * float(index);
    float3 d = float3(cos(phi) * r, sin(phi) * r, z);
    return float3(dot(frame.turn[0].xyz, d), dot(frame.turn[1].xyz, d), dot(frame.turn[2].xyz, d));
}

// Loads the rays of the probe in budget slot `slot` into the group's memory, with the group's `threads` threads.
void probeLoadRays(uint slot, uint thread, uint threads) {
    RWByteAddressBuffer rays = prGpuGet<RWByteAddressBuffer>(frame.rayBuffer);
    for (uint ray = thread; ray < frame.rayCount; ray += threads) {
        probeRayLight[ray] = rays.Load<float4>((slot * frame.rayCount + ray) * 16);
        probeRayDirections[ray] = probeRayDirection(ray, frame.rayCount);
    }
    GroupMemoryBarrierWithGroupSync();
}

// Returns the texel of a map of `texels` across that the texel `tile` of its tile shows, both from the tile's corner: a
// texel of the map shows itself, and a texel of the border shows the texel across the fold of the square's edge.
uint2 probeShownTexel(uint2 tile, uint texels) {
    uint last = texels + 1;
    uint2 shown = tile;
    if (tile.x == 0 || tile.x == last)
        shown.y = last - tile.y;
    if (tile.y == 0 || tile.y == last)
        shown.x = last - tile.x;
    if (tile.x == 0)
        shown.x = 1;
    else if (tile.x == last)
        shown.x = texels;
    if (tile.y == 0)
        shown.y = 1;
    else if (tile.y == last)
        shown.y = texels;
    return shown;
}

// Returns the direction that a texel of a map shows, from the tile's corner, so that its map's texels start at 1.
float3 probeTexelDirection(uint2 texel, uint texels) {
    float2 place = (float2(texel) - 0.5) / float(texels) * 2 - 1;
    return renderProbeDirection(place);
}

// Returns the probe of budget slot `slot` and writes its state, or returns false if it traced nothing in the frame.
bool probeOfSlot(uint slot, out uint probe, out PrRenderProbeState state) {
    probe = (frame.first + slot) % renderProbeCount(frame.volume);
    state = renderProbeState(frame.volume, probe);
    return state.kind == kPrRenderProbeNew || state.kind == kPrRenderProbeAwake;
}

// Returns the corner of a probe's tile in an atlas of maps of `texels` across.
uint2 probeTileCorner(uint probe, uint texels) {
    return uint2(probe % frame.volume.columns, probe / frame.volume.columns) * (texels + 2);
}

// Returns the weight of a map's old value in this update of a probe: none while the probe is being placed, which
// replaces the map, and the volume's hysteresis after.
float probeHysteresis(PrRenderProbeState state) {
    if (state.kind == kPrRenderProbeNew)
        return 0;
    return frame.hysteresis;
}

// The luminance of each texel of a probe's map, as its rays found it and as the map held it before the blend, which the
// group sums into the probe's residual. A texel of the border holds zero, since it repeats a texel of the map.
groupshared float probeFound[100];
groupshared float probeHeld[100];

// Returns the luminance of a linear color of the scene.
float probeLuminance(float3 color) {
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

// Blends each probe's rays into its map of irradiance: the mean of the radiance of the rays, each weighed by the cosine
// of its angle to the texel's direction (Majercik et al. 2019, equation 1), and in alpha the mean of the same weights
// of the rays that met nothing, which is the part of the irradiance that the environment sends past the scene's
// surfaces. The map holds the irradiance linearly. The probe's residual goes to its state
// (PrRenderProbeState::residual).
[shader("compute")]
[numthreads(10, 10, 1)]
void probeBlendIrradiance(uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID) {
    uint slot = group.z;
    uint probe;
    PrRenderProbeState state;
    if (slot >= frame.budget || !probeOfSlot(slot, probe, state))
        return;
    uint index = thread.y * 10 + thread.x;
    probeLoadRays(slot, index, 100);
    uint texels = kPrRenderProbeIrradianceTexels;
    float3 direction = probeTexelDirection(probeShownTexel(thread.xy, texels), texels);
    float3 sum = float3(0, 0, 0);
    float open = 0;
    float total = 0;
    for (uint ray = 0; ray < frame.rayCount; ++ray) {
        float weight = max(dot(direction, probeRayDirections[ray]), 0);
        if (weight <= 0)
            continue;
        float4 light = probeRayLight[ray];
        sum += light.rgb * weight;
        if (asuint(light.w) == kRenderProbeMissBits)
            open += weight;
        total += weight;
    }
    uint2 texel = probeTileCorner(probe, texels) + thread.xy;
    RWTexture2D<float4> atlas = prGpuGet<RWTexture2D<float4>>(frame.irradianceStorage);
    float4 old = atlas[texel];
    float4 fresh = total > 0 ? float4(sum / total, open / total) : old;
    bool inside = all(thread.xy >= 1) && all(thread.xy <= texels);
    probeFound[index] = inside ? probeLuminance(fresh.rgb) : 0;
    probeHeld[index] = inside ? probeLuminance(old.rgb) : 0;
    float hysteresis = probeHysteresis(state);
    if (hysteresis > 0 && (frame.options & kRenderProbeFastConvergence) != 0) {
        // The change is measured against the larger of the two values.
        float3 change = abs(fresh.rgb - old.rgb);
        float largest = max(max(max(fresh.r, fresh.g), fresh.b), max(max(old.r, old.g), old.b));
        float changed = max(max(change.r, change.g), change.b);
        if (changed > 0.25 * largest)
            hysteresis = max(hysteresis - 0.15, 0);
        if (changed > 0.8 * largest)
            hysteresis = 0;
    }
    atlas[texel] = hysteresis > 0 ? lerp(fresh, old, hysteresis) : fresh;
    GroupMemoryBarrierWithGroupSync();
    if (index != 0)
        return;
    float found = 0;
    float held = 0;
    for (uint i = 0; i < 100; ++i) {
        found += probeFound[i];
        held += probeHeld[i];
    }
    float residual = 0;
    if (held > 0)
        residual = clamp((found - held) / held, -1.0, 1.0);
    else if (found > 0)
        residual = 1;
    RWByteAddressBuffer states = prGpuGet<RWByteAddressBuffer>(frame.statesStorage);
    states.Store<float>(probe * kPrRenderProbeStateBytes + kRenderProbeResidualOffset, residual);
}

// Blends each probe's rays into its map of depth: the mean distance and the mean squared distance of the surfaces that
// the rays met, each weighed by the cosine of its angle to the texel's direction to the power of the volume's sharpness
// (Majercik et al. 2019, section 4.4). A ray that met a back face counts a fifth of its distance (Majercik et al. 2021,
// section 4.1), and one that met nothing counts the longest distance.
[shader("compute")]
[numthreads(18, 18, 1)]
void probeBlendDepth(uint3 thread : SV_GroupThreadID, uint3 group : SV_GroupID) {
    uint slot = group.z;
    uint probe;
    PrRenderProbeState state;
    if (slot >= frame.budget || !probeOfSlot(slot, probe, state))
        return;
    probeLoadRays(slot, thread.y * 18 + thread.x, 324);
    uint texels = kPrRenderProbeDepthTexels;
    float3 direction = probeTexelDirection(probeShownTexel(thread.xy, texels), texels);
    float2 sum = float2(0, 0);
    float total = 0;
    for (uint ray = 0; ray < frame.rayCount; ++ray) {
        float cosine = max(dot(direction, probeRayDirections[ray]), 0);
        float weight = pow(cosine, frame.sharpness);
        // Majercik et al. 2019, section 4.4: a ray weighed below 0.001 does not update the texel.
        if (weight < 0.001)
            continue;
        float distance = probeRayLight[ray].w;
        if (asuint(distance) == kRenderProbeMissBits)
            distance = frame.maxDistance;
        else if (distance < 0)
            distance = -distance * 0.2;
        distance = min(distance, frame.maxDistance);
        sum += float2(distance, distance * distance) * weight;
        total += weight;
    }
    if (total <= 0)
        return;
    uint2 texel = probeTileCorner(probe, texels) + thread.xy;
    RWTexture2D<float4> atlas = prGpuGet<RWTexture2D<float4>>(frame.depthStorage);
    float4 fresh = float4(sum / total, 0, 1);
    float hysteresis = probeHysteresis(state);
    atlas[texel] = hysteresis > 0 ? lerp(fresh, atlas[texel], hysteresis) : fresh;
}

// Places and classifies each probe while it is new, from what its rays met (Majercik et al. 2021, sections 5 and 6),
// and counts its update.
//
// A probe that sees back faces in more than the volume's ratio of its rays lies inside geometry, and moves through the
// nearest back face, by up to twice its distance, as far as the probe's limit allows. One whose nearest front face is
// nearer than a fifth of the smallest spacing, which is the paper's 0.2 units made independent of the scene's unit,
// moves toward the farthest front face, if that lies in another direction, by the smaller of its distance and that
// fifth. Any other probe stays where it is: inside a room, every probe sees front faces in every direction, and a probe
// that moved toward the farthest would leave the wall beside it to probes that lie farther away. No probe moves farther
// than half the spacing from its place, along any axis, so the grid's cells keep their probes (Majercik et al. 2021,
// Listing 4).
//
// After its last placing update, a probe that still sees too many back faces is off, one that sees a front face nearer
// than the diagonal of a cell is awake, and every other is asleep. The paper wakes a probe for a surface nearer than
// the spacing. A point is lit by the eight probes about it, which may lie a cell's diagonal away, so the diagonal keeps
// awake every probe that may light a surface.
[shader("compute")]
[numthreads(64, 1, 1)]
void probePlace(uint3 id : SV_DispatchThreadID) {
    uint slot = id.x;
    uint probe;
    PrRenderProbeState state;
    if (slot >= frame.budget || !probeOfSlot(slot, probe, state))
        return;
    RWByteAddressBuffer states = prGpuGet<RWByteAddressBuffer>(frame.statesStorage);
    uint at = probe * kPrRenderProbeStateBytes;
    state.updates += 1;
    if (state.kind == kPrRenderProbeNew) {
        RWByteAddressBuffer rays = prGpuGet<RWByteAddressBuffer>(frame.rayBuffer);
        uint backfaces = 0;
        float3 nearestBack = float3(0, 0, 0);
        float nearestBackDistance = 3.0e38;
        float3 nearestFront = float3(0, 0, 0);
        float nearestFrontDistance = 3.0e38;
        float3 farthestFront = float3(0, 0, 0);
        float farthestFrontDistance = 0;
        for (uint ray = 0; ray < frame.rayCount; ++ray) {
            float distance = rays.Load<float4>((slot * frame.rayCount + ray) * 16).w;
            float3 direction = probeRayDirection(ray, frame.rayCount);
            if (asuint(distance) == kRenderProbeMissBits)
                distance = frame.maxDistance;
            if (distance < 0) {
                ++backfaces;
                if (-distance < nearestBackDistance) {
                    nearestBackDistance = -distance;
                    nearestBack = direction;
                }
                continue;
            }
            if (distance < nearestFrontDistance) {
                nearestFrontDistance = distance;
                nearestFront = direction;
            }
            if (distance > farthestFrontDistance) {
                farthestFrontDistance = distance;
                farthestFront = direction;
            }
        }
        float3 offset = float3(state.offsetX, state.offsetY, state.offsetZ);
        float3 limit = frame.volume.spacing.xyz * 0.5;
        bool inside = float(backfaces) > frame.backfaceRatio * float(frame.rayCount);
        float tooNear = 0.2 * min(min(frame.volume.spacing.x, frame.volume.spacing.y), frame.volume.spacing.z);
        if ((frame.options & kRenderProbeRelocate) != 0) {
            float3 moved = offset;
            bool moves = false;
            if (inside) {
                for (uint i = 1; i <= 100; ++i) {
                    moved = offset + nearestBack * (nearestBackDistance * (2.0 - float(i) * 0.01));
                    if (all(abs(moved) < limit)) {
                        moves = true;
                        break;
                    }
                }
            } else if (nearestFrontDistance < tooNear && farthestFrontDistance > 0 &&
                    dot(farthestFront, nearestFront) <= 0.5) {
                moved = offset + farthestFront * min(tooNear, farthestFrontDistance);
                moves = all(abs(moved) < limit);
            }
            if (moves)
                offset = moved;
        }
        state.offsetX = offset.x;
        state.offsetY = offset.y;
        state.offsetZ = offset.z;
        if (state.updates >= kPrRenderProbePlacingUpdates) {
            state.kind = kPrRenderProbeAwake;
            if ((frame.options & kRenderProbeClassify) != 0) {
                if (inside)
                    state.kind = kPrRenderProbeOff;
                else if (nearestFrontDistance >= frame.nearDistance)
                    state.kind = kPrRenderProbeAsleep;
            }
        }
    }
    states.Store<PrRenderProbeState>(at, state);
}

groupshared float4 probeMeasures[256];

// Measures the volume's convergence into the one texel of the measure's texture: the sum of the residuals of the awake
// probes, the sum of their magnitudes, the number of awake probes, and the number of new ones.
[shader("compute")]
[numthreads(256, 1, 1)]
void probeMeasure(uint3 thread : SV_GroupThreadID) {
    uint count = renderProbeCount(frame.volume);
    float4 sum = float4(0, 0, 0, 0);
    for (uint probe = thread.x; probe < count; probe += 256) {
        PrRenderProbeState state = renderProbeState(frame.volume, probe);
        if (state.kind == kPrRenderProbeAwake)
            sum += float4(state.residual, abs(state.residual), 1, 0);
        else if (state.kind == kPrRenderProbeNew)
            sum.w += 1;
    }
    probeMeasures[thread.x] = sum;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128; stride > 0; stride /= 2) {
        if (thread.x < stride)
            probeMeasures[thread.x] += probeMeasures[thread.x + stride];
        GroupMemoryBarrierWithGroupSync();
    }
    if (thread.x == 0)
        prGpuGet<RWTexture2D<float4>>(frame.measureStorage)[uint2(0, 0)] = probeMeasures[0];
}

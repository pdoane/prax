// The lights that shade a point, as a renderer supplies them to the library's shading (renderShade,
// pr/render_shading.slang). A renderer chooses where its lights come from, and the sum over the lights does not change
// with the choice: it walks the lights that the renderer gives for the point, in the order of the light set, and a
// light that does not reach the point adds nothing.
//
// The library implements a plain list of a light set's records, which every light shades, and a clustered list, which
// gives a point the lights of its cluster (prRenderClustersAdd). On a device with bindless both read the light set's
// buffer and the clusters' buffer by the handles in their records. On a device without it the renderer binds the two
// buffers to the slots below, and the handles only say whether the buffers exist.
//
// This file's slots are Buffer slots (pr/render_scene.slang): PR_RENDER_SLOT_LIGHTS, for the light set's records, and
// PR_RENDER_SLOT_LIGHT_CLUSTERS, for the clusters' lists, which the clustering itself does not read.

#pragma once

#include "pr/gpu.slang"
#include "pr/render_records.h"

// The lights that may reach one point, which a renderer makes for the point. `count` is their number, `index` the index
// in the light set of each, from the first to the last in the set's order, and `light` the record of a light of the set
// by that index.
interface IRenderLights {
    uint count();
    uint index(uint i);
    PrRenderLightRecord light(uint index);

    // Returns the part of the light of index `index`, whose record is `light`, that reaches the point past what shadows
    // it, as a renderer found it apart from the shadow map, such as by tracing rays. The shading multiplies the light's
    // visibility by it (RenderShadingLight::visibility). A renderer that finds none leaves it 1.
    float visibility(uint index, PrRenderLightRecord light) {
        return 1;
    }

    // Returns false for a list that holds no light of an area, as a constant, so that the shading of a point compiles
    // without their code. A list that returns false and holds one has it shaded as a point at its center.
    bool areas() {
        return true;
    }
}

// The lights of `L` in a frame whose lights have no area: the shading of a point that they light compiles without the
// code of lights of an area. A renderer gives them to a pass's specialization for frames without such lights.
struct RenderPunctualLights<L : IRenderLights> : IRenderLights {
    L lights;

    uint count() {
        return lights.count();
    }

    uint index(uint i) {
        return lights.index(i);
    }

    PrRenderLightRecord light(uint index) {
        return lights.light(index);
    }

    override float visibility(uint index, PrRenderLightRecord light) {
        return lights.visibility(index, light);
    }

    override bool areas() {
        return false;
    }
}

// Returns `lights` as lights without an area (RenderPunctualLights).
RenderPunctualLights<L> renderPunctualLights<L : IRenderLights>(L lights) {
    RenderPunctualLights<L> punctual;
    punctual.lights = lights;
    return punctual;
}

#if defined(PR_RENDER_SLOTS)

// The light set's records, and the clusters' lists, which the clustering itself writes through a slot of its own.
#if !defined(PR_RENDER_SLOT_LIGHTS) || (!defined(PR_RENDER_CLUSTER_WRITES) && !defined(PR_RENDER_SLOT_LIGHT_CLUSTERS))
#error "a pipeline defines PR_RENDER_SLOT_LIGHTS and PR_RENDER_SLOT_LIGHT_CLUSTERS before pr/render_lights.slang"
#endif
PR_GPU_BUFFER(ByteAddressBuffer, renderSlotLights, PR_RENDER_SLOT_LIGHTS);
#if !defined(PR_RENDER_CLUSTER_WRITES)
PR_GPU_BUFFER(ByteAddressBuffer, renderSlotLightClusters, PR_RENDER_SLOT_LIGHT_CLUSTERS);
#endif

#endif

// Returns the record of a light set's buffer at an index.
PrRenderLightRecord renderLightLoad(uint buffer, uint index) {
#if defined(PR_RENDER_SLOTS)
    return renderSlotLights.Load<PrRenderLightRecord>(index * kPrRenderLightBytes);
#else
    return prGpuLoad<PrRenderLightRecord>(buffer, index * kPrRenderLightBytes);
#endif
}

// Every light of a light set: the handle of its buffer of records, and their number.
struct RenderLightList : IRenderLights {
    uint buffer;
    uint lightCount;

    uint count() {
        return lightCount;
    }

    uint index(uint i) {
        return i;
    }

    PrRenderLightRecord light(uint index) {
        return renderLightLoad(buffer, index);
    }
}

// Returns the index of the cluster of a view that holds a point of the world (PrRenderClusterRecord).
uint renderClusterAt(PrRenderClusterRecord clusters, float3 position) {
    float4 p = float4(position, 1);
    float4 clip = float4(dot(clusters.viewProjection[0], p), dot(clusters.viewProjection[1], p),
        dot(clusters.viewProjection[2], p), dot(clusters.viewProjection[3], p));
    float2 tiles = float2(float(clusters.tilesX), float(clusters.tilesY));
    float2 tile = clamp(floor((clip.xy / clip.w * 0.5 + 0.5) * tiles), float2(0, 0), tiles - 1);
    float depth = max(dot(clusters.depth.xyz, position) + clusters.depth.w, 1e-6);
    float slice = clamp(floor(log2(depth) * clusters.sliceScale + clusters.sliceBias), 0, float(clusters.slices - 1));
    return (uint(slice) * clusters.tilesY + uint(tile.y)) * clusters.tilesX + uint(tile.x);
}

#if !defined(PR_RENDER_CLUSTER_WRITES)

// Returns a word of the clusters' buffer.
uint renderClusterWord(uint cells, uint word) {
#if defined(PR_RENDER_SLOTS)
    return renderSlotLightClusters.Load(word * 4);
#else
    return prGpuLoad<uint>(cells, word * 4);
#endif
}

// The lights of a point's cluster: the light set's buffer, the clusters' buffer, where the cluster's list of indices
// begins in it, in words, and the list's length.
struct RenderClusterLights : IRenderLights {
    uint buffer;
    uint cells;
    uint first;
    uint lightCount;

    // The part of the light of each light of an area that reaches the point, which a renderer that traces their shadows
    // sets (pr/render_ray_shadows.h). It is 1 otherwise.
    float areaVisibility;

    uint count() {
        return lightCount;
    }

    uint index(uint i) {
        return renderClusterWord(cells, first + i);
    }

    PrRenderLightRecord light(uint index) {
        return renderLightLoad(buffer, index);
    }

    override float visibility(uint index, PrRenderLightRecord light) {
        return uint(light.direction.w) >= kPrRenderLightSphere ? areaVisibility : 1.0;
    }
}

// Returns the lights of the cluster of a view that holds a point of the world.
RenderClusterLights renderClusterLightsAt(PrRenderClusterRecord clusters, float3 position) {
    uint cluster = renderClusterAt(clusters, position);
    RenderClusterLights lights;
    lights.buffer = clusters.lights;
    lights.cells = clusters.cells;
    lights.first = clusters.tilesX * clusters.tilesY * clusters.slices + cluster * clusters.capacity;
    // A view without clusters, as one of no light set, lights nothing.
    lights.lightCount = clusters.cells != 0 ? renderClusterWord(clusters.cells, cluster) : 0;
    lights.areaVisibility = 1;
    return lights;
}

#endif

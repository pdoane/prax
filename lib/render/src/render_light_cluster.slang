// The clustering of a view's lights: a dispatch with one thread for each cluster of the view (prRenderClustersAdd),
// which lists the lights of the light set whose bounds meet the cluster's box, in the set's order.
//
// A cluster is a tile of the view's target and a slice of its depth: a froxel. The slices are spaced exponentially in
// depth, as Olsson, Billeter and Assarsson's clustered shading spaces them ("Clustered Deferred and Forward Shading",
// HPG 2012) and as id Software's DOOM (2016) indexes them, a slice being floor(log2(depth) * scale + bias): each is as
// deep as it is wide, near and far alike. A camera with no far plane has slices up to `farDepth`, and the last slice
// reaches past it to any depth.
//
// The group's threads read 64 lights at a time into the group's memory, each thread one light, and every thread tests
// its cluster against them all, so that each light is read and bounded once for each group of clusters.

// The clustering writes the clusters' buffer, which on a device without bindless is a slot of its own, apart from the
// one that the lights' readers read.
#define PR_RENDER_CLUSTER_WRITES 1

#include "render/src/render_light_cluster.h"

#include "pr/gpu.slang"
#include "pr/render_lights.slang"

PR_GPU_UNIFORMS(RenderLightClusterUniforms, bin);

static const uint kClusterGroup = 64;

// The depth that the last slice's box reaches to, which stands for no limit.
static const float kClusterFarthest = 1e8;

// The bounds of the group's lights in the view's space: a sphere's center and radius, or a radius below zero for a
// light that reaches everywhere.
groupshared float4 clusterBounds[kClusterGroup];

// Returns a point of the world in the view's space.
float3 clusterToView(float3 point) {
    return float3(dot(bin.worldToView[0].xyz, point) + bin.worldToView[0].w,
        dot(bin.worldToView[1].xyz, point) + bin.worldToView[1].w,
        dot(bin.worldToView[2].xyz, point) + bin.worldToView[2].w);
}

// Returns a point of clip space with a w of 1 in the view's space.
float3 clusterClipToView(float3 clip) {
    float4 p = float4(clip, 1);
    float4 v = float4(dot(bin.clipToView[0], p), dot(bin.clipToView[1], p), dot(bin.clipToView[2], p),
        dot(bin.clipToView[3], p));
    return v.xyz / v.w;
}

// Returns the point of the view's space that the target shows at `ndc`, `depth` ahead of the view. The point lies on
// the line through the points of the depths of 1 and one half at `ndc`, which serves a perspective and an orthographic
// projection alike.
float3 clusterCorner(float2 ndc, float depth) {
    float3 a = clusterClipToView(float3(ndc, 1));
    float3 b = clusterClipToView(float3(ndc, 0.5));
    float t = (depth + a.z) / (a.z - b.z);
    return a + (b - a) * t;
}

// Returns the bounds of a light in the view's space. A point light reaches its range. A spot reaches the sphere that
// holds its cone to its range: for a cone narrower than a right angle, the sphere through its apex and the rim of its
// end, and for a wider one, the sphere about its end's disc (Bart Wronski, "Cull that cone!", 2017). A light without a
// range reaches as far as its intensity gives `cutoff` lux, or everywhere for a cutoff of zero. A directional light
// reaches everywhere.
//
// A light of an area reaches its range from its middle. Without one, it reaches the cutoff from each point of its
// surface, so its sphere is wider by the distance from its middle to its farthest point. Its intensity toward any
// direction is at most its luminance times the largest area that it shows: a rectangle's or a disk's area, the area of
// a sphere's outline, and a cylinder's length times its diameter. A point at a distance d from the nearest point of the
// surface receives no more than that intensity over d squared.
float4 clusterLightBounds(PrRenderLightRecord light) {
    uint kind = uint(light.direction.w);
    if (kind == kPrRenderLightDirectional)
        return float4(0, 0, 0, -1);
    float3 x = light.direction.xyz;
    float size = 0;
    float shown = 1;
    if (kind == kPrRenderLightSphere) {
        size = light.color.w;
        shown = 3.14159265 * size * size;
    } else if (kind == kPrRenderLightRect || kind == kPrRenderLightDisk) {
        float3 y = light.cone.xyz;
        size = length(x) + length(y);
        shown = length(cross(x, y)) * (kind == kPrRenderLightRect ? 4.0 : 3.14159265);
    } else if (kind == kPrRenderLightCylinder) {
        size = length(x) + light.color.w;
        shown = 4 * length(x) * light.color.w;
    }
    float range = light.position.w;
    if (range <= 0) {
        if (bin.cutoff <= 0)
            return float4(0, 0, 0, -1);
        range = sqrt(max(light.color.r, max(light.color.g, light.color.b)) * shown / bin.cutoff) + size;
    }
    if (kind >= kPrRenderLightSphere)
        return float4(clusterToView(light.position.xyz), range);
    float3 center = light.position.xyz;
    float radius = range;
    if (kind == kPrRenderLightSpot && light.cone.x > 0) {
        // The light's part is zero at the cosine where saturate(c * x + y) is.
        float outer = clamp(-light.cone.y / light.cone.x, -1, 1);
        if (outer > 0.70710678) {
            radius = range / (2 * outer * outer);
            center = light.position.xyz + light.direction.xyz * radius;
        } else if (outer > 0) {
            radius = range * sqrt(1 - outer * outer);
            center = light.position.xyz + light.direction.xyz * (range * outer);
        }
    }
    return float4(clusterToView(center), radius);
}

// Returns true if a sphere meets a box.
bool clusterSphereMeetsBox(float4 sphere, float3 low, float3 high) {
    float3 outside = max(max(low - sphere.xyz, sphere.xyz - high), 0);
    return dot(outside, outside) <= sphere.w * sphere.w;
}

// Returns the depth at which a slice begins.
float clusterSliceDepth(uint slice) {
    if (slice == 0)
        return 0;
    if (slice >= bin.clusters.slices)
        return kClusterFarthest;
    return bin.nearDepth * pow(bin.farDepth / bin.nearDepth, float(slice) / float(bin.clusters.slices));
}

#if defined(PR_RENDER_SLOTS)

PR_GPU_RW_BUFFER(RWByteAddressBuffer, renderSlotLightClustersWrite, RENDER_LIGHT_CLUSTER_SLOT_CLUSTERS);

void clusterStore(uint word, uint value) {
    renderSlotLightClustersWrite.Store(word * 4, value);
}

#else

void clusterStore(uint word, uint value) {
    prGpuGet<RWByteAddressBuffer>(bin.cellsWrite).Store(word * 4, value);
}

#endif

[shader("compute")]
[numthreads(64, 1, 1)]
void binLights(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID) {
    PrRenderClusterRecord c = bin.clusters;
    uint total = c.tilesX * c.tilesY * c.slices;
    uint cluster = id.x;
    bool active = cluster < total;
    // The cluster's box in the view's space, about the corners of its tile at the depths of its slice.
    float3 low = float3(1e30, 1e30, 1e30);
    float3 high = float3(-1e30, -1e30, -1e30);
    if (active) {
        uint x = cluster % c.tilesX;
        uint y = (cluster / c.tilesX) % c.tilesY;
        uint slice = cluster / (c.tilesX * c.tilesY);
        float2 first = float2(float(x) / float(c.tilesX), float(y) / float(c.tilesY)) * 2 - 1;
        float2 last = float2(float(x + 1) / float(c.tilesX), float(y + 1) / float(c.tilesY)) * 2 - 1;
        float depths[2] = {clusterSliceDepth(slice), clusterSliceDepth(slice + 1)};
        for (uint corner = 0; corner < 8; ++corner) {
            float2 ndc = float2((corner & 1) != 0 ? last.x : first.x, (corner & 2) != 0 ? last.y : first.y);
            float3 point = clusterCorner(ndc, depths[corner >> 2]);
            low = min(low, point);
            high = max(high, point);
        }
    }
    uint count = 0;
    uint listed = total + cluster * c.capacity;
    for (uint start = 0; start < c.lightCount; start += kClusterGroup) {
        uint mine = start + local.x;
        clusterBounds[local.x] =
            mine < c.lightCount ? clusterLightBounds(renderLightLoad(c.lights, mine)) : float4(0, 0, 0, 0);
        GroupMemoryBarrierWithGroupSync();
        uint group = min(kClusterGroup, c.lightCount - start);
        for (uint k = 0; k < group; ++k) {
            float4 sphere = clusterBounds[k];
            if (active && count < c.capacity && (sphere.w < 0 || clusterSphereMeetsBox(sphere, low, high))) {
                clusterStore(listed + count, start + k);
                ++count;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (active)
        clusterStore(cluster, count);
}

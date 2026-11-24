// A ray scene as shaders trace it (pr/render_rays.h): the scene of a frame's record (PrRenderRayRecord), behind
// pr/gpu_ray.slang's interface of scenes, and the draw that a hit names.
//
// A pass that traces compiles for three cases. Compiled with PR_RENDER_RAYS_HARDWARE, on a target with ray queries, it
// traces through the device's top-level structure (PrGpuStructureScene). Otherwise it traverses the scene in buffers
// (RenderRayBvh): by handle on a device with bindless, and through a slot with PR_RENDER_SLOTS. pr_render_pass_shaders'
// RAYS compiles the first case (render_shaders.cmake). The three trace the same scene and find the same hits, and a
// shader calls RenderRayScene alike in each.
//
// This file's slot is a Buffer slot, PR_RENDER_SLOT_RAYS, for the scene in buffers (prRenderRayFrameBindSlots). The
// pipeline numbers it (pr/render_scene.slang).
//
// Through slots, a pass cannot reach a material, so the scene's alpha-masked geometry is opaque to its rays: a filter
// sees no candidates, and a ray meets the triangles that a masked material cuts away. This is the slots tier's
// limitation; with bindless, a filter decides each candidate.

#pragma once

#include "pr/gpu.slang"
#include "pr/gpu_ray.slang"
#include "pr/render_ray_records.h"
#include "pr/render_records.h"

// ---------------------------------------------------------------------------------------------------------------------
// The scene in buffers

#if defined(PR_RENDER_SLOTS)

#if !defined(PR_RENDER_SLOT_RAYS)
#error "a pipeline defines PR_RENDER_SLOT_RAYS, a Buffer slot, before pr/render_rays.slang"
#endif

PR_GPU_BUFFER(ByteAddressBuffer, renderRaySlot, PR_RENDER_SLOT_RAYS);

// Return four words or one at `offset` bytes into the scene in buffers, whose handle is `data`.
uint4 renderRayLoad4(uint data, uint offset) {
    return renderRaySlot.Load4(offset);
}

uint renderRayLoad(uint data, uint offset) {
    return renderRaySlot.Load(offset);
}

#else

uint4 renderRayLoad4(uint data, uint offset) {
    return prGpuLoad<uint4>(data, offset);
}

uint renderRayLoad(uint data, uint offset) {
    return prGpuLoad<uint>(data, offset);
}

#endif

// A node of a level: its box, its escape and its leaf's word.
struct RenderRayNodeBox {
    float3 min;
    uint escape;
    float3 max;
    uint leaf;
};

RenderRayNodeBox renderRayNode(uint data, uint offset) {
    uint4 first = renderRayLoad4(data, offset);
    uint4 second = renderRayLoad4(data, offset + 16);
    RenderRayNodeBox node;
    node.min = asfloat(first.xyz);
    node.escape = first.w;
    node.max = asfloat(second.xyz);
    node.leaf = second.w;
    return node;
}

// Returns one over each component of a direction, finite for every component. A component that is nearly zero becomes
// one of 1e-20 and keeps its sign, since WGSL need not hold infinities: such a ray then meets a box only if its origin
// lies between that pair of faces, as one parallel to them does.
float3 renderRayInverseDirection(float3 direction) {
    float3 sign = float3(direction.x < 0 ? -1.0 : 1.0, direction.y < 0 ? -1.0 : 1.0, direction.z < 0 ? -1.0 : 1.0);
    return 1 / (sign * max(abs(direction), float3(1e-20, 1e-20, 1e-20)));
}

// Returns true if a ray meets a box between `tMin` and `tMax`, by the slabs between its faces, and writes where it
// enters the box to `entry`. `inverse` is one over each of the ray's components (renderRayInverseDirection).
bool renderRayBoxHit(float3 origin, float3 inverse, float tMin, float tMax, float3 low, float3 high, out float entry) {
    float3 a = (low - origin) * inverse;
    float3 b = (high - origin) * inverse;
    float3 near = min(a, b);
    float3 far = max(a, b);
    entry = max(max(near.x, near.y), max(near.z, tMin));
    float exit = min(min(far.x, far.y), min(far.z, tMax));
    return entry <= exit;
}

// What a traversal of the scene in buffers keeps: the nearest hit, the part of the ray left to search, whether to stop
// at the first hit, and the hit triangle's normal: the cross product of its edges, in its level's space while the level
// is traversed and in the world after.
struct RenderRayTraversal {
    PrGpuRayHit hit;
    float tMax;
    bool first;
    bool done;
    float3 normal;
    bool levelHit;              // the bottom level being traversed holds the hit
}

// The scene in buffers, which the shader traverses: the top level's nodes and the instances, at their offsets into the
// buffer `data`.
struct RenderRayBvh : IPrGpuRayScene {
    uint data;
    uint top;
    uint topCount;
    uint instances;

    // Tests the triangles of a leaf of an instance's bottom level against a ray in the level's space.
    void testLeaf<F : IPrGpuRayFilter>(inout RenderRayTraversal state, float3 origin, float3 direction,
            float tMin, PrRenderRayInstance instance, uint leaf, uint flags, F filter) {
        uint count = leaf >> kPrRenderRayLeafShift;
        uint first = leaf & kPrRenderRayLeafFirst;
        for (uint k = 0; k < count; ++k) {
            uint at = instance.triangles + (first + k) * kPrRenderRayTriangleBytes;
            uint4 aWords = renderRayLoad4(data, at);
            uint4 bWords = renderRayLoad4(data, at + 16);
            uint4 cWords = renderRayLoad4(data, at + 32);
            float3 a = asfloat(aWords.xyz);
            float3 e1 = asfloat(bWords.xyz) - a;
            float3 e2 = asfloat(cWords.xyz) - a;
            // Moller and Trumbore's test, which gives the distance and the weights of the second and third corners.
            float3 p = cross(direction, e2);
            float determinant = dot(e1, p);
            if (determinant == 0)
                continue;
            float inverse = 1 / determinant;
            float3 s = origin - a;
            float u = dot(s, p) * inverse;
            float3 q = cross(s, e1);
            float v = dot(direction, q) * inverse;
            float t = dot(e2, q) * inverse;
            if (u < 0 || v < 0 || u + v > 1 || t < tMin || t > state.tMax)
                continue;
            // The ray meets the front face, from which the corners run counterclockwise, against the face's normal: the
            // determinant is the ray's direction dotted with the normal, negated.
            bool front = determinant > 0;
            if ((instance.flags & PrGpuInstanceFlag_FlipFacing) != 0)
                front = !front;
            if ((flags & kPrGpuRayCullBack) != 0 && !front)
                continue;
            if ((flags & kPrGpuRayCullFront) != 0 && front)
                continue;
            PrGpuRayHit candidate;
            candidate.t = t;
            candidate.instance = instance.id;
            candidate.geometry = aWords.w & ~kPrRenderRayOpaque;
            candidate.primitive = bWords.w;
            candidate.barycentrics = float2(u, v);
            candidate.front = front;
            bool opaque = (aWords.w & kPrRenderRayOpaque) != 0;
            if ((instance.flags & PrGpuInstanceFlag_ForceOpaque) != 0)
                opaque = true;
            if ((instance.flags & PrGpuInstanceFlag_ForceCandidate) != 0)
                opaque = false;
            if ((flags & kPrGpuRayOpaque) != 0)
                opaque = true;
            if (!opaque && !filter.accepts(candidate))
                continue;
            state.hit = candidate;
            state.tMax = t;
            state.normal = cross(e1, e2);
            state.levelHit = true;
            if (state.first) {
                state.done = true;
                return;
            }
        }
    }

    // Traverses an instance's bottom level, with the ray moved into its space. The ray's distances are the same there,
    // since its direction moves by the same matrix as the points.
    void traverseInstance<F : IPrGpuRayFilter>(inout RenderRayTraversal state, PrGpuRay ray, uint index, uint mask,
            uint flags, F filter) {
        uint at = instances + index * kPrRenderRayInstanceBytes;
        PrRenderRayInstance instance;
        float4 row0 = asfloat(renderRayLoad4(data, at));
        float4 row1 = asfloat(renderRayLoad4(data, at + 16));
        float4 row2 = asfloat(renderRayLoad4(data, at + 32));
        uint4 words = renderRayLoad4(data, at + 48);
        uint4 more = renderRayLoad4(data, at + 64);
        instance.nodes = words.x;
        instance.nodeCount = words.y;
        instance.triangles = words.z;
        instance.id = words.w;
        instance.mask = more.x;
        instance.flags = more.y;
        if ((instance.mask & mask) == 0)
            return;
        float3 origin = float3(dot(row0.xyz, ray.origin) + row0.w, dot(row1.xyz, ray.origin) + row1.w,
            dot(row2.xyz, ray.origin) + row2.w);
        float3 direction = float3(dot(row0.xyz, ray.direction), dot(row1.xyz, ray.direction),
            dot(row2.xyz, ray.direction));
        float3 inverse = renderRayInverseDirection(direction);
        state.levelHit = false;
        if (instance.nodeCount == 0)
            return;
        // The level is traversed nearer child first, with the farther child on a stack, so that the nearest hit
        // shortens the ray early. A node's first child follows it, and its second is the first child's escape. Each
        // level of the tree pushes at most one node, so the stack holds the tree's depth.
        uint stack[kPrRenderRayMaxDepth] = {};
        float entries[kPrRenderRayMaxDepth] = {};
        uint stackSize = 0;
        uint node = 0;
        RenderRayNodeBox box = renderRayNode(data, instance.nodes);
        float rootEntry = 0;
        bool visit = renderRayBoxHit(origin, inverse, ray.tMin, state.tMax, box.min, box.max, rootEntry);
        while (!state.done) {
            if (visit && box.leaf != 0) {
                testLeaf(state, origin, direction, ray.tMin, instance, box.leaf, flags, filter);
                visit = false;
            } else if (visit) {
                uint nearIndex = node + 1;
                RenderRayNodeBox near = renderRayNode(data, instance.nodes + nearIndex * kPrRenderRayNodeBytes);
                uint farIndex = near.escape;
                RenderRayNodeBox far = renderRayNode(data, instance.nodes + farIndex * kPrRenderRayNodeBytes);
                float nearEntry = 0;
                float farEntry = 0;
                bool nearHit = renderRayBoxHit(origin, inverse, ray.tMin, state.tMax, near.min, near.max, nearEntry);
                bool farHit = renderRayBoxHit(origin, inverse, ray.tMin, state.tMax, far.min, far.max, farEntry);
                // The child that the ray meets first, or the one that it meets at all, is the nearer.
                if (farHit && (!nearHit || farEntry < nearEntry)) {
                    RenderRayNodeBox swapped = near;
                    near = far;
                    far = swapped;
                    uint index = nearIndex;
                    nearIndex = farIndex;
                    farIndex = index;
                    float entry = nearEntry;
                    nearEntry = farEntry;
                    farEntry = entry;
                    bool hit = nearHit;
                    nearHit = farHit;
                    farHit = hit;
                }
                if (nearHit) {
                    if (farHit) {
                        stack[stackSize] = farIndex;
                        entries[stackSize] = farEntry;
                        ++stackSize;
                    }
                    node = nearIndex;
                    box = near;
                    continue;
                }
                visit = false;
            }
            // The next node is the nearest on the stack that may still hold a nearer hit.
            while (!visit && stackSize > 0) {
                --stackSize;
                if (entries[stackSize] <= state.tMax) {
                    node = stack[stackSize];
                    box = renderRayNode(data, instance.nodes + node * kPrRenderRayNodeBytes);
                    visit = true;
                }
            }
            if (!visit)
                break;
        }
        // A normal moves into the world by the transpose of the matrix that moves points out of it.
        if (state.levelHit)
            state.normal = row0.xyz * state.normal.x + row1.xyz * state.normal.y + row2.xyz * state.normal.z;
    }

    // Traverses the top level, and the bottom level of each instance whose box the ray meets.
    RenderRayTraversal traverse<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter, bool first) {
        RenderRayTraversal state;
        state.hit = prGpuRayMissed();
        state.tMax = ray.tMax;
        state.first = first;
        state.done = false;
        state.normal = float3(0, 0, 0);
        state.levelHit = false;
        float3 inverse = renderRayInverseDirection(ray.direction);
        uint node = 0;
        while (node < topCount && !state.done) {
            RenderRayNodeBox box = renderRayNode(data, top + node * kPrRenderRayNodeBytes);
            float entry = 0;
            if (!renderRayBoxHit(ray.origin, inverse, ray.tMin, state.tMax, box.min, box.max, entry)) {
                node = box.escape;
                continue;
            }
            if (box.leaf == 0) {
                ++node;
                continue;
            }
            traverseInstance(state, ray, box.leaf & kPrRenderRayLeafFirst, mask, flags, filter);
            node = box.escape;
        }
        return state;
    }

    PrGpuRayHit nearestHit<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter) {
        return traverse(ray, mask, flags, filter, false).hit;
    }

    bool anyHit<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter) {
        return traverse(ray, mask, flags, filter, true).hit.hits();
    }

    // Returns the nearest hit as nearestHit does, and writes the normal of its triangle in the world, of no particular
    // length, on the side from which its corners run counterclockwise. A pass on a device without bindless reaches no
    // vertex of a mesh, and finds a hit's geometric normal here.
    PrGpuRayHit nearestHitNormal<F : IPrGpuRayFilter>(PrGpuRay ray, uint mask, uint flags, F filter,
            out float3 normal) {
        RenderRayTraversal state = traverse(ray, mask, flags, filter, false);
        normal = state.normal;
        return state.hit;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The scene of a frame

#if defined(PR_RENDER_RAYS_HARDWARE) && defined(PR_GPU_RAY_QUERY) && !defined(PR_RENDER_SLOTS)

// The scene that a pass traces: the device's top-level structure.
typedef PrGpuStructureScene RenderRayScene;

RenderRayScene renderRayScene(PrRenderRayRecord rays) {
    RenderRayScene scene = {rays.structure};
    return scene;
}

#else

// The scene that a pass traces: the scene in buffers.
typedef RenderRayBvh RenderRayScene;

RenderRayScene renderRayScene(PrRenderRayRecord rays) {
    RenderRayScene scene = {rays.data, rays.top, rays.topCount, rays.instances};
    return scene;
}

#endif

// Returns the index among the scene's draws of the draw that a hit meets, from its instance's id and its geometry.
uint renderRayDraw(PrRenderRayRecord rays, PrGpuRayHit hit) {
    return renderRayLoad(rays.data, rays.draws + (hit.instance + hit.geometry) * kPrRenderRayDrawBytes);
}

// The bit of a ray instance's mask that its instance's visibility gives for casting shadows
// (kPrRenderVisibilityShadow). The instance's first seven bits of visibility are the mask's first seven.
static const uint kRenderRayCasters = 0x80u;

// Returns the origin of a ray that leaves a surface at `position`, moved off the surface along its unit normal `normal`
// far enough that the ray does not meet the surface that it leaves, by a number of units in the last place of each
// coordinate, and by a fixed distance near the origin of the world, where units in the last place are too small
// (Wachter and Binder, A Fast and Robust Method for Avoiding Self-Intersection, Ray Tracing Gems, 2019).
float3 renderRayOffset(float3 position, float3 normal) {
    int3 step = int3(normal * 256.0);
    float3 moved;
    moved.x = asfloat(asint(position.x) + (position.x < 0 ? -step.x : step.x));
    moved.y = asfloat(asint(position.y) + (position.y < 0 ? -step.y : step.y));
    moved.z = asfloat(asint(position.z) + (position.z < 0 ? -step.z : step.z));
    float3 near = position + normal * (1.0 / 65536.0);
    return float3(abs(position.x) < 1.0 / 32.0 ? near.x : moved.x, abs(position.y) < 1.0 / 32.0 ? near.y : moved.y,
        abs(position.z) < 1.0 / 32.0 ? near.z : moved.z);
}

// The records of a ray scene (pr/render_rays.h) that its shaders read: the frame's record of the scene, and the scene
// in buffers that a device without ray queries traverses in the shader (pr/render_rays.slang). C, C++ and Slang compile
// this file and read each structure as it is written here, as pr/render_records.h's records are read.
//
// The scene in buffers is one buffer of 32-bit words, at byte offsets that the frame's record names:
//
//     draws       by ray instance, the scene's draw of each of its geometries: the instance's id is its first
//     top         the top level's nodes, over the instances
//     instances   PrRenderRayInstance by instance of the top level
//     bottoms     each bottom level's nodes, its triangles, and for a level that deforms the nodes' ranges of triangles
//
// A level's nodes lie in preorder: a node's first child is the node after it, and every node holds the index of the
// node after its subtree, its escape. A traversal visits a node, goes to the next node if the ray meets the node's box
// and the node is interior, and goes to its escape otherwise. It ends at the escape of the root, which is the number of
// nodes. It needs no stack, so it compiles on every target, WGSL among them. A leaf's triangles are consecutive, and
// the triangles of every subtree are consecutive too, so that a refit computes each node's box from its range alone.

#pragma once

#include "pr/render_records.h"

#if !defined(__SLANG__)
PR_ASSUME_NONNULL_BEGIN

// The records below, which C names without `struct` as the shaders do.
typedef struct PrRenderRayRecord PrRenderRayRecord;
typedef struct PrRenderRayNode PrRenderRayNode;
typedef struct PrRenderRayInstance PrRenderRayInstance;
typedef struct PrRenderRayTriangle PrRenderRayTriangle;
#endif

// The size in bytes of a node, an instance and a triangle of the scene in buffers, and of an entry of its draws.
PR_RENDER_CONSTANT(kPrRenderRayNodeBytes, 32)
PR_RENDER_CONSTANT(kPrRenderRayInstanceBytes, 80)
PR_RENDER_CONSTANT(kPrRenderRayTriangleBytes, 48)
PR_RENDER_CONSTANT(kPrRenderRayDrawBytes, 4)

// The most nodes on a path from a bottom level's root to a leaf, which is lib/mesh's (kPrMeshBvhMaxDepth). A
// traversal's stack holds as many.
PR_RENDER_CONSTANT(kPrRenderRayMaxDepth, 64)

// A leaf's word holds its number of triangles above kPrRenderRayLeafShift and its first triangle below. An interior
// node has a word of zero.
PR_RENDER_CONSTANT(kPrRenderRayLeafShift, 28)
PR_RENDER_CONSTANT_U32(kPrRenderRayLeafFirst, 0x0fffffffu)

// A triangle's geometry word holds the geometry below kPrRenderRayOpaque, which marks a triangle of an opaque geometry.
PR_RENDER_CONSTANT_U32(kPrRenderRayOpaque, 0x80000000u)

// A ray scene as a frame's shaders read it.
//
// A device with ray queries traces through the top-level structure `structure` (pr/gpu_ray.slang). Every other device
// traverses the scene in the buffer `data`: the top level's `topCount` nodes at `top` bytes into it, and its instances
// at `instances`. Either way, a hit's instance id and geometry index the draws at `draws` bytes into `data`, which give
// the hit's draw among the scene's (PrRenderDrawRecord), and `scene` holds the handles of the scene's records, through
// which a hit becomes a point of a surface (pr/render_rays.slang).
struct PrRenderRayRecord {
    PrRenderSceneRecord scene;
    uint32_t structure;
    uint32_t data;
    uint32_t top;
    uint32_t topCount;
    uint32_t instances;
    uint32_t draws;
    uint32_t _pad0;
    uint32_t _pad1;
};

// A node of a level of the scene in buffers. A top level's leaf holds one instance, by its index among the instances.
struct PrRenderRayNode {
    float min[3];
    uint32_t escape;            // the index of the node after the node's subtree, in its level
    float max[3];
    uint32_t leaf;              // the leaf's triangles (kPrRenderRayLeafShift), or zero for an interior node
};

// An instance of a bottom level in the scene in buffers: the rows of the matrix that maps the world into the level's
// space, where the level's nodes start and how many there are, where its triangles start, both in bytes into the
// buffer, and what pr/gpu_ray.h's PrGpuInstance holds: its id, its mask and its flags.
struct PrRenderRayInstance {
    PrRenderVec4 toObject[3];
    uint32_t nodes;
    uint32_t nodeCount;
    uint32_t triangles;
    uint32_t id;
    uint32_t mask;
    uint32_t flags;             // PrGpuInstanceFlags
    uint32_t _pad0;
    uint32_t _pad1;
};

// A triangle of a bottom level: its corners in the level's space, its geometry (kPrRenderRayOpaque) and its index in
// its geometry.
struct PrRenderRayTriangle {
    float a[3];
    uint32_t geometry;
    float b[3];
    uint32_t primitive;
    float c[3];
    uint32_t _pad;
};

#if !defined(__SLANG__)
PR_STATIC_ASSERT(sizeof(PrRenderRayRecord) % 16 == 0);
PR_STATIC_ASSERT(sizeof(PrRenderRayNode) == kPrRenderRayNodeBytes);
PR_STATIC_ASSERT(sizeof(PrRenderRayInstance) == kPrRenderRayInstanceBytes);
PR_STATIC_ASSERT(sizeof(PrRenderRayTriangle) == kPrRenderRayTriangleBytes);

PR_ASSUME_NONNULL_END
#endif

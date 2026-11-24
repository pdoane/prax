// Acceleration structures: the trees that shaders trace rays through (pr/gpu_ray.slang). A device has them if it has
// PrGpuFeatureFlag_RayQuery.
//
// A bottom-level structure holds triangles in the space of their mesh. A top-level structure holds instances: each is a
// bottom-level structure placed in the world by a transform, with an id that a hit reports and a mask that a ray
// selects instances by. A shader traces rays through a top-level structure, which it reaches by its handle.
//
// A structure is a resource of the device. Its id is its handle, which shaders read from any data. It is reference
// counted as a buffer is, and the device keeps it until the work submitted before its last release is done. A top-level
// structure refers to the bottom-level structures of its instances without holding them: the application keeps each
// alive while a top level that names it may be traced.
//
// A build writes a structure in a command buffer, outside any pass. A build reads its inputs in
// PrGpuAccessFlag_StructureInput: the vertices and indices of triangles. It writes the structure in
// PrGpuAccessFlag_StructureWrite, and a top-level build reads the bottom-level structures of its instances in
// PrGpuAccessFlag_StructureRead. A shader that traces reads the top level and every bottom level that it names in
// PrGpuAccessFlag_ComputeRead or PrGpuAccessFlag_FragmentRead. The device tracks none of these: a barrier names them,
// or a render graph does (prGpuGraphImportStructure). Builds between two barriers may run concurrently.
//
// A triangle's front face is the side from which its vertices run counterclockwise, in the space of its mesh. A
// transform that mirrors an instance does not change which side is its front.
//
// Every call is thread-safe as pr/gpu.h's calls of its kind are.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Structures

// An acceleration structure. The value is its identity and its handle in shaders. Zero is none.
typedef struct PrGpuStructure {
    uint32_t id;
} PrGpuStructure;

// What a structure holds: triangles, or instances of structures of triangles.
enum {
    PrGpuStructureKind_Bottom,
    PrGpuStructureKind_Top,
};
typedef uint8_t PrGpuStructureKind;

// How a structure is built.
enum {
    // The structure may be updated in place (PrGpuStructureBuild::update), which refits its boxes to moved vertices or
    // transforms without building it again.
    PrGpuStructureFlag_Update = 1u << 0,

    // The build is fast and traces slower, for a structure that is built again often. Without it, a build favors
    // tracing.
    PrGpuStructureFlag_FastBuild = 1u << 1,
};
typedef uint8_t PrGpuStructureFlags;

// Triangles of a device's buffers. Each vertex's position is three 32-bit floats at `vertexOffset` plus its index times
// `vertexStride` bytes, and each triangle is three consecutive 32-bit indices at `indexOffset`. The offsets and the
// stride are multiples of 4, and the stride is at least 12.
//
// A triangle of an opaque geometry is hit wherever a ray meets it. A ray meets a triangle of a geometry that is not
// opaque as a candidate, which the shader accepts or rejects (pr/gpu_ray.slang's IPrGpuRayFilter), as an alpha mask
// needs.
typedef struct PrGpuTriangles {
    PrGpuBuffer vertices;
    uint64_t vertexOffset;
    uint32_t vertexStride;
    uint32_t vertexCount;
    PrGpuBuffer indices;
    uint64_t indexOffset;
    uint32_t triangleCount;
    bool opaque;
} PrGpuTriangles;

// How an instance's triangles are met.
enum {
    PrGpuInstanceFlag_ForceOpaque = 1u << 0,    // every triangle is opaque, whatever its geometry says
    PrGpuInstanceFlag_ForceCandidate = 1u << 1, // every triangle is a candidate, whatever its geometry says
    PrGpuInstanceFlag_FlipFacing = 1u << 2,     // the front face is the side from which the vertices run clockwise
};
typedef uint8_t PrGpuInstanceFlags;

// The largest id of an instance, which every API's instance holds in 24 bits.
enum { kPrGpuInstanceMaxId = 0xffffff };

// An instance of a bottom-level structure. A ray sees the instance if the ray's mask and the instance's share a bit.
typedef struct PrGpuInstance {
    PrAffine3 transform;            // maps the structure's space to the world
    uint32_t id;                    // what a hit on the instance reports, at most kPrGpuInstanceMaxId
    uint8_t mask;
    PrGpuInstanceFlags flags;
    PrGpuStructure structure;       // a bottom-level structure
} PrGpuInstance;

// What a structure is made for. A bottom level is made for the triangles that it is built from: their number of
// geometries, and each geometry's numbers of vertices and triangles and whether it is opaque, which every build keeps.
// Its geometries' buffers are not read. A top level is made for at most `instanceCount` instances.
typedef struct PrGpuStructureDesc {
    PrGpuStructureKind kind;
    PrGpuStructureFlags flags;
    const PrGpuTriangles* PR_NULLABLE triangles;    // by geometry
    uint32_t geometryCount;
    uint32_t instanceCount;
    PrStringView name;              // a name for debuggers and captures, or empty
} PrGpuStructureDesc;

// Creates a structure for what `desc` describes, which holds nothing until it is built. Returns NotSupported on a
// device without PrGpuFeatureFlag_RayQuery, Limit if the device has no memory or handle left for it, and Lost if the
// device is lost. On failure, `*out` is zero.
PrStatus prGpuStructureCreate(PrGpuDevice* device, const PrGpuStructureDesc* desc, PrGpuStructure* out);

// Take and drop a reference to the structure, as for a buffer (prGpuBufferRetain). Zero is ignored.
void prGpuStructureRetain(PrGpuDevice* device, PrGpuStructure structure);
void prGpuStructureRelease(PrGpuDevice* device, PrGpuStructure structure);

// What a structure holds in device memory.
typedef struct PrGpuStructureInfo {
    PrGpuStructureKind kind;
    uint64_t bytes;                 // the structure's memory
    uint64_t scratchBytes;          // the memory of a build's scratch, which the device allocates for each build
} PrGpuStructureInfo;

// Returns what the device made for the structure.
PrGpuStructureInfo prGpuStructureInfo(const PrGpuDevice* device, PrGpuStructure structure);

// ---------------------------------------------------------------------------------------------------------------------
// Builds

// One build of a structure: of a bottom level from `geometryCount` geometries of triangles, or of a top level from
// `instanceCount` instances. A bottom level is built from as many geometries as it was made for, each with the numbers
// that it was made for. A top level is built from at most the instances that it was made for, which the call copies.
//
// An update refits a structure that was built with PrGpuStructureFlag_Update, from the same geometries with moved
// vertices, or the same instances in the same order with new transforms. Its boxes then hold what moved, and grow
// looser as the geometry moves away from its last full build, which makes rays slower.
typedef struct PrGpuStructureBuild {
    PrGpuStructure structure;
    bool update;
    const PrGpuTriangles* PR_NULLABLE triangles;    // by geometry
    uint32_t geometryCount;
    const PrGpuInstance* PR_NULLABLE instances;
    uint32_t instanceCount;
} PrGpuStructureBuild;

// Records a build into a command buffer, outside any pass.
void prGpuCommandsBuildStructure(PrGpuCommands* commands, const PrGpuStructureBuild* build);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

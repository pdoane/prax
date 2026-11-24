// The acceleration structures of the Metal backends (pr/gpu_ray.h), which both APIs share: their creation and lifetime,
// the scratch of a build, the instance descriptors of a top-level build, and Metal 3's descriptor of a bottom level.

#pragma once

#include "gpu/backends/shared/src/gpu_shared_metal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the acceleration structure of a resource slot.
id<MTLAccelerationStructure> gpuMetalStructure(const GpuMetalDevice* d, uint32_t slot);

// Installs the device's acceleration structures (pr/gpu_ray.h) if the device traces rays from compute and fragment
// functions alike, and reports PrGpuFeatureFlag_RayQuery. A device without bindless has none, since its shaders cannot
// reach a structure. Called once the device is open.
void gpuMetalStructuresInstall(GpuMetalDevice* d);

// Returns a buffer of device memory of at least `size` bytes for one build's scratch, or nil if the device has no
// memory or slot left. The device keeps it until the command buffers that began before it are done.
id<MTLBuffer> PR_NULLABLE gpuMetalScratch(GpuMetalDevice* d, uint64_t size);

// Writes a top-level build's instances into the command buffer's stream as Metal's indirect instance descriptors, with
// each instance's front faces counterclockwise unless it flips them. Writes the stream's buffer and the descriptors'
// offset in it, and returns false if the stream has no memory.
bool gpuMetalInstancesWrite(GpuMetalDevice* d, GpuMetalCommands* c, const PrGpuStructureBuild* build,
    id<MTLBuffer> PR_NULLABLE* PR_NONNULL buffer, uint64_t* offset);

// Returns Metal 3's descriptor of a bottom-level structure's triangles, autoreleased, for its sizes and its builds. The
// descriptor of a structure's creation reads no buffer.
MTLPrimitiveAccelerationStructureDescriptor* gpuMetalBottomDescriptor(const GpuMetalDevice* d,
    const PrGpuTriangles* triangles, uint32_t count, PrGpuStructureFlags flags);

// Returns the usage of a structure of `flags`.
MTLAccelerationStructureUsage gpuMetalStructureUsage(PrGpuStructureFlags flags);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

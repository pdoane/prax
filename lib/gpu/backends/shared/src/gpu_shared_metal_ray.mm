// The acceleration structures of the Metal backends (pr/gpu_ray.h): their creation, sizes and lifetime, which both APIs
// share, and the instance descriptors of a top-level build.
//
// A structure is a resource slot whose heap entry is its MTLResourceID, which pr/gpu_ray.slang reads as an acceleration
// structure. Every structure is in the device's residency set, so a top level reaches the bottom levels of its
// instances, which Metal's indirect instance descriptors name by their MTLResourceID. A structure is untracked like
// every other resource. Each build takes a scratch buffer of its own, which the device retires at once.

#include "gpu/backends/shared/src/gpu_shared_metal_ray.h"

#include "pr/alloc.h"
#include "pr/apple_string.h"
#include "pr/assert.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// Returns the structure's sizes as Metal reports them for its descriptor.
MTLAccelerationStructureSizes sizesOf(GpuMetalDevice* d, const PrGpuStructureDesc* desc) {
    if (desc->kind == PrGpuStructureKind_Bottom)
        return [d->device accelerationStructureSizesWithDescriptor:gpuMetalBottomDescriptor(d, desc->triangles,
            desc->geometryCount, desc->flags)];
    MTLInstanceAccelerationStructureDescriptor* top = [MTLInstanceAccelerationStructureDescriptor descriptor];
    top.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeIndirect;
    top.instanceCount = desc->instanceCount;
    top.usage = gpuMetalStructureUsage(desc->flags);
    return [d->device accelerationStructureSizesWithDescriptor:top];
}

PrStatus structureCreate(PrGpuDevice* device, const PrGpuStructureDesc* desc, PrGpuStructure* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        MTLAccelerationStructureSizes sizes = sizesOf(d, desc);
        id<MTLAccelerationStructure> structure = [d->device newAccelerationStructureWithSize:
            sizes.accelerationStructureSize];
        if (structure == nil)
            return PrStatus_Limit;
        if (desc->name.size != 0)
            structure.label = prAppleNSString(desc->name);
        MTLResourceID resource = structure.gpuResourceID;
        uint64_t entry = 0;
        prMemCopy(&entry, &resource, sizeof(entry));
        uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Structure, structure, entry);
        [structure release];
        if (slot == 0)
            return PrStatus_Limit;
        d->resources[slot].structure = GpuMetalStructure{
            .kind = desc->kind,
            .flags = desc->flags,
            .bytes = sizes.accelerationStructureSize,
            .buildScratch = sizes.buildScratchBufferSize,
            .updateScratch = sizes.refitScratchBufferSize,
        };
        out->id = slot;
        return PrStatus_Ok;
    }
}

void structureRetain(PrGpuDevice* device, PrGpuStructure structure) {
    gpuMetalDeviceFrom(device)->resources.retain(structure.id);
}

void structureRelease(PrGpuDevice* device, PrGpuStructure structure) {
    if (!gpuMetalDeviceFrom(device)->resources.release(structure.id))
        return;
    gpuMetalRetire(gpuMetalDeviceFrom(device), GpuMetalRetiredKind_Resource, structure.id);
}

PrGpuStructureInfo structureInfo(const PrGpuDevice* device, PrGpuStructure structure) {
    const GpuMetalStructure& s = gpuMetalDeviceFrom(device)->resources[structure.id].structure;
    return PrGpuStructureInfo{.kind = s.kind, .bytes = s.bytes, .scratchBytes = s.buildScratch};
}

// Returns Metal's packed matrix of four columns of three rows for an affine transform of three rows of four.
MTLPackedFloat4x3 packedMatrix(const PrAffine3& transform) {
    MTLPackedFloat4x3 matrix;
    for (uint32_t column = 0; column < 4; ++column) {
        matrix.columns[column] = MTLPackedFloat3Make(transform.m[0][column], transform.m[1][column],
            transform.m[2][column]);
    }
    return matrix;
}

} // namespace

id<MTLAccelerationStructure> gpuMetalStructure(const GpuMetalDevice* d, uint32_t slot) {
    PR_ASSERT(d->resources[slot].kind == GpuMetalSlot_Structure);
    return d->resources[slot].object;
}

void gpuMetalStructuresInstall(GpuMetalDevice* d) {
    if (!d->bindless || !d->device.supportsRaytracing || !d->device.supportsRaytracingFromRender)
        return;
    d->info.features |= PrGpuFeatureFlag_RayQuery;
    d->structureCreateFn = structureCreate;
    d->structureRetainFn = structureRetain;
    d->structureReleaseFn = structureRelease;
    d->structureInfoFn = structureInfo;
}

id<MTLBuffer> PR_NULLABLE gpuMetalScratch(GpuMetalDevice* d, uint64_t size) {
    PrGpuBufferDesc desc{.size = size != 0 ? size : 16, .memory = PrGpuMemory_Device};
    PrGpuBuffer buffer{};
    if (d->bufferCreateFn(d, &desc, &buffer) != PrStatus_Ok)
        return nil;
    id<MTLBuffer> scratch = gpuMetalBuffer(d, buffer.id);
    // The retired slot keeps the buffer until the command buffers that began before now are done, which includes the
    // one that records the build.
    d->bufferReleaseFn(d, buffer);
    return scratch;
}

bool gpuMetalInstancesWrite(GpuMetalDevice* d, GpuMetalCommands* c, const PrGpuStructureBuild* build,
        id<MTLBuffer> PR_NULLABLE* PR_NONNULL buffer, uint64_t* offset) {
    uint32_t count = build->instanceCount != 0 ? build->instanceCount : 1;
    uint32_t slot = 0;
    MTLIndirectAccelerationStructureInstanceDescriptor* descriptors =
        static_cast<MTLIndirectAccelerationStructureInstanceDescriptor*>(gpuMetalStream(d, c,
            sizeof(MTLIndirectAccelerationStructureInstanceDescriptor) * count, 16, &slot, offset));
    if (slot == 0) {
        *buffer = nil;
        return false;
    }
    *buffer = gpuMetalBuffer(d, slot);
    for (uint32_t i = 0; i < build->instanceCount; ++i) {
        const PrGpuInstance& instance = build->instances[i];
        // Culling is the ray's choice (pr/gpu_ray.slang's kPrGpuRayCullBack), so no instance disables it. Metal's
        // default winding is the front face that pr/gpu_ray.h names, as its tests measure: Metal's clockwise and
        // pr/gpu_ray.h's counterclockwise name opposite sides of the same triangle.
        MTLAccelerationStructureInstanceOptions options = MTLAccelerationStructureInstanceOptionNone;
        if ((instance.flags & PrGpuInstanceFlag_FlipFacing) != 0)
            options |= MTLAccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise;
        if ((instance.flags & PrGpuInstanceFlag_ForceOpaque) != 0)
            options |= MTLAccelerationStructureInstanceOptionOpaque;
        if ((instance.flags & PrGpuInstanceFlag_ForceCandidate) != 0)
            options |= MTLAccelerationStructureInstanceOptionNonOpaque;
        descriptors[i] = MTLIndirectAccelerationStructureInstanceDescriptor{
            .transformationMatrix = packedMatrix(instance.transform),
            .options = options,
            .mask = instance.mask,
            .userID = instance.id,
            .accelerationStructureID = gpuMetalStructure(d, instance.structure.id).gpuResourceID,
        };
    }
    return true;
}

MTLPrimitiveAccelerationStructureDescriptor* gpuMetalBottomDescriptor(const GpuMetalDevice* d,
        const PrGpuTriangles* triangles, uint32_t count, PrGpuStructureFlags flags) {
    NSMutableArray<MTLAccelerationStructureTriangleGeometryDescriptor*>* geometries =
        [NSMutableArray arrayWithCapacity:count];
    for (uint32_t i = 0; i < count; ++i) {
        const PrGpuTriangles& t = triangles[i];
        MTLAccelerationStructureTriangleGeometryDescriptor* g =
            [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
        if (t.vertices.id != 0) {
            g.vertexBuffer = gpuMetalBuffer(d, t.vertices.id);
            g.vertexBufferOffset = t.vertexOffset;
            g.indexBuffer = gpuMetalBuffer(d, t.indices.id);
            g.indexBufferOffset = t.indexOffset;
        }
        g.vertexFormat = MTLAttributeFormatFloat3;
        g.vertexStride = t.vertexStride;
        g.indexType = MTLIndexTypeUInt32;
        g.triangleCount = t.triangleCount;
        g.opaque = t.opaque;
        [geometries addObject:g];
    }
    MTLPrimitiveAccelerationStructureDescriptor* bottom = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    bottom.geometryDescriptors = geometries;
    bottom.usage = gpuMetalStructureUsage(flags);
    return bottom;
}

MTLAccelerationStructureUsage gpuMetalStructureUsage(PrGpuStructureFlags flags) {
    MTLAccelerationStructureUsage usage = MTLAccelerationStructureUsageNone;
    if ((flags & PrGpuStructureFlag_Update) != 0)
        usage |= MTLAccelerationStructureUsageRefit;
    if ((flags & PrGpuStructureFlag_FastBuild) != 0)
        usage |= MTLAccelerationStructureUsagePreferFastBuild;
    return usage;
}

} // namespace pr_impl

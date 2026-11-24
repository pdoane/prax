// The Vulkan backend's acceleration structures (pr/gpu_ray.h), on VK_KHR_acceleration_structure, and the device
// features that ray queries need (VK_KHR_ray_query).
//
// A structure's storage is a buffer of its own. Its slot of the bindless array holds a storage buffer of 16 bytes whose
// first 8 are the structure's device address, which pr/gpu_ray.slang turns into the structure. A build takes a scratch
// buffer of its own, and a top-level build a buffer of Vulkan's instances, written by the CPU. Both are retired at
// once, so the device frees them once the command buffer is done. Every buffer of a device with ray queries has a
// device address and may be read by a build, so a build reads any buffer of the device.

#include "gpu/backends/vulkan/src/vulkan_ray.h"

#include "pr/align.h"
#include "pr/assert.h"
#include "pr/mem.h"

#include "gpu/backends/vulkan/src/vulkan_memory.h"
#include "gpu/backends/vulkan/src/vulkan_resources.h"

namespace pr_impl {

namespace {

// The device extensions that ray queries need.
const char* const kRayExtensions[] = {
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_QUERY_EXTENSION_NAME,
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
};

bool sameName(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] == b[i] && a[i] != '\0')
        ++i;
    return a[i] == b[i];
}

bool hasExtension(const RawArray<VkExtensionProperties>& extensions, const char* name) {
    for (uint32_t i = 0; i < extensions.count; ++i) {
        if (sameName(extensions.data[i].extensionName, name))
            return true;
    }
    return false;
}

// Returns the device address of a buffer.
VkDeviceAddress addressOf(VulkanDevice* d, VkBuffer buffer) {
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer;
    return d->vk.GetBufferDeviceAddress(d->device, &info);
}

// Returns Vulkan's flags of a build of a structure of `flags`.
VkBuildAccelerationStructureFlagsKHR buildFlagsOf(PrGpuStructureFlags flags) {
    VkBuildAccelerationStructureFlagsKHR out = 0;
    if ((flags & PrGpuStructureFlag_Update) != 0)
        out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    if ((flags & PrGpuStructureFlag_FastBuild) != 0)
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    else
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    return out;
}

// Fills the geometries of a bottom level's triangles, with their buffers' addresses where they have buffers.
void trianglesOf(VulkanDevice* d, const PrGpuTriangles* triangles, uint32_t count,
        RawArray<VkAccelerationStructureGeometryKHR>* geometries, RawArray<uint32_t>* primitives) {
    for (uint32_t i = 0; i < count; ++i) {
        const PrGpuTriangles& t = triangles[i];
        VkAccelerationStructureGeometryKHR g{};
        g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        g.flags = t.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        VkAccelerationStructureGeometryTrianglesDataKHR& data = g.geometry.triangles;
        data.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        data.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        data.vertexStride = t.vertexStride;
        data.maxVertex = t.vertexCount != 0 ? t.vertexCount - 1 : 0;
        data.indexType = VK_INDEX_TYPE_UINT32;
        if (t.vertices.id != 0) {
            data.vertexData.deviceAddress = addressOf(d, vulkanResourceAt(d, t.vertices.id).buffer) + t.vertexOffset;
            data.indexData.deviceAddress = addressOf(d, vulkanResourceAt(d, t.indices.id).buffer) + t.indexOffset;
        }
        geometries->push(g);
        primitives->push(t.triangleCount);
    }
}

// Returns the geometry of a top level's instances, at `address`.
VkAccelerationStructureGeometryKHR instancesOf(VkDeviceAddress address) {
    VkAccelerationStructureGeometryKHR g{};
    g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    g.geometry.instances.data.deviceAddress = address;
    return g;
}

// Makes a buffer of the device's for one build, of `size` bytes in `memory`, which the device retires at once and frees
// once the command buffers that began before now are done. Returns zero if the device has no memory left.
PrGpuBuffer transientBuffer(VulkanDevice* d, uint64_t size, PrGpuMemory memory) {
    PrGpuBufferDesc desc{.size = size != 0 ? size : 16, .usage = PrGpuBufferUsageFlag_Storage, .memory = memory};
    PrGpuBuffer buffer{};
    if (d->bufferCreateFn(d, &desc, &buffer) != PrStatus_Ok)
        return PrGpuBuffer{};
    return buffer;
}

PrStatus structureCreate(PrGpuDevice* device, const PrGpuStructureDesc* desc, PrGpuStructure* out) {
    VulkanDevice* d = vulkanDevice(device);
    RawArray<VkAccelerationStructureGeometryKHR> geometries{};
    RawArray<uint32_t> primitives{};
    bool bottom = desc->kind == PrGpuStructureKind_Bottom;
    if (bottom) {
        trianglesOf(d, desc->triangles, desc->geometryCount, &geometries, &primitives);
    } else {
        geometries.push(instancesOf(0));
        primitives.push(desc->instanceCount);
    }
    VkAccelerationStructureBuildGeometryInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    info.type = bottom ? VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    info.flags = buildFlagsOf(desc->flags);
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = geometries.count;
    info.pGeometries = geometries.data;
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    d->vk.GetAccelerationStructureBuildSizesKHR(d->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
        primitives.data, &sizes);
    geometries.reset();
    primitives.reset();

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = sizes.accelerationStructureSize;
    bufferInfo.usage =
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer storage = VK_NULL_HANDLE;
    if (!vulkanCheck(d, d->vk.CreateBuffer(d->device, &bufferInfo, nullptr, &storage)))
        return PrStatus_Limit;
    VulkanMemory memory{};
    if (!vulkanMemoryBindBuffer(d, storage, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VulkanMemoryPlace_Pool, &memory)) {
        d->vk.DestroyBuffer(d->device, storage, nullptr);
        return PrStatus_Limit;
    }
    VkAccelerationStructureCreateInfoKHR createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    createInfo.buffer = storage;
    createInfo.size = sizes.accelerationStructureSize;
    createInfo.type = info.type;
    VulkanStructure s{
        .kind = desc->kind,
        .flags = desc->flags,
        .bytes = sizes.accelerationStructureSize,
        .buildScratch = sizes.buildScratchSize,
        .updateScratch = sizes.updateScratchSize,
    };
    bool made = vulkanCheck(d, d->vk.CreateAccelerationStructureKHR(d->device, &createInfo, nullptr, &s.structure));
    // The slot's buffer holds the structure's address, which the CPU writes once.
    bufferInfo.size = 16;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    made = made && vulkanCheck(d, d->vk.CreateBuffer(d->device, &bufferInfo, nullptr, &s.addressBuffer));
    made = made && vulkanMemoryBindBuffer(d, s.addressBuffer,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, VulkanMemoryPlace_Pool,
        &s.addressMemory);
    if (!made) {
        VulkanResource failed{.memory = memory, .buffer = storage, .structure = s};
        prMutexLock(&d->mutex);
        vulkanStructureFree(d, failed);
        prMutexUnlock(&d->mutex);
        return PrStatus_Limit;
    }
    VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
    addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    addressInfo.accelerationStructure = s.structure;
    VkDeviceAddress address = d->vk.GetAccelerationStructureDeviceAddressKHR(d->device, &addressInfo);
    prMemCopy(s.addressMemory.mapped, &address, sizeof(address));
    vulkanName(d, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, uint64_t(s.structure), desc->name);

    prMutexLock(&d->mutex);
    uint32_t slot = vulkanSlotTake(d);
    if (slot == 0) {
        VulkanResource failed{.memory = memory, .buffer = storage, .structure = s};
        vulkanStructureFree(d, failed);
        prMutexUnlock(&d->mutex);
        return PrStatus_Limit;
    }
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.kind = VulkanSlotKind_Structure;
    r.buffer = storage;
    r.memory = memory;
    r.structure = s;
    vulkanSlotWriteBuffer(d, slot, s.addressBuffer);
    prMutexUnlock(&d->mutex);
    *out = PrGpuStructure{slot};
    return PrStatus_Ok;
}

void structureRetain(PrGpuDevice* device, PrGpuStructure structure) {
    vulkanDevice(device)->resources.retain(structure.id);
}

void structureRelease(PrGpuDevice* device, PrGpuStructure structure) {
    VulkanDevice* d = vulkanDevice(device);
    if (!d->resources.release(structure.id))
        return;
    prMutexLock(&d->mutex);
    PR_ASSERT(vulkanResourceAt(d, structure.id).kind == VulkanSlotKind_Structure);
    vulkanRetire(d, VulkanRetired{VulkanRetireKind_Slot, structure.id, 0});
    vulkanRetireDone(d);
    prMutexUnlock(&d->mutex);
}

PrGpuStructureInfo structureInfo(const PrGpuDevice* device, PrGpuStructure structure) {
    const VulkanStructure& s = vulkanResourceAt(vulkanDevice(device), structure.id).structure;
    return PrGpuStructureInfo{.kind = s.kind, .bytes = s.bytes, .scratchBytes = s.buildScratch};
}

} // namespace

bool vulkanRayQueryAvailable(VulkanDevice* d, const RawArray<VkExtensionProperties>& extensions) {
    for (const char* name : kRayExtensions) {
        if (!hasExtension(extensions, name))
            return false;
    }
    VkPhysicalDeviceVulkan12Features vulkan12{};
    vulkan12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VulkanRayFeatures ray{};
    ray.structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    ray.structures.pNext = &ray.queries;
    ray.queries.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    ray.queries.pNext = &vulkan12;
    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &ray.structures;
    d->vk.GetPhysicalDeviceFeatures2(d->physical, &features);
    return ray.structures.accelerationStructure && ray.queries.rayQuery && vulkan12.bufferDeviceAddress;
}

void vulkanRayQueryEnable(VulkanRayFeatures* features, RawArray<const char*>* extensions, VkPhysicalDeviceFeatures2* chain) {
    for (const char* name : kRayExtensions)
        extensions->push(name);
    *features = VulkanRayFeatures{};
    features->structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    features->structures.accelerationStructure = VK_TRUE;
    features->structures.pNext = &features->queries;
    features->queries.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    features->queries.rayQuery = VK_TRUE;
    features->queries.pNext = chain->pNext;
    chain->pNext = &features->structures;
}

void vulkanRayQueryInstall(VulkanDevice* d) {
    if (!d->rayQuery || !d->bindless || d->vk.CmdBuildAccelerationStructuresKHR == nullptr)
        return;
    VkPhysicalDeviceAccelerationStructurePropertiesKHR properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = &properties;
    d->vk.GetPhysicalDeviceProperties2(d->physical, &properties2);
    d->scratchAlignment = properties.minAccelerationStructureScratchOffsetAlignment;
    if (d->scratchAlignment == 0)
        d->scratchAlignment = 1;
    d->info.features |= PrGpuFeatureFlag_RayQuery;
    d->structureCreateFn = structureCreate;
    d->structureRetainFn = structureRetain;
    d->structureReleaseFn = structureRelease;
    d->structureInfoFn = structureInfo;
}

void vulkanStructureFree(VulkanDevice* d, VulkanResource& r) {
    VulkanStructure& s = r.structure;
    if (s.structure != VK_NULL_HANDLE)
        d->vk.DestroyAccelerationStructureKHR(d->device, s.structure, nullptr);
    if (s.addressBuffer != VK_NULL_HANDLE) {
        d->vk.DestroyBuffer(d->device, s.addressBuffer, nullptr);
        vulkanMemoryFree(d, s.addressMemory);
    }
    d->vk.DestroyBuffer(d->device, r.buffer, nullptr);
    vulkanMemoryFree(d, r.memory);
    s = VulkanStructure{};
}

void vulkanCommandsBuildStructure(PrGpuCommands* commands, const PrGpuStructureBuild* build) {
    gpuSharedCheckOutsidePass(commands);
    VulkanDevice* d = vulkanDevice(static_cast<GpuSharedCommands*>(commands)->device);
    VulkanCommands* c = vulkanCommands(commands);
    const VulkanStructure& s = vulkanResourceAt(d, build->structure.id).structure;
    RawArray<VkAccelerationStructureGeometryKHR> geometries{};
    RawArray<uint32_t> primitives{};
    PrGpuBuffer instances{};
    if (s.kind == PrGpuStructureKind_Bottom) {
        trianglesOf(d, build->triangles, build->geometryCount, &geometries, &primitives);
    } else {
        uint64_t size = sizeof(VkAccelerationStructureInstanceKHR) * (build->instanceCount != 0 ? build->instanceCount : 1);
        instances = transientBuffer(d, size, PrGpuMemory_Upload);
        if (instances.id == 0)
            return;
        const VulkanResource& held = vulkanResourceAt(d, instances.id);
        VkAccelerationStructureInstanceKHR* written =
            reinterpret_cast<VkAccelerationStructureInstanceKHR*>(held.memory.mapped);
        for (uint32_t i = 0; i < build->instanceCount; ++i) {
            const PrGpuInstance& instance = build->instances[i];
            // Vulkan's default facing, of triangles whose vertices run clockwise in a left-handed space, is the front
            // face that pr/gpu_ray.h names.
            VkGeometryInstanceFlagsKHR flags = 0;
            if ((instance.flags & PrGpuInstanceFlag_FlipFacing) != 0)
                flags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;
            if ((instance.flags & PrGpuInstanceFlag_ForceOpaque) != 0)
                flags |= VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
            if ((instance.flags & PrGpuInstanceFlag_ForceCandidate) != 0)
                flags |= VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
            VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
            addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
            addressInfo.accelerationStructure = vulkanResourceAt(d, instance.structure.id).structure.structure;
            VkAccelerationStructureInstanceKHR v{};
            prMemCopy(&v.transform, &instance.transform, sizeof(v.transform));
            v.instanceCustomIndex = instance.id;
            v.mask = instance.mask;
            v.flags = flags;
            v.accelerationStructureReference = d->vk.GetAccelerationStructureDeviceAddressKHR(d->device, &addressInfo);
            written[i] = v;
        }
        geometries.push(instancesOf(addressOf(d, held.buffer)));
        primitives.push(build->instanceCount);
    }
    uint64_t scratchSize = (build->update ? s.updateScratch : s.buildScratch) + d->scratchAlignment;
    PrGpuBuffer scratch = transientBuffer(d, scratchSize, PrGpuMemory_Device);
    if (scratch.id != 0) {
        VkAccelerationStructureBuildGeometryInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (s.kind == PrGpuStructureKind_Bottom)
            info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        info.flags = buildFlagsOf(s.flags);
        info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        if (build->update)
            info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
        info.srcAccelerationStructure = build->update ? s.structure : VK_NULL_HANDLE;
        info.dstAccelerationStructure = s.structure;
        info.geometryCount = geometries.count;
        info.pGeometries = geometries.data;
        info.scratchData.deviceAddress = alignUp(addressOf(d, vulkanResourceAt(d, scratch.id).buffer),
            uint64_t(d->scratchAlignment));
        RawArray<VkAccelerationStructureBuildRangeInfoKHR> ranges{};
        for (uint32_t i = 0; i < primitives.count; ++i)
            ranges.push(VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = primitives.data[i]});
        const VkAccelerationStructureBuildRangeInfoKHR* rangeList = ranges.data;
        d->vk.CmdBuildAccelerationStructuresKHR(c->buffer, 1, &info, &rangeList);
        ranges.reset();
    }
    // The device keeps the buffers until the command buffers that began before their release are done.
    if (scratch.id != 0)
        d->bufferReleaseFn(d, scratch);
    if (instances.id != 0)
        d->bufferReleaseFn(d, instances);
    geometries.reset();
    primitives.reset();
}

} // namespace pr_impl

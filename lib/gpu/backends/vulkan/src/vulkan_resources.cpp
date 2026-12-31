// The Vulkan backend's resources and uploads, and the retirement of what the device destroys.
//
// A buffer or a texture takes a slot of the bindless array when it is created, and writes its descriptor there: a
// buffer's storage buffer, which shaders read and write through, or a texture's sampled image in the read-only layout.
// A texture that shaders write takes a second slot for its storage image in the general layout. An image is held by the
// texture that made it and by each view of it, and is freed with the last of them.
//
// Uploads copy into the shared staging at once. The copies into their targets wait for the batch to be submitted: ahead
// of the next command buffer, or on its own once its staging block is full. The same batch zeroes each new buffer in
// device memory, and moves each new texture into the read-only layout.

#include "gpu/backends/vulkan/src/vulkan_resources.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/mem.h"

#include "gpu/backends/vulkan/src/vulkan_commands.h"
#include "gpu/backends/vulkan/src/vulkan_memory.h"
#include "gpu/backends/vulkan/src/vulkan_platform.h"

namespace pr_impl {

namespace {

// The alignment of an upload within its staging block, which a copy into a texture of any format accepts.
constexpr uint64_t kUploadAlignment = 16;

// Writes the descriptor of a sampler into `slot` of the bindless set, if the device has one.
void writeSampler(VulkanDevice* d, uint32_t slot, VkSampler sampler) {
    if (d->set == VK_NULL_HANDLE)
        return;
    VkDescriptorImageInfo image{};
    image.sampler = sampler;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = d->set;
    write.dstBinding = VulkanBinding_Samplers;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    write.pImageInfo = &image;
    d->vk.UpdateDescriptorSets(d->device, 1, &write, 0, nullptr);
}

// Writes the descriptor of a view into `slot` of the bindless set, if the device has one: a storage image, which is in
// the general layout, or a sampled image, in the read-only layout unless its image is `shared` (VulkanImage::shared).
void writeImage(VulkanDevice* d, uint32_t slot, VkImageView view, bool storage, bool shared) {
    if (d->set == VK_NULL_HANDLE)
        return;
    VkDescriptorImageInfo image{};
    image.imageView = view;
    image.imageLayout = storage || shared ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = d->set;
    write.dstBinding = VulkanBinding_Resources;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image;
    d->vk.UpdateDescriptorSets(d->device, 1, &write, 0, nullptr);
}

void releaseSlot(VulkanDevice* d, uint32_t slot) {
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.attachments.reset();
    prMemZero(&r, sizeof(r));
    d->resources.free(slot);
}

// Drops a reference to an image, and frees it with its last. Called with the device's mutex held.
void releaseImage(VulkanDevice* d, VulkanImage* held) {
    if (--held->references != 0)
        return;
    if (held->owned) {
        d->vk.DestroyImage(d->device, held->image, nullptr);
        vulkanMemoryFree(d, held->memory);
    }
    if (held->release != nullptr)
        held->release(held->releaseContext);
    prMemoryFree(held);
}

// Frees what a slot holds, and the slot. Called with the device's mutex held.
void freeSlot(VulkanDevice* d, uint32_t slot) {
    // A planar texture's planes go with it.
    uint32_t planes[3] = {};
    prMemCopy(planes, vulkanResourceAt(d, slot).planes, sizeof(planes));
    for (uint32_t plane : planes) {
        if (plane != 0)
            freeSlot(d, plane);
    }
    VulkanResource& r = vulkanResourceAt(d, slot);
    for (uint32_t i = 0; i < r.attachments.count; ++i)
        d->vk.DestroyImageView(d->device, r.attachments.data[i].view, nullptr);
    if (r.storage != 0) {
        d->vk.DestroyImageView(d->device, vulkanResourceAt(d, r.storage).view, nullptr);
        releaseSlot(d, r.storage);
    }
    if (r.view != VK_NULL_HANDLE)
        d->vk.DestroyImageView(d->device, r.view, nullptr);
    if (r.structure != VK_NULL_HANDLE)
        d->vk.DestroyAccelerationStructureKHR(d->device, r.structure, nullptr);
    if (r.kind == VulkanSlotKind_Buffer && !r.wrapped) {
        d->vk.DestroyBuffer(d->device, r.buffer, nullptr);
        vulkanMemoryFree(d, r.memory);
    }
    if (r.kind == VulkanSlotKind_Buffer && r.release != nullptr)
        r.release(r.releaseContext);
    if (r.held != nullptr)
        releaseImage(d, r.held);
    releaseSlot(d, slot);
}

// The staging's functions, with the device's mutex held.
bool stagingMake(void* context, uint64_t size, GpuSharedStagingBlock* out) {
    VulkanDevice* d = static_cast<VulkanDevice*>(context);
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VulkanStagingPage created{};
    if (!vulkanCheck(d, d->vk.CreateBuffer(d->device, &info, nullptr, &created.buffer)))
        return false;
    VkMemoryPropertyFlags mapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!vulkanMemoryBindBuffer(d, created.buffer, mapped, 0, VulkanMemoryPlace_Alone, &created.memory)) {
        d->vk.DestroyBuffer(d->device, created.buffer, nullptr);
        return false;
    }
    uint32_t index = UINT32_MAX;
    for (uint32_t i = 0; i < d->pages.count && index == UINT32_MAX; ++i) {
        if (d->pages.data[i].buffer == VK_NULL_HANDLE)
            index = i;
    }
    if (index == UINT32_MAX) {
        index = d->pages.count;
        d->pages.push(created);
    } else {
        d->pages.data[index] = created;
    }
    *out = GpuSharedStagingBlock{created.memory.mapped, size, index};
    return true;
}

void stagingFree(void* context, const GpuSharedStagingBlock& block) {
    VulkanDevice* d = static_cast<VulkanDevice*>(context);
    VulkanStagingPage& page = d->pages.data[block.id];
    d->vk.DestroyBuffer(d->device, page.buffer, nullptr);
    vulkanMemoryFree(d, page.memory);
    page = VulkanStagingPage{};
}

void stagingSubmit(void* context) {
    vulkanUploadsSubmit(static_cast<VulkanDevice*>(context));
}

// Returns staging memory for `size` bytes of an upload, at `*offset` in the staging's open block, or null if no memory
// is left. Called with the device's mutex held.
uint8_t* PR_NULLABLE stage(VulkanDevice* d, uint64_t size, uint64_t* offset) {
    if (!gpuSharedStage(&d->staging, size, kUploadAlignment, offset))
        return nullptr;
    return d->staging.open.mapped + *offset;
}

VkImageViewType viewTypeOf(PrGpuTextureKind kind) {
    switch (kind) {
        case PrGpuTextureKind_2dArray:
            return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        case PrGpuTextureKind_Cube:
            return VK_IMAGE_VIEW_TYPE_CUBE;
        case PrGpuTextureKind_CubeArray:
            return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        case PrGpuTextureKind_3d:
            return VK_IMAGE_VIEW_TYPE_3D;
        default:
            return VK_IMAGE_VIEW_TYPE_2D;
    }
}

// Returns where a view of `format` places its channels when a shader samples it.
VkComponentMapping componentsOf(PrGpuFormat format) {
    constexpr VkComponentSwizzle kZero = VK_COMPONENT_SWIZZLE_ZERO;
    constexpr VkComponentSwizzle kOne = VK_COMPONENT_SWIZZLE_ONE;
    constexpr VkComponentSwizzle kRed = VK_COMPONENT_SWIZZLE_R;
    switch (prGpuFormatSwizzle(format)) {
        case PrGpuSwizzle_Alpha: return VkComponentMapping{kZero, kZero, kZero, kRed};
        case PrGpuSwizzle_Luminance: return VkComponentMapping{kRed, kRed, kRed, kOne};
        case PrGpuSwizzle_Intensity: return VkComponentMapping{kRed, kRed, kRed, kRed};
        case PrGpuSwizzle_Mask: return VkComponentMapping{kOne, kOne, kOne, kRed};
        case PrGpuSwizzle_LuminanceAlpha: return VkComponentMapping{kRed, kRed, kRed, VK_COMPONENT_SWIZZLE_G};
        default: return VkComponentMapping{};
    }
}

// Creates a view of `format` of the aspects `aspect` of an image: the color of most images, the depth of an image with
// depth, and a plane of a planar image. The view is used for `usage` alone, rather than for every usage of the image,
// some of which its format may not support, as a plane's format does not support an adopted picture's video decoding.
VkResult createView(VulkanDevice* d, VkImage image, PrGpuFormat format, VkImageAspectFlags aspect,
        VkImageViewType type, uint32_t firstLevel, uint32_t levels, uint32_t firstLayer, uint32_t layers,
        VkImageUsageFlags usage, VkImageView* out) {
    VkImageViewUsageCreateInfo viewUsage{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = usage};
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.pNext = &viewUsage;
    info.image = image;
    info.viewType = type;
    info.format = vulkanFormat(format);
    info.components = componentsOf(format);
    // A view that shaders read takes the depth of a format with depth and stencil.
    if ((aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0)
        info.subresourceRange.aspectMask = VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT);
    else
        info.subresourceRange.aspectMask = aspect;
    info.subresourceRange.baseMipLevel = firstLevel;
    info.subresourceRange.levelCount = levels;
    info.subresourceRange.baseArrayLayer = firstLayer;
    info.subresourceRange.layerCount = layers;
    return d->vk.CreateImageView(d->device, &info, nullptr, out);
}

// Makes the textures of the planes of the planar texture at `slot`: for each, a slot that holds a reference to the
// image, with a view of its plane in the plane's format. The planes go with the texture, also when this fails. Called
// with the device's mutex held.
PrStatus describePlanes(VulkanDevice* d, uint32_t slot) {
    PrGpuTextureDesc desc = vulkanResourceAt(d, slot).textureDesc;
    for (uint32_t plane = 0; plane < prGpuFormatPlaneCount(desc.format); ++plane) {
        uint32_t view = vulkanSlotTake(d);
        if (view == 0)
            return PrStatus_Limit;
        VulkanResource& parent = vulkanResourceAt(d, slot);
        parent.planes[plane] = view;
        ++parent.held->references;
        PrUVec2 shift = prGpuFormatPlaneShift(desc.format, plane);
        PrUVec2 extent{
            (desc.extent.width + (1u << shift.x) - 1) >> shift.x,
            (desc.extent.height + (1u << shift.y) - 1) >> shift.y,
        };
        VulkanResource& r = vulkanResourceAt(d, view);
        r.kind = VulkanSlotKind_Texture;
        r.held = parent.held;
        r.image = parent.image;
        r.aspect = VkImageAspectFlags(VK_IMAGE_ASPECT_PLANE_0_BIT << plane);
        r.textureDesc = prGpuTextureDesc2d(prGpuFormatPlane(desc.format, plane), extent, PrGpuTextureUsageFlag_Sampled);
        if (!vulkanCheck(d, createView(d, r.image, r.textureDesc.format, r.aspect, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1,
                VK_IMAGE_USAGE_SAMPLED_BIT, &r.view)))
            return PrStatus_Limit;
        writeImage(d, view, r.view, false, r.held->shared);
    }
    return PrStatus_Ok;
}

// Writes a texture's views and descriptors into its slots, or for a planar texture, makes the textures of its planes,
// which have them. Returns Limit if no slot is left for its storage image or its planes. Called with the device's mutex
// held.
PrStatus describeTexture(VulkanDevice* d, uint32_t slot) {
    VulkanResource& r = vulkanResourceAt(d, slot);
    const PrGpuTextureDesc& desc = r.textureDesc;
    if (prGpuFormatFamily(desc.format) == PrGpuFormatFamily_Planar)
        return describePlanes(d, slot);
    uint32_t layers = desc.kind == PrGpuTextureKind_3d ? 1 : desc.extent.depth;
    if ((desc.usage & PrGpuTextureUsageFlag_Sampled) != 0) {
        if (!vulkanCheck(d, createView(d, r.image, desc.format, r.aspect, viewTypeOf(desc.kind), r.firstLevel,
                desc.levels, r.firstLayer, layers, VK_IMAGE_USAGE_SAMPLED_BIT, &r.view)))
            return PrStatus_Limit;
        writeImage(d, slot, r.view, false, r.held->shared);
    }
    if ((desc.usage & PrGpuTextureUsageFlag_Storage) != 0) {
        uint32_t storage = vulkanSlotTake(d);
        if (storage == 0)
            return PrStatus_Limit;
        VulkanResource& s = vulkanResourceAt(d, storage);
        s.kind = VulkanSlotKind_StorageView;
        s.owner = slot;
        VkImageViewType type;
        if (desc.kind == PrGpuTextureKind_Cube || desc.kind == PrGpuTextureKind_CubeArray)
            type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        else
            type = viewTypeOf(desc.kind);
        VkResult result = createView(d, r.image, desc.format, r.aspect, type, r.firstLevel, 1, r.firstLayer, layers,
            VK_IMAGE_USAGE_STORAGE_BIT, &s.view);
        if (!vulkanCheck(d, result)) {
            releaseSlot(d, storage);
            return PrStatus_Limit;
        }
        vulkanResourceAt(d, slot).storage = storage;
        writeImage(d, storage, s.view, true, false);
    }
    return PrStatus_Ok;
}

// Returns the usage flags of an image. Every image may be copied from and into, because a draw that reads its target
// may copy it. Every image is also sampled, because every texture begins in the accesses of shader reads. Vulkan allows
// a color image in their layout only if it is sampled or an input attachment. A render target is also an input
// attachment, because a pipeline that reads its target reads it as one on a device with local read.
VkImageUsageFlags imageUsageOf(PrGpuTextureUsageFlags usage) {
    VkImageUsageFlags flags =
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((usage & PrGpuTextureUsageFlag_Storage) != 0)
        flags |= VK_IMAGE_USAGE_STORAGE_BIT;
    if ((usage & PrGpuTextureUsageFlag_RenderTarget) != 0)
        flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    if ((usage & PrGpuTextureUsageFlag_DepthStencil) != 0)
        flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return flags;
}

// ---------------------------------------------------------------------------------------------------------------------
// Buffers

PrStatus bufferCreate(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* out) {
    VulkanDevice* d = vulkanDevice(device);
    // Every buffer is read through its handle, and may be copied from and into.
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = alignUp(desc->size, uint64_t(16));
    info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if ((desc->usage & PrGpuBufferUsageFlag_Index) != 0)
        info.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if ((desc->usage & PrGpuBufferUsageFlag_Vertex) != 0)
        info.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if ((desc->usage & PrGpuBufferUsageFlag_Indirect) != 0)
        info.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    info.usage |= vulkanAddressUsage(d);
    bool structure = (desc->usage & PrGpuBufferUsageFlag_AccelerationStructure) != 0;
    if (structure)
        info.usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (!vulkanCheck(d, d->vk.CreateBuffer(d->device, &info, nullptr, &buffer)))
        return PrStatus_Limit;
    VkMemoryPropertyFlags required = 0;
    VkMemoryPropertyFlags preferred = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (desc->memory == PrGpuMemory_Upload)
        required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (desc->memory == PrGpuMemory_Readback) {
        required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        preferred = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    }
    VulkanMemory memory{};
    if (!vulkanMemoryBindBuffer(d, buffer, required, preferred, VulkanMemoryPlace_Pool, &memory)) {
        d->vk.DestroyBuffer(d->device, buffer, nullptr);
        return PrStatus_Limit;
    }
    if (memory.mapped != nullptr)
        prMemZero(memory.mapped, size_t(info.size));
    vulkanName(d, VK_OBJECT_TYPE_BUFFER, uint64_t(buffer), desc->name);
    VkAccelerationStructureKHR held = VK_NULL_HANDLE;
    if (structure) {
        VkAccelerationStructureCreateInfoKHR create{};
        create.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create.buffer = buffer;
        create.size = info.size;
        create.type = VK_ACCELERATION_STRUCTURE_TYPE_GENERIC_KHR;
        if (!vulkanCheck(d, d->vk.CreateAccelerationStructureKHR(d->device, &create, nullptr, &held))) {
            d->vk.DestroyBuffer(d->device, buffer, nullptr);
            vulkanMemoryFree(d, memory);
            return PrStatus_Limit;
        }
    }

    prMutexLock(&d->mutex);
    uint32_t slot = vulkanSlotTake(d);
    if (slot == 0) {
        prMutexUnlock(&d->mutex);
        if (held != VK_NULL_HANDLE)
            d->vk.DestroyAccelerationStructureKHR(d->device, held, nullptr);
        d->vk.DestroyBuffer(d->device, buffer, nullptr);
        vulkanMemoryFree(d, memory);
        return PrStatus_Limit;
    }
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.kind = VulkanSlotKind_Buffer;
    r.buffer = buffer;
    r.memory = memory;
    r.bufferDesc = *desc;
    r.bufferDesc.name = PrStringView{};
    r.structure = held;
    if (structure) {
        VkAccelerationStructureDeviceAddressInfoKHR address{};
        address.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        address.accelerationStructure = held;
        // Shaders read a structure by its address (prGpuAccelerationStructureHandle), so its slot has no descriptor.
        r.structureAddress = d->vk.GetAccelerationStructureDeviceAddressKHR(d->device, &address);
    } else {
        vulkanSlotWriteBuffer(d, slot, buffer);
    }
    // Device memory is zeroed by the next command buffer, ahead of the uploads to it. A structure's is written whole by
    // its build.
    if (memory.mapped == nullptr && !structure) {
        VulkanUpload fill{};
        fill.kind = VulkanUploadKind_Fill;
        fill.target = slot;
        d->uploads.push(fill);
    }
    prMutexUnlock(&d->mutex);
    *out = PrGpuBuffer{slot};
    return PrStatus_Ok;
}

void bufferRetain(PrGpuDevice* device, PrGpuBuffer buffer) {
    vulkanDevice(device)->resources.retain(buffer.id);
}

void bufferRelease(PrGpuDevice* device, PrGpuBuffer buffer) {
    if (!vulkanDevice(device)->resources.release(buffer.id))
        return;
    VulkanDevice* d = vulkanDevice(device);
    prMutexLock(&d->mutex);
    PR_ASSERT(vulkanResourceAt(d, buffer.id).kind == VulkanSlotKind_Buffer);
    vulkanRetire(d, VulkanRetired{VulkanRetireKind_Slot, buffer.id, 0});
    vulkanRetireDone(d);
    prMutexUnlock(&d->mutex);
}

PrGpuBufferDesc bufferDesc(const PrGpuDevice* device, PrGpuBuffer buffer) {
    return vulkanResourceAt(vulkanDevice(device), buffer.id).bufferDesc;
}

// Shaders read and write a buffer through the same storage buffer.
uint32_t bufferStorageHandle(const PrGpuDevice*, PrGpuBuffer buffer) {
    return buffer.id;
}

void* bufferMap(const PrGpuDevice* device, PrGpuBuffer buffer) {
    const VulkanResource& r = vulkanResourceAt(vulkanDevice(device), buffer.id);
    PR_ASSERT(r.memory.mapped != nullptr);
    return r.memory.mapped;
}

void bufferUpload(PrGpuDevice* device, PrGpuBuffer buffer, uint64_t offset, const void* data, uint64_t size) {
    VulkanDevice* d = vulkanDevice(device);
    prMutexLock(&d->mutex);
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    while (size != 0) {
        uint64_t n = size < kGpuSharedStagingBlockBytes ? size : kGpuSharedStagingBlockBytes;
        uint64_t at = 0;
        uint8_t* staging = stage(d, n, &at);
        if (staging == nullptr)
            break;
        prMemCopy(staging, bytes, size_t(n));
        VulkanUpload upload{};
        upload.offset = at;
        upload.target = buffer.id;
        upload.targetOffset = offset;
        upload.size = n;
        d->uploads.push(upload);
        bytes += n;
        offset += n;
        size -= n;
    }
    prMutexUnlock(&d->mutex);
}

// ---------------------------------------------------------------------------------------------------------------------
// Textures

PrStatus textureCreate(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out) {
    VulkanDevice* d = vulkanDevice(device);
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = desc->kind == PrGpuTextureKind_3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = vulkanFormat(desc->format);
    if (info.format == VK_FORMAT_UNDEFINED)
        return PrStatus_NotSupported;
    info.extent = VkExtent3D{
        desc->extent.width, desc->extent.height,
        desc->kind == PrGpuTextureKind_3d ? desc->extent.depth : 1,
    };
    info.mipLevels = desc->levels;
    info.arrayLayers = desc->kind == PrGpuTextureKind_3d ? 1 : desc->extent.depth;
    info.samples = VkSampleCountFlagBits(desc->samples);
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (desc->kind == PrGpuTextureKind_Cube || desc->kind == PrGpuTextureKind_CubeArray)
        info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    info.usage = imageUsageOf(desc->usage);
    // A texture viewed through both sRGB forms lists both formats, so that a driver keeps what compression it can for
    // them.
    VkFormat forms[2] = {vulkanFormat(prGpuFormatPlain(desc->format)), vulkanFormat(prGpuFormatSrgb(desc->format))};
    VkImageFormatListCreateInfo formats{};
    if ((desc->usage & PrGpuTextureUsageFlag_SrgbViews) != 0) {
        formats.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        formats.viewFormatCount = 2;
        formats.pViewFormats = forms;
        info.pNext = &formats;
        info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    // A planar image is viewed through its planes, each in the format of its plane, whose usage the planar format may
    // lack.
    if (prGpuFormatFamily(desc->format) == PrGpuFormatFamily_Planar)
        info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    VkImage image = VK_NULL_HANDLE;
    if (!vulkanCheck(d, d->vk.CreateImage(d->device, &info, nullptr, &image)))
        return PrStatus_Limit;
    VulkanMemory memory{};
    if (!vulkanMemoryBindImage(d, image, &memory)) {
        d->vk.DestroyImage(d->device, image, nullptr);
        return PrStatus_Limit;
    }
    vulkanName(d, VK_OBJECT_TYPE_IMAGE, uint64_t(image), desc->name);

    VulkanImage* held = alloc<VulkanImage>();
    *held = VulkanImage{image, memory, 1, true};
    prMutexLock(&d->mutex);
    uint32_t slot = vulkanSlotTake(d);
    if (slot == 0) {
        releaseImage(d, held);
        prMutexUnlock(&d->mutex);
        return PrStatus_Limit;
    }
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.kind = VulkanSlotKind_Texture;
    r.held = held;
    r.image = image;
    r.aspect = vulkanAspect(desc->format);
    r.textureDesc = *desc;
    r.textureDesc.name = PrStringView{};
    PrStatus status = describeTexture(d, slot);
    if (status == PrStatus_Ok) {
        // The next command buffer moves the texture into the layout of the accesses that it begins in.
        VulkanUpload initialize{};
        initialize.kind = VulkanUploadKind_Initialize;
        initialize.target = slot;
        d->uploads.push(initialize);
    } else {
        freeSlot(d, slot);
    }
    prMutexUnlock(&d->mutex);
    *out = PrGpuTexture{status == PrStatus_Ok ? slot : 0};
    return status;
}

PrStatus textureCreateView(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureViewDesc* viewDesc,
        PrGpuTexture* out) {
    VulkanDevice* d = vulkanDevice(device);
    PrGpuSubresources subresources = viewDesc->subresources;
    prMutexLock(&d->mutex);
    const VulkanResource& parent = vulkanResourceAt(d, texture.id);
    PR_ASSERT(parent.kind == VulkanSlotKind_Texture);
    PrGpuTextureDesc desc = parent.textureDesc;
    uint8_t levels = subresources.levels != 0 ? subresources.levels : uint8_t(desc.levels - subresources.firstLevel);
    uint32_t layerCount = desc.kind == PrGpuTextureKind_3d ? 1 : desc.extent.depth;
    uint16_t layers = subresources.layers != 0 ? subresources.layers : uint16_t(layerCount - subresources.firstLayer);
    VulkanImage* held = parent.held;
    VkImage image = parent.image;
    VkImageAspectFlags aspect = parent.aspect;
    uint8_t firstLevel = uint8_t(parent.firstLevel + subresources.firstLevel);
    uint16_t firstLayer = desc.kind == PrGpuTextureKind_3d ? 0 : uint16_t(parent.firstLayer + subresources.firstLayer);
    uint32_t slot = vulkanSlotTake(d);
    if (slot == 0) {
        prMutexUnlock(&d->mutex);
        return PrStatus_Limit;
    }
    uint32_t width = desc.extent.width >> subresources.firstLevel;
    uint32_t height = desc.extent.height >> subresources.firstLevel;
    desc.kind = viewDesc->kind;
    desc.format = viewDesc->format;
    desc.levels = levels;
    desc.extent.width = width != 0 ? width : 1;
    desc.extent.height = height != 0 ? height : 1;
    if (desc.kind != PrGpuTextureKind_3d)
        desc.extent.depth = layers;
    ++held->references;
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.kind = VulkanSlotKind_Texture;
    r.held = held;
    r.image = image;
    r.aspect = aspect;
    r.textureDesc = desc;
    r.firstLevel = firstLevel;
    r.firstLayer = firstLayer;
    PrStatus status = describeTexture(d, slot);
    if (status != PrStatus_Ok)
        freeSlot(d, slot);
    prMutexUnlock(&d->mutex);
    *out = PrGpuTexture{status == PrStatus_Ok ? slot : 0};
    return status;
}

void textureRetain(PrGpuDevice* device, PrGpuTexture texture) {
    vulkanDevice(device)->resources.retain(texture.id);
}

void textureRelease(PrGpuDevice* device, PrGpuTexture texture) {
    if (!vulkanDevice(device)->resources.release(texture.id))
        return;
    VulkanDevice* d = vulkanDevice(device);
    prMutexLock(&d->mutex);
    PR_ASSERT(vulkanResourceAt(d, texture.id).kind == VulkanSlotKind_Texture);
    vulkanRetire(d, VulkanRetired{VulkanRetireKind_Slot, texture.id, 0});
    vulkanRetireDone(d);
    prMutexUnlock(&d->mutex);
}

PrGpuTextureDesc textureDesc(const PrGpuDevice* device, PrGpuTexture texture) {
    return vulkanResourceAt(vulkanDevice(device), texture.id).textureDesc;
}

// Shaders write a texture through its storage image, in a slot of its own. A texture's native object is its VkImage.
bool textureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeTextureKind, PrGpuNativeTexture* out) {
    out->vulkan = reinterpret_cast<uint64_t>(vulkanResourceAt(vulkanDevice(device), texture.id).image);
    return true;
}

// Makes an image of `desc` over the memory of the Direct3D texture that the NT handle `handle` shares, into `out`.
// Returns NotSupported if the device cannot import the texture's memory.
PrStatus importShared(VulkanDevice* d, void* handle, const PrGpuTextureDesc* desc, VulkanImage* out) {
    VkExternalMemoryImageCreateInfo external{
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
    };
    VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &external,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = vulkanFormat(desc->format),
        .extent = VkExtent3D{desc->extent.width, desc->extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = imageUsageOf(desc->usage),
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    // A planar image is viewed through its planes, as a planar texture that the device makes is.
    if (prGpuFormatFamily(desc->format) == PrGpuFormatFamily_Planar)
        info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    // The image's format and usage import the texture's memory only where the adapter says so.
    VkPhysicalDeviceExternalImageFormatInfo externalInfo{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
    };
    VkPhysicalDeviceImageFormatInfo2 formatInfo{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .pNext = &externalInfo,
        .format = info.format,
        .type = info.imageType,
        .tiling = info.tiling,
        .usage = info.usage,
        .flags = info.flags,
    };
    VkExternalImageFormatProperties externalProperties{.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 properties{
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
        .pNext = &externalProperties,
    };
    VkResult supported = d->vk.GetPhysicalDeviceImageFormatProperties2(d->physical, &formatInfo, &properties);
    if (supported != VK_SUCCESS || (externalProperties.externalMemoryProperties.externalMemoryFeatures &
            VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) == 0)
        return PrStatus_NotSupported;
    VkImage image = VK_NULL_HANDLE;
    if (!vulkanCheck(d, d->vk.CreateImage(d->device, &info, nullptr, &image)))
        return PrStatus_NotSupported;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (!vulkanCheck(d, vulkanSharedMemoryImport(d, handle, image, &memory))) {
        d->vk.DestroyImage(d->device, image, nullptr);
        return PrStatus_NotSupported;
    }
    *out = VulkanImage{
        .image = image,
        .memory = VulkanMemory{.memory = memory, .source = VulkanMemorySource_Imported},
        .owned = true,
        .shared = true,
    };
    return PrStatus_Ok;
}

// Adopts an application's VkImage without taking ownership, or imports a texture that Direct3D shares, and creates its
// own views of it: of its planes, for an image of a planar format. A shared texture is acquired from the external queue
// family by the next command buffer.
PrStatus textureAdopt(PrGpuDevice* device, const PrGpuNativeTexture* native, const PrGpuTextureDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out) {
    VulkanDevice* d = vulkanDevice(device);
    *out = PrGpuTexture{};
    bool shared = native->kind == PrGpuNativeTextureKind_Win32Handle;
    bool planar = prGpuFormatFamily(desc->format) == PrGpuFormatFamily_Planar;
    if (shared && planar && !d->importsSharedPlanar)
        return PrStatus_NotSupported;
    if ((planar || shared) && (desc->kind != PrGpuTextureKind_2d || desc->levels != 1 || desc->samples != 1 ||
            (desc->usage & ~PrGpuTextureUsageFlag_Sampled) != 0 ||
            !prGpuDeviceSupportsFormat(device, desc->format, desc->usage)))
        return PrStatus_NotSupported;
    VulkanImage image{.image = reinterpret_cast<VkImage>(native->vulkan)};
    if (shared) {
        PrStatus status = importShared(d, native->win32Handle, desc, &image);
        if (status != PrStatus_Ok)
            return status;
    }
    image.release = release;
    image.releaseContext = context;
    prMutexLock(&d->mutex);
    uint32_t slot = vulkanTextureAdd(d, image, desc);
    if (slot != 0 && shared) {
        VulkanUpload acquire{};
        acquire.kind = VulkanUploadKind_Acquire;
        acquire.target = slot;
        d->uploads.push(acquire);
    }
    prMutexUnlock(&d->mutex);
    *out = PrGpuTexture{slot};
    return slot != 0 ? PrStatus_Ok : PrStatus_Limit;
}

// A planar texture's plane is the slot of the texture over it.
PrGpuTexture texturePlane(const PrGpuDevice* device, PrGpuTexture texture, uint32_t plane) {
    return PrGpuTexture{vulkanResourceAt(vulkanDevice(device), texture.id).planes[plane]};
}

// A buffer's native object is its VkBuffer.
bool bufferNative(PrGpuDevice* device, PrGpuBuffer buffer, PrGpuNativeBufferKind, PrGpuNativeBuffer* out) {
    out->vulkan = reinterpret_cast<uint64_t>(vulkanResourceAt(vulkanDevice(device), buffer.id).buffer);
    return true;
}

// Adopts an application's VkBuffer without taking ownership.
PrStatus bufferAdopt(PrGpuDevice* device, const PrGpuNativeBuffer* native, const PrGpuBufferDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuBuffer* out) {
    VulkanDevice* d = vulkanDevice(device);
    VkBuffer buffer = reinterpret_cast<VkBuffer>(native->vulkan);
    prMutexLock(&d->mutex);
    uint32_t slot = vulkanSlotTake(d);
    if (slot == 0) {
        prMutexUnlock(&d->mutex);
        *out = PrGpuBuffer{0};
        return PrStatus_Limit;
    }
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.kind = VulkanSlotKind_Buffer;
    r.wrapped = true;
    r.buffer = buffer;
    r.bufferDesc = *desc;
    r.bufferDesc.name = PrStringView{};
    r.release = release;
    r.releaseContext = context;
    vulkanSlotWriteBuffer(d, slot, buffer);
    prMutexUnlock(&d->mutex);
    *out = PrGpuBuffer{slot};
    return PrStatus_Ok;
}

uint32_t textureStorageHandle(const PrGpuDevice* device, PrGpuTexture texture) {
    const VulkanResource& r = vulkanResourceAt(vulkanDevice(device), texture.id);
    PR_ASSERT(r.storage != 0);
    return r.storage;
}

void textureUpload(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region, const void* data,
        uint32_t rowBytes, uint32_t layerBytes) {
    VulkanDevice* d = vulkanDevice(device);
    const VulkanResource& r = vulkanResourceAt(d, texture.id);
    // A region of a planar texture is in the texture over its plane.
    if (prGpuFormatFamily(r.textureDesc.format) == PrGpuFormatFamily_Planar) {
        PrGpuTextureRegion inPlane = *region;
        inPlane.plane = 0;
        textureUpload(device, PrGpuTexture{r.planes[region->plane]}, &inPlane, data, rowBytes, layerBytes);
        return;
    }
    PrGpuFormatBlock block = prGpuFormatBlock(r.textureDesc.format);
    uint32_t blockRows = (region->extent.height + block.height - 1) / block.height;
    uint32_t blockColumns = (region->extent.width + block.width - 1) / block.width;
    uint32_t packedRow = blockColumns * block.bytes;
    PR_ASSERT(rowBytes >= packedRow);
    uint32_t images = region->extent.depth;
    uint64_t imageBytes = uint64_t(packedRow) * blockRows;
    prMutexLock(&d->mutex);
    // Staging holds the texels with rows packed, so that the caller's rows may lie any distance apart: a copy from a
    // buffer counts the distance in texels.
    uint64_t at = 0;
    uint8_t* staging = stage(d, imageBytes * images, &at);
    if (staging != nullptr) {
        const uint8_t* from = static_cast<const uint8_t*>(data);
        for (uint32_t image = 0; image < images; ++image) {
            for (uint32_t y = 0; y < blockRows; ++y) {
                prMemCopy(staging + image * imageBytes + uint64_t(y) * packedRow,
                    from + uint64_t(image) * layerBytes + uint64_t(y) * rowBytes, packedRow);
            }
        }
        VulkanUpload upload{};
        upload.offset = at;
        upload.target = texture.id;
        upload.region = *region;
        d->uploads.push(upload);
    }
    prMutexUnlock(&d->mutex);
}

// ---------------------------------------------------------------------------------------------------------------------
// Samplers

VkFilter filterOf(PrGpuFilter filter) {
    return filter == PrGpuFilter_Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

VkSamplerAddressMode addressOf(PrGpuAddress address) {
    switch (address) {
        case PrGpuAddress_Repeat:
            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case PrGpuAddress_Mirror:
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case PrGpuAddress_Border:
            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default:
            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

// PrGpuCompare's values are VkCompareOp's.
PrStatus samplerCreate(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out) {
    VulkanDevice* d = vulkanDevice(device);
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = filterOf(desc->magnify);
    info.minFilter = filterOf(desc->minify);
    info.mipmapMode = desc->mip == PrGpuFilter_Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = addressOf(desc->address[0]);
    info.addressModeV = addressOf(desc->address[1]);
    info.addressModeW = addressOf(desc->address[2]);
    info.mipLodBias = desc->lodBias;
    info.anisotropyEnable = desc->maxAnisotropy > 1;
    info.maxAnisotropy = float(desc->maxAnisotropy > 1 ? desc->maxAnisotropy : 1);
    info.compareEnable = desc->compare != PrGpuCompare_Never;
    info.compareOp = VkCompareOp(desc->compare);
    info.minLod = desc->minLod;
    info.maxLod = desc->maxLod;
    info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    prMutexLock(&d->mutex);
    const uint32_t slot = d->samplers.take();
    if (slot == 0) {
        prMutexUnlock(&d->mutex);
        return PrStatus_Limit;
    }
    VulkanSampler sampler{};
    if (!vulkanCheck(d, d->vk.CreateSampler(d->device, &info, nullptr, &sampler.sampler))) {
        d->samplers.free(slot);
        prMutexUnlock(&d->mutex);
        return PrStatus_Limit;
    }
    d->samplers[slot] = sampler;
    writeSampler(d, slot, sampler.sampler);
    prMutexUnlock(&d->mutex);
    *out = PrGpuSampler{slot};
    return PrStatus_Ok;
}

bool supportsFormat(const PrGpuDevice* device, PrGpuFormat format, PrGpuTextureUsageFlags usage) {
    const VulkanDevice* d = vulkanDevice(device);
    if (vulkanFormat(format) == VK_FORMAT_UNDEFINED)
        return false;
    // A compressed or planar texture is only sampled.
    bool sampledOnly = prGpuFormatIsCompressed(format) || prGpuFormatFamily(format) == PrGpuFormatFamily_Planar;
    if (sampledOnly && (usage & ~PrGpuTextureUsageFlag_Sampled))
        return false;
    bool depth = prGpuFormatIsDepthStencil(format);
    if ((usage & PrGpuTextureUsageFlag_DepthStencil) && !depth)
        return false;
    if ((usage & (PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Storage)) && depth)
        return false;
    VkFormatProperties properties;
    d->vk.GetPhysicalDeviceFormatProperties(d->physical, vulkanFormat(format), &properties);
    VkFormatFeatureFlags features = properties.optimalTilingFeatures;
    VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if ((usage & PrGpuTextureUsageFlag_Sampled) != 0)
        needed |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((usage & PrGpuTextureUsageFlag_Storage) != 0)
        needed |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    if ((usage & PrGpuTextureUsageFlag_RenderTarget) != 0)
        needed |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if ((usage & PrGpuTextureUsageFlag_DepthStencil) != 0)
        needed |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return (features & needed) == needed;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Shared

bool vulkanCheck(VulkanDevice* d, VkResult result) {
    if (result == VK_ERROR_DEVICE_LOST)
        d->lost.store(true);
    return result == VK_SUCCESS;
}

void vulkanName(VulkanDevice* d, VkObjectType type, uint64_t handle, PrStringView name) {
    if (name.size == 0 || d->vk.SetDebugUtilsObjectNameEXT == nullptr || d->messenger == VK_NULL_HANDLE)
        return;
    char text[128];
    size_t size = name.size < sizeof(text) - 1 ? name.size : sizeof(text) - 1;
    prMemCopy(text, name.data, size);
    text[size] = '\0';
    VkDebugUtilsObjectNameInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
    info.objectType = type;
    info.objectHandle = handle;
    info.pObjectName = text;
    d->vk.SetDebugUtilsObjectNameEXT(d->device, &info);
}

VkFormat vulkanFormat(PrGpuFormat format) {
    switch (prGpuFormatStored(format)) {
        case PrGpuFormat_Gbr8Biplanar420:
            return VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        case PrGpuFormat_Gbr10Biplanar420:
            return VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16;
        case PrGpuFormat_Gbr16Biplanar420:
            return VK_FORMAT_G16_B16R16_2PLANE_420_UNORM;
        case PrGpuFormat_Gbr8Triplanar420:
            return VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM;
        case PrGpuFormat_R8:
            return VK_FORMAT_R8_UNORM;
        case PrGpuFormat_Rg8:
            return VK_FORMAT_R8G8_UNORM;
        case PrGpuFormat_R16:
            return VK_FORMAT_R16_UNORM;
        case PrGpuFormat_Rg16:
            return VK_FORMAT_R16G16_UNORM;
        case PrGpuFormat_Rgba8:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case PrGpuFormat_Rgba8Srgb:
            return VK_FORMAT_R8G8B8A8_SRGB;
        case PrGpuFormat_Bgra8:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case PrGpuFormat_Bgra8Srgb:
            return VK_FORMAT_B8G8R8A8_SRGB;
        case PrGpuFormat_Rgb10A2:
            return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case PrGpuFormat_Rg11B10F:
            return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case PrGpuFormat_R16F:
            return VK_FORMAT_R16_SFLOAT;
        case PrGpuFormat_Rg16F:
            return VK_FORMAT_R16G16_SFLOAT;
        case PrGpuFormat_Rgba16F:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case PrGpuFormat_R32F:
            return VK_FORMAT_R32_SFLOAT;
        case PrGpuFormat_Rg32F:
            return VK_FORMAT_R32G32_SFLOAT;
        case PrGpuFormat_Rgba32F:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case PrGpuFormat_R8Uint:
            return VK_FORMAT_R8_UINT;
        case PrGpuFormat_R16Uint:
            return VK_FORMAT_R16_UINT;
        case PrGpuFormat_R32Uint:
            return VK_FORMAT_R32_UINT;
        case PrGpuFormat_Rg32Uint:
            return VK_FORMAT_R32G32_UINT;
        case PrGpuFormat_Rgba32Uint:
            return VK_FORMAT_R32G32B32A32_UINT;
        case PrGpuFormat_D16:
            return VK_FORMAT_D16_UNORM;
        case PrGpuFormat_D32F:
            return VK_FORMAT_D32_SFLOAT;
        case PrGpuFormat_D32FS8:
            return VK_FORMAT_D32_SFLOAT_S8_UINT;
        case PrGpuFormat_Bc1:
            return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case PrGpuFormat_Bc1Srgb:
            return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        case PrGpuFormat_Bc2:
            return VK_FORMAT_BC2_UNORM_BLOCK;
        case PrGpuFormat_Bc2Srgb:
            return VK_FORMAT_BC2_SRGB_BLOCK;
        case PrGpuFormat_Bc3:
            return VK_FORMAT_BC3_UNORM_BLOCK;
        case PrGpuFormat_Bc3Srgb:
            return VK_FORMAT_BC3_SRGB_BLOCK;
        case PrGpuFormat_Bc4:
            return VK_FORMAT_BC4_UNORM_BLOCK;
        case PrGpuFormat_Bc4Snorm:
            return VK_FORMAT_BC4_SNORM_BLOCK;
        case PrGpuFormat_Bc5:
            return VK_FORMAT_BC5_UNORM_BLOCK;
        case PrGpuFormat_Bc5Snorm:
            return VK_FORMAT_BC5_SNORM_BLOCK;
        case PrGpuFormat_Bc6HUfloat:
            return VK_FORMAT_BC6H_UFLOAT_BLOCK;
        case PrGpuFormat_Bc6HSfloat:
            return VK_FORMAT_BC6H_SFLOAT_BLOCK;
        case PrGpuFormat_Bc7:
            return VK_FORMAT_BC7_UNORM_BLOCK;
        case PrGpuFormat_Bc7Srgb:
            return VK_FORMAT_BC7_SRGB_BLOCK;
        case PrGpuFormat_Etc2Rgb8:
            return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
        case PrGpuFormat_Etc2Rgb8Srgb:
            return VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK;
        case PrGpuFormat_Etc2Rgb8A1:
            return VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
        case PrGpuFormat_Etc2Rgb8A1Srgb:
            return VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK;
        case PrGpuFormat_Etc2Rgba8:
            return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
        case PrGpuFormat_Etc2Rgba8Srgb:
            return VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
        case PrGpuFormat_EacR11:
            return VK_FORMAT_EAC_R11_UNORM_BLOCK;
        case PrGpuFormat_EacR11Snorm:
            return VK_FORMAT_EAC_R11_SNORM_BLOCK;
        case PrGpuFormat_EacRg11:
            return VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
        case PrGpuFormat_EacRg11Snorm:
            return VK_FORMAT_EAC_R11G11_SNORM_BLOCK;
        case PrGpuFormat_Astc4x4:
            return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        case PrGpuFormat_Astc4x4Srgb:
            return VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
        case PrGpuFormat_Astc4x4Hdr:
            return VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK;
        case PrGpuFormat_Astc5x4:
            return VK_FORMAT_ASTC_5x4_UNORM_BLOCK;
        case PrGpuFormat_Astc5x4Srgb:
            return VK_FORMAT_ASTC_5x4_SRGB_BLOCK;
        case PrGpuFormat_Astc5x4Hdr:
            return VK_FORMAT_ASTC_5x4_SFLOAT_BLOCK;
        case PrGpuFormat_Astc5x5:
            return VK_FORMAT_ASTC_5x5_UNORM_BLOCK;
        case PrGpuFormat_Astc5x5Srgb:
            return VK_FORMAT_ASTC_5x5_SRGB_BLOCK;
        case PrGpuFormat_Astc5x5Hdr:
            return VK_FORMAT_ASTC_5x5_SFLOAT_BLOCK;
        case PrGpuFormat_Astc6x5:
            return VK_FORMAT_ASTC_6x5_UNORM_BLOCK;
        case PrGpuFormat_Astc6x5Srgb:
            return VK_FORMAT_ASTC_6x5_SRGB_BLOCK;
        case PrGpuFormat_Astc6x5Hdr:
            return VK_FORMAT_ASTC_6x5_SFLOAT_BLOCK;
        case PrGpuFormat_Astc6x6:
            return VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
        case PrGpuFormat_Astc6x6Srgb:
            return VK_FORMAT_ASTC_6x6_SRGB_BLOCK;
        case PrGpuFormat_Astc6x6Hdr:
            return VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK;
        case PrGpuFormat_Astc8x5:
            return VK_FORMAT_ASTC_8x5_UNORM_BLOCK;
        case PrGpuFormat_Astc8x5Srgb:
            return VK_FORMAT_ASTC_8x5_SRGB_BLOCK;
        case PrGpuFormat_Astc8x5Hdr:
            return VK_FORMAT_ASTC_8x5_SFLOAT_BLOCK;
        case PrGpuFormat_Astc8x6:
            return VK_FORMAT_ASTC_8x6_UNORM_BLOCK;
        case PrGpuFormat_Astc8x6Srgb:
            return VK_FORMAT_ASTC_8x6_SRGB_BLOCK;
        case PrGpuFormat_Astc8x6Hdr:
            return VK_FORMAT_ASTC_8x6_SFLOAT_BLOCK;
        case PrGpuFormat_Astc8x8:
            return VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
        case PrGpuFormat_Astc8x8Srgb:
            return VK_FORMAT_ASTC_8x8_SRGB_BLOCK;
        case PrGpuFormat_Astc8x8Hdr:
            return VK_FORMAT_ASTC_8x8_SFLOAT_BLOCK;
        case PrGpuFormat_Astc10x5:
            return VK_FORMAT_ASTC_10x5_UNORM_BLOCK;
        case PrGpuFormat_Astc10x5Srgb:
            return VK_FORMAT_ASTC_10x5_SRGB_BLOCK;
        case PrGpuFormat_Astc10x5Hdr:
            return VK_FORMAT_ASTC_10x5_SFLOAT_BLOCK;
        case PrGpuFormat_Astc10x6:
            return VK_FORMAT_ASTC_10x6_UNORM_BLOCK;
        case PrGpuFormat_Astc10x6Srgb:
            return VK_FORMAT_ASTC_10x6_SRGB_BLOCK;
        case PrGpuFormat_Astc10x6Hdr:
            return VK_FORMAT_ASTC_10x6_SFLOAT_BLOCK;
        case PrGpuFormat_Astc10x8:
            return VK_FORMAT_ASTC_10x8_UNORM_BLOCK;
        case PrGpuFormat_Astc10x8Srgb:
            return VK_FORMAT_ASTC_10x8_SRGB_BLOCK;
        case PrGpuFormat_Astc10x8Hdr:
            return VK_FORMAT_ASTC_10x8_SFLOAT_BLOCK;
        case PrGpuFormat_Astc10x10:
            return VK_FORMAT_ASTC_10x10_UNORM_BLOCK;
        case PrGpuFormat_Astc10x10Srgb:
            return VK_FORMAT_ASTC_10x10_SRGB_BLOCK;
        case PrGpuFormat_Astc10x10Hdr:
            return VK_FORMAT_ASTC_10x10_SFLOAT_BLOCK;
        case PrGpuFormat_Astc12x10:
            return VK_FORMAT_ASTC_12x10_UNORM_BLOCK;
        case PrGpuFormat_Astc12x10Srgb:
            return VK_FORMAT_ASTC_12x10_SRGB_BLOCK;
        case PrGpuFormat_Astc12x10Hdr:
            return VK_FORMAT_ASTC_12x10_SFLOAT_BLOCK;
        case PrGpuFormat_Astc12x12:
            return VK_FORMAT_ASTC_12x12_UNORM_BLOCK;
        case PrGpuFormat_Astc12x12Srgb:
            return VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
        case PrGpuFormat_Astc12x12Hdr:
            return VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK;
        default:
            return VK_FORMAT_UNDEFINED;
    }
}

PrGpuFormat vulkanGpuFormat(VkFormat format) {
    for (uint8_t f = 1; f < PrGpuFormat_Count; ++f) {
        if (vulkanFormat(PrGpuFormat(f)) == format)
            return PrGpuFormat(f);
    }
    return PrGpuFormat_None;
}

VkImageAspectFlags vulkanAspect(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_D16:
        case PrGpuFormat_D32F:
            return VK_IMAGE_ASPECT_DEPTH_BIT;
        case PrGpuFormat_D32FS8:
            return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        case PrGpuFormat_Gbr8Biplanar420:
        case PrGpuFormat_Gbr10Biplanar420:
        case PrGpuFormat_Gbr16Biplanar420:
            return VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT;
        case PrGpuFormat_Gbr8Triplanar420:
            return VK_IMAGE_ASPECT_PLANE_0_BIT | VK_IMAGE_ASPECT_PLANE_1_BIT | VK_IMAGE_ASPECT_PLANE_2_BIT;
        default:
            return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

VkImageLayout vulkanLayoutFromAccess(PrGpuAccessFlags access) {
    access &= ~uint32_t(PrGpuAccessFlag_Discard);
    if (access == 0)
        return VK_IMAGE_LAYOUT_UNDEFINED;
    if (access == PrGpuAccessFlag_Present)
        return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    if (access == PrGpuAccessFlag_CopyRead)
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    if (access == PrGpuAccessFlag_CopyWrite)
        return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    constexpr PrGpuAccessFlags attachment = PrGpuAccessFlag_ColorAttachment | PrGpuAccessFlag_DepthStencilRead |
        PrGpuAccessFlag_DepthStencilWrite;
    if ((access & ~attachment) == 0 && (access & (PrGpuAccessFlag_ColorAttachment | PrGpuAccessFlag_DepthStencilWrite)))
        return VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    constexpr PrGpuAccessFlags reads = PrGpuAccessFlag_ShaderRead | PrGpuAccessFlag_DepthStencilRead;
    if ((access & ~reads) == 0)
        return VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
    return VK_IMAGE_LAYOUT_GENERAL;
}

VkImageLayout vulkanImageLayout(PrGpuAccessFlags access, bool presentable) {
    if ((access & ~uint32_t(PrGpuAccessFlag_Discard)) == PrGpuAccessFlag_Present && !presentable)
        return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    return vulkanLayoutFromAccess(access);
}

VkImageLayout vulkanTextureLayout(const VulkanResource& r, PrGpuAccessFlags access) {
    if (r.held->shared)
        return VK_IMAGE_LAYOUT_GENERAL;
    if ((access & PrGpuAccessFlag_Discard) != 0)
        return VK_IMAGE_LAYOUT_UNDEFINED;
    return vulkanImageLayout(access, r.presentable);
}

uint32_t vulkanSlotTake(VulkanDevice* d) {
    return d->resources.take();
}

void vulkanSlotWriteBuffer(VulkanDevice* d, uint32_t slot, VkBuffer buffer) {
    if (d->set == VK_NULL_HANDLE)
        return;
    VkDescriptorBufferInfo info{};
    info.buffer = buffer;
    info.range = VK_WHOLE_SIZE;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = d->set;
    write.dstBinding = VulkanBinding_Resources;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;
    d->vk.UpdateDescriptorSets(d->device, 1, &write, 0, nullptr);
}

void vulkanRetire(VulkanDevice* d, VulkanRetired retired) {
    retired.serial = d->nextSerial;
    d->retired.push(retired);
}

void vulkanRetireDone(VulkanDevice* d) {
    uint64_t oldestOpen = UINT64_MAX;
    for (uint32_t i = 0; i < d->openSerials.count; ++i) {
        if (d->openSerials.data[i] < oldestOpen)
            oldestOpen = d->openSerials.data[i];
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < d->retired.count; ++i) {
        VulkanRetired retired = d->retired.data[i];
        // A slot that uploads still wait to write into is kept for the command buffer that will copy them.
        bool uploading = false;
        for (uint32_t k = 0; k < d->uploads.count && retired.kind == VulkanRetireKind_Slot && !uploading; ++k)
            uploading = d->uploads.data[k].target == retired.index;
        if (oldestOpen < retired.serial || uploading) {
            d->retired.data[kept++] = retired;
            continue;
        }
        if (retired.kind == VulkanRetireKind_Slot) {
            freeSlot(d, retired.index);
        } else {
            VulkanPipeline& pipeline = d->pipelines[retired.index];
            d->vk.DestroyPipeline(d->device, pipeline.pipeline, nullptr);
            prMemZero(&pipeline, sizeof(pipeline));
            d->pipelines.free(retired.index);
        }
    }
    d->retired.count = kept;
}

// Records the batch's uploads in order. Writes to one buffer are ordered by a barrier between them, and writes to
// different buffers run together. Each write to a texture is ordered by the barriers that take it in and out of the
// layout of copies.
void vulkanUploadsRecord(VulkanDevice* d, VulkanCommands* c, VkCommandBuffer buffer) {
    if (d->uploads.count == 0)
        return;
    VkMemoryBarrier2 before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    before.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    before.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    before.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
    before.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &before;
    d->vk.CmdPipelineBarrier2(buffer, &dependency);

    RawArray<uint32_t> written;
    VkMemoryBarrier2 between{};
    between.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    between.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
    between.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    between.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
    between.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    for (uint32_t i = 0; i < d->uploads.count; ++i) {
        const VulkanUpload& upload = d->uploads.data[i];
        const VulkanResource& target = vulkanResourceAt(d, upload.target);
        if (target.kind == VulkanSlotKind_Buffer) {
            if (written.contains(upload.target)) {
                dependency.pMemoryBarriers = &between;
                d->vk.CmdPipelineBarrier2(buffer, &dependency);
                written.clear();
            }
            written.push(upload.target);
            if (upload.kind == VulkanUploadKind_Fill) {
                d->vk.CmdFillBuffer(buffer, target.buffer, 0, VK_WHOLE_SIZE, 0);
            } else {
                VkBufferCopy copy{upload.offset, upload.targetOffset, upload.size};
                d->vk.CmdCopyBuffer(buffer, d->pages.data[d->staging.open.id].buffer, target.buffer, 1, &copy);
            }
            continue;
        }
        VkImageMemoryBarrier2 barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = target.image;
        VkDependencyInfo imageDependency{};
        imageDependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        imageDependency.imageMemoryBarrierCount = 1;
        imageDependency.pImageMemoryBarriers = &barrier;
        if (upload.kind == VulkanUploadKind_Acquire) {
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            barrier.dstQueueFamilyIndex = d->queueFamily;
            barrier.subresourceRange = VkImageSubresourceRange{target.aspect, 0, 1, 0, 1};
            d->vk.CmdPipelineBarrier2(buffer, &imageDependency);
            continue;
        }
        if (upload.kind == VulkanUploadKind_Initialize) {
            barrier.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
            barrier.subresourceRange = VkImageSubresourceRange{
                target.aspect, 0, VK_REMAINING_MIP_LEVELS, 0,
                VK_REMAINING_ARRAY_LAYERS
            };
            d->vk.CmdPipelineBarrier2(buffer, &imageDependency);
            continue;
        }
        const PrGpuTextureRegion& region = upload.region;
        bool is3d = target.textureDesc.kind == PrGpuTextureKind_3d;
        VkImageSubresourceRange range{};
        range.aspectMask = target.aspect;
        range.baseMipLevel = target.firstLevel + region.level;
        range.levelCount = 1;
        range.baseArrayLayer = target.firstLayer + (is3d ? 0 : region.firstLayer);
        range.layerCount = is3d ? 1 : region.extent.depth;
        // The texture keeps its texels outside the region, so it leaves the layout of shader reads with them.
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.subresourceRange = range;
        d->vk.CmdPipelineBarrier2(buffer, &imageDependency);

        VkBufferImageCopy copy{};
        copy.bufferOffset = upload.offset;
        if ((target.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0)
            copy.imageSubresource.aspectMask = VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT);
        else
            copy.imageSubresource.aspectMask = target.aspect;
        copy.imageSubresource.mipLevel = range.baseMipLevel;
        copy.imageSubresource.baseArrayLayer = range.baseArrayLayer;
        copy.imageSubresource.layerCount = range.layerCount;
        copy.imageOffset = VkOffset3D{int32_t(region.x), int32_t(region.y), int32_t(is3d ? region.z : 0)};
        copy.imageExtent = VkExtent3D{region.extent.width, region.extent.height, is3d ? region.extent.depth : 1};
        d->vk.CmdCopyBufferToImage(buffer, d->pages.data[d->staging.open.id].buffer, target.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
        d->vk.CmdPipelineBarrier2(buffer, &imageDependency);
    }
    written.reset();

    VkMemoryBarrier2 after{};
    after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    after.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
    after.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    after.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    after.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    dependency.pMemoryBarriers = &after;
    d->vk.CmdPipelineBarrier2(buffer, &dependency);

    // A target that was destroyed since its upload waits for the command buffer that copies into it.
    for (uint32_t i = 0; i < d->retired.count; ++i) {
        VulkanRetired& retired = d->retired.data[i];
        for (uint32_t k = 0; k < d->uploads.count && retired.kind == VulkanRetireKind_Slot; ++k) {
            if (d->uploads.data[k].target == retired.index && retired.serial <= c->serial)
                retired.serial = c->serial + 1;
        }
    }
    d->uploads.count = 0;
}

VkImageView vulkanAttachmentView(VulkanDevice* d, uint32_t slot, uint8_t level, uint16_t layer, uint8_t layers) {
    prMutexLock(&d->mutex);
    VulkanResource& r = vulkanResourceAt(d, slot);
    for (uint32_t i = 0; i < r.attachments.count; ++i) {
        const VulkanAttachmentView& a = r.attachments.data[i];
        if (a.level == level && a.layer == layer && a.layers == layers) {
            VkImageView view = r.attachments.data[i].view;
            prMutexUnlock(&d->mutex);
            return view;
        }
    }
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = r.image;
    info.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    info.format = vulkanFormat(r.textureDesc.format);
    info.subresourceRange.aspectMask = r.aspect;
    info.subresourceRange.baseMipLevel = r.firstLevel + level;
    info.subresourceRange.levelCount = 1;
    info.subresourceRange.baseArrayLayer = r.firstLayer + layer;
    info.subresourceRange.layerCount = layers;
    VulkanAttachmentView view{level, layer, layers, VK_NULL_HANDLE};
    if (vulkanCheck(d, d->vk.CreateImageView(d->device, &info, nullptr, &view.view)))
        r.attachments.push(view);
    prMutexUnlock(&d->mutex);
    return view.view;
}

uint32_t vulkanTextureAdd(VulkanDevice* d, const VulkanImage& image, const PrGpuTextureDesc* desc) {
    VulkanImage* held = alloc<VulkanImage>();
    *held = image;
    held->references = 1;
    uint32_t slot = vulkanSlotTake(d);
    if (slot == 0) {
        releaseImage(d, held);
        return 0;
    }
    VulkanResource& r = vulkanResourceAt(d, slot);
    r.kind = VulkanSlotKind_Texture;
    r.held = held;
    r.image = image.image;
    r.aspect = vulkanAspect(desc->format);
    r.textureDesc = *desc;
    r.textureDesc.name = PrStringView{};
    if (describeTexture(d, slot) != PrStatus_Ok) {
        freeSlot(d, slot);
        return 0;
    }
    return slot;
}

void vulkanSlotFree(VulkanDevice* d, uint32_t slot) {
    freeSlot(d, slot);
}

void vulkanResourcesReset(VulkanDevice* d) {
    d->openSerials.count = 0;
    vulkanRetireDone(d);
    for (uint32_t slot = d->resources.firstId; slot < d->resources.nextId; ++slot) {
        VulkanSlotKind kind = d->resources[slot].kind;
        if (kind == VulkanSlotKind_Buffer || kind == VulkanSlotKind_Texture)
            freeSlot(d, slot);
    }
    for (uint32_t slot = d->samplers.firstId; slot < d->samplers.nextId; ++slot)
        d->vk.DestroySampler(d->device, d->samplers[slot].sampler, nullptr);
    for (uint32_t id = d->pipelines.firstId; id < d->pipelines.nextId; ++id) {
        if (d->pipelines[id].pipeline != VK_NULL_HANDLE)
            d->vk.DestroyPipeline(d->device, d->pipelines[id].pipeline, nullptr);
    }
    for (uint32_t i = 0; i < d->pages.count; ++i) {
        VulkanStagingPage& page = d->pages.data[i];
        if (page.buffer != VK_NULL_HANDLE) {
            d->vk.DestroyBuffer(d->device, page.buffer, nullptr);
            vulkanMemoryFree(d, page.memory);
        }
    }
    d->samplers.reset();
    gpuSharedStagingReset(&d->staging);
    d->pages.reset();
    d->uploads.reset();
    d->retired.reset();
    d->resources.reset();
    d->pipelines.reset();
}

void vulkanResourceFunctions(VulkanDevice* d) {
    d->staging = GpuSharedStaging{
        .context = d,
        .makeFn = stagingMake,
        .freeFn = stagingFree,
        .submitFn = stagingSubmit,
    };
    d->supportsFormatFn = supportsFormat;
    d->bufferCreateFn = bufferCreate;
    d->bufferRetainFn = bufferRetain;
    d->bufferReleaseFn = bufferRelease;
    d->bufferDescFn = bufferDesc;
    d->bufferStorageHandleFn = bufferStorageHandle;
    d->bufferMapFn = bufferMap;
    d->bufferUploadFn = bufferUpload;
    d->textureCreateFn = textureCreate;
    d->textureCreateViewFn = textureCreateView;
    d->srgbViews = true;
    d->textureRetainFn = textureRetain;
    d->textureReleaseFn = textureRelease;
    d->textureDescFn = textureDesc;
    d->textureStorageHandleFn = textureStorageHandle;
    d->textureNativeFn = textureNative;
    d->textureAdoptFn = textureAdopt;
    d->texturePlaneFn = texturePlane;
    d->bufferNativeFn = bufferNative;
    d->bufferAdoptFn = bufferAdopt;
    d->textureUploadFn = textureUpload;
    d->samplerCreate = samplerCreate;
}

} // namespace pr_impl

// The Vulkan backend's resources and uploads, and the retirement of what the device destroys.

#pragma once

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if `result` is success, and marks the device lost if it says so.
bool vulkanCheck(VulkanDevice* d, VkResult result);

// Names a Vulkan object for debuggers and captures, where the device's instance validates.
void vulkanName(VulkanDevice* d, VkObjectType type, uint64_t handle, PrStringView name);

// Return the Vulkan format of a format, the format of a Vulkan format, or None, and the aspects of its images.
VkFormat vulkanFormat(PrGpuFormat format);
PrGpuFormat vulkanGpuFormat(VkFormat format);
VkImageAspectFlags vulkanAspect(PrGpuFormat format);

// Returns the layout of a texture in `access`.
VkImageLayout vulkanLayoutFromAccess(PrGpuAccessFlags access);

// Returns the layout of a texture in `access`, for an image that is `presentable` or not. Only a swap chain's image may
// be in the layout of a present. Any other image in the accesses of Present, as the texture that a swap chain captures
// a frame into, is in the layout of a copy's source, which the capture's read takes.
VkImageLayout vulkanImageLayout(PrGpuAccessFlags access, bool presentable);

// Returns the layout of the texture or view `r` in `access`, from which a barrier that discards its texels moves it in
// the undefined layout. An image that another API shares stays in the general layout (VulkanImage::shared).
VkImageLayout vulkanTextureLayout(const VulkanResource& r, PrGpuAccessFlags access);

// Returns a free slot of the bindless array, or zero if none is left. Called with the device's mutex held.
uint32_t vulkanSlotTake(VulkanDevice* d);

// Writes a buffer's descriptor, a storage buffer, into `slot`. Called with the device's mutex held.
void vulkanSlotWriteBuffer(VulkanDevice* d, uint32_t slot, VkBuffer buffer);

// Queues `retired` to be freed once every command buffer that might use it is done. Called with the device's mutex
// held.
void vulkanRetire(VulkanDevice* d, VulkanRetired retired);

// Frees what is retired and done. Called with the device's mutex held.
void vulkanRetireDone(VulkanDevice* d);

// Records the waiting uploads into `buffer`, a command buffer of the device's own that is submitted with `c` or as `c`.
// The caller ends the staging's batch with the fence of that submission. Called with the device's mutex held.
void vulkanUploadsRecord(VulkanDevice* d, VulkanCommands* c, VkCommandBuffer buffer);

// Returns the view of a texture's `level` and `layer` as an attachment, made the first time that a pass asks for it.
VkImageView vulkanAttachmentView(VulkanDevice* d, uint32_t slot, uint8_t level, uint16_t layer, uint8_t layers);

// Registers an image that a texture did not make, such as a swap chain image or an adopted image, in a new slot as a
// texture that `desc` describes, with its views. The slot holds the first reference to a copy of `image`. Returns the
// slot, or zero if no slots are left, having released the image. Called with the device's mutex held.
uint32_t vulkanTextureAdd(VulkanDevice* d, const VulkanImage& image, const PrGpuTextureDesc* desc);

// Frees a slot and what it holds at once, for work that is done with it. Called with the device's mutex held.
void vulkanSlotFree(VulkanDevice* d, uint32_t slot);

// Frees every slot, sampler and pipeline that remains, as the device is destroyed.
void vulkanResourcesReset(VulkanDevice* d);

// Sets the device's backend functions that vulkan_resources.cpp implements.
void vulkanResourceFunctions(VulkanDevice* d);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

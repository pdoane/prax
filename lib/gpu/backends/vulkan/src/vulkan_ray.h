// The Vulkan backend's acceleration structures and ray queries (pr/gpu_ray.h), on VK_KHR_acceleration_structure and
// VK_KHR_ray_query.

#pragma once

#include "pr/raw_array.h"

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The feature structures of acceleration structures and ray queries, which a device is created with.
struct VulkanRayFeatures {
    VkPhysicalDeviceAccelerationStructureFeaturesKHR structures;
    VkPhysicalDeviceRayQueryFeaturesKHR queries;
};

// Returns true if the adapter has acceleration structures and ray queries, with the buffer device addresses that they
// need, among `extensions`.
bool vulkanRayQueryAvailable(VulkanDevice* d, const RawArray<VkExtensionProperties>& extensions);

// Adds the extensions of ray queries to `extensions`, and links the features that they need into the chain after
// `features`, which outlives the device's creation.
void vulkanRayQueryEnable(VulkanRayFeatures* features, RawArray<const char*>* extensions, VkPhysicalDeviceFeatures2* chain);

// Installs the device's acceleration structures and reports PrGpuFeatureFlag_RayQuery, once the device that was created
// with them is loaded. Only a device with bindless has them.
void vulkanRayQueryInstall(VulkanDevice* d);

// Frees a structure's objects. Called with the device's mutex held, as its slot is freed.
void vulkanStructureFree(VulkanDevice* d, VulkanResource& r);

// Records a build of an acceleration structure (PrGpuCommands::buildStructureFn).
void vulkanCommandsBuildStructure(PrGpuCommands* commands, const PrGpuStructureBuild* build);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

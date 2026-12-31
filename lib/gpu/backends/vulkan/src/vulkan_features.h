// The extensions that the Vulkan backend knows, and the chain of feature structures that it reads from an adapter and
// enables on a device.
//
// The backend enables only the sets of extensions that vulkanExtensionsEnabled returns, so that none is enabled without
// what it depends on (vulkan_extensions.h). A feature structure that an extension adds is linked into a chain only
// where the set holds the extension, since an adapter reads only the structures of the extensions that it has. Every
// structure of the chain is a header followed by VkBool32 features, so chains are compared and combined feature by
// feature.

#pragma once

#include "pr/base.h"

#include "gpu/backends/vulkan/src/vulkan_extensions.h"

// The backend calls Vulkan through the functions that it loads for each device, never through the loader's exports.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the set of one extension.
constexpr VulkanExtensionFlags vulkanExtensionFlag(VulkanExtension extension) {
    return VulkanExtensionFlags(1) << extension;
}

// Returns the extensions to enable of those `wanted`, where the system has those `available`: each that is available
// with all that it depends on, and what it depends on.
VulkanExtensionFlags vulkanExtensionsEnabled(VulkanExtensionFlags wanted, VulkanExtensionFlags available);

// Writes the names of the extensions of `level` among `extensions` to `names`, as vkCreateInstance and vkCreateDevice
// take them, and returns their number.
uint32_t vulkanExtensionNames(VulkanExtensionFlags extensions, VulkanExtensionLevel level,
    const char* PR_NULLABLE (&names)[VulkanExtension_Count]);

// Returns the set of the known extensions among `count` names. Unknown names are left out.
VulkanExtensionFlags vulkanExtensionsNamed(const char* PR_NONNULL const* PR_NULLABLE names, uint32_t count);

// The feature structures that the backend reads and enables, which begin with the VkPhysicalDeviceFeatures2 that Vulkan
// takes. A structure that is not linked holds no features.
struct VulkanFeatures {
    VkPhysicalDeviceFeatures2 features;
    VkPhysicalDeviceVulkan11Features vulkan11;
    VkPhysicalDeviceVulkan12Features vulkan12;
    VkPhysicalDeviceVulkan13Features vulkan13;
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutableDescriptors;
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR localRead;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructure;
    VkPhysicalDeviceRayQueryFeaturesKHR rayQuery;
};

// Sets the type of each structure, and links in order those of the core and of `extensions`. The others are left out of
// the chain. The features themselves are unchanged.
void vulkanFeaturesLink(VulkanFeatures& features, VulkanExtensionFlags extensions);

// Copies into `features`, which is linked, the features of the structures of a chain that an application made, by their
// types. Structures that the backend does not know are skipped.
void vulkanFeaturesRead(VulkanFeatures& features, const void* chain);

// Returns true if `features` has every feature that `wanted` has.
bool vulkanFeaturesCover(const VulkanFeatures& features, const VulkanFeatures& wanted);

// Adds to `features` each feature of `more`, or keeps in `features` only those that `kept` has too.
void vulkanFeaturesAdd(VulkanFeatures& features, const VulkanFeatures& more);
void vulkanFeaturesKeep(VulkanFeatures& features, const VulkanFeatures& kept);

// Returns true if a device with `features` runs SPIR-V that declares `capability`. The capabilities of features that a
// device may lack are known by the features that allow them. Every other capability that a module declares is one that
// the backend requires of every device.
bool vulkanFeaturesAllowCapability(const VulkanFeatures& features, uint32_t capability);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// The Vulkan backend's extensions and feature chains.

#include "gpu/backends/vulkan/src/vulkan_features.h"

#include "pr/mem.h"

#include <stddef.h>

namespace pr_impl {

namespace {

// A structure of VulkanFeatures: its type, where it lies, its size, and the extension that adds it, or zero for the
// core's.
struct Structure {
    VkStructureType type;
    size_t offset;
    size_t size;
    VulkanExtensionFlags extension;
};

#define PR_VULKAN_STRUCTURE(member, type, extension) \
    {type, offsetof(VulkanFeatures, member), sizeof(VulkanFeatures::member), extension}
constexpr Structure kStructures[] = {
    PR_VULKAN_STRUCTURE(features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, 0),
    PR_VULKAN_STRUCTURE(vulkan11, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, 0),
    PR_VULKAN_STRUCTURE(vulkan12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, 0),
    PR_VULKAN_STRUCTURE(vulkan13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, 0),
    PR_VULKAN_STRUCTURE(mutableDescriptors, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT,
        vulkanExtensionFlag(VulkanExtension_EXT_mutable_descriptor_type)),
    PR_VULKAN_STRUCTURE(localRead, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR,
        vulkanExtensionFlag(VulkanExtension_KHR_dynamic_rendering_local_read)),
    PR_VULKAN_STRUCTURE(accelerationStructure, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        vulkanExtensionFlag(VulkanExtension_KHR_acceleration_structure)),
    PR_VULKAN_STRUCTURE(rayQuery, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
        vulkanExtensionFlag(VulkanExtension_KHR_ray_query)),
};
#undef PR_VULKAN_STRUCTURE

// The features of every structure follow its header, VkPhysicalDeviceFeatures2's inside its VkPhysicalDeviceFeatures.
constexpr size_t kHeaderBytes = sizeof(VkBaseOutStructure);
static_assert(offsetof(VkPhysicalDeviceFeatures2, features) == kHeaderBytes);
static_assert(offsetof(VkPhysicalDeviceVulkan11Features, storageBuffer16BitAccess) == kHeaderBytes);
static_assert(offsetof(VkPhysicalDeviceRayQueryFeaturesKHR, rayQuery) == kHeaderBytes);

// Returns the feature at byte `at` of `features`.
VkBool32& featureAt(VulkanFeatures& features, size_t at) {
    return *reinterpret_cast<VkBool32*>(reinterpret_cast<uint8_t*>(&features) + at);
}
VkBool32 featureAt(const VulkanFeatures& features, size_t at) {
    return *reinterpret_cast<const VkBool32*>(reinterpret_cast<const uint8_t*>(&features) + at);
}

// Calls `visit` with the place of each feature of each structure.
template <typename Visit>
void eachFeature(Visit visit) {
    for (const Structure& s : kStructures) {
        for (size_t at = s.offset + kHeaderBytes; at + sizeof(VkBool32) <= s.offset + s.size; at += sizeof(VkBool32))
            visit(at);
    }
}

// The SPIR-V capabilities of features that a device may lack, and the features that allow them.
constexpr uint32_t kSpirvCapabilityFloat16 = 9;
constexpr uint32_t kSpirvCapabilityFloat64 = 10;
constexpr uint32_t kSpirvCapabilityInt64 = 11;
constexpr uint32_t kSpirvCapabilityInt16 = 22;
constexpr uint32_t kSpirvCapabilityInt8 = 39;
constexpr uint32_t kSpirvCapabilityRayQueryKhr = 4472;
constexpr uint32_t kSpirvCapabilityShaderNonUniform = 5301;
constexpr uint32_t kSpirvCapabilityRuntimeDescriptorArray = 5302;
constexpr uint32_t kSpirvCapabilitySampledImageArrayNonUniform = 5307;
constexpr uint32_t kSpirvCapabilityStorageBufferArrayNonUniform = 5308;
constexpr uint32_t kSpirvCapabilityStorageImageArrayNonUniform = 5309;
constexpr uint32_t kSpirvCapabilityVulkanMemoryModel = 5345;
constexpr uint32_t kSpirvCapabilityVulkanMemoryModelDeviceScope = 5346;

struct CapabilityFeature {
    uint32_t capability;
    size_t feature;         // the place of the VkBool32 in VulkanFeatures
};

constexpr CapabilityFeature kCapabilityFeatures[] = {
    {kSpirvCapabilityFloat16, offsetof(VulkanFeatures, vulkan12.shaderFloat16)},
    {kSpirvCapabilityFloat64, offsetof(VulkanFeatures, features.features.shaderFloat64)},
    {kSpirvCapabilityInt64, offsetof(VulkanFeatures, features.features.shaderInt64)},
    {kSpirvCapabilityInt16, offsetof(VulkanFeatures, features.features.shaderInt16)},
    {kSpirvCapabilityInt8, offsetof(VulkanFeatures, vulkan12.shaderInt8)},
    {kSpirvCapabilityRayQueryKhr, offsetof(VulkanFeatures, rayQuery.rayQuery)},
    {kSpirvCapabilityShaderNonUniform, offsetof(VulkanFeatures, vulkan12.descriptorIndexing)},
    {kSpirvCapabilityRuntimeDescriptorArray, offsetof(VulkanFeatures, vulkan12.runtimeDescriptorArray)},
    {
        kSpirvCapabilitySampledImageArrayNonUniform,
        offsetof(VulkanFeatures, vulkan12.shaderSampledImageArrayNonUniformIndexing),
    },
    {
        kSpirvCapabilityStorageBufferArrayNonUniform,
        offsetof(VulkanFeatures, vulkan12.shaderStorageBufferArrayNonUniformIndexing),
    },
    {
        kSpirvCapabilityStorageImageArrayNonUniform,
        offsetof(VulkanFeatures, vulkan12.shaderStorageImageArrayNonUniformIndexing),
    },
    {kSpirvCapabilityVulkanMemoryModel, offsetof(VulkanFeatures, vulkan12.vulkanMemoryModel)},
    {kSpirvCapabilityVulkanMemoryModelDeviceScope, offsetof(VulkanFeatures, vulkan12.vulkanMemoryModelDeviceScope)},
};

} // namespace

VulkanExtensionFlags vulkanExtensionsEnabled(VulkanExtensionFlags wanted, VulkanExtensionFlags available) {
    VulkanExtensionFlags enabled = 0;
    for (VulkanExtension k = 0; k < VulkanExtension_Count; ++k) {
        VulkanExtensionFlags needed = kVulkanExtensions[k].needed;
        if ((wanted & vulkanExtensionFlag(k)) != 0 && (needed & available) == needed)
            enabled |= needed;
    }
    return enabled;
}

uint32_t vulkanExtensionNames(VulkanExtensionFlags extensions, VulkanExtensionLevel level,
        const char* PR_NULLABLE (&names)[VulkanExtension_Count]) {
    uint32_t count = 0;
    for (VulkanExtension k = 0; k < VulkanExtension_Count; ++k) {
        if ((extensions & vulkanExtensionFlag(k)) != 0 && kVulkanExtensions[k].level == level)
            names[count++] = kVulkanExtensions[k].name;
    }
    return count;
}

VulkanExtensionFlags vulkanExtensionsNamed(const PrStringView* PR_NULLABLE names, uint32_t count) {
    VulkanExtensionFlags found = 0;
    for (uint32_t i = 0; i < count; ++i) {
        VulkanExtension extension = vulkanExtensionNamed(names[i]);
        if (extension != VulkanExtension_Count)
            found |= vulkanExtensionFlag(extension);
    }
    return found;
}

void vulkanFeaturesLink(VulkanFeatures& features, VulkanExtensionFlags extensions) {
    uintptr_t base = reinterpret_cast<uintptr_t>(&features);
    VkBaseOutStructure* last = nullptr;
    for (const Structure& s : kStructures) {
        VkBaseOutStructure* header = reinterpret_cast<VkBaseOutStructure*>(base + s.offset);
        header->sType = s.type;
        header->pNext = nullptr;
        if (s.extension != 0 && (s.extension & extensions) == 0)
            continue;
        if (last != nullptr)
            last->pNext = header;
        last = header;
    }
}

void vulkanFeaturesRead(VulkanFeatures& features, const void* chain) {
    uintptr_t base = reinterpret_cast<uintptr_t>(&features);
    for (const VkBaseInStructure* at = static_cast<const VkBaseInStructure*>(chain); at != nullptr; at = at->pNext) {
        for (const Structure& s : kStructures) {
            if (s.type == at->sType) {
                prMemCopy(reinterpret_cast<void*>(base + s.offset + kHeaderBytes),
                    reinterpret_cast<const uint8_t*>(at) + kHeaderBytes, s.size - kHeaderBytes);
            }
        }
    }
}

bool vulkanFeaturesCover(const VulkanFeatures& features, const VulkanFeatures& wanted) {
    bool covers = true;
    eachFeature([&](size_t at) { covers = covers && (featureAt(features, at) || !featureAt(wanted, at)); });
    return covers;
}

void vulkanFeaturesAdd(VulkanFeatures& features, const VulkanFeatures& more) {
    eachFeature([&](size_t at) {
        if (featureAt(more, at))
            featureAt(features, at) = VK_TRUE;
    });
}

void vulkanFeaturesKeep(VulkanFeatures& features, const VulkanFeatures& kept) {
    eachFeature([&](size_t at) {
        if (!featureAt(kept, at))
            featureAt(features, at) = VK_FALSE;
    });
}

bool vulkanFeaturesAllowCapability(const VulkanFeatures& features, uint32_t capability) {
    for (const CapabilityFeature& c : kCapabilityFeatures) {
        if (c.capability == capability)
            return featureAt(features, c.feature) != VK_FALSE;
    }
    return true;
}

} // namespace pr_impl

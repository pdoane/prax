#include "pr/gpu_vulkan.h"

#include "gpu/backends/vulkan/src/vulkan_features.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

constexpr VulkanExtensionFlags kAll = (VulkanExtensionFlags(1) << VulkanExtension_Count) - 1;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an extension is enabled with all that it depends on, or not at all") {
    VulkanExtensionFlags rayQuery = vulkanExtensionFlag(VulkanExtension_KHR_ray_query);
    VulkanExtensionFlags needed = rayQuery | vulkanExtensionFlag(VulkanExtension_KHR_acceleration_structure) |
        vulkanExtensionFlag(VulkanExtension_KHR_deferred_host_operations);
    CHECK(vulkanExtensionsEnabled(rayQuery, kAll) == needed);
    CHECK(vulkanExtensionsEnabled(rayQuery, needed) == needed);
    CHECK(vulkanExtensionsEnabled(rayQuery, rayQuery) == 0);
}

TEST_CASE("a device's swap chains and the instance's color spaces need the instance's surfaces") {
    VulkanExtensionFlags surface = vulkanExtensionFlag(VulkanExtension_KHR_surface);
    VulkanExtensionFlags wanted = vulkanExtensionFlag(VulkanExtension_KHR_swapchain) |
        vulkanExtensionFlag(VulkanExtension_EXT_swapchain_colorspace);
    CHECK(vulkanExtensionsEnabled(wanted, kAll) == (wanted | surface));
    CHECK(vulkanExtensionsEnabled(wanted, kAll & ~surface) == 0);
}

TEST_CASE("an extension is found by its name, and a name that the backend does not use is left out") {
    for (VulkanExtension k = 0; k < VulkanExtension_Count; ++k) {
        CAPTURE(k);
        PrStringView name(kVulkanExtensions[k].name);
        CHECK(vulkanExtensionsNamed(&name, 1) == vulkanExtensionFlag(k));
    }
    const PrStringView others[] = {"", "VK_KHR_swapchai", "VK_KHR_swapchain2", "VK_KHR_maintenance4"};
    CHECK(vulkanExtensionsNamed(others, 4) == 0);
}

TEST_CASE("the names of a set are those of the instance or of a device") {
    const char* names[VulkanExtension_Count];
    uint32_t instance = vulkanExtensionNames(kAll, VulkanExtensionLevel_Instance, names);
    CHECK(instance != 0);
    for (uint32_t i = 0; i < instance; ++i) {
        PrStringView name(names[i]);
        CHECK(vulkanExtensionsNamed(&name, 1) != 0);
    }
    CHECK(instance + vulkanExtensionNames(kAll, VulkanExtensionLevel_Device, names) == VulkanExtension_Count);
}

TEST_CASE("an application finds the names of the device extensions that the backend needs, as Vulkan takes them") {
    const PrStringView* names = nullptr;
    uint32_t count = prGpuVulkanDeviceExtensions(&names);
    REQUIRE(count != 0);
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(vulkanExtensionsNamed(&names[i], 1) != 0);
        CHECK(names[i].data[names[i].size] == '\0');
    }
}

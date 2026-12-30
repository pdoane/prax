// The Vulkan backend's use of the operating system.

#pragma once

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Loads the system's Vulkan loader, and returns its module and vkGetInstanceProcAddr, or null if it has none.
void* PR_NULLABLE vulkanLoaderOpen(PFN_vkGetInstanceProcAddr PR_NULLABLE* PR_NONNULL getInstanceProcAddr);
void vulkanLoaderClose(void* PR_NULLABLE loader);

// Returns the integer value of an environment variable, or `fallback` if it is not set or not an integer.
int32_t vulkanEnvironment(const char* name, int32_t fallback);

// Returns the extensions that an environment variable names, separated by commas. Names that the backend does not know
// are left out.
VulkanExtensionFlags vulkanEnvironmentExtensions(const char* name);

// Returns the path of the file that a device keeps its pipelines in, or an empty string for none, for the
// `pipelineCache` of its options (PrGpuVulkanOptions).
PrRawString vulkanPipelineCachePath(PrStringView given);

// Reads the file at `path` into `out`, which is empty. Returns false if it cannot be read.
bool vulkanFileRead(PrStringView path, RawArray<uint8_t>* out);

// Replaces the file at `path` with one of `data`, whole or not at all, and creates its directory if that is missing.
// Returns false if it cannot be written.
bool vulkanFileReplace(PrStringView path, PrByteView data);

// Writes a line to the standard error, or to the log on Android.
void vulkanLog(const char* prefix, const char* text);

// Writes that the device's timeline is at `reached` and has not reached `fence` after `seconds`.
void vulkanLogStall(uint64_t reached, uint64_t fence, uint32_t seconds);

// The instance extensions that create surfaces on this system.
VulkanExtensionFlags vulkanSurfaceExtensions(void);

// Creates a surface over a native one, for a swap chain that `desc` describes.
VkResult vulkanSurfaceCreate(VulkanDevice* d, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
    VkSurfaceKHR PR_NULLABLE* PR_NONNULL out);

// The device extensions that import the memory of textures that another API shares by handle on this system.
VulkanExtensionFlags vulkanSharedMemoryExtensions(void);

// Allocates the memory of `image`, made for external memory of a Direct3D 11 texture, over the texture that the NT
// handle `handle` shares, and binds it. The caller keeps the handle. Returns the result of the call that failed.
VkResult vulkanSharedMemoryImport(VulkanDevice* d, void* handle, VkImage image, VkDeviceMemory PR_NULLABLE* PR_NONNULL out);

#if defined(__APPLE__)
// Returns the CAMetalLayer that an NSView presents. The layer is the view's backing layer if that is a CAMetalLayer,
// and otherwise a new layer that the view hosts. `anchor` places the layer's contents in the view. The view retains the
// layer.
void* vulkanMetalLayer(void* view, PrGpuSwapChainAnchor anchor);
#endif

} // namespace pr_impl

PR_ASSUME_NONNULL_END

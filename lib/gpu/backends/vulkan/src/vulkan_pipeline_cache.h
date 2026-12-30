// The Vulkan backend's pipeline cache: the pipelines that the driver compiled, kept in a file from one run to the next.

#pragma once

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates the device's cache with what its file holds, or no cache if the device keeps no file (VulkanPipelineCache's
// path). A file that is missing, damaged or another driver's leaves the cache empty.
void vulkanPipelineCacheStart(VulkanDevice* d);

// Says that the device created a pipeline with its cache, so that the cache is written once the device has created none
// for a while.
void vulkanPipelineCacheChanged(VulkanDevice* d);

// Writes what the file lacks, and frees the cache.
void vulkanPipelineCacheReset(VulkanDevice* d);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// The Vulkan backend's shader libraries and pipelines.

#pragma once

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Waits until no job of the device's task pool compiles a deferred pipeline.
void vulkanWaitCompiles(VulkanDevice* d);

// Sets the device's backend functions that vulkan_pipeline.cpp implements.
void vulkanPipelineFunctions(VulkanDevice* d);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

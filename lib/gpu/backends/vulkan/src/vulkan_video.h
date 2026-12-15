// The Vulkan backend's video decoding (pr/gpu_video.h).

#pragma once

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Sets the device's backend functions that vulkan_video.cpp implements.
void vulkanVideoFunctions(VulkanDevice* d);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

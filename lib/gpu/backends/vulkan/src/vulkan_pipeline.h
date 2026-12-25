// The Vulkan backend's shader libraries and pipelines.

#pragma once

#include "gpu/backends/vulkan/src/vulkan_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if a SPIR-V module of `count` words has a vertex entry point that may store: one whose variables include
// a storage buffer that is not NonWritable, on the variable or on every member of its block, or a storage image or
// texel buffer that is not. Such a shader runs only on a device with stores from the vertex stage
// (vertexPipelineStoresAndAtomics). A module cut short is read as far as its instructions fit.
bool vulkanSpirvStoresFromVertex(const uint32_t* words, size_t count);

// Sets the device's backend functions that vulkan_pipeline.cpp implements.
void vulkanPipelineFunctions(VulkanDevice* d);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

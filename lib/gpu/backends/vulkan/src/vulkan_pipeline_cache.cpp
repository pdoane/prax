// The Vulkan backend's pipeline cache (vulkan_pipeline_cache.h).
//
// A thread writes the file once a burst of pipelines is over, and not only as the device is destroyed, because a system
// may end an application without telling it. The file is replaced whole, and starts with a hash of the driver's data: a
// driver checks that the data is its own, but not that all of it is there.

#include "gpu/backends/vulkan/src/vulkan_pipeline_cache.h"

#include "pr/alloc.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

#include "gpu/backends/vulkan/src/vulkan_platform.h"

namespace pr_impl {

namespace {

// The time without a new pipeline after which the cache is written.
constexpr double kQuietMilliseconds = 1000;

// The start of the file, which the driver's data follows.
PR_NO_PADDING_BEGIN
struct Header {
    uint64_t magic;
    uint64_t hash;
};
PR_NO_PADDING_END

constexpr uint64_t kMagic = 0x3130434C50565250;     // "PRVPLC01"

uint64_t hashOf(const uint8_t* data, size_t size) {
    return prHashBytes(data, size, kMagic);
}

// Writes the cache's data to the file, if it is not what the file holds already.
void write(VulkanDevice* d) {
    VulkanPipelineCache& c = d->pipelineCache;
    size_t size = 0;
    if (d->vk.GetPipelineCacheData(d->device, c.cache, &size, nullptr) != VK_SUCCESS || size == 0)
        return;
    RawArray<uint8_t> file;
    file.resize(uint32_t(sizeof(Header) + size));
    uint8_t* data = file.data + sizeof(Header);
    // Pipelines that other threads create meanwhile may no longer fit, and the next write takes them.
    VkResult result = d->vk.GetPipelineCacheData(d->device, c.cache, &size, data);
    if (result == VK_SUCCESS || result == VK_INCOMPLETE) {
        Header header{.magic = kMagic, .hash = hashOf(data, size)};
        prMemCopy(file.data, &header, sizeof(header));
        if (header.hash != c.written && vulkanFileReplace(prRawStringView(&c.path), PrByteView{file.data, sizeof(header) + size}))
            c.written = header.hash;
    }
    file.reset();
}

// Writes the cache after each burst of pipelines, until the device goes.
void run(void* PR_NULLABLE context) {
    VulkanDevice* d = static_cast<VulkanDevice*>(context);
    VulkanPipelineCache& c = d->pipelineCache;
    prMutexLock(&c.mutex);
    while (!c.stopping) {
        if (!c.changed) {
            prConditionWait(&c.signal, &c.mutex);
            continue;
        }
        c.changed = false;
        prConditionWaitFor(&c.signal, &c.mutex, kQuietMilliseconds);
        if (c.changed || c.stopping)
            continue;
        prMutexUnlock(&c.mutex);
        write(d);
        prMutexLock(&c.mutex);
    }
    prMutexUnlock(&c.mutex);
}

} // namespace

void vulkanPipelineCacheStart(VulkanDevice* d) {
    VulkanPipelineCache& c = d->pipelineCache;
    PrStringView path = prRawStringView(&c.path);
    if (path.size == 0)
        return;
    RawArray<uint8_t> file;
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    Header header{};
    if (vulkanFileRead(path, &file) && file.count > sizeof(header)) {
        prMemCopy(&header, file.data, sizeof(header));
        const uint8_t* data = file.data + sizeof(header);
        size_t size = file.count - sizeof(header);
        if (header.magic == kMagic && header.hash == hashOf(data, size)) {
            info.initialDataSize = size;
            info.pInitialData = data;
            c.written = header.hash;
        }
    }
    if (d->vk.CreatePipelineCache(d->device, &info, nullptr, &c.cache) != VK_SUCCESS)
        c.cache = VK_NULL_HANDLE;
    file.reset();
}

void vulkanPipelineCacheChanged(VulkanDevice* d) {
    VulkanPipelineCache& c = d->pipelineCache;
    if (c.cache == VK_NULL_HANDLE)
        return;
    prMutexLock(&c.mutex);
    c.changed = true;
    if (!c.running) {
        prThreadStart(&c.writer, run, d);
        c.running = true;
    }
    prConditionSignal(&c.signal);
    prMutexUnlock(&c.mutex);
}

void vulkanPipelineCacheReset(VulkanDevice* d) {
    VulkanPipelineCache& c = d->pipelineCache;
    if (c.running) {
        prMutexLock(&c.mutex);
        c.stopping = true;
        prConditionSignal(&c.signal);
        prMutexUnlock(&c.mutex);
        prThreadJoin(&c.writer);
        write(d);
    }
    if (c.cache != VK_NULL_HANDLE)
        d->vk.DestroyPipelineCache(d->device, c.cache, nullptr);
    c.cache = VK_NULL_HANDLE;
}

} // namespace pr_impl

// The Vulkan backend's command buffers: recording, the stream, barriers and passes, submission, and the thread that
// retires each command buffer once the device's timeline reaches its fence.
//
// Every command buffer is submitted to the device's one queue, in order, and signals the device's timeline semaphore
// with its fence. Uploads made before a submission are copied by a command buffer of the device's own, submitted just
// ahead of it. A command buffer that records into the application's is submitted with the application's native command
// buffer, which the application has ended, followed by a command buffer of the device's own that ends its work.
//
// Clip space has y up, as Direct3D and Metal have it, so every viewport is flipped: its origin is its bottom edge, and
// its height is negative.
//
// A pipeline that reads its target, on a device with local read, reads the pass's first color attachment as an input
// attachment. A pass begins with its attachments in the attachment layout. The first draw of a pass that reads the
// target moves the attachment into the layout of local reads, and the pass's end moves it back. Moving it requires
// ending the rendering and beginning it again. Each draw that reads the target waits, by region, for the writes of the
// draws before it, so the fragments of a draw read what earlier draws wrote, never what the same draw writes.

#include "gpu/backends/vulkan/src/vulkan_commands.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/min_max.h"

#include "gpu/backends/vulkan/src/vulkan_memory.h"
#include "gpu/backends/vulkan/src/vulkan_platform.h"
#include "gpu/backends/vulkan/src/vulkan_resources.h"
#include "gpu/backends/vulkan/src/vulkan_swap_chain.h"

namespace pr_impl {

namespace {

// The functions of the device's objects, which their creation installs.
extern const PrGpuCommands kCommandsFunctions;
extern const PrGpuPass kPassFunctions;

// The bind points by the index that VulkanCommands keeps their push descriptors' state at.
constexpr VkPipelineBindPoint kBindPoints[2] = {VK_PIPELINE_BIND_POINT_GRAPHICS, VK_PIPELINE_BIND_POINT_COMPUTE};

VulkanPass* passOf(PrGpuPass* pass) {
    return static_cast<VulkanPass*>(pass);
}

VulkanCommands* commandsOfPass(PrGpuPass* pass) {
    return static_cast<VulkanCommands*>(static_cast<GpuSharedPass*>(pass)->commands);
}

// Marks the state of the command buffer that the device changed, which lasts past its passes into the application's
// work.
void changed(VulkanCommands* c, PrGpuNativeStateFlags flags) {
    c->changed |= flags;
}

// The descriptor sets of a pool that command buffers take their slots' sets from (slotSetTake).
constexpr uint32_t kSlotPoolSets = 64;

// Returns a command slot from the device's free list, or a new one. Called with the device's mutex held.
bool slotTake(VulkanDevice* d, VulkanCommandSlot* out) {
    if (d->freeCommandSlots.count != 0) {
        *out = d->freeCommandSlots.last();
        d->freeCommandSlots.pop();
        return true;
    }
    VulkanCommandSlot slot{};
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = d->queueFamily;
    if (!vulkanCheck(d, d->vk.CreateCommandPool(d->device, &poolInfo, nullptr, &slot.pool)))
        return false;
    VkCommandBufferAllocateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    bufferInfo.commandPool = slot.pool;
    bufferInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    bufferInfo.commandBufferCount = 1;
    VkQueryPoolCreateInfo queryInfo{};
    queryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryInfo.queryCount = kVulkanQueryCount;
    if (!vulkanCheck(d, d->vk.AllocateCommandBuffers(d->device, &bufferInfo, &slot.buffer)) ||
            !vulkanCheck(d, d->vk.CreateQueryPool(d->device, &queryInfo, nullptr, &slot.queries))) {
        d->vk.DestroyCommandPool(d->device, slot.pool, nullptr);
        return false;
    }
    *out = slot;
    return true;
}

// Returns a recording of the device's, ready for a command buffer. Called with the device's mutex held.
VulkanCommands* commandsTake(VulkanDevice* d) {
    VulkanCommands* c = nullptr;
    if (d->freeCommands.count != 0) {
        c = d->freeCommands.last();
        d->freeCommands.pop();
    } else {
        c = allocZeroed<VulkanCommands>();
        static_cast<PrGpuCommands&>(*c) = kCommandsFunctions;
        static_cast<PrGpuPass&>(c->pass) = kPassFunctions;
    }
    c->device = d;
    c->native = false;
    c->inPass = false;
    c->submitted = false;
    c->cancelled = false;
    c->serial = d->nextSerial++;
    d->openSerials.push(c->serial);
    c->fence = 0;
    c->pipeline = 0;
    c->spanCount = 0;
    c->inSpan = false;
    c->uniformBuffer = VK_NULL_HANDLE;
    c->slots = VulkanSlots{};
    c->pushDirty[0] = c->pushDirty[1] = false;
    c->changed = 0;
    c->streamUsed = 0;
    c->upload = VulkanCommandSlot{};
    c->pass.commands = c;
    c->pass.native = false;
    c->pass.localRead = false;
    return c;
}

// Begins recording into a command buffer of the device's own.
void beginBuffer(VulkanDevice* d, VkCommandBuffer buffer) {
    VkCommandBufferBeginInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    d->vk.BeginCommandBuffer(buffer, &info);
}

// Begins the timing of a command buffer, and binds the device's own set if the device has one. The application binds
// its own set in the command buffers that it records.
void beginWork(VulkanDevice* d, VulkanCommands* c) {
    c->timed = (d->info.features & PrGpuFeatureFlag_Timestamps) != 0;
    if (c->timed) {
        d->vk.CmdResetQueryPool(c->buffer, c->slot.queries, 0, kVulkanQueryCount);
        d->vk.CmdWriteTimestamp2(c->buffer, VK_PIPELINE_STAGE_2_NONE, c->slot.queries, 0);
    }
    if (d->ownsDescriptors && d->bindless) {
        for (VkPipelineBindPoint point : kBindPoints)
            d->vk.CmdBindDescriptorSets(c->buffer, point, d->layout, VulkanSet_Bindless, 1, &d->set, 0, nullptr);
    }
}

// Ends a command buffer's work, and ends its timing. Makes the work's writes visible to the CPU, which reads what the
// work copied into readback memory once the fence is reached.
void endWork(VulkanDevice* d, VulkanCommands* c) {
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(c->buffer, &dependency);
    if (c->timed)
        d->vk.CmdWriteTimestamp2(c->buffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, c->slot.queries, 1);
}

// Appends the write of one descriptor of the push set.
void pushWrite(VkWriteDescriptorSet* writes, uint32_t* count, uint32_t binding, VkDescriptorType type,
        const VkDescriptorBufferInfo* PR_NULLABLE buffer, const VkDescriptorImageInfo* PR_NULLABLE image) {
    VkWriteDescriptorSet& write = writes[(*count)++];
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pBufferInfo = buffer;
    write.pImageInfo = image;
}

// Returns a descriptor set for the slots of one draw or dispatch, on a device that does not push descriptors. The set
// is the command buffer's until it is retired. Returns null if the device has no memory for it.
VkDescriptorSet slotSetTake(VulkanDevice* d, VulkanCommands* c) {
    if (c->slotSetsLeft == 0) {
        VkDescriptorPool pool = VK_NULL_HANDLE;
        prMutexLock(&d->mutex);
        if (d->freeSlotPools.count != 0) {
            pool = d->freeSlotPools.last();
            d->freeSlotPools.pop();
        }
        prMutexUnlock(&d->mutex);
        if (pool == VK_NULL_HANDLE) {
            const VkDescriptorPoolSize sizes[] = {
                {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSlotPoolSets},
                {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, kSlotPoolSets},
                {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSlotPoolSets * (kVulkanBufferSlots + kVulkanRwBufferSlots)},
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSlotPoolSets * kVulkanTextureSlots},
                {VK_DESCRIPTOR_TYPE_SAMPLER, kSlotPoolSets * kVulkanTextureSlots},
                {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSlotPoolSets * kVulkanRwTextureSlots},
            };
            VkDescriptorPoolCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            info.maxSets = kSlotPoolSets;
            info.poolSizeCount = countOf(sizes);
            info.pPoolSizes = sizes;
            if (!vulkanCheck(d, d->vk.CreateDescriptorPool(d->device, &info, nullptr, &pool)))
                return VK_NULL_HANDLE;
        }
        c->slotPools.push(pool);
        c->slotSetsLeft = kSlotPoolSets;
    }
    VkDescriptorSetAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    info.descriptorPool = c->slotPools.last();
    info.descriptorSetCount = 1;
    info.pSetLayouts = &d->pushLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!vulkanCheck(d, d->vk.AllocateDescriptorSets(d->device, &info, &set)))
        return VK_NULL_HANDLE;
    --c->slotSetsLeft;
    return set;
}

// Pushes the descriptors of a draw or a dispatch at `point`, if they changed since the last one there, or binds a set
// of them on a device that does not push: the uniform buffer, the slots that are bound, and, for a draw in a pass that
// reads its target, the target.
void flushPush(VulkanDevice* d, VulkanCommands* c, uint32_t point) {
    if (!c->pushDirty[point])
        return;
    c->pushDirty[point] = false;
    VkWriteDescriptorSet writes[VulkanPushBinding_Count] = {};
    uint32_t count = 0;
    const VulkanSlots& slots = c->slots;
    for (uint32_t i = 0; i < kVulkanBufferSlots + kVulkanRwBufferSlots; ++i) {
        if (slots.buffers[i].buffer != VK_NULL_HANDLE)
            pushWrite(writes, &count, VulkanPushBinding_Buffers + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                &slots.buffers[i], nullptr);
    }
    for (uint32_t i = 0; i < kVulkanTextureSlots; ++i) {
        if (slots.textures[i].imageView != VK_NULL_HANDLE)
            pushWrite(writes, &count, VulkanPushBinding_Textures + 2 * i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, nullptr,
                &slots.textures[i]);
        if (slots.samplers[i].sampler != VK_NULL_HANDLE)
            pushWrite(writes, &count, VulkanPushBinding_Textures + 2 * i + 1, VK_DESCRIPTOR_TYPE_SAMPLER, nullptr,
                &slots.samplers[i]);
    }
    for (uint32_t i = 0; i < kVulkanRwTextureSlots; ++i) {
        if (slots.rwTextures[i].imageView != VK_NULL_HANDLE)
            pushWrite(writes, &count, VulkanPushBinding_RwTextures + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, nullptr,
                &slots.rwTextures[i]);
    }
    VkDescriptorBufferInfo uniform{c->uniformBuffer, c->uniformOffset, c->uniformSize};
    if (c->uniformBuffer != VK_NULL_HANDLE) {
        VkWriteDescriptorSet& write = writes[count++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &uniform;
    }
    VkDescriptorImageInfo target{};
    if (point == 0 && c->inPass && c->pass.localRead) {
        target = VkDescriptorImageInfo{VK_NULL_HANDLE, c->pass.targetView, VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR};
        VkWriteDescriptorSet& write = writes[count++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstBinding = 1;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        write.pImageInfo = &target;
    }
    if (count == 0)
        return;
    if (d->vk.CmdPushDescriptorSetKHR != nullptr) {
        d->vk.CmdPushDescriptorSetKHR(c->buffer, kBindPoints[point], d->layout, VulkanSet_Push, count, writes);
        return;
    }
    VkDescriptorSet set = slotSetTake(d, c);
    if (set == VK_NULL_HANDLE)
        return;
    for (uint32_t i = 0; i < count; ++i)
        writes[i].dstSet = set;
    d->vk.UpdateDescriptorSets(d->device, count, writes, 0, nullptr);
    d->vk.CmdBindDescriptorSets(c->buffer, kBindPoints[point], d->layout, VulkanSet_Push, 1, &set, 0, nullptr);
}

// The stages and accesses of a set of PrGpuAccessFlags.
struct Scope {
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 accesses;
};

Scope scopeOf(PrGpuAccessFlags access) {
    constexpr VkAccessFlags2 shaderRead = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    Scope scope{0, 0};
    if ((access & PrGpuAccessFlag_IndexRead) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
        scope.accesses |= VK_ACCESS_2_INDEX_READ_BIT;
    }
    if ((access & PrGpuAccessFlag_IndirectRead) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        scope.accesses |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
    }
    if ((access & PrGpuAccessFlag_VertexRead) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        scope.accesses |= shaderRead;
    }
    if ((access & PrGpuAccessFlag_VertexWrite) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
        scope.accesses |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    }
    if ((access & PrGpuAccessFlag_FragmentRead) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        scope.accesses |= shaderRead;
    }
    if ((access & PrGpuAccessFlag_FragmentWrite) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        scope.accesses |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    }
    if ((access & PrGpuAccessFlag_ComputeRead) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        scope.accesses |= shaderRead;
    }
    if ((access & PrGpuAccessFlag_ComputeWrite) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        scope.accesses |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    }
    if ((access & PrGpuAccessFlag_CopyRead) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_COPY_BIT;
        scope.accesses |= VK_ACCESS_2_TRANSFER_READ_BIT;
    }
    if ((access & PrGpuAccessFlag_CopyWrite) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_COPY_BIT;
        scope.accesses |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    }
    if ((access & PrGpuAccessFlag_ColorAttachment) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        scope.accesses |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    }
    if ((access & (PrGpuAccessFlag_DepthStencilRead | PrGpuAccessFlag_DepthStencilWrite)) != 0) {
        scope.stages |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        scope.accesses |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    }
    if ((access & PrGpuAccessFlag_DepthStencilWrite) != 0)
        scope.accesses |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // A presented image waits for the acquire semaphore at the color output stage, which the barrier after it chains
    // on.
    if ((access & PrGpuAccessFlag_Present) != 0)
        scope.stages |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    // Discarded contents that name no earlier access make the barrier wait for every earlier command before its layout
    // transition writes the resource. That includes the wait for an acquired image's semaphore.
    if (access == PrGpuAccessFlag_Discard)
        scope.stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    return scope;
}

// Returns the accesses of a barrier's source scope, which are writes only: a barrier makes earlier writes visible, and
// waits for earlier reads by its stages alone.
VkAccessFlags2 writesOf(VkAccessFlags2 accesses) {
    constexpr VkAccessFlags2 writes = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    return accesses & writes;
}

// Takes `size` bytes of a command buffer's stream at `alignment`.
uint8_t* PR_NULLABLE streamTake(VulkanDevice* d, VulkanCommands* c, uint64_t size, uint64_t alignment, uint32_t* slot,
        uint64_t* offset) {
    if (c->chunks.count != 0) {
        VulkanStreamChunk& chunk = c->chunks.last();
        uint64_t at = alignUp(c->streamUsed, alignment);
        if (at + size <= chunk.size) {
            c->streamUsed = at + size;
            *slot = chunk.slot;
            *offset = at;
            return chunk.mapped + at;
        }
    }
    uint32_t chunkSize = size > kStreamChunkBytes ? uint32_t(alignUp(size, uint64_t(256))) : kStreamChunkBytes;
    prMutexLock(&d->mutex);
    VulkanStreamChunk chunk{};
    if (chunkSize == kStreamChunkBytes && d->freeChunks.count != 0) {
        chunk = d->freeChunks.last();
        d->freeChunks.pop();
    } else {
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = chunkSize;
        // The stream holds any data of a frame: uniforms, what shaders read by handle, vertices, indices and indirect
        // arguments.
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        info.usage |= vulkanAddressUsage(d);
        VkBuffer buffer = VK_NULL_HANDLE;
        VulkanMemory memory{};
        uint32_t taken = 0;
        bool made = vulkanCheck(d, d->vk.CreateBuffer(d->device, &info, nullptr, &buffer));
        if (made) {
            made = vulkanMemoryBindBuffer(d, buffer,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VulkanMemoryPlace_Alone, &memory);
        }
        if (made) {
            taken = vulkanSlotTake(d);
            made = taken != 0;
        }
        if (!made) {
            if (buffer != VK_NULL_HANDLE)
                d->vk.DestroyBuffer(d->device, buffer, nullptr);
            vulkanMemoryFree(d, memory);
            prMutexUnlock(&d->mutex);
            return nullptr;
        }
        VulkanResource& r = vulkanResourceAt(d, taken);
        r.kind = VulkanSlotKind_Buffer;
        r.buffer = buffer;
        r.memory = memory;
        r.bufferDesc.size = chunkSize;
        r.bufferDesc.memory = PrGpuMemory_Upload;
        r.bufferDesc.usage = PrGpuBufferUsageFlag_All;
        vulkanSlotWriteBuffer(d, taken, buffer);
        chunk = VulkanStreamChunk{taken, buffer, memory.mapped, chunkSize};
    }
    prMutexUnlock(&d->mutex);
    c->chunks.push(chunk);
    c->streamUsed = size;
    *slot = chunk.slot;
    *offset = 0;
    return chunk.mapped;
}

// ---------------------------------------------------------------------------------------------------------------------
// Fences

bool isComplete(const PrGpuDevice* device, PrGpuFence fence) {
    const VulkanDevice* d = vulkanDevice(device);
    return d->lost.load() || d->reached.load() >= fence;
}

void wait(PrGpuDevice* device, PrGpuFence fence) {
    VulkanDevice* d = vulkanDevice(device);
    prMutexLock(&d->doneMutex);
    while (d->reached.load() < fence && !d->lost.load())
        prConditionWait(&d->reachedSignal, &d->doneMutex);
    prMutexUnlock(&d->doneMutex);
}

void waitIdle(PrGpuDevice* device) {
    VulkanDevice* d = vulkanDevice(device);
    prMutexLock(&d->mutex);
    uint64_t issued = d->issued;
    prMutexUnlock(&d->mutex);
    wait(device, issued);
}

// ---------------------------------------------------------------------------------------------------------------------
// Command buffers

bool commandsBegin(PrGpuDevice* device, const PrGpuCommandsOptions* options, PrGpuCommands* PR_NULLABLE* PR_NONNULL out) {
    VulkanDevice* d = vulkanDevice(device);
    prMutexLock(&d->mutex);
    VulkanCommandSlot slot{};
    if (!slotTake(d, &slot)) {
        prMutexUnlock(&d->mutex);
        return false;
    }
    VulkanCommands* c = commandsTake(d);
    prMutexUnlock(&d->mutex);
    c->slot = slot;
    c->native = options->native != nullptr;
    PR_ASSERT(!c->native || options->native->kind == PrGpuNativeCommandsKind_Vulkan);
    c->buffer = c->native ? static_cast<VkCommandBuffer>(options->native->vulkan) : slot.buffer;
    if (!c->native)
        beginBuffer(d, c->buffer);
    beginWork(d, c);
    *out = c;
    return true;
}

// Adds to `waits` the wait for the decode timeline that the next submission owes, if any. Called with the mutex held.
void takeDecodeWait(VulkanDevice* d, RawArray<VkSemaphoreSubmitInfo>& waits) {
    if (d->decodeAwaited <= d->decodeWaited)
        return;
    VkSemaphoreSubmitInfo decoded{};
    decoded.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    decoded.semaphore = d->decodeTimeline;
    decoded.value = d->decodeAwaited;
    decoded.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    waits.push(decoded);
    d->decodeWaited = d->decodeAwaited;
}

PrGpuFence commandsSubmit(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    gpuSharedSubmitted(c);
    // The application has ended its native command buffer, so the end of the work goes in a command buffer of the
    // device's own, which is submitted after it.
    VkCommandBuffer native = c->buffer;
    if (c->native) {
        c->buffer = c->slot.buffer;
        beginBuffer(d, c->buffer);
    }
    endWork(d, c);
    d->vk.EndCommandBuffer(c->buffer);

    prMutexLock(&d->mutex);
    VkCommandBufferSubmitInfo buffers[3] = {};
    uint32_t bufferCount = 0;
    if (d->uploads.count != 0 && slotTake(d, &c->upload)) {
        beginBuffer(d, c->upload.buffer);
        vulkanUploadsRecord(d, c, c->upload.buffer);
        d->vk.EndCommandBuffer(c->upload.buffer);
        buffers[bufferCount].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        buffers[bufferCount++].commandBuffer = c->upload.buffer;
    }
    if (c->native) {
        buffers[bufferCount].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
        buffers[bufferCount++].commandBuffer = native;
    }
    buffers[bufferCount].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    buffers[bufferCount++].commandBuffer = c->buffer;

    c->fence = ++d->issued;
    if (c->upload.pool != VK_NULL_HANDLE)
        gpuSharedStagingSubmitted(&d->staging, c->fence);
    RawArray<VkSemaphoreSubmitInfo> waits;
    RawArray<VkSemaphoreSubmitInfo> signals;
    takeDecodeWait(d, waits);
    VkSemaphoreSubmitInfo timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    timeline.semaphore = d->timeline;
    timeline.value = c->fence;
    timeline.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    signals.push(timeline);
    for (uint32_t i = 0; i < c->presents.count; ++i) {
        const VulkanPresent& present = c->presents.data[i];
        VkSemaphoreSubmitInfo acquired{};
        acquired.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        acquired.semaphore = present.acquired;
        acquired.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        waits.push(acquired);
        VkSemaphoreSubmitInfo rendered{};
        rendered.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        rendered.semaphore = present.swapChain->images.data[present.image].rendered;
        rendered.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        signals.push(rendered);
    }
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = waits.count;
    submit.pWaitSemaphoreInfos = waits.data;
    submit.commandBufferInfoCount = bufferCount;
    submit.pCommandBufferInfos = buffers;
    submit.signalSemaphoreInfoCount = signals.count;
    submit.pSignalSemaphoreInfos = signals.data;
    if (!d->lost.load())
        vulkanCheck(d, d->vk.QueueSubmit2(d->queue, 1, &submit, VK_NULL_HANDLE));
    waits.reset();
    signals.reset();
    vulkanSwapChainPresentAll(d, c);
    PrGpuFence fence = c->fence;
    vulkanPend(d, c);
    prMutexUnlock(&d->mutex);
    return fence;
}

void reportSpans(VulkanDevice* d, VulkanCommands* c, bool lost);

// Submits no command buffer in place of the recorded work, only the signal of the timeline at the command buffer's
// fence, so that what the recording holds is retired as after a submission. The uploads wait for the next submission,
// and the functions that wait for the command buffer are called during the cancel.
void commandsCancel(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    gpuSharedSubmitted(c);
    PR_ASSERT(c->presents.count == 0 && "a command buffer that presents is submitted");
    c->cancelled = true;
    if (!c->native)
        d->vk.EndCommandBuffer(c->buffer);
    // The functions learn of the cancel during it.
    for (uint32_t i = 0; i < c->done.count; ++i)
        c->done.data[i].done(c->done.data[i].context, PrGpuOutcome_Cancelled, 0);
    c->done.clear();
    if (c->spansDone.count != 0)
        reportSpans(d, c, true);
    c->spansDone.clear();
    prMutexLock(&d->mutex);
    c->fence = ++d->issued;
    VkSemaphoreSubmitInfo timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    timeline.semaphore = d->timeline;
    timeline.value = c->fence;
    timeline.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    RawArray<VkSemaphoreSubmitInfo> waits;
    takeDecodeWait(d, waits);
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = waits.count;
    submit.pWaitSemaphoreInfos = waits.data;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &timeline;
    if (!d->lost.load())
        vulkanCheck(d, d->vk.QueueSubmit2(d->queue, 1, &submit, VK_NULL_HANDLE));
    waits.reset();
    vulkanPend(d, c);
    prMutexUnlock(&d->mutex);
}

void* commandsStream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer, uint64_t* offset) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    uint32_t slot = 0;
    uint8_t* bytes = streamTake(d, c, size, gpuSharedStreamAlignment(d, usage), &slot, offset);
    buffer->id = slot;
    if (bytes != nullptr)
        return bytes;
    // The device has no memory left, so it is lost, and the bytes go to scratch memory that the GPU never reads.
    d->lost.store(true);
    buffer->id = 0;
    *offset = 0;
    if (c->scratch.count < size)
        c->scratch.resize(uint32_t(size));
    return c->scratch.data;
}

void commandsSetPush(PrGpuCommands* commands, const void* data, uint32_t size) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    if (size != 0)
        d->vk.CmdPushConstants(c->buffer, d->layout, VK_SHADER_STAGE_ALL, 0, alignUp(size, 4u), data);
    changed(c, PrGpuNativeStateFlag_Push);
}

void commandsSetUniforms(PrGpuCommands* commands, const void* data, uint32_t size) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    uint32_t slot = 0;
    uint64_t offset = 0;
    uint32_t bytesSize = size != 0 ? size : 16;
    uint64_t alignment = d->limits.minUniformBufferOffsetAlignment > 16 ? d->limits.minUniformBufferOffsetAlignment : 16;
    uint8_t* bytes = streamTake(d, c, bytesSize, alignment, &slot, &offset);
    if (bytes == nullptr) {
        d->lost.store(true);
        return;
    }
    prMemCopy(bytes, data, size);
    c->uniformBuffer = vulkanResourceAt(d, slot).buffer;
    c->uniformOffset = offset;
    c->uniformSize = bytesSize;
    c->pushDirty[0] = c->pushDirty[1] = true;
}

// Binds a buffer slot, at index `at` of the slots' buffers, from `offset` to the end of the buffer.
void setBufferSlot(PrGpuCommands* commands, uint32_t at, PrGpuBuffer buffer, uint64_t offset) {
    VulkanCommands* c = vulkanCommands(commands);
    VulkanDevice* d = vulkanDevice(c->device);
    c->slots.buffers[at] = VkDescriptorBufferInfo{};
    if (buffer.id != 0)
        c->slots.buffers[at] = VkDescriptorBufferInfo{vulkanResourceAt(d, buffer.id).buffer, offset, VK_WHOLE_SIZE};
    c->pushDirty[0] = c->pushDirty[1] = true;
}

void commandsSetBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    setBufferSlot(commands, slot, buffer, offset);
}

void commandsSetRwBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    setBufferSlot(commands, kVulkanBufferSlots + slot, buffer, offset);
}

// A Texture slot reads the texture's sampled view in the layout of its shader reads.
void commandsSetTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler) {
    VulkanCommands* c = vulkanCommands(commands);
    VulkanDevice* d = vulkanDevice(c->device);
    c->slots.textures[slot] = VkDescriptorImageInfo{};
    if (texture.id != 0) {
        const VulkanResource& r = vulkanResourceAt(d, texture.id);
        VkImageLayout layout = vulkanTextureLayout(r, PrGpuAccessFlag_ShaderRead);
        c->slots.textures[slot] = VkDescriptorImageInfo{VK_NULL_HANDLE, r.view, layout};
    }
    c->slots.samplers[slot] = VkDescriptorImageInfo{};
    if (sampler.id != 0)
        c->slots.samplers[slot].sampler = d->samplers[sampler.id].sampler;
    c->pushDirty[0] = c->pushDirty[1] = true;
}

// An RwTexture slot reads and writes the texture's storage view, in the general layout.
void commandsSetRwTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture) {
    VulkanCommands* c = vulkanCommands(commands);
    VulkanDevice* d = vulkanDevice(c->device);
    if (texture.id != 0) {
        const VulkanResource& r = vulkanResourceAt(d, texture.id);
        VkImageView view = r.storage != 0 ? vulkanResourceAt(d, r.storage).view : r.view;
        c->slots.rwTextures[slot] = VkDescriptorImageInfo{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    } else {
        c->slots.rwTextures[slot] = VkDescriptorImageInfo{};
    }
    c->pushDirty[0] = c->pushDirty[1] = true;
}

void commandsSetPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    const VulkanPipeline& p = d->pipelines[pipeline.id];
    PR_ASSERT((p.bindPoint == VK_PIPELINE_BIND_POINT_GRAPHICS) == c->inPass);
    d->vk.CmdBindPipeline(c->buffer, p.bindPoint, p.pipeline);
    c->pipeline = pipeline.id;
    changed(c, PrGpuNativeStateFlag_Pipeline);
}

void commandsDispatch(PrGpuCommands* commands, PrGpuExtent groups) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    flushPush(d, c, 1);
    d->vk.CmdDispatch(c->buffer, groups.width, groups.height, groups.depth);
}

void commandsDispatchIndirect(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    flushPush(d, c, 1);
    d->vk.CmdDispatchIndirect(c->buffer, vulkanResourceAt(d, buffer.id).buffer, offset);
}

void commandsCopyBuffer(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset,
        PrGpuBuffer target, uint64_t targetOffset, uint64_t size) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VkBufferCopy copy{sourceOffset, targetOffset, size};
    d->vk.CmdCopyBuffer(vulkanCommands(commands)->buffer, vulkanResourceAt(d, source.id).buffer,
        vulkanResourceAt(d, target.id).buffer, 1, &copy);
}

// The subresource of a copy into or out of `r`, and the offset and extent of its texels.
VkImageSubresourceLayers layersOf(const VulkanResource& r, const PrGpuTextureRegion& region) {
    bool is3d = r.textureDesc.kind == PrGpuTextureKind_3d;
    VkImageSubresourceLayers layers{};
    layers.aspectMask = (r.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0 ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : r.aspect;
    layers.mipLevel = r.firstLevel + region.level;
    layers.baseArrayLayer = r.firstLayer + (is3d ? 0 : region.firstLayer);
    layers.layerCount = is3d ? 1 : region.extent.depth;
    return layers;
}

VkOffset3D offsetOf(const VulkanResource& r, const PrGpuTextureRegion& region) {
    bool is3d = r.textureDesc.kind == PrGpuTextureKind_3d;
    return VkOffset3D{int32_t(region.x), int32_t(region.y), is3d ? int32_t(region.z) : 0};
}

VkExtent3D extentOf(const VulkanResource& r, const PrGpuTextureRegion& region) {
    bool is3d = r.textureDesc.kind == PrGpuTextureKind_3d;
    return VkExtent3D{region.extent.width, region.extent.height, is3d ? region.extent.depth : 1};
}

void commandsCopyTexture(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    const VulkanResource& from = vulkanResourceAt(d, source.id);
    const VulkanResource& to = vulkanResourceAt(d, target.id);
    VkImageCopy copy{};
    copy.srcSubresource = layersOf(from, *sourceRegion);
    copy.srcOffset = offsetOf(from, *sourceRegion);
    copy.dstSubresource = layersOf(to, *targetRegion);
    copy.dstOffset = offsetOf(to, *targetRegion);
    copy.extent = extentOf(from, *sourceRegion);
    d->vk.CmdCopyImage(vulkanCommands(commands)->buffer, from.image,
        vulkanTextureLayout(from, PrGpuAccessFlag_CopyRead), to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
}

VkBufferImageCopy bufferCopyOf(const VulkanResource& texture, const PrGpuTextureRegion& region, uint64_t offset,
        uint32_t rowBytes, uint32_t layerBytes) {
    PrGpuFormatBlock block = prGpuFormatBlock(texture.textureDesc.format);
    VkBufferImageCopy copy{};
    copy.bufferOffset = offset;
    copy.bufferRowLength = rowBytes / block.bytes * block.width;
    copy.bufferImageHeight = layerBytes != 0 ? layerBytes / rowBytes * block.height : 0;
    copy.imageSubresource = layersOf(texture, region);
    copy.imageOffset = offsetOf(texture, region);
    copy.imageExtent = extentOf(texture, region);
    return copy;
}

void commandsCopyBufferToTexture(PrGpuCommands* commands, PrGpuBuffer source,
        uint64_t sourceOffset, uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target,
        const PrGpuTextureRegion* targetRegion) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    const VulkanResource& to = vulkanResourceAt(d, target.id);
    VkBufferImageCopy copy = bufferCopyOf(to, *targetRegion, sourceOffset, rowBytes, layerBytes);
    d->vk.CmdCopyBufferToImage(vulkanCommands(commands)->buffer, vulkanResourceAt(d, source.id).buffer, to.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
}

void commandsCopyTextureToBuffer(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
        uint32_t layerBytes) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    const VulkanResource& from = vulkanResourceAt(d, source.id);
    VkBufferImageCopy copy = bufferCopyOf(from, *sourceRegion, targetOffset, rowBytes, layerBytes);
    d->vk.CmdCopyImageToBuffer(vulkanCommands(commands)->buffer, from.image,
        vulkanTextureLayout(from, PrGpuAccessFlag_CopyRead), vulkanResourceAt(d, target.id).buffer, 1, &copy);
}

void commandsOnDone(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context) {
    vulkanCommands(commands)->done.push(VulkanDoneCall{done, context});
}

// A span is timed by a timestamp before its first command and one after its last has finished.
void commandsBeginSpan(PrGpuCommands* commands) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    PR_ASSERT(!c->inSpan);
    if (!c->timed)
        return;
    c->inSpan = true;
    if (c->spanCount < kPrGpuMaxSpans) {
        d->vk.CmdWriteTimestamp2(c->buffer, VK_PIPELINE_STAGE_2_NONE, c->slot.queries,
            kVulkanSpanQueryFirst + 2 * c->spanCount);
    }
}

void commandsEndSpan(PrGpuCommands* commands) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    if (!c->inSpan)
        return;
    c->inSpan = false;
    if (c->spanCount < kPrGpuMaxSpans) {
        d->vk.CmdWriteTimestamp2(c->buffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, c->slot.queries,
            kVulkanSpanQueryFirst + 2 * c->spanCount + 1);
    }
    ++c->spanCount;
}

void commandsOnSpans(PrGpuCommands* commands, PrGpuSpansFn spans, void* PR_NULLABLE context) {
    vulkanCommands(commands)->spansDone.push(VulkanSpansCall{spans, context});
}

void commandsPushGroup(PrGpuCommands* commands, PrStringView name) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    if (d->vk.CmdBeginDebugUtilsLabelEXT == nullptr || d->messenger == VK_NULL_HANDLE)
        return;
    char text[128];
    size_t size = name.size < sizeof(text) - 1 ? name.size : sizeof(text) - 1;
    prMemCopy(text, name.data, size);
    text[size] = '\0';
    VkDebugUtilsLabelEXT label{};
    label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
    label.pLabelName = text;
    d->vk.CmdBeginDebugUtilsLabelEXT(vulkanCommands(commands)->buffer, &label);
}

void commandsPopGroup(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    if (d->vk.CmdEndDebugUtilsLabelEXT != nullptr && d->messenger != VK_NULL_HANDLE)
        d->vk.CmdEndDebugUtilsLabelEXT(vulkanCommands(commands)->buffer);
}

// ---------------------------------------------------------------------------------------------------------------------
// Barriers

void commandsBufferBarrier(PrGpuCommands* commands, PrGpuBuffer buffer, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    Scope source = scopeOf(before);
    Scope target = scopeOf(after);
    VkBufferMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
    barrier.srcStageMask = source.stages;
    barrier.srcAccessMask = writesOf(source.accesses);
    barrier.dstStageMask = target.stages;
    barrier.dstAccessMask = target.accesses;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = vulkanResourceAt(d, buffer.id).buffer;
    barrier.size = VK_WHOLE_SIZE;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(vulkanCommands(commands)->buffer, &dependency);
}

// The image subresources of a texture or view that `s` names, where zero levels or layers mean every one after the
// first.
VkImageSubresourceRange rangeOf(const VulkanResource& r, PrGpuSubresources s) {
    bool is3d = r.textureDesc.kind == PrGpuTextureKind_3d;
    VkImageSubresourceRange range{};
    range.aspectMask = r.aspect;
    range.baseMipLevel = r.firstLevel + s.firstLevel;
    range.levelCount = s.levels != 0 ? s.levels : r.textureDesc.levels - s.firstLevel;
    range.baseArrayLayer = is3d ? 0 : r.firstLayer + s.firstLayer;
    range.layerCount = is3d ? 1 : (s.layers != 0 ? s.layers : r.textureDesc.extent.depth - s.firstLayer);
    return range;
}

void commandsTextureBarrier(PrGpuCommands* commands, PrGpuTexture texture,
        PrGpuSubresources subresources, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    const VulkanResource& r = vulkanResourceAt(d, texture.id);
    Scope source = scopeOf(before);
    Scope target = scopeOf(after);
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = source.stages;
    barrier.srcAccessMask = writesOf(source.accesses);
    barrier.dstStageMask = target.stages;
    barrier.dstAccessMask = target.accesses;
    barrier.oldLayout = vulkanTextureLayout(r, before);
    barrier.newLayout = vulkanTextureLayout(r, after & ~uint32_t(PrGpuAccessFlag_Discard));
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = r.image;
    barrier.subresourceRange = rangeOf(r, subresources);
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(vulkanCommands(commands)->buffer, &dependency);
}

void commandsGlobalBarrier(PrGpuCommands* commands, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    Scope source = scopeOf(before);
    Scope target = scopeOf(after);
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = source.stages;
    barrier.srcAccessMask = writesOf(source.accesses);
    barrier.dstStageMask = target.stages;
    barrier.dstAccessMask = target.accesses;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(vulkanCommands(commands)->buffer, &dependency);
}

// ---------------------------------------------------------------------------------------------------------------------
// Acceleration structures

VkDeviceAddress bufferAddress(VulkanDevice* d, uint32_t slot) {
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = vulkanResourceAt(d, slot).buffer;
    return d->vk.GetBufferDeviceAddress(d->device, &info);
}

// The geometries of a bottom level's build, in `out`, which has room for `count`, and their triangle counts.
void bottomLevelGeometries(VulkanDevice* d, const PrGpuTriangles* geometries, uint32_t count,
        VkAccelerationStructureGeometryKHR* out, uint32_t* triangles) {
    for (uint32_t i = 0; i < count; i++) {
        const PrGpuTriangles& g = geometries[i];
        VkAccelerationStructureGeometryKHR& geometry = out[i];
        geometry = VkAccelerationStructureGeometryKHR{};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = g.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        VkAccelerationStructureGeometryTrianglesDataKHR& t = geometry.geometry.triangles;
        t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        t.vertexStride = g.vertexStride;
        t.maxVertex = g.vertexCount > 0 ? g.vertexCount - 1 : 0;
        t.vertexData.deviceAddress = g.vertices.id != 0 ? bufferAddress(d, g.vertices.id) + g.vertexOffset : 0;
        t.indexType = VK_INDEX_TYPE_NONE_KHR;
        triangles[i] = g.vertexCount / 3;
        if (g.indices.id != 0) {
            t.indexType = VK_INDEX_TYPE_UINT32;
            t.indexData.deviceAddress = bufferAddress(d, g.indices.id) + g.indexOffset;
            triangles[i] = g.indexCount / 3;
        }
    }
}

VkAccelerationStructureBuildGeometryInfoKHR buildInfo(VkAccelerationStructureTypeKHR type,
        const VkAccelerationStructureGeometryKHR* geometries, uint32_t count) {
    VkAccelerationStructureBuildGeometryInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    info.type = type;
    // A bottom level is built once and traced many times; a top level is built each frame.
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    if (type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR)
        info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = count;
    info.pGeometries = geometries;
    return info;
}

PrGpuAccelerationSizes sizesOf(VulkanDevice* d, const VkAccelerationStructureBuildGeometryInfoKHR& info, const uint32_t* counts) {
    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    d->vk.GetAccelerationStructureBuildSizesKHR(d->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, counts,
        &sizes);
    // A scratch address is aligned to the device's minimum, which the build's scratch takes on top of its size.
    return PrGpuAccelerationSizes{
        .size = sizes.accelerationStructureSize,
        .scratchSize = sizes.buildScratchSize + d->scratchAlignment - 1,
    };
}

PrGpuAccelerationSizes bottomLevelSizes(PrGpuDevice* device, const PrGpuTriangles* geometries, uint32_t count) {
    VulkanDevice* d = vulkanDevice(device);
    RawArray<VkAccelerationStructureGeometryKHR> descs;
    RawArray<uint32_t> triangles;
    descs.resize(count);
    triangles.resize(count);
    bottomLevelGeometries(d, geometries, count, descs.data, triangles.data);
    PrGpuAccelerationSizes sizes =
        sizesOf(d, buildInfo(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, descs.data, count), triangles.data);
    descs.reset();
    triangles.reset();
    return sizes;
}

VkAccelerationStructureGeometryKHR instancesGeometry(VkDeviceAddress instances) {
    VkAccelerationStructureGeometryKHR geometry{};
    geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geometry.geometry.instances.data.deviceAddress = instances;
    return geometry;
}

PrGpuAccelerationSizes topLevelSizes(PrGpuDevice* device, uint32_t instanceCount) {
    VkAccelerationStructureGeometryKHR geometry = instancesGeometry(0);
    return sizesOf(vulkanDevice(device), buildInfo(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &geometry, 1),
        &instanceCount);
}

uint64_t accelerationStructureHandle(const PrGpuDevice* device, PrGpuBuffer buffer) {
    return vulkanResourceAt(vulkanDevice(const_cast<PrGpuDevice*>(device)), buffer.id).structureAddress;
}

// Orders a build after the writes of the work before it (`before`), or the reads of the structure after it.
void buildBarrier(VulkanDevice* d, VulkanCommands* c, bool before) {
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    if (before) {
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
            VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_2_SHADER_READ_BIT;
    } else {
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    }
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(c->buffer, &dependency);
}

void build(VulkanDevice* d, VulkanCommands* c, PrGpuBuffer target, PrGpuBuffer scratch,
        VkAccelerationStructureBuildGeometryInfoKHR info, const VkAccelerationStructureBuildRangeInfoKHR* ranges) {
    info.dstAccelerationStructure = vulkanResourceAt(d, target.id).structure;
    info.scratchData.deviceAddress = alignUp(bufferAddress(d, scratch.id), uint64_t(d->scratchAlignment));
    buildBarrier(d, c, true);
    d->vk.CmdBuildAccelerationStructuresKHR(c->buffer, 1, &info, &ranges);
    buildBarrier(d, c, false);
}

void commandsBuildBottomLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuTriangles* geometries, uint32_t count) {
    gpuSharedCheckOutsidePass(commands);
    VulkanDevice* d = vulkanDevice(static_cast<GpuSharedCommands*>(commands)->device);
    VulkanCommands* c = vulkanCommands(commands);
    RawArray<VkAccelerationStructureGeometryKHR> descs;
    RawArray<uint32_t> triangles;
    RawArray<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    descs.resize(count);
    triangles.resize(count);
    ranges.resize(count);
    bottomLevelGeometries(d, geometries, count, descs.data, triangles.data);
    for (uint32_t i = 0; i < count; i++)
        ranges.data[i] = VkAccelerationStructureBuildRangeInfoKHR{triangles.data[i], 0, 0, 0};
    build(d, c, target, scratch, buildInfo(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, descs.data, count),
        ranges.data);
    descs.reset();
    triangles.reset();
    ranges.reset();
}

void commandsBuildTopLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuInstance* instances, uint32_t count) {
    gpuSharedCheckOutsidePass(commands);
    VulkanDevice* d = vulkanDevice(static_cast<GpuSharedCommands*>(commands)->device);
    VulkanCommands* c = vulkanCommands(commands);
    uint32_t slot = 0;
    uint64_t offset = 0;
    uint64_t bytes = uint64_t(count > 0 ? count : 1) * sizeof(VkAccelerationStructureInstanceKHR);
    VkAccelerationStructureInstanceKHR* descs =
        reinterpret_cast<VkAccelerationStructureInstanceKHR*>(streamTake(d, c, bytes, 16, &slot, &offset));
    if (descs == nullptr)
        return;
    // Each description is made on the stack and copied whole: the stream may be write-combined memory, which the bit
    // fields' read, modify and write would read back from at the cost of an uncached read each.
    for (uint32_t i = 0; i < count; i++) {
        const PrGpuInstance& instance = instances[i];
        VkAccelerationStructureInstanceKHR desc{};
        prMemCopy(desc.transform.matrix, instance.transform, sizeof(desc.transform.matrix));
        desc.instanceCustomIndex = instance.id & 0xffffffu;
        desc.mask = instance.mask;
        desc.instanceShaderBindingTableRecordOffset = 0;
        desc.flags = 0;
        desc.accelerationStructureReference = vulkanResourceAt(d, instance.bottomLevel.id).structureAddress;
        prMemCopy(&descs[i], &desc, sizeof(desc));
    }
    VkAccelerationStructureGeometryKHR geometry = instancesGeometry(bufferAddress(d, slot) + offset);
    VkAccelerationStructureBuildRangeInfoKHR range{count, 0, 0, 0};
    build(d, c, target, scratch, buildInfo(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &geometry, 1), &range);
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

VkAttachmentLoadOp loadOf(PrGpuLoad load) {
    switch (load) {
        case PrGpuLoad_Clear:
            return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case PrGpuLoad_Discard:
            return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        default:
            return VK_ATTACHMENT_LOAD_OP_LOAD;
    }
}

VkAttachmentStoreOp storeOf(PrGpuStore store) {
    bool keeps = store == PrGpuStore_Keep || store == PrGpuStore_ResolveKeep;
    return keeps ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}

// Sets a pass's viewport to `viewport`, flipped so that clip space has y up.
void setViewport(VulkanDevice* d, VulkanCommands* c, PrRect viewport, float minDepth, float maxDepth) {
    VkViewport v{};
    v.x = viewport.left;
    v.y = viewport.bottom;
    v.width = viewport.right - viewport.left;
    v.height = viewport.top - viewport.bottom;
    v.minDepth = minDepth;
    v.maxDepth = maxDepth;
    d->vk.CmdSetViewport(c->buffer, 0, 1, &v);
}

// Sets the viewport and the scissor to cover a pass of `extent`.
void coverPass(VulkanDevice* d, VulkanCommands* c, PrUVec2 extent) {
    setViewport(d, c, PrRect{0, 0, float(extent.x), float(extent.y)}, 0, 1);
    c->pass.scissor = VkRect2D{{0, 0}, {extent.x, extent.y}};
    d->vk.CmdSetScissor(c->buffer, 0, 1, &c->pass.scissor);
    changed(c, PrGpuNativeStateFlag_Viewport | PrGpuNativeStateFlag_Scissor);
}

// Returns an attachment of a pass of `views` views, over a layer of the attachment's texture for each view.
VkRenderingAttachmentInfo attachmentOf(VulkanDevice* d, const PrGpuAttachment& attachment, PrGpuLoad load, PrGpuStore store,
        uint8_t views) {
    VkRenderingAttachmentInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    info.imageView = vulkanAttachmentView(d, attachment.texture.id, attachment.level, attachment.layer, views);
    info.imageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    info.loadOp = loadOf(load);
    info.storeOp = storeOf(store);
    if ((store == PrGpuStore_Resolve || store == PrGpuStore_ResolveKeep) && attachment.resolve.id != 0) {
        info.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        info.resolveImageView = vulkanAttachmentView(d, attachment.resolve.id, attachment.level, attachment.layer, views);
        info.resolveImageLayout = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    }
    return info;
}

// Begins the rendering of a pass of the device's own over the attachments that it keeps.
void beginRendering(VulkanDevice* d, VulkanCommands* c) {
    VulkanPass& pass = c->pass;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = VkRect2D{{0, 0}, {pass.extent.x, pass.extent.y}};
    info.layerCount = 1;
    info.viewMask = vulkanViewMask(pass.formats.viewCount);
    info.colorAttachmentCount = pass.formats.colorCount;
    info.pColorAttachments = pass.colors;
    info.pDepthAttachment = pass.hasDepth ? &pass.depth : nullptr;
    info.pStencilAttachment = pass.hasStencil ? &pass.stencil : nullptr;
    d->vk.CmdBeginRendering(c->buffer, &info);
}

PrGpuPass* passBegin(PrGpuCommands* commands, const PrGpuPassDesc* desc) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = vulkanCommands(commands);
    gpuSharedPassBegan(c);
    VulkanPass& pass = c->pass;
    pass.localRead = false;
    pass.named = false;
    if (desc->native != nullptr) {
        PR_ASSERT(desc->native->kind == PrGpuNativeTargetKind_Vulkan);
        // The device sets the viewport and the scissor of the application's pass, so the application sets them again
        // after the device's work.
        pass.formats = desc->nativeFormats;
        pass.extent = desc->nativeExtent;
        pass.native = true;
        coverPass(d, c, pass.extent);
        return &pass;
    }
    pass.native = false;
    pass.formats = PrGpuAttachmentFormats{};
    pass.formats.colorCount = desc->colorCount;
    pass.formats.samples = 1;
    pass.formats.viewCount = desc->viewCount;
    uint8_t views = desc->viewCount;
    PrUVec2 extent{0, 0};
    for (uint32_t i = 0; i < desc->colorCount; ++i) {
        const PrGpuAttachment& attachment = desc->color[i];
        const VulkanResource& r = vulkanResourceAt(d, attachment.texture.id);
        pass.colors[i] = attachmentOf(d, attachment, attachment.load, attachment.store, views);
        PrColor clear = desc->clearColor[i];
        pass.colors[i].clearValue.color = VkClearColorValue{{clear.r, clear.g, clear.b, clear.a}};
        pass.formats.color[i] = r.textureDesc.format;
        pass.formats.samples = r.textureDesc.samples;
        extent = PrUVec2{
            r.textureDesc.extent.width >> attachment.level,
            r.textureDesc.extent.height >> attachment.level,
        };
    }
    pass.target = desc->colorCount != 0 ? desc->color[0] : PrGpuAttachment{};
    pass.targetView = desc->colorCount != 0 ? pass.colors[0].imageView : VK_NULL_HANDLE;
    pass.hasDepth = false;
    pass.hasStencil = false;
    if (desc->depthStencil.texture.id != 0) {
        const PrGpuAttachment& attachment = desc->depthStencil;
        const VulkanResource& r = vulkanResourceAt(d, attachment.texture.id);
        pass.depth = attachmentOf(d, attachment, attachment.load, attachment.store, views);
        pass.depth.clearValue.depthStencil = VkClearDepthStencilValue{desc->clearDepth, desc->clearStencil};
        pass.hasDepth = true;
        if ((r.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0) {
            pass.stencil = attachmentOf(d, attachment, desc->stencilLoad, desc->stencilStore, views);
            pass.stencil.clearValue.depthStencil = pass.depth.clearValue.depthStencil;
            pass.hasStencil = true;
        }
        pass.formats.depthStencil = r.textureDesc.format;
        pass.formats.samples = r.textureDesc.samples;
        if (desc->colorCount == 0)
            extent = PrUVec2{
                r.textureDesc.extent.width >> attachment.level,
                r.textureDesc.extent.height >> attachment.level,
            };
    }
    pass.extent = PrUVec2{extent.x != 0 ? extent.x : 1, extent.y != 0 ? extent.y : 1};
    beginRendering(d, c);
    coverPass(d, c, pass.extent);
    pass.named = desc->name.size != 0;
    if (pass.named)
        commandsPushGroup(commands, desc->name);
    return &pass;
}

// Moves the pass's first color attachment between the attachment layout and the layout of local reads, outside the
// rendering. `toLocalRead` gives the direction.
void moveTarget(VulkanDevice* d, VulkanCommands* c, bool toLocalRead) {
    const VulkanResource& r = vulkanResourceAt(d, c->pass.target.texture.id);
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
    barrier.oldLayout = toLocalRead ? VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR;
    barrier.newLayout = toLocalRead ? VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR : VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = r.image;
    barrier.subresourceRange = rangeOf(r,
        PrGpuSubresources{c->pass.target.level, 1, c->pass.target.layer, c->pass.formats.viewCount});
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(c->buffer, &dependency);
}

// Begins the rendering again after a target read ended it. Every attachment loads what the pass drew before.
void resumeRendering(VulkanDevice* d, VulkanCommands* c) {
    VulkanPass& pass = c->pass;
    for (uint32_t i = 0; i < pass.formats.colorCount; ++i)
        pass.colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    pass.depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    pass.stencil.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    beginRendering(d, c);
}

// Prepares a draw that reads its target as an input attachment. The first such draw of the pass moves the target into
// the layout of local reads. Every such draw waits for the writes of the draws before it.
void prepareLocalRead(VulkanDevice* d, VulkanCommands* c) {
    VulkanPass& pass = c->pass;
    if (!pass.localRead) {
        d->vk.CmdEndRendering(c->buffer);
        moveTarget(d, c, true);
        pass.colors[0].imageLayout = VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR;
        resumeRendering(d, c);
        pass.localRead = true;
        c->pushDirty[0] = true;
    }
    VkMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &barrier;
    d->vk.CmdPipelineBarrier2(c->buffer, &dependency);
}

// Prepares a draw that reads its target, which only a device with local read draws.
void prepareTargetRead(VulkanDevice* d, VulkanCommands* c) {
    PR_ASSERT(d->localRead && !c->pass.native && c->pass.formats.colorCount != 0);
    prepareLocalRead(d, c);
}

void passEnd(PrGpuPass* pass) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanPass* p = passOf(pass);
    VulkanCommands* c = commandsOfPass(pass);
    if (p->native) {
        p->native = false;
        gpuSharedPassEnded(c);
        return;
    }
    d->vk.CmdEndRendering(c->buffer);
    if (p->localRead)
        moveTarget(d, c, false);
    p->localRead = false;
    if (p->named)
        commandsPopGroup(c);
    gpuSharedPassEnded(c);
}

// Hands the pass's command buffer to a native draw, within the pass's rendering, then binds the device's set again if
// it has one of its own, covers the pass with the viewport and the scissor, and leaves the pass's pipeline and root
// data unset. An application's pass reports every state as changed, since the native draw may have changed any of it.
void passNativeDraw(PrGpuPass* pass, PrGpuNativeTargetKind, PrGpuNativeDrawFn draw, void* PR_NULLABLE context) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    PrGpuNativeTarget target{
        .kind = PrGpuNativeTargetKind_Vulkan,
        .vulkan = {.commandBuffer = c->buffer, .pipelineLayout = reinterpret_cast<uint64_t>(d->layout)},
    };
    draw(context, &target);
    if (d->ownsDescriptors && d->bindless)
        d->vk.CmdBindDescriptorSets(c->buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, d->layout, VulkanSet_Bindless, 1, &d->set,
            0, nullptr);
    coverPass(d, c, c->pass.extent);
    c->pipeline = 0;
    c->slots = VulkanSlots{};
    c->pushDirty[0] = c->pushDirty[1] = true;
    changed(c, PrGpuNativeStateFlags(~0u));
}

PrGpuNativeStateFlags nativeStateSync(PrGpuCommands* commands) {
    VulkanCommands* c = vulkanCommands(commands);
    PrGpuNativeStateFlags flags = c->changed;
    c->changed = 0;
    return flags;
}

void passSetViewport(PrGpuPass* pass, PrRect viewport, float minDepth, float maxDepth) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanCommands* c = commandsOfPass(pass);
    setViewport(vulkanDevice(device), c, viewport, minDepth, maxDepth);
    changed(c, PrGpuNativeStateFlag_Viewport);
}

void passSetScissor(PrGpuPass* pass, PrIRect scissor) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanCommands* c = commandsOfPass(pass);
    PrUVec2 extent = c->pass.extent;
    int32_t left = scissor.left < 0 ? 0 : scissor.left;
    int32_t top = scissor.top < 0 ? 0 : scissor.top;
    int32_t right = scissor.right > int32_t(extent.x) ? int32_t(extent.x) : scissor.right;
    int32_t bottom = scissor.bottom > int32_t(extent.y) ? int32_t(extent.y) : scissor.bottom;
    VkRect2D rect{{left, top}, {right > left ? uint32_t(right - left) : 0, bottom > top ? uint32_t(bottom - top) : 0}};
    c->pass.scissor = rect;
    vulkanDevice(device)->vk.CmdSetScissor(c->buffer, 0, 1, &rect);
    changed(c, PrGpuNativeStateFlag_Scissor);
}

void passSetBlendConstant(PrGpuPass* pass, PrColor constant) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanCommands* c = commandsOfPass(pass);
    float values[4] = {constant.r, constant.g, constant.b, constant.a};
    vulkanDevice(device)->vk.CmdSetBlendConstants(c->buffer, values);
    changed(c, PrGpuNativeStateFlag_BlendConstant);
}

void passSetStencilReference(PrGpuPass* pass, uint8_t reference) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanCommands* c = commandsOfPass(pass);
    vulkanDevice(device)->vk.CmdSetStencilReference(c->buffer, VK_STENCIL_FACE_FRONT_AND_BACK, reference);
    changed(c, PrGpuNativeStateFlag_StencilReference);
}

void passSetIndexBuffer(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, bool wide) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    d->vk.CmdBindIndexBuffer(c->buffer, vulkanResourceAt(d, buffer.id).buffer, offset,
        wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    changed(c, PrGpuNativeStateFlag_IndexBuffer);
}

void passSetVertexBuffer(PrGpuPass* pass, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    VkBuffer vertices = vulkanResourceAt(d, buffer.id).buffer;
    VkDeviceSize at = offset;
    d->vk.CmdBindVertexBuffers(c->buffer, slot, 1, &vertices, &at);
    changed(c, PrGpuNativeStateFlag_VertexBuffers);
}

// Prepares a draw: the target read of a pipeline that reads its target, and the push descriptors.
void prepareDraw(VulkanDevice* d, VulkanCommands* c) {
    if (c->pipeline != 0 && d->pipelines[c->pipeline].readsTarget)
        prepareTargetRead(d, c);
    flushPush(d, c, 0);
}

void passDraw(PrGpuPass* pass, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
        uint32_t firstInstance) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    prepareDraw(d, c);
    d->vk.CmdDraw(c->buffer, vertexCount, instanceCount, firstVertex, firstInstance);
}

void passDrawIndexed(PrGpuPass* pass, uint32_t indexCount, uint32_t instanceCount,
        uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    prepareDraw(d, c);
    d->vk.CmdDrawIndexed(c->buffer, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
}

// Calls `draw` with runs of `count` draws: all of them at once, or one at a time on a device that reads only one draw
// from a buffer in a call.
template <typename Draw>
void indirectCalls(const VulkanDevice* d, uint32_t count, Draw draw) {
    if (d->enabled.features.features.multiDrawIndirect) {
        draw(0, count);
        return;
    }
    for (uint32_t i = 0; i < count; ++i)
        draw(i, 1);
}

void passDrawIndirect(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    prepareDraw(d, c);
    VkBuffer draws = vulkanResourceAt(d, buffer.id).buffer;
    indirectCalls(d, count, [&](uint32_t first, uint32_t calls) {
        d->vk.CmdDrawIndirect(c->buffer, draws, offset + uint64_t(first) * stride, calls, stride);
    });
}

void passDrawIndexedIndirect(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(pass)->commands->device;
    VulkanDevice* d = vulkanDevice(device);
    VulkanCommands* c = commandsOfPass(pass);
    prepareDraw(d, c);
    VkBuffer draws = vulkanResourceAt(d, buffer.id).buffer;
    indirectCalls(d, count, [&](uint32_t first, uint32_t calls) {
        d->vk.CmdDrawIndexedIndirect(c->buffer, draws, offset + uint64_t(first) * stride, calls, stride);
    });
}

// Calls the functions that take the times of a command buffer's spans. A lost device or a cancelled command buffer
// reports none.
void reportSpans(VulkanDevice* d, VulkanCommands* c, bool lost) {
    uint32_t count = min(c->spanCount, uint32_t(kPrGpuMaxSpans));
    PrGpuSpanTime* times = allocArray<PrGpuSpanTime>(count + 1);
    uint64_t* ticks = allocArray<uint64_t>(2 * size_t(count) + 1);
    prMemZero(times, sizeof(PrGpuSpanTime) * (count + 1));
    bool read = !lost && count != 0 && d->vk.GetQueryPoolResults(d->device, c->slot.queries, kVulkanSpanQueryFirst, 2 * count,
        sizeof(uint64_t) * 2 * count, ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
    if (read) {
        uint64_t origin = UINT64_MAX;
        for (uint32_t i = 0; i < count; ++i)
            origin = min(origin, ticks[2 * i]);
        double period = double(d->limits.timestampPeriod) * 1e-9;
        for (uint32_t i = 0; i < count; ++i) {
            if (ticks[2 * i + 1] < ticks[2 * i])
                continue;
            times[i] = PrGpuSpanTime{
                .begin = double(ticks[2 * i] - origin) * period,
                .end = double(ticks[2 * i + 1] - origin) * period,
                .busy = double(ticks[2 * i + 1] - ticks[2 * i]) * period,
            };
        }
    }
    for (const VulkanSpansCall& call : c->spansDone.span())
        call.spans(call.context, lost ? nullptr : times, lost ? 0 : count);
    prMemoryFree(ticks);
    prMemoryFree(times);
}

// Retires a command buffer that its timeline has reached: reports its time, then recycles what it held.
void retire(VulkanDevice* d, VulkanCommands* c, bool lost) {
    double seconds = 0;
    if (c->timed && !lost && !c->cancelled) {
        uint64_t ticks[2] = {};
        VkResult result = d->vk.GetQueryPoolResults(d->device, c->slot.queries, 0, 2, sizeof(ticks), ticks,
            sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
        if (result == VK_SUCCESS && ticks[1] >= ticks[0])
            seconds = double(ticks[1] - ticks[0]) * double(d->limits.timestampPeriod) * 1e-9;
    }
    for (uint32_t i = 0; i < c->done.count; ++i)
        c->done.data[i].done(c->done.data[i].context, PrGpuOutcome_Done, seconds);
    if (c->spansDone.count != 0)
        reportSpans(d, c, lost);

    prMutexLock(&d->mutex);
    d->vk.ResetCommandPool(d->device, c->slot.pool, 0);
    d->freeCommandSlots.push(c->slot);
    if (c->upload.pool != VK_NULL_HANDLE) {
        d->vk.ResetCommandPool(d->device, c->upload.pool, 0);
        d->freeCommandSlots.push(c->upload);
    }
    for (uint32_t i = 0; i < c->chunks.count; ++i) {
        VulkanStreamChunk chunk = c->chunks.data[i];
        if (chunk.size == kStreamChunkBytes)
            d->freeChunks.push(chunk);
        else
            vulkanRetire(d, VulkanRetired{VulkanRetireKind_Slot, chunk.slot, 0});
    }
    for (VkDescriptorPool pool : c->slotPools.span()) {
        d->vk.ResetDescriptorPool(d->device, pool, 0);
        d->freeSlotPools.push(pool);
    }
    c->slotPools.count = 0;
    c->slotSetsLeft = 0;
    gpuSharedStagingCollect(&d->staging, c->fence);
    d->openSerials.removeFirst(c->serial);
    c->chunks.count = 0;
    c->done.count = 0;
    c->spansDone.count = 0;
    c->presents.count = 0;
    d->freeCommands.push(c);
    vulkanRetireDone(d);
    prMutexUnlock(&d->mutex);
}

// The functions of the device's objects.
constexpr PrGpuCommands kCommandsFunctions = {
    .deviceFn = gpuSharedCommandsDevice,
    .submitFn = commandsSubmit,
    .cancelFn = commandsCancel,
    .streamFn = commandsStream,
    .setPushFn = commandsSetPush,
    .setUniformsFn = commandsSetUniforms,
    .setPipelineFn = commandsSetPipeline,
    .setBufferFn = commandsSetBuffer,
    .setRwBufferFn = commandsSetRwBuffer,
    .setTextureFn = commandsSetTexture,
    .setRwTextureFn = commandsSetRwTexture,
    .dispatchFn = commandsDispatch,
    .dispatchIndirectFn = commandsDispatchIndirect,
    .copyBufferFn = commandsCopyBuffer,
    .copyTextureFn = commandsCopyTexture,
    .copyBufferToTextureFn = commandsCopyBufferToTexture,
    .copyTextureToBufferFn = commandsCopyTextureToBuffer,
    .generateMipmapsFn = gpuSharedGenerateMipmaps,
    .onDoneFn = commandsOnDone,
    .pushGroupFn = commandsPushGroup,
    .popGroupFn = commandsPopGroup,
    .bufferBarrierFn = commandsBufferBarrier,
    .textureBarrierFn = commandsTextureBarrier,
    .globalBarrierFn = commandsGlobalBarrier,
    .nativeStateSyncFn = nativeStateSync,
    .passBeginFn = passBegin,
    .beginSpanFn = commandsBeginSpan,
    .endSpanFn = commandsEndSpan,
    .onSpansFn = commandsOnSpans,
    .buildBottomLevelFn = commandsBuildBottomLevel,
    .buildTopLevelFn = commandsBuildTopLevel,
};

constexpr PrGpuPass kPassFunctions = {
    .commandsFn = gpuSharedPassCommands,
    .formatsFn = gpuSharedPassFormats,
    .extentFn = gpuSharedPassExtent,
    .endFn = passEnd,
    .nativeDrawFn = passNativeDraw,
    .setViewportFn = passSetViewport,
    .setScissorFn = passSetScissor,
    .setBlendConstantFn = passSetBlendConstant,
    .setStencilReferenceFn = passSetStencilReference,
    .setIndexBufferFn = passSetIndexBuffer,
    .setVertexBufferFn = passSetVertexBuffer,
    .drawFn = passDraw,
    .drawIndexedFn = passDrawIndexed,
    .drawIndirectFn = passDrawIndirect,
    .drawIndexedIndirectFn = passDrawIndexedIndirect,
};

// Waits until the timeline reaches `fence` or the device is lost. The wait is in slices, and between them the timeline
// is read, because a driver may report a loss from one call and not from a wait that is under way. A validating device
// reports a fence that the timeline has not reached after kStallSlices, once, with what the timeline has reached: a
// submission that the driver accepted and never completes leaves no other trace.
void waitForFence(VulkanDevice* d, PrGpuFence fence) {
    constexpr uint64_t kSliceNanoseconds = 1000000000;
    constexpr uint32_t kStallSlices = 10;
    VkSemaphoreWaitInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    info.semaphoreCount = 1;
    info.pSemaphores = &d->timeline;
    info.pValues = &fence;
    for (uint32_t slices = 1; !d->lost.load(); ++slices) {
        VkResult result = d->vk.WaitSemaphores(d->device, &info, kSliceNanoseconds);
        if (result != VK_TIMEOUT) {
            vulkanCheck(d, result);
            return;
        }
        uint64_t reached = 0;
        result = d->vk.GetSemaphoreCounterValue(d->device, d->timeline, &reached);
        if (result != VK_SUCCESS) {
            vulkanCheck(d, result);
            return;
        }
        if (slices == kStallSlices && d->messenger != VK_NULL_HANDLE)
            vulkanLogStall(reached, fence, kStallSlices);
    }
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Shared

void vulkanPend(VulkanDevice* d, VulkanCommands* c) {
    prMutexLock(&d->doneMutex);
    d->pending.push(c);
    prConditionSignal(&d->pendingSignal);
    prMutexUnlock(&d->doneMutex);
}

void vulkanUploadsSubmit(VulkanDevice* d) {
    if (d->uploads.count == 0)
        return;
    VulkanCommandSlot slot{};
    if (!slotTake(d, &slot)) {
        // The device has no memory left for a command buffer, so it is lost, and the uploads are dropped.
        d->lost.store(true);
        d->uploads.count = 0;
        return;
    }
    VulkanCommands* c = commandsTake(d);
    c->slot = slot;
    c->buffer = slot.buffer;
    c->timed = false;
    beginBuffer(d, c->buffer);
    vulkanUploadsRecord(d, c, c->buffer);
    d->vk.EndCommandBuffer(c->buffer);
    c->fence = ++d->issued;
    gpuSharedStagingSubmitted(&d->staging, c->fence);
    VkCommandBufferSubmitInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    buffer.commandBuffer = c->buffer;
    VkSemaphoreSubmitInfo timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    timeline.semaphore = d->timeline;
    timeline.value = c->fence;
    timeline.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    RawArray<VkSemaphoreSubmitInfo> waits;
    takeDecodeWait(d, waits);
    VkSubmitInfo2 submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = waits.count;
    submit.pWaitSemaphoreInfos = waits.data;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &buffer;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &timeline;
    if (!d->lost.load())
        vulkanCheck(d, d->vk.QueueSubmit2(d->queue, 1, &submit, VK_NULL_HANDLE));
    waits.reset();
    vulkanPend(d, c);
}

void vulkanWaitForDecode(VulkanDevice* d, uint64_t value) {
    prMutexLock(&d->mutex);
    if (value > d->decodeAwaited)
        d->decodeAwaited = value;
    prMutexUnlock(&d->mutex);
}

VkCommandBuffer vulkanCommandBuffer(PrGpuCommands* commands) {
    return vulkanCommands(commands)->buffer;
}

void vulkanCompletionRun(void* PR_NULLABLE context) {
    VulkanDevice* d = static_cast<VulkanDevice*>(context);
    prMutexLock(&d->doneMutex);
    for (;;) {
        while (d->pending.count == 0 && !d->stopping)
            prConditionWait(&d->pendingSignal, &d->doneMutex);
        if (d->pending.count == 0)
            break;
        VulkanCommands* c = d->pending.data[0];
        d->pending.erase(0);
        prMutexUnlock(&d->doneMutex);
        waitForFence(d, c->fence);
        PrGpuFence fence = c->fence;
        retire(d, c, d->lost.load());
        prMutexLock(&d->doneMutex);
        if (d->reached.load() < fence)
            d->reached.store(fence);
        prConditionBroadcast(&d->reachedSignal);
    }
    prMutexUnlock(&d->doneMutex);
}

void vulkanCommandsReset(VulkanDevice* d) {
    for (uint32_t i = 0; i < d->freeCommands.count; ++i) {
        VulkanCommands* c = d->freeCommands.data[i];
        c->chunks.reset();
        c->slotPools.reset();
        c->done.reset();
        c->spansDone.reset();
        c->presents.reset();
        c->scratch.reset();
        prMemoryFree(c);
    }
    d->freeCommands.reset();
    for (uint32_t i = 0; i < d->freeCommandSlots.count; ++i) {
        VulkanCommandSlot& slot = d->freeCommandSlots.data[i];
        if (slot.pool != VK_NULL_HANDLE)
            d->vk.DestroyCommandPool(d->device, slot.pool, nullptr);
        d->vk.DestroyQueryPool(d->device, slot.queries, nullptr);
    }
    d->freeCommandSlots.reset();
    for (VkDescriptorPool pool : d->freeSlotPools.span())
        d->vk.DestroyDescriptorPool(d->device, pool, nullptr);
    d->freeSlotPools.reset();
    d->freeChunks.reset();
}

void vulkanCommandsFunctions(VulkanDevice* d) {
    d->isCompleteFn = isComplete;
    d->waitFn = wait;
    d->waitIdleFn = waitIdle;
    d->commandsBeginFn = commandsBegin;
    d->bottomLevelSizesFn = bottomLevelSizes;
    d->topLevelSizesFn = topLevelSizes;
    d->accelerationStructureHandleFn = accelerationStructureHandle;
}

} // namespace pr_impl

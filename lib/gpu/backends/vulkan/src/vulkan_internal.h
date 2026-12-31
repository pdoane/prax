// The Vulkan GPU backend's state, shared by its sources.
//
// The backend loads the system's Vulkan loader when it creates a device, and calls Vulkan through a table of functions
// that it loads for that device, so that devices of different drivers coexist and nothing links to an SDK.
//
// A resource's id is its slot in the bindless array of mutable descriptors, and a sampler's id its slot in the array of
// samplers. The device's tables are indexed by slot, and never move while other threads read them. A slot is reused
// only once every command buffer that could have used it is done.
//
// Every submission goes to the device's one queue and signals its timeline semaphore with the next fence. A thread of
// the device's own waits for each command buffer in turn, then runs its callbacks, recycles what it held, and raises
// the count of fences reached, so that a fence is reached only after its callbacks have run.

#pragma once

#include "pr/atomic.h"
#include "pr/gpu_backend.h"
#include "pr/gpu_vulkan.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

#include "gpu/backends/shared/src/gpu_shared_device.h"
#include "gpu/backends/shared/src/gpu_shared_ranges.h"
#include "gpu/backends/shared/src/gpu_shared_upload.h"
#include "gpu/backends/vulkan/src/vulkan_features.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The functions that the backend calls, by their names without the vk prefix: those that the loader gives, then those
// of the instance and those of the device.
#define PR_VULKAN_GLOBAL_FUNCTIONS(X) \
    X(CreateInstance) \
    X(EnumerateInstanceExtensionProperties) \
    X(EnumerateInstanceLayerProperties) \
    X(EnumerateInstanceVersion)

// The functions that the instance gives.
#define PR_VULKAN_INSTANCE_FUNCTIONS(X) \
    X(CreateDebugUtilsMessengerEXT) \
    X(CreateDevice) \
    X(DestroyDebugUtilsMessengerEXT) \
    X(DestroyInstance) \
    X(DestroySurfaceKHR) \
    X(EnumerateDeviceExtensionProperties) \
    X(EnumeratePhysicalDevices) \
    X(GetDeviceProcAddr) \
    X(GetPhysicalDeviceFeatures2) \
    X(GetPhysicalDeviceFormatProperties) \
    X(GetPhysicalDeviceImageFormatProperties2) \
    X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceProperties) \
    X(GetPhysicalDeviceProperties2) \
    X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties2) \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(GetPhysicalDeviceSurfaceFormatsKHR) \
    X(GetPhysicalDeviceSurfacePresentModesKHR) \
    X(GetPhysicalDeviceSurfaceSupportKHR) \
    X(SetDebugUtilsObjectNameEXT)

// The functions that the device gives.
#define PR_VULKAN_DEVICE_FUNCTIONS(X) \
    X(AllocateCommandBuffers) \
    X(AllocateDescriptorSets) \
    X(AllocateMemory) \
    X(BeginCommandBuffer) \
    X(BindBufferMemory) \
    X(BindImageMemory) \
    X(CmdBeginDebugUtilsLabelEXT) \
    X(CmdBeginRendering) \
    X(CmdBindDescriptorSets) \
    X(CmdBindIndexBuffer) \
    X(CmdBindVertexBuffers) \
    X(CmdBindPipeline) \
    X(CmdCopyBuffer) \
    X(CmdCopyBufferToImage) \
    X(CmdCopyImage) \
    X(CmdCopyImageToBuffer) \
    X(CmdDispatch) \
    X(CmdDispatchIndirect) \
    X(CmdDraw) \
    X(CmdDrawIndexed) \
    X(CmdDrawIndexedIndirect) \
    X(CmdDrawIndirect) \
    X(CmdEndDebugUtilsLabelEXT) \
    X(CmdEndRendering) \
    X(CmdFillBuffer) \
    X(CmdPipelineBarrier2) \
    X(CmdPushConstants) \
    X(CmdResetQueryPool) \
    X(CmdSetBlendConstants) \
    X(CmdSetScissor) \
    X(CmdSetStencilReference) \
    X(CmdSetViewport) \
    X(CmdWriteTimestamp2) \
    X(CreateBuffer) \
    X(CreateCommandPool) \
    X(CreateComputePipelines) \
    X(CreateDescriptorPool) \
    X(CreateDescriptorSetLayout) \
    X(CreateGraphicsPipelines) \
    X(CreateImage) \
    X(CreateImageView) \
    X(CreatePipelineCache) \
    X(CreatePipelineLayout) \
    X(CreateQueryPool) \
    X(CreateSampler) \
    X(CreateSemaphore) \
    X(CreateShaderModule) \
    X(DestroyBuffer) \
    X(DestroyCommandPool) \
    X(DestroyDescriptorPool) \
    X(DestroyDescriptorSetLayout) \
    X(DestroyDevice) \
    X(DestroyImage) \
    X(DestroyImageView) \
    X(DestroyPipeline) \
    X(DestroyPipelineCache) \
    X(DestroyPipelineLayout) \
    X(DestroyQueryPool) \
    X(DestroySampler) \
    X(DestroySemaphore) \
    X(DestroyShaderModule) \
    X(DeviceWaitIdle) \
    X(EndCommandBuffer) \
    X(FreeMemory) \
    X(GetBufferDeviceAddress) \
    X(GetBufferMemoryRequirements2) \
    X(GetDeviceQueue) \
    X(GetImageMemoryRequirements2) \
    X(GetPipelineCacheData) \
    X(GetQueryPoolResults) \
    X(GetSemaphoreCounterValue) \
    X(MapMemory) \
    X(QueueSubmit2) \
    X(QueueWaitIdle) \
    X(ResetCommandPool) \
    X(ResetDescriptorPool) \
    X(UpdateDescriptorSets) \
    X(WaitSemaphores)

// The functions that the device's extensions give, with their extensions. A device loads those of the extensions that
// it enables.
#define PR_VULKAN_DEVICE_EXTENSION_FUNCTIONS(X) \
    X(KHR_acceleration_structure, CmdBuildAccelerationStructuresKHR) \
    X(KHR_acceleration_structure, CreateAccelerationStructureKHR) \
    X(KHR_acceleration_structure, DestroyAccelerationStructureKHR) \
    X(KHR_acceleration_structure, GetAccelerationStructureBuildSizesKHR) \
    X(KHR_acceleration_structure, GetAccelerationStructureDeviceAddressKHR) \
    X(KHR_push_descriptor, CmdPushDescriptorSetKHR) \
    X(KHR_swapchain, AcquireNextImageKHR) \
    X(KHR_swapchain, CreateSwapchainKHR) \
    X(KHR_swapchain, DestroySwapchainKHR) \
    X(KHR_swapchain, GetSwapchainImagesKHR) \
    X(KHR_swapchain, QueuePresentKHR)

// Declares a member of VulkanFunctions.
#define PR_VULKAN_MEMBER(name) PFN_vk##name name;
#define PR_VULKAN_EXTENSION_MEMBER(extension, name) PFN_vk##name name;

// The Vulkan functions of one device. A function of an extension that the device lacks is null.
struct VulkanFunctions {
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
    PR_VULKAN_GLOBAL_FUNCTIONS(PR_VULKAN_MEMBER)
    PR_VULKAN_INSTANCE_FUNCTIONS(PR_VULKAN_MEMBER)
    PR_VULKAN_DEVICE_FUNCTIONS(PR_VULKAN_MEMBER)
    PR_VULKAN_DEVICE_EXTENSION_FUNCTIONS(PR_VULKAN_EXTENSION_MEMBER)
};

// The member declarations end with VulkanFunctions.
#undef PR_VULKAN_MEMBER
#undef PR_VULKAN_EXTENSION_MEMBER

// The sets of the pipeline layout, as pr/gpu.slang and cmake/shader_library.cmake place them. Set 0 is empty, because
// Slang keeps it for registers that no binding names.
enum {
    VulkanSet_Push = 1,             // the uniform buffer and the target that a draw reads, as push descriptors
    VulkanSet_Bindless = 2,         // the samplers at binding 0, and the mutable descriptors at binding 2
    VulkanSet_Count,
};
typedef uint32_t VulkanSet;

// The bindings of the bindless set.
enum {
    VulkanBinding_Samplers = 0,
    VulkanBinding_Resources = 2,
};
typedef uint32_t VulkanBinding;

// The number of slots of each kind, which keeps the push set within the 32 descriptors that every device pushes.
constexpr uint32_t kVulkanBufferSlots = 4;
constexpr uint32_t kVulkanRwBufferSlots = 4;
constexpr uint32_t kVulkanTextureSlots = 8;
constexpr uint32_t kVulkanRwTextureSlots = 4;

// The bindings of the push set, as pr/gpu.slang places them. A Texture slot is a sampled image and its sampler, at two
// bindings.
enum {
    VulkanPushBinding_Uniforms = 0,
    VulkanPushBinding_Target = 1,
    VulkanPushBinding_Buffers = 2,
    VulkanPushBinding_RwBuffers = VulkanPushBinding_Buffers + kVulkanBufferSlots,
    VulkanPushBinding_Textures = VulkanPushBinding_RwBuffers + kVulkanRwBufferSlots,
    VulkanPushBinding_RwTextures = VulkanPushBinding_Textures + 2 * kVulkanTextureSlots,
    VulkanPushBinding_Count = VulkanPushBinding_RwTextures + kVulkanRwTextureSlots,
};
typedef uint32_t VulkanPushBinding;

// The resources bound to a command buffer's slots, as they are pushed. A null buffer, view or sampler is unbound.
struct VulkanSlots {
    VkDescriptorBufferInfo buffers[kVulkanBufferSlots + kVulkanRwBufferSlots];
    VkDescriptorImageInfo textures[kVulkanTextureSlots];
    VkDescriptorImageInfo samplers[kVulkanTextureSlots];
    VkDescriptorImageInfo rwTextures[kVulkanRwTextureSlots];
};

// The size of the stream's chunks. A larger allocation takes a chunk of its own.
constexpr uint32_t kStreamChunkBytes = 1u << 20;

// The frames that a swap chain has in flight.
constexpr uint32_t kSwapChainFrames = 2;

// Where the memory of a buffer or an image comes from.
enum {
    VulkanMemorySource_None,
    VulkanMemorySource_Application,     // the application's functions (PrGpuVulkanOptions::allocate)
    VulkanMemorySource_Dedicated,       // an allocation of the device's for this resource alone
    VulkanMemorySource_Block,           // a range of a block of one of the device's pools
    VulkanMemorySource_Imported,        // an allocation over memory that another API shares, for this image alone
};
typedef uint8_t VulkanMemorySource;

// What a pool's blocks hold. Buffers and images have pools of their own, so that no buffer shares a page of
// bufferImageGranularity with an image. So have the buffers that the CPU maps, whose blocks are mapped whole.
enum {
    VulkanMemoryContent_Buffer,
    VulkanMemoryContent_MappedBuffer,
    VulkanMemoryContent_Image,
    VulkanMemoryContent_Count,
};
typedef uint8_t VulkanMemoryContent;

// The memory of one buffer or image: bytes of a VkDeviceMemory from `offset`.
struct VulkanMemory {
    VkDeviceMemory memory;
    uint64_t offset;
    uint64_t size;
    uint8_t* mapped;            // the bytes, for memory that the CPU maps, or null
    VulkanMemorySource source;
    uint8_t type;               // the memory type, for memory of the device's
    VulkanMemoryContent content;
    GpuSharedRangeIndex range;  // in the pool's ranges, for a range of a block
};

// A block of a pool: one allocation that the pool places many resources in.
struct VulkanMemoryBlock {
    VkDeviceMemory memory;      // null for an entry that holds no block
    uint64_t size;
    uint8_t* mapped;            // the block's bytes, in a pool of mapped buffers, or null
    uint32_t resources;         // the resources placed in the block
};

// The blocks of one memory type that hold one kind of content, and their ranges.
struct VulkanMemoryPool {
    GpuSharedRanges ranges;
    RawArray<VulkanMemoryBlock> blocks;     // by the block of a range
    uint64_t bytes;                         // of the blocks

    // The block that holds no resource and is kept, and the free range of its bytes, or UINT32_MAX and None.
    uint32_t emptyBlock;
    GpuSharedRangeIndex emptyRange;
};

// An image and its memory, held by the texture that made it and by each view of it, and freed with the last of them.
// The image of a swap chain or of the application is not the device's to free.
//
// An image over memory that another API shares (PrGpuNativeTextureKind_Win32Handle) is only sampled, and stays in the
// general layout, which every access of it takes, so that the other API writes it again without a transition.
struct VulkanImage {
    VkImage image;
    VulkanMemory memory;
    uint32_t references;
    bool owned;
    bool shared;
    PrGpuReleaseFn PR_NULLABLE release; // called when an adopted image's last reference is released
    void* PR_NULLABLE releaseContext;
};

// The kinds of a slot of the bindless array.
enum {
    VulkanSlotKind_Free,
    VulkanSlotKind_Buffer,
    VulkanSlotKind_Texture,
    VulkanSlotKind_StorageView,     // the storage view of the texture at `owner`
};
typedef uint8_t VulkanSlotKind;

// A view of a texture as an attachment, made when a pass first uses that level and those layers: one layer for each
// view of the pass.
struct VulkanAttachmentView {
    uint8_t level;
    uint16_t layer;
    uint8_t layers;
    VkImageView view;
};

// Returns the view mask of a pass or a pipeline of `views` views: none for one view, which draws without multiview.
inline uint32_t vulkanViewMask(uint8_t views) {
    return views > 1 ? (1u << views) - 1 : 0;
}

// A slot of the bindless array, and what it holds.
struct VulkanResource {
    VulkanSlotKind kind;
    bool wrapped;               // adopted; owned by its creator
    uint32_t owner;             // for a storage view, the texture; otherwise zero
    uint32_t storage;           // a texture's storage slot, or zero
    VulkanMemory memory;        // the memory of a buffer that the device made
    VkBuffer buffer;
    PrGpuBufferDesc bufferDesc;
    VkAccelerationStructureKHR structure;   // what a buffer of PrGpuBufferUsageFlag_AccelerationStructure holds
    VkDeviceAddress structureAddress;
    VulkanImage* PR_NULLABLE held;  // a texture's image, which the texture holds a reference to
    VkImage image;
    VkImageView view;           // the sampled view of a texture, or the storage view of a storage slot
    VkImageAspectFlags aspect;
    PrGpuTextureDesc textureDesc;
    uint8_t firstLevel;         // the level and layer of the image that a view starts at
    uint16_t firstLayer;
    bool presentable;           // an image of a swap chain, which alone takes the layout of a present
    RawArray<VulkanAttachmentView> attachments;

    // The textures of a planar texture's planes, which go with it. A planar texture has no views of its own, and each
    // plane's texture views its plane of the same image (`aspect`).
    uint32_t planes[3];

    // An adopted buffer's release callback, called once it is freed.
    PrGpuReleaseFn PR_NULLABLE release;
    void* PR_NULLABLE releaseContext;
};

// A sampler, by its slot.
struct VulkanSampler {
    VkSampler sampler;
};

// A pipeline, by its id less one.
struct VulkanPipeline {
    VkPipeline pipeline;
    VkPipelineBindPoint bindPoint;
    PrGpuExtent groupSize;
    bool readsTarget;
};

// A chunk of the stream: memory that the GPU reads and the CPU writes, with a slot of the bindless array.
struct VulkanStreamChunk {
    uint32_t slot;
    VkBuffer buffer;
    uint8_t* mapped;
    uint32_t size;
};

// A block of the staging's memory, which the shared staging names by its index in the device's pages.
struct VulkanStagingPage {
    VkBuffer buffer;
    VulkanMemory memory;
};

// What an upload does to its target.
enum {
    VulkanUploadKind_Copy,          // copies from the staging's open block into a buffer or a texture
    VulkanUploadKind_Fill,          // fills a new buffer with zeros
    VulkanUploadKind_Initialize,    // moves a new texture into the layout of shader reads
    VulkanUploadKind_Acquire,       // acquires a texture that another API shares from the external queue family
};
typedef uint8_t VulkanUploadKind;

// An upload that waits for the batch of uploads to record it.
struct VulkanUpload {
    VulkanUploadKind kind;
    uint64_t offset;            // in the staging's open block
    uint32_t target;            // a buffer's or a texture's slot
    uint64_t targetOffset;      // in a buffer
    uint64_t size;              // the bytes, for a buffer
    PrGpuTextureRegion region;  // for a texture
};

// The kinds of what is retired.
enum {
    VulkanRetireKind_Slot,          // a buffer or texture, by its slot
    VulkanRetireKind_Pipeline,      // by its id
};
typedef uint8_t VulkanRetireKind;

// Something to free once every command buffer begun before it was retired is done, and the uploads that write into it
// are copied. A command buffer begun after it cannot use it, except to copy those uploads, which then hold it too.
struct VulkanRetired {
    VulkanRetireKind kind;
    uint32_t index;
    uint64_t serial;            // the serial of the first command buffer begun after it
};

// A callback to call once a command buffer is done.
struct VulkanDoneCall {
    PrGpuDoneFn done;
    void* PR_NULLABLE context;
};

// A function that a command buffer calls with the times of its spans once it is done.
struct VulkanSpansCall {
    PrGpuSpansFn spans;
    void* PR_NULLABLE context;
};

// The timestamps of a command buffer's query pool: its start and end, then the start and end of each span.
constexpr uint32_t kVulkanSpanQueryFirst = 2;
constexpr uint32_t kVulkanQueryCount = kVulkanSpanQueryFirst + 2 * kPrGpuMaxSpans;

// A command pool and its command buffer, with a query pool that times its work and its spans, reused once the work is
// done.
struct VulkanCommandSlot {
    VkCommandPool pool;
    VkCommandBuffer buffer;
    VkQueryPool queries;
};

// A pass that a command buffer records, the device's own or one that the application has open. A pass of the device's
// own keeps its attachments, so that it can end its rendering and begin it again when a draw reads its target.
struct VulkanPass : GpuSharedPass {
    VkRenderingAttachmentInfo colors[kPrGpuMaxColorAttachments];
    VkRenderingAttachmentInfo depth;
    VkRenderingAttachmentInfo stencil;
    bool hasDepth;
    bool hasStencil;
    PrGpuAttachment target;         // the first color attachment, which a draw that reads the target reads
    VkImageView targetView;
    VkRect2D scissor;               // the scissor of the draws, which bounds the copy of the target
    bool localRead;                 // true once the first color attachment is in the layout of local reads
    bool named;                     // true if the pass opened a group of commands for debuggers
};

// The swap chain, which a present names before it is defined.
struct VulkanSwapChain;

// A present that a command buffer's submission waits and signals for.
struct VulkanPresent {
    VulkanSwapChain* swapChain;
    uint32_t image;
    VkSemaphore acquired;
};

// A command buffer: the state of its recording, and what it holds until it is done.
struct VulkanCommands : GpuSharedCommands {
    VulkanCommandSlot slot;         // the device's own, which ends a command buffer that records into the application's
    VkCommandBuffer buffer;
    uint64_t serial;
    uint64_t fence;                 // the value on the command buffer's timeline, once submitted
    bool timed;
    bool cancelled;                 // ended by prGpuCommandsCancel, whose submission runs none of its work

    // The state of draws and dispatches: the pipeline, and the push descriptors, pushed for each bind point when a draw
    // or dispatch first uses them.
    uint32_t pipeline;
    VkBuffer uniformBuffer;
    uint64_t uniformOffset;
    uint32_t uniformSize;
    VulkanSlots slots;
    bool pushDirty[2];              // for graphics and compute

    // The pools of the slots' descriptor sets on a device that does not push them, the last of which has `slotSetsLeft`
    // more.
    RawArray<VkDescriptorPool> slotPools;
    uint32_t slotSetsLeft;

    PrGpuNativeStateFlags changed;  // the state that the device changed since the last sync

    // The stream: the chunks that the command buffer took, the last of which it fills.
    RawArray<VulkanStreamChunk> chunks;
    uint64_t streamUsed;

    RawArray<VulkanDoneCall> done;
    RawArray<VulkanSpansCall> spansDone;
    uint32_t spanCount;                // the spans begun, each timed up to kPrGpuMaxSpans
    bool inSpan;
    RawArray<VulkanPresent> presents;
    VulkanCommandSlot upload;          // the command buffer that copies the uploads ahead of this one, if any
    RawArray<uint8_t> scratch;         // the stream's bytes once the device is lost, which the GPU never reads
    VulkanPass pass;

};

// A shader library, and the module of each of its entry points. A module is null where the device lacks a feature that
// its code needs. `readsHandles` says whether the entry point reaches a variable of the bindless set.
struct VulkanModule {
    VkShaderModule module;
    bool readsHandles;
};
struct VulkanLibrary : GpuSharedLibrary {
    VulkanModule* modules;          // by entry point
};

// An image of a swap chain, the texture that wraps it, and the semaphore that its present waits for.
struct VulkanSwapImage {
    VkImage image;
    uint32_t slot;
    VkSemaphore rendered;           // signalled by the submission that presents the image
};

// A swap chain, and the frames in flight that use its images.
struct VulkanSwapChain : GpuSharedSwapChain {
    VkSurfaceKHR nativeSurface;     // null once a lost surface is closed, until an acquire opens another
    bool surfaceLost;               // Vulkan reported it, and the next acquire closes the surface
    VkSwapchainKHR swapChain;
    VkFormat format;
    VkColorSpaceKHR space;
    VkPresentModeKHR presentMode;
    VkCompositeAlphaFlagBitsKHR compositeAlpha;
    VkImageUsageFlags usage;
    VkExtent2D extent;              // the extent that the last acquire asked for, which the images may clamp
    RawArray<VulkanSwapImage> images;
    VkSemaphore PR_NULLABLE acquired[kSwapChainFrames]; // used in turn, one for each frame in flight
    PrGpuFence frameFences[kSwapChainFrames];           // the fence of the frame that last used each of `acquired`
    uint32_t frame;
    uint32_t current;               // the acquired image, or UINT32_MAX
    bool waited;
};

// The pipelines that the driver compiled, which a file keeps from one run to the next (vulkan_pipeline_cache.h).
struct VulkanPipelineCache {
    PrRawString path;               // of the file, or empty for no cache
    VkPipelineCache cache;
    uint64_t written;               // the hash of the data that the file holds

    // `mutex` guards what follows: the thread that writes the file, started with the first pipeline, whether a pipeline
    // came since it last looked, and `signal`, which wakes it for one or to stop.
    PrMutex mutex;
    PrCondition signal;
    PrThread writer;
    bool running;
    bool changed;
    bool stopping;
};

// A device: its Vulkan objects, its tables of resources and pipelines, and its timelines.
struct VulkanDevice : GpuSharedDevice {
    // The options that the initialization reads, and the copy of the application's descriptors that they point to.
    PrGpuVulkanOptions options;
    PrGpuVulkanDescriptors descriptors;

    VulkanFunctions vk;
    void* PR_NULLABLE loader;
    bool ownsInstance;
    bool ownsDevice;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t queueFamily;

    // The queue that decodes video (pr/gpu_video.h), its family, and the codec operations that it decodes, or none.
    // Submissions to it hold `decodeLock`, as its decoders submit from the threads that they are used on, and each
    // signals `decodeTimeline` with the next `decodeIssued`, so that the values rise in the order of the submissions.
    VkQueue decodeQueue;
    uint32_t decodeQueueFamily;
    VkVideoCodecOperationFlagsKHR decodeOperations;
    PrMutex decodeLock;
    VkSemaphore decodeTimeline;
    uint64_t decodeIssued;

    // The value of `decodeTimeline` that the next submission to `queue` waits for, where a decoded picture is handed
    // over (vulkanWaitForDecode), and the value that a submission waited for last. Guarded by `mutex`.
    uint64_t decodeAwaited;
    uint64_t decodeWaited;
    VkDebugUtilsMessengerEXT messenger;
    Atomic<bool> lost;
    char adapter[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    VkPhysicalDeviceLimits limits;
    VkPhysicalDeviceMemoryProperties memoryProperties;

    // The extensions and features that the device was created with, by the backend or the application.
    VulkanExtensionFlags instanceExtensions;
    VulkanExtensionFlags extensions;
    VulkanExtensionFlags withheldExtensions;    // which the device takes its adapter to lack
    VulkanFeatures enabled;
    bool localRead;                 // true if a draw reads its target as an input attachment
    bool importsShared;             // imports the memory of textures that Direct3D shares by handle
    bool importsSharedPlanar;       // and of those of planar formats
    bool bindless;                  // has PrGpuFeatureFlag_Bindless
    bool rayQuery;                  // has PrGpuFeatureFlag_RayQuery, so memory and buffers have device addresses
    uint32_t scratchAlignment;      // of an acceleration structure build's scratch, with PrGpuFeatureFlag_RayQuery

    // The application's functions for device memory, or null if the device allocates all of its memory.
    PrGpuVulkanAllocateFn PR_NULLABLE allocate;
    PrGpuVulkanFreeFn PR_NULLABLE free;
    void* PR_NULLABLE memoryContext;

    // The device's own memory: a pool for each memory type and content, made when first used, and what the device holds
    // in all. `memoryMutex` guards them. A thread that holds `mutex` too takes `memoryMutex` second.
    PrMutex memoryMutex;
    VulkanMemoryPool* PR_NULLABLE pools[VK_MAX_MEMORY_TYPES][VulkanMemoryContent_Count];
    PrGpuVulkanMemoryInfo memoryInfo;

    // The bindless set and the pipeline layout, the application's or the device's own.
    bool ownsDescriptors;
    VkDescriptorPool descriptorPool;
    VkDescriptorSetLayout emptyLayout;
    VkDescriptorSetLayout pushLayout;
    VkDescriptorSetLayout setLayout;
    VkDescriptorSet set;
    VkPipelineLayout layout;
    VulkanPipelineCache pipelineCache;
    uint32_t firstResource;
    uint32_t resourceCount;
    uint32_t firstSampler;
    uint32_t samplerCount;

    // Guards everything below.
    PrMutex mutex;
    GpuSharedTable<VulkanResource> resources;   // by slot
    GpuSharedTable<VulkanSampler> samplers;     // by slot
    GpuSharedTable<VulkanPipeline> pipelines;
    RawArray<VulkanStreamChunk> freeChunks;
    RawArray<VulkanCommandSlot> freeCommandSlots;
    RawArray<VkDescriptorPool> freeSlotPools;
    RawArray<VulkanCommands*> freeCommands;
    RawArray<VulkanStagingPage> pages;             // by index; a page with no buffer is free
    GpuSharedStaging staging;
    RawArray<VulkanUpload> uploads;                // waiting for the batch of uploads to be submitted
    RawArray<VulkanRetired> retired;
    RawArray<uint64_t> openSerials;                // of the command buffers begun and not yet done
    uint64_t nextSerial;
    uint64_t issued;                            // the fence of the last submission

    // The timeline that submissions signal.
    VkSemaphore timeline;

    // The command buffers that wait for their timeline, in the order of their fences, and the thread that retires them.
    // `doneMutex` guards them, `stopping` and raising `reached`. `pendingSignal` wakes the thread for a new command
    // buffer or to stop, and `reachedSignal` wakes the threads that wait for a fence.
    PrMutex doneMutex;
    RawArray<VulkanCommands*> pending;
    PrCondition pendingSignal;
    PrCondition reachedSignal;
    Atomic<uint64_t> reached;                   // the fence of the last command buffer that is retired
    PrThread completion;
    bool running;                   // the completion thread has started
    bool stopping;
};

// Returns the resource in `slot`, which must hold one.
inline VulkanResource& vulkanResourceAt(VulkanDevice* d, uint32_t slot) {
    return d->resources[slot];
}
inline const VulkanResource& vulkanResourceAt(const VulkanDevice* d, uint32_t slot) {
    return d->resources[slot];
}

// Returns the usage that every buffer of the device has for builds of acceleration structures, which read buffers by
// their addresses and use them as scratch.
inline VkBufferUsageFlags vulkanAddressUsage(const VulkanDevice* d) {
    if (!d->rayQuery)
        return 0;
    return VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
}

// Return the backend's state behind the interface's objects.
inline VulkanDevice* vulkanDevice(PrGpuDevice* device) {
    return static_cast<VulkanDevice*>(device);
}
inline const VulkanDevice* vulkanDevice(const PrGpuDevice* device) {
    return static_cast<const VulkanDevice*>(device);
}
inline VulkanCommands* vulkanCommands(PrGpuCommands* commands) {
    return static_cast<VulkanCommands*>(commands);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

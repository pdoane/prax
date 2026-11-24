// The Vulkan GPU backend.
//
// The backend needs Vulkan 1.3 with dynamic rendering, synchronization2, timeline semaphores, descriptor indexing and
// the demotion of fragments to helper invocations, with mutable descriptors and push descriptors.
//
// A pipeline that reads its target reads it through dynamic rendering local read if the device has it. Otherwise the
// pipeline samples a copy of the target. The backend makes the copy before each draw that uses such a pipeline, so each
// of those draws ends the rendering and begins it again. The two kinds of device run different SPIR-V, and a shader
// library holds code for both.
//
// The backend allocates device memory in blocks and places its buffers and textures in them, so the number of resources
// is not bounded by the number of allocations that a device allows. A large resource, or one that the device asks to be
// alone, has an allocation of its own.
//
// The native objects cross this header as untyped pointers or 64-bit integers, and native enumerations as integers. A
// caller casts them to their Vulkan types, such as `VkDevice` and `VkImageLayout`.
//
// Shaders reach resources through the layout that the shader libraries are compiled for:
//
// - Sets 0 and 1 are empty.
// - Set 2 is the bindless set. Binding 0 is an array of samplers, and binding 2 an array of mutable descriptors that
//   holds every buffer and image, updated after it is bound. A handle is an index into one of the arrays.
// - Set 3 holds push descriptors. Binding 0 is the uniform buffer of a draw or a dispatch. Binding 1 is the input
//   attachment that a pipeline that reads its target reads, for the fragment stage, on a device with local read, which
//   is the only kind that reads the target (PrGpuFeatureFlag_TargetReads). The slots follow, for every stage. Slot n of
//   each kind has the five bindings from 2 + 5n: its Buffer slot and its RwBuffer slot, as storage buffers, its Texture
//   slot, as a sampled image and then its sampler, and its RwTexture slot, as a storage image.
// - Push constants are kPrGpuMaxPushBytes at offset zero, readable by every stage.
//
// Each pipeline has a layout of its own, whose set 3 holds only the bindings that its library declares
// (PrGpuShaderSlot) and the target if the pipeline reads it. Sets 0 to 2 and the push constants are the same in every
// pipeline's layout, so they stay bound from one pipeline to the next. Slots that a command buffer binds are kept
// across pipelines, and each draw or dispatch pushes those that its pipeline declares.
//
// Vulkan limits the descriptors of one push set (maxPushDescriptors), and at least 32 is all that most devices allow. A
// pipeline's push set holds its uniform buffer, the target if it reads it, one descriptor for each Buffer, RwBuffer and
// RwTexture slot, and two for each Texture slot. The creation of a pipeline whose push set would hold more fails with
// Limit. So a device of 32 holds a pipeline of 15 Texture slots alone, below the slots tier's 16 (pr/gpu.h), and a
// pipeline's Texture slots leave fewer for the other kinds. The device reports each kind alone (PrGpuSlotLimits).
//
// A swap chain for SDR holds Bgra8 in sRGB. One for HDR or wide gamut holds linear scRGB, Rgba16F in SrgbLinear, where
// the surface takes it, and otherwise HDR10, Rgb10A2 in Rec2100Pq, where the surface takes that, and otherwise SDR.
//
// An application that brings its own device shares three things with the backend, so that the backend's work runs
// inside the application's frames without rebinding anything:
//
// - Descriptors. The application's bindless set holds the backend's descriptors, in ranges of its arrays that the
//   application gives the backend. Binding a second set in the middle of a pass would stall many GPUs, so the backend
//   never binds a set on a command buffer that it shares with the application.
// - The pipeline layout. The backend makes each pipeline's layout over the application's layout of its bindless set, so
//   that a set that the application binds at set 2 with a layout of the same sets 0 to 2 and push constants stays
//   bound across the backend's draws. The application's sets 0 and 1 are empty.
// - Memory. The backend allocates device memory through the application's functions, so that the application's budget
//   and residency cover it.
//
// A command buffer records into the application's when PrGpuCommandsOptions::native is the application's
// VkCommandBuffer, which is recording and outside any render pass. The application records its own work around the
// backend's, binds its descriptor set and pipeline layout for the backend's draws and dispatches, and ends the
// VkCommandBuffer. The application then submits it with prGpuCommandsSubmit, which submits it to the device's queue
// (prGpuVulkanQueue), never with vkQueueSubmit. A pass of the application's is the dynamic rendering instance that the
// application has begun in that command buffer.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Allocates and frees device memory for the backend's buffers and textures: `size` bytes aligned to `alignment`, of a
// device-local memory type in `memoryTypeBits`, as a VkMemoryRequirements gives them. The allocation returns its
// VkDeviceMemory and the offset of the bytes within it, and false if no memory is left. The functions are called from
// any thread. The memory that the application's processor maps, for uploads, the stream and readback, the backend
// allocates itself.
typedef bool (*PrGpuVulkanAllocateFn)(void* PR_NULLABLE context, uint64_t size, uint64_t alignment,
    uint32_t memoryTypeBits, uint64_t* memory, uint64_t* offset);
typedef void (*PrGpuVulkanFreeFn)(void* PR_NULLABLE context, uint64_t memory, uint64_t offset);

// The application's bindless set and its layout, and the ranges of the set's arrays that the backend writes. Slots
// outside the ranges belong to the application. The first slot of each range is never a handle, so that zero stays no
// resource, and the backend takes no more of a range than the options' limits allow.
typedef struct PrGpuVulkanDescriptors {
    uint64_t set;                   // the application's VkDescriptorSet, bound at set 2 on each of its command buffers
    uint64_t setLayout;             // the set's VkDescriptorSetLayout, laid out as the backend's bindless set
    uint32_t firstResource;
    uint32_t resourceCount;
    uint32_t firstSampler;
    uint32_t samplerCount;
} PrGpuVulkanDescriptors;

// The Vulkan objects that a device is created over. With every object null, the backend creates an instance and a
// device on the system's first discrete adapter, or its first adapter if none is discrete.
typedef struct PrGpuVulkanOptions {
    void* PR_NULLABLE instance;             // the application's VkInstance
    void* PR_NULLABLE physicalDevice;       // the application's VkPhysicalDevice
    void* PR_NULLABLE device;               // the application's VkDevice, created with prGpuVulkanDeviceFeatures
    void* PR_NULLABLE queue;                // a VkQueue that the backend submits its own command buffers to
    uint32_t queueFamily;

    // True if the application's device enabled VK_KHR_dynamic_rendering_local_read and its dynamicRenderingLocalRead
    // feature. An application enables them if the adapter has them.
    bool localRead;

    // The application's descriptors, required with the application's device. Null `allocate` makes the backend allocate
    // memory itself.
    const PrGpuVulkanDescriptors* PR_NULLABLE descriptors;
    PrGpuVulkanAllocateFn PR_NULLABLE allocate;
    PrGpuVulkanFreeFn PR_NULLABLE free;
    void* PR_NULLABLE memoryContext;

    // Picks an adapter for a device that the backend creates, by the order in which the system lists them. -1 picks the
    // first discrete adapter.
    int32_t adapter;

    // Enables the validation layer on an instance that the backend creates, and writes its messages to the standard
    // error. The layer must be installed, as the Vulkan SDK installs it. Without it, the instance is created without
    // the layer.
    bool validation;

    // Creates a device without PrGpuFeatureFlag_Bindless, which refuses a pipeline whose entry point reaches a resource
    // by handle. The device still writes its descriptors into the bindless set, which its shaders do not read.
    bool slotsOnly;

    // Lowers the descriptors of a pipeline's push set below the adapter's maxPushDescriptors, so that a test sees the
    // device that the number describes. Zero takes the adapter's. A value above the adapter's takes the adapter's.
    uint32_t maxPushDescriptors;

    // The device's creation runs on `pool`, or during the call if it is null. `ready` is called once the creation is
    // done (PrGpuDeviceOptions).
    PrTaskPool* PR_NULLABLE pool;
    PrGpuDeviceReadyFn PR_NULLABLE ready;
    void* PR_NULLABLE readyContext;

    // The objects that the device holds at once (PrGpuDeviceOptions).
    PrGpuDeviceLimits limits;
} PrGpuVulkanOptions;

// Returns the default options: a device that the backend creates on the first discrete adapter, with the default limits
// (prGpuDeviceLimitsDefault), without validation. The environment variable PR_VULKAN_DEBUG overrides that: 1 turns the
// layer on, and 0 turns it off. prGpuDeviceCreate turns the layer on where its options ask for validation.
// PR_VULKAN_ADAPTER picks an adapter by its index.
PrGpuVulkanOptions prGpuVulkanOptionsDefault(void);

// Creates a device over Vulkan, as prGpuDeviceCreate does. Null `options` means the defaults. Its creation fails with
// NotSupported if the system has no Vulkan loader or no adapter, or the adapter lacks a feature that the backend needs.
PrGpuDevice* prGpuVulkanCreate(const PrGpuVulkanOptions* PR_NULLABLE options);

// Returns the number of validation messages of error severity that the device's instance has reported. Always zero
// without the validation layer. Tests check it after each case.
uint32_t prGpuVulkanValidationErrors(const PrGpuDevice* device);

// The device memory that a device allocated itself, which leaves out what the application's functions gave it.
typedef struct PrGpuVulkanMemoryInfo {
    uint32_t allocations;       // VkDeviceMemory objects, which a device limits (maxMemoryAllocationCount)
    uint64_t allocatedBytes;    // the bytes of those allocations
    uint64_t usedBytes;         // the bytes of them that buffers and textures occupy
} PrGpuVulkanMemoryInfo;

// Returns the device's memory as it is now. Safe from any thread.
PrGpuVulkanMemoryInfo prGpuVulkanMemoryInfo(const PrGpuDevice* device);

// Returns the device extensions that an application enables on a device that it creates for the backend, and a chain of
// Vulkan feature structures, starting with a VkPhysicalDeviceFeatures2, to pass to vkCreateDevice. The strings and the
// chain live as long as the process. An application that enables more features adds its own structures to a copy of the
// chain. Local read is one of those features (PrGpuVulkanOptions::localRead).
uint32_t prGpuVulkanDeviceExtensions(const char* PR_NONNULL const* PR_NULLABLE* PR_NONNULL out);
const void* prGpuVulkanDeviceFeatures(void);

// Return the native objects behind the device and its resources, each valid while it lives: the VkInstance, the
// VkPhysicalDevice, the VkDevice, the VkQueue that the device submits to, and a buffer's VkBuffer. A texture's VkImage
// is its native object (PrGpuNativeKind_Vulkan).
void* prGpuVulkanInstance(const PrGpuDevice* device);
void* prGpuVulkanPhysicalDevice(const PrGpuDevice* device);
void* prGpuVulkanDevice(const PrGpuDevice* device);
void* prGpuVulkanQueue(const PrGpuDevice* device);
uint64_t prGpuVulkanBuffer(const PrGpuDevice* device, PrGpuBuffer buffer);

// The native objects of PrGpuNativeKind_Vulkan. A texture's object is its VkImage (uint64_t), which is valid while the
// texture lives. A pass's object is the command buffer that the pass records into, within the pass's rendering, and the
// layout of the device's sets before the push set, with which the device binds the bindless set and sets push
// constants. A native draw (prGpuPassNativeDraw) records its own work into that command buffer with that layout while
// the device records the draw, and both are valid only during the draw. A native draw leaves the rendering open. It
// binds no descriptor set at the sets that the device binds, unless it binds the same set.
typedef struct PrGpuVulkanNativePass {
    uint64_t commandBuffer;     // VkCommandBuffer
    uint64_t pipelineLayout;    // VkPipelineLayout
} PrGpuVulkanNativePass;

// Returns the loader's vkGetInstanceProcAddr that the device calls Vulkan through, as a PFN_vkGetInstanceProcAddr, for
// an application that has no loader of its own.
void* prGpuVulkanGetInstanceProcAddr(const PrGpuDevice* device);

// Wraps the application's VkImage or VkBuffer in a texture or buffer of the device, with handles, so that the backend's
// work reads or writes it. The application keeps ownership of the native object, which must outlive the wrapper. `desc`
// describes the native object as the application created it.
PrStatus prGpuVulkanTextureWrap(PrGpuDevice* device, uint64_t image, const PrGpuTextureDesc* desc, PrGpuTexture* out);
PrStatus prGpuVulkanBufferWrap(PrGpuDevice* device, uint64_t buffer, const PrGpuBufferDesc* desc, PrGpuBuffer* out);

// Returns the VkImageLayout that a texture has in `access`, for an application that moves its own images into the
// accesses that the backend's work expects.
uint32_t prGpuVulkanLayout(PrGpuAccessFlags access);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

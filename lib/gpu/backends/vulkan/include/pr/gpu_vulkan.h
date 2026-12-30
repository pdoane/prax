// The Vulkan GPU backend.
//
// The backend requires Vulkan 1.3 with dynamic rendering, synchronization2, timeline semaphores and
// demote-to-helper-invocation. A device has PrGpuFeatureFlag_Bindless where the adapter also has descriptor indexing
// and mutable descriptors. Slots are bound as push descriptors, or with descriptor sets on an adapter without them.
//
// A pipeline that reads its render target uses dynamic rendering local read if the device supports it. Otherwise the
// pipeline samples a copy of the target. The backend makes the copy before each draw that uses such a pipeline, which
// ends the rendering and begins it again around that draw. The two kinds of device run different SPIR-V, and a shader
// library holds code for both.
//
// The backend allocates device memory in blocks and places buffers and textures inside them, so the number of resources
// is not limited by the number of allocations that a device allows. A large resource, or one that the device requires
// to be dedicated, gets its own allocation.
//
// The device hands out its own objects and those of its textures, buffers and passes as Vulkan objects
// (PrGpuNativeDeviceKind_Vulkan), and adopts Vulkan textures and buffers. This header passes Vulkan objects as untyped
// pointers or 64-bit integers, and Vulkan enumerations as integers. Callers cast them to their Vulkan types, such as
// `VkBuffer` and `VkImageLayout`.
//
// Shaders reach resources through a single pipeline layout, which the shader libraries are compiled for:
//
// - Set 0 is empty.
// - Set 1 holds the slots, as push descriptors where the device has them. Binding 0 is the uniform buffer of a draw or
//   dispatch. Binding 1 is the input attachment through which the fragment stage reads its target, on devices with
//   local read; only those devices support target reads (PrGpuFeatureFlag_TargetReads). The resource slots follow,
//   visible to every stage: four Buffer slots from binding 2 and four RwBuffer slots from binding 6, as storage
//   buffers; eight Texture slots from binding 10, each a sampled image followed by its sampler; and four RwTexture
//   slots from binding 26, as storage images.
// - Set 2 is the bindless set, or empty on a device without PrGpuFeatureFlag_Bindless. Binding 0 is an array of
//   samplers, and binding 2 is an array of mutable descriptors that holds every buffer and image, which may be updated
//   after the set is bound. A handle is an index into one of these arrays.
// - Push constants are kPrGpuMaxPushBytes at offset zero, readable by every stage.
//
// An SDR swap chain holds Bgra8 in sRGB. An HDR or wide-gamut swap chain holds HDR10 (Rgb10A2 in Rec2100Pq) if the
// surface supports it, otherwise linear scRGB (Rgba16F in SrgbLinear) if the surface supports that, and otherwise what
// SDR holds. On Android it holds linear scRGB where the surface is in extended range (PrSurface's extendedRange), and
// otherwise what SDR holds.
//
// An application that brings its own Vulkan device shares three things with the backend, so that the backend's work
// runs inside the application's frames without rebinding anything:
//
// - Descriptors. The application's bindless set holds the backend's descriptors, in ranges of its arrays that the
//   application assigns to the backend. Binding another set in the middle of a pass would stall many GPUs, so the
//   backend never binds a set in a command buffer that it shares with the application.
// - The pipeline layout. The backend creates every pipeline with the application's layout, which must match the layout
//   above in sets 1 and 2 and in push constants. The application's set and push constants then stay bound across the
//   backend's draws.
// - Memory. The backend allocates device memory through the application's functions, so the application's memory
//   budget and residency management cover it.
//
// To record into the application's command buffer, set PrGpuCommandsOptions::native to the application's
// VkCommandBuffer, which must be recording and outside any render pass. The application records its own work around the
// backend's, binds its descriptor set and pipeline layout for the backend's draws and dispatches, and ends the
// VkCommandBuffer. It then submits it with prGpuCommandsSubmit, which submits to the device's queue
// (PrGpuNativeVulkanDevice), never with vkQueueSubmit. An application pass is a dynamic rendering instance that the
// application has begun in that command buffer (PrGpuPassDesc::native).

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Allocates and frees device memory for the backend's buffers and textures: `size` bytes aligned to `alignment`, of a
// device-local memory type in `memoryTypeBits`, as a VkMemoryRequirements gives them. The allocation returns its
// VkDeviceMemory and the offset of the bytes within it, and false if no memory is left. The functions are called from
// any thread. On a device with PrGpuFeatureFlag_RayQuery, the memory is allocated with
// VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, since acceleration structure builds read buffers by their addresses. The
// memory that the application's processor maps, for uploads, the stream and readback, the backend allocates itself.
typedef bool (*PrGpuVulkanAllocateFn)(void* PR_NULLABLE context, uint64_t size, uint64_t alignment,
    uint32_t memoryTypeBits, uint64_t* memory, uint64_t* offset);
typedef void (*PrGpuVulkanFreeFn)(void* PR_NULLABLE context, uint64_t memory, uint64_t offset);

// The application's bindless set and pipeline layout, and the ranges of the set's arrays that the backend writes. Slots
// outside the ranges belong to the application. The first slot of each range is never a handle, so that zero stays no
// resource, and the backend takes no more of a range than the options' limits allow.
typedef struct PrGpuVulkanDescriptors {
    uint64_t set;                   // the application's VkDescriptorSet, bound at set 2 on each of its command buffers
    uint64_t pipelineLayout;        // the application's VkPipelineLayout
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
    void* PR_NULLABLE device;               // the application's VkDevice
    void* PR_NULLABLE queue;                // a VkQueue that the backend submits its own command buffers to
    uint32_t queueFamily;

    // The extensions and the chain of feature structures, starting with a VkPhysicalDeviceFeatures2, that the
    // application's device was created with, as its VkDeviceCreateInfo gave them. They hold at least those of
    // prGpuVulkanDeviceExtensions and prGpuVulkanDeviceFeatures. The backend uses the optional features among them,
    // such as dynamic rendering local read (PrGpuFeatureFlag_TargetReads) and ray queries (PrGpuFeatureFlag_RayQuery),
    // and reads them before prGpuVulkanCreate returns.
    const PrStringView* PR_NULLABLE extensions;
    uint32_t extensionCount;
    const void* PR_NULLABLE features;

    // The application's descriptors, required with the application's device. Null `allocate` makes the backend allocate
    // memory itself.
    const PrGpuVulkanDescriptors* PR_NULLABLE descriptors;
    PrGpuVulkanAllocateFn PR_NULLABLE allocate;
    PrGpuVulkanFreeFn PR_NULLABLE free;
    void* PR_NULLABLE memoryContext;

    // Picks an adapter for a device that the backend creates, by the order in which the system lists them. -1 picks the
    // first of the kind that `preference` asks for, discrete for high performance and integrated for low power, or the
    // first that has what the backend needs if none is.
    int32_t adapter;
    PrGpuPreference preference;

    // Enables the validation layer on an instance that the backend creates, and writes its messages to the standard
    // error. The layer must be installed, as the Vulkan SDK installs it. Without it, the instance is created without
    // the layer.
    bool validation;

    // The features that the device goes without (PrGpuDeviceOptions).
    PrGpuFeatureFlags withheldFeatures;

    // Device extensions, by their names, that a device which the backend creates takes its adapter to lack. They say of
    // Vulkan's own parts what `withheldFeatures` says of the interface's, such as VK_KHR_push_descriptor, without which
    // the backend binds slots with descriptor sets. The environment variable PR_VULKAN_WITHHELD_EXTENSIONS adds more,
    // separated by commas. Both are read before prGpuVulkanCreate returns.
    const PrStringView* PR_NULLABLE withheldExtensions;
    uint32_t withheldExtensionCount;

    // The path of the file in which the device keeps the pipelines that the driver compiled, so that a later run
    // creates them quickly, or an empty string for none. A file that another driver wrote, or that is damaged, is
    // replaced. The null view is the default: none where drivers keep their pipelines themselves, as those of desktop
    // systems do, and a file in the user's cache directory where they do not, as on Android. The environment variable
    // PR_VULKAN_PIPELINE_CACHE overrides it. It is read before prGpuVulkanCreate returns.
    PrStringView pipelineCache;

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

// The device memory that a device allocated itself, which leaves out what the application's functions gave it.
typedef struct PrGpuVulkanMemoryInfo {
    uint32_t allocations;       // VkDeviceMemory objects, which a device limits (maxMemoryAllocationCount)
    uint64_t allocatedBytes;    // the bytes of those allocations
    uint64_t usedBytes;         // the bytes of them that buffers and textures occupy
} PrGpuVulkanMemoryInfo;

// Returns the device's memory as it is now. Safe from any thread.
PrGpuVulkanMemoryInfo prGpuVulkanMemoryInfo(const PrGpuDevice* device);

// Returns the device extensions that an application enables on a device that it creates for the backend, and a chain of
// Vulkan feature structures, starting with a VkPhysicalDeviceFeatures2, to pass to vkCreateDevice. The names and the
// chain live as long as the process, and a null character follows each name, as Vulkan needs. An application that
// enables more extensions and features, such as those of the backend's optional features, adds them to copies
// (PrGpuVulkanOptions::extensions).
uint32_t prGpuVulkanDeviceExtensions(const PrStringView* PR_NULLABLE* PR_NONNULL out);
const void* prGpuVulkanDeviceFeatures(void);

// Returns the VkImageLayout that a texture has in `access`, for an application that moves its own images into the
// accesses that the backend's work expects.
uint32_t prGpuVulkanLayout(PrGpuAccessFlags access);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

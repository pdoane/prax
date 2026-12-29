// GPU devices: resources that shaders reach by handle, pipelines, command buffers and passes, swap chains, and the
// fences that their work completes at. Every renderer is written against this interface, and its backends drive Metal,
// Vulkan and Direct3D 12.
//
// Every buffer, texture and sampler has a handle that is its slot in the device's heap. A shader reads a handle from
// any data that it can read, including another resource, and turns it into the resource (pr/gpu.slang). Creating a
// resource makes it visible to shaders.
//
// Buffers, textures and pipelines are reference counted, and the release of the last reference destroys one. Every
// object may be destroyed as soon as the work that uses it is recorded. The device keeps what the object holds until
// the work submitted before the destruction completes. So a renderer may create a texture, use it and release it within
// one frame.
//
// Several threads may use a device at once, each recording its own command buffers. A command buffer is used by one
// thread at a time. Creating, retaining, releasing and destroying objects, uploads and submissions are thread-safe.
//
// The device tracks no resource states. A barrier names a resource's accesses before and after it, and the caller knows
// them. A render graph (pr/gpu_graph.h) knows them for a frame's passes, and records the barriers.
//
// A device can be lost: the system takes the GPU away, as when its driver resets after a hang. A lost device never
// comes back. Every call on it and its objects stays safe. The calls that make something new fail with Lost, recorded
// work does nothing, and readbacks see zeros. The application recovers by destroying every object of the device, then
// the device, and making them again on a new device.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/color.h"
#include "pr/geom.h"
#include "pr/gpu_format.h"
#include "pr/pixels.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/surface.h"
#include "pr/task.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Devices

// A GPU, created over the application's native device or over one that the backend creates.
typedef struct PrGpuDevice PrGpuDevice;

// A point that a device reaches once the work that returned it is done. Zero is reached on every device.
typedef uint64_t PrGpuFence;

// Features that not every device has.
enum {
    PrGpuFeatureFlag_Timestamps = 1u << 0,              // command buffers report their GPU time

    // The device samples the block-compressed formats of a family (PrGpuFormatFamily): every format of the family, but
    // for a format that prGpuDeviceSupportsFormat refuses, which is the answer for one format.
    PrGpuFeatureFlag_TextureCompressionBc = 1u << 1,
    PrGpuFeatureFlag_TextureCompressionEtc2 = 1u << 2,
    PrGpuFeatureFlag_TextureCompressionAstc = 1u << 3,      // the Unorm and Srgb formats: the LDR profile
    PrGpuFeatureFlag_TextureCompressionAstcHdr = 1u << 4,   // the Hdr formats

    // A fragment shader that reads the target (pr/gpu.slang's prGpuTarget) reads what the fragments before it in the
    // same draw wrote, in the order of the draw's primitives. Only a device with PrGpuFeatureFlag_TargetReads has it.
    PrGpuFeatureFlag_OrderedTargetReads = 1u << 5,

    // Shaders reach resources by handle, from any data that they read (pr/gpu.slang's prGpuGet and prGpuLoad). Without
    // it, shaders reach only the resources bound to the command buffer's slots (prGpuCommandsSetBuffer and the others),
    // which every device has.
    PrGpuFeatureFlag_Bindless = 1u << 6,

    // A graphics pipeline reads the pass's target (PrGpuGraphicsPipelineDesc::readsTarget). Without it, such a pipeline
    // is not supported, and a renderer reads what earlier draws left from a texture of its own.
    PrGpuFeatureFlag_TargetReads = 1u << 7,

    // The device samples the swizzled formats (PrGpuSwizzle) of each format that it samples, as the hardware places the
    // channels, with no work in a shader.
    PrGpuFeatureFlag_TextureSwizzle = 1u << 8,

    // Draws and dispatches read their arguments from a buffer (prGpuPassDrawIndirect and the others). Without it, a
    // renderer gives the arguments in the call.
    PrGpuFeatureFlag_Indirect = 1u << 9,

    // A sampler addresses past a texture's edge as transparent black (PrGpuAddress_Border). Without it, a renderer
    // keeps its reads within a texture, or reads texels in a shader where a read can cross the edge.
    PrGpuFeatureFlag_BorderAddress = 1u << 10,

    // Command buffers measure the GPU time of their spans (prGpuCommandsBeginSpan). Only a device with
    // PrGpuFeatureFlag_Timestamps has it.
    PrGpuFeatureFlag_SpanTimestamps = 1u << 12,

    // Shaders trace rays inline against acceleration structures (RayQuery in Slang), which command buffers build
    // (prGpuCommandsBuildBottomLevel and prGpuCommandsBuildTopLevel).
    PrGpuFeatureFlag_RayQuery = 1u << 13,

    // A caller can wait for a deferred pipeline's compilation (prGpuPipelineWait), as on a device that compiles every
    // pipeline in its creation. Without it, as in a page whose program does not suspend, a deferred pipeline compiles
    // only while the caller is back in its event loop, so a caller that needs it asks for its state again later.
    PrGpuFeatureFlag_PipelineWait = 1u << 14,
};
typedef uint32_t PrGpuFeatureFlags;

// ---------------------------------------------------------------------------------------------------------------------
// Native objects
//
// Code below lib/gpu, such as a renderer that calls a platform's graphics API directly, reaches a device's native
// objects through tagged unions, one for each role:
//
// - PrGpuNativeDevice: the device's own API objects.
// - PrGpuNativeTarget: what a pass encodes into.
// - PrGpuNativeTexture: a texture as a resource.
// - PrGpuNativeCommands: an application's command buffer that a device records into.
//
// Each union's kind names the API whose objects it holds. Every implementation of lib/gpu for an API hands out the same
// objects, so code that uses them works with any implementation.
//
// Metal objects are passed as untyped pointers, which the caller bridges to their Objective-C types, such as
// `id<MTLDevice>`. Vulkan handles are passed as Vulkan defines them: dispatchable handles as pointers, and others as
// uint64_t. Direct3D objects are passed as untyped pointers to their interfaces.
//
// Memory and canvas devices run no shaders, and run work as soon as it is submitted.

// The graphics APIs that a device can run on.
enum {
    PrGpuNativeDeviceKind_None,     // no graphics API, as with a memory or canvas device
    PrGpuNativeDeviceKind_Metal,
    PrGpuNativeDeviceKind_Metal4,
    PrGpuNativeDeviceKind_Vulkan,
    PrGpuNativeDeviceKind_D3d12,
};
typedef uint8_t PrGpuNativeDeviceKind;

// The Metal objects of a device. On a Metal 4 device the queue is an id<MTL4CommandQueue> and there is no order fence.
typedef struct PrGpuNativeMetalDevice {
    void* device;                       // id<MTLDevice>
    void* queue;                        // id<MTLCommandQueue>, or id<MTL4CommandQueue>

    // The id<MTLResidencySet> that holds the device's resources, or null if the device lacks PrGpuFeatureFlag_Bindless.
    // An application that submits its own command buffers that use the device's resources must add the set to its
    // queue.
    void* PR_NULLABLE residencySet;

    // The id<MTLFence> that orders the device's encoders, or null. An application's encoder on the device's queue that
    // shares resources with the device must wait on the fence when it starts and update it when it ends. For an
    // application pass that the device draws in, prGpuPassBegin and prGpuPassEnd do this.
    void* PR_NULLABLE orderFence;
} PrGpuNativeMetalDevice;

// The Vulkan objects of a device: its VkInstance, VkPhysicalDevice and VkDevice, the VkQueue that it submits to and its
// family, and the loader's vkGetInstanceProcAddr (a PFN_vkGetInstanceProcAddr) through which it calls Vulkan.
typedef struct PrGpuNativeVulkanDevice {
    void* instance;
    void* physicalDevice;
    void* device;
    void* queue;
    uint32_t queueFamily;
    void* getInstanceProcAddr;
} PrGpuNativeVulkanDevice;

// The Direct3D 12 objects of a device: its ID3D12Device and its direct ID3D12CommandQueue.
typedef struct PrGpuNativeD3d12Device {
    void* device;
    void* queue;
} PrGpuNativeD3d12Device;

// A device's own API objects, which code below lib/gpu uses to create its own resources. They remain valid as long as
// the device.
typedef struct PrGpuNativeDevice {
    PrGpuNativeDeviceKind kind;
    union {
        PrGpuNativeMetalDevice metal;   // Metal, Metal4
        PrGpuNativeVulkanDevice vulkan; // Vulkan
        PrGpuNativeD3d12Device d3d12;   // D3d12
    };
} PrGpuNativeDevice;

// Returns the device's own API objects. The kind is None if the device is not ready or runs on no graphics API.
PrGpuNativeDevice prGpuDeviceNative(const PrGpuDevice* device);

// The kinds of object that a pass encodes into. Each device hands out some of them (prGpuDeviceHasNativeTarget).
enum {
    PrGpuNativeTargetKind_Pixels,   // the texels in memory of the pass's first color attachment
    PrGpuNativeTargetKind_Canvas,   // the canvas of the pass's first color attachment (PrGpuCanvas)
    PrGpuNativeTargetKind_Metal,
    PrGpuNativeTargetKind_Metal4,
    PrGpuNativeTargetKind_Vulkan,
    PrGpuNativeTargetKind_D3d12,
    PrGpuNativeTargetKind_Count,
};
typedef uint8_t PrGpuNativeTargetKind;

// The kinds of object that represent a texture as a resource. Each device hands out some of them
// (prGpuDeviceHasNativeTexture).
enum {
    PrGpuNativeTextureKind_Pixels,      // texels in memory
    PrGpuNativeTextureKind_Canvas,      // a canvas (PrGpuCanvas)
    PrGpuNativeTextureKind_Metal,       // id<MTLTexture>
    PrGpuNativeTextureKind_Metal4,      // id<MTLTexture>
    PrGpuNativeTextureKind_Vulkan,      // VkImage
    PrGpuNativeTextureKind_D3d12,       // ID3D12Resource
    PrGpuNativeTextureKind_IoSurface,   // IOSurfaceRef, which a Metal device adopts, of BGRA or biplanar Y'CbCr
    PrGpuNativeTextureKind_Win32Handle, // an NT HANDLE of a shared Direct3D texture, which Direct3D and Vulkan adopt
    PrGpuNativeTextureKind_Count,
};
typedef uint8_t PrGpuNativeTextureKind;

// The kinds of application command buffer that a device can record into (PrGpuCommandsOptions::native).
enum {
    PrGpuNativeCommandsKind_Metal,  // id<MTLCommandBuffer>, not yet committed
    PrGpuNativeCommandsKind_Metal4, // id<MTL4CommandBuffer>, begun and not yet ended
    PrGpuNativeCommandsKind_Vulkan, // VkCommandBuffer, begun and not yet ended
    PrGpuNativeCommandsKind_D3d12,  // ID3D12GraphicsCommandList7, open and not yet closed
};
typedef uint8_t PrGpuNativeCommandsKind;

// Returns true if the device hands out pass targets of `kind` to native draws (prGpuPassNativeDraw), and accepts an
// application's pass of that kind (PrGpuPassDesc::native).
bool prGpuDeviceHasNativeTarget(const PrGpuDevice* device, PrGpuNativeTargetKind kind);

// Returns true if the device hands out texture objects of `kind` (prGpuTextureNative).
bool prGpuDeviceHasNativeTexture(const PrGpuDevice* device, PrGpuNativeTextureKind kind);

// Returns true if the device can adopt texture objects of `kind` that were created outside lib/gpu (prGpuTextureAdopt).
bool prGpuDeviceAdoptsTexture(const PrGpuDevice* device, PrGpuNativeTextureKind kind);

// The kinds of object that represent a buffer as a resource. Each device hands out and adopts some of them
// (prGpuDeviceHasNativeBuffer).
enum {
    PrGpuNativeBufferKind_Metal,    // id<MTLBuffer>
    PrGpuNativeBufferKind_Metal4,   // id<MTLBuffer>
    PrGpuNativeBufferKind_Vulkan,   // VkBuffer
    PrGpuNativeBufferKind_D3d12,    // ID3D12Resource
    PrGpuNativeBufferKind_Count,
};
typedef uint8_t PrGpuNativeBufferKind;

// A buffer as a native resource.
typedef struct PrGpuNativeBuffer {
    PrGpuNativeBufferKind kind;
    union {
        void* metal;                    // Metal, Metal4
        uint64_t vulkan;                // Vulkan
        void* d3d12;                    // D3d12
    };
} PrGpuNativeBuffer;

// Returns true if the device hands out buffer objects of `kind` (prGpuBufferNative), and adopts buffer objects of that
// kind that were created outside lib/gpu (prGpuBufferAdopt).
bool prGpuDeviceHasNativeBuffer(const PrGpuDevice* device, PrGpuNativeBufferKind kind);

// Called once a device is done with what it was given, with the context that it was given with. It may be called on any
// thread, and must not call the device.
typedef void (*PrGpuReleaseFn)(void* PR_NULLABLE context);

// The maximum sizes of a draw's or a dispatch's root data.
enum {
    kPrGpuMaxPushBytes = 128,       // copied into the command, read as push constants where the API has them
    kPrGpuMaxUniformBytes = 65536,  // copied into the command buffer's stream, and read as a uniform buffer
};

// The maximum number of color attachments of a pass.
enum { kPrGpuMaxColorAttachments = 8 };

// The maximum numbers of a pipeline's vertex buffers and vertex attributes (PrGpuVertexLayout).
enum {
    kPrGpuMaxVertexBuffers = 8,
    kPrGpuMaxVertexAttributes = 16,
};

// The numbers of objects that a device holds at once: buffers and textures, views among them; samplers; and pipelines.
// A device allocates its tables for them when it is created, and a creation past one returns Limit. With
// PrGpuFeatureFlag_Bindless, they are also the numbers of handles that shaders reach resources and samplers by.
typedef struct PrGpuDeviceLimits {
    uint32_t resources;
    uint32_t samplers;
    uint32_t pipelines;
} PrGpuDeviceLimits;

// The limits that a device takes when its options ask for none: 65536 resources, 2048 samplers and 4096 pipelines.
PrGpuDeviceLimits prGpuDeviceLimitsDefault(void);

// What a device is and what it can do. The strings are valid while the device lives.
typedef struct PrGpuDeviceInfo {
    PrStringView adapter;           // the adapter's name, as the system reports it
    PrStringView backend;           // the backend's name, for messages; an application's backend reports its own

    // The adapter's locally unique identifier on Windows, a LUID whose LowPart is the low 32 bits, which code that
    // opens the adapter with another API matches it by. It is zero elsewhere, and where the API does not say.
    uint64_t adapterLuid;

    PrGpuFeatureFlags features;
    uint32_t maxTextureSize;        // the largest width or height of a 2D texture
    uint8_t maxViews;               // the most views of a pass (PrGpuPassDesc::viewCount), at least one

    // The numbers of samples per texel that the device gives a texture that passes draw to, in any format that it
    // renders to, as the sum of the numbers. Each is a power of two, and 1 is always among them: a device that has 1, 2
    // and 4 samples reports 7.
    uint32_t sampleCounts;

    // The objects that the device holds at once: what its options asked for, or less where its API allows less.
    PrGpuDeviceLimits limits;

    // The number of slots of each kind that a command buffer binds (prGpuCommandsSetBuffer and the others).
    uint32_t maxBufferSlots;
    uint32_t maxRwBufferSlots;
    uint32_t maxTextureSlots;
    uint32_t maxRwTextureSlots;

    uint32_t storageOffsetAlignment;    // of a buffer's offset where it is bound to a slot, a power of two
} PrGpuDeviceInfo;

// Called once, when a device's creation is done, whether the creation succeeded or not (prGpuDeviceLostStatus). It runs
// on the thread that ran the creation: a thread of the pool, or the creating thread during the constructor if there is
// no pool. On the web, the page's event loop calls it.
typedef void (*PrGpuDeviceReadyFn)(void* PR_NULLABLE context, PrGpuDevice* device);

// A graphics pipeline's description (prGpuPipelineCreateGraphics).
typedef struct PrGpuGraphicsPipelineDesc PrGpuGraphicsPipelineDesc;

// Called with the description of each graphics pipeline that the device creates.
typedef void (*PrGpuPipelineCreatedFn)(void* PR_NULLABLE context, const PrGpuGraphicsPipelineDesc* desc);

// How a device is created.
typedef struct PrGpuDeviceOptions {
    bool validation;        // turns on the API's validation where it is installed

    // Creates a device without PrGpuFeatureFlag_Bindless where the system has it, so that a renderer's slot path runs
    // and is tested beside its bindless path. A backend whose devices always have bindless creates none, and
    // prGpuDeviceCreate returns null for it.
    bool slotsOnly;

    // The task pool that runs the device's creation and the backend's other asynchronous work, or null. Without a pool,
    // prGpuDeviceCreate creates the device before it returns, except on the web, where creation is always asynchronous.
    PrTaskPool* PR_NULLABLE pool;

    // Called once the device's creation is done, or null for no call. Creation can take hundreds of milliseconds. The
    // device is usable once it is ready (prGpuDeviceIsReady).
    PrGpuDeviceReadyFn PR_NULLABLE ready;
    void* PR_NULLABLE readyContext;

    // The objects that the device holds at once. A limit of zero takes the default's (prGpuDeviceLimitsDefault).
    PrGpuDeviceLimits limits;

    // Called as the device creates each graphics pipeline, or null for no call: a record of the pipelines that a
    // program creates, such as a tool's that compiles them on another API.
    PrGpuPipelineCreatedFn PR_NULLABLE pipelineCreated;
    void* PR_NULLABLE pipelineCreatedContext;
} PrGpuDeviceOptions;

// Returns the default options: without validation, and with the default limits.
PrGpuDeviceOptions prGpuDeviceOptionsDefault(void);

// Waits for the device's creation and its work to finish, then frees the device. Every object of the device must be
// destroyed first.
void prGpuDeviceDestroy(PrGpuDevice* PR_NULLABLE device);

// Returns true once the device's creation is done, whether it succeeded or failed. Once true, it stays true. Everything
// that the creation made is visible to the calling thread after the call returns true.
bool prGpuDeviceIsReady(const PrGpuDevice* device);

// Returns why the device is lost: the status that its creation failed with, such as NotSupported for a system without
// an adapter that the backend supports, or Lost for a device that the system took away. Returns Ok for a device that is
// not lost.
PrStatus prGpuDeviceLostStatus(const PrGpuDevice* device);

// Returns what the device is and what it can do. Before the device is ready, only the backend's name is set.
PrGpuDeviceInfo prGpuDeviceInfo(const PrGpuDevice* device);

// Returns true if the device is lost. Once true, it stays true.
bool prGpuDeviceIsLost(const PrGpuDevice* device);

// Loses the device as the system would, so that an application can test its recovery.
void prGpuDeviceSimulateLoss(PrGpuDevice* device);

// Returns true if the device has reached `fence`. A lost device has reached every fence.
bool prGpuDeviceIsComplete(const PrGpuDevice* device, PrGpuFence fence);

// Waits until the device reaches `fence`. Only an application that must read what the GPU wrote waits, and it waits
// where it reads, not where it submits.
void prGpuDeviceWait(PrGpuDevice* device, PrGpuFence fence);

// Waits until the work submitted before the call is done.
void prGpuDeviceWaitIdle(PrGpuDevice* device);

// Returns the number of errors that the API's validation has reported for the device (PrGpuDeviceOptions::validation),
// including those of the work submitted before the call that is done. Zero without validation, and where the API's
// validation does not report to the backend. Tests check that it stays zero.
uint32_t prGpuDeviceValidationErrors(PrGpuDevice* device);

// ---------------------------------------------------------------------------------------------------------------------
// Formats

// PrGpuFormat, the formats of texels (pr/gpu_format.h).

// The number of block sizes of ASTC, and of formats of each.
enum {
    kPrGpuAstcBlockSizes = 14,
    kPrGpuAstcFormatsPerBlockSize = 3,
};

// Where a swizzled format places the channels that it stores, as the red, green, blue and alpha that a shader reads.
enum {
    PrGpuSwizzle_None,              // as stored
    PrGpuSwizzle_Alpha,             // (0, 0, 0, R)
    PrGpuSwizzle_Luminance,         // (R, R, R, 1)
    PrGpuSwizzle_Intensity,         // (R, R, R, R)
    PrGpuSwizzle_Mask,              // (1, 1, 1, R)
    PrGpuSwizzle_LuminanceAlpha,    // (R, R, R, G)
    PrGpuSwizzle_Count,
};
typedef uint8_t PrGpuSwizzle;

// The families of formats, which a device has as a whole or not at all.
enum {
    PrGpuFormatFamily_Plain,    // texels that are not compressed, which every device has in part
    PrGpuFormatFamily_Bc,
    PrGpuFormatFamily_Etc2,
    PrGpuFormatFamily_Astc,
    PrGpuFormatFamily_AstcHdr,
    PrGpuFormatFamily_Planar,   // planes of Y'CbCr, which shaders read through the textures of the planes
    PrGpuFormatFamily_Count,
};
typedef uint8_t PrGpuFormatFamily;

// The size of a block of a format: the texels that one block covers on each axis, and its bytes. A format that is not
// block-compressed has blocks of one texel.
typedef struct PrGpuFormatBlock {
    uint8_t width;
    uint8_t height;
    uint8_t bytes;
} PrGpuFormatBlock;

// Returns the block of `format`, which is not None.
PrGpuFormatBlock prGpuFormatBlock(PrGpuFormat format);

// Returns the family of `format`, and whether it is block-compressed: of any family but Plain and Planar.
PrGpuFormatFamily prGpuFormatFamily(PrGpuFormat format);
bool prGpuFormatIsCompressed(PrGpuFormat format);

// Returns the planes of `format`: 2 for a biplanar format, 3 for a triplanar one, and 1 for any other.
uint32_t prGpuFormatPlaneCount(PrGpuFormat format);

// Returns the format of plane `plane` of `format`, which the plane's texture reads its texels through, and the shifts
// that give the plane's extent from the texture's along each axis, rounding up. A format that is not planar is its own
// single plane, unshifted.
PrGpuFormat prGpuFormatPlane(PrGpuFormat format, uint32_t plane);
PrUVec2 prGpuFormatPlaneShift(PrGpuFormat format, uint32_t plane);

// Returns the feature that a device with the formats of `family` reports, or zero for Plain and Planar.
PrGpuFeatureFlags prGpuFormatFamilyFeature(PrGpuFormatFamily family);

// Return the format that reads `format`'s texels as sRGB encoded, and the one that reads them as they are stored, or
// `format` itself if it has no such form.
PrGpuFormat prGpuFormatSrgb(PrGpuFormat format);
PrGpuFormat prGpuFormatPlain(PrGpuFormat format);

// Returns true if `format` is a Srgb format.
bool prGpuFormatIsSrgb(PrGpuFormat format);

// Returns the ASTC format of blocks of `block` texels, Unorm, or None if ASTC has no such block. Its Srgb and Hdr forms
// follow it.
PrGpuFormat prGpuFormatAstc(PrUVec2 block);

// Return the bytes of one row of blocks of a level of `width` texels, the rows of blocks of a level of `height` texels,
// and the bytes of a level of `extent` texels with nothing between its rows.
uint32_t prGpuFormatRowBytes(PrGpuFormat format, uint32_t width);
uint32_t prGpuFormatRows(PrGpuFormat format, uint32_t height);
uint64_t prGpuFormatLevelBytes(PrGpuFormat format, PrUVec2 extent);

// Returns the swizzle of `format`, None for a format that is not swizzled.
PrGpuSwizzle prGpuFormatSwizzle(PrGpuFormat format);

// Returns the format that `format` stores its texels in: the format that a swizzled one is named after, and otherwise
// `format` itself.
PrGpuFormat prGpuFormatStored(PrGpuFormat format);

// Returns the format that stores its texels in `stored` and reads them with `swizzle`, `stored` itself for None, or
// None if no format does: the swizzles of one channel are of R8, R16, R16F, R32F, Bc4 and EacR11, and LuminanceAlpha is
// of Rg8, Rg16, Rg16F, Rg32F, Bc5 and EacRg11.
PrGpuFormat prGpuFormatSwizzled(PrGpuFormat stored, PrGpuSwizzle swizzle);

// Returns true if `format` holds depth, stencil or both.
bool prGpuFormatIsDepthStencil(PrGpuFormat format);

// Returns true if every device that renders to `format` also filters it linearly, so that the device can make its mip
// levels from the first (prGpuCommandsGenerateMipmaps).
bool prGpuFormatFilters(PrGpuFormat format);

// Return the texture format that holds a pixel format's pixels as they are laid out in memory, and the pixel format of
// a texture format's texels, or None for a texture format that no pixel format matches. Neither converts colors: a Srgb
// format has the pixel format of its encoded bytes.
PrGpuFormat prGpuFormatFromPixelFormat(PrPixelFormat format);
bool prGpuFormatToPixelFormat(PrGpuFormat format, PrPixelFormat* out);

// ---------------------------------------------------------------------------------------------------------------------
// Buffers

// A buffer in device memory. The value is the buffer's identity and the handle that shaders read it through. Zero is no
// buffer.
typedef struct PrGpuBuffer {
    uint32_t id;
} PrGpuBuffer;

// How a buffer may be used. Every buffer may be read by shaders through its handle, and be the source or target of a
// copy.
enum {
    PrGpuBufferUsageFlag_Storage = 1u << 0,         // bound to slots, and written by shaders if of Device memory
    PrGpuBufferUsageFlag_Index = 1u << 1,
    PrGpuBufferUsageFlag_Indirect = 1u << 2,
    PrGpuBufferUsageFlag_Vertex = 1u << 3,
    PrGpuBufferUsageFlag_All = PrGpuBufferUsageFlag_Storage | PrGpuBufferUsageFlag_Index | PrGpuBufferUsageFlag_Indirect |
        PrGpuBufferUsageFlag_Vertex,

    // Holds an acceleration structure, which requires PrGpuFeatureFlag_RayQuery and is the buffer's only use, in Device
    // memory. Shaders reach a top level through prGpuAccelerationStructureHandle; a buffer with this use is never bound
    // to slots, mapped, copied or uploaded to.
    PrGpuBufferUsageFlag_AccelerationStructure = 1u << 4,
};
typedef uint8_t PrGpuBufferUsageFlags;

// Where a buffer's memory lives.
enum {
    PrGpuMemory_Device,     // device memory, written by uploads and by the GPU
    PrGpuMemory_Upload,     // memory that the application writes through a mapping and the GPU reads
    PrGpuMemory_Readback,   // memory that the GPU writes and the application reads through a mapping
};
typedef uint8_t PrGpuMemory;

// The size, uses and memory of a buffer.
typedef struct PrGpuBufferDesc {
    uint64_t size;
    PrGpuBufferUsageFlags usage;
    PrGpuMemory memory;
    PrStringView name;      // a name for debuggers and captures, or empty
} PrGpuBufferDesc;

// Creates a buffer as `desc` describes, with zeroed contents. Returns Limit if the device has no memory or handle left
// for it, and Lost if the device is lost. On failure, `*out` is zero.
PrStatus prGpuBufferCreate(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* out);

// Take and drop a reference to the buffer. A buffer is created with one reference, and the release of its last destroys
// it: the work submitted before that release may still use it, and work submitted after must not. Each holder of a
// buffer, such as a graph that imports it, takes a reference of its own, so the creator releases its own whenever it is
// done. Any thread retains and releases. Zero is ignored.
void prGpuBufferRetain(PrGpuDevice* device, PrGpuBuffer buffer);
void prGpuBufferRelease(PrGpuDevice* device, PrGpuBuffer buffer);

// Makes `*buffer` a buffer on `device` that `desc` describes, apart from its name. Keeps a buffer that already is one,
// with its contents, and otherwise releases it, if it is not zero, and creates another. Returns Ok for a buffer kept,
// and otherwise what prGpuBufferCreate returns. On failure, `*buffer` is zero.
PrStatus prGpuBufferEnsure(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* buffer);

// Returns the description that the buffer was created with.
PrGpuBufferDesc prGpuBufferDesc(const PrGpuDevice* device, PrGpuBuffer buffer);

// Writes the buffer's native object of `kind` to `out` and returns true. The device must hand out that kind. The object
// remains valid as long as the buffer.
bool prGpuBufferNative(PrGpuDevice* device, PrGpuBuffer buffer, PrGpuNativeBufferKind kind, PrGpuNativeBuffer* out);

// Creates a buffer over `native`, a buffer object created outside lib/gpu, and writes it to `*out`, as
// prGpuTextureAdopt does for a texture. The device must support the object's kind. `desc` describes the object as it
// was created, and says how the device may use it.
PrStatus prGpuBufferAdopt(PrGpuDevice* device, const PrGpuNativeBuffer* native, const PrGpuBufferDesc* desc,
    PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuBuffer* out);

// Returns the handle that shaders write the buffer through, which requires PrGpuBufferUsageFlag_Storage and Device
// memory. It may differ from the buffer's id, which shaders read it through.
uint32_t prGpuBufferStorageHandle(const PrGpuDevice* device, PrGpuBuffer buffer);

// Returns the bytes of an Upload or Readback buffer, valid while the buffer lives. The application synchronizes its
// writes and reads with the GPU's through fences.
void* prGpuBufferMap(const PrGpuDevice* device, PrGpuBuffer buffer);

// ---------------------------------------------------------------------------------------------------------------------
// Textures

// An image in device memory, or a view of part of one. The value is the texture's identity and the handle that shaders
// sample it through. Zero is no texture.
typedef struct PrGpuTexture {
    uint32_t id;
} PrGpuTexture;

// How a texture may be used. Every texture may be the source or target of a copy.
enum {
    PrGpuTextureUsageFlag_Sampled = 1u << 0,        // read by shaders
    PrGpuTextureUsageFlag_Storage = 1u << 1,        // read and written by shaders without a sampler
    PrGpuTextureUsageFlag_RenderTarget = 1u << 2,   // a color attachment of passes
    PrGpuTextureUsageFlag_DepthStencil = 1u << 3,   // the depth and stencil attachment of passes
    PrGpuTextureUsageFlag_SrgbViews = 1u << 4,      // a view may read it through its format's other sRGB form
};
typedef uint8_t PrGpuTextureUsageFlags;

// The shape of a texture. A layer is one element of an array, and a cube has six layers, one for each face: the faces
// toward +x, -x, +y, -y, +z and -z, in that order. A shader samples a cube along a direction, and the face that the
// direction's largest component names holds the texel. A face's columns and rows run as the cube maps of every API run.
// On the four faces around the y axis, rows run toward -y, and columns run toward -z on the face toward +x, +x on +z,
// +z on -x, and -x on -z. On the faces toward +y and -y, columns run toward +x, and rows toward +z and -z.
enum {
    PrGpuTextureKind_2d,
    PrGpuTextureKind_2dArray,
    PrGpuTextureKind_Cube,
    PrGpuTextureKind_CubeArray,
    PrGpuTextureKind_3d,
};
typedef uint8_t PrGpuTextureKind;

// The extent of a texture's first level. `depth` is the depth of a 3D texture, and the number of layers of any other.
typedef struct PrGpuExtent {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} PrGpuExtent;

// The shape, format, uses, levels, samples and extent of a texture.
typedef struct PrGpuTextureDesc {
    PrGpuTextureKind kind;
    PrGpuFormat format;
    PrGpuTextureUsageFlags usage;
    uint8_t levels;         // the number of mip levels, at least one
    uint8_t samples;        // the samples per texel, at least one
    PrGpuExtent extent;
    PrStringView name;      // a name for debuggers and captures, or empty
} PrGpuTextureDesc;

// Returns a description of a 2D texture of one level and one sample.
PrGpuTextureDesc prGpuTextureDesc2d(PrGpuFormat format, PrUVec2 extent, PrGpuTextureUsageFlags usage);

// Returns true if `a` and `b` describe the same texture, ignoring their names.
bool prGpuTextureDescMatches(const PrGpuTextureDesc* a, const PrGpuTextureDesc* b);

// Makes `*texture` match `desc`, ignoring its name. If `*texture` already has the description's kind, format, usage,
// levels, samples and extent, keeps it and returns Ok. Otherwise releases `*texture`, if it is not zero, creates a
// texture as prGpuTextureCreate does, and returns that call's status. Returns Lost, after releasing `*texture`, if the
// device is lost. On failure, `*texture` is zero.
PrStatus prGpuTextureEnsure(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* texture);

// Returns the number of levels of a full mip chain of a texture of `extent`, down to one texel.
uint8_t prGpuMipLevels(PrUVec2 extent);

// How the bytes of a texture that a record describes are laid out.
enum {
    PrGpuTextureLayout_DeviceOptimal,   // as the device keeps a texture: nothing reads its bytes
    PrGpuTextureLayout_Linear,          // levels from the first, each its layers' rows of blocks with nothing between
    PrGpuTextureLayout_LinearPitch256,  // the same, with each row at a multiple of 256 bytes, as a copy takes them
    PrGpuTextureLayout_Count,
};
typedef uint8_t PrGpuTextureLayout;

// A texture's description in 64 bits, with no pointer, to store ahead of the texture's bytes: in a file, or in a table
// that says what every texture of a scene is before any is read. From the lowest bit, the first word holds the layout
// in 8 bits, the kind in 4, the format in 8, and in 11 the extent's depth less one, which is the depth of a 3D texture
// and the layers of any other. The second holds the width less one and the height less one in 14 bits each, and the
// levels less one in 4. The bits that are left are zero. A PrGpuFormat and a PrGpuTextureKind keep their values, so a
// stored record stays what it was.
typedef struct PrGpuTextureRecord {
    uint32_t words[2];
} PrGpuTextureRecord;

// The most that a record holds.
enum {
    kPrGpuTextureRecordMaxSide = 16384,
    kPrGpuTextureRecordMaxDepth = 2048,
    kPrGpuTextureRecordMaxLevels = 16,
};

// Makes the record of a texture of `desc` whose bytes are laid out as `layout`. A record holds neither a texture's
// uses, its samples nor its name. Returns false for a description that a record does not hold: of more than one sample,
// or past the most that a record holds.
bool prGpuTextureRecordMake(const PrGpuTextureDesc* desc, PrGpuTextureLayout layout, PrGpuTextureRecord* out);

// Returns the description that `record` holds, of one sample, for a texture that is sampled, and its layout in
// `*layout`. Returns false for a record that prGpuTextureRecordMake did not make: its description is then zero.
bool prGpuTextureRecordRead(PrGpuTextureRecord record, PrGpuTextureDesc* desc, PrGpuTextureLayout* layout);

// Returns the bytes of every level and layer of the texture that `record` describes, in its layout, or zero for the
// device's own.
uint64_t prGpuTextureRecordBytes(PrGpuTextureRecord record);

// The levels and layers that a view or a barrier covers. A zero `levels` or `layers` covers every one from the first.
typedef struct PrGpuSubresources {
    uint8_t firstLevel;
    uint8_t levels;
    uint16_t firstLayer;
    uint16_t layers;
} PrGpuSubresources;

// Returns true if `device` can create textures of `format` with every use in `usage`. A device creates textures of a
// planar format only if it holds them, and only sampled. With PrGpuTextureUsageFlag_SrgbViews, the format has a Srgb
// form and a plain form, and the device creates textures of either that a view reads through the other.
bool prGpuDeviceSupportsFormat(const PrGpuDevice* device, PrGpuFormat format, PrGpuTextureUsageFlags usage);

// Creates a texture as `desc` describes, with undefined contents, in the accesses of PrGpuAccessFlag_ShaderRead for the
// work submitted after the call. The first level of a texture of a block-compressed format is whole blocks: its extent
// is a multiple of the block's, which some devices require, and the levels after it are as small as those of any
// texture. Returns Limit if the device has no memory or handle left for it, or the extent is larger than the device
// allows, NotSupported for a first level that is not whole blocks or for PrGpuTextureUsageFlag_SrgbViews on a format
// that the device does not view so (prGpuDeviceSupportsFormat) or for a planar format that it does not hold, and Lost
// if the device is lost. On failure, `*out` is zero.
PrStatus prGpuTextureCreate(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out);

// A view of a texture: its shape, the format that shaders read its texels through, and the levels and layers that it
// covers. A format of None means the texture's own format. A texture created with PrGpuTextureUsageFlag_SrgbViews may
// also be viewed through the other sRGB form of its format (prGpuFormatSrgb, prGpuFormatPlain), which has the same
// bits. On a device with PrGpuFeatureFlag_TextureSwizzle, a texture of a format that is not swizzled may be viewed
// through a swizzled form of it (prGpuFormatSwizzled), which shaders only sample. No other format is valid. A texture
// of a planar format has no views: shaders read its planes (prGpuTexturePlane).
typedef struct PrGpuTextureViewDesc {
    PrGpuTextureKind kind;
    PrGpuFormat format;
    PrGpuSubresources subresources;
} PrGpuTextureViewDesc;

// Creates a view of `texture`. A view is a texture in its own right. Its id is the handle that shaders sample it
// through. It binds to slots, and it can be an attachment. A view shares the memory of its texture, so a write through
// one is visible through the other. A view may outlive its texture, and it keeps the memory alive.
//
// Returns Limit if the device has no handle left, and Lost if the device is lost. On failure, `*out` is zero.
PrStatus prGpuTextureCreateView(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureViewDesc* desc,
    PrGpuTexture* out);

// Take and drop a reference to the texture or view, as buffers' references are taken and dropped (prGpuBufferRetain).
// The release of the last destroys it: the work submitted before that release may still use it, and work submitted
// after must not.
void prGpuTextureRetain(PrGpuDevice* device, PrGpuTexture texture);
void prGpuTextureRelease(PrGpuDevice* device, PrGpuTexture texture);

// Returns the description that the texture was created with. A view reports the shape, the format, the levels and the
// extent that it covers.
PrGpuTextureDesc prGpuTextureDesc(const PrGpuDevice* device, PrGpuTexture texture);

// Returns the extent of the texture's first level in two dimensions.
PrUVec2 prGpuTextureExtent(const PrGpuDevice* device, PrGpuTexture texture);

// Returns the texture of plane `plane` of a texture of a planar format: a sampled 2D texture in the plane's format
// (prGpuFormatPlane), of the plane's extent, which shaders read the plane through. The planar texture owns it, and it
// lives as long as the planar texture does; the caller neither retains nor releases it.
PrGpuTexture prGpuTexturePlane(const PrGpuDevice* device, PrGpuTexture texture, uint32_t plane);

// Returns the handle that a shader reads and writes the texture through without a sampler, which requires
// PrGpuTextureUsageFlag_Storage and covers the first level of the texture or view. The texture's id is the handle that
// a shader samples it through.
uint32_t prGpuTextureStorageHandle(const PrGpuDevice* device, PrGpuTexture texture);

// A web page's canvas, either an OffscreenCanvas or a canvas element, as the native object of a texture and of a pass
// target (PrGpuNativeTextureKind_Canvas, PrGpuNativeTargetKind_Canvas). The value is an index into the JavaScript table
// `prGpuCanvases` that lib/gpu keeps (gpu_canvas.js), whose entry is the canvas. A device that hands out canvases adds
// its textures' canvases to the table. A library that draws into a canvas lists `$prGpuCanvases` in its `__deps`, and
// draws through the canvas's 2D context (`getContext("2d")`). Zero means no canvas.
typedef uint32_t PrGpuCanvas;

// Texels in memory in `format`, with rows `pixels.stride` bytes apart: the native object of
// PrGpuNativeTargetKind_Pixels and PrGpuNativeTextureKind_Pixels.
typedef struct PrGpuNativePixels {
    PrPixels pixels;
    PrGpuFormat format;
} PrGpuNativePixels;

// A texture as a native resource: an id<MTLTexture> on Metal and Metal 4, a VkImage on Vulkan, and an ID3D12Resource on
// Direct3D 12. A texture view returns the same object as its texture. An IOSurface is a texture that a Metal device
// adopts, but never hands out: the Metal device makes its own textures over the surface's planes.
//
// A Win32 handle is the same for Windows: an NT handle of a texture that another API shares, such as a Direct3D 11
// texture that a video decoder writes, which a device adopts but never hands out. The device opens its own object over
// the texture's memory, and the caller keeps the handle. The texture is only sampled. Its producer leaves it in its
// API's common layout, which the device keeps it in while its work reads it, so the producer writes it again without a
// transition once the release callback runs: Vulkan's general layout, after the device acquires the texture from the
// external queue family. A device may refuse a texture of a planar format that its driver does not import faithfully.
typedef struct PrGpuNativeTexture {
    PrGpuNativeTextureKind kind;
    union {
        PrGpuNativePixels pixels;       // Pixels: the first level and layer, which the caller may draw into
        PrGpuCanvas canvas;             // Canvas
        void* metal;                    // Metal, Metal4
        uint64_t vulkan;                // Vulkan
        void* d3d12;                    // D3d12
        void* ioSurface;                // IoSurface
        void* win32Handle;              // Win32Handle
    };
} PrGpuNativeTexture;

// What a Metal or Metal 4 pass encodes into: its render command encoder (id<MTLRenderCommandEncoder> or
// id<MTL4RenderCommandEncoder>) and the command buffer that it records into (id<MTLCommandBuffer> or
// id<MTL4CommandBuffer>). A native draw must leave the encoder open.
typedef struct PrGpuNativeMetalTarget {
    void* encoder;
    void* commandBuffer;
} PrGpuNativeMetalTarget;

// What a Vulkan pass encodes into: the VkCommandBuffer that it records into, inside the pass's rendering, and the
// device's VkPipelineLayout. A native draw must leave the rendering open. It must not bind descriptor sets at the set
// numbers that the device uses, unless it binds the same sets.
typedef struct PrGpuNativeVulkanTarget {
    void* commandBuffer;
    uint64_t pipelineLayout;
} PrGpuNativeVulkanTarget;

// What a Direct3D 12 pass encodes into: the ID3D12GraphicsCommandList7 that it records into, with the pass's render
// targets set. A native draw must leave them set.
typedef struct PrGpuNativeD3d12Target {
    void* commandList;
} PrGpuNativeD3d12Target;

// The object that a pass encodes into.
typedef struct PrGpuNativeTarget {
    PrGpuNativeTargetKind kind;
    union {
        PrGpuNativePixels pixels;       // Pixels
        PrGpuCanvas canvas;             // Canvas
        PrGpuNativeMetalTarget metal;   // Metal, Metal4
        PrGpuNativeVulkanTarget vulkan; // Vulkan
        PrGpuNativeD3d12Target d3d12;   // D3d12
    };
} PrGpuNativeTarget;

// Makes `*texture` a sampled 2D texture of one level that holds `pixels` in `format`, and returns Ok. `*texture` is
// zero or a texture from an earlier call. If that texture has the same extent and format, the call uploads the pixels
// into it (prGpuTextureWrite). Otherwise it releases the texture and creates a new one. On failure, `*texture` is
// unchanged and the call returns the status of creating the texture.
PrStatus prGpuTextureSetPixels(PrGpuDevice* device, PrGpuFormat format, PrPixelView pixels, PrGpuTexture* texture);

// Writes the texture's native object of `kind` to `out` and returns true. The device must hand out that kind. Returns
// false if the texture has no object of that kind, such as a texture without a canvas.
//
// A device that runs work as soon as it is submitted hands out its textures' objects only during a native draw
// (prGpuPassNativeDraw). A device that hands out several kinds keeps them in sync, so that each shows what was drawn
// through the others. On other devices, the object remains valid as long as the texture.
bool prGpuTextureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeTextureKind kind, PrGpuNativeTexture* out);

// Creates a texture over `native`, a texture object created outside lib/gpu, without copying it, and writes it to
// `*out`. Examples are a video frame that a media engine decoded and a texture that an application drew. The device
// must adopt the object's kind (prGpuDeviceAdoptsTexture). `desc` describes the object as it was created and says how
// the device may use it, and the object must allow that use. A Pixels texture must be 2D with one level and one sample,
// in a format that corresponds to a pixel format (prGpuFormatToPixelFormat). A texture of a planar format is 2D with
// one level and one sample, and is only sampled, through the textures of its planes. An IOSurface's format is that of
// its pixel format: Bgra8 for BGRA, Gbr8Biplanar420 for biplanar 4:2:0 of 8 bits, Gbr10Biplanar420 for biplanar 4:2:0
// of 10 bits, and Gbr8Triplanar420 for triplanar 4:2:0 of 8 bits, at either range. A Direct3D resource of a planar
// format is NV12, P010 or P016. A Vulkan image of a planar format is of the multi-planar format that corresponds, and
// was created with VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT and VK_IMAGE_CREATE_EXTENDED_USAGE_BIT, so that its planes are
// read in their own formats.
//
// The object is in the layout in which the device's shaders read it, which is the layout of every texture that no work
// uses: VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL for a Vulkan image, which the device's queue may use, and
// D3D12_BARRIER_LAYOUT_SHADER_RESOURCE for a Direct3D 12 resource.
//
// If the object's API counts references, the device takes its own reference, and the caller may drop its reference
// after the call. Otherwise the device uses the caller's object: the caller keeps it alive until `release` is called,
// and writes to texels in memory only while no submitted work that uses the texture is unfinished. Once the texture and
// its views are destroyed and the work that read them is done, the device calls `release`, if it is not null, so that
// the object's creator can reuse it. The object must already hold its contents when the call is made.
//
// Returns NotSupported if `desc` does not describe the object, or if the device does not support the format or usage
// for this kind, and Limit if the device has run out of handles or memory. On failure, `*out` is zero and `release` is
// never called.
PrStatus prGpuTextureAdopt(PrGpuDevice* device, const PrGpuNativeTexture* native, const PrGpuTextureDesc* desc,
    PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out);

// ---------------------------------------------------------------------------------------------------------------------
// Samplers

// How a shader filters and addresses a texture. The value is the sampler's identity and its handle in the sampler heap.
// Zero is no sampler.
typedef struct PrGpuSampler {
    uint32_t id;
} PrGpuSampler;

// How a sampler filters between texels, between levels, or between both.
enum {
    PrGpuFilter_Nearest,
    PrGpuFilter_Linear,
};
typedef uint8_t PrGpuFilter;

// How a sampler addresses texels outside a texture, along one axis.
enum {
    PrGpuAddress_Clamp,
    PrGpuAddress_Repeat,
    PrGpuAddress_Mirror,
    PrGpuAddress_Border,    // transparent black, on a device with PrGpuFeatureFlag_BorderAddress
};
typedef uint8_t PrGpuAddress;

// How depth comparisons and depth tests compare a value with what a texture holds.
enum {
    PrGpuCompare_Never,
    PrGpuCompare_Less,
    PrGpuCompare_Equal,
    PrGpuCompare_LessEqual,
    PrGpuCompare_Greater,
    PrGpuCompare_NotEqual,
    PrGpuCompare_GreaterEqual,
    PrGpuCompare_Always,
};
typedef uint8_t PrGpuCompare;

// How a sampler filters and addresses. Its levels of detail are clamped to [minLod, maxLod] after `lodBias`.
typedef struct PrGpuSamplerDesc {
    PrGpuFilter magnify;
    PrGpuFilter minify;
    PrGpuFilter mip;
    PrGpuAddress address[3];        // by axis: u, v and w
    uint8_t maxAnisotropy;          // 1 for none, up to 16
    PrGpuCompare compare;           // Never for a sampler that does not compare
    float minLod;
    float maxLod;
    float lodBias;
} PrGpuSamplerDesc;

// Returns a sampler description with the given filters and address modes, on every axis, and the full range of levels.
PrGpuSamplerDesc prGpuSamplerDescDefault(PrGpuFilter filter, PrGpuAddress address);

// Returns a sampler for `desc`. Equal descriptions return the same sampler, which lives as long as the device, so
// samplers are never destroyed. Returns Limit if the device has no sampler handle left, and NotSupported for Border
// addressing on a device without PrGpuFeatureFlag_BorderAddress.
PrStatus prGpuSamplerIntern(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out);

// ---------------------------------------------------------------------------------------------------------------------
// Uploads

// Copies `size` bytes from `data` into `buffer` at `offset`. The command buffers submitted after the call read the new
// bytes, and the upload waits for the work submitted before it. Several uploads to one buffer before a submission land
// as if copied in order, the last write of each byte winning. The data may be of any size, and the device stages it as
// it can. The device copies `data` before the call returns.
void prGpuBufferUpload(PrGpuDevice* device, PrGpuBuffer buffer, uint64_t offset, const void* data, uint64_t size);

// Texels of a texture: an origin and an extent in texels, at one level of a range of layers. For a 3D texture, `z` and
// the extent's depth are in texels, and `firstLayer` is zero. For any other, `z` is zero and the extent's depth is the
// number of layers.
typedef struct PrGpuTextureRegion {
    uint8_t level;
    uint8_t plane;              // of a texture of a planar format, whose texels the region is in; zero for any other
    uint16_t firstLayer;
    uint32_t x;
    uint32_t y;
    uint32_t z;
    PrGpuExtent extent;
} PrGpuTextureRegion;

// Returns the region of a 2D texture's first level at `origin`, `extent` texels in size.
PrGpuTextureRegion prGpuTextureRegion2d(PrUVec2 origin, PrUVec2 extent);

// Copies texels from `data` into `region` of `texture`. `rowBytes` is the distance between rows of blocks in `data`. It
// is at least the bytes of one row of the region's blocks, and need not be a multiple of a block's bytes, so the rows
// of an image in memory are uploaded at their stride. `layerBytes` is the distance between layers or depth slices: a
// multiple of `rowBytes`, or zero for layers that follow one another. The command buffers submitted after the call read
// the new texels, and the upload waits for the work submitted before it. Several uploads to one texture before a
// submission land in order. The device copies `data` before the call returns.
//
// The texture is in the accesses of PrGpuAccessFlag_ShaderRead before and after the upload: work that left it in any
// other access ends with a barrier to them.
void prGpuTextureUpload(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region,
    const void* data, uint32_t rowBytes, uint32_t layerBytes);

// Writes `texels` into the first level of a 2D texture at `origin`, in the texture's format, as an upload. Texels
// outside the texture are dropped.
void prGpuTextureWrite(PrGpuDevice* device, PrGpuTexture texture, PrIVec2 origin, PrPixelView texels);

// ---------------------------------------------------------------------------------------------------------------------
// Shaders and pipelines

// Compiled shaders, as one library that the build produced (cmake/shader_library.cmake). A library holds code for each
// backend that the platform builds, names its entry points, and records each one's stage and, for compute, its group
// size.
typedef struct PrGpuShaderLibrary PrGpuShaderLibrary;

// Creates a library from `bytes`, which stay owned by the caller and must outlive the library. Returns InvalidData if
// the bytes are not a library, and NotSupported if it has no code for the device's backend.
PrStatus prGpuShaderLibraryCreate(PrGpuDevice* device, const void* bytes, uint64_t size,
    PrGpuShaderLibrary* PR_NULLABLE* PR_NONNULL out);

// Destroys the library. Pipelines created from it keep what they need.
void prGpuShaderLibraryDestroy(PrGpuShaderLibrary* PR_NULLABLE library);

// The kinds of slot that a command buffer binds (prGpuCommandsSetBuffer and the others).
enum {
    PrGpuSlotKind_Buffer,
    PrGpuSlotKind_RwBuffer,
    PrGpuSlotKind_Texture,      // with its sampler
    PrGpuSlotKind_RwTexture,
    PrGpuSlotKind_Count,
};
typedef uint8_t PrGpuSlotKind;

// A slot that a library's source declares (pr/gpu.slang's PR_GPU_BUFFER and the others), by the name of its variable. A
// caller binds a resource that a shader reads by name at the slot that the source gave it, so it holds no number of its
// own that could drift from the source's. The name is valid while the library's bytes are.
typedef struct PrGpuShaderSlot {
    PrStringView name;
    PrGpuSlotKind kind;
    uint32_t slot;
} PrGpuShaderSlot;

// Writes up to `capacity` of the slots that the source of a library's bytes declares to `out`, and returns how many it
// declares. Returns zero for bytes that are not a library. Reads the bytes alone, so it needs no device.
uint32_t prGpuShaderLibrarySlots(PrByteView library, PrGpuShaderSlot* PR_NULLABLE out, uint32_t capacity);

// A compiled state of the GPU for draws or dispatches. Zero is no pipeline.
typedef struct PrGpuPipeline {
    uint32_t id;
} PrGpuPipeline;

// The primitives that a draw's vertices form.
enum {
    PrGpuTopology_TriangleList,
    PrGpuTopology_TriangleStrip,
    PrGpuTopology_LineList,
    PrGpuTopology_LineStrip,
    PrGpuTopology_PointList,
};
typedef uint8_t PrGpuTopology;

// The facing of the triangles that a draw discards.
enum {
    PrGpuCull_None,
    PrGpuCull_Front,
    PrGpuCull_Back,
};
typedef uint8_t PrGpuCull;

// What blending multiplies the source or the target by. Source and Target name colors where they weight colors, and
// alphas where they weight alphas.
enum {
    PrGpuBlendFactor_Zero,
    PrGpuBlendFactor_One,
    PrGpuBlendFactor_Source,
    PrGpuBlendFactor_OneMinusSource,
    PrGpuBlendFactor_SourceAlpha,
    PrGpuBlendFactor_OneMinusSourceAlpha,
    PrGpuBlendFactor_Target,
    PrGpuBlendFactor_OneMinusTarget,
    PrGpuBlendFactor_TargetAlpha,
    PrGpuBlendFactor_OneMinusTargetAlpha,
    PrGpuBlendFactor_SourceAlphaSaturated,
    PrGpuBlendFactor_Constant,
    PrGpuBlendFactor_OneMinusConstant,
    PrGpuBlendFactor_Source1,               // the second output of the fragment shader, for dual-source blending
    PrGpuBlendFactor_OneMinusSource1,
};
typedef uint8_t PrGpuBlendFactor;

// How blending combines the weighted source and target.
enum {
    PrGpuBlendOp_Add,
    PrGpuBlendOp_Subtract,
    PrGpuBlendOp_ReverseSubtract,
    PrGpuBlendOp_Min,
    PrGpuBlendOp_Max,
};
typedef uint8_t PrGpuBlendOp;

// The channels of a color attachment that a draw writes.
enum {
    PrGpuColorWriteFlag_Red = 1u << 0,
    PrGpuColorWriteFlag_Green = 1u << 1,
    PrGpuColorWriteFlag_Blue = 1u << 2,
    PrGpuColorWriteFlag_Alpha = 1u << 3,
    PrGpuColorWriteFlag_All = 0xf,
};
typedef uint8_t PrGpuColorWriteFlags;

// How one color attachment blends what a fragment shader writes with what it holds. Without `enabled`, the attachment
// takes what the shader writes. A zero `write` writes every channel.
typedef struct PrGpuBlend {
    bool enabled;
    PrGpuBlendFactor colorSource;
    PrGpuBlendFactor colorTarget;
    PrGpuBlendOp colorOp;
    PrGpuBlendFactor alphaSource;
    PrGpuBlendFactor alphaTarget;
    PrGpuBlendOp alphaOp;
    PrGpuColorWriteFlags write;
} PrGpuBlend;

// Returns blending of premultiplied colors: one and one minus source alpha, for color and alpha alike.
PrGpuBlend prGpuBlendPremultiplied(void);

// Returns blending that adds the source to the target: one and one, for color and alpha alike.
PrGpuBlend prGpuBlendAdditive(void);

// What the stencil test does to a stencil value.
enum {
    PrGpuStencilOp_Keep,
    PrGpuStencilOp_Zero,
    PrGpuStencilOp_Replace,
    PrGpuStencilOp_IncrementClamp,
    PrGpuStencilOp_DecrementClamp,
    PrGpuStencilOp_Invert,
    PrGpuStencilOp_IncrementWrap,
    PrGpuStencilOp_DecrementWrap,
};
typedef uint8_t PrGpuStencilOp;

// The stencil test and its updates for one facing of primitives.
typedef struct PrGpuStencilFace {
    PrGpuStencilOp fail;
    PrGpuStencilOp depthFail;
    PrGpuStencilOp pass;
    PrGpuCompare compare;
} PrGpuStencilFace;

// The formats of a pass's attachments and the number of its views, which a graphics pipeline is compiled for and a pass
// must match.
typedef struct PrGpuAttachmentFormats {
    uint8_t colorCount;
    PrGpuFormat color[kPrGpuMaxColorAttachments];   // by color attachment
    PrGpuFormat depthStencil;                       // None for a pass without one
    uint8_t samples;                                // at least one
    uint8_t viewCount;                              // at least one
} PrGpuAttachmentFormats;

// The formats of vertex attributes in vertex buffers, by the type and the number of their components, from the lowest
// address. A Float or Half attribute reads as floats, Unorm and Snorm as floats normalized to [0, 1] and [-1, 1], and
// Uint and Sint as integers.
enum {
    PrGpuVertexFormat_None,
    PrGpuVertexFormat_Float,
    PrGpuVertexFormat_Float2,
    PrGpuVertexFormat_Float3,
    PrGpuVertexFormat_Float4,
    PrGpuVertexFormat_Half2,
    PrGpuVertexFormat_Half4,
    PrGpuVertexFormat_Uint,
    PrGpuVertexFormat_Uint2,
    PrGpuVertexFormat_Uint3,
    PrGpuVertexFormat_Uint4,
    PrGpuVertexFormat_Sint,
    PrGpuVertexFormat_Sint2,
    PrGpuVertexFormat_Sint3,
    PrGpuVertexFormat_Sint4,
    PrGpuVertexFormat_Unorm8x4,
    PrGpuVertexFormat_Snorm8x4,
    PrGpuVertexFormat_Uint8x4,
    PrGpuVertexFormat_Unorm16x2,
    PrGpuVertexFormat_Unorm16x4,
    PrGpuVertexFormat_Snorm16x2,
    PrGpuVertexFormat_Snorm16x4,
    PrGpuVertexFormat_Count,
};
typedef uint8_t PrGpuVertexFormat;

// How a vertex buffer advances: by vertex, or by instance.
enum {
    PrGpuVertexStep_Vertex,
    PrGpuVertexStep_Instance,
};
typedef uint8_t PrGpuVertexStep;

// A vertex buffer of a pipeline: the stride in bytes between its elements, and how it advances.
typedef struct PrGpuVertexBufferLayout {
    uint32_t stride;
    PrGpuVertexStep step;
} PrGpuVertexBufferLayout;

// An attribute of the vertex shader's input: its format, the vertex buffer that it reads, and its offset in bytes into
// that buffer's elements, a multiple of 4.
typedef struct PrGpuVertexAttribute {
    PrGpuVertexFormat format;
    uint8_t buffer;
    uint16_t offset;
} PrGpuVertexAttribute;

// The vertex input of a pipeline, which the hardware fetches ahead of the vertex shader. Attribute k is the shader's
// input at location k (pr/gpu.slang's PR_GPU_ATTRIBUTE). A pipeline without attributes fetches nothing, and its shaders
// pull their vertices from buffers.
typedef struct PrGpuVertexLayout {
    uint8_t bufferCount;
    uint8_t attributeCount;
    PrGpuVertexBufferLayout buffers[kPrGpuMaxVertexBuffers];    // by vertex buffer
    PrGpuVertexAttribute attributes[kPrGpuMaxVertexAttributes]; // by location
} PrGpuVertexLayout;

// Returns the size in bytes of an attribute of `format`.
uint32_t prGpuVertexFormatSize(PrGpuVertexFormat format);

// The most words of a pipeline's specialization.
enum { kPrGpuMaxSpecializationWords = 16 };

// A pipeline's specialization: the values of its shaders' specialization words (pr/gpu.slang's PR_GPU_SPECIALIZED), by
// index, of which the first `count` are given and the rest are zero. A pipeline of the same entry points and another
// specialization is another pipeline. Where the API specializes shaders when it creates a pipeline (Metal's function
// constants, Vulkan's specialization constants, WebGPU's pipeline-overridable constants), the driver compiles the
// shaders as if each word were a literal, so the code that a word's value does not reach costs nothing. Direct3D reads
// the words from a constant buffer that the pipeline binds, and its drivers specialize in the background, if at all.
//
// A program's shaders are compiled at build time, and only some devices compile anything when they run, so the
// specializations that a renderer creates pipelines of must be a finite set that it can enumerate at build time, such
// as a table of them, with a pipeline of no specialization standing in for the rest.
typedef struct PrGpuSpecialization {
    uint32_t words[kPrGpuMaxSpecializationWords];
    uint32_t count;
} PrGpuSpecialization;

// A pipeline for draws. A null `fragment` makes a pipeline that writes only depth and stencil. Its vertex shader reads
// its vertices through the vertex layout, or pulls them from buffers through handles or slots.
typedef struct PrGpuGraphicsPipelineDesc {
    const PrGpuShaderLibrary* library;
    PrStringView vertex;
    PrStringView fragment;
    PrGpuVertexLayout vertexLayout;

    PrGpuTopology topology;
    PrGpuCull cull;
    bool frontClockwise;            // true if a triangle faces front when its vertices run clockwise on the target

    // The depth test, and the bias added to the depth that a primitive writes.
    bool depthTest;
    bool depthWrite;
    PrGpuCompare depthCompare;
    float depthBias;
    float depthBiasSlope;
    float depthBiasClamp;

    // The stencil test. Its reference value is set on the pass.
    bool stencilTest;
    uint8_t stencilReadMask;
    uint8_t stencilWriteMask;
    PrGpuStencilFace stencilFront;
    PrGpuStencilFace stencilBack;

    PrGpuAttachmentFormats formats;
    PrGpuBlend blend[kPrGpuMaxColorAttachments];    // by color attachment
    PrGpuSpecialization specialization;             // of both entry points

    // True if the fragment shader reads the pass's first color attachment at its pixel (pr/gpu.slang's prGpuTarget),
    // which a device with PrGpuFeatureFlag_TargetReads supports. The attachment's blending must be disabled.
    bool readsTarget;

    // True if the device may compile the pipeline after its creation returns: Metal, Metal 4 and WebGPU through their
    // APIs, and the others in a job of the device's task pool (PrGpuDeviceOptions::pool) where it has one, so that the
    // pipelines that a caller makes at once compile together, and it draws with other pipelines until
    // prGpuPipelineState says that this one is ready. A device that cannot compiles it in the call, as without.
    bool deferred;

    PrStringView name;                              // a name for debuggers and captures, or empty
} PrGpuGraphicsPipelineDesc;

// Returns the defaults of a graphics pipeline over `library`: triangle lists, no culling, no depth or stencil test, no
// blending, one sample and one view.
PrGpuGraphicsPipelineDesc prGpuGraphicsPipelineDescDefault(const PrGpuShaderLibrary* library);

// Creates a pipeline for draws, or for dispatches of the compute entry point `compute` of `library`. Returns NotFound
// if the library has no entry point by a name that the description gives, WrongType if an entry point is of the wrong
// stage, and NotSupported for a state that the device does not have, such as more views than it draws, or for an entry
// point that reaches resources by handle on a device without PrGpuFeatureFlag_Bindless. On failure, `*out` is zero.
PrStatus prGpuPipelineCreateGraphics(PrGpuDevice* device, const PrGpuGraphicsPipelineDesc* desc, PrGpuPipeline* out);
PrStatus prGpuPipelineCreateCompute(PrGpuDevice* device, const PrGpuShaderLibrary* library, PrStringView compute,
    const PrGpuSpecialization* PR_NULLABLE specialization, PrStringView name, PrGpuPipeline* out);

// Whether a pipeline can be set (prGpuCommandsSetPipeline). Only a pipeline created deferred compiles after its
// creation; any other is ready once made.
enum {
    PrGpuPipelineState_Ready,
    PrGpuPipelineState_Compiling,       // compiling still, and not to be set until it is ready
    PrGpuPipelineState_Failed,          // its compilation failed, and it never becomes ready
};
typedef uint8_t PrGpuPipelineState;

// Returns the state of the pipeline's compilation. Once Ready or Failed, it stays so.
PrGpuPipelineState prGpuPipelineState(PrGpuDevice* device, PrGpuPipeline pipeline);

// Waits for a deferred pipeline's compilation to end, on a device with PrGpuFeatureFlag_PipelineWait, and returns its
// state then. Without it, it returns at once.
PrGpuPipelineState prGpuPipelineWait(PrGpuDevice* device, PrGpuPipeline pipeline);

// Take and drop a reference to the pipeline, as buffers' references are taken and dropped (prGpuBufferRetain). The
// release of the last destroys it, and the work submitted before that release may still use it.
void prGpuPipelineRetain(PrGpuDevice* device, PrGpuPipeline pipeline);
void prGpuPipelineRelease(PrGpuDevice* device, PrGpuPipeline pipeline);

// Returns the number of threads in each dimension of a group of the compute pipeline, as its shader declares them.
PrGpuExtent prGpuPipelineGroupSize(const PrGpuDevice* device, PrGpuPipeline pipeline);

// ---------------------------------------------------------------------------------------------------------------------
// Command buffers

// Work recorded for a device: passes, dispatches, copies and barriers. A command buffer records into a native command
// buffer of the device's own, or into the application's, between the application's own work.
typedef struct PrGpuCommands PrGpuCommands;

// An application's command buffer for a device to record into, of the API that the device runs on.
typedef struct PrGpuNativeCommands {
    PrGpuNativeCommandsKind kind;
    union {
        void* metal;                    // Metal, Metal4
        void* vulkan;                   // Vulkan
        void* d3d12;                    // D3d12
    };
} PrGpuNativeCommands;

// How a command buffer begins.
typedef struct PrGpuCommandsOptions {
    // The application's command buffer to record into, or null to use one of the device's own.
    const PrGpuNativeCommands* PR_NULLABLE native;
} PrGpuCommandsOptions;

// Returns the default options: a command buffer of the device's own.
PrGpuCommandsOptions prGpuCommandsOptionsDefault(void);

// Begins an empty command buffer. A null `options` means the defaults. Returns false if the device is lost. On failure,
// `*out` is null.
bool prGpuCommandsBegin(PrGpuDevice* device, const PrGpuCommandsOptions* PR_NULLABLE options,
    PrGpuCommands* PR_NULLABLE* PR_NONNULL out);

// Returns the device that the command buffer records for.
PrGpuDevice* prGpuCommandsDevice(const PrGpuCommands* commands);

// The state of the native command buffer that the device's work changes. An application that records its own work into
// the same native command buffer sets this state again. The device never binds descriptor sets or heaps in the
// application's pass, so they are not in the set.
enum {
    PrGpuNativeStateFlag_Pipeline = 1u << 0,
    PrGpuNativeStateFlag_Push = 1u << 1,
    PrGpuNativeStateFlag_IndexBuffer = 1u << 2,
    PrGpuNativeStateFlag_Viewport = 1u << 3,
    PrGpuNativeStateFlag_Scissor = 1u << 4,
    PrGpuNativeStateFlag_BlendConstant = 1u << 5,
    PrGpuNativeStateFlag_StencilReference = 1u << 6,
    PrGpuNativeStateFlag_Bindings = 1u << 7,      // Metal's argument table, and Direct3D 12's root signature
    PrGpuNativeStateFlag_VertexBuffers = 1u << 8,
};
typedef uint16_t PrGpuNativeStateFlags;

// Hands the native command buffer to the application, which records its own work after the call. Returns the state that
// the device's work changed since the last call. The application sets that state again, or marks it stale in its own
// cache, before it records.
//
// Outside a pass, the call ends what the device has open in the native command buffer, such as a Metal encoder. In a
// pass, the pass stays open. The application calls it after the device's work and before its own, and before it ends
// the native command buffer. A native draw (prGpuPassNativeDraw) is the same handoff within a pass, made by code
// beneath lib/gpu.
PrGpuNativeStateFlags prGpuNativeStateSync(PrGpuCommands* commands);

// Submits the command buffer to the device's queue, and returns the fence that its work completes at. Fences increase
// in the order of submission. Uploads made before the call are visible to its work, and device work recorded before the
// call runs ahead of it (prGpuCommandsBeginDeviceWork). A command buffer that records into the application's is
// submitted once the application has ended its native command buffer, which the application does not submit itself. The
// command buffer is released.
PrGpuFence prGpuCommandsSubmit(PrGpuCommands* commands);

// Cancels the command buffer instead of submitting it: the device runs none of the work recorded in it, and the command
// buffer is released. No pass may be open, and no swap chain's present may be recorded on it (prGpuSwapChainPresent).
// The functions registered on it (prGpuCommandsOnDone, prGpuCommandsReadTexture) are called with PrGpuOutcome_Cancelled
// during the call, on the caller's thread.
//
// Uploads (prGpuBufferUpload, prGpuTextureUpload) and device work (prGpuCommandsBeginDeviceWork) are the device's work,
// not the command buffer's, and run as they would for a submission: the call submits the device work recorded before
// it, and the uploads made before it land ahead of that work. The command buffer's stream allocations are reclaimed, so
// the memory that they returned is no longer valid. A resource released while the command buffer was open is freed as
// it is after a submission, once the command buffers that began before its release have ended, though no command buffer
// is submitted after it.
//
// A command buffer that records into the application's native command buffer leaves what it recorded there. The
// application then discards its native command buffer, or resets it, and does not submit it.
void prGpuCommandsCancel(PrGpuCommands* commands);

// Allocates `size` bytes of the command buffer's stream: memory that the GPU reads, valid until the command buffer's
// work completes. Returns the bytes for the caller to write, the handle of the buffer that holds them in `*buffer`, and
// their offset in that buffer in `*offset`. Shaders may read the bytes through the buffer's handle. `usage` names the
// other ways that the GPU reads them, as a buffer's usage does, except that the GPU never writes them. The offset is a
// multiple of the device's storageOffsetAlignment (PrGpuDeviceInfo) for PrGpuBufferUsageFlag_Storage, and of 16
// otherwise.
//
// The stream grows as recording needs it, so the call always succeeds. Each call may return a different buffer. If the
// device has no memory left for the bytes, the device is lost, and the call returns memory that the GPU never reads.
void* prGpuCommandsStream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer,
    uint64_t* offset);

// Allocates the `count` parts of `parts` one after another in one buffer of the command buffer's stream, as
// prGpuCommandsStream allocates bytes for `usage`, and copies each part's bytes. A part with null data is left for the
// caller to write. Writes each part's offset in `*buffer` to `offsets`, which holds `count` offsets. Returns the bytes
// of the first part. Part `i` starts `offsets[i] - offsets[0]` bytes after them.
void* prGpuCommandsStreamGather(PrGpuCommands* commands, const PrByteView* parts, uint32_t count,
    PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer, uint64_t* offsets);

// Sets the root data of the draws and dispatches recorded after the call. Push data is at most kPrGpuMaxPushBytes, and
// uniforms at most kPrGpuMaxUniformBytes. Both are copied.
void prGpuCommandsSetPush(PrGpuCommands* commands, const void* data, uint32_t size);
void prGpuCommandsSetUniforms(PrGpuCommands* commands, const void* data, uint32_t size);

// Sets the pipeline of the dispatches recorded after the call, or, in a pass, of the draws. The pipeline is ready
// (prGpuPipelineState).
void prGpuCommandsSetPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline);

// Bind resources to the command buffer's slots for the draws and dispatches recorded after the call, as root data is
// set. A slot is of one kind, numbered from zero below the device's maximum of its kind (PrGpuDeviceInfo), and is
// shared by every stage of a pipeline. A shader's source declares its slots (pr/gpu.slang's PR_GPU_BUFFER and the
// others). A zero buffer, texture or sampler unbinds it.
//
// Every entry point of a source has every slot that the source declares, whether or not its code reads the slot. So a
// draw or dispatch needs each of those slots bound: a slot's buffer or texture, and a Texture slot's sampler if the
// source samples the texture. Entry points that should not share slots are compiled from separate sources.
//
// A Buffer slot is read from `offset` bytes into the buffer, which is a multiple of the device's storageOffsetAlignment
// (PrGpuDeviceInfo), and its buffer has PrGpuBufferUsageFlag_Storage or is a buffer of the command buffer's stream
// allocated for it. An RwBuffer slot may also be written, and its buffer has PrGpuBufferUsageFlag_Storage and Device
// memory. A Texture slot is sampled with its sampler, or read by texel without it, and its texture has
// PrGpuTextureUsageFlag_Sampled. An RwTexture slot is read and written without a sampler, and its texture has
// PrGpuTextureUsageFlag_Storage.
//
// A native draw (prGpuPassNativeDraw) unbinds every slot.
void prGpuCommandsSetBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset);
void prGpuCommandsSetRwBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset);
void prGpuCommandsSetTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler);
void prGpuCommandsSetRwTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture);

// Records dispatches outside any pass: `groups` groups of the pipeline's group size, or the groups that a
// PrGpuDispatchIndirect at `offset` of `buffer` names, which requires PrGpuFeatureFlag_Indirect.
void prGpuCommandsDispatch(PrGpuCommands* commands, PrGpuExtent groups);
void prGpuCommandsDispatchIndirect(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset);

// ---------------------------------------------------------------------------------------------------------------------
// Acceleration structures, on a device with PrGpuFeatureFlag_RayQuery
//
// A bottom level holds triangles, and a top level holds instances of bottom levels, each placed by a transform. Each is
// built into a buffer of PrGpuBufferUsageFlag_AccelerationStructure, at least as large as prGpuBottomLevelSizes or
// prGpuTopLevelSizes returns, with a scratch buffer of PrGpuBufferUsageFlag_Storage in Device memory, at least the
// scratch size. A build replaces what the buffer held. It waits for the writes of the work recorded before it, and the
// work recorded after it reads the structure, so a frame builds its top level and then traces against it. The work that
// last read a structure, or used a scratch buffer, must be done or recorded before a build that writes it.

// A set of triangles: `vertexCount` vertices whose positions are three floats at the start of each `vertexStride` bytes
// of `vertices` from `vertexOffset`, three to a triangle, or `indexCount` 32-bit indices of `indices` from
// `indexOffset` where `indices` is not zero. An opaque geometry never runs any-hit work.
typedef struct PrGpuTriangles {
    PrGpuBuffer vertices;
    uint64_t vertexOffset;
    uint32_t vertexStride;
    uint32_t vertexCount;
    PrGpuBuffer indices;
    uint64_t indexOffset;
    uint32_t indexCount;
    bool opaque;
} PrGpuTriangles;

// An instance of a bottom level in a top level: `transform`, the rows of a 3x4 matrix that takes the bottom level's
// positions to the top level's, `id`, which shaders read as the hit's instance id (24 bits), and `mask`, which a ray's
// mask selects instances by.
typedef struct PrGpuInstance {
    float transform[12];
    uint32_t id;
    uint8_t mask;
    PrGpuBuffer bottomLevel;
} PrGpuInstance;

// The bytes that a structure takes, and that its build needs for scratch.
typedef struct PrGpuAccelerationSizes {
    uint64_t size;
    uint64_t scratchSize;
} PrGpuAccelerationSizes;

// Return the sizes of a bottom level of the geometries, and of a top level of `instanceCount` instances.
PrGpuAccelerationSizes prGpuBottomLevelSizes(PrGpuDevice* device, const PrGpuTriangles* geometries, uint32_t count);
PrGpuAccelerationSizes prGpuTopLevelSizes(PrGpuDevice* device, uint32_t instanceCount);

// Returns the handle that shaders read a top level through, as prGpuGetAccelerationStructure's two words, low first. It
// is 64 bits: on Vulkan it is the structure's device address, which is how Slang reads an acceleration structure from a
// handle there.
uint64_t prGpuAccelerationStructureHandle(const PrGpuDevice* device, PrGpuBuffer buffer);

// Records the build of a bottom level of `count` geometries into `target`, outside any pass.
void prGpuCommandsBuildBottomLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
    const PrGpuTriangles* geometries, uint32_t count);

// Records the build of a top level of `count` instances into `target`, outside any pass. The device copies `instances`
// before the call returns; their bottom levels are built before the work of the top level runs, and live while it is
// read.
void prGpuCommandsBuildTopLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
    const PrGpuInstance* instances, uint32_t count);

// The arguments of a draw, as an indirect draw reads them.
typedef struct PrGpuDrawIndirect {
    uint32_t vertexCount;
    uint32_t instanceCount;
    uint32_t firstVertex;
    uint32_t firstInstance;
} PrGpuDrawIndirect;

// The arguments of an indexed draw, as an indirect draw reads them.
typedef struct PrGpuDrawIndexedIndirect {
    uint32_t indexCount;
    uint32_t instanceCount;
    uint32_t firstIndex;
    int32_t vertexOffset;
    uint32_t firstInstance;
} PrGpuDrawIndexedIndirect;

// The groups of a dispatch, as an indirect dispatch reads them.
typedef struct PrGpuDispatchIndirect {
    uint32_t x;
    uint32_t y;
    uint32_t z;
} PrGpuDispatchIndirect;

// Records copies outside any pass. A copy between buffers may copy within one buffer, between ranges that do not
// overlap. A texture region names one level and a range of layers, and the buffer's bytes are laid out as `rowBytes`
// and `layerBytes` say: rows of blocks `rowBytes` apart, a multiple of the bytes of the format's block, and layers
// `layerBytes` apart, a multiple of `rowBytes`, or zero for layers that follow one another. Copies are ordered with
// other work only by barriers: the source is in PrGpuAccessFlag_CopyRead and the target in PrGpuAccessFlag_CopyWrite. A
// copy into a texture reads from an Upload buffer, and a copy from a texture writes to a Readback buffer. A copy
// between textures copies bits, so their formats are the same, or the two sRGB forms of one format (prGpuFormatPlain).
void prGpuCommandsCopyBuffer(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset, PrGpuBuffer target,
    uint64_t targetOffset, uint64_t size);
void prGpuCommandsCopyTexture(PrGpuCommands* commands, PrGpuTexture source, const PrGpuTextureRegion* sourceRegion,
    PrGpuTexture target, const PrGpuTextureRegion* targetRegion);
void prGpuCommandsCopyBufferToTexture(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset,
    uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target, const PrGpuTextureRegion* targetRegion);
void prGpuCommandsCopyTextureToBuffer(PrGpuCommands* commands, PrGpuTexture source,
    const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
    uint32_t layerBytes);

// Records filling each mip level of a 2D texture after the first from the level before it, outside any pass. Each texel
// of a level is the average of the texels that it covers in the level before. The texture must have
// PrGpuTextureUsageFlag_Sampled and _RenderTarget, and a format that filters. Its first level is in `before` until the
// call, and every level is in the accesses of PrGpuAccessFlag_ShaderRead after it. The call unbinds Texture slot 0.
void prGpuCommandsGenerateMipmaps(PrGpuCommands* commands, PrGpuTexture texture, uint32_t before);

// How a command buffer ended, for the functions that wait for it.
enum {
    PrGpuOutcome_Done,          // it was submitted, and its work is done, or the device was lost first
    PrGpuOutcome_Cancelled,     // it was cancelled (prGpuCommandsCancel), and none of its work ran
};
typedef uint8_t PrGpuOutcome;

// Called once a command buffer has ended, with how it ended and the seconds that the device spent on its work. The
// seconds are zero without PrGpuFeatureFlag_Timestamps, if the device was lost first, or if it was cancelled. A
// submitted command buffer calls it on the device's thread once its work is done. A cancelled one calls it during
// prGpuCommandsCancel, on the caller's thread, so that the cancel is known once the call returns.
typedef void (*PrGpuDoneFn)(void* PR_NULLABLE context, PrGpuOutcome outcome, double seconds);

// Calls `done` once, when the command buffer's work is done or the command buffer is cancelled.
void prGpuCommandsOnDone(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context);

// The most spans of a command buffer that a device times, and what a span that the device does not time is numbered.
enum { kPrGpuMaxSpans = 512 };
enum { kPrGpuSpanUntimed = 0xffffffffu };

// Open and close a span of the command buffer's work, outside any pass, whose GPU time the device measures where it has
// PrGpuFeatureFlag_SpanTimestamps. The span holds the work recorded between the two calls, passes included. Spans do
// not nest, and each is closed before the command buffer is submitted. Spans past kPrGpuMaxSpans are not timed.
//
// A span costs some concurrency: on Metal the work before it and the work after it never share an encoder with it.
// Without the feature, the calls do nothing. The begin returns the index of the span's time in what a PrGpuSpansFn of
// the command buffer takes, which is the number of spans begun before it, or kPrGpuSpanUntimed if the device does not
// time it.
uint32_t prGpuCommandsBeginSpan(PrGpuCommands* commands);
void prGpuCommandsEndSpan(PrGpuCommands* commands);

// When a span ran on the GPU, in seconds after the earliest start of the command buffer's spans, and for how long its
// work ran. A span whose work the device did not time, or that held no work, begins and ends at zero.
//
// The device measures from the start of the span's first work to the end of its last. On a GPU that defers its fragment
// work by tiles, a pass's vertex work may start while the fragment work of the pass before it still runs, and its
// fragment work then waits for that work. So the spans of consecutive passes can overlap, and their durations add up to
// more than the command buffer's time. `busy` leaves out such waits where the device samples each stage, as Apple's
// GPUs do: it is the time during which at least one stage of the span's work ran. Elsewhere it is the span's duration.
//
// Busy times overlap where the work of several spans runs at once, so they say how long a span's work took, not what it
// cost the command buffer. `share` says that: each moment during which the work of several spans ran is split evenly
// between them, so the shares of the spans add up to the time during which any of their work ran.
typedef struct PrGpuSpanTime {
    double begin;
    double end;
    double busy;    // in seconds
    double share;   // in seconds
} PrGpuSpanTime;

// Called once a command buffer has ended, with the times of its spans in the order that they began, on the thread and
// at the time that a PrGpuDoneFn of the command buffer is called. The times are valid only during the call. They are
// empty if the device was lost first or the command buffer was cancelled.
typedef void (*PrGpuSpansFn)(void* PR_NULLABLE context, const PrGpuSpanTime* PR_NULLABLE spans, uint32_t count);

// Calls `spans` once the command buffer's work is done. Requires PrGpuFeatureFlag_SpanTimestamps.
void prGpuCommandsOnSpans(PrGpuCommands* commands, PrGpuSpansFn spans, void* PR_NULLABLE context);

// Called once a command buffer has ended, with the texels that a read recorded, in the texture's format, on the thread
// and at the time that a PrGpuDoneFn of the command buffer is called. The texels are valid only during the call. They
// are empty if the device was lost first or the command buffer was cancelled.
typedef void (*PrGpuReadFn)(void* PR_NULLABLE context, PrPixelView texels);

// Records a read of the first level of a 2D texture, outside any pass, and calls `read` with its texels once the
// command buffer's work is done. The texture is in `access` before and after the read.
void prGpuCommandsReadTexture(PrGpuCommands* commands, PrGpuTexture texture, uint32_t access, PrGpuReadFn read,
    void* PR_NULLABLE context);

// Opens or closes a named group of commands for debuggers and captures. Groups nest.
void prGpuCommandsPushGroup(PrGpuCommands* commands, PrStringView name);
void prGpuCommandsPopGroup(PrGpuCommands* commands);

// ---------------------------------------------------------------------------------------------------------------------
// Device work
//
// Work that code records for a device without a command buffer of its own, such as generating a texture's mipmaps or
// drawing into a texture that later work samples. Like an upload, it is the device's work: a command buffer submitted
// (prGpuCommandsSubmit) after a block of device work ends runs after it, and sees what it wrote. Code that produces
// resources records device work, and only the code that consumes them, such as a presenter, submits. A cancel
// (prGpuCommandsCancel) submits the device work recorded before it too, since the work runs whether or not the consumer
// presents what it recorded.
//
// A block of device work is what one prGpuCommandsBeginDeviceWork records until its prGpuCommandsEndDeviceWork, on one
// thread. Blocks are ordered as the program orders them: a block whose end happens before another's begin runs first,
// as on one thread, or on threads that order the two through a lock that each holds from its block's begin to its end.
// That is the order that code relies on when one block writes a resource and another reads it, which needs the same
// synchronization to agree on the resource's state. Blocks that nothing orders run in either order, and record without
// waiting for each other. A block begun within another on the same thread, as when drawing realizes a texture whose
// mipmaps it generates, records in place, ahead of the rest of the outer block.
//
// A submission or a cancel may wait briefly for a block that another thread is recording to end, when the device
// recorded it after work that the call submits. So a thread that submits or cancels holds no lock that code recording
// device work may take.
//
// Many pieces of code share the device work, so a block follows these rules:
//
// - No pass is open when a block begins or ends.
// - Groups (prGpuCommandsPushGroup) that a block opens, it closes.
// - The pipeline, root data and bindings are not known when a block begins, as after an application's own work
//   (prGpuNativeStateSync). A block sets what it uses.
// - A block leaves each resource that other code can reach in the accesses that it found it in, as an upload leaves a
//   texture in those of PrGpuAccessFlag_ShaderRead.
// - A block's command buffer is never submitted or cancelled, and presents no swap chain. A thread submits or cancels
//   no command buffer while it records a block, and waits for no submission or device work to complete.
//
// The submission that runs a block also completes it: its stream allocations stay valid until that submission's work is
// done, and the functions registered on it (prGpuCommandsOnDone, prGpuCommandsReadTexture) are called then. Nothing
// says when the next submission or cancel is, so code that needs a block's results soon is the code that submits. A
// device that runs work as soon as it is submitted runs a block as soon as its outermost block ends, which is the same
// order. A device that is destroyed with device work that no submission ran cancels it.

// Begins a block of device work, and returns the command buffer to record it into. Returns null if the device is lost
// or not ready.
PrGpuCommands* PR_NULLABLE prGpuCommandsBeginDeviceWork(PrGpuDevice* device);

// Ends a block of device work that prGpuCommandsBeginDeviceWork began on this thread. Its work stays queued for the
// device's next submission or cancel.
void prGpuCommandsEndDeviceWork(PrGpuCommands* commands);

// ---------------------------------------------------------------------------------------------------------------------
// Barriers

// How work reads or writes a resource. A barrier waits for the accesses before it and makes their writes visible to the
// accesses after it. On APIs with image layouts, a texture's accesses also decide its layout.
enum {
    PrGpuAccessFlag_IndexRead = 1u << 0,
    PrGpuAccessFlag_IndirectRead = 1u << 1,
    PrGpuAccessFlag_VertexRead = 1u << 2,           // shader reads in the vertex stage
    PrGpuAccessFlag_VertexWrite = 1u << 3,
    PrGpuAccessFlag_FragmentRead = 1u << 4,
    PrGpuAccessFlag_FragmentWrite = 1u << 5,
    PrGpuAccessFlag_ComputeRead = 1u << 6,
    PrGpuAccessFlag_ComputeWrite = 1u << 7,
    PrGpuAccessFlag_CopyRead = 1u << 8,
    PrGpuAccessFlag_CopyWrite = 1u << 9,
    PrGpuAccessFlag_ColorAttachment = 1u << 10,
    PrGpuAccessFlag_DepthStencilRead = 1u << 11,
    PrGpuAccessFlag_DepthStencilWrite = 1u << 12,
    PrGpuAccessFlag_Present = 1u << 13,

    // In the accesses before a barrier, says that the resource's contents need not survive it. The other accesses still
    // say what the barrier waits for.
    PrGpuAccessFlag_Discard = 1u << 14,

    PrGpuAccessFlag_ShaderRead = PrGpuAccessFlag_VertexRead | PrGpuAccessFlag_FragmentRead |
        PrGpuAccessFlag_ComputeRead,
    PrGpuAccessFlag_ShaderWrite = PrGpuAccessFlag_VertexWrite | PrGpuAccessFlag_FragmentWrite |
        PrGpuAccessFlag_ComputeWrite,

    // Every access that writes a resource.
    PrGpuAccessFlag_Write = PrGpuAccessFlag_ShaderWrite | PrGpuAccessFlag_CopyWrite | PrGpuAccessFlag_ColorAttachment |
        PrGpuAccessFlag_DepthStencilWrite,

    // Every access that a pass makes to its attachments.
    PrGpuAccessFlag_Attachment = PrGpuAccessFlag_ColorAttachment | PrGpuAccessFlag_DepthStencilRead |
        PrGpuAccessFlag_DepthStencilWrite,
};
typedef uint32_t PrGpuAccessFlags;

// Records a barrier on a buffer, or on subresources of a texture, outside any pass. The caller knows each resource's
// accesses and states them.
void prGpuCommandsBufferBarrier(PrGpuCommands* commands, PrGpuBuffer buffer, PrGpuAccessFlags before, PrGpuAccessFlags after);
void prGpuCommandsTextureBarrier(PrGpuCommands* commands, PrGpuTexture texture, PrGpuSubresources subresources,
    PrGpuAccessFlags before, PrGpuAccessFlags after);

// Records a barrier on all memory outside any pass. It changes no texture's layout.
void prGpuCommandsGlobalBarrier(PrGpuCommands* commands, PrGpuAccessFlags before, PrGpuAccessFlags after);

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Drawing to a set of attachments, recorded into a command buffer. A pass is either the device's own, which the device
// begins and ends, or it wraps a pass that the application has open in its native command buffer. No barriers are
// recorded in a pass. Passes of the device's own are in order on their attachments: a pass loads and writes them after
// the passes before it in the queue have written them, so passes that use a texture only as an attachment need no
// barrier between them.
typedef struct PrGpuPass PrGpuPass;

// What a pass does with an attachment's contents when it begins.
enum {
    PrGpuLoad_Keep,
    PrGpuLoad_Clear,
    PrGpuLoad_Discard,      // the contents are undefined
};
typedef uint8_t PrGpuLoad;

// What a pass does with an attachment's contents when it ends.
enum {
    PrGpuStore_Keep,
    PrGpuStore_Discard,
    PrGpuStore_Resolve,     // resolves the samples into `resolve`, and discards them

    // Resolves the samples into `resolve`, and keeps them, for a later pass that draws more over them and resolves
    // again.
    PrGpuStore_ResolveKeep,
};
typedef uint8_t PrGpuStore;

// An attachment: a texture, or one level and layer of it, and what the pass does with it.
typedef struct PrGpuAttachment {
    PrGpuTexture texture;
    PrGpuTexture resolve;   // the target of PrGpuStore_Resolve and PrGpuStore_ResolveKeep, or zero
    uint8_t level;
    uint16_t layer;
    PrGpuLoad load;
    PrGpuStore store;
} PrGpuAttachment;

// The attachments of a pass of the device's own, and the values that the pass clears them to. Or, a pass that the
// application has open in its native command buffer.
//
// A pass of several views draws each draw once for each view, as the views of a stereo display need. View i draws into
// layer i of every attachment, which is a 2D array of at least `viewCount` layers whose `layer` is zero. A vertex
// shader tells the views apart with pr/gpu.slang's prGpuView, and the pass's pipelines are compiled for its number of
// views. Loads, stores and clears act on every view's layer.
typedef struct PrGpuPassDesc {
    // A pass that the application began in the command buffer that the commands record into, of a kind that the device
    // supports. `nativeFormats` are the pass's attachment formats, and `nativeExtent` is its extent in target pixels.
    // The device begins no pass of its own, and ignores the fields below.
    const PrGpuNativeTarget* PR_NULLABLE native;
    PrGpuAttachmentFormats nativeFormats;
    PrUVec2 nativeExtent;

    uint8_t viewCount;                                  // at least one, and at most the device's maxViews
    uint8_t colorCount;
    PrGpuAttachment color[kPrGpuMaxColorAttachments];   // by color attachment
    PrColor clearColor[kPrGpuMaxColorAttachments];      // the values that Clear writes, by color attachment
    PrGpuAttachment depthStencil;                       // zero texture for none
    PrGpuLoad stencilLoad;
    PrGpuStore stencilStore;
    float clearDepth;
    uint8_t clearStencil;
    PrStringView name;                                  // a name for debuggers and captures, or empty
} PrGpuPassDesc;

// Returns a pass of one view over one color attachment, which it loads as `load` says, clears to `clear` if it clears
// it, and keeps.
PrGpuPassDesc prGpuPassDescColor(PrGpuTexture texture, PrGpuLoad load, PrColor clear);

// Begins a pass. The attachments of a pass of the device's own must be in the accesses of
// PrGpuAccessFlag_ColorAttachment and _DepthStencilWrite. A command buffer has at most one pass open.
PrGpuPass* prGpuPassBegin(PrGpuCommands* commands, const PrGpuPassDesc* desc);

// Ends the pass. Whoever begins a pass ends it. A pass of the device's own ends. A pass of the application's stays
// open, so that the application can draw more and end it.
void prGpuPassEnd(PrGpuPass* pass);

// Draws into a pass with native code below lib/gpu. `target` is the pass's target, of the native draw's kind. On a
// device that runs work as soon as it is submitted, the target is the first color attachment at its level and layer,
// and the draw reads textures through prGpuTextureNative. The target's objects are valid only during the call.
typedef void (*PrGpuNativeDrawFn)(void* PR_NULLABLE context, const PrGpuNativeTarget* target);

// Records a native draw of kind `kind` into the pass, in order with the pass's other work. The device must hand out the
// kind. The device calls `draw` while it records the draw, or, if it runs work when it is submitted, while the draw's
// work runs. A caller writes the same code for both.
//
// The draw may change any state of the pass that the native object reaches, as an application's own work does
// (prGpuNativeStateSync). So the pass's pipeline, root data, index buffer, viewport, scissor, blend constant and
// stencil reference are unset after it, and the pass's next draw sets those that it uses.
void prGpuPassNativeDraw(PrGpuPass* pass, PrGpuNativeTargetKind kind, PrGpuNativeDrawFn draw, void* PR_NULLABLE context);

// Returns the command buffer that the pass records into, through which its draws set their pipeline and root data.
PrGpuCommands* prGpuPassCommands(const PrGpuPass* pass);

// Returns the formats of the pass's attachments, which the pipelines of its draws must be compiled for.
PrGpuAttachmentFormats prGpuPassFormats(const PrGpuPass* pass);

// Returns the extent of the pass's attachments, in target pixels.
PrUVec2 prGpuPassExtent(const PrGpuPass* pass);

// Set the dynamic state of the draws recorded after the call: the viewport and depth range, the scissor rectangle in
// target pixels, the blend constant and the stencil reference. A pass begins with the viewport and scissor covering its
// attachments.
void prGpuPassSetViewport(PrGpuPass* pass, PrRect viewport, float minDepth, float maxDepth);
void prGpuPassSetScissor(PrGpuPass* pass, PrIRect scissor);
void prGpuPassSetBlendConstant(PrGpuPass* pass, PrColor constant);
void prGpuPassSetStencilReference(PrGpuPass* pass, uint8_t reference);

// Sets the index buffer of the indexed draws recorded after the call. Indices are bound because the hardware fetches
// them ahead of the vertex shader and reuses the vertices that it has transformed.
void prGpuPassSetIndexBuffer(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, bool wide);

// Sets the vertex buffer `slot`, below kPrGpuMaxVertexBuffers, of the draws recorded after the call, read from `offset`
// bytes into the buffer, a multiple of 4. The buffer has PrGpuBufferUsageFlag_Vertex, or is a buffer of the command
// buffer's stream. A native draw (prGpuPassNativeDraw) unsets every vertex buffer.
void prGpuPassSetVertexBuffer(PrGpuPass* pass, uint32_t slot, PrGpuBuffer buffer, uint64_t offset);

// Record draws with the pass's pipeline and root data, which are set through the pass's command buffer. An indirect
// draw, which requires PrGpuFeatureFlag_Indirect, reads `count` arguments, `stride` bytes apart, from `buffer` at
// `offset`.
void prGpuPassDraw(PrGpuPass* pass, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
    uint32_t firstInstance);
void prGpuPassDrawIndexed(PrGpuPass* pass, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex,
    int32_t vertexOffset, uint32_t firstInstance);
void prGpuPassDrawIndirect(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride);
void prGpuPassDrawIndexedIndirect(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride);

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

// The textures that a device presents to an application's surface, one frame at a time.
typedef struct PrGpuSwapChain PrGpuSwapChain;

// What a swap chain shows, from which its device chooses the format and the color space of its textures
// (PrGpuSwapChainInfo).
enum {
    // sRGB colors no brighter than SDR white. The textures hold encoded sRGB in 8 bits.
    PrGpuSwapChainIntent_Sdr,

    // Colors past sRGB's gamut and SDR white, where the window's display shows them. The textures hold what the
    // platform presents such colors in for the display, as each backend documents, and for a display that shows no more
    // than sRGB, what SDR holds, so that an application draws no more than the display shows.
    PrGpuSwapChainIntent_Hdr,

    // Colors past sRGB's gamut, no brighter than SDR white, where the window's display shows them. The textures hold
    // what the platform presents such colors in for the display, as each backend documents, and for a display of sRGB's
    // gamut, what SDR holds. The application keeps colors at or below SDR white.
    PrGpuSwapChainIntent_WideGamut,
};
typedef uint8_t PrGpuSwapChainIntent;

// How a swap chain presents.
enum {
    // Presents as soon as the frame's commands are done, from any thread, outside the window's display transaction.
    // While a window is being resized, it can show a frame at the wrong size.
    PrGpuSwapChainFlag_Threaded = 1 << 0,

    // Presents the textures' alpha, with premultiplied colors, so that whatever is behind a window shows where the
    // alpha is less than one. Without the flag, the window shows the textures as opaque. A window keeps the choice of
    // its first swap chain: on Windows, a transparent swap chain on a window that has shown an opaque one shows that
    // one's last frame through it. A window that may show what is behind it takes the flag from its first swap chain
    // on.
    PrGpuSwapChainFlag_Transparent = 1 << 1,
};
typedef uint8_t PrGpuSwapChainFlags;

// Where a window shows a frame of another size than its own, as while the window is resized and its frame at the new
// size is still to come.
enum {
    // At the window's top left, at the frame's own size, so that what the frame draws stays in place. The window cuts
    // off the frame past its edges.
    PrGpuSwapChainAnchor_TopLeft,

    // Scaled to fill the window.
    PrGpuSwapChainAnchor_Stretch,
};
typedef uint8_t PrGpuSwapChainAnchor;

// When a swap chain's frames reach the display.
enum {
    // At a vertical blank, each frame in turn: frames never tear, and a frame waits while the frames before it wait to
    // be shown.
    PrGpuSwapChainSync_Vsync,

    // At a vertical blank, the newest frame, which replaces a frame that waits to be shown: frames never tear or wait,
    // and those that the display has no blank for are never shown.
    PrGpuSwapChainSync_Latest,

    // As soon as the frame is done, whether or not the display is between blanks, so that a frame can tear where it
    // replaces the one before partway down the display.
    PrGpuSwapChainSync_Immediate,
};
typedef uint8_t PrGpuSwapChainSync;

// What a swap chain shows, and how it presents. prGpuSwapChainEnsure compares descriptions as bytes.
PR_NO_PADDING_BEGIN
typedef struct PrGpuSwapChainDesc {
    PrGpuSwapChainIntent intent;
    PrGpuSwapChainFlags flags;
    PrGpuSwapChainAnchor anchor;
    PrGpuSwapChainSync sync;
    PR_EQUALITY(PrGpuSwapChainDesc)
} PrGpuSwapChainDesc;
PR_NO_PADDING_END

// The format and the color space of the textures that a swap chain presents, which its device chooses for the swap
// chain's intent. They combine as follows:
//
// - Srgb on Bgra8: sRGB, encoded, in [0, 1]. A shader writes and blends the encoded values.
// - Srgb on Bgra8Srgb: sRGB in [0, 1], which a shader writes and blends in linear light, and the format encodes.
// - Srgb on Rgba16F: scRGB. Values outside [0, 1] show colors past sRGB's gamut and, on a display with
//   headroom, brighter than SDR white.
// - SrgbLinear on Rgba16F: linear scRGB.
// - Rec2100Pq on Rgb10A2: HDR10. A shader writes Rec. 2100 colors encoded with PQ, and the display shows their
//   absolute luminance.
//
// The device converts no colors.
typedef struct PrGpuSwapChainInfo {
    PrGpuFormat format;
    PrColorSpace space;
    PrGpuSwapChainIntent intent;    // the intent that the swap chain was created with

    // When the frames reach the display: as the description asked, or Vsync where the platform lacks that, as each
    // backend documents.
    PrGpuSwapChainSync sync;

    // The luminance in cd/m² of a linear 1 in the textures' color space, before its encoding, or 0 where the space's
    // values are relative to SDR white: 80 in linear scRGB (SrgbLinear on Windows and Linux), 10000 in HDR10
    // (Rec2100Pq), and 0 in sRGB and in extended sRGB on Apple's platforms (EDR), where SDR white is 1 whatever the
    // display shows it as. It says what the textures' values mean, and nothing about the display: the display's SDR
    // white comes from the application's display (PrColorDisplay's sdrWhite), and prGpuSdrWhite combines the two.
    float unitNits;
} PrGpuSwapChainInfo;

// Creates a swap chain that presents to `surface`, which must outlive it. Without PrGpuSwapChainFlag_Threaded, a frame
// presents within the window's display transaction: from the thread that runs the window, while it draws a frame, so
// that a resize shows each frame at the window's size. Returns NotSupported for a kind of surface the device cannot
// present to, and Lost if the device is lost. On failure, `*out` is null.
PrStatus prGpuSwapChainCreate(PrGpuDevice* device, PrSurface surface, const PrGpuSwapChainDesc* desc,
    PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out);

// Makes `*swapChain` a swap chain of `device` that presents to `surface` as `desc` describes. If `*swapChain` already
// is one, keeps it and returns Ok. Otherwise destroys `*swapChain`, if it is not null, creates a swap chain as
// prGpuSwapChainCreate does, and returns that call's status. Returns Lost, after destroying `*swapChain`, if the device
// is lost. An application calls this before each frame, so that a new device, surface or description replaces the swap
// chain. The device of an existing `*swapChain` must not have been destroyed. On failure, `*swapChain` is null.
PrStatus prGpuSwapChainEnsure(PrGpuDevice* device, PrSurface surface, const PrGpuSwapChainDesc* desc,
    PrGpuSwapChain* PR_NULLABLE* PR_NONNULL swapChain);

// Waits for the frames in flight, then frees the swap chain and the textures of its images.
void prGpuSwapChainDestroy(PrGpuSwapChain* PR_NULLABLE swapChain);

// Returns the format and the color space of the textures that the swap chain presents. They follow the window's display
// for the swap chain's intent, and change when a texture is acquired after the window moves to another display or the
// display's mode changes, so an application reads them for each texture that it acquires.
PrGpuSwapChainInfo prGpuSwapChainInfo(const PrGpuSwapChain* swapChain);

// Returns SDR white as a linear value in the color space of a swap chain that `info` describes, for a display that
// shows SDR white at `sdrWhiteNits` cd/m², or 0 if that is not known: 1 where the space is relative to SDR white
// (PrGpuSwapChainInfo's unitNits is 0), and otherwise the display's SDR white over unitNits. Where the display's is not
// known it takes 80 cd/m² in scRGB, Windows' own, and 203 cd/m² in HDR10, ITU-R BT.2408's reference white.
float prGpuSdrWhite(PrGpuSwapChainInfo info, float sdrWhiteNits);

// Waits until the swap chain can take another frame: until the display has taken enough of the frames presented before.
// An application that calls it before it reads input and builds a frame builds the frame from the latest input. If the
// application has not waited since its last frame, acquiring a texture waits as this does. On a platform that waits
// only to acquire a texture, such as Metal, this returns at once.
void prGpuSwapChainWait(PrGpuSwapChain* swapChain);

// The most views that a frame has.
enum { kPrGpuMaxViews = 4 };

// What one view of a frame draws to: a viewport, in target pixels, of a layer of the frame's textures.
typedef struct PrGpuView {
    PrIRect viewport;
    uint16_t layer;
} PrGpuView;

// The textures that a frame draws to, and its views. `color` is a render target, which is not copied, sampled or read
// back. `depth` is the depth that the surface takes with the frame, or zero for a surface that takes none, as a window
// does. A window's frame has one view, the whole of the only layer of its texture. An immersive surface's frame has a
// view for each eye.
typedef struct PrGpuSwapChainFrame {
    PrGpuTexture color;
    PrGpuTexture depth;
    uint8_t viewCount;
    PrGpuView views[kPrGpuMaxViews];
} PrGpuSwapChainFrame;

// Acquires the frame that the application draws next, at `extent` in target pixels, for a surface whose extent the
// application chooses, as a window's. The compositor of an immersive surface chooses the extent, and `extent` is
// ignored: such a frame is the one that the surface's session began (pr/surface.h). The frame's textures are in the
// accesses of Discard until the frame draws to them. Returns InvalidState if the surface cannot provide a frame now,
// such as while its window is hidden, the extent is empty or no session's frame is begun, Limit for an extent larger
// than the device allows, and Lost if the device is lost. On failure, `*out` is zero.
PrStatus prGpuSwapChainAcquire(PrGpuSwapChain* swapChain, PrUVec2 extent, PrGpuSwapChainFrame* out);

// Presents the acquired texture once `commands` are done. The texture must be in the accesses of
// PrGpuAccessFlag_Present by the end of the commands. The application submits `commands` after this call, and does not
// use the texture again.
void prGpuSwapChainPresent(PrGpuSwapChain* swapChain, PrGpuCommands* commands);

// Called on the device's thread once the frame that a swap chain captured is done. `texels` holds the frame in the
// format and color space of `info`, which is the swap chain's info at the time the frame acquired its texture
// (prGpuSwapChainInfo). The texels are valid only during the call. They are empty if the device was lost first.
typedef void (*PrGpuCaptureFn)(void* PR_NULLABLE context, PrPixelView texels, PrGpuSwapChainInfo info);

// Captures the next frame that the swap chain acquires a texture for. That frame draws into a texture that the swap
// chain makes, of the format and the extent that a texture of the surface would have, so every pipeline made for the
// swap chain draws into it. The frame's acquire neither takes a texture from the surface nor waits for one, so a frame
// is captured while the surface shows nothing, as while the display sleeps. The frame's present reads the texture back
// and presents nothing, so the surface keeps the frame before it, and `capture` takes the texels once the frame's
// commands are done. A second request before that frame replaces the first's function. Called on the thread that
// acquires the swap chain's textures.
void prGpuSwapChainRequestCapture(PrGpuSwapChain* swapChain, PrGpuCaptureFn capture, void* PR_NULLABLE context);

// Drops a request that no frame has taken.
void prGpuSwapChainCancelCapture(PrGpuSwapChain* swapChain);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

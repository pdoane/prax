// What the Metal backends share: resources and their residency, formats, the stream, uploads' staging, swap chains, and
// the commands whose Objective-C selectors both APIs spell alike.
//
// Metal has no descriptor heap, so a bindless device keeps two buffers of 8-byte entries that shaders index by handle
// (pr/gpu.slang): resources, where an entry is a texture's MTLResourceID or a buffer's GPU address, and samplers, where
// it is a sampler's MTLResourceID. A command buffer binds push data at buffer index 0, uniforms at 1, the resource heap
// at 2 and the sampler heap at 3. Push data and uniforms go into the command buffer's stream. The slots follow at the
// indices of GpuMetalBinding and GpuMetalTextureBinding, which pr/gpu.slang declares alike, and then a pass's view base
// (GpuMetalView). Resources are untracked, so a backend orders work by itself. A device with a residency set keeps
// every resource in it, and the queue holds the set. A bindless device has one, because its shaders reach resources
// that no encoder binds. A device without a residency set relies on its encoders, which make resident the resources
// that they bind to slots.
//
// A destroyed object is kept until every command buffer that began before its destruction is done, since any of them
// may use it. A fence is reached once its submission and those before it are done and the functions that wait for the
// submission have run.
//
// Objects are held with manual reference counting: these files are compiled without ARC, so that structures that run no
// constructors can hold them.

#pragma once

#include "pr/atomic.h"
#include "pr/gpu_backend.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

#include "gpu/backends/shared/src/gpu_shared_device.h"
#include "gpu/backends/shared/src/gpu_shared_upload.h"

// The system APIs that the structures below name. A swap chain presents to an AppKit view on macOS, and to a UIKit view
// elsewhere.
#if TARGET_OS_OSX
#import <AppKit/AppKit.h>
#else
#import <UIKit/UIKit.h>
#endif
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#if __has_feature(objc_arc)
#error "the Metal backends hold Objective-C objects in plain structures, and are compiled without ARC"
#endif

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The handles that a device gives out, of resources and of samplers, and the pipelines that it holds. Slot zero of each
// is never used, so that zero is none. The most resources and samplers that Metal's argument buffers of tier 2 reach.
constexpr uint32_t kGpuMetalMaxResources = 500000;
constexpr uint32_t kGpuMetalMaxSamplers = 2048;

// The number of slots of each kind.
constexpr uint32_t kGpuMetalBufferSlots = 8;
constexpr uint32_t kGpuMetalRwBufferSlots = 8;
constexpr uint32_t kGpuMetalTextureSlots = 16;
constexpr uint32_t kGpuMetalRwTextureSlots = 8;

// The buffer indices of root data, heaps, buffer slots and the view base, as pr/gpu.slang binds them, and of vertex
// buffers, which a pipeline's vertex descriptor reads.
enum {
    GpuMetalBinding_Push = 0,
    GpuMetalBinding_Uniforms = 1,
    GpuMetalBinding_Resources = 2,
    GpuMetalBinding_Samplers = 3,
    GpuMetalBinding_Buffers = 4,
    GpuMetalBinding_RwBuffers = GpuMetalBinding_Buffers + kGpuMetalBufferSlots,
    GpuMetalBinding_View = GpuMetalBinding_RwBuffers + kGpuMetalRwBufferSlots,
    GpuMetalBinding_Vertices,
    GpuMetalBinding_Count = GpuMetalBinding_Vertices + kPrGpuMaxVertexBuffers,
};
typedef uint32_t GpuMetalBinding;

// The index of the function constant that turns on a vertex function's layer output, which cmake/shader_library.cmake
// makes depend on it: above the indices that Slang gives a shader's own specialization constants. A device without
// layered rendering compiles its pipelines without the output.
constexpr NSUInteger kGpuMetalLayeredConstant = 0x7fff;

// What a draw adds to the view and the layer that Metal's amplification gives it, as pr/gpu.slang's PrGpuViewBase reads
// it. A pass that Metal amplifies has a zero base. A pass of several views on a device that cannot amplify them draws
// each draw once for each view, with the view's base.
struct GpuMetalView {
    uint32_t view;
    uint32_t layer;
};

// The texture indices of texture slots, as pr/gpu.slang binds them. A Texture slot's sampler is at the slot's own
// sampler index.
enum {
    GpuMetalTextureBinding_Textures = 0,
    GpuMetalTextureBinding_RwTextures = GpuMetalTextureBinding_Textures + kGpuMetalTextureSlots,
    GpuMetalTextureBinding_Count = GpuMetalTextureBinding_RwTextures + kGpuMetalRwTextureSlots,
};
typedef uint32_t GpuMetalTextureBinding;

// The bytes of a stream block.
constexpr uint64_t kGpuMetalStreamBlock = uint64_t(1) << 20;

// The alignment of root data, which shaders read as a constant buffer. Simulator requires constant buffer offsets of
// 256 bytes, and Apple silicon requires 4.
#if TARGET_OS_SIMULATOR
constexpr uint64_t kGpuMetalRootAlignment = 256;
#else
constexpr uint64_t kGpuMetalRootAlignment = 16;
#endif

// How a device reaches its resources (gpuMetalDeviceOpen).
enum {
    // The device has PrGpuFeatureFlag_Bindless. Without it, the device binds resources only to slots, and refuses a
    // pipeline that reads the heaps.
    GpuMetalDeviceFlag_Bindless = 1u << 0,

    // The device keeps its resources in a residency set. A bindless device needs one, and so does a device whose
    // encoders do not make resident what they bind, as Metal 4's do not.
    GpuMetalDeviceFlag_Residency = 1u << 1,
};
typedef uint8_t GpuMetalDeviceFlags;

// What a resource slot holds.
enum {
    GpuMetalSlot_Free,
    GpuMetalSlot_Buffer,
    GpuMetalSlot_Texture,
};
typedef uint8_t GpuMetalSlot;

// A resource slot.
struct GpuMetalResource {
    GpuMetalSlot kind;
    union {
        PrGpuBufferDesc buffer;
        PrGpuTextureDesc texture;
    };
    id PR_NULLABLE object;              // id<MTLBuffer> or id<MTLTexture>, retained, or nil for a planar texture

    // An adopted texture's release callback, called once the texture and its views are freed. Each holds a reference.
    GpuSharedAdoption* PR_NULLABLE adoption;

    // A texture of a planar format: its IOSurfaceRef, retained, the id<MTLTexture> over each of its planes, retained,
    // which uploads write, and the slot of each, which shaders sample.
    id PR_NULLABLE surface;
    id PR_NULLABLE planes[3];
    uint32_t planeIds[3];               // the slots of the textures of its planes, which go with it
};

// How a deferred pipeline's compilation ended, or that it has not.
enum : uint32_t {
    GpuMetalCompile_Running,
    GpuMetalCompile_Done,
    GpuMetalCompile_Failed,
};
typedef uint32_t GpuMetalCompile;

// A render pipeline that Metal compiles after its creation returns. Its completion handler and its pipeline each hold a
// reference, and the last to drop one (gpuMetalPendingDrop) frees it, and the state that the pipeline did not adopt.
struct GpuMetalPending {
    Atomic<uint32_t> references;
    Atomic<uint32_t> outcome;                          // GpuMetalCompile
    id PR_NULLABLE state;                              // id<MTLRenderPipelineState>, retained, once Done
};

// A pipeline of either kind, with the state that a render encoder sets for it.
struct GpuMetalPipeline {
    bool compute;
    bool failed;                                       // its deferred compilation failed
    GpuMetalPending* PR_NULLABLE pending;              // its deferred compilation, until it is ready
    id PR_NULLABLE state;                              // id<MTLRenderPipelineState> or id<MTLComputePipelineState>,
                                                       // retained
    id<MTLDepthStencilState> PR_NULLABLE depthStencil; // retained
    MTLPrimitiveType primitive;
    MTLCullMode cull;
    MTLWinding winding;
    float depthBias;
    float depthBiasSlope;
    float depthBiasClamp;
    MTLSize groupSize;
};

// An object that waits to be freed until every command buffer that began before `serial` is done.
enum {
    GpuMetalRetiredKind_Resource,
    GpuMetalRetiredKind_Pipeline,
};
typedef uint8_t GpuMetalRetiredKind;

// An object that waits to be freed, and the serial that it waits for.
struct GpuMetalRetired {
    uint64_t serial;
    GpuMetalRetiredKind kind;
    uint32_t slot;
};

// A block of shared memory that the stream writes into, with a resource slot so that shaders can read it.
struct GpuMetalBlock {
    id<MTLBuffer> PR_NULLABLE buffer;   // retained
    uint32_t slot;
    uint64_t used;
};

// What a command buffer held, which is free again once its fence is reached. A backend's own kinds start at Backend,
// and its `heldRecycle` takes them.
enum {
    GpuMetalHeldKind_StreamBlock,
    GpuMetalHeldKind_Backend,
};
typedef uint8_t GpuMetalHeldKind;

// One thing that a command buffer held, and the fence that frees it.
struct GpuMetalHeld {
    PrGpuFence fence;
    GpuMetalHeldKind kind;
    GpuMetalBlock block;                // the blocks
    id PR_NULLABLE object;              // a backend's own object, retained
};

// A command buffer that is begun or in flight, and the fence that it completes at once it is submitted.
struct GpuMetalInFlight {
    uint64_t serial;
    PrGpuFence fence;                   // zero until submitted
};

// A function that a command buffer calls once it is done.
struct GpuMetalDone {
    PrGpuDoneFn done;
    void* PR_NULLABLE context;
};

// A shader library, one metallib that holds every entry point.
struct GpuMetalLibrary : GpuSharedLibrary {
    id<MTLLibrary> library;             // retained
};

// A drawable that presents with a command buffer.
struct GpuMetalDrawable {
    id PR_NULLABLE drawable;            // id<CAMetalDrawable>, retained, or nil for a compositor's drawable
    bool transactional;                 // presents within the window's display transaction

    // A compositor's drawable, which is valid until its session ends the frame after the submission, and what encodes
    // its present in the command buffer that draws it, just before it is committed.
    void* PR_NULLABLE compositorDrawable;
    void (*PR_NULLABLE encodePresent)(void* drawable, id commandBuffer);
};

struct GpuMetalPass;

// The resources bound to a command buffer's slots, by the indices that encoders bind them at: buffers by
// GpuMetalBinding from GpuMetalBinding_Buffers, and textures by GpuMetalTextureBinding. The objects are held by the
// device's tables.
struct GpuMetalSlots {
    id<MTLBuffer> PR_NULLABLE buffers[kGpuMetalBufferSlots + kGpuMetalRwBufferSlots];
    NSUInteger bufferOffsets[kGpuMetalBufferSlots + kGpuMetalRwBufferSlots];
    id<MTLTexture> PR_NULLABLE textures[GpuMetalTextureBinding_Count];
    id<MTLSamplerState> PR_NULLABLE samplers[kGpuMetalTextureSlots];
};

// The state of a command buffer that the backends share, at the start of each backend's own.
struct GpuMetalCommands : GpuSharedCommands {
    uint64_t serial;                    // the order in which command buffers began
    GpuMetalPass* PR_NULLABLE pass;     // the open pass
    PrGpuNativeStateFlags changed;      // the state of the application's pass that changed since the last sync
    uint32_t pipeline;                  // the pipeline of dispatches and draws
    GpuMetalSlots slots;
    RawArray<GpuMetalBlock> blocks;     // the blocks of the stream
    RawArray<GpuMetalDrawable> drawables;
    RawArray<GpuMetalDone> dones;
    RawArray<void*> scratch;               // what the stream gave out once the device had no memory left
};

// A pass of either API.
struct GpuMetalPass : GpuSharedPass {
    id encoder;                         // id<MTLRenderCommandEncoder> or id<MTL4RenderCommandEncoder>, retained
    PrGpuBuffer indexBuffer;
    uint64_t indexOffset;
    MTLIndexType indexType;
    bool eachView;                      // true if each draw is drawn once for each view, since Metal cannot amplify

    // On Metal 4, the address of the pass's view bases in the stream, kGpuMetalRootAlignment apart.
    uint64_t viewBases;
};

// A swap chain over a Metal layer.
struct GpuMetalSwapChain : GpuSharedSwapChain {
    CAMetalLayer* layer;                      // retained
#if TARGET_OS_OSX
    NSView* view;                             // the view that the layer backs or the view hosts, not retained
#else
    UIView* view;                             // the view whose layer the layer is, not retained
#endif
    PrGpuSwapChainIntent intent;
    bool transactional;                       // true unless the swap chain was created PrGpuSwapChainFlag_Threaded
    id<CAMetalDrawable> PR_NULLABLE drawable; // the drawable of the acquired frame, retained
    PrGpuTexture texture;                     // the drawable's texture, while it is acquired
};

// A copy of a staged upload into a texture.
struct GpuMetalTextureCopy {
    id<MTLBuffer> staging;
    uint64_t at;                        // the byte offset of the first slice in `staging`
    uint32_t rowBytes;
    uint64_t sliceBytes;
    uint32_t slices;
    id<MTLTexture> texture;
    const PrGpuTextureRegion* region;
    bool is3d;
    bool barrier;                       // the batch wrote the texture since its last barrier
};

// The state of a device that the backends share, at the start of each backend's own.
struct GpuMetalDevice : GpuSharedDevice {
    id<MTLDevice> device;                            // retained
    id queue;                                        // id<MTLCommandQueue> or id<MTL4CommandQueue>, retained
    Atomic<uint64_t> done;                           // the fence of the last submission that is done
    PrMutex doneMutex;                               // guards raising `done`, for doneSignal
    PrCondition doneSignal;                          // broadcast when `done` rises
    RawArray<PrGpuFence> doneAhead;                  // the fences that completed ahead of one before them, under
                                                     // doneMutex
    bool bindless;                                   // has PrGpuFeatureFlag_Bindless
    bool layered;                                    // renders to the layers of an array within a pass
    bool compositorPresents;                         // the backend encodes a GpuMetalDrawable's encodePresent
    id<MTLResidencySet> PR_NULLABLE residency;       // retained; null without GpuMetalDeviceFlag_Residency
    id<MTLBuffer> resourceHeap;                      // retained
    id<MTLBuffer> samplerHeap;                       // retained
    Atomic<bool> lost;
    char adapter[128];                      // the adapter's name, in UTF-8

    // What a backend does for the shared code, each with the mutex held: opens the batch of uploads if it is not open,
    // commits the open batch ahead of whatever is submitted after it, encodes a copy into a texture in the open batch,
    // and takes back what a command buffer held of the backend's own kinds.
    void (*uploadsOpen)(GpuMetalDevice* d);
    void (*uploadsSubmit)(GpuMetalDevice* d);
    void (*uploadsCopyTexture)(GpuMetalDevice* d, const GpuMetalTextureCopy& copy);
    void (*PR_NULLABLE heldRecycle)(GpuMetalDevice* d, GpuMetalHeld& held);

    // The functions of the backend's command buffers and swap chains, which the shared code installs as it makes them.
    const PrGpuCommands* commandsFunctions;
    const PrGpuSwapChain* swapChainFunctions;

    // The mutex guards everything below, except the tables' references. The tables never move, so that recording reads
    // them without it.
    PrMutex mutex;
    GpuSharedTable<GpuMetalResource> resources;           // by slot
    GpuSharedTable<id<MTLSamplerState>> samplers;         // by slot
    GpuSharedTable<GpuMetalPipeline> pipelines;
    bool residencyDirty;

    PrGpuFence submitted;                   // the last fence that a submission returned
    uint64_t serial;                        // the serial of the next command buffer
    RawArray<GpuMetalInFlight> inFlight;    // in the order of their submission
    RawArray<GpuMetalRetired> retired;
    RawArray<GpuMetalHeld> held;
    RawArray<GpuMetalBlock> streamBlocks;      // free

    // The staging and buffer copies of the open batch of uploads, and the serial of its command buffer.
    uint64_t uploadSerial;
    GpuSharedStaging staging;
    GpuSharedUploadBatch uploadBatch;
};

// Returns the device's shared state.
inline GpuMetalDevice* gpuMetalDeviceFrom(PrGpuDevice* device) {
    return static_cast<GpuMetalDevice*>(device);
}

// Returns the device's shared state, for reading.
inline const GpuMetalDevice* gpuMetalDeviceFrom(const PrGpuDevice* device) {
    return static_cast<const GpuMetalDevice*>(device);
}

// Returns the command buffer's shared state.
inline GpuMetalCommands* gpuMetalCommandsFrom(PrGpuCommands* commands) {
    return static_cast<GpuMetalCommands*>(commands);
}

// The functions of command buffers, passes and swap chains that the backends share, which their tables name.
void* gpuMetalCommandsStream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer,
    uint64_t* offset);
void gpuMetalCommandsOnDone(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context);
void gpuMetalPassSetViewport(PrGpuPass* handle, PrRect viewport, float minDepth, float maxDepth);
void gpuMetalPassSetScissor(PrGpuPass* handle, PrIRect scissor);
void gpuMetalPassSetBlendConstant(PrGpuPass* handle, PrColor constant);
void gpuMetalPassSetStencilReference(PrGpuPass* handle, uint8_t reference);
void gpuMetalPassSetIndexBuffer(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, bool wide);
void gpuMetalSwapChainDestroy(PrGpuSwapChain* handle);
void gpuMetalSwapChainWait(PrGpuSwapChain* handle);
void gpuMetalSwapChainPresent(PrGpuSwapChain* handle, PrGpuCommands* commands);

// Returns an autoreleased string of the view.

// Conversions from the interface's values to Metal's.
MTLPixelFormat gpuMetalPixelFormat(PrGpuFormat format);
PrGpuFormat gpuMetalFormatFromPixelFormat(MTLPixelFormat format);
MTLCompareFunction gpuMetalCompare(PrGpuCompare compare);
MTLBlendFactor gpuMetalBlendFactor(PrGpuBlendFactor factor, bool alpha);
MTLBlendOperation gpuMetalBlendOp(PrGpuBlendOp op);
MTLPrimitiveType gpuMetalPrimitive(PrGpuTopology topology);
MTLPrimitiveTopologyClass gpuMetalTopologyClass(PrGpuTopology topology);

// Returns the vertex descriptor of a vertex layout, autoreleased, with its buffers at GpuMetalBinding_Vertices, or nil
// for a layout without attributes.
MTLVertexDescriptor* PR_NULLABLE gpuMetalVertexDescriptor(const PrGpuVertexLayout& layout);

// The stages of the work that makes accesses.
MTLStages gpuMetalStages(PrGpuAccessFlags access);

// Puts an object into a new resource slot, adds it to the residency set and writes its heap entry. Returns zero if no
// slot is left. The Locked form's caller holds the mutex.
uint32_t gpuMetalResourceAddLocked(GpuMetalDevice* d, GpuMetalSlot kind, id object, uint64_t entry);
uint32_t gpuMetalResourceAdd(GpuMetalDevice* d, GpuMetalSlot kind, id object, uint64_t entry);

// Frees what the command buffers that are done held: retired objects, and the blocks and objects of their recording.
// The caller holds the mutex.
void gpuMetalCollect(GpuMetalDevice* d);

// Retires an object, which is freed once the command buffers that began before now are done.
void gpuMetalRetire(GpuMetalDevice* d, GpuMetalRetiredKind kind, uint32_t slot);

// Commits the residency set if it changed. The caller holds the mutex.
void gpuMetalCommitResidency(GpuMetalDevice* d);

// Return the object of a resource slot.
id<MTLBuffer> gpuMetalBuffer(const GpuMetalDevice* d, uint32_t slot);
id<MTLTexture> gpuMetalTexture(const GpuMetalDevice* d, uint32_t slot);

// Implement prGpuDeviceWait and prGpuDeviceWaitIdle.
void gpuMetalWait(PrGpuDevice* device, PrGpuFence fence);
void gpuMetalWaitIdle(PrGpuDevice* device);

// Puts a pipeline into a new id, or returns zero if none is left.
uint32_t gpuMetalPipelineAdd(GpuMetalDevice* d, const GpuMetalPipeline& pipeline);

// Drops one of the references to a deferred pipeline's compilation.
void gpuMetalPendingDrop(GpuMetalPending* pending);

// The descriptors of a bottom level of `count` geometries and of a top level of `count` instances, and the instances'
// descriptors, written to `out`. Each descriptor is autoreleased.
MTLPrimitiveAccelerationStructureDescriptor* gpuMetalBottomLevelDescriptor(const GpuMetalDevice* d,
    const PrGpuTriangles* geometries, uint32_t count);
MTLInstanceAccelerationStructureDescriptor* gpuMetalTopLevelDescriptor(uint32_t count);
void gpuMetalWriteInstances(const GpuMetalDevice* d, const PrGpuInstance* instances, uint32_t count,
    MTLIndirectAccelerationStructureInstanceDescriptor* out);

// Allocates `size` bytes of the stream, at kGpuMetalStreamAlignment, in a block that the command buffer holds.
void* gpuMetalStream(GpuMetalDevice* d, GpuMetalCommands* c, uint64_t size, uint64_t alignment, uint32_t* slot,
    uint64_t* offset);

// Sets a graphics pipeline's state on a render encoder of either API.
void gpuMetalRenderPipelineSet(const GpuMetalPipeline& p, id encoder);

// Acquires a swap chain's next drawable, at `extent`.
PrStatus gpuMetalSwapChainAcquire(PrGpuSwapChain* handle, PrUVec2 extent, PrGpuSwapChainFrame* out);

// Runs what a submission's completion does: reports an error, calls `dones` with `outcome` and frees them, and raises
// the device's count of fences done. Called once for each fence, in any order, and for the fence of a cancelled command
// buffer during its cancel.
void gpuMetalSubmissionDone(GpuMetalDevice* d, PrGpuFence fence, GpuMetalDone* PR_NULLABLE dones, uint32_t doneCount,
    NSError* PR_NULLABLE error, PrGpuOutcome outcome, double seconds);

// Records that a submission committed at `fence`: its command buffer's serial, and the stream blocks that it holds. The
// caller holds the mutex.
void gpuMetalSubmissionRecord(GpuMetalDevice* d, GpuMetalCommands* c, PrGpuFence fence);

// Records that the open batch of uploads committed at `fence`, and empties the batch. The caller holds the mutex.
void gpuMetalUploadsRecord(GpuMetalDevice* d, PrGpuFence fence);

// Returns a copy of the command buffer's functions to call once it is done, for its submission's completion to free.
GpuMetalDone* PR_NULLABLE gpuMetalDonesCopy(const GpuMetalCommands* c);

// Fills in a new command buffer's device and serial. The caller holds the mutex.
void gpuMetalCommandsInit(GpuMetalDevice* d, GpuMetalCommands* c);

// Frees a command buffer after its submission. The caller has released its drawables.
void gpuMetalCommandsDestroy(GpuMetalCommands* c);

// Fills a graphics pipeline's state that both APIs describe alike: its depth and stencil state, and what the render
// encoder sets. The caller sets `state`.
GpuMetalPipeline gpuMetalPipelineFromDesc(GpuMetalDevice* d, const PrGpuGraphicsPipelineDesc* desc);

// Sets the pipeline of the command buffer's next dispatches and draws, on the open pass if there is one.
void gpuMetalCommandsSetPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline);

// Record a resource bound to one of the command buffer's slots, and return the slot's buffer or texture index.
uint32_t gpuMetalSlotsSetBuffer(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuBuffer buffer,
    uint64_t offset);
uint32_t gpuMetalSlotsSetRwBuffer(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuBuffer buffer,
    uint64_t offset);
uint32_t gpuMetalSlotsSetTexture(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuTexture texture,
    PrGpuSampler sampler);
uint32_t gpuMetalSlotsSetRwTexture(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuTexture texture);

// Returns whether a pipeline's functions, as Metal reflects their bindings, read the heaps, which only a bindless
// device lets them read.
bool gpuMetalBindingsReadHeaps(NSArray<id<MTLBinding>>* PR_NULLABLE bindings);

// Encode copies on an encoder of either API that takes copies.
void gpuMetalEncodeCopyTexture(const GpuMetalDevice* d, id encoder, PrGpuTexture source,
    const PrGpuTextureRegion* sourceRegion, PrGpuTexture target, const PrGpuTextureRegion* targetRegion);
void gpuMetalEncodeCopyBufferToTexture(const GpuMetalDevice* d, id encoder, PrGpuBuffer source, uint64_t sourceOffset,
    uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target, const PrGpuTextureRegion* targetRegion);
void gpuMetalEncodeCopyTextureToBuffer(const GpuMetalDevice* d, id encoder, PrGpuTexture source,
    const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
    uint32_t layerBytes);
void gpuMetalEncodeUploadCopies(const GpuMetalDevice* d, id encoder);
void gpuMetalEncodeTextureCopy(id encoder, const GpuMetalTextureCopy& copy);

// Marks the state of the application's pass that the device changed. The state of the device's own encoders ends with
// them.
void gpuMetalPassChanged(GpuMetalPass* pass, PrGpuNativeStateFlags flags);

// Returns the function constants that a pipeline of the device is compiled with: the device's, and its specialization.
MTLFunctionConstantValues* gpuMetalFunctionConstants(const GpuMetalDevice* d,
    const PrGpuSpecialization* specialization);

// Fills a device's shared state and the functions that the backends share. The backend's constructor calls
// gpuMetalDeviceInstall. The backend's initialization calls gpuMetalDeviceOpen, which takes `device`, then creates the
// queue and calls gpuMetalDeviceAddQueue, which takes the queue and adds the residency set to it.
void gpuMetalDeviceInstall(GpuMetalDevice* d, PrGpuDeviceLimits limits);
void gpuMetalDeviceOpen(GpuMetalDevice* d, id<MTLDevice> device, GpuMetalDeviceFlags flags);
void gpuMetalDeviceAddQueue(GpuMetalDevice* d, id queue);

// Frees a device's shared state, whether its initialization succeeded or failed. The backend has freed its own.
void gpuMetalDeviceReset(GpuMetalDevice* d);

// Wraps a texture created outside the device, such as a drawable's, as a device texture. The device retains it until
// the texture is destroyed.
PrStatus gpuMetalTextureWrap(GpuMetalDevice* d, id<MTLTexture> texture, PrGpuTextureUsageFlags usage, PrGpuTexture* out);

// Adopts an id<MTLTexture> created outside lib/gpu as a device texture (PrGpuDevice::textureAdopt). The device retains
// it until the texture is destroyed.
PrStatus gpuMetalTextureAdopt(PrGpuDevice* device, const PrGpuNativeTexture* native, const PrGpuTextureDesc* desc,
    PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out);

// Fills a pass's color attachment in a pipeline descriptor of either API, other than whether it blends.
template <typename Attachment>
void gpuMetalColorAttachmentFill(Attachment* PR_NONNULL a, PrGpuFormat format, const PrGpuBlend& blend) {
    a.pixelFormat = gpuMetalPixelFormat(format);
    a.sourceRGBBlendFactor = gpuMetalBlendFactor(blend.colorSource, false);
    a.destinationRGBBlendFactor = gpuMetalBlendFactor(blend.colorTarget, false);
    a.rgbBlendOperation = gpuMetalBlendOp(blend.colorOp);
    a.sourceAlphaBlendFactor = gpuMetalBlendFactor(blend.alphaSource, true);
    a.destinationAlphaBlendFactor = gpuMetalBlendFactor(blend.alphaTarget, true);
    a.alphaBlendOperation = gpuMetalBlendOp(blend.alphaOp);
    PrGpuColorWriteFlags write = blend.write != 0 ? blend.write : PrGpuColorWriteFlag_All;
    a.writeMask = ((write & PrGpuColorWriteFlag_Red) ? MTLColorWriteMaskRed : 0) |
        ((write & PrGpuColorWriteFlag_Green) ? MTLColorWriteMaskGreen : 0) |
        ((write & PrGpuColorWriteFlag_Blue) ? MTLColorWriteMaskBlue : 0) |
        ((write & PrGpuColorWriteFlag_Alpha) ? MTLColorWriteMaskAlpha : 0);
}

// Returns true if Metal amplifies the vertices of a pass of `viewCount` views on the device. Without amplification, a
// pass of several views draws each draw once for each view.
inline bool gpuMetalAmplifies(const GpuMetalDevice* d, uint8_t viewCount) {
    return viewCount > 1 && [d->device supportsVertexAmplificationCount:viewCount];
}

// Returns the vertex amplification that a pipeline of `viewCount` views is compiled for.
inline NSUInteger gpuMetalAmplification(const GpuMetalDevice* d, uint8_t viewCount) {
    return gpuMetalAmplifies(d, viewCount) ? viewCount : 1;
}

// Sets up the views of a pass on its encoder of either API: Metal's amplification, with each view mapped to its layer,
// or else a draw for each view.
template <typename Encoder>
void gpuMetalPassViewsBegin(const GpuMetalDevice* d, Encoder encoder, GpuMetalPass* pass) {
    uint8_t views = pass->formats.viewCount;
    pass->eachView = views > 1 && !gpuMetalAmplifies(d, views);
    if (!gpuMetalAmplifies(d, views))
        return;
    MTLVertexAmplificationViewMapping mappings[kPrGpuMaxViews];
    for (uint8_t i = 0; i < views; ++i)
        mappings[i] = MTLVertexAmplificationViewMapping{.viewportArrayIndexOffset = 0, .renderTargetArrayIndexOffset = i};
    [encoder setVertexAmplificationCount:views viewMappings:mappings];
}

// Returns the load action of a load.
inline MTLLoadAction gpuMetalLoadAction(PrGpuLoad load) {
    if (load == PrGpuLoad_Clear)
        return MTLLoadActionClear;
    return load == PrGpuLoad_Keep ? MTLLoadActionLoad : MTLLoadActionDontCare;
}

// Fills a render pass descriptor of either API from a pass's attachments, and the pass's formats and extent.
template <typename Descriptor>
void gpuMetalPassAttachmentsFill(const GpuMetalDevice* d, Descriptor* PR_NONNULL rp, const PrGpuPassDesc* desc,
        GpuMetalPass* pass) {
    pass->formats.samples = 1;
    // A pass is layered, even of one view, since a shader of views writes its layer (pr/gpu.slang), where the device
    // has layers.
    pass->formats.viewCount = desc->viewCount;
    if (d->layered)
        rp.renderTargetArrayLength = desc->viewCount;
    for (uint8_t i = 0; i < desc->colorCount; ++i) {
        const PrGpuAttachment& a = desc->color[i];
        MTLRenderPassColorAttachmentDescriptor* ca = rp.colorAttachments[i];
        ca.texture = gpuMetalTexture(d, a.texture.id);
        ca.level = a.level;
        ca.slice = a.layer;
        ca.loadAction = gpuMetalLoadAction(a.load);
        const PrColor& clear = desc->clearColor[i];
        ca.clearColor = MTLClearColorMake(double(clear.r), double(clear.g), double(clear.b), double(clear.a));
        if (a.store == PrGpuStore_Resolve || a.store == PrGpuStore_ResolveKeep) {
            ca.resolveTexture = gpuMetalTexture(d, a.resolve.id);
            ca.storeAction = MTLStoreActionMultisampleResolve;
            if (a.store == PrGpuStore_ResolveKeep)
                ca.storeAction = MTLStoreActionStoreAndMultisampleResolve;
        } else {
            ca.storeAction = a.store == PrGpuStore_Keep ? MTLStoreActionStore : MTLStoreActionDontCare;
        }
        const PrGpuTextureDesc& t = d->resources[a.texture.id].texture;
        pass->formats.color[pass->formats.colorCount++] = t.format;
        pass->formats.samples = t.samples;
        uint32_t width = t.extent.width >> a.level;
        uint32_t height = t.extent.height >> a.level;
        pass->extent = PrUVec2{width != 0 ? width : 1, height != 0 ? height : 1};
    }
    if (desc->depthStencil.texture.id == 0)
        return;
    const PrGpuAttachment& a = desc->depthStencil;
    const PrGpuTextureDesc& t = d->resources[a.texture.id].texture;
    MTLRenderPassDepthAttachmentDescriptor* da = rp.depthAttachment;
    da.texture = gpuMetalTexture(d, a.texture.id);
    da.level = a.level;
    da.slice = a.layer;
    da.loadAction = gpuMetalLoadAction(a.load);
    da.storeAction = a.store == PrGpuStore_Keep ? MTLStoreActionStore : MTLStoreActionDontCare;
    da.clearDepth = double(desc->clearDepth);
    if (t.format == PrGpuFormat_D32FS8) {
        MTLRenderPassStencilAttachmentDescriptor* sa = rp.stencilAttachment;
        sa.texture = da.texture;
        sa.level = a.level;
        sa.slice = a.layer;
        sa.loadAction = gpuMetalLoadAction(desc->stencilLoad);
        sa.storeAction = desc->stencilStore == PrGpuStore_Keep ? MTLStoreActionStore : MTLStoreActionDontCare;
        sa.clearStencil = desc->clearStencil;
    }
    pass->formats.depthStencil = t.format;
    pass->formats.samples = t.samples;
    if (desc->colorCount == 0) {
        uint32_t width = t.extent.width >> a.level;
        uint32_t height = t.extent.height >> a.level;
        pass->extent = PrUVec2{width != 0 ? width : 1, height != 0 ? height : 1};
    }
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

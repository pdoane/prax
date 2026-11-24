// The Direct3D 12 GPU backend, on shader model 6.6's descriptor heaps and enhanced barriers.
//
// A handle is a slot of the device's shader-visible heap of resource descriptors, or of its heap of samplers, which
// shaders index directly (pr/gpu.slang). A buffer's slot holds a raw view of it, and a texture's a shader resource
// view. A resource that shaders write takes a second slot for its unordered access view, which is its storage handle.
// Every pipeline shares one root signature: push data as 32 root constants at b0, uniforms as a root constant buffer at
// b1, and the slots. Root data is set on the command list where a draw or a dispatch takes it, so that a set of push
// data serves both.
//
// The device tracks no layouts. A barrier maps the accesses before and after it to enhanced barriers' sync, access and,
// for a texture, layout. A texture begins in the shader resource layout, which is what ShaderRead maps to.
//
// A destroyed object is kept until every command buffer that began before its destruction is done, since any of them
// may use it. A thread of the device's own waits for each submission's fence in order, then runs the functions that
// wait for it and raises the device's count of fences done, so that a fence is reached only after them.
//
// Uploads are copied in a command list of the device's own, executed just before the next submission, or sooner once
// its staging fills a few blocks. D3D12 completes the work of each ExecuteCommandLists before the next one begins on a
// queue, so the uploads wait for the work before them, and the work after them waits for the uploads.

//
// COM objects are held as raw pointers and released by hand, because the structures that hold them run no constructors.

#include "pr/gpu_d3d12.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/gpu_backend.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/search.h"
#include "pr/thread.h"
#include "pr/windows_string.h"

#include "gpu/backends/shared/src/gpu_shared_device.h"
#include "gpu/backends/shared/src/gpu_shared_upload.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dcomp.h>
#include <dxgi1_6.h>
#include <stdio.h>

namespace pr_impl {

namespace {

// The functions of the device's objects, which their creation installs.
extern const PrGpuCommands kCommandsFunctions;
extern const PrGpuPass kPassFunctions;
extern const PrGpuSwapChain kSwapChainFunctions;
extern const PrGpuShaderLibrary kLibraryFunctions;

// The number of slots of each kind. Each kind is a descriptor table of the root signature, whose 64 words hold the push
// data's 32 beside them. A command buffer writes a table's views into the shader-visible heap when its slots change.
constexpr uint32_t kBufferSlots = 16;
constexpr uint32_t kRwBufferSlots = 8;
constexpr uint32_t kTextureSlots = 16;
constexpr uint32_t kRwTextureSlots = 8;

// The descriptors of the slots' tables, after the handles in each shader-visible heap, in blocks that a command buffer
// takes and holds until its work is done. Slot zero of the handles is never used, so that zero is none, and the handles
// and the tables together are no more than the heap allows: a million descriptors at resource binding tier 2, and 2048
// samplers.
constexpr uint32_t kTableDescriptors = 1u << 14;
constexpr uint32_t kTableSamplers = 1024;
constexpr uint32_t kMaxResources = D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_2 - kTableDescriptors - 1;
constexpr uint32_t kMaxSamplers = D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE - kTableSamplers - 1;
constexpr uint32_t kTableBlock = 256;
constexpr uint32_t kTableSamplerBlock = 64;

// The root signature's parameters, as pr/gpu.slang declares their registers: the root data, the tables of the Buffer
// and RwBuffer slots at t and u in space 1, and the tables of the Texture slots, their samplers and the RwTexture slots
// at t, s and u in space 2.
enum {
    D3d12Root_Push,         // b0
    D3d12Root_Uniforms,     // b1
    D3d12Root_Buffers,
    D3d12Root_RwBuffers,
    D3d12Root_Textures,
    D3d12Root_Samplers,
    D3d12Root_RwTextures,
    D3d12Root_Count,
};
typedef uint32_t D3d12Root;

// The root data that the graphics or the compute bind point has yet to take.
enum {
    D3d12DirtyFlag_GraphicsPush = 1u << 0,
    D3d12DirtyFlag_ComputePush = 1u << 1,
    D3d12DirtyFlag_GraphicsUniforms = 1u << 2,
    D3d12DirtyFlag_ComputeUniforms = 1u << 3,
    D3d12DirtyFlag_GraphicsSlots = 1u << 4,
    D3d12DirtyFlag_ComputeSlots = 1u << 5,
    D3d12DirtyFlag_All = 0x3f,
};
typedef uint8_t D3d12DirtyFlags;

// The bytes of a stream block, and the alignment of uniforms, which a root constant buffer requires.
constexpr uint64_t kStreamBlock = uint64_t(1) << 20;
constexpr uint64_t kUniformAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;

// The staging of a texture's upload: its texels start at a multiple of kPlacementAlignment, with rows kPitchAlignment
// apart.
constexpr uint64_t kPlacementAlignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
constexpr uint32_t kPitchAlignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;

// The command buffers in flight that time their work. A command buffer beyond them reports zero seconds.
constexpr uint32_t kTimestampPairs = 1024;

// The buffers of a swap chain. Three let a frame record while one shows and one waits to.
constexpr uint32_t kSwapChainBuffers = 3;

// The longest that a wait for a fence goes without checking whether the device was lost, in milliseconds. D3D12
// completes every fence when it removes a device, so the check guards against a fence that removal leaves behind.
constexpr DWORD kLostCheckMilliseconds = 1000;

// The size of the zeroed buffer that a command buffer's uniforms read until it sets its own.
constexpr uint64_t kZeroUniformBytes = kPrGpuMaxUniformBytes;

template <typename T>
void release(T* PR_NULLABLE object) {
    if (object != nullptr)
        object->Release();
}

// What a resource slot holds.
enum {
    D3d12Slot_Free,
    D3d12Slot_Buffer,
    D3d12Slot_Texture,
    D3d12Slot_Storage,      // the unordered access view of the resource in another slot
    D3d12Slot_Structure,    // an acceleration structure, whose slot holds its shader resource view
};
typedef uint8_t D3d12Slot;

// A buffer, a texture or a view. A view covers the subresources of its resource from `firstLevel` and `firstLayer`,
// which subresource indices count from. What an acceleration structure was made for, and the scratch that its builds
// and updates take.
struct D3d12Structure {
    PrGpuStructureKind kind;
    PrGpuStructureFlags flags;
    uint64_t bytes;
    uint64_t buildScratch;
    uint64_t updateScratch;
};

struct D3d12Resource {
    D3d12Slot kind;
    union {
        PrGpuBufferDesc buffer;
        PrGpuTextureDesc texture;
        D3d12Structure structure;
    };
    ID3D12Resource* PR_NULLABLE resource;   // held; null for a storage slot
    uint32_t storage;                       // the slot of the unordered access view, or zero
    uint8_t* PR_NULLABLE mapped;            // the bytes of an Upload or Readback buffer
    D3D12_GPU_VIRTUAL_ADDRESS address;      // where a buffer starts, for root and index buffer views

    // The texture's resource: its format, which is typeless where views read it in more than one, and its levels and
    // layers.
    DXGI_FORMAT format;
    uint8_t resourceLevels;
    uint16_t resourceLayers;
    uint8_t firstLevel;
    uint16_t firstLayer;
};

struct D3d12Pipeline {
    ID3D12PipelineState* PR_NULLABLE state; // held
    bool compute;
    D3D_PRIMITIVE_TOPOLOGY topology;
    PrGpuExtent groupSize;

    // The number of vertex buffers that the pipeline reads, and their strides. D3D12 takes the strides with the
    // buffers, not with the pipeline.
    uint8_t vertexBufferCount;
    uint32_t vertexStrides[kPrGpuMaxVertexBuffers]; // by vertex buffer
};

// A batch of uploads, and the buffers that it wrote.
struct D3d12UploadBatch : GpuSharedUploadBatch {
    RawArray<uint32_t> written;
};

// Empties the batch, keeping its storage.
void uploadBatchClear(D3d12UploadBatch* batch) {
    gpuSharedUploadBatchClear(batch);
    batch->written.clear();
}

// Frees the batch's storage.
void uploadBatchReset(D3d12UploadBatch* batch) {
    gpuSharedUploadBatchReset(batch);
    batch->written.reset();
}

// An object that waits to be freed until every command buffer that began before `serial` is done.
enum {
    D3d12RetiredKind_Resource,
    D3d12RetiredKind_Pipeline,
};
typedef uint8_t D3d12RetiredKind;

struct D3d12Retired {
    uint64_t serial;
    D3d12RetiredKind kind;
    uint32_t slot;
};

// A block of upload memory that the stream or staging writes into, with a resource slot so that shaders can read it.
struct D3d12Block {
    ID3D12Resource* PR_NULLABLE buffer;     // the slot's resource
    uint8_t* PR_NULLABLE mapped;
    uint64_t length;
    uint32_t slot;
    uint64_t used;
};

// A command allocator and the command list that records with it.
struct D3d12List {
    ID3D12CommandAllocator* PR_NULLABLE allocator;  // held
    ID3D12GraphicsCommandList7* PR_NULLABLE list;   // held
};

// The descriptor heaps, not visible to shaders, that a command buffer writes the views of a pass's attachments into.
// D3D12 reads the views as the pass sets them, so the heaps are free again once the command buffer is submitted.
struct D3d12AttachmentHeaps {
    ID3D12DescriptorHeap* PR_NULLABLE color;    // kPrGpuMaxColorAttachments render target views, held
    ID3D12DescriptorHeap* PR_NULLABLE depth;    // one depth stencil view, held
};

// What a command buffer held, which is free again once its fence is reached.
enum {
    D3d12HeldKind_StreamBlock,
    D3d12HeldKind_List,
    D3d12HeldKind_Timestamp,
    D3d12HeldKind_TableBlock,
    D3d12HeldKind_TableSamplerBlock,
};
typedef uint8_t D3d12HeldKind;

struct D3d12Held {
    PrGpuFence fence;
    D3d12HeldKind kind;
    D3d12Block block;
    D3d12List list;
    uint32_t timestamp;
    uint32_t tableBlock;                    // the first descriptor of a block of the slots' tables
};

// The blocks of the slots' tables that a command buffer writes into, of resource views or of samplers: the blocks that
// it holds, the last of which it fills, and how much of that one it used.
struct D3d12TableBlocks {
    RawArray<uint32_t> held;                // the first descriptor of each
    uint32_t used;
};

// A command buffer that is begun or in flight, and the fence that it completes at once it is submitted.
struct D3d12InFlight {
    uint64_t serial;
    PrGpuFence fence;                       // zero until submitted
};

// A function that a command buffer calls once it is done.
struct D3d12Done {
    PrGpuDoneFn done;
    void* PR_NULLABLE context;
};

// A submission that the completion thread waits for: its fence, the functions to call, and the timestamps that time it,
// or kTimestampPairs.
struct D3d12Submission {
    PrGpuFence fence;
    D3d12Done* PR_NULLABLE dones;
    uint32_t doneCount;
    uint32_t timestamp;
    PrGpuOutcome outcome;
};

struct D3d12Library : GpuSharedLibrary {};

struct D3d12Pass;
struct D3d12SwapChain;

struct D3d12Commands : GpuSharedCommands {
    uint64_t serial;                        // the order in which command buffers began
    D3d12Pass* PR_NULLABLE pass;            // the open pass
    D3d12List list;                         // a null allocator for the application's command list
    D3d12AttachmentHeaps attachments;
    uint32_t pipeline;                         // the pipeline of dispatches and draws
    RawArray<D3d12Block> blocks;               // the blocks of the stream
    RawArray<D3d12SwapChain*> presents;        // the swap chains that present once the command buffer is executed
    RawArray<D3d12Done> dones;
    RawArray<void*> scratch;                // what the stream gave out once the device had no memory left
    uint32_t timestamp;                     // the slot of the timestamps, or kTimestampPairs

    // The root data, as set, and the bind points that have yet to take it.
    uint8_t push[kPrGpuMaxPushBytes];
    uint32_t pushWords;
    D3D12_GPU_VIRTUAL_ADDRESS uniforms;
    D3d12DirtyFlags dirty;
    PrGpuNativeStateFlags changed;            // the state that the device changed since the last sync

    // The resources bound to the slots, by their resource slots and zero where unbound: the buffers, Buffer slots then
    // RwBuffer slots, with their offsets, and the textures and the sampler slots of their samplers. The tables are
    // written again before a draw or a dispatch after their slots change.
    uint32_t buffers[kBufferSlots + kRwBufferSlots];
    uint64_t bufferOffsets[kBufferSlots + kRwBufferSlots];
    uint32_t textures[kTextureSlots];
    uint32_t samplers[kTextureSlots];
    uint32_t rwTextures[kRwTextureSlots];
    bool buffersChanged;
    bool rwBuffersChanged;
    bool texturesChanged;
    bool samplersChanged;
    bool rwTexturesChanged;
    D3D12_GPU_DESCRIPTOR_HANDLE bufferTable;    // zero until written
    D3D12_GPU_DESCRIPTOR_HANDLE rwBufferTable;
    D3D12_GPU_DESCRIPTOR_HANDLE textureTable;
    D3D12_GPU_DESCRIPTOR_HANDLE samplerTable;
    D3D12_GPU_DESCRIPTOR_HANDLE rwTextureTable;
    D3d12TableBlocks tableBlocks;
    D3d12TableBlocks tableSamplerBlocks;

    // The vertex buffers of the pass, as set. Their strides come from the pipeline, so the buffers are set on the
    // command list before the first draw after a buffer or the pipeline changes.
    D3D12_VERTEX_BUFFER_VIEW vertexBuffers[kPrGpuMaxVertexBuffers];   // by vertex buffer
    bool vertexBuffersChanged;
};

struct D3d12Pass : GpuSharedPass {
    PrGpuAttachment color[kPrGpuMaxColorAttachments];
    PrGpuAttachment depthStencil;
    PrIRect scissor;                        // within the attachments
    bool named;                             // true if the pass opened a group of commands for debuggers
};

// DXGI presents a swap chain's whole buffers. Anchored at the top left, unscaled, the buffers are at least as large as
// the frames, which draw at their top left, and the window cuts them off at its edges. The buffers only grow, so that a
// resize within them waits for no work and allocates nothing. Stretched, the buffers are the frame's extent, which DXGI
// scales to the window, and each resize resizes them.
struct D3d12SwapChain : GpuSharedSwapChain {
    IDXGISwapChain3* swapChain;             // held
    HWND window;
    bool hdr;                               // PrGpuSwapChainIntent_Hdr or WideGamut, which present alike
    HMONITOR PR_NULLABLE monitor;           // the display that the format was chosen for
    IDXGIFactory6* displays;                // held; reads the displays' modes, and is made again when they change
    HANDLE PR_NULLABLE waitable;
    bool waited;                            // the swap chain was waited on for the next frame
    bool stretch;                           // PrGpuSwapChainAnchor_Stretch
    DXGI_FORMAT format;
    uint32_t buffers[kSwapChainBuffers];    // the resource slots of the buffers, by buffer
    PrUVec2 capacity;                       // the buffers' extent
    PrGpuTexture current;                   // the buffer of the acquired frame

    // A transparent swap chain presents premultiplied alpha, which only a swap chain for composition can. A visual of
    // DirectComposition shows it over the window's client area, unscaled at the top left. Each is held, or null.
    IDCompositionDevice* PR_NULLABLE composition;
    IDCompositionTarget* PR_NULLABLE target;
    IDCompositionVisual* PR_NULLABLE visual;
};

// Shows the swap chain over its window's client area, in a visual of its own. Returns false if DirectComposition
// refuses.
bool compose(D3d12SwapChain* sc) {
    return SUCCEEDED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&sc->composition))) &&
        SUCCEEDED(sc->composition->CreateTargetForHwnd(sc->window, TRUE, &sc->target)) &&
        SUCCEEDED(sc->composition->CreateVisual(&sc->visual)) && SUCCEEDED(sc->visual->SetContent(sc->swapChain)) &&
        SUCCEEDED(sc->target->SetRoot(sc->visual)) && SUCCEEDED(sc->composition->Commit());
}

// Releases the swap chain's objects that the device does not own: the composition, the displays' factory and the swap
// chain itself.
void releaseSwapChainObjects(D3d12SwapChain* sc) {
    if (sc->waitable != nullptr)
        CloseHandle(sc->waitable);
    release(sc->visual);
    release(sc->target);
    release(sc->composition);
    release(sc->displays);
    release(sc->swapChain);
}

struct D3d12Device : GpuSharedDevice {
    PrGpuD3d12Options options;                     // what the device is created over
    ID3D12Device10* device;                        // held
    ID3D12CommandQueue* queue;                     // held
    IDXGIFactory6* PR_NULLABLE factory;            // held
    ID3D12RootSignature* rootSignature;            // held
    ID3D12DescriptorHeap* resourceHeap;            // held
    ID3D12DescriptorHeap* samplerHeap;             // held
    uint32_t resourceIncrement;
    uint32_t samplerIncrement;
    uint32_t colorIncrement;
    ID3D12CommandSignature* drawSignature;          // held
    ID3D12CommandSignature* drawIndexedSignature;   // held
    ID3D12CommandSignature* dispatchSignature;      // held
    ID3D12Resource* zeros;                          // the uniforms of a command buffer that sets none, held
    ID3D12QueryHeap* PR_NULLABLE timestamps;        // held
    ID3D12Resource* PR_NULLABLE timestampReadback;  // held
    const uint64_t* PR_NULLABLE timestampTicks;
    double ticksPerSecond;
    ID3D12Fence* fence;                     // held
    Atomic<bool> lost;
    char adapter[128];                      // the adapter's name, in UTF-8

    // The completion thread, and what it waits for. The done mutex guards the submissions and `stopping`, and raising
    // `done`.
    PrThread completion;
    Atomic<uint64_t> done;                  // the fence of the last submission that is done
    PrMutex doneMutex;
    PrCondition doneSignal;                 // broadcast when `done` rises
    PrCondition pendingSignal;              // signaled when a submission is added
    RawArray<D3d12Submission> pending;      // in the order of their fences
    bool stopping;

    // The mutex guards everything below, except the tables' references. The tables never move, so that recording reads
    // them without it.
    PrMutex mutex;
    GpuSharedTable<D3d12Resource> resources;        // by slot
    GpuSharedTable<D3D12_SAMPLER_DESC> samplers;    // by slot, which the slots' tables write again
    GpuSharedTable<D3d12Pipeline> pipelines;
    RawArray<uint32_t> freeTimestamps;

    PrGpuFence submitted;                   // the last fence that a submission returned
    uint64_t serial;                        // the serial of the next command buffer
    RawArray<D3d12InFlight> inFlight;       // in the order of their submission
    RawArray<D3d12Retired> retired;
    RawArray<D3d12Held> held;
    RawArray<uint32_t> freeTableBlocks;         // the first descriptor of each, under `mutex`
    RawArray<uint32_t> freeTableSamplerBlocks;
    RawArray<D3d12List> lists;                      // free, with their allocators reset
    RawArray<D3d12AttachmentHeaps> attachmentHeaps; // free
    RawArray<D3d12Block> streamBlocks;              // free

    // The open batch of uploads: its command list, its staging, and its copies.
    D3d12List uploads;                      // a null list while no batch is open
    uint64_t uploadSerial;
    GpuSharedStaging staging;
    D3d12UploadBatch uploadBatch;
};

D3d12Device* d3d12Of(PrGpuDevice* device) {
    return static_cast<D3d12Device*>(device);
}

const D3d12Device* d3d12Of(const PrGpuDevice* device) {
    return static_cast<const D3d12Device*>(device);
}

D3d12Commands* commandsOf(PrGpuCommands* commands) {
    return static_cast<D3d12Commands*>(commands);
}

// Names an object for debuggers and captures.
void nameObject(ID3D12Object* object, PrStringView name) {
    if (name.size == 0)
        return;
    wchar_t* wide = prWindowsWidenCopy(name, nullptr);
    if (wide != nullptr)
        object->SetName(wide);
    prMemoryFree(wide);
}

// ---------------------------------------------------------------------------------------------------------------------
// Formats and states

DXGI_FORMAT vertexFormatOf(PrGpuVertexFormat format) {
    switch (format) {
        case PrGpuVertexFormat_Float: return DXGI_FORMAT_R32_FLOAT;
        case PrGpuVertexFormat_Float2: return DXGI_FORMAT_R32G32_FLOAT;
        case PrGpuVertexFormat_Float3: return DXGI_FORMAT_R32G32B32_FLOAT;
        case PrGpuVertexFormat_Float4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case PrGpuVertexFormat_Half2: return DXGI_FORMAT_R16G16_FLOAT;
        case PrGpuVertexFormat_Half4: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case PrGpuVertexFormat_Uint: return DXGI_FORMAT_R32_UINT;
        case PrGpuVertexFormat_Uint2: return DXGI_FORMAT_R32G32_UINT;
        case PrGpuVertexFormat_Uint3: return DXGI_FORMAT_R32G32B32_UINT;
        case PrGpuVertexFormat_Uint4: return DXGI_FORMAT_R32G32B32A32_UINT;
        case PrGpuVertexFormat_Sint: return DXGI_FORMAT_R32_SINT;
        case PrGpuVertexFormat_Sint2: return DXGI_FORMAT_R32G32_SINT;
        case PrGpuVertexFormat_Sint3: return DXGI_FORMAT_R32G32B32_SINT;
        case PrGpuVertexFormat_Sint4: return DXGI_FORMAT_R32G32B32A32_SINT;
        case PrGpuVertexFormat_Unorm8x4: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PrGpuVertexFormat_Snorm8x4: return DXGI_FORMAT_R8G8B8A8_SNORM;
        case PrGpuVertexFormat_Uint8x4: return DXGI_FORMAT_R8G8B8A8_UINT;
        case PrGpuVertexFormat_Unorm16x2: return DXGI_FORMAT_R16G16_UNORM;
        case PrGpuVertexFormat_Unorm16x4: return DXGI_FORMAT_R16G16B16A16_UNORM;
        case PrGpuVertexFormat_Snorm16x2: return DXGI_FORMAT_R16G16_SNORM;
        case PrGpuVertexFormat_Snorm16x4: return DXGI_FORMAT_R16G16B16A16_SNORM;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT formatOf(PrGpuFormat format) {
    switch (prGpuFormatStored(format)) {
        case PrGpuFormat_R8: return DXGI_FORMAT_R8_UNORM;
        case PrGpuFormat_Rg8: return DXGI_FORMAT_R8G8_UNORM;
        case PrGpuFormat_R16: return DXGI_FORMAT_R16_UNORM;
        case PrGpuFormat_Rg16: return DXGI_FORMAT_R16G16_UNORM;
        case PrGpuFormat_Rgba8: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PrGpuFormat_Rgba8Srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case PrGpuFormat_Bgra8: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case PrGpuFormat_Bgra8Srgb: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case PrGpuFormat_Rgb10A2: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case PrGpuFormat_Rg11B10F: return DXGI_FORMAT_R11G11B10_FLOAT;
        case PrGpuFormat_R16F: return DXGI_FORMAT_R16_FLOAT;
        case PrGpuFormat_Rg16F: return DXGI_FORMAT_R16G16_FLOAT;
        case PrGpuFormat_Rgba16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case PrGpuFormat_R32F: return DXGI_FORMAT_R32_FLOAT;
        case PrGpuFormat_Rg32F: return DXGI_FORMAT_R32G32_FLOAT;
        case PrGpuFormat_Rgba32F: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case PrGpuFormat_R8Uint: return DXGI_FORMAT_R8_UINT;
        case PrGpuFormat_R16Uint: return DXGI_FORMAT_R16_UINT;
        case PrGpuFormat_R32Uint: return DXGI_FORMAT_R32_UINT;
        case PrGpuFormat_Rg32Uint: return DXGI_FORMAT_R32G32_UINT;
        case PrGpuFormat_Rgba32Uint: return DXGI_FORMAT_R32G32B32A32_UINT;
        case PrGpuFormat_D16: return DXGI_FORMAT_D16_UNORM;
        case PrGpuFormat_D32F: return DXGI_FORMAT_D32_FLOAT;
        case PrGpuFormat_D32FS8: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        case PrGpuFormat_Bc1: return DXGI_FORMAT_BC1_UNORM;
        case PrGpuFormat_Bc1Srgb: return DXGI_FORMAT_BC1_UNORM_SRGB;
        case PrGpuFormat_Bc2: return DXGI_FORMAT_BC2_UNORM;
        case PrGpuFormat_Bc2Srgb: return DXGI_FORMAT_BC2_UNORM_SRGB;
        case PrGpuFormat_Bc3: return DXGI_FORMAT_BC3_UNORM;
        case PrGpuFormat_Bc3Srgb: return DXGI_FORMAT_BC3_UNORM_SRGB;
        case PrGpuFormat_Bc4: return DXGI_FORMAT_BC4_UNORM;
        case PrGpuFormat_Bc4Snorm: return DXGI_FORMAT_BC4_SNORM;
        case PrGpuFormat_Bc5: return DXGI_FORMAT_BC5_UNORM;
        case PrGpuFormat_Bc5Snorm: return DXGI_FORMAT_BC5_SNORM;
        case PrGpuFormat_Bc6HUfloat: return DXGI_FORMAT_BC6H_UF16;
        case PrGpuFormat_Bc6HSfloat: return DXGI_FORMAT_BC6H_SF16;
        case PrGpuFormat_Bc7: return DXGI_FORMAT_BC7_UNORM;
        case PrGpuFormat_Bc7Srgb: return DXGI_FORMAT_BC7_UNORM_SRGB;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

PrGpuFormat gpuFormatOf(DXGI_FORMAT format) {
    for (uint8_t f = 1; f < PrGpuFormat_Count; ++f) {
        if (formatOf(PrGpuFormat(f)) == format)
            return PrGpuFormat(f);
    }
    return PrGpuFormat_None;
}

bool isSrgb(PrGpuFormat format) {
    return prGpuFormatIsSrgb(format);
}

// The format of a texture's resource: typeless for depth, which shader resource views read in a color format, and for
// sRGB that shaders write, whose unordered access views take the linear format.
DXGI_FORMAT resourceFormatOf(PrGpuFormat format, PrGpuTextureUsageFlags usage) {
    switch (format) {
        case PrGpuFormat_D16: return DXGI_FORMAT_R16_TYPELESS;
        case PrGpuFormat_D32F: return DXGI_FORMAT_R32_TYPELESS;
        case PrGpuFormat_D32FS8: return DXGI_FORMAT_R32G8X24_TYPELESS;
        case PrGpuFormat_Rgba8Srgb:
            return (usage & PrGpuTextureUsageFlag_Storage) ? DXGI_FORMAT_R8G8B8A8_TYPELESS : formatOf(format);
        case PrGpuFormat_Bgra8Srgb:
            return (usage & PrGpuTextureUsageFlag_Storage) ? DXGI_FORMAT_B8G8R8A8_TYPELESS : formatOf(format);
        default: return formatOf(format);
    }
}

// The format in which shaders read a texture.
DXGI_FORMAT shaderFormatOf(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_D16: return DXGI_FORMAT_R16_UNORM;
        case PrGpuFormat_D32F: return DXGI_FORMAT_R32_FLOAT;
        case PrGpuFormat_D32FS8: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        default: return formatOf(format);
    }
}

// The format in which shaders write a texture, which no sRGB format is.
DXGI_FORMAT storageFormatOf(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_Rgba8Srgb: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PrGpuFormat_Bgra8Srgb: return DXGI_FORMAT_B8G8R8A8_UNORM;
        default: return formatOf(format);
    }
}

// The format of a texture's texels in a buffer that a copy reads or writes: the resource's, or its depth plane's.
DXGI_FORMAT copyFormatOf(const D3d12Resource& r) {
    return r.texture.format == PrGpuFormat_D32FS8 ? DXGI_FORMAT_R32_TYPELESS : r.format;
}

D3D12_COMPARISON_FUNC compareOf(PrGpuCompare compare) {
    switch (compare) {
        case PrGpuCompare_Never: return D3D12_COMPARISON_FUNC_NEVER;
        case PrGpuCompare_Less: return D3D12_COMPARISON_FUNC_LESS;
        case PrGpuCompare_Equal: return D3D12_COMPARISON_FUNC_EQUAL;
        case PrGpuCompare_LessEqual: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
        case PrGpuCompare_Greater: return D3D12_COMPARISON_FUNC_GREATER;
        case PrGpuCompare_NotEqual: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
        case PrGpuCompare_GreaterEqual: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        default: return D3D12_COMPARISON_FUNC_ALWAYS;
    }
}

// The weight of a blend. D3D12 takes no color weight for alpha, so an alpha blend takes the alpha of a color weight.
D3D12_BLEND blendFactorOf(PrGpuBlendFactor factor, bool alpha) {
    switch (factor) {
        case PrGpuBlendFactor_Zero: return D3D12_BLEND_ZERO;
        case PrGpuBlendFactor_Source: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
        case PrGpuBlendFactor_OneMinusSource: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
        case PrGpuBlendFactor_SourceAlpha: return D3D12_BLEND_SRC_ALPHA;
        case PrGpuBlendFactor_OneMinusSourceAlpha: return D3D12_BLEND_INV_SRC_ALPHA;
        case PrGpuBlendFactor_Target: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
        case PrGpuBlendFactor_OneMinusTarget: return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
        case PrGpuBlendFactor_TargetAlpha: return D3D12_BLEND_DEST_ALPHA;
        case PrGpuBlendFactor_OneMinusTargetAlpha: return D3D12_BLEND_INV_DEST_ALPHA;
        case PrGpuBlendFactor_SourceAlphaSaturated: return D3D12_BLEND_SRC_ALPHA_SAT;
        case PrGpuBlendFactor_Constant: return D3D12_BLEND_BLEND_FACTOR;
        case PrGpuBlendFactor_OneMinusConstant: return D3D12_BLEND_INV_BLEND_FACTOR;
        case PrGpuBlendFactor_Source1: return alpha ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC1_COLOR;
        case PrGpuBlendFactor_OneMinusSource1: return alpha ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC1_COLOR;
        default: return D3D12_BLEND_ONE;
    }
}

D3D12_BLEND_OP blendOpOf(PrGpuBlendOp op) {
    switch (op) {
        case PrGpuBlendOp_Subtract: return D3D12_BLEND_OP_SUBTRACT;
        case PrGpuBlendOp_ReverseSubtract: return D3D12_BLEND_OP_REV_SUBTRACT;
        case PrGpuBlendOp_Min: return D3D12_BLEND_OP_MIN;
        case PrGpuBlendOp_Max: return D3D12_BLEND_OP_MAX;
        default: return D3D12_BLEND_OP_ADD;
    }
}

D3D12_STENCIL_OP stencilOpOf(PrGpuStencilOp op) {
    switch (op) {
        case PrGpuStencilOp_Zero: return D3D12_STENCIL_OP_ZERO;
        case PrGpuStencilOp_Replace: return D3D12_STENCIL_OP_REPLACE;
        case PrGpuStencilOp_IncrementClamp: return D3D12_STENCIL_OP_INCR_SAT;
        case PrGpuStencilOp_DecrementClamp: return D3D12_STENCIL_OP_DECR_SAT;
        case PrGpuStencilOp_Invert: return D3D12_STENCIL_OP_INVERT;
        case PrGpuStencilOp_IncrementWrap: return D3D12_STENCIL_OP_INCR;
        case PrGpuStencilOp_DecrementWrap: return D3D12_STENCIL_OP_DECR;
        default: return D3D12_STENCIL_OP_KEEP;
    }
}

D3D12_TEXTURE_ADDRESS_MODE addressOf(PrGpuAddress address) {
    switch (address) {
        case PrGpuAddress_Repeat: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        case PrGpuAddress_Mirror: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
        case PrGpuAddress_Border: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
        default: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    }
}

D3D_PRIMITIVE_TOPOLOGY topologyOf(PrGpuTopology topology) {
    switch (topology) {
        case PrGpuTopology_TriangleStrip: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        case PrGpuTopology_LineList: return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
        case PrGpuTopology_LineStrip: return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
        case PrGpuTopology_PointList: return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
        default: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE topologyTypeOf(PrGpuTopology topology) {
    switch (topology) {
        case PrGpuTopology_LineList:
        case PrGpuTopology_LineStrip: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        case PrGpuTopology_PointList: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        default: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

// The stages of the work that makes accesses.
D3D12_BARRIER_SYNC syncOf(PrGpuAccessFlags access) {
    D3D12_BARRIER_SYNC sync = D3D12_BARRIER_SYNC_NONE;
    if (access & PrGpuAccessFlag_IndexRead)
        sync |= D3D12_BARRIER_SYNC_INDEX_INPUT;
    if (access & PrGpuAccessFlag_IndirectRead)
        sync |= D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;
    if (access & (PrGpuAccessFlag_VertexRead | PrGpuAccessFlag_VertexWrite))
        sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING;
    if (access & (PrGpuAccessFlag_FragmentRead | PrGpuAccessFlag_FragmentWrite))
        sync |= D3D12_BARRIER_SYNC_PIXEL_SHADING;
    if (access & (PrGpuAccessFlag_ComputeRead | PrGpuAccessFlag_ComputeWrite))
        sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
    if (access & (PrGpuAccessFlag_CopyRead | PrGpuAccessFlag_CopyWrite))
        sync |= D3D12_BARRIER_SYNC_COPY;
    if (access & PrGpuAccessFlag_ColorAttachment)
        sync |= D3D12_BARRIER_SYNC_RENDER_TARGET;
    if (access & (PrGpuAccessFlag_DepthStencilRead | PrGpuAccessFlag_DepthStencilWrite))
        sync |= D3D12_BARRIER_SYNC_DEPTH_STENCIL;
    if (access & (PrGpuAccessFlag_StructureInput | PrGpuAccessFlag_StructureRead | PrGpuAccessFlag_StructureWrite))
        sync |= D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
    return sync;
}

// The memory accesses, or NO_ACCESS for none.
D3D12_BARRIER_ACCESS accessOf(PrGpuAccessFlags access) {
    D3D12_BARRIER_ACCESS a = D3D12_BARRIER_ACCESS_COMMON;
    if (access & PrGpuAccessFlag_IndexRead)
        a |= D3D12_BARRIER_ACCESS_INDEX_BUFFER;
    if (access & PrGpuAccessFlag_IndirectRead)
        a |= D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;
    if (access & PrGpuAccessFlag_ShaderRead)
        a |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    if (access & PrGpuAccessFlag_ShaderWrite)
        a |= D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
    if (access & PrGpuAccessFlag_CopyRead)
        a |= D3D12_BARRIER_ACCESS_COPY_SOURCE;
    if (access & PrGpuAccessFlag_CopyWrite)
        a |= D3D12_BARRIER_ACCESS_COPY_DEST;
    if (access & PrGpuAccessFlag_ColorAttachment)
        a |= D3D12_BARRIER_ACCESS_RENDER_TARGET;
    if (access & PrGpuAccessFlag_DepthStencilRead)
        a |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_READ;
    if (access & PrGpuAccessFlag_DepthStencilWrite)
        a |= D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
    // A build reads its vertices and indices as shader resources.
    if (access & PrGpuAccessFlag_StructureInput)
        a |= D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
    if (access & PrGpuAccessFlag_StructureRead)
        a |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;
    if (access & PrGpuAccessFlag_StructureWrite)
        a |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
    return a == D3D12_BARRIER_ACCESS_COMMON ? D3D12_BARRIER_ACCESS_NO_ACCESS : a;
}

// The layout of a texture in its accesses. A texture that shaders write is read through its unordered access view.
D3D12_BARRIER_LAYOUT layoutOf(PrGpuAccessFlags access) {
    if (access & PrGpuAccessFlag_Discard)
        return D3D12_BARRIER_LAYOUT_UNDEFINED;
    if (access & PrGpuAccessFlag_Present)
        return D3D12_BARRIER_LAYOUT_PRESENT;
    if (access & PrGpuAccessFlag_ColorAttachment)
        return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    if (access & PrGpuAccessFlag_DepthStencilWrite)
        return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
    if (access & PrGpuAccessFlag_ShaderWrite)
        return D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
    if (access & PrGpuAccessFlag_CopyWrite)
        return D3D12_BARRIER_LAYOUT_COPY_DEST;
    if (access & PrGpuAccessFlag_DepthStencilRead)
        return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
    bool shader = (access & PrGpuAccessFlag_ShaderRead) != 0;
    bool copy = (access & PrGpuAccessFlag_CopyRead) != 0;
    if (shader && copy)
        return D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ;
    if (copy)
        return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
    return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
}

// The accesses of a texture in `layout`, which leaves out those that the layout does not allow.
D3D12_BARRIER_ACCESS textureAccessOf(PrGpuAccessFlags access, D3D12_BARRIER_LAYOUT layout) {
    switch (layout) {
        case D3D12_BARRIER_LAYOUT_UNDEFINED:
        case D3D12_BARRIER_LAYOUT_PRESENT: return D3D12_BARRIER_ACCESS_NO_ACCESS;
        case D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS: return D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
        case D3D12_BARRIER_LAYOUT_RENDER_TARGET: return D3D12_BARRIER_ACCESS_RENDER_TARGET;
        case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE: return D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
        case D3D12_BARRIER_LAYOUT_COPY_DEST: return D3D12_BARRIER_ACCESS_COPY_DEST;
        default: return accessOf(access & ~(PrGpuAccessFlag_IndexRead | PrGpuAccessFlag_IndirectRead));
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Slots, blocks and retirement

D3D12_CPU_DESCRIPTOR_HANDLE resourceDescriptor(const D3d12Device* d, uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = d->resourceHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += size_t(slot) * d->resourceIncrement;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE samplerDescriptor(const D3d12Device* d, uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = d->samplerHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += size_t(slot) * d->samplerIncrement;
    return handle;
}

// Return where shaders read the descriptor at `index` of a heap, which a descriptor table points at.
D3D12_GPU_DESCRIPTOR_HANDLE resourceTable(const D3d12Device* d, uint32_t index) {
    D3D12_GPU_DESCRIPTOR_HANDLE handle = d->resourceHeap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += uint64_t(index) * d->resourceIncrement;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE samplerTable(const D3d12Device* d, uint32_t index) {
    D3D12_GPU_DESCRIPTOR_HANDLE handle = d->samplerHeap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += uint64_t(index) * d->samplerIncrement;
    return handle;
}

// Returns the first descriptor of the slots' tables in the sampler heap or the resource heap: past slot zero and the
// handles.
uint32_t tableBase(const D3d12Device* d, bool samplers) {
    return 1 + (samplers ? d->samplers.count : d->resources.count);
}

// Takes a free resource slot, or returns zero if none is left. The caller holds the mutex.
uint32_t takeSlotLocked(D3d12Device* d) {
    return d->resources.take();
}

uint32_t takeSlot(D3d12Device* d) {
    prMutexLock(&d->mutex);
    uint32_t slot = takeSlotLocked(d);
    prMutexUnlock(&d->mutex);
    return slot;
}

// Frees a slot that was taken and never filled.
void returnSlot(D3d12Device* d, uint32_t slot) {
    prMutexLock(&d->mutex);
    d->resources[slot] = D3d12Resource{};
    d->resources.free(slot);
    prMutexUnlock(&d->mutex);
}

// Frees a resource slot, its storage slot and what they hold. The caller holds the mutex.
void freeResource(D3d12Device* d, uint32_t slot) {
    D3d12Resource& r = d->resources[slot];
    if (r.storage != 0) {
        d->resources[r.storage] = D3d12Resource{};
        d->resources.free(r.storage);
    }
    if (r.mapped != nullptr)
        r.resource->Unmap(0, nullptr);
    release(r.resource);
    r = D3d12Resource{};
    d->resources.free(slot);
}

void freePipeline(D3d12Device* d, uint32_t id) {
    D3d12Pipeline& p = d->pipelines[id];
    release(p.state);
    p = D3d12Pipeline{};
    d->pipelines.free(id);
}

// Returns a stream block that no work uses any more to the free blocks, or frees it if takeBlock made it for one
// allocation. The caller holds the mutex.
void recycleBlock(D3d12Device* d, D3d12Block block) {
    if (block.length != kStreamBlock) {
        freeResource(d, block.slot);
        return;
    }
    block.used = 0;
    d->streamBlocks.push(block);
}

// Frees what the command buffers that are done held: retired objects, and the blocks, lists and timestamps of their
// recording. The caller holds the mutex.
void collect(D3d12Device* d) {
    uint64_t done = d->done.load();
    uint32_t kept = 0;
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        const D3d12InFlight& f = d->inFlight.data[i];
        if (f.fence == 0 || f.fence > done)
            d->inFlight.data[kept++] = f;
    }
    d->inFlight.count = kept;
    uint64_t oldest = kept != 0 ? d->inFlight.data[0].serial : d->serial;
    kept = 0;
    for (uint32_t i = 0; i < d->retired.count; ++i) {
        const D3d12Retired& r = d->retired.data[i];
        if (r.serial > oldest) {
            d->retired.data[kept++] = r;
        } else if (r.kind == D3d12RetiredKind_Resource) {
            freeResource(d, r.slot);
        } else {
            freePipeline(d, r.slot);
        }
    }
    d->retired.count = kept;
    kept = 0;
    for (uint32_t i = 0; i < d->held.count; ++i) {
        D3d12Held& h = d->held.data[i];
        if (h.fence > done) {
            d->held.data[kept++] = h;
            continue;
        }
        switch (h.kind) {
            case D3d12HeldKind_StreamBlock:
                recycleBlock(d, h.block);
                break;
            case D3d12HeldKind_List:
                h.list.allocator->Reset();
                d->lists.push(h.list);
                break;
            case D3d12HeldKind_TableBlock:
                d->freeTableBlocks.push(h.tableBlock);
                break;
            case D3d12HeldKind_TableSamplerBlock:
                d->freeTableSamplerBlocks.push(h.tableBlock);
                break;
            default:
                d->freeTimestamps.push(h.timestamp);
                break;
        }
    }
    d->held.count = kept;
    gpuSharedStagingCollect(&d->staging, done);
}

// Retires an object, which is freed once the command buffers that began before now are done.
void retire(D3d12Device* d, D3d12RetiredKind kind, uint32_t slot) {
    prMutexLock(&d->mutex);
    d->retired.push(D3d12Retired{d->serial, kind, slot});
    collect(d);
    prMutexUnlock(&d->mutex);
}

// Creates a committed buffer in `heap`. Returns null if the device has no memory for it.
ID3D12Resource* PR_NULLABLE createBuffer(D3d12Device* d, uint64_t size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags) {
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = heap;
    D3D12_RESOURCE_DESC1 desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    ID3D12Resource* buffer = nullptr;
    if (FAILED(d->device->CreateCommittedResource3(&properties, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&buffer))))
        return nullptr;
    return buffer;
}

// Writes a raw view of the buffer's `size` bytes, which shaders read as a ByteAddressBuffer, to `slot`, or an unordered
// access view of them if `storage`.
void writeBufferView(D3d12Device* d, ID3D12Resource* buffer, uint64_t size, uint32_t slot, bool storage) {
    if (storage) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        v.Buffer.NumElements = UINT(size / 4);
        v.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        d->device->CreateUnorderedAccessView(buffer, nullptr, &v, resourceDescriptor(d, slot));
        return;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_TYPELESS;
    v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Buffer.NumElements = UINT(size / 4);
    v.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    d->device->CreateShaderResourceView(buffer, &v, resourceDescriptor(d, slot));
}

// Makes a block of `length` bytes of upload memory, or one without a buffer if the device has no memory or slot for it.
// The caller holds the mutex.
D3d12Block makeBlock(D3d12Device* d, uint64_t length) {
    ID3D12Resource* buffer = createBuffer(d, length, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE);
    if (buffer == nullptr)
        return D3d12Block{};
    void* mapped = nullptr;
    D3D12_RANGE none{0, 0};
    uint32_t slot = SUCCEEDED(buffer->Map(0, &none, &mapped)) ? takeSlotLocked(d) : 0;
    if (slot == 0) {
        buffer->Release();
        return D3d12Block{};
    }
    D3d12Resource& r = d->resources[slot];
    r.kind = D3d12Slot_Buffer;
    r.buffer = PrGpuBufferDesc{.size = length, .memory = PrGpuMemory_Upload};
    r.resource = buffer;
    r.mapped = static_cast<uint8_t*>(mapped);
    r.address = buffer->GetGPUVirtualAddress();
    writeBufferView(d, buffer, length, slot, false);
    return D3d12Block{buffer, r.mapped, length, slot, 0};
}

// Returns a block of the stream of at least `size` bytes, or one without a buffer if the device has no memory or slot
// for it. A block is kStreamBlock bytes, from the free blocks or new, or made for `size` alone if that is larger, which
// recycleBlock frees rather than keeping. The caller holds the mutex.
D3d12Block takeBlock(D3d12Device* d, uint64_t size) {
    if (size <= kStreamBlock && d->streamBlocks.count != 0) {
        D3d12Block block = d->streamBlocks.last();
        d->streamBlocks.pop();
        return block;
    }
    D3d12Block block = makeBlock(d, size > kStreamBlock ? alignUp(size, uint64_t(256)) : kStreamBlock);
    if (block.buffer != nullptr)
        d->resources[block.slot].buffer.usage = PrGpuBufferUsageFlag_All;
    return block;
}

ID3D12Resource* resourceOf(const D3d12Device* d, uint32_t slot) {
    PR_ASSERT(d->resources[slot].resource != nullptr);
    return d->resources[slot].resource;
}

const D3d12Resource& textureOf(const D3d12Device* d, uint32_t slot) {
    PR_ASSERT(d->resources[slot].kind == D3d12Slot_Texture);
    return d->resources[slot];
}

// Returns a list and its allocator, open, from the free lists or new. Returns a null list if the device cannot make
// them. The caller holds the mutex.
D3d12List takeList(D3d12Device* d) {
    D3d12List l{};
    if (d->lists.count != 0) {
        l = d->lists.last();
        d->lists.pop();
    } else {
        if (FAILED(d->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&l.allocator))))
            return D3d12List{};
        if (FAILED(d->device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_FLAG_NONE,
                IID_PPV_ARGS(&l.list)))) {
            l.allocator->Release();
            return D3d12List{};
        }
    }
    l.list->Reset(l.allocator, nullptr);
    return l;
}

// Hands a submission to the completion thread. The caller holds the mutex, which orders the submissions by fence.
void addSubmission(D3d12Device* d, const D3d12Submission& submission) {
    prMutexLock(&d->doneMutex);
    d->pending.push(submission);
    prConditionSignal(&d->pendingSignal);
    prMutexUnlock(&d->doneMutex);
}

// Executes a closed list on the queue, and returns the fence that it completes at. The caller holds the mutex.
PrGpuFence execute(D3d12Device* d, ID3D12GraphicsCommandList7* list) {
    ID3D12CommandList* lists[1] = {list};
    d->queue->ExecuteCommandLists(1, lists);
    PrGpuFence fence = ++d->submitted;
    d->queue->Signal(d->fence, fence);
    return fence;
}

// ---------------------------------------------------------------------------------------------------------------------
// The device

// Returns true if the device is lost, and notes it.
bool isLostNow(const D3d12Device* d) {
    if (d->lost.load())
        return true;
    if (d->device->GetDeviceRemovedReason() == S_OK)
        return false;
    const_cast<D3d12Device*>(d)->lost.store(true);
    return true;
}

bool removed(const GpuSharedDevice* device) {
    return isLostNow(static_cast<const D3d12Device*>(device));
}

bool isComplete(const PrGpuDevice* device, PrGpuFence fence) {
    const D3d12Device* d = d3d12Of(device);
    return isLostNow(d) || d->done.load() >= fence;
}

void wait(PrGpuDevice* device, PrGpuFence fence) {
    D3d12Device* d = d3d12Of(device);
    prMutexLock(&d->doneMutex);
    while (d->done.load() < fence)
        prConditionWait(&d->doneSignal, &d->doneMutex);
    prMutexUnlock(&d->doneMutex);
    prMutexLock(&d->mutex);
    collect(d);
    prMutexUnlock(&d->mutex);
}

void submitUploads(D3d12Device* d);

void waitIdle(PrGpuDevice* device) {
    D3d12Device* d = d3d12Of(device);
    prMutexLock(&d->mutex);
    submitUploads(d);
    PrGpuFence fence = d->submitted;
    prMutexUnlock(&d->mutex);
    wait(device, fence);
}

// Marks this device lost and leaves the ID3D12Device in place. Direct3D 12 creates one ID3D12Device per adapter in a
// process, so removing it would also lose every other device on the adapter.
void simulateLoss(PrGpuDevice* device) {
    D3d12Device* d = d3d12Of(device);
    waitIdle(device);
    d->lost.store(true);
}

// Waits for each submission's fence in order, then calls its functions with the seconds that its timestamps measured,
// and raises the count of fences done.
void serveCompletions(void* PR_NULLABLE context) {
    D3d12Device* d = static_cast<D3d12Device*>(context);
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    prMutexLock(&d->doneMutex);
    for (;;) {
        while (d->pending.count == 0 && !d->stopping)
            prConditionWait(&d->pendingSignal, &d->doneMutex);
        if (d->pending.count == 0)
            break;
        D3d12Submission s = d->pending.data[0];
        d->pending.erase(0);
        prMutexUnlock(&d->doneMutex);
        while (d->fence->GetCompletedValue() < s.fence && !isLostNow(d)) {
            if (FAILED(d->fence->SetEventOnCompletion(s.fence, event)))
                break;
            WaitForSingleObject(event, kLostCheckMilliseconds);
        }
        double seconds = 0;
        if (!isLostNow(d) && s.outcome == PrGpuOutcome_Done && s.timestamp != kTimestampPairs && d->ticksPerSecond > 0) {
            const uint64_t* ticks = d->timestampTicks + size_t(s.timestamp) * 2;
            seconds = ticks[1] > ticks[0] ? double(ticks[1] - ticks[0]) / d->ticksPerSecond : 0;
        }
        for (uint32_t i = 0; i < s.doneCount; ++i)
            s.dones[i].done(s.dones[i].context, s.outcome, seconds);
        prMemoryFree(s.dones);
        prMutexLock(&d->doneMutex);
        if (d->done.load() < s.fence)
            d->done.store(s.fence);
        prConditionBroadcast(&d->doneSignal);
    }
    prMutexUnlock(&d->doneMutex);
    CloseHandle(event);
}

bool supportsFormat(const PrGpuDevice* device, PrGpuFormat format, PrGpuTextureUsageFlags usage) {
    const D3d12Device* d = d3d12Of(device);
    if (formatOf(format) == DXGI_FORMAT_UNKNOWN)
        return false;
    bool compressed = prGpuFormatIsCompressed(format);
    if (compressed && (usage & ~PrGpuTextureUsageFlag_Sampled))
        return false;
    bool depth = prGpuFormatIsDepthStencil(format);
    if ((usage & PrGpuTextureUsageFlag_DepthStencil) && !depth)
        return false;
    if ((usage & (PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Storage)) && depth)
        return false;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT shader{shaderFormatOf(format)};
    D3D12_FEATURE_DATA_FORMAT_SUPPORT target{formatOf(format)};
    D3D12_FEATURE_DATA_FORMAT_SUPPORT storage{storageFormatOf(format)};
    if (FAILED(d->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &shader, sizeof(shader))) ||
            FAILED(d->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &target, sizeof(target))) ||
            FAILED(d->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &storage, sizeof(storage))))
        return false;
    if ((usage & PrGpuTextureUsageFlag_Sampled) && !(shader.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD))
        return false;
    if ((usage & PrGpuTextureUsageFlag_RenderTarget) && !(target.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET))
        return false;
    if ((usage & PrGpuTextureUsageFlag_DepthStencil) && !(target.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL))
        return false;
    if ((usage & PrGpuTextureUsageFlag_Storage) &&
            !(storage.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW))
        return false;
    return true;
}

// Frees the device. A device whose initialization failed has no completion thread and no work.
void destroyDevice(GpuSharedDevice* device) {
    D3d12Device* d = static_cast<D3d12Device*>(device);
    gpuSharedDeviceReset(d);
    if (gpuSharedDeviceIsReady(d)) {
        prMutexLock(&d->doneMutex);
        d->stopping = true;
        prConditionSignal(&d->pendingSignal);
        prMutexUnlock(&d->doneMutex);
        prThreadJoin(&d->completion);
    }
    prMutexLock(&d->mutex);
    if (gpuSharedDeviceIsReady(d))
        collect(d);
    for (uint32_t i = 0; i < d->held.count; ++i) {
        if (d->held.data[i].kind == D3d12HeldKind_List) {
            release(d->held.data[i].list.allocator);
            release(d->held.data[i].list.list);
        }
    }
    for (uint32_t i = d->resources.firstId; i < d->resources.nextId; ++i) {
        D3d12Resource& r = d->resources[i];
        if (r.mapped != nullptr)
            r.resource->Unmap(0, nullptr);
        release(r.resource);
    }
    for (uint32_t i = d->pipelines.firstId; i < d->pipelines.nextId; ++i)
        release(d->pipelines[i].state);
    for (uint32_t i = 0; i < d->lists.count; ++i) {
        release(d->lists.data[i].allocator);
        release(d->lists.data[i].list);
    }
    for (uint32_t i = 0; i < d->attachmentHeaps.count; ++i) {
        release(d->attachmentHeaps.data[i].color);
        release(d->attachmentHeaps.data[i].depth);
    }
    prMutexUnlock(&d->mutex);
    d->resources.reset();
    d->samplers.reset();
    d->pipelines.reset();
    d->freeTimestamps.reset();
    d->inFlight.reset();
    d->retired.reset();
    d->held.reset();
    d->freeTableBlocks.reset();
    d->freeTableSamplerBlocks.reset();
    d->lists.reset();
    d->attachmentHeaps.reset();
    d->streamBlocks.reset();
    gpuSharedStagingReset(&d->staging);
    d->pending.reset();
    uploadBatchReset(&d->uploadBatch);
    release(d->drawSignature);
    release(d->drawIndexedSignature);
    release(d->dispatchSignature);
    release(d->zeros);
    release(d->timestamps);
    release(d->timestampReadback);
    release(d->resourceHeap);
    release(d->samplerHeap);
    release(d->rootSignature);
    release(d->fence);
    release(d->factory);
    release(d->queue);
    release(d->device);
    prMutexReset(&d->mutex);
    prConditionReset(&d->pendingSignal);
    prConditionReset(&d->doneSignal);
    prMutexReset(&d->doneMutex);
    prMemoryFree(d);
}

// ---------------------------------------------------------------------------------------------------------------------
// Uploads

// Opens the batch of uploads if it is not open. Returns false if the device cannot make its list. The caller holds the
// mutex.
bool openUploads(D3d12Device* d) {
    if (d->uploads.list != nullptr)
        return true;
    d->uploads = takeList(d);
    if (d->uploads.list == nullptr)
        return false;
    d->uploadSerial = d->serial++;
    d->inFlight.push(D3d12InFlight{d->uploadSerial, 0});
    return true;
}

// Records a barrier on a texture's subresources.
void textureBarrier(ID3D12GraphicsCommandList7* list, const D3d12Resource& r, D3D12_BARRIER_SUBRESOURCE_RANGE range,
        PrGpuAccessFlags before, PrGpuAccessFlags after) {
    D3D12_TEXTURE_BARRIER b{};
    b.LayoutBefore = layoutOf(before);
    b.LayoutAfter = layoutOf(after);
    b.AccessBefore = textureAccessOf(before, b.LayoutBefore);
    b.AccessAfter = textureAccessOf(after, b.LayoutAfter);
    // A discard waits for the accesses that it names. One that names none waits for all the work before it, because
    // D3D12 requires a wait for work earlier in the command list that touched the texture.
    b.SyncBefore = syncOf(before);
    if (before & PrGpuAccessFlag_Discard) {
        if (b.SyncBefore == D3D12_BARRIER_SYNC_NONE)
            b.SyncBefore = D3D12_BARRIER_SYNC_ALL;
    } else if (b.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS) {
        b.SyncBefore = D3D12_BARRIER_SYNC_NONE;
    }
    b.SyncAfter = b.AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS ? D3D12_BARRIER_SYNC_NONE : syncOf(after);
    b.pResource = r.resource;
    b.Subresources = range;
    if ((before & PrGpuAccessFlag_Discard) && (b.LayoutAfter == D3D12_BARRIER_LAYOUT_RENDER_TARGET ||
            b.LayoutAfter == D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE))
        b.Flags = D3D12_TEXTURE_BARRIER_FLAG_DISCARD;
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = 1;
    group.pTextureBarriers = &b;
    list->Barrier(1, &group);
}

// The subresources of a texture or view that `s` names.
D3D12_BARRIER_SUBRESOURCE_RANGE rangeOf(const D3d12Resource& r, PrGpuSubresources s) {
    bool is3d = r.texture.kind == PrGpuTextureKind_3d;
    uint32_t levels = s.levels != 0 ? s.levels : r.texture.levels - s.firstLevel;
    uint32_t layers = is3d ? 1 : (s.layers != 0 ? s.layers : r.texture.extent.depth - s.firstLayer);
    D3D12_BARRIER_SUBRESOURCE_RANGE range{};
    range.IndexOrFirstMipLevel = r.firstLevel + s.firstLevel;
    range.NumMipLevels = levels;
    range.FirstArraySlice = is3d ? 0 : r.firstLayer + s.firstLayer;
    range.NumArraySlices = layers;
    range.FirstPlane = 0;
    range.NumPlanes = r.texture.format == PrGpuFormat_D32FS8 ? 2 : 1;
    return range;
}

// Records a barrier on all memory.
void globalBarrier(ID3D12GraphicsCommandList7* list, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    D3D12_GLOBAL_BARRIER b{};
    b.AccessBefore = accessOf(before);
    b.AccessAfter = accessOf(after);
    // A shader's ray queries read a structure that a build wrote as a structure.
    if ((before & PrGpuAccessFlag_StructureWrite) != 0 && (after & PrGpuAccessFlag_ShaderRead) != 0)
        b.AccessAfter |= D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ;
    b.SyncBefore = b.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS ? D3D12_BARRIER_SYNC_NONE : syncOf(before);
    b.SyncAfter = b.AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS ? D3D12_BARRIER_SYNC_NONE : syncOf(after);
    if (b.SyncBefore == D3D12_BARRIER_SYNC_NONE && b.SyncAfter == D3D12_BARRIER_SYNC_NONE)
        return;
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_GLOBAL;
    group.NumBarriers = 1;
    group.pGlobalBarriers = &b;
    list->Barrier(1, &group);
}

// Executes the open batch of uploads, ahead of whatever is submitted after it. Its copies into buffers are disjoint, so
// they go at once. The caller holds the mutex.
void submitUploads(D3d12Device* d) {
    if (d->uploads.list == nullptr)
        return;
    ID3D12GraphicsCommandList7* list = d->uploads.list;
    const RawArray<GpuSharedUploadCopy>& copies = d->uploadBatch.copies;
    for (uint32_t i = 0; i < copies.count; ++i) {
        const GpuSharedUploadCopy& c = copies.data[i];
        if (c.size != 0)
            list->CopyBufferRegion(resourceOf(d, c.buffer), c.target, resourceOf(d, d->staging.open.id), c.source, c.size);
    }
    for (uint32_t i = 0; i < d->uploadBatch.written.count; ++i) {
        const D3d12Resource& r = d->resources[d->uploadBatch.written.data[i]];
        textureBarrier(list, r, rangeOf(r, PrGpuSubresources{}), PrGpuAccessFlag_CopyWrite, PrGpuAccessFlag_ShaderRead);
    }
    list->Close();
    PrGpuFence fence = execute(d, list);
    addSubmission(d, D3d12Submission{fence, nullptr, 0, kTimestampPairs});
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        if (d->inFlight.data[i].serial == d->uploadSerial)
            d->inFlight.data[i].fence = fence;
    }
    gpuSharedStagingSubmitted(&d->staging, fence);
    d->held.push(D3d12Held{fence, D3d12HeldKind_List, {}, d->uploads, 0});
    uploadBatchClear(&d->uploadBatch);
    d->uploads = D3d12List{};
}

// The staging's functions, with the mutex held.
bool stagingMake(void* context, uint64_t size, GpuSharedStagingBlock* out) {
    D3d12Block block = makeBlock(static_cast<D3d12Device*>(context), size);
    *out = GpuSharedStagingBlock{block.mapped, block.length, block.slot};
    return block.buffer != nullptr;
}

void stagingFree(void* context, const GpuSharedStagingBlock& block) {
    freeResource(static_cast<D3d12Device*>(context), block.id);
}

void stagingSubmit(void* context) {
    submitUploads(static_cast<D3d12Device*>(context));
}

void stagingCollect(void* context) {
    collect(static_cast<D3d12Device*>(context));
}

// Returns room for `size` bytes at `alignment` in the batch's staging block, at `*offset` in it, and opens the batch.
// Returns false if the device has no memory for it. The caller holds the mutex.
bool stage(D3d12Device* d, uint64_t size, uint64_t alignment, uint64_t* offset) {
    return gpuSharedStage(&d->staging, size, alignment, offset) && openUploads(d);
}

void bufferUpload(PrGpuDevice* device, PrGpuBuffer buffer, uint64_t offset, const void* data, uint64_t size) {
    D3d12Device* d = d3d12Of(device);
    prMutexLock(&d->mutex);
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    while (size != 0) {
        uint64_t n = size < kGpuSharedStagingBlockBytes ? size : kGpuSharedStagingBlockBytes;
        uint64_t at = 0;
        if (!stage(d, n, 16, &at))
            break;
        prMemCopy(d->staging.open.mapped + at, bytes, n);
        gpuSharedUploadAddCopy(&d->uploadBatch, GpuSharedUploadCopy{buffer.id, offset, at, n});
        bytes += n;
        offset += n;
        size -= n;
    }
    prMutexUnlock(&d->mutex);
}

// Returns the index of a subresource of a texture or view.
UINT subresourceOf(const D3d12Resource& r, uint32_t level, uint32_t layer) {
    uint32_t mip = r.firstLevel + level;
    uint32_t slice = r.texture.kind == PrGpuTextureKind_3d ? 0 : r.firstLayer + layer;
    return UINT(mip + slice * r.resourceLevels);
}

void textureUpload(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region, const void* data,
        uint32_t rowBytes, uint32_t layerBytes) {
    D3d12Device* d = d3d12Of(device);
    const D3d12Resource& r = textureOf(d, texture.id);
    PrGpuFormatBlock b = prGpuFormatBlock(r.texture.format);
    uint32_t rows = (region->extent.height + b.height - 1) / b.height;
    uint32_t row = (region->extent.width + b.width - 1) / b.width * b.bytes;
    uint32_t pitch = alignUp(row, kPitchAlignment);
    uint32_t slices = region->extent.depth;
    uint64_t sliceBytes = alignUp(uint64_t(pitch) * rows, kPlacementAlignment);
    prMutexLock(&d->mutex);
    // Staging holds the texels with rows at D3D12's pitch. An upload larger than a block is staged in a block of its
    // size.
    uint64_t at = 0;
    if (!stage(d, sliceBytes * slices, kPlacementAlignment, &at)) {
        prMutexUnlock(&d->mutex);
        return;
    }
    ID3D12Resource* staging = resourceOf(d, d->staging.open.id);
    uint8_t* to = d->staging.open.mapped + at;
    const uint8_t* from = static_cast<const uint8_t*>(data);
    for (uint32_t s = 0; s < slices; ++s) {
        for (uint32_t y = 0; y < rows; ++y) {
            uint8_t* rowTo = to + s * sliceBytes + uint64_t(y) * pitch;
            const uint8_t* rowFrom = from + uint64_t(s) * layerBytes + uint64_t(y) * rowBytes;
            prMemCopy(rowTo, rowFrom, row);
        }
    }
    ID3D12GraphicsCommandList7* list = d->uploads.list;
    if (d->uploadBatch.written.find(texture.id) == kArrayMissing) {
        d->uploadBatch.written.push(texture.id);
        textureBarrier(list, r, rangeOf(r, PrGpuSubresources{}), PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_CopyWrite);
    }
    if (gpuSharedUploadNeedsTextureBarrier(&d->uploadBatch, texture.id))
        globalBarrier(list, PrGpuAccessFlag_CopyWrite, PrGpuAccessFlag_CopyWrite);
    bool is3d = r.texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : slices;
    for (uint32_t i = 0; i < images; ++i) {
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = staging;
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint.Offset = at + i * sliceBytes;
        source.PlacedFootprint.Footprint.Format = copyFormatOf(r);
        source.PlacedFootprint.Footprint.Width = alignUp(region->extent.width, uint32_t(b.width));
        source.PlacedFootprint.Footprint.Height = alignUp(region->extent.height, uint32_t(b.height));
        source.PlacedFootprint.Footprint.Depth = is3d ? slices : 1;
        source.PlacedFootprint.Footprint.RowPitch = pitch;
        D3D12_TEXTURE_COPY_LOCATION target{};
        target.pResource = r.resource;
        target.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        target.SubresourceIndex = subresourceOf(r, region->level, is3d ? 0 : region->firstLayer + i);
        list->CopyTextureRegion(&target, region->x, region->y, is3d ? region->z : 0, &source, nullptr);
    }
    prMutexUnlock(&d->mutex);
}

// ---------------------------------------------------------------------------------------------------------------------
// Buffers

PrStatus bufferCreate(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* out) {
    D3d12Device* d = d3d12Of(device);
    D3D12_HEAP_TYPE heap = D3D12_HEAP_TYPE_DEFAULT;
    if (desc->memory == PrGpuMemory_Upload)
        heap = D3D12_HEAP_TYPE_UPLOAD;
    else if (desc->memory == PrGpuMemory_Readback)
        heap = D3D12_HEAP_TYPE_READBACK;
    bool storage = (desc->usage & PrGpuBufferUsageFlag_Storage) != 0;
    uint64_t size = alignUp(desc->size, 16);
    // D3D12 zeroes a new committed resource's memory.
    D3D12_RESOURCE_FLAGS flags = storage ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    ID3D12Resource* buffer = createBuffer(d, size, heap, flags);
    if (buffer == nullptr)
        return PrStatus_Limit;
    nameObject(buffer, desc->name);
    void* mapped = nullptr;
    if (heap != D3D12_HEAP_TYPE_DEFAULT && FAILED(buffer->Map(0, nullptr, &mapped))) {
        buffer->Release();
        return PrStatus_Limit;
    }
    prMutexLock(&d->mutex);
    uint32_t slot = takeSlotLocked(d);
    uint32_t storageSlot = slot != 0 && storage ? takeSlotLocked(d) : 0;
    if (slot != 0 && storage && storageSlot == 0) {
        d->resources.free(slot);
        slot = 0;
    }
    prMutexUnlock(&d->mutex);
    if (slot == 0) {
        buffer->Release();
        return PrStatus_Limit;
    }
    D3d12Resource& r = d->resources[slot];
    r.kind = D3d12Slot_Buffer;
    r.buffer = *desc;
    r.buffer.name = PrStringView{};
    r.resource = buffer;
    r.storage = storageSlot;
    r.mapped = static_cast<uint8_t*>(mapped);
    r.address = buffer->GetGPUVirtualAddress();
    writeBufferView(d, buffer, size, slot, false);
    if (storageSlot != 0) {
        d->resources[storageSlot].kind = D3d12Slot_Storage;
        writeBufferView(d, buffer, size, storageSlot, true);
    }
    out->id = slot;
    return PrStatus_Ok;
}

void bufferRetain(PrGpuDevice* device, PrGpuBuffer buffer) {
    d3d12Of(device)->resources.retain(buffer.id);
}

void bufferRelease(PrGpuDevice* device, PrGpuBuffer buffer) {
    if (!d3d12Of(device)->resources.release(buffer.id))
        return;
    retire(d3d12Of(device), D3d12RetiredKind_Resource, buffer.id);
}

PrGpuBufferDesc bufferDesc(const PrGpuDevice* device, PrGpuBuffer buffer) {
    return d3d12Of(device)->resources[buffer.id].buffer;
}

// Shaders write a buffer through its unordered access view, in a slot of its own.
uint32_t bufferStorageHandle(const PrGpuDevice* device, PrGpuBuffer buffer) {
    return d3d12Of(device)->resources[buffer.id].storage;
}

void* bufferMap(const PrGpuDevice* device, PrGpuBuffer buffer) {
    const D3d12Resource& r = d3d12Of(device)->resources[buffer.id];
    PR_ASSERT(r.kind == D3d12Slot_Buffer && r.mapped != nullptr);
    return r.mapped;
}

// ---------------------------------------------------------------------------------------------------------------------
// Textures

// Returns where a view of `format` places its channels when a shader samples it.
UINT componentMappingOf(PrGpuFormat format) {
    constexpr UINT kZero = D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0;
    constexpr UINT kOne = D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1;
    constexpr UINT kRed = D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0;
    constexpr UINT kGreen = D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1;
    switch (prGpuFormatSwizzle(format)) {
        case PrGpuSwizzle_Alpha: return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(kZero, kZero, kZero, kRed);
        case PrGpuSwizzle_Luminance: return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(kRed, kRed, kRed, kOne);
        case PrGpuSwizzle_Intensity: return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(kRed, kRed, kRed, kRed);
        case PrGpuSwizzle_Mask: return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(kOne, kOne, kOne, kRed);
        case PrGpuSwizzle_LuminanceAlpha: return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(kRed, kRed, kRed, kGreen);
        default: return D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    }
}

// Returns the shader resource view of a texture or view.
D3D12_SHADER_RESOURCE_VIEW_DESC textureViewOf(const D3d12Resource& r) {
    const PrGpuTextureDesc& t = r.texture;
    bool array = r.resourceLayers > 1 || r.firstLayer != 0;
    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = shaderFormatOf(t.format);
    s.Shader4ComponentMapping = componentMappingOf(t.format);
    switch (t.kind) {
        case PrGpuTextureKind_3d:
            s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            s.Texture3D.MostDetailedMip = r.firstLevel;
            s.Texture3D.MipLevels = t.levels;
            break;
        case PrGpuTextureKind_Cube:
        case PrGpuTextureKind_CubeArray:
            if (t.kind == PrGpuTextureKind_Cube && r.firstLayer == 0) {
                s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
                s.TextureCube.MostDetailedMip = r.firstLevel;
                s.TextureCube.MipLevels = t.levels;
            } else {
                s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
                s.TextureCubeArray.MostDetailedMip = r.firstLevel;
                s.TextureCubeArray.MipLevels = t.levels;
                s.TextureCubeArray.First2DArrayFace = r.firstLayer;
                s.TextureCubeArray.NumCubes = t.extent.depth / 6;
            }
            break;
        default:
            if (t.samples > 1) {
                if (array || t.kind == PrGpuTextureKind_2dArray) {
                    s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
                    s.Texture2DMSArray.FirstArraySlice = r.firstLayer;
                    s.Texture2DMSArray.ArraySize = t.extent.depth;
                } else {
                    s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
                }
            } else if (array || t.kind == PrGpuTextureKind_2dArray) {
                s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                s.Texture2DArray.MostDetailedMip = r.firstLevel;
                s.Texture2DArray.MipLevels = t.levels;
                s.Texture2DArray.FirstArraySlice = r.firstLayer;
                s.Texture2DArray.ArraySize = t.extent.depth;
            } else {
                s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                s.Texture2D.MostDetailedMip = r.firstLevel;
                s.Texture2D.MipLevels = t.levels;
            }
            break;
    }
    return s;
}

// Returns the unordered access view of the first level of a texture or view.
D3D12_UNORDERED_ACCESS_VIEW_DESC storageViewOf(const D3d12Resource& r) {
    const PrGpuTextureDesc& t = r.texture;
    bool array = r.resourceLayers > 1 || r.firstLayer != 0;
    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = storageFormatOf(t.format);
    if (t.kind == PrGpuTextureKind_3d) {
        u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        u.Texture3D.MipSlice = r.firstLevel;
        u.Texture3D.WSize = UINT(-1);
    } else if (array || t.kind != PrGpuTextureKind_2d) {
        u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        u.Texture2DArray.MipSlice = r.firstLevel;
        u.Texture2DArray.FirstArraySlice = r.firstLayer;
        u.Texture2DArray.ArraySize = t.extent.depth;
    } else {
        u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        u.Texture2D.MipSlice = r.firstLevel;
    }
    return u;
}

// Writes the shader resource view of a texture or view to its slot, and the unordered access view of its first level to
// its storage slot, if it has one.
void writeTextureViews(D3d12Device* d, uint32_t slot) {
    const D3d12Resource& r = d->resources[slot];
    D3D12_SHADER_RESOURCE_VIEW_DESC s = textureViewOf(r);
    d->device->CreateShaderResourceView(r.resource, &s, resourceDescriptor(d, slot));
    if (r.storage == 0)
        return;
    D3D12_UNORDERED_ACCESS_VIEW_DESC u = storageViewOf(r);
    d->device->CreateUnorderedAccessView(r.resource, nullptr, &u, resourceDescriptor(d, r.storage));
}

// Puts a texture's resource into new slots, as `desc` describes it, and writes its views. Returns zero, and releases
// nothing, if no slot is left.
uint32_t addTexture(D3d12Device* d, ID3D12Resource* resource, const PrGpuTextureDesc& desc, DXGI_FORMAT format,
        uint8_t resourceLevels, uint16_t resourceLayers, uint8_t firstLevel, uint16_t firstLayer) {
    bool storage = (desc.usage & PrGpuTextureUsageFlag_Storage) != 0;
    prMutexLock(&d->mutex);
    uint32_t slot = takeSlotLocked(d);
    uint32_t storageSlot = slot != 0 && storage ? takeSlotLocked(d) : 0;
    if (slot != 0 && storage && storageSlot == 0) {
        d->resources.free(slot);
        slot = 0;
    }
    prMutexUnlock(&d->mutex);
    if (slot == 0)
        return 0;
    D3d12Resource& r = d->resources[slot];
    r.kind = D3d12Slot_Texture;
    r.texture = desc;
    r.texture.name = PrStringView{};
    r.resource = resource;
    r.storage = storageSlot;
    r.format = format;
    r.resourceLevels = resourceLevels;
    r.resourceLayers = resourceLayers;
    r.firstLevel = firstLevel;
    r.firstLayer = firstLayer;
    if (storageSlot != 0)
        d->resources[storageSlot].kind = D3d12Slot_Storage;
    writeTextureViews(d, slot);
    return slot;
}

PrStatus textureCreate(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out) {
    D3d12Device* d = d3d12Of(device);
    DXGI_FORMAT format = resourceFormatOf(desc->format, desc->usage);
    if (format == DXGI_FORMAT_UNKNOWN)
        return PrStatus_NotSupported;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC1 rd{};
    rd.Dimension =
        desc->kind == PrGpuTextureKind_3d ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = desc->extent.width;
    rd.Height = desc->extent.height;
    rd.DepthOrArraySize = UINT16(desc->extent.depth);
    rd.MipLevels = desc->levels;
    rd.Format = format;
    rd.SampleDesc.Count = desc->samples;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (desc->usage & PrGpuTextureUsageFlag_RenderTarget)
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (desc->usage & PrGpuTextureUsageFlag_DepthStencil)
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (desc->usage & PrGpuTextureUsageFlag_Storage)
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    // A texture viewed through both sRGB forms may be cast to either.
    DXGI_FORMAT castable[2] = {formatOf(prGpuFormatPlain(desc->format)), formatOf(prGpuFormatSrgb(desc->format))};
    UINT castableCount = (desc->usage & PrGpuTextureUsageFlag_SrgbViews) != 0 ? 2 : 0;
    ID3D12Resource* resource = nullptr;
    if (FAILED(d->device->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, nullptr, nullptr, castableCount, castable, IID_PPV_ARGS(&resource))))
        return PrStatus_Limit;
    nameObject(resource, desc->name);
    uint16_t layers = desc->kind == PrGpuTextureKind_3d ? 1 : uint16_t(desc->extent.depth);
    uint32_t slot = addTexture(d, resource, *desc, format, desc->levels, layers, 0, 0);
    if (slot == 0) {
        resource->Release();
        return PrStatus_Limit;
    }
    out->id = slot;
    return PrStatus_Ok;
}

PrStatus textureCreateView(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureViewDesc* viewDesc,
        PrGpuTexture* out) {
    D3d12Device* d = d3d12Of(device);
    PrGpuSubresources subresources = viewDesc->subresources;
    const D3d12Resource& t = textureOf(d, texture.id);
    PrGpuTextureDesc desc = t.texture;
    uint8_t levels = subresources.levels != 0 ? subresources.levels : uint8_t(desc.levels - subresources.firstLevel);
    uint32_t layerCount = desc.kind == PrGpuTextureKind_3d ? 1 : desc.extent.depth;
    uint16_t layers = subresources.layers != 0 ? subresources.layers : uint16_t(layerCount - subresources.firstLayer);
    PrGpuTextureDesc v = desc;
    v.kind = viewDesc->kind;
    v.format = viewDesc->format;
    v.levels = levels;
    uint32_t width = desc.extent.width >> subresources.firstLevel;
    uint32_t height = desc.extent.height >> subresources.firstLevel;
    v.extent.width = width != 0 ? width : 1;
    v.extent.height = height != 0 ? height : 1;
    v.extent.depth = desc.kind == PrGpuTextureKind_3d ? desc.extent.depth : layers;
    t.resource->AddRef();
    uint32_t slot = addTexture(d, t.resource, v, t.format, t.resourceLevels, t.resourceLayers,
        uint8_t(t.firstLevel + subresources.firstLevel), uint16_t(t.firstLayer + subresources.firstLayer));
    if (slot == 0) {
        t.resource->Release();
        return PrStatus_Limit;
    }
    out->id = slot;
    return PrStatus_Ok;
}

void textureRetain(PrGpuDevice* device, PrGpuTexture texture) {
    d3d12Of(device)->resources.retain(texture.id);
}

void textureRelease(PrGpuDevice* device, PrGpuTexture texture) {
    if (!d3d12Of(device)->resources.release(texture.id))
        return;
    gpuSharedTextureForget(d3d12Of(device), texture);
    retire(d3d12Of(device), D3d12RetiredKind_Resource, texture.id);
}

PrGpuTextureDesc textureDesc(const PrGpuDevice* device, PrGpuTexture texture) {
    return d3d12Of(device)->resources[texture.id].texture;
}

// Shaders read and write a texture through its unordered access view, in a slot of its own.
uint32_t textureStorageHandle(const PrGpuDevice* device, PrGpuTexture texture) {
    return d3d12Of(device)->resources[texture.id].storage;
}

// ---------------------------------------------------------------------------------------------------------------------
// Samplers

PrStatus samplerCreate(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out) {
    D3d12Device* d = d3d12Of(device);
    D3D12_SAMPLER_DESC s{};
    bool compare = desc->compare != PrGpuCompare_Never;
    D3D12_FILTER_REDUCTION_TYPE reduction =
        compare ? D3D12_FILTER_REDUCTION_TYPE_COMPARISON : D3D12_FILTER_REDUCTION_TYPE_STANDARD;
    if (desc->maxAnisotropy > 1) {
        s.Filter = D3D12_ENCODE_ANISOTROPIC_FILTER(reduction);
        s.MaxAnisotropy = desc->maxAnisotropy;
    } else {
        D3D12_FILTER_TYPE minify =
            desc->minify == PrGpuFilter_Linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
        D3D12_FILTER_TYPE magnify =
            desc->magnify == PrGpuFilter_Linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
        D3D12_FILTER_TYPE mip = desc->mip == PrGpuFilter_Linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT;
        s.Filter = D3D12_ENCODE_BASIC_FILTER(minify, magnify, mip, reduction);
        s.MaxAnisotropy = 1;
    }
    s.AddressU = addressOf(desc->address[0]);
    s.AddressV = addressOf(desc->address[1]);
    s.AddressW = addressOf(desc->address[2]);
    s.MipLODBias = desc->lodBias;
    s.ComparisonFunc = compare ? compareOf(desc->compare) : D3D12_COMPARISON_FUNC_NEVER;
    s.MinLOD = desc->minLod;
    s.MaxLOD = desc->maxLod;
    prMutexLock(&d->mutex);
    const uint32_t slot = d->samplers.take();
    if (slot != 0)
        d->samplers[slot] = s;
    prMutexUnlock(&d->mutex);
    if (slot == 0)
        return PrStatus_Limit;
    d->device->CreateSampler(&s, samplerDescriptor(d, slot));
    out->id = slot;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Shader libraries and pipelines

// The entries hold each entry point's DXIL, which a pipeline compiles from as it is made.
PrStatus shaderLibraryCreate(PrGpuDevice* device, PrGpuShaderEntry* entries, uint32_t entryCount,
        PrGpuShaderSlot* PR_NULLABLE slots, uint32_t slotCount, PrGpuShaderLibrary* PR_NULLABLE* PR_NONNULL out) {
    if (entryCount == 0)
        return PrStatus_InvalidData;
    D3d12Library* library = allocZeroed<D3d12Library>();
    static_cast<PrGpuShaderLibrary&>(*library) = kLibraryFunctions;
    gpuSharedLibraryInit(library, device, entries, entryCount, slots, slotCount);
    *out = library;
    return PrStatus_Ok;
}

void shaderLibraryDestroy(PrGpuShaderLibrary* library) {
    D3d12Library* l = static_cast<D3d12Library*>(library);
    gpuSharedLibraryReset(l);
    prMemoryFree(l);
}

// Puts a pipeline into a new id, or returns zero if none is left.
uint32_t addPipeline(D3d12Device* d, const D3d12Pipeline& pipeline) {
    prMutexLock(&d->mutex);
    const uint32_t id = d->pipelines.take();
    if (id != 0)
        d->pipelines[id] = pipeline;
    prMutexUnlock(&d->mutex);
    return id;
}

D3D12_SHADER_BYTECODE bytecodeOf(const PrGpuShaderEntry* entry) {
    return D3D12_SHADER_BYTECODE{entry->code, SIZE_T(entry->codeSize)};
}

D3D12_DEPTH_STENCILOP_DESC stencilFaceOf(const PrGpuStencilFace& face) {
    return D3D12_DEPTH_STENCILOP_DESC{
        stencilOpOf(face.fail), stencilOpOf(face.depthFail), stencilOpOf(face.pass), compareOf(face.compare),
    };
}

PrStatus graphicsPipelineCreate(PrGpuDevice* device, const PrGpuGraphicsPipelineDesc* desc,
        const PrGpuShaderEntry* vertex, const PrGpuShaderEntry* PR_NULLABLE fragment, PrGpuPipeline* out) {
    D3d12Device* d = d3d12Of(device);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
    p.pRootSignature = d->rootSignature;
    p.VS = bytecodeOf(vertex);
    if (fragment != nullptr)
        p.PS = bytecodeOf(fragment);
    p.BlendState.IndependentBlendEnable = TRUE;
    for (uint8_t i = 0; i < desc->formats.colorCount; ++i) {
        const PrGpuBlend& blend = desc->blend[i];
        D3D12_RENDER_TARGET_BLEND_DESC& a = p.BlendState.RenderTarget[i];
        a.BlendEnable = blend.enabled ? TRUE : FALSE;
        a.SrcBlend = blendFactorOf(blend.colorSource, false);
        a.DestBlend = blendFactorOf(blend.colorTarget, false);
        a.BlendOp = blendOpOf(blend.colorOp);
        a.SrcBlendAlpha = blendFactorOf(blend.alphaSource, true);
        a.DestBlendAlpha = blendFactorOf(blend.alphaTarget, true);
        a.BlendOpAlpha = blendOpOf(blend.alphaOp);
        a.LogicOp = D3D12_LOGIC_OP_NOOP;
        PrGpuColorWriteFlags write = blend.write != 0 ? blend.write : PrGpuColorWriteFlag_All;
        a.RenderTargetWriteMask = UINT8(((write & PrGpuColorWriteFlag_Red) ? D3D12_COLOR_WRITE_ENABLE_RED : 0) |
            ((write & PrGpuColorWriteFlag_Green) ? D3D12_COLOR_WRITE_ENABLE_GREEN : 0) |
            ((write & PrGpuColorWriteFlag_Blue) ? D3D12_COLOR_WRITE_ENABLE_BLUE : 0) |
            ((write & PrGpuColorWriteFlag_Alpha) ? D3D12_COLOR_WRITE_ENABLE_ALPHA : 0));
        p.RTVFormats[i] = formatOf(desc->formats.color[i]);
    }
    p.NumRenderTargets = desc->formats.colorCount;
    p.SampleMask = UINT_MAX;
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    if (desc->cull == PrGpuCull_Front)
        p.RasterizerState.CullMode = D3D12_CULL_MODE_FRONT;
    else if (desc->cull == PrGpuCull_Back)
        p.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    else
        p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    // D3D12 winds triangles in the target, with y down, as the description does.
    p.RasterizerState.FrontCounterClockwise = desc->frontClockwise ? FALSE : TRUE;
    p.RasterizerState.DepthBias = INT(desc->depthBias);
    p.RasterizerState.DepthBiasClamp = desc->depthBiasClamp;
    p.RasterizerState.SlopeScaledDepthBias = desc->depthBiasSlope;
    p.RasterizerState.DepthClipEnable = TRUE;
    bool depth = desc->formats.depthStencil != PrGpuFormat_None;
    p.DepthStencilState.DepthEnable = depth && (desc->depthTest || desc->depthWrite) ? TRUE : FALSE;
    p.DepthStencilState.DepthWriteMask = desc->depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    p.DepthStencilState.DepthFunc = desc->depthTest ? compareOf(desc->depthCompare) : D3D12_COMPARISON_FUNC_ALWAYS;
    p.DepthStencilState.StencilEnable = depth && desc->stencilTest ? TRUE : FALSE;
    p.DepthStencilState.StencilReadMask = desc->stencilReadMask;
    p.DepthStencilState.StencilWriteMask = desc->stencilWriteMask;
    p.DepthStencilState.FrontFace = stencilFaceOf(desc->stencilFront);
    p.DepthStencilState.BackFace = stencilFaceOf(desc->stencilBack);
    p.DSVFormat = depth ? formatOf(desc->formats.depthStencil) : DXGI_FORMAT_UNKNOWN;
    p.PrimitiveTopologyType = topologyTypeOf(desc->topology);
    p.SampleDesc.Count = desc->formats.samples;
    // The vertex shader reads attribute k with the semantic ATTRIBUTEk (pr/gpu.slang's PR_GPU_ATTRIBUTE).
    const PrGpuVertexLayout& layout = desc->vertexLayout;
    D3D12_INPUT_ELEMENT_DESC elements[kPrGpuMaxVertexAttributes]{};
    for (uint32_t i = 0; i < layout.attributeCount; ++i) {
        const PrGpuVertexAttribute& a = layout.attributes[i];
        elements[i] = D3D12_INPUT_ELEMENT_DESC{
            .SemanticName = "ATTRIBUTE",
            .SemanticIndex = i,
            .Format = vertexFormatOf(a.format),
            .InputSlot = a.buffer,
            .AlignedByteOffset = a.offset,
            .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
        };
        if (layout.buffers[a.buffer].step == PrGpuVertexStep_Instance) {
            elements[i].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
            elements[i].InstanceDataStepRate = 1;
        }
    }
    p.InputLayout = D3D12_INPUT_LAYOUT_DESC{elements, layout.attributeCount};
    ID3D12PipelineState* state = nullptr;
    HRESULT made = d->device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&state));
    if (FAILED(made)) {
        fprintf(stderr, "lib/gpu: D3D12 made no pipeline for %.*s (0x%08lx)\n", int(vertex->name.size),
            vertex->name.data, long(made));
        return PrStatus_NotSupported;
    }
    nameObject(state, desc->name);
    D3d12Pipeline pipeline{};
    pipeline.state = state;
    pipeline.topology = topologyOf(desc->topology);
    pipeline.vertexBufferCount = layout.bufferCount;
    for (uint32_t i = 0; i < layout.bufferCount; ++i)
        pipeline.vertexStrides[i] = layout.buffers[i].stride;
    uint32_t id = addPipeline(d, pipeline);
    if (id == 0) {
        state->Release();
        return PrStatus_Limit;
    }
    out->id = id;
    return PrStatus_Ok;
}

PrStatus computePipelineCreate(PrGpuDevice* device, const PrGpuShaderLibrary*, const PrGpuShaderEntry* compute,
        PrStringView name, PrGpuPipeline* out) {
    D3d12Device* d = d3d12Of(device);
    D3D12_COMPUTE_PIPELINE_STATE_DESC p{};
    p.pRootSignature = d->rootSignature;
    p.CS = bytecodeOf(compute);
    ID3D12PipelineState* state = nullptr;
    HRESULT made = d->device->CreateComputePipelineState(&p, IID_PPV_ARGS(&state));
    if (FAILED(made)) {
        fprintf(stderr, "lib/gpu: D3D12 made no compute pipeline for %.*s (0x%08lx)\n", int(compute->name.size),
            compute->name.data, long(made));
        return PrStatus_NotSupported;
    }
    nameObject(state, name);
    D3d12Pipeline pipeline{};
    pipeline.state = state;
    pipeline.compute = true;
    pipeline.groupSize = compute->groupSize;
    uint32_t id = addPipeline(d, pipeline);
    if (id == 0) {
        state->Release();
        return PrStatus_Limit;
    }
    out->id = id;
    return PrStatus_Ok;
}

void pipelineRetain(PrGpuDevice* device, PrGpuPipeline pipeline) {
    d3d12Of(device)->pipelines.retain(pipeline.id);
}

void pipelineRelease(PrGpuDevice* device, PrGpuPipeline pipeline) {
    if (!d3d12Of(device)->pipelines.release(pipeline.id))
        return;
    retire(d3d12Of(device), D3d12RetiredKind_Pipeline, pipeline.id);
}

PrGpuExtent pipelineGroupSize(const PrGpuDevice* device, PrGpuPipeline pipeline) {
    return d3d12Of(device)->pipelines[pipeline.id].groupSize;
}

// ---------------------------------------------------------------------------------------------------------------------
// Command buffers

// Binds the device's heaps and root signature on a list, and sets its root data to what nothing has set: zeros.
void bindRoot(D3d12Device* d, D3d12Commands* c) {
    ID3D12GraphicsCommandList7* list = c->list.list;
    ID3D12DescriptorHeap* heaps[2] = {d->resourceHeap, d->samplerHeap};
    list->SetDescriptorHeaps(2, heaps);
    list->SetGraphicsRootSignature(d->rootSignature);
    list->SetComputeRootSignature(d->rootSignature);
    c->dirty = D3d12DirtyFlag_All;
    c->changed |= PrGpuNativeStateFlag_Bindings;
}

// Returns attachment heaps from the free ones, or new, or null heaps if the device cannot make them. The caller holds
// the mutex.
D3d12AttachmentHeaps takeAttachmentHeaps(D3d12Device* d) {
    if (d->attachmentHeaps.count != 0) {
        D3d12AttachmentHeaps heaps = d->attachmentHeaps.last();
        d->attachmentHeaps.pop();
        return heaps;
    }
    D3d12AttachmentHeaps heaps{};
    D3D12_DESCRIPTOR_HEAP_DESC color{
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kPrGpuMaxColorAttachments,
        D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0,
    };
    D3D12_DESCRIPTOR_HEAP_DESC depth{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(d->device->CreateDescriptorHeap(&color, IID_PPV_ARGS(&heaps.color))) ||
            FAILED(d->device->CreateDescriptorHeap(&depth, IID_PPV_ARGS(&heaps.depth)))) {
        release(heaps.color);
        return D3d12AttachmentHeaps{};
    }
    return heaps;
}

bool commandsBegin(PrGpuDevice* device, const PrGpuCommandsOptions* options, PrGpuCommands* PR_NULLABLE* PR_NONNULL out) {
    D3d12Device* d = d3d12Of(device);
    D3d12List list{};
    if (options->native != nullptr) {
        ID3D12GraphicsCommandList7* native = static_cast<ID3D12GraphicsCommandList7*>(options->native);
        native->AddRef();
        list.list = native;
    }
    prMutexLock(&d->mutex);
    collect(d);
    if (list.list == nullptr)
        list = takeList(d);
    D3d12AttachmentHeaps heaps = list.list != nullptr ? takeAttachmentHeaps(d) : D3d12AttachmentHeaps{};
    if (list.list == nullptr || heaps.color == nullptr) {
        if (list.allocator != nullptr)
            d->lists.push(list);
        else
            release(list.list);
        prMutexUnlock(&d->mutex);
        return false;
    }
    D3d12Commands* c = allocZeroed<D3d12Commands>();
    static_cast<PrGpuCommands&>(*c) = kCommandsFunctions;
    c->device = device;
    c->native = options->native != nullptr;
    c->list = list;
    c->attachments = heaps;
    c->serial = d->serial++;
    d->inFlight.push(D3d12InFlight{c->serial, 0});
    c->timestamp = kTimestampPairs;
    if (!c->native && d->freeTimestamps.count != 0) {
        c->timestamp = d->freeTimestamps.last();
        d->freeTimestamps.pop();
    }
    prMutexUnlock(&d->mutex);
    c->pushWords = kPrGpuMaxPushBytes / 4;
    c->uniforms = d->zeros->GetGPUVirtualAddress();
    bindRoot(d, c);
    if (c->timestamp != kTimestampPairs)
        c->list.list->EndQuery(d->timestamps, D3D12_QUERY_TYPE_TIMESTAMP, c->timestamp * 2);
    *out = c;
    return true;
}

// Allocates `size` bytes of the stream at `alignment`, in a block that the command buffer holds.
void* stream(D3d12Device* d, D3d12Commands* c, uint64_t size, uint64_t alignment, uint32_t* slot, uint64_t* offset) {
    D3d12Block* last = c->blocks.count != 0 ? &c->blocks.last() : nullptr;
    uint64_t at = last != nullptr ? alignUp(last->used, alignment) : 0;
    if (last == nullptr || at + size > last->length) {
        prMutexLock(&d->mutex);
        D3d12Block block = takeBlock(d, size);
        prMutexUnlock(&d->mutex);
        if (block.buffer == nullptr) {
            // Out of memory loses the device, and the caller writes into memory that the GPU never reads.
            d->lost.store(true);
            void* scratch = prMemoryAlloc(size);
            c->scratch.push(scratch);
            *slot = 0;
            *offset = 0;
            return scratch;
        }
        c->blocks.push(block);
        last = &c->blocks.last();
        at = 0;
    }
    last->used = at + size;
    *slot = last->slot;
    *offset = at;
    return last->mapped + at;
}

void* commandsStream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer, uint64_t* offset) {
    D3d12Device* d = d3d12Of(static_cast<GpuSharedCommands*>(commands)->device);
    uint32_t slot = 0;
    void* bytes = stream(d, commandsOf(commands), size, gpuSharedStreamAlignment(d, usage), &slot, offset);
    buffer->id = slot;
    return bytes;
}

void commandsSetPush(PrGpuCommands* commands, const void* data, uint32_t size) {
    D3d12Commands* c = commandsOf(commands);
    prMemCopy(c->push, data, size);
    uint32_t words = (size + 3) / 4;
    if (words * 4 > size)
        prMemZero(c->push + size, words * 4 - size);
    c->pushWords = words;
    c->dirty |= D3d12DirtyFlag_GraphicsPush | D3d12DirtyFlag_ComputePush;
}

void commandsSetUniforms(PrGpuCommands* commands, const void* data, uint32_t size) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Commands* c = commandsOf(commands);
    uint32_t slot = 0;
    uint64_t offset = 0;
    void* bytes = stream(d, c, size != 0 ? size : 16, kUniformAlignment, &slot, &offset);
    prMemCopy(bytes, data, size);
    if (slot == 0)
        return;
    c->uniforms = d->resources[slot].address + offset;
    c->dirty |= D3d12DirtyFlag_GraphicsUniforms | D3d12DirtyFlag_ComputeUniforms;
}

// Returns the first of `count` descriptors of the slots' tables, of resource views or of samplers, from the command
// buffer's last block or a new one. A block is free once the work of the command buffer that held it is done, so a
// command buffer that finds none free waits for the oldest. If every block is held by work that is not submitted, the
// device is lost, and the descriptors are those of the first block, which no work reads.
uint32_t takeTable(D3d12Device* d, D3d12Commands* c, bool samplers, uint32_t count) {
    D3d12TableBlocks& blocks = samplers ? c->tableSamplerBlocks : c->tableBlocks;
    uint32_t size = samplers ? kTableSamplerBlock : kTableBlock;
    if (blocks.held.count != 0 && blocks.used + count <= size) {
        uint32_t first = blocks.held.last() + blocks.used;
        blocks.used += count;
        return first;
    }
    D3d12HeldKind kind = samplers ? D3d12HeldKind_TableSamplerBlock : D3d12HeldKind_TableBlock;
    RawArray<uint32_t>& free = samplers ? d->freeTableSamplerBlocks : d->freeTableBlocks;
    uint32_t block = 0;
    for (;;) {
        prMutexLock(&d->mutex);
        collect(d);
        if (free.count != 0) {
            block = free.last();
            free.pop();
            prMutexUnlock(&d->mutex);
            break;
        }
        PrGpuFence oldest = 0;
        for (uint32_t i = 0; i < d->held.count; ++i) {
            const D3d12Held& h = d->held.data[i];
            if (h.kind == kind && (oldest == 0 || h.fence < oldest))
                oldest = h.fence;
        }
        prMutexUnlock(&d->mutex);
        if (oldest == 0) {
            d->lost.store(true);
            return tableBase(d, samplers);
        }
        wait(d, oldest);
    }
    blocks.held.push(block);
    blocks.used = count;
    return block;
}

// Writes the raw view of a buffer slot from its offset to the end of the buffer, or a null view where it is unbound.
void writeSlotBufferView(D3d12Device* d, uint32_t id, uint64_t offset, bool storage, D3D12_CPU_DESCRIPTOR_HANDLE to) {
    ID3D12Resource* resource = nullptr;
    UINT64 first = 0;
    UINT elements = 0;
    if (id != 0) {
        const D3d12Resource& r = d->resources[id];
        resource = r.resource;
        first = offset / 4;
        elements = UINT((r.buffer.size - offset) / 4);
    }
    if (storage) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R32_TYPELESS;
        v.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        v.Buffer.FirstElement = first;
        v.Buffer.NumElements = elements;
        v.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        d->device->CreateUnorderedAccessView(resource, nullptr, &v, to);
        return;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_R32_TYPELESS;
    v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Buffer.FirstElement = first;
    v.Buffer.NumElements = elements;
    v.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    d->device->CreateShaderResourceView(resource, &v, to);
}

// Writes the tables of the slots that changed since they were last written.
void writeTables(D3d12Device* d, D3d12Commands* c) {
    if (c->buffersChanged) {
        c->buffersChanged = false;
        uint32_t first = takeTable(d, c, false, kBufferSlots);
        for (uint32_t i = 0; i < kBufferSlots; ++i)
            writeSlotBufferView(d, c->buffers[i], c->bufferOffsets[i], false, resourceDescriptor(d, first + i));
        c->bufferTable = resourceTable(d, first);
    }
    if (c->rwBuffersChanged) {
        c->rwBuffersChanged = false;
        uint32_t first = takeTable(d, c, false, kRwBufferSlots);
        for (uint32_t i = 0; i < kRwBufferSlots; ++i) {
            uint32_t at = kBufferSlots + i;
            writeSlotBufferView(d, c->buffers[at], c->bufferOffsets[at], true, resourceDescriptor(d, first + i));
        }
        c->rwBufferTable = resourceTable(d, first);
    }
    if (c->texturesChanged) {
        c->texturesChanged = false;
        uint32_t first = takeTable(d, c, false, kTextureSlots);
        for (uint32_t i = 0; i < kTextureSlots; ++i) {
            D3D12_CPU_DESCRIPTOR_HANDLE to = resourceDescriptor(d, first + i);
            if (c->textures[i] != 0) {
                const D3d12Resource& r = textureOf(d, c->textures[i]);
                D3D12_SHADER_RESOURCE_VIEW_DESC v = textureViewOf(r);
                d->device->CreateShaderResourceView(r.resource, &v, to);
            } else {
                D3D12_SHADER_RESOURCE_VIEW_DESC v{};
                v.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                v.Texture2D.MipLevels = 1;
                d->device->CreateShaderResourceView(nullptr, &v, to);
            }
        }
        c->textureTable = resourceTable(d, first);
    }
    if (c->samplersChanged) {
        c->samplersChanged = false;
        uint32_t first = takeTable(d, c, true, kTextureSlots);
        for (uint32_t i = 0; i < kTextureSlots; ++i) {
            // An unbound sampler is the one at slot zero, which no sampler takes: points, clamped.
            D3D12_SAMPLER_DESC s{};
            if (c->samplers[i] != 0) {
                s = d->samplers[c->samplers[i]];
            } else {
                s.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
                s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                s.MaxAnisotropy = 1;
                s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
            }
            d->device->CreateSampler(&s, samplerDescriptor(d, first + i));
        }
        c->samplerTable = samplerTable(d, first);
    }
    if (c->rwTexturesChanged) {
        c->rwTexturesChanged = false;
        uint32_t first = takeTable(d, c, false, kRwTextureSlots);
        for (uint32_t i = 0; i < kRwTextureSlots; ++i) {
            D3D12_CPU_DESCRIPTOR_HANDLE to = resourceDescriptor(d, first + i);
            if (c->rwTextures[i] != 0) {
                const D3d12Resource& r = textureOf(d, c->rwTextures[i]);
                D3D12_UNORDERED_ACCESS_VIEW_DESC v = storageViewOf(r);
                d->device->CreateUnorderedAccessView(r.resource, nullptr, &v, to);
            } else {
                D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
                v.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                d->device->CreateUnorderedAccessView(nullptr, nullptr, &v, to);
            }
        }
        c->rwTextureTable = resourceTable(d, first);
    }
}

// Sets the slots on a bind point: the tables that were written.
template <typename SetTable>
void setSlots(const D3d12Commands* c, SetTable setTable) {
    if (c->bufferTable.ptr != 0)
        setTable(D3d12Root_Buffers, c->bufferTable);
    if (c->rwBufferTable.ptr != 0)
        setTable(D3d12Root_RwBuffers, c->rwBufferTable);
    if (c->textureTable.ptr != 0)
        setTable(D3d12Root_Textures, c->textureTable);
    if (c->samplerTable.ptr != 0)
        setTable(D3d12Root_Samplers, c->samplerTable);
    if (c->rwTextureTable.ptr != 0)
        setTable(D3d12Root_RwTextures, c->rwTextureTable);
}

// Sets the root data that the graphics bind point has yet to take, before a draw.
void flushGraphicsRoot(D3d12Device* d, D3d12Commands* c) {
    ID3D12GraphicsCommandList7* list = c->list.list;
    if (c->dirty & D3d12DirtyFlag_GraphicsSlots) {
        writeTables(d, c);
        setSlots(c, [&](UINT at, D3D12_GPU_DESCRIPTOR_HANDLE t) { list->SetGraphicsRootDescriptorTable(at, t); });
        c->dirty &= ~D3d12DirtyFlag_GraphicsSlots;
    }
    if (c->dirty & D3d12DirtyFlag_GraphicsPush) {
        if (c->pushWords != 0)
            list->SetGraphicsRoot32BitConstants(D3d12Root_Push, c->pushWords, c->push, 0);
        c->changed |= PrGpuNativeStateFlag_Push;
    }
    if (c->dirty & D3d12DirtyFlag_GraphicsUniforms)
        list->SetGraphicsRootConstantBufferView(D3d12Root_Uniforms, c->uniforms);
    c->dirty &= ~(D3d12DirtyFlag_GraphicsPush | D3d12DirtyFlag_GraphicsUniforms);
}

// Sets the root data that the compute bind point has yet to take, before a dispatch.
void flushComputeRoot(D3d12Device* d, D3d12Commands* c) {
    ID3D12GraphicsCommandList7* list = c->list.list;
    if (c->dirty & D3d12DirtyFlag_ComputeSlots) {
        writeTables(d, c);
        setSlots(c, [&](UINT at, D3D12_GPU_DESCRIPTOR_HANDLE t) { list->SetComputeRootDescriptorTable(at, t); });
        c->dirty &= ~D3d12DirtyFlag_ComputeSlots;
    }
    if ((c->dirty & D3d12DirtyFlag_ComputePush) && c->pushWords != 0) {
        list->SetComputeRoot32BitConstants(D3d12Root_Push, c->pushWords, c->push, 0);
        c->changed |= PrGpuNativeStateFlag_Push;
    }
    if (c->dirty & D3d12DirtyFlag_ComputeUniforms)
        list->SetComputeRootConstantBufferView(D3d12Root_Uniforms, c->uniforms);
    c->dirty &= ~(D3d12DirtyFlag_ComputePush | D3d12DirtyFlag_ComputeUniforms);
}

// Buffer slots bind the buffer from the offset, at index `at` of the slots' buffers, as a raw view in a table.
void setBufferSlot(PrGpuCommands* commands, uint32_t at, PrGpuBuffer buffer, uint64_t offset) {
    D3d12Commands* c = commandsOf(commands);
    uint64_t from = buffer.id != 0 ? offset : 0;
    if (c->buffers[at] != buffer.id || c->bufferOffsets[at] != from) {
        c->buffers[at] = buffer.id;
        c->bufferOffsets[at] = from;
        if (at < kBufferSlots)
            c->buffersChanged = true;
        else
            c->rwBuffersChanged = true;
    }
    c->dirty |= D3d12DirtyFlag_GraphicsSlots | D3d12DirtyFlag_ComputeSlots;
}

void commandsSetBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    setBufferSlot(commands, slot, buffer, offset);
}

void commandsSetRwBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    setBufferSlot(commands, kBufferSlots + slot, buffer, offset);
}

void commandsSetTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler) {
    D3d12Commands* c = commandsOf(commands);
    if (c->textures[slot] != texture.id) {
        c->textures[slot] = texture.id;
        c->texturesChanged = true;
    }
    if (c->samplers[slot] != sampler.id) {
        c->samplers[slot] = sampler.id;
        c->samplersChanged = true;
    }
    c->dirty |= D3d12DirtyFlag_GraphicsSlots | D3d12DirtyFlag_ComputeSlots;
}

void commandsSetRwTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture) {
    D3d12Commands* c = commandsOf(commands);
    if (c->rwTextures[slot] != texture.id) {
        c->rwTextures[slot] = texture.id;
        c->rwTexturesChanged = true;
    }
    c->dirty |= D3d12DirtyFlag_GraphicsSlots | D3d12DirtyFlag_ComputeSlots;
}

void commandsSetPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Commands* c = commandsOf(commands);
    c->pipeline = pipeline.id;
    const D3d12Pipeline& p = d3d12Of(device)->pipelines[pipeline.id];
    if (D3d12Pass* pass = c->pass) {
        PR_ASSERT(!p.compute);
        c->list.list->SetPipelineState(p.state);
        c->list.list->IASetPrimitiveTopology(p.topology);
        c->changed |= PrGpuNativeStateFlag_Pipeline;
        c->vertexBuffersChanged = true;
    }
}

void commandsDispatch(PrGpuCommands* commands, PrGpuExtent groups) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Commands* c = commandsOf(commands);
    const D3d12Pipeline& p = d3d12Of(device)->pipelines[c->pipeline];
    PR_ASSERT(p.compute);
    c->list.list->SetPipelineState(p.state);
    c->changed |= PrGpuNativeStateFlag_Pipeline;
    flushComputeRoot(d3d12Of(c->device), c);
    c->list.list->Dispatch(groups.width, groups.height, groups.depth);
}

void commandsDispatchIndirect(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Commands* c = commandsOf(commands);
    const D3d12Pipeline& p = d->pipelines[c->pipeline];
    PR_ASSERT(p.compute);
    c->list.list->SetPipelineState(p.state);
    c->changed |= PrGpuNativeStateFlag_Pipeline;
    flushComputeRoot(d3d12Of(c->device), c);
    c->list.list->ExecuteIndirect(d->dispatchSignature, 1, resourceOf(d, buffer.id), offset, nullptr, 0);
}

void commandsCopyBuffer(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset,
        PrGpuBuffer target, uint64_t targetOffset, uint64_t size) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    commandsOf(commands)->list.list->CopyBufferRegion(resourceOf(d, target.id), targetOffset,
        resourceOf(d, source.id), sourceOffset, size);
}

// The location of a subresource of a texture, for a copy.
D3D12_TEXTURE_COPY_LOCATION subresourceLocation(const D3d12Resource& r, uint32_t level, uint32_t layer) {
    D3D12_TEXTURE_COPY_LOCATION l{};
    l.pResource = r.resource;
    l.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    l.SubresourceIndex = subresourceOf(r, level, layer);
    return l;
}

// The location of a texture's texels in a buffer at `offset`, with rows `rowBytes` apart, for a copy of `extent`.
D3D12_TEXTURE_COPY_LOCATION footprintLocation(const D3d12Resource& texture, ID3D12Resource* buffer, uint64_t offset,
        uint32_t rowBytes, PrGpuExtent extent) {
    PrGpuFormatBlock b = prGpuFormatBlock(texture.texture.format);
    D3D12_TEXTURE_COPY_LOCATION l{};
    l.pResource = buffer;
    l.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    l.PlacedFootprint.Offset = offset;
    l.PlacedFootprint.Footprint.Format = copyFormatOf(texture);
    l.PlacedFootprint.Footprint.Width = alignUp(extent.width, uint32_t(b.width));
    l.PlacedFootprint.Footprint.Height = alignUp(extent.height, uint32_t(b.height));
    l.PlacedFootprint.Footprint.Depth = extent.depth;
    l.PlacedFootprint.Footprint.RowPitch = rowBytes;
    return l;
}

// The box of a region within one subresource.
D3D12_BOX boxOf(const PrGpuTextureRegion* region, bool is3d) {
    uint32_t z = is3d ? region->z : 0;
    uint32_t depth = is3d ? region->extent.depth : 1;
    return D3D12_BOX{region->x, region->y, z, region->x + region->extent.width, region->y + region->extent.height, z + depth};
}

void commandsCopyTexture(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    const D3d12Resource& from = textureOf(d, source.id);
    const D3d12Resource& to = textureOf(d, target.id);
    bool is3d = from.texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : sourceRegion->extent.depth;
    D3D12_BOX box = boxOf(sourceRegion, is3d);
    for (uint32_t i = 0; i < images; ++i) {
        D3D12_TEXTURE_COPY_LOCATION s = subresourceLocation(from, sourceRegion->level, sourceRegion->firstLayer + i);
        D3D12_TEXTURE_COPY_LOCATION t = subresourceLocation(to, targetRegion->level, targetRegion->firstLayer + i);
        commandsOf(commands)->list.list->CopyTextureRegion(&t, targetRegion->x, targetRegion->y,
            is3d ? targetRegion->z : 0, &s, &box);
    }
}

void commandsCopyBufferToTexture(PrGpuCommands* commands, PrGpuBuffer source,
        uint64_t sourceOffset, uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target,
        const PrGpuTextureRegion* targetRegion) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    const D3d12Resource& to = textureOf(d, target.id);
    bool is3d = to.texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : targetRegion->extent.depth;
    uint64_t imageBytes = layerBytes != 0 ? layerBytes : uint64_t(rowBytes) * targetRegion->extent.height;
    PrGpuExtent extent{targetRegion->extent.width, targetRegion->extent.height, is3d ? targetRegion->extent.depth : 1};
    for (uint32_t i = 0; i < images; ++i) {
        D3D12_TEXTURE_COPY_LOCATION s = footprintLocation(to, resourceOf(d, source.id), sourceOffset + i * imageBytes,
            rowBytes, extent);
        D3D12_TEXTURE_COPY_LOCATION t = subresourceLocation(to, targetRegion->level, targetRegion->firstLayer + i);
        commandsOf(commands)->list.list->CopyTextureRegion(&t, targetRegion->x, targetRegion->y,
            is3d ? targetRegion->z : 0, &s, nullptr);
    }
}

void commandsCopyTextureToBuffer(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
        uint32_t layerBytes) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    const D3d12Resource& from = textureOf(d, source.id);
    bool is3d = from.texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : sourceRegion->extent.depth;
    uint64_t imageBytes = layerBytes != 0 ? layerBytes : uint64_t(rowBytes) * sourceRegion->extent.height;
    PrGpuExtent extent{sourceRegion->extent.width, sourceRegion->extent.height, is3d ? sourceRegion->extent.depth : 1};
    D3D12_BOX box = boxOf(sourceRegion, is3d);
    for (uint32_t i = 0; i < images; ++i) {
        D3D12_TEXTURE_COPY_LOCATION s = subresourceLocation(from, sourceRegion->level, sourceRegion->firstLayer + i);
        D3D12_TEXTURE_COPY_LOCATION t = footprintLocation(from, resourceOf(d, target.id),
            targetOffset + i * imageBytes, rowBytes, extent);
        commandsOf(commands)->list.list->CopyTextureRegion(&t, 0, 0, 0, &s, &box);
    }
}

void commandsOnDone(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context) {
    commandsOf(commands)->dones.push(D3d12Done{done, context});
}

// PIX reads an event's name as a string of 8-bit characters where its metadata is 1.
void commandsPushGroup(PrGpuCommands* commands, PrStringView name) {
    char text[256];
    size_t size = name.size < sizeof(text) - 1 ? name.size : sizeof(text) - 1;
    prMemCopy(text, name.data, size);
    text[size] = 0;
    commandsOf(commands)->list.list->BeginEvent(1, text, UINT(size + 1));
}

void commandsPopGroup(PrGpuCommands* commands) {
    commandsOf(commands)->list.list->EndEvent();
}

void commandsBufferBarrier(PrGpuCommands* commands, PrGpuBuffer buffer, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    // Only a buffer that shaders write takes unordered accesses.
    const D3d12Resource& r = d3d12Of(device)->resources[buffer.id];
    if (!(r.buffer.usage & PrGpuBufferUsageFlag_Storage)) {
        before &= ~PrGpuAccessFlag_ShaderWrite;
        after &= ~PrGpuAccessFlag_ShaderWrite;
    }
    D3D12_BUFFER_BARRIER b{};
    b.AccessBefore = accessOf(before);
    b.AccessAfter = accessOf(after);
    b.SyncBefore = b.AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS ? D3D12_BARRIER_SYNC_NONE : syncOf(before);
    b.SyncAfter = b.AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS ? D3D12_BARRIER_SYNC_NONE : syncOf(after);
    if (b.SyncBefore == D3D12_BARRIER_SYNC_NONE && b.SyncAfter == D3D12_BARRIER_SYNC_NONE)
        return;
    b.pResource = r.resource;
    b.Offset = 0;
    b.Size = UINT64_MAX;
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_BUFFER;
    group.NumBarriers = 1;
    group.pBufferBarriers = &b;
    commandsOf(commands)->list.list->Barrier(1, &group);
}

void commandsTextureBarrier(PrGpuCommands* commands, PrGpuTexture texture,
        PrGpuSubresources subresources, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    const D3d12Resource& r = textureOf(d3d12Of(device), texture.id);
    textureBarrier(commandsOf(commands)->list.list, r, rangeOf(r, subresources), before, after);
}

void commandsGlobalBarrier(PrGpuCommands* commands, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    globalBarrier(commandsOf(commands)->list.list, before, after);
}

PrGpuFence commandsSubmit(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Commands* c = commandsOf(commands);
    gpuSharedSubmitted(c);
    ID3D12GraphicsCommandList7* list = c->list.list;
    if (c->timestamp != kTimestampPairs) {
        list->EndQuery(d->timestamps, D3D12_QUERY_TYPE_TIMESTAMP, c->timestamp * 2 + 1);
        list->ResolveQueryData(d->timestamps, D3D12_QUERY_TYPE_TIMESTAMP, c->timestamp * 2, 2, d->timestampReadback,
            uint64_t(c->timestamp) * 16);
    }
    if (!c->native)
        list->Close();
    // The functions to call once the work is done, with its time.
    uint32_t doneCount = c->dones.count;
    D3d12Done* dones = nullptr;
    if (doneCount != 0) {
        dones = static_cast<D3d12Done*>(prMemoryAlloc(sizeof(D3d12Done) * doneCount));
        prMemCopy(dones, c->dones.data, sizeof(D3d12Done) * doneCount);
    }
    prMutexLock(&d->mutex);
    submitUploads(d);
    PrGpuFence fence = execute(d, list);
    addSubmission(d, D3d12Submission{fence, dones, doneCount, c->timestamp});
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        if (d->inFlight.data[i].serial == c->serial)
            d->inFlight.data[i].fence = fence;
    }
    for (uint32_t i = 0; i < c->blocks.count; ++i)
        d->held.push(D3d12Held{fence, D3d12HeldKind_StreamBlock, c->blocks.data[i], {}, 0});
    if (c->native)
        release(c->list.list);
    else
        d->held.push(D3d12Held{fence, D3d12HeldKind_List, {}, c->list, 0});
    if (c->timestamp != kTimestampPairs)
        d->held.push(D3d12Held{fence, D3d12HeldKind_Timestamp, {}, {}, c->timestamp});
    for (uint32_t i = 0; i < c->tableBlocks.held.count; ++i)
        d->held.push(D3d12Held{fence, D3d12HeldKind_TableBlock, {}, {}, 0, c->tableBlocks.held.data[i]});
    for (uint32_t i = 0; i < c->tableSamplerBlocks.held.count; ++i)
        d->held.push(D3d12Held{fence, D3d12HeldKind_TableSamplerBlock, {}, {}, 0, c->tableSamplerBlocks.held.data[i]});
    d->attachmentHeaps.push(c->attachments);
    prMutexUnlock(&d->mutex);
    // DXGI presents a frame once the work executed before it on the queue is done.
    for (uint32_t i = 0; i < c->presents.count; ++i) {
        // A sync interval of one waits for a vertical blank. With zero, the newest frame replaces a frame that waits,
        // or presents at once where tearing is allowed.
        const D3d12SwapChain* sc = c->presents.data[i];
        const UINT interval = sc->sync == PrGpuSwapChainSync_Vsync ? 1 : 0;
        const UINT flags = sc->sync == PrGpuSwapChainSync_Immediate ? DXGI_PRESENT_ALLOW_TEARING : 0;
        HRESULT presented = sc->swapChain->Present(interval, flags);
        if (presented == DXGI_ERROR_DEVICE_REMOVED || presented == DXGI_ERROR_DEVICE_RESET)
            d->lost.store(true);
    }
    for (uint32_t i = 0; i < c->scratch.count; ++i)
        prMemoryFree(c->scratch.data[i]);
    c->scratch.reset();
    c->blocks.reset();
    c->presents.reset();
    c->dones.reset();
    c->tableBlocks.held.reset();
    c->tableSamplerBlocks.held.reset();
    prMemoryFree(c);
    return fence;
}

// Executes no command list in place of the recorded work, only the signal of the fence that a submission would take, so
// that what the recording holds is freed as after a submission. The uploads wait for the next submission, and the
// functions that wait for the command buffer are called during the cancel.
void commandsCancel(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Commands* c = commandsOf(commands);
    gpuSharedSubmitted(c);
    PR_ASSERT(c->presents.count == 0 && "a command buffer that presents is submitted");
    if (!c->native)
        c->list.list->Close();
    // The functions learn of the cancel during it.
    for (uint32_t i = 0; i < c->dones.count; ++i)
        c->dones.data[i].done(c->dones.data[i].context, PrGpuOutcome_Cancelled, 0);
    prMutexLock(&d->mutex);
    PrGpuFence fence = ++d->submitted;
    d->queue->Signal(d->fence, fence);
    addSubmission(d, D3d12Submission{fence, nullptr, 0, kTimestampPairs, PrGpuOutcome_Cancelled});
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        if (d->inFlight.data[i].serial == c->serial)
            d->inFlight.data[i].fence = fence;
    }
    for (uint32_t i = 0; i < c->blocks.count; ++i)
        d->held.push(D3d12Held{fence, D3d12HeldKind_StreamBlock, c->blocks.data[i], {}, 0});
    if (c->native)
        release(c->list.list);
    else
        d->held.push(D3d12Held{fence, D3d12HeldKind_List, {}, c->list, 0});
    if (c->timestamp != kTimestampPairs)
        d->held.push(D3d12Held{fence, D3d12HeldKind_Timestamp, {}, {}, c->timestamp});
    for (uint32_t i = 0; i < c->tableBlocks.held.count; ++i)
        d->held.push(D3d12Held{fence, D3d12HeldKind_TableBlock, {}, {}, 0, c->tableBlocks.held.data[i]});
    for (uint32_t i = 0; i < c->tableSamplerBlocks.held.count; ++i)
        d->held.push(D3d12Held{fence, D3d12HeldKind_TableSamplerBlock, {}, {}, 0, c->tableSamplerBlocks.held.data[i]});
    d->attachmentHeaps.push(c->attachments);
    prMutexUnlock(&d->mutex);
    for (uint32_t i = 0; i < c->scratch.count; ++i)
        prMemoryFree(c->scratch.data[i]);
    c->scratch.reset();
    c->blocks.reset();
    c->presents.reset();
    c->dones.reset();
    c->tableBlocks.held.reset();
    c->tableSamplerBlocks.held.reset();
    prMemoryFree(c);
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// The extent of a level of a texture or view.
PrUVec2 levelExtent(const D3d12Resource& r, uint32_t level) {
    uint32_t width = r.texture.extent.width >> level;
    uint32_t height = r.texture.extent.height >> level;
    return PrUVec2{width != 0 ? width : 1, height != 0 ? height : 1};
}

// Writes the render target view of an attachment to `at`.
void writeColorView(D3d12Device* d, const PrGpuAttachment& a, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    const D3d12Resource& r = textureOf(d, a.texture.id);
    uint32_t mip = r.firstLevel + a.level;
    uint32_t slice = r.firstLayer + a.layer;
    D3D12_RENDER_TARGET_VIEW_DESC v{};
    v.Format = formatOf(r.texture.format);
    if (r.texture.kind == PrGpuTextureKind_3d) {
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
        v.Texture3D.MipSlice = mip;
        v.Texture3D.FirstWSlice = a.layer;
        v.Texture3D.WSize = 1;
    } else if (r.texture.samples > 1) {
        if (r.resourceLayers > 1) {
            v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
            v.Texture2DMSArray.FirstArraySlice = slice;
            v.Texture2DMSArray.ArraySize = 1;
        } else {
            v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
        }
    } else if (r.resourceLayers > 1) {
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        v.Texture2DArray.MipSlice = mip;
        v.Texture2DArray.FirstArraySlice = slice;
        v.Texture2DArray.ArraySize = 1;
    } else {
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipSlice = mip;
    }
    d->device->CreateRenderTargetView(r.resource, &v, at);
}

// Writes the depth stencil view of an attachment to `at`.
void writeDepthView(D3d12Device* d, const PrGpuAttachment& a, D3D12_CPU_DESCRIPTOR_HANDLE at) {
    const D3d12Resource& r = textureOf(d, a.texture.id);
    uint32_t mip = r.firstLevel + a.level;
    uint32_t slice = r.firstLayer + a.layer;
    D3D12_DEPTH_STENCIL_VIEW_DESC v{};
    v.Format = formatOf(r.texture.format);
    if (r.texture.samples > 1) {
        if (r.resourceLayers > 1) {
            v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY;
            v.Texture2DMSArray.FirstArraySlice = slice;
            v.Texture2DMSArray.ArraySize = 1;
        } else {
            v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
        }
    } else if (r.resourceLayers > 1) {
        v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        v.Texture2DArray.MipSlice = mip;
        v.Texture2DArray.FirstArraySlice = slice;
        v.Texture2DArray.ArraySize = 1;
    } else {
        v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipSlice = mip;
    }
    d->device->CreateDepthStencilView(r.resource, &v, at);
}

// Sets the viewport and scissor that cover the pass's attachments.
void coverAttachments(D3d12Pass* pass, ID3D12GraphicsCommandList7* list) {
    D3D12_VIEWPORT viewport{0, 0, float(pass->extent.x), float(pass->extent.y), 0, 1};
    list->RSSetViewports(1, &viewport);
    D3D12_RECT scissor{0, 0, LONG(pass->extent.x), LONG(pass->extent.y)};
    list->RSSetScissorRects(1, &scissor);
    pass->scissor = PrIRect{0, 0, int32_t(pass->extent.x), int32_t(pass->extent.y)};
    commandsOf(pass->commands)->changed |= PrGpuNativeStateFlag_Viewport | PrGpuNativeStateFlag_Scissor;
}

PrGpuPass* passBegin(PrGpuCommands* commands, const PrGpuPassDesc* desc) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Commands* c = commandsOf(commands);
    gpuSharedPassBegan(c);
    ID3D12GraphicsCommandList7* list = c->list.list;
    D3d12Pass* pass = allocZeroed<D3d12Pass>();
    static_cast<PrGpuPass&>(*pass) = kPassFunctions;
    pass->commands = c;
    if (desc->native != nullptr) {
        // The application may have bound another root signature since the command buffer began.
        pass->native = true;
        pass->formats = desc->nativeFormats;
        pass->extent = desc->nativeExtent;
        pass->scissor = PrIRect{0, 0, int32_t(pass->extent.x), int32_t(pass->extent.y)};
        list->SetGraphicsRootSignature(d->rootSignature);
        c->dirty |= D3d12DirtyFlag_GraphicsPush | D3d12DirtyFlag_GraphicsUniforms | D3d12DirtyFlag_GraphicsSlots;
        c->changed |= PrGpuNativeStateFlag_Bindings;
    } else {
        pass->formats.samples = 1;
        pass->formats.viewCount = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE colors[kPrGpuMaxColorAttachments]{};
        D3D12_CPU_DESCRIPTOR_HANDLE first = c->attachments.color->GetCPUDescriptorHandleForHeapStart();
        for (uint8_t i = 0; i < desc->colorCount; ++i) {
            const PrGpuAttachment& a = desc->color[i];
            const D3d12Resource& t = textureOf(d, a.texture.id);
            colors[i] = first;
            colors[i].ptr += size_t(i) * d->colorIncrement;
            writeColorView(d, a, colors[i]);
            pass->color[i] = a;
            pass->formats.color[pass->formats.colorCount++] = t.texture.format;
            pass->formats.samples = t.texture.samples;
            pass->extent = levelExtent(t, a.level);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE depth = c->attachments.depth->GetCPUDescriptorHandleForHeapStart();
        bool hasDepth = desc->depthStencil.texture.id != 0;
        if (hasDepth) {
            const PrGpuAttachment& a = desc->depthStencil;
            const D3d12Resource& t = textureOf(d, a.texture.id);
            writeDepthView(d, a, depth);
            pass->depthStencil = a;
            pass->formats.depthStencil = t.texture.format;
            pass->formats.samples = t.texture.samples;
            if (desc->colorCount == 0)
                pass->extent = levelExtent(t, a.level);
        }
        list->OMSetRenderTargets(desc->colorCount, colors, FALSE, hasDepth ? &depth : nullptr);
        for (uint8_t i = 0; i < desc->colorCount; ++i) {
            if (desc->color[i].load == PrGpuLoad_Clear) {
                const PrColor& clear = desc->clearColor[i];
                const float rgba[4] = {clear.r, clear.g, clear.b, clear.a};
                list->ClearRenderTargetView(colors[i], rgba, 0, nullptr);
            }
        }
        if (hasDepth) {
            D3D12_CLEAR_FLAGS clears{};
            if (desc->depthStencil.load == PrGpuLoad_Clear)
                clears |= D3D12_CLEAR_FLAG_DEPTH;
            if (pass->formats.depthStencil == PrGpuFormat_D32FS8 && desc->stencilLoad == PrGpuLoad_Clear)
                clears |= D3D12_CLEAR_FLAG_STENCIL;
            if (clears != 0)
                list->ClearDepthStencilView(depth, clears, desc->clearDepth, desc->clearStencil, 0, nullptr);
        }
        coverAttachments(pass, list);
        pass->named = desc->name.size != 0;
        if (pass->named)
            commandsPushGroup(commands, desc->name);
    }
    c->pass = pass;
    c->pipeline = 0;
    prMemZero(c->vertexBuffers, sizeof(c->vertexBuffers));
    c->vertexBuffersChanged = false;
    return pass;
}

// Resolves the samples of a color attachment into its resolve target, both of which are in the render target layout
// before and after.
void resolve(D3d12Device* d, ID3D12GraphicsCommandList7* list, const PrGpuAttachment& a) {
    const D3d12Resource& from = textureOf(d, a.texture.id);
    const D3d12Resource& to = textureOf(d, a.resolve.id);
    D3D12_BARRIER_SUBRESOURCE_RANGE fromRange = rangeOf(from, PrGpuSubresources{a.level, 1, a.layer, 1});
    D3D12_BARRIER_SUBRESOURCE_RANGE toRange = rangeOf(to, PrGpuSubresources{a.level, 1, a.layer, 1});
    D3D12_TEXTURE_BARRIER b[2]{};
    for (int i = 0; i < 2; ++i) {
        b[i].SyncBefore = D3D12_BARRIER_SYNC_RENDER_TARGET;
        b[i].SyncAfter = D3D12_BARRIER_SYNC_RESOLVE;
        b[i].AccessBefore = D3D12_BARRIER_ACCESS_RENDER_TARGET;
        b[i].LayoutBefore = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    }
    b[0].AccessAfter = D3D12_BARRIER_ACCESS_RESOLVE_SOURCE;
    b[0].LayoutAfter = D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE;
    b[0].pResource = from.resource;
    b[0].Subresources = fromRange;
    b[1].AccessAfter = D3D12_BARRIER_ACCESS_RESOLVE_DEST;
    b[1].LayoutAfter = D3D12_BARRIER_LAYOUT_RESOLVE_DEST;
    b[1].pResource = to.resource;
    b[1].Subresources = toRange;
    D3D12_BARRIER_GROUP group{};
    group.Type = D3D12_BARRIER_TYPE_TEXTURE;
    group.NumBarriers = 2;
    group.pTextureBarriers = b;
    list->Barrier(1, &group);
    list->ResolveSubresource(to.resource, subresourceOf(to, a.level, a.layer), from.resource,
        subresourceOf(from, a.level, a.layer), formatOf(from.texture.format));
    for (int i = 0; i < 2; ++i) {
        b[i].SyncBefore = D3D12_BARRIER_SYNC_RESOLVE;
        b[i].SyncAfter = D3D12_BARRIER_SYNC_RENDER_TARGET;
        b[i].AccessBefore = b[i].AccessAfter;
        b[i].LayoutBefore = b[i].LayoutAfter;
        b[i].AccessAfter = D3D12_BARRIER_ACCESS_RENDER_TARGET;
        b[i].LayoutAfter = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    }
    list->Barrier(1, &group);
}

void passEnd(PrGpuPass* handle) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    D3d12Commands* c = commandsOf(pass->commands);
    gpuSharedPassEnded(c);
    c->pass = nullptr;
    if (!pass->native) {
        for (uint8_t i = 0; i < pass->formats.colorCount; ++i) {
            if (pass->color[i].store == PrGpuStore_Resolve || pass->color[i].store == PrGpuStore_ResolveKeep)
                resolve(d, c->list.list, pass->color[i]);
        }
        if (pass->named)
            commandsPopGroup(c);
    }
    prMemoryFree(pass);
}

// Hands the pass's command list to a native draw, then binds the device's heaps and root signature again, covers a pass
// of the device's own with the viewport and the scissor, and leaves the pass's pipeline and root data unset. An
// application's pass reports every state as changed, since the native draw may have changed any of it.
void passNativeDraw(PrGpuPass* handle, PrGpuNativeKind, PrGpuNativeDrawFn draw, void* PR_NULLABLE context) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    D3d12Commands* c = commandsOf(pass->commands);
    PrGpuD3d12NativePass native{.commandList = c->list.list};
    draw(context, &native);
    bindRoot(d, c);
    if (!pass->native)
        coverAttachments(pass, c->list.list);
    c->pipeline = 0;
    prMemZero(c->buffers, sizeof(c->buffers));
    prMemZero(c->bufferOffsets, sizeof(c->bufferOffsets));
    prMemZero(c->textures, sizeof(c->textures));
    prMemZero(c->samplers, sizeof(c->samplers));
    prMemZero(c->rwTextures, sizeof(c->rwTextures));
    c->buffersChanged = c->rwBuffersChanged = false;
    c->texturesChanged = c->samplersChanged = c->rwTexturesChanged = false;
    c->bufferTable = c->rwBufferTable = D3D12_GPU_DESCRIPTOR_HANDLE{};
    c->textureTable = c->samplerTable = c->rwTextureTable = D3D12_GPU_DESCRIPTOR_HANDLE{};
    prMemZero(c->vertexBuffers, sizeof(c->vertexBuffers));
    c->vertexBuffersChanged = false;
    c->changed |= PrGpuNativeStateFlags(~0u);
}

// A texture's native object is its ID3D12Resource, which a view shares with its texture.
bool textureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeKind, void* out) {
    *static_cast<void**>(out) = textureOf(d3d12Of(device), texture.id).resource;
    return true;
}

PrGpuNativeStateFlags nativeStateSync(PrGpuCommands* commands) {
    D3d12Commands* c = commandsOf(commands);
    PrGpuNativeStateFlags changed = c->changed;
    c->changed = 0;
    return changed;
}

void passSetViewport(PrGpuPass* handle, PrRect viewport, float minDepth, float maxDepth) {
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    D3D12_VIEWPORT v{
        viewport.left, viewport.top, viewport.right - viewport.left, viewport.bottom - viewport.top,
        minDepth, maxDepth,
    };
    commandsOf(pass->commands)->list.list->RSSetViewports(1, &v);
    commandsOf(pass->commands)->changed |= PrGpuNativeStateFlag_Viewport;
}

void passSetScissor(PrGpuPass* handle, PrIRect scissor) {
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    int32_t left = scissor.left > 0 ? scissor.left : 0;
    int32_t top = scissor.top > 0 ? scissor.top : 0;
    int32_t right = scissor.right < int32_t(pass->extent.x) ? scissor.right : int32_t(pass->extent.x);
    int32_t bottom = scissor.bottom < int32_t(pass->extent.y) ? scissor.bottom : int32_t(pass->extent.y);
    if (right < left)
        right = left;
    if (bottom < top)
        bottom = top;
    pass->scissor = PrIRect{left, top, right, bottom};
    D3D12_RECT r{left, top, right, bottom};
    commandsOf(pass->commands)->list.list->RSSetScissorRects(1, &r);
    commandsOf(pass->commands)->changed |= PrGpuNativeStateFlag_Scissor;
}

void passSetBlendConstant(PrGpuPass* handle, PrColor constant) {
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    const float rgba[4] = {constant.r, constant.g, constant.b, constant.a};
    commandsOf(pass->commands)->list.list->OMSetBlendFactor(rgba);
    commandsOf(pass->commands)->changed |= PrGpuNativeStateFlag_BlendConstant;
}

void passSetStencilReference(PrGpuPass* handle, uint8_t reference) {
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    commandsOf(pass->commands)->list.list->OMSetStencilRef(reference);
    commandsOf(pass->commands)->changed |= PrGpuNativeStateFlag_StencilReference;
}

void passSetIndexBuffer(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, bool wide) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Device* d = d3d12Of(device);
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    const D3d12Resource& r = d->resources[buffer.id];
    D3D12_INDEX_BUFFER_VIEW view{
        r.address + offset, UINT(alignUp(r.buffer.size, 16) - offset),
        wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT,
    };
    commandsOf(pass->commands)->list.list->IASetIndexBuffer(&view);
    commandsOf(pass->commands)->changed |= PrGpuNativeStateFlag_IndexBuffer;
}

void passSetVertexBuffer(PrGpuPass* handle, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    const D3d12Resource& r = d3d12Of(device)->resources[buffer.id];
    D3d12Commands* c = commandsOf(static_cast<D3d12Pass*>(handle)->commands);
    c->vertexBuffers[slot] = D3D12_VERTEX_BUFFER_VIEW{r.address + offset, UINT(r.buffer.size - offset), 0};
    c->vertexBuffersChanged = true;
}

// Prepares a draw: its root data, and the vertex buffers that its pipeline reads, with the pipeline's strides.
const D3d12Pipeline& prepareDraw(D3d12Device* d, D3d12Pass* pass) {
    D3d12Commands* c = commandsOf(pass->commands);
    flushGraphicsRoot(d, c);
    const D3d12Pipeline& p = d->pipelines[c->pipeline];
    if (c->vertexBuffersChanged && p.vertexBufferCount != 0) {
        for (uint32_t i = 0; i < p.vertexBufferCount; ++i)
            c->vertexBuffers[i].StrideInBytes = p.vertexStrides[i];
        c->list.list->IASetVertexBuffers(0, p.vertexBufferCount, c->vertexBuffers);
        c->vertexBuffersChanged = false;
        c->changed |= PrGpuNativeStateFlag_VertexBuffers;
    }
    return p;
}

void passDraw(PrGpuPass* handle, uint32_t vertexCount, uint32_t instanceCount,
        uint32_t firstVertex, uint32_t firstInstance) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    prepareDraw(d3d12Of(device), pass);
    commandsOf(pass->commands)->list.list->DrawInstanced(vertexCount, instanceCount, firstVertex, firstInstance);
}

void passDrawIndexed(PrGpuPass* handle, uint32_t indexCount, uint32_t instanceCount,
        uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Pass* pass = static_cast<D3d12Pass*>(handle);
    prepareDraw(d3d12Of(device), pass);
    commandsOf(pass->commands)->list.list->DrawIndexedInstanced(indexCount, instanceCount, firstIndex, vertexOffset,
        firstInstance);
}

// Records indirect draws through `signature`, which reads arguments of `argumentBytes`: all at once if they are packed,
// and one at a time otherwise.
void drawIndirect(D3d12Device* d, D3d12Pass* pass, ID3D12CommandSignature* signature, uint32_t argumentBytes,
        PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    prepareDraw(d, pass);
    ID3D12GraphicsCommandList7* list = commandsOf(pass->commands)->list.list;
    ID3D12Resource* arguments = resourceOf(d, buffer.id);
    if (stride == argumentBytes || count == 1) {
        list->ExecuteIndirect(signature, count, arguments, offset, nullptr, 0);
        return;
    }
    for (uint32_t i = 0; i < count; ++i)
        list->ExecuteIndirect(signature, 1, arguments, offset + uint64_t(i) * stride, nullptr, 0);
}

void passDrawIndirect(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Device* d = d3d12Of(device);
    drawIndirect(d, static_cast<D3d12Pass*>(handle), d->drawSignature, sizeof(PrGpuDrawIndirect), buffer, offset, count, stride);
}

void passDrawIndexedIndirect(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    D3d12Device* d = d3d12Of(device);
    drawIndirect(d, static_cast<D3d12Pass*>(handle), d->drawIndexedSignature, sizeof(PrGpuDrawIndexedIndirect),
        buffer, offset, count, stride);
}

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

// Takes the swap chain's buffers from DXGI into resource slots. Returns false if the device has no slot for one.
bool takeBuffers(D3d12Device* d, D3d12SwapChain* sc) {
    bool taken = true;
    for (uint32_t i = 0; i < kSwapChainBuffers; ++i) {
        ID3D12Resource* buffer = nullptr;
        sc->buffers[i] = 0;
        if (FAILED(sc->swapChain->GetBuffer(i, IID_PPV_ARGS(&buffer)))) {
            taken = false;
            continue;
        }
        PrGpuTextureDesc desc = prGpuTextureDesc2d(sc->info.format, sc->capacity,
            PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
        sc->buffers[i] = addTexture(d, buffer, desc, sc->format, 1, 1, 0, 0);
        if (sc->buffers[i] == 0) {
            buffer->Release();
            taken = false;
        }
    }
    return taken;
}

// Frees the slots of the swap chain's buffers, whose work is done, and the references that they hold.
void releaseBuffers(D3d12Device* d, D3d12SwapChain* sc) {
    prMutexLock(&d->mutex);
    for (uint32_t& slot : sc->buffers) {
        if (slot != 0)
            freeResource(d, slot);
        slot = 0;
    }
    prMutexUnlock(&d->mutex);
    sc->current = PrGpuTexture{};
}

// Returns true if the system presents frames that tear (DXGI_FEATURE_PRESENT_ALLOW_TEARING).
bool tearingAllowed(IDXGIFactory6* factory) {
    BOOL allowed = FALSE;
    return SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof(allowed))) && allowed;
}

// Returns the flags of a swap chain that presents in `sync`, which its buffers keep as they are resized.
UINT swapChainFlagsOf(PrGpuSwapChainSync sync) {
    return DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
        (sync == PrGpuSwapChainSync_Immediate ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
}

// Returns true if the display that shows most of the window is in HDR mode, in which DXGI composes in HDR10.
bool displayTakesHdr10(IDXGIFactory6* factory, HWND window) {
    HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    bool hdr10 = false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; !hdr10 && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        IDXGIOutput* output = nullptr;
        for (UINT k = 0; !hdr10 && adapter->EnumOutputs(k, &output) != DXGI_ERROR_NOT_FOUND; ++k) {
            IDXGIOutput6* output6 = nullptr;
            DXGI_OUTPUT_DESC1 desc{};
            if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output6))) && SUCCEEDED(output6->GetDesc1(&desc)))
                hdr10 = desc.Monitor == monitor && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            release(output6);
            release(output);
        }
        release(adapter);
    }
    return hdr10;
}

// Returns true if the swap chain presents its buffers in the color space.
bool presents(IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE space) {
    UINT support = 0;
    return SUCCEEDED(swapChain->CheckColorSpaceSupport(space, &support)) &&
        (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0;
}

// Returns the format and the color space that a swap chain's intent wants for the window's display. HDR and wide gamut
// present HDR10 to a display in HDR mode, which then shows it without conversion, or linear scRGB there where the swap
// chain cannot present HDR10. Elsewhere Windows composes in sRGB, and they present 8-bit sRGB as SDR does, since
// nothing more would show. DXGI presents half floats only in linear scRGB.
PrGpuSwapChainInfo infoFor(D3d12SwapChain* sc) {
    const PrGpuSwapChainInfo kSdr{PrGpuFormat_Bgra8, PrColorSpace_Srgb};
    if (!sc->hdr || !displayTakesHdr10(sc->displays, sc->window))
        return kSdr;
    if (presents(sc->swapChain, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020))
        return PrGpuSwapChainInfo{PrGpuFormat_Rgb10A2, PrColorSpace_Rec2100Pq};
    return PrGpuSwapChainInfo{PrGpuFormat_Rgba16F, PrColorSpace_SrgbLinear};
}

// Makes the swap chain's buffers `info`'s format at `width` by `height`, and presents them in its color space. Every
// reference to the buffers is released first, as resizing them needs. Returns false if DXGI refuses the format.
bool takeInfo(D3d12SwapChain* sc, PrGpuSwapChainInfo info, UINT width, UINT height) {
    DXGI_FORMAT format = formatOf(info.format);
    if (FAILED(sc->swapChain->ResizeBuffers(kSwapChainBuffers, width, height, format, swapChainFlagsOf(sc->sync))))
        return false;
    DXGI_COLOR_SPACE_TYPE space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (info.space == PrColorSpace_Rec2100Pq)
        space = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    else if (info.space == PrColorSpace_SrgbLinear)
        space = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    sc->swapChain->SetColorSpace1(space);
    sc->format = format;
    sc->info = info;
    return true;
}

// Returns what an HDR swap chain wants now, if the window moved to another display or the displays' modes changed since
// it chose, as when HDR is turned on or off; or else what it has.
PrGpuSwapChainInfo infoNow(D3d12SwapChain* sc) {
    if (!sc->hdr)
        return sc->info;
    HMONITOR monitor = MonitorFromWindow(sc->window, MONITOR_DEFAULTTONEAREST);
    bool current = sc->displays->IsCurrent();
    if (monitor == sc->monitor && current)
        return sc->info;
    if (!current) {
        IDXGIFactory6* displays = nullptr;
        if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&displays)))) {
            release(sc->displays);
            sc->displays = displays;
        }
    }
    sc->monitor = monitor;
    return infoFor(sc);
}

// The extent of the monitor that shows most of the window, in pixels.
PrUVec2 monitorExtent(HWND window) {
    MONITORINFO info{};
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info))
        return PrUVec2{};
    return PrUVec2{
        uint32_t(info.rcMonitor.right - info.rcMonitor.left),
        uint32_t(info.rcMonitor.bottom - info.rcMonitor.top),
    };
}

PrStatus swapChainCreate(PrGpuDevice* device, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out) {
    D3d12Device* d = d3d12Of(device);
    if (surface->kind != PrSurfaceKind_Hwnd || d->factory == nullptr)
        return PrStatus_NotSupported;
    HWND window = static_cast<HWND>(surface->handle);
    // The swap chain begins in 8-bit sRGB, and takes the format that its intent wants for the window's display below.
    const PrGpuSwapChainInfo info{PrGpuFormat_Bgra8, PrColorSpace_Srgb};
    RECT client{};
    GetClientRect(window, &client);
    DXGI_SWAP_CHAIN_DESC1 s{};
    s.Width = client.right > client.left ? UINT(client.right - client.left) : 8;
    s.Height = client.bottom > client.top ? UINT(client.bottom - client.top) : 8;
    s.Format = formatOf(info.format);
    s.SampleDesc.Count = 1;
    // The buffers are readable, so that a frame can be copied or read back.
    s.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
    s.BufferCount = kSwapChainBuffers;
    s.Scaling = desc->anchor == PrGpuSwapChainAnchor_Stretch ? DXGI_SCALING_STRETCH : DXGI_SCALING_NONE;
    s.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    s.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    bool transparent = (desc->flags & PrGpuSwapChainFlag_Transparent) != 0;
    // A frame that tears needs the system's support, and a swap chain of its own window rather than one that a
    // composition shows. Without them, the newest frame replaces a frame that waits instead.
    PrGpuSwapChainSync sync = desc->sync;
    if (sync == PrGpuSwapChainSync_Immediate && (transparent || !tearingAllowed(d->factory)))
        sync = PrGpuSwapChainSync_Latest;
    s.Flags = swapChainFlagsOf(sync);
    IDXGISwapChain1* chain1 = nullptr;
    if (transparent) {
        // A swap chain for composition takes only stretched scaling, and its visual shows the buffers unscaled.
        s.Scaling = DXGI_SCALING_STRETCH;
        s.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        if (FAILED(d->factory->CreateSwapChainForComposition(d->queue, &s, nullptr, &chain1)))
            return PrStatus_NotSupported;
    } else {
        if (FAILED(d->factory->CreateSwapChainForHwnd(d->queue, window, &s, nullptr, nullptr, &chain1)))
            return PrStatus_NotSupported;
        d->factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    }
    IDXGISwapChain3* native = nullptr;
    chain1->QueryInterface(IID_PPV_ARGS(&native));
    chain1->Release();
    if (native == nullptr)
        return PrStatus_NotSupported;
    native->SetMaximumFrameLatency(2);
    D3d12SwapChain* sc = allocZeroed<D3d12SwapChain>();
    static_cast<PrGpuSwapChain&>(*sc) = kSwapChainFunctions;
    sc->device = device;
    sc->info = info;
    sc->sync = sync;
    sc->swapChain = native;
    sc->window = window;
    sc->hdr = desc->intent != PrGpuSwapChainIntent_Sdr;
    d->factory->AddRef();
    sc->displays = d->factory;
    if (transparent && !compose(sc)) {
        releaseSwapChainObjects(sc);
        prMemoryFree(sc);
        return PrStatus_NotSupported;
    }
    if (sc->hdr) {
        sc->monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        PrGpuSwapChainInfo chosen = infoFor(sc);
        if ((chosen.format != info.format || chosen.space != info.space) && !takeInfo(sc, chosen, s.Width, s.Height)) {
            releaseSwapChainObjects(sc);
            prMemoryFree(sc);
            return PrStatus_NotSupported;
        }
    }
    sc->stretch = desc->anchor == PrGpuSwapChainAnchor_Stretch;
    sc->waitable = native->GetFrameLatencyWaitableObject();
    sc->format = s.Format;
    sc->capacity = PrUVec2{s.Width, s.Height};
    if (!takeBuffers(d, sc)) {
        releaseBuffers(d, sc);
        releaseSwapChainObjects(sc);
        prMemoryFree(sc);
        return PrStatus_Limit;
    }
    *out = sc;
    return PrStatus_Ok;
}

void swapChainDestroy(PrGpuSwapChain* handle) {
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(handle)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12SwapChain* sc = static_cast<D3d12SwapChain*>(handle);
    // DXGI lets a window have one swap chain at a time, so the swap chain is gone before this returns, and the window
    // can take another.
    waitIdle(device);
    releaseBuffers(d, sc);
    releaseSwapChainObjects(sc);
    prMemoryFree(sc);
}

// The waitable object counts the frames that the swap chain can take, and each wait takes one, so a frame waits once.
void swapChainWait(PrGpuSwapChain* handle) {
    D3d12SwapChain* sc = static_cast<D3d12SwapChain*>(handle);
    if (sc->waited)
        return;
    if (sc->waitable != nullptr)
        WaitForSingleObjectEx(sc->waitable, 1000, TRUE);
    sc->waited = true;
}

PrStatus swapChainAcquire(PrGpuSwapChain* handle, PrUVec2 extent, PrGpuSwapChainFrame* out) {
    if (gpuSharedSwapChainAcquireCapture(static_cast<GpuSharedSwapChain*>(handle), extent, &out->color))
        return PrStatus_Ok;
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(handle)->device;
    D3d12Device* d = d3d12Of(device);
    D3d12SwapChain* sc = static_cast<D3d12SwapChain*>(handle);
    swapChainWait(sc);
    sc->waited = false;
    // Stretched buffers are the frame's extent. Anchored buffers grow, to the extent of the window's monitor at least,
    // so that a window dragged larger resizes them once.
    PrUVec2 capacity = extent;
    if (!sc->stretch) {
        capacity = sc->capacity;
        if (extent.x > capacity.x || extent.y > capacity.y) {
            capacity = monitorExtent(sc->window);
            capacity.x = capacity.x > extent.x ? capacity.x : extent.x;
            capacity.y = capacity.y > extent.y ? capacity.y : extent.y;
        }
    }
    // The format follows the window's display, and changes as the buffers' extent does.
    PrGpuSwapChainInfo info = infoNow(sc);
    bool reformat = info.format != sc->info.format || info.space != sc->info.space;
    if (capacity.x != sc->capacity.x || capacity.y != sc->capacity.y || sc->buffers[0] == 0 || reformat) {
        // Resizing the buffers needs every reference to them released, and the work that uses them done.
        waitIdle(device);
        releaseBuffers(d, sc);
        bool resized = takeInfo(sc, reformat ? info : sc->info, capacity.x, capacity.y);
        if (resized)
            sc->capacity = capacity;
        bool taken = takeBuffers(d, sc);
        if (!resized || !taken)
            return PrStatus_InvalidState;
    }
    uint32_t slot = sc->buffers[sc->swapChain->GetCurrentBackBufferIndex()];
    d->resources[slot].texture.extent = PrGpuExtent{extent.x, extent.y, 1};
    sc->current = PrGpuTexture{slot};
    out->color = sc->current;
    return PrStatus_Ok;
}

void swapChainPresent(PrGpuSwapChain* handle, PrGpuCommands* commands) {
    if (gpuSharedSwapChainPresentCapture(static_cast<GpuSharedSwapChain*>(handle), commands))
        return;
    D3d12SwapChain* sc = static_cast<D3d12SwapChain*>(handle);
    if (sc->current.id == 0)
        return;
    commandsOf(commands)->presents.push(sc);
    sc->current = PrGpuTexture{};
}

// ---------------------------------------------------------------------------------------------------------------------
// Creation

// Writes the debug layer's errors and warnings to the standard error, except the warning for a clear of a texture made
// without an optimized clear value, which no texture has.
void CALLBACK reportMessage(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
        LPCSTR description, void*) {
    if (severity <= D3D12_MESSAGE_SEVERITY_WARNING && id != D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE &&
            id != D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE)
        fprintf(stderr, "d3d12: %s\n", description);
}

// Returns true if a device has what the backend needs: shader model 6.6's descriptor heaps, which resource binding tier
// 3 indexes without bounds, and enhanced barriers.
bool hasFeatures(ID3D12Device* device) {
    D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_6};
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
    return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) &&
        model.HighestShaderModel >= D3D_SHADER_MODEL_6_6 &&
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) &&
        options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3 &&
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options12, sizeof(options12))) &&
        options12.EnhancedBarriersSupported;
}

// Creates a device on the first adapter, in order of performance, that has what the backend needs, or returns null.
ID3D12Device10* PR_NULLABLE createDevice(IDXGIFactory6* factory) {
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
            IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        ID3D12Device10* device = nullptr;
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
                SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))) &&
                !hasFeatures(device)) {
            device->Release();
            device = nullptr;
        }
        adapter->Release();
        if (device != nullptr)
            return device;
    }
    return nullptr;
}

// Creates the root signature that every pipeline shares, which pr/gpu.slang's registers name.
ID3D12RootSignature* PR_NULLABLE createRootSignature(ID3D12Device* device) {
    D3D12_ROOT_PARAMETER1 parameters[D3d12Root_Count]{};
    parameters[D3d12Root_Push].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[D3d12Root_Push].Constants = D3D12_ROOT_CONSTANTS{0, 0, kPrGpuMaxPushBytes / 4};
    parameters[D3d12Root_Uniforms].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[D3d12Root_Uniforms].Descriptor = D3D12_ROOT_DESCRIPTOR1{1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
    // A table's unbound entries are null views, and its views' data may change while the table is set: a slot's buffer
    // may be written by the work before it, and an RwBuffer by the shader that reads it.
    const D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
        D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    const D3D12_DESCRIPTOR_RANGE1 ranges[5] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kBufferSlots, 0, 1, kVolatile, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kRwBufferSlots, 0, 1, kVolatile, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kTextureSlots, 0, 2, kVolatile, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kTextureSlots, 0, 2, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kRwTextureSlots, 0, 2, kVolatile, 0},
    };
    for (uint32_t i = 0; i < 5; ++i) {
        D3D12_ROOT_PARAMETER1& p = parameters[D3d12Root_Buffers + i];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p.DescriptorTable = D3D12_ROOT_DESCRIPTOR_TABLE1{1, &ranges[i]};
    }
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = D3d12Root_Count;
    desc.Desc_1_1.pParameters = parameters;
    desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    ID3DBlob* error = nullptr;
    ID3D12RootSignature* signature = nullptr;
    if (SUCCEEDED(D3D12SerializeVersionedRootSignature(&desc, &blob, &error)))
        device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&signature));
    release(blob);
    release(error);
    return signature;
}

// Creates the signature of indirect draws or dispatches that read arguments of one kind.
ID3D12CommandSignature* PR_NULLABLE createSignature(ID3D12Device* device, D3D12_INDIRECT_ARGUMENT_TYPE type, uint32_t bytes) {
    D3D12_INDIRECT_ARGUMENT_DESC argument{};
    argument.Type = type;
    D3D12_COMMAND_SIGNATURE_DESC desc{bytes, 1, &argument, 0};
    ID3D12CommandSignature* signature = nullptr;
    device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&signature));
    return signature;
}

// Creates what the device holds beside its device and queue: its heaps, signatures, timestamps and fence. Returns false
// if the device cannot make one of them.
bool createObjects(D3d12Device* d) {
    ID3D12Device10* device = d->device;
    D3D12_DESCRIPTOR_HEAP_DESC resources{
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, tableBase(d, false) + kTableDescriptors,
        D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0,
    };
    D3D12_DESCRIPTOR_HEAP_DESC samplers{
        D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, tableBase(d, true) + kTableSamplers,
        D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0,
    };
    if (FAILED(device->CreateDescriptorHeap(&resources, IID_PPV_ARGS(&d->resourceHeap))) ||
            FAILED(device->CreateDescriptorHeap(&samplers, IID_PPV_ARGS(&d->samplerHeap))) ||
            FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&d->fence))))
        return false;
    for (uint32_t i = 0; i < kTableDescriptors; i += kTableBlock)
        d->freeTableBlocks.push(tableBase(d, false) + i);
    for (uint32_t i = 0; i < kTableSamplers; i += kTableSamplerBlock)
        d->freeTableSamplerBlocks.push(tableBase(d, true) + i);
    d->resourceIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d->samplerIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    d->colorIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    d->rootSignature = createRootSignature(device);
    d->drawSignature = createSignature(device, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(PrGpuDrawIndirect));
    d->drawIndexedSignature = createSignature(device, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED,
        sizeof(PrGpuDrawIndexedIndirect));
    d->dispatchSignature = createSignature(device, D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH,
        sizeof(PrGpuDispatchIndirect));
    d->zeros = createBuffer(d, kZeroUniformBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_NONE);
    if (d->rootSignature == nullptr || d->drawSignature == nullptr || d->drawIndexedSignature == nullptr ||
            d->dispatchSignature == nullptr || d->zeros == nullptr)
        return false;
    // The timestamps that each timed command buffer writes, at its start and its end, and the memory that they resolve
    // into.
    UINT64 frequency = 0;
    if (SUCCEEDED(d->queue->GetTimestampFrequency(&frequency)))
        d->ticksPerSecond = double(frequency);
    D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kTimestampPairs * 2, 0};
    if (SUCCEEDED(device->CreateQueryHeap(&queries, IID_PPV_ARGS(&d->timestamps)))) {
        d->timestampReadback = createBuffer(d, uint64_t(kTimestampPairs) * 16, D3D12_HEAP_TYPE_READBACK,
            D3D12_RESOURCE_FLAG_NONE);
        void* mapped = nullptr;
        if (d->timestampReadback != nullptr && SUCCEEDED(d->timestampReadback->Map(0, nullptr, &mapped))) {
            d->timestampTicks = static_cast<const uint64_t*>(mapped);
            for (uint32_t i = kTimestampPairs; i-- > 0;)
                d->freeTimestamps.push(i);
        }
    }
    return true;
}

// Names the device for its info, from its adapter's name.
void nameAdapter(D3d12Device* d) {
    LUID luid = d->device->GetAdapterLuid();
    IDXGIAdapter1* adapter = nullptr;
    DXGI_ADAPTER_DESC1 desc{};
    if (d->factory != nullptr && SUCCEEDED(d->factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))))
        adapter->GetDesc1(&desc);
    release(adapter);
    uint32_t units = uint32_t(lstrlenW(desc.Description));
    uint32_t capacity = uint32_t(sizeof(d->adapter) - 1);
    uint32_t size = prWindowsNarrow(desc.Description, units, d->adapter, capacity);
    if (size == 0 || size > capacity)
        prMemCopy(d->adapter, "Direct3D 12", sizeof("Direct3D 12"));
    else
        d->adapter[size] = 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Acceleration structures (pr/gpu_ray.h), on DXR 1.1's inline ray tracing
//
// A structure is a committed buffer in the layout of acceleration structures, and its slot holds the shader resource
// view of a raytracing acceleration structure at the buffer's address, which shader model 6.6 reads from the heap. A
// build takes a scratch buffer of its own, and a top-level build an upload buffer of D3D12's instance descriptions,
// which are retired at once, so the device frees them once the command buffer is done.

// Returns the inputs of a build of a structure from `triangles` or `instanceCount` instances at `instances`, with the
// geometries' descriptions in `geometries`. A creation's inputs read no buffer, and only their counts matter.
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS structureInputs(D3d12Device* d, PrGpuStructureKind kind,
        PrGpuStructureFlags flags, const PrGpuTriangles* PR_NULLABLE triangles, uint32_t geometryCount,
        uint32_t instanceCount, D3D12_GPU_VIRTUAL_ADDRESS instances, bool update,
        RawArray<D3D12_RAYTRACING_GEOMETRY_DESC>* geometries) {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    if ((flags & PrGpuStructureFlag_FastBuild) != 0)
        inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    if ((flags & PrGpuStructureFlag_Update) != 0)
        inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
    if (update)
        inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
    if (kind == PrGpuStructureKind_Top) {
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        inputs.NumDescs = instanceCount;
        inputs.InstanceDescs = instances;
        return inputs;
    }
    for (uint32_t i = 0; i < geometryCount; ++i) {
        const PrGpuTriangles& t = triangles[i];
        D3D12_RAYTRACING_GEOMETRY_DESC g{};
        g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        g.Flags = t.opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        g.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
        g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        g.Triangles.IndexCount = t.triangleCount * 3;
        g.Triangles.VertexCount = t.vertexCount;
        g.Triangles.VertexBuffer.StrideInBytes = t.vertexStride;
        if (t.vertices.id != 0) {
            g.Triangles.IndexBuffer = d->resources[t.indices.id].address + t.indexOffset;
            g.Triangles.VertexBuffer.StartAddress = d->resources[t.vertices.id].address + t.vertexOffset;
        }
        geometries->push(g);
    }
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.NumDescs = geometries->count;
    inputs.pGeometryDescs = geometries->data;
    return inputs;
}

PrStatus structureCreate(PrGpuDevice* device, const PrGpuStructureDesc* desc, PrGpuStructure* out) {
    D3d12Device* d = d3d12Of(device);
    RawArray<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{};
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = structureInputs(d, desc->kind, desc->flags,
        desc->triangles, desc->geometryCount, desc->instanceCount, 0, false, &geometries);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO sizes{};
    d->device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
    geometries.reset();
    uint64_t bytes = alignUp(sizes.ResultDataMaxSizeInBytes,
        uint64_t(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT));
    ID3D12Resource* buffer = createBuffer(d, bytes, D3D12_HEAP_TYPE_DEFAULT,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE);
    if (buffer == nullptr)
        return PrStatus_Limit;
    nameObject(buffer, desc->name);
    uint32_t slot = takeSlot(d);
    if (slot == 0) {
        buffer->Release();
        return PrStatus_Limit;
    }
    D3d12Resource& r = d->resources[slot];
    r.kind = D3d12Slot_Structure;
    r.structure = D3d12Structure{
        .kind = desc->kind,
        .flags = desc->flags,
        .bytes = bytes,
        .buildScratch = sizes.ScratchDataSizeInBytes,
        .updateScratch = sizes.UpdateScratchDataSizeInBytes,
    };
    r.resource = buffer;
    r.address = buffer->GetGPUVirtualAddress();
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.RaytracingAccelerationStructure.Location = r.address;
    d->device->CreateShaderResourceView(nullptr, &v, resourceDescriptor(d, slot));
    out->id = slot;
    return PrStatus_Ok;
}

void structureRetain(PrGpuDevice* device, PrGpuStructure structure) {
    d3d12Of(device)->resources.retain(structure.id);
}

void structureRelease(PrGpuDevice* device, PrGpuStructure structure) {
    if (d3d12Of(device)->resources.release(structure.id))
        retire(d3d12Of(device), D3d12RetiredKind_Resource, structure.id);
}

PrGpuStructureInfo structureInfo(const PrGpuDevice* device, PrGpuStructure structure) {
    const D3d12Structure& s = d3d12Of(device)->resources[structure.id].structure;
    return PrGpuStructureInfo{.kind = s.kind, .bytes = s.bytes, .scratchBytes = s.buildScratch};
}

// Makes a buffer for one build, which the device retires once the build releases it.
PrGpuBuffer buildBuffer(PrGpuDevice* device, uint64_t size, PrGpuMemory memory) {
    PrGpuBufferDesc desc{.size = size != 0 ? size : 16, .usage = PrGpuBufferUsageFlag_Storage, .memory = memory};
    PrGpuBuffer buffer{};
    if (bufferCreate(device, &desc, &buffer) != PrStatus_Ok)
        return PrGpuBuffer{};
    return buffer;
}

void commandsBuildStructure(PrGpuCommands* commands, const PrGpuStructureBuild* build) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    D3d12Device* d = d3d12Of(device);
    const D3d12Resource& r = d->resources[build->structure.id];
    const D3d12Structure& s = r.structure;
    PrGpuBuffer instances{};
    if (s.kind == PrGpuStructureKind_Top) {
        uint32_t count = build->instanceCount != 0 ? build->instanceCount : 1;
        instances = buildBuffer(device, sizeof(D3D12_RAYTRACING_INSTANCE_DESC) * count, PrGpuMemory_Upload);
        if (instances.id == 0)
            return;
        D3D12_RAYTRACING_INSTANCE_DESC* written =
            reinterpret_cast<D3D12_RAYTRACING_INSTANCE_DESC*>(d->resources[instances.id].mapped);
        for (uint32_t i = 0; i < build->instanceCount; ++i) {
            const PrGpuInstance& instance = build->instances[i];
            // D3D12's default facing, of triangles whose vertices run clockwise in a left-handed space, is the front
            // face that pr/gpu_ray.h names.
            UINT flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
            if ((instance.flags & PrGpuInstanceFlag_FlipFacing) != 0)
                flags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE;
            if ((instance.flags & PrGpuInstanceFlag_ForceOpaque) != 0)
                flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;
            if ((instance.flags & PrGpuInstanceFlag_ForceCandidate) != 0)
                flags |= D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;
            D3D12_RAYTRACING_INSTANCE_DESC v{};
            prMemCopy(v.Transform, instance.transform.m, sizeof(v.Transform));
            v.InstanceID = instance.id;
            v.InstanceMask = instance.mask;
            v.Flags = flags;
            v.AccelerationStructure = d->resources[instance.structure.id].address;
            written[i] = v;
        }
    }
    PrGpuBuffer scratch = buildBuffer(device, build->update ? s.updateScratch : s.buildScratch, PrGpuMemory_Device);
    if (scratch.id != 0) {
        RawArray<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{};
        D3D12_GPU_VIRTUAL_ADDRESS instanceAddress = instances.id != 0 ? d->resources[instances.id].address : 0;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
        desc.Inputs = structureInputs(d, s.kind, s.flags, build->triangles, build->geometryCount,
            build->instanceCount, instanceAddress, build->update, &geometries);
        desc.DestAccelerationStructureData = r.address;
        desc.SourceAccelerationStructureData = build->update ? r.address : 0;
        desc.ScratchAccelerationStructureData = d->resources[scratch.id].address;
        commandsOf(commands)->list.list->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
        geometries.reset();
        bufferRelease(device, scratch);
    }
    if (instances.id != 0)
        bufferRelease(device, instances);
}

// Installs the device's acceleration structures if it has DXR 1.1's inline ray tracing.
void installStructures(D3d12Device* d) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    if (FAILED(d->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))) ||
            options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
        return;
    d->info.features |= PrGpuFeatureFlag_RayQuery;
    d->structureCreateFn = structureCreate;
    d->structureRetainFn = structureRetain;
    d->structureReleaseFn = structureRelease;
    d->structureInfoFn = structureInfo;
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
    .buildStructureFn = commandsBuildStructure,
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

constexpr PrGpuSwapChain kSwapChainFunctions = {
    .deviceFn = gpuSharedSwapChainDevice,
    .infoFn = gpuSharedSwapChainInfo,
    .destroyFn = swapChainDestroy,
    .waitFn = swapChainWait,
    .acquireFn = swapChainAcquire,
    .presentFn = swapChainPresent,
    .requestCaptureFn = gpuSharedSwapChainRequestCapture,
    .cancelCaptureFn = gpuSharedSwapChainCancelCapture,
};

constexpr PrGpuShaderLibrary kLibraryFunctions = {
    .destroyFn = shaderLibraryDestroy,
    .entriesFn = gpuSharedLibraryEntries,
    .slotsFn = gpuSharedLibrarySlots,
};

// Makes the device's D3D12 objects, over the application's objects if the options name them, and starts the completion
// thread. Returns NotSupported if the system has no adapter with the features that the backend needs, or if the objects
// cannot be made.
PrStatus initializeDevice(GpuSharedDevice* device) {
    D3d12Device* d = static_cast<D3d12Device*>(device);
    const PrGpuD3d12Options& o = d->options;
    if (o.validation && o.device == nullptr) {
        ID3D12Debug* debug = nullptr;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
            debug->EnableDebugLayer();
        release(debug);
    }
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&d->factory))))
        d->factory = nullptr;
    if (o.device != nullptr) {
        static_cast<ID3D12Device*>(o.device)->QueryInterface(IID_PPV_ARGS(&d->device));
        if (d->device != nullptr && !hasFeatures(d->device)) {
            d->device->Release();
            d->device = nullptr;
        }
    } else if (d->factory != nullptr) {
        d->device = createDevice(d->factory);
    }
    if (d->device == nullptr)
        return PrStatus_NotSupported;
    if (o.validation && o.device == nullptr) {
        ID3D12InfoQueue1* messages = nullptr;
        if (SUCCEEDED(d->device->QueryInterface(IID_PPV_ARGS(&messages)))) {
            DWORD cookie = 0;
            messages->RegisterMessageCallback(reportMessage, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);
        }
        release(messages);
    }
    d->queue = static_cast<ID3D12CommandQueue*>(o.queue);
    if (d->queue != nullptr) {
        d->queue->AddRef();
    } else {
        D3D12_COMMAND_QUEUE_DESC desc{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
        if (FAILED(d->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&d->queue)))) {
            d->queue = nullptr;
            return PrStatus_NotSupported;
        }
    }
    if (!createObjects(d))
        return PrStatus_NotSupported;
    prThreadStart(&d->completion, serveCompletions, d);
    nameAdapter(d);
    d->info.adapter = PrStringView{d->adapter, strlen(d->adapter)};
    if (d->timestampTicks != nullptr)
        d->info.features |= PrGpuFeatureFlag_Timestamps;
    // A resource lists the formats that its views may cast it to if the device relaxes format casting.
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 options12{};
    d->srgbViews = SUCCEEDED(d->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options12,
        sizeof(options12))) && options12.RelaxedFormatCastingSupported;
    installStructures(d);
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrGpuD3d12Options prGpuD3d12OptionsDefault(void) {
    PrGpuD3d12Options options{};
    char value[2] = {};
    if (GetEnvironmentVariableA("PR_D3D12_DEBUG", value, sizeof(value)) == 1)
        options.validation = value[0] != '0';
    return options;
}

PrGpuDevice* prGpuD3d12Create(const PrGpuD3d12Options* PR_NULLABLE options) {
    D3d12Device* d = allocZeroed<D3d12Device>();
    gpuSharedDeviceInit(d);
    d->options = options != nullptr ? *options : prGpuD3d12OptionsDefault();
    prMutexInit(&d->mutex);
    prMutexInit(&d->doneMutex);
    prConditionInit(&d->doneSignal);
    prConditionInit(&d->pendingSignal);
    PrGpuDeviceLimits limits = gpuSharedDeviceLimits(d->options.limits);
    limits.resources = min(limits.resources, kMaxResources);
    limits.samplers = min(limits.samplers, kMaxSamplers);
    d->info.limits = limits;
    d->resources.init(1, limits.resources);
    d->samplers.init(1, limits.samplers);
    d->pipelines.init(1, limits.pipelines);
    d->serial = 1;
    d->staging = GpuSharedStaging{
        .context = d,
        .makeFn = stagingMake,
        .freeFn = stagingFree,
        .submitFn = stagingSubmit,
        .collectFn = stagingCollect,
    };

    d->initialize = initializeDevice;
    d->removed = removed;
    d->destroy = destroyDevice;
    d->simulateLossFn = simulateLoss;
    d->isCompleteFn = isComplete;
    d->waitFn = wait;
    d->waitIdleFn = waitIdle;
    d->supportsFormatFn = supportsFormat;
    d->bufferCreateFn = bufferCreate;
    d->bufferRetainFn = bufferRetain;
    d->bufferReleaseFn = bufferRelease;
    d->bufferDescFn = bufferDesc;
    d->bufferStorageHandleFn = bufferStorageHandle;
    d->bufferMapFn = bufferMap;
    d->bufferUploadFn = bufferUpload;
    d->textureCreateFn = textureCreate;
    d->textureCreateViewFn = textureCreateView;
    d->textureRetainFn = textureRetain;
    d->textureReleaseFn = textureRelease;
    d->textureDescFn = textureDesc;
    d->textureStorageHandleFn = textureStorageHandle;
    d->textureUploadFn = textureUpload;
    d->samplerCreate = samplerCreate;
    d->shaderLibraryCreateFn = shaderLibraryCreate;
    d->graphicsPipelineCreateFn = graphicsPipelineCreate;
    d->computePipelineCreateFn = computePipelineCreate;
    d->pipelineRetainFn = pipelineRetain;
    d->pipelineReleaseFn = pipelineRelease;
    d->pipelineGroupSizeFn = pipelineGroupSize;
    d->commandsBeginFn = commandsBegin;
    d->textureNativeFn = textureNative;
    d->swapChainCreateFn = swapChainCreate;
    d->shaderTarget = PrGpuShaderTarget_Dxil;
    d->info.backend = "Direct3D 12";
    d->nativeKinds = 1u << PrGpuNativeKind_D3d12;
    // A shader resource view places the channels that it is sampled with.
    d->info.features = PrGpuFeatureFlag_TextureCompressionBc | PrGpuFeatureFlag_Bindless | PrGpuFeatureFlag_Indirect |
        PrGpuFeatureFlag_TextureSwizzle | PrGpuFeatureFlag_BorderAddress;
    d->info.maxTextureSize = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    d->info.maxViews = 1;
    // Feature level 11_0 has 4 samples in every format that it renders to, and 8 in all but the widest.
    d->info.sampleCounts = 1 | 4;
    d->info.slots = PrGpuSlotLimits{
        .buffers = kBufferSlots,
        .rwBuffers = kRwBufferSlots,
        .storageBuffers = kBufferSlots + kRwBufferSlots,
        .textures = kTextureSlots,
        .rwTextures = kRwTextureSlots,
    };
    d->info.storageOffsetAlignment = 16;
    gpuSharedDeviceStart(d, d->options.pool, d->options.ready, d->options.readyContext);
    return d;
}

void* prGpuD3d12Device(const PrGpuDevice* device) {
    return d3d12Of(device)->device;
}

void* prGpuD3d12Queue(const PrGpuDevice* device) {
    return d3d12Of(device)->queue;
}

PrStatus prGpuD3d12TextureWrap(PrGpuDevice* device, void* resource, PrGpuTextureUsageFlags usage, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    D3d12Device* d = d3d12Of(device);
    ID3D12Resource* r = static_cast<ID3D12Resource*>(resource);
    D3D12_RESOURCE_DESC rd = r->GetDesc();
    PrGpuFormat format = gpuFormatOf(rd.Format);
    if (format == PrGpuFormat_None)
        return PrStatus_NotSupported;
    bool is3d = rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    PrGpuTextureKind kind = PrGpuTextureKind_2d;
    if (is3d)
        kind = PrGpuTextureKind_3d;
    else if (rd.DepthOrArraySize > 1)
        kind = PrGpuTextureKind_2dArray;
    PrGpuTextureDesc desc{
        .kind = kind,
        .format = format,
        .usage = usage,
        .levels = uint8_t(rd.MipLevels),
        .samples = uint8_t(rd.SampleDesc.Count),
        .extent = {uint32_t(rd.Width), uint32_t(rd.Height), uint32_t(rd.DepthOrArraySize)},
    };
    r->AddRef();
    uint32_t slot = addTexture(d, r, desc, rd.Format, uint8_t(rd.MipLevels),
        is3d ? uint16_t(1) : uint16_t(rd.DepthOrArraySize), 0, 0);
    if (slot == 0) {
        r->Release();
        return PrStatus_Limit;
    }
    out->id = slot;
    return PrStatus_Ok;
}

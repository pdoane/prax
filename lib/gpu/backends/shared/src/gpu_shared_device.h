// What every GPU backend's objects hold after their functions, and the functions that the backends share: the getters
// of that state, sampler interning, imports that copy, and mip levels drawn with a pipeline.
//
// Each backend's device, command buffers, passes, swap chains and shader libraries derive from these. A backend
// installs the shared functions with gpuSharedDeviceInit and its objects' tables, and keeps the state that they read.

#pragma once

#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/base.h"
#include "pr/gpu_backend.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

#include "gpu/backends/shared/src/gpu_shared_table.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A sampler that the device made for a description.
struct GpuSharedSampler {
    PrGpuSamplerDesc desc;
    PrGpuSampler sampler;
};

// A pipeline that draws mip levels into a format.
struct GpuSharedMipmapPipeline {
    PrGpuFormat format;
    PrGpuPipeline pipeline;
};

// The release callback of an adopted texture (prGpuTextureAdopt), called once the device is done with the texture. The
// texture and each of its views hold a reference.
struct GpuSharedAdoption {
    Atomic<uint32_t> references;
    PrGpuReleaseFn PR_NULLABLE release;
    void* PR_NULLABLE context;
};

// Returns an adoption for `release` with one reference, or null if `release` is null.
GpuSharedAdoption* PR_NULLABLE gpuSharedAdoptionCreate(PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context);

// Adds or drops a reference. Dropping the last reference calls the release callback and frees the adoption. A null
// adoption is ignored.
void gpuSharedAdoptionRetain(GpuSharedAdoption* PR_NULLABLE adoption);
void gpuSharedAdoptionRelease(GpuSharedAdoption* PR_NULLABLE adoption);

// A device: what it reports, the backend's own operations that the shared functions build on, and what they keep.
struct GpuSharedDevice : PrGpuDevice {
    PrGpuShaderTarget shaderTarget;     // the code that the backend runs
    PrGpuDeviceInfo info;
    uint32_t nativeTargets;             // bit k is set if the device hands out PrGpuNativeTargetKind k
    uint32_t nativeTextures;            // bit k is set if the device hands out PrGpuNativeTextureKind k
    uint32_t nativeBuffers;             // bit k is set if the device hands out and adopts PrGpuNativeBufferKind k
    uint32_t adoptedTextures;           // bit k is set if the device adopts PrGpuNativeTextureKind k

    // Creates the sampler for a description that the device has not seen before.
    PrStatus (*samplerCreate)(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out);

    // Samplers by description, and the mip level generator. `mutex` guards them.
    PrMutex mutex;
    RawArray<GpuSharedSampler> samplers;
    PrGpuShaderLibrary* PR_NULLABLE mipmapLibrary;
    RawArray<GpuSharedMipmapPipeline> mipmapPipelines;

    // The backend's operations on the device's lifetime. `initialize` makes the objects that the device runs on, and
    // returns Ok or the status that the creation fails with. It runs on the creation's pool, or during the constructor.
    // `removed` returns true once the system has taken a ready device away. `destroy` frees the device after its
    // initialization succeeded or failed, so it frees only what was made.
    PrStatus (*initialize)(GpuSharedDevice* device);
    bool (*removed)(const GpuSharedDevice* device);
    void (*destroy)(GpuSharedDevice* device);

    // The creation's stage, a PrGpuDeviceStage, and the status that a failed creation returned. `stage` is written
    // after `failure` and after everything that `initialize` made. `created` is set under `stageMutex` after the ready
    // callback returns. A destroy waits on `stageSignal` until `created` is set.
    Atomic<uint8_t> stage;
    PrStatus failure;
    PrGpuDeviceReadyFn PR_NULLABLE ready;
    void* PR_NULLABLE readyContext;
    PrMutex stageMutex;
    PrCondition stageSignal;
    bool created;

    // The errors that the API's validation reported, which the shared `validationErrorsFn` returns. A backend whose
    // validation stores its messages until it reads them installs a `validationErrorsFn` that reads them first.
    Atomic<uint32_t> validationErrors;

    // True if the device was destroyed while a creation that the system finishes later ran (gpuSharedDeviceStartLater).
    // The creation frees the device once it finishes, without calling the ready callback.
    bool abandoned;
};

// A command buffer: its device, and what the checks of its calls read.
struct GpuSharedCommands : PrGpuCommands {
    PrGpuDevice* device;
    bool native;                        // records into the application's native command buffer
    bool inPass;
    bool submitted;
};

// A pass of a command buffer, and its attachments.
struct GpuSharedPass : PrGpuPass {
    GpuSharedCommands* commands;
    PrGpuAttachmentFormats formats;
    PrUVec2 extent;
    bool native;                        // records into a pass that the application has open
};

// A swap chain of a device, and the capture of a frame that the application requested (prGpuSwapChainRequestCapture):
// the function that takes the frame's texels and its context, whether the next acquire takes the capture, and the
// texture of the swap chain's own that the frame taking it draws into, which the frame's present reads back and
// releases.
struct GpuSharedSwapChain : PrGpuSwapChain {
    PrGpuDevice* device;
    PrGpuSwapChainInfo info;            // the textures' format and color space, which change with the display
    PrGpuSwapChainSync sync;            // the mode that the swap chain presents in, which is fixed

    PrGpuCaptureFn PR_NULLABLE capture;
    void* PR_NULLABLE captureContext;
    bool captureRequested;
    PrGpuTexture captureTexture;
};

// A shader library of a device, and its entry points, which it frees.
struct GpuSharedLibrary : PrGpuShaderLibrary {
    PrGpuDevice* device;
    uint32_t entryCount;
    PrGpuShaderEntry* entries;          // by entry point
};

// Installs the device's shared functions and initializes their state, or frees the state. The device frees it after its
// work is done and before it destroys its own resources, since the state holds pipelines of the device. The shared
// functions include the device's `stageFn`, `lostStatusFn` and `destroyFn`, which build on the backend's `removed` and
// `destroy`.
void gpuSharedDeviceInit(GpuSharedDevice* device);
void gpuSharedDeviceReset(GpuSharedDevice* device);

// The shared `validationErrorsFn`, which returns the device's `validationErrors`.
uint32_t gpuSharedDeviceValidationErrors(PrGpuDevice* device);

// Returns the limits that a device's options ask for, each zero replaced by the default's (prGpuDeviceLimitsDefault). A
// backend whose API allows less lowers them, and sizes its tables by what it keeps.
PrGpuDeviceLimits gpuSharedDeviceLimits(PrGpuDeviceLimits asked);

// Starts the device's creation. The constructor calls it after filling the function table and the backend's
// `initialize`, `removed` and `destroy`. It runs `initialize` as a job of `pool`, or during the call if `pool` is null,
// then publishes the stage and calls `ready`.
void gpuSharedDeviceStart(GpuSharedDevice* device, PrTaskPool* PR_NULLABLE pool, PrGpuDeviceReadyFn PR_NULLABLE ready,
    void* PR_NULLABLE readyContext);

// Starts the creation of a device whose system creates devices asynchronously, as a web page's does. The backend calls
// gpuSharedDeviceFinish with the status that the creation reached once the system is done, on the thread that started
// the creation. The device has no `initialize`.
void gpuSharedDeviceStartLater(GpuSharedDevice* device, PrGpuDeviceReadyFn PR_NULLABLE ready,
    void* PR_NULLABLE readyContext);

// Publishes the stage that the device's initialization reached, Ready for Ok and Failed otherwise, and calls the ready
// callback. gpuSharedDeviceStart calls it once `initialize` returns.
void gpuSharedDeviceFinish(GpuSharedDevice* device, PrStatus status);

// Returns true if the device's creation succeeded, so that the backend may use what `initialize` made.
inline bool gpuSharedDeviceIsReady(const GpuSharedDevice* device) {
    return device->stage.load() == PrGpuDeviceStage_Ready;
}

// Initializes the shared state of a swap chain that `device` creates for `surface` and `desc`: its device and its
// creation arguments, which prGpuSwapChainEnsure compares against and prGpuSwapChainInfo reports the intent of.
void gpuSharedSwapChainInit(GpuSharedSwapChain* swapChain, PrGpuDevice* device, const PrSurface* surface,
    const PrGpuSwapChainDesc* desc);

// The objects' functions that read the shared state.
PrGpuDevice* gpuSharedCommandsDevice(const PrGpuCommands* commands);
PrGpuCommands* gpuSharedPassCommands(const PrGpuPass* pass);
PrGpuAttachmentFormats gpuSharedPassFormats(const PrGpuPass* pass);
PrUVec2 gpuSharedPassExtent(const PrGpuPass* pass);
PrGpuDevice* gpuSharedSwapChainDevice(const PrGpuSwapChain* swapChain);
PrGpuSwapChainInfo gpuSharedSwapChainInfo(const PrGpuSwapChain* swapChain);
void gpuSharedSwapChainRequestCapture(PrGpuSwapChain* swapChain, PrGpuCaptureFn capture, void* PR_NULLABLE context);
void gpuSharedSwapChainCancelCapture(PrGpuSwapChain* swapChain);

// Takes a requested capture with the frame that acquires: writes a texture of the swap chain's format at `extent`,
// which the swap chain makes for the frame, to `out`. Returns true if it took one, and the backend's acquire then
// returns it in place of a texture of the surface, acquires nothing from the surface, and waits for nothing.
bool gpuSharedSwapChainAcquireCapture(GpuSharedSwapChain* swapChain, PrUVec2 extent, PrGpuTexture* out);

// Ends the frame that took a capture: records a read of its texture, which calls the capture's function once the
// commands are done, and releases the texture. Returns true if the frame took a capture, and the backend's present then
// presents nothing.
bool gpuSharedSwapChainPresentCapture(GpuSharedSwapChain* swapChain, PrGpuCommands* commands);
const PrGpuShaderEntry* gpuSharedLibraryEntries(const PrGpuShaderLibrary* library, uint32_t* count);

// Returns the alignment of an allocation of a command buffer's stream for `usage`, which pr/gpu.h states.
inline uint64_t gpuSharedStreamAlignment(const GpuSharedDevice* device, PrGpuBufferUsageFlags usage) {
    return (usage & PrGpuBufferUsageFlag_Storage) != 0 ? device->info.storageOffsetAlignment : 16;
}

// Records the mip levels of a texture, each drawn from the one before, for a backend that has no operation of its own.
void gpuSharedGenerateMipmaps(PrGpuCommands* commands, PrGpuTexture texture, PrGpuAccessFlags before);

// Checks that no pass of the command buffer is open, as a copy, a dispatch or a barrier needs.
inline void gpuSharedCheckOutsidePass(const PrGpuCommands* commands) {
    PR_ASSERT(!static_cast<const GpuSharedCommands*>(commands)->inPass);
    (void)commands;
}

// Records that a pass of the command buffer began, and checks that none was open and the command buffer was not
// submitted.
inline void gpuSharedPassBegan(GpuSharedCommands* commands) {
    PR_ASSERT(!commands->inPass && !commands->submitted);
    commands->inPass = true;
}

// Records that the command buffer's pass ended, and checks that one was open.
inline void gpuSharedPassEnded(GpuSharedCommands* commands) {
    PR_ASSERT(commands->inPass);
    commands->inPass = false;
}

// Records that the command buffer was submitted, and checks that no pass is open and it was not submitted before.
inline void gpuSharedSubmitted(GpuSharedCommands* commands) {
    PR_ASSERT(!commands->inPass && !commands->submitted);
    commands->submitted = true;
}

// A run of a span's work on the GPU, in any unit of time.
struct GpuSpanRun {
    double begin;
    double end;
    uint32_t span;              // the index of the span's time
};

// Sets the share of each of `count` spans' times (PrGpuSpanTime) from the runs of their work, in the runs' unit: each
// moment during which runs of several spans run is split evenly between those spans. A span's runs may overlap each
// other. Reorders the runs.
void gpuSharedSpanShares(GpuSpanRun* runs, uint32_t runCount, PrGpuSpanTime* times, uint32_t count);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

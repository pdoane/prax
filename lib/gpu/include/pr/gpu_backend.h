// The interface that GPU backends implement. Callers use the functions of pr/gpu.h, which check their arguments and
// call these. Only backends include this header. Buffers, textures, samplers and pipelines are values that name a
// resource of the device, so the device's functions take them.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/gpu_video.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The stage of a shader library's entry point.
enum {
    PrGpuShaderStage_Vertex,
    PrGpuShaderStage_Fragment,
    PrGpuShaderStage_Compute,
    PrGpuShaderStage_Count,
};
typedef uint8_t PrGpuShaderStage;

// The code of a shader library, by the backend that runs it (cmake/shader_library.cmake).
enum {
    PrGpuShaderTarget_Metal = 1,            // a metallib
    PrGpuShaderTarget_Spirv = 2,            // a SPIR-V module for each entry point, which does not read the target
    PrGpuShaderTarget_SpirvLocalRead = 3,   // a SPIR-V module for each entry point, which reads the target with dynamic
                                            // rendering local read
    PrGpuShaderTarget_Dxil = 4,             // DXIL, one blob for each entry point
    PrGpuShaderTarget_Wgsl = 5,             // WGSL source, one module for each entry point
    PrGpuShaderTarget_Dxbc = 6,             // DXBC, one blob for each entry point, empty for one that has no code
};
typedef uint32_t PrGpuShaderTarget;

// The stage of a device's creation. A device moves from Creating to Ready or Failed once, and stays there.
enum {
    PrGpuDeviceStage_Creating,
    PrGpuDeviceStage_Ready,
    PrGpuDeviceStage_Failed,
};
typedef uint8_t PrGpuDeviceStage;

// An entry point of a shader library, and its code for the device's backend. `groupSize` is a compute shader's group
// size, and zero otherwise.
typedef struct PrGpuShaderEntry {
    PrStringView name;
    PrGpuShaderStage stage;
    PrGpuExtent groupSize;
    const uint8_t* code;
    uint64_t codeSize;
} PrGpuShaderEntry;

// The functions of a shader library's backend, at the start of its state. `entriesFn` returns the library's entry
// points, whose names and code are the bytes that the library was created from, and writes how many there are.
struct PrGpuShaderLibrary {
    void (*destroyFn)(PrGpuShaderLibrary* library);
    const PrGpuShaderEntry* PR_NONNULL (*PR_NONNULL entriesFn)(const PrGpuShaderLibrary* library, uint32_t* count);
};

// The functions of a command buffer's backend, at the start of its state. Each implements the function of pr/gpu.h that
// it is named for, after pr/gpu.h has checked the arguments, and checks what depends on the command buffer's state,
// such as whether a pass is open. `generateMipmapsFn` is called only for a texture of more than one level, and takes it
// from `before` to PrGpuAccessFlag_ShaderRead as the API function does.
struct PrGpuCommands {
    PrGpuDevice* PR_NONNULL (*PR_NONNULL deviceFn)(const PrGpuCommands* commands);
    PrGpuFence (*submitFn)(PrGpuCommands* commands);
    void (*cancelFn)(PrGpuCommands* commands);
    void* PR_NONNULL (*PR_NONNULL streamFn)(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage,
        PrGpuBuffer* buffer, uint64_t* offset);
    void (*setPushFn)(PrGpuCommands* commands, const void* data, uint32_t size);
    void (*setUniformsFn)(PrGpuCommands* commands, const void* data, uint32_t size);
    void (*setPipelineFn)(PrGpuCommands* commands, PrGpuPipeline pipeline);
    void (*setBufferFn)(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset);
    void (*setRwBufferFn)(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset);
    void (*setTextureFn)(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler);
    void (*setRwTextureFn)(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture);
    void (*dispatchFn)(PrGpuCommands* commands, PrGpuExtent groups);
    void (*dispatchIndirectFn)(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset);
    void (*copyBufferFn)(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset, PrGpuBuffer target,
        uint64_t targetOffset, uint64_t size);
    void (*copyTextureFn)(PrGpuCommands* commands, PrGpuTexture source, const PrGpuTextureRegion* sourceRegion,
        PrGpuTexture target, const PrGpuTextureRegion* targetRegion);
    void (*copyBufferToTextureFn)(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset,
        uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target, const PrGpuTextureRegion* targetRegion);
    void (*copyTextureToBufferFn)(PrGpuCommands* commands, PrGpuTexture source, const PrGpuTextureRegion* sourceRegion,
        PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes, uint32_t layerBytes);
    void (*generateMipmapsFn)(PrGpuCommands* commands, PrGpuTexture texture, PrGpuAccessFlags before);
    void (*onDoneFn)(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context);
    void (*pushGroupFn)(PrGpuCommands* commands, PrStringView name);
    void (*popGroupFn)(PrGpuCommands* commands);
    void (*bufferBarrierFn)(PrGpuCommands* commands, PrGpuBuffer buffer, PrGpuAccessFlags before, PrGpuAccessFlags after);
    void (*textureBarrierFn)(PrGpuCommands* commands, PrGpuTexture texture, PrGpuSubresources subresources,
        PrGpuAccessFlags before, PrGpuAccessFlags after);
    void (*globalBarrierFn)(PrGpuCommands* commands, PrGpuAccessFlags before, PrGpuAccessFlags after);
    PrGpuNativeStateFlags (*nativeStateSyncFn)(PrGpuCommands* commands);
    PrGpuPass* PR_NONNULL (*PR_NONNULL passBeginFn)(PrGpuCommands* commands, const PrGpuPassDesc* desc);

    // Null on a device without PrGpuFeatureFlag_SpanTimestamps.
    uint32_t (*PR_NULLABLE beginSpanFn)(PrGpuCommands* commands);
    void (*PR_NULLABLE endSpanFn)(PrGpuCommands* commands);
    void (*PR_NULLABLE onSpansFn)(PrGpuCommands* commands, PrGpuSpansFn spans, void* PR_NULLABLE context);

    // Called only on a device with PrGpuFeatureFlag_RayQuery.
    void (*PR_NULLABLE buildBottomLevelFn)(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuTriangles* geometries, uint32_t count);
    void (*PR_NULLABLE buildTopLevelFn)(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuInstance* instances, uint32_t count);
};

// The functions of a pass's backend, at the start of its state. Each implements the function of pr/gpu.h that it is
// named for, after pr/gpu.h has checked the arguments. A null `nativeDrawFn` means that the device hands out no native
// objects.
struct PrGpuPass {
    PrGpuCommands* PR_NONNULL (*PR_NONNULL commandsFn)(const PrGpuPass* pass);
    PrGpuAttachmentFormats (*formatsFn)(const PrGpuPass* pass);
    PrUVec2 (*extentFn)(const PrGpuPass* pass);
    void (*endFn)(PrGpuPass* pass);
    void (*PR_NULLABLE nativeDrawFn)(PrGpuPass* pass, PrGpuNativeTargetKind kind, PrGpuNativeDrawFn draw,
        void* PR_NULLABLE context);
    void (*setViewportFn)(PrGpuPass* pass, PrRect viewport, float minDepth, float maxDepth);
    void (*setScissorFn)(PrGpuPass* pass, PrIRect scissor);
    void (*setBlendConstantFn)(PrGpuPass* pass, PrColor constant);
    void (*setStencilReferenceFn)(PrGpuPass* pass, uint8_t reference);
    void (*setIndexBufferFn)(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, bool wide);
    void (*setVertexBufferFn)(PrGpuPass* pass, uint32_t slot, PrGpuBuffer buffer, uint64_t offset);
    void (*drawFn)(PrGpuPass* pass, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
        uint32_t firstInstance);
    void (*drawIndexedFn)(PrGpuPass* pass, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex,
        int32_t vertexOffset, uint32_t firstInstance);
    void (*drawIndirectFn)(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride);
    void (*drawIndexedIndirectFn)(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride);
};

// The functions of a swap chain's backend, at the start of its state. Each implements the function of pr/gpu.h that it
// is named for. pr/gpu.h fills the frame that `acquireFn` writes as a window's before the call, so a backend that
// presents to a window writes only the frame's texture. A swap chain whose compositor chooses the frames' extent, as an
// immersive surface's, sets `compositorExtent`: pr/gpu.h then checks no extent, and the backend writes the whole frame.
// The backend sets `surface` and `desc` to the swap chain's creation arguments, which prGpuSwapChainEnsure compares
// against.
struct PrGpuSwapChain {
    PrGpuDevice* PR_NONNULL (*PR_NONNULL deviceFn)(const PrGpuSwapChain* swapChain);
    PrGpuSwapChainInfo (*infoFn)(const PrGpuSwapChain* swapChain);
    void (*destroyFn)(PrGpuSwapChain* swapChain);
    void (*waitFn)(PrGpuSwapChain* swapChain);
    PrStatus (*acquireFn)(PrGpuSwapChain* swapChain, PrUVec2 extent, PrGpuSwapChainFrame* out);
    void (*presentFn)(PrGpuSwapChain* swapChain, PrGpuCommands* commands);
    void (*requestCaptureFn)(PrGpuSwapChain* swapChain, PrGpuCaptureFn capture, void* PR_NULLABLE context);
    void (*cancelCaptureFn)(PrGpuSwapChain* swapChain);
    bool compositorExtent;
    PrSurface surface;
    PrGpuSwapChainDesc desc;
};

// The functions of a video decoder's backend, at the start of its state. Each implements the function of pr/gpu_video.h
// that it is named for, after pr/gpu_video.h checked that the device is not lost. A decoder of another codec has a null
// function of the codec.
struct PrGpuVideoDecoder {
    PrGpuDevice* device;
    void (*destroyFn)(PrGpuVideoDecoder* decoder);
    PrStatus (*PR_NULLABLE decodeH264Fn)(PrGpuVideoDecoder* decoder, const PrGpuH264Picture* picture, PrGpuTexture* out);
    PrStatus (*PR_NULLABLE decodeH265Fn)(PrGpuVideoDecoder* decoder, const PrGpuH265Picture* picture, PrGpuTexture* out);
    PrStatus (*PR_NULLABLE decodeAv1Fn)(PrGpuVideoDecoder* decoder, const PrGpuAv1Picture* picture, PrGpuTexture* out);
};

// lib/gpu's own state of a device's device work (prGpuCommandsBeginDeviceWork).
typedef struct PrGpuDeviceWork PrGpuDeviceWork;

// The function table of a device backend, at the start of the backend's state. Each function implements the pr/gpu.h
// function of the same name, after pr/gpu.h has checked the arguments. pr/gpu.h implements the rest of its interface on
// top of these, such as texture writes and texture reads in a command buffer.
//
// `shaderTargetFn` returns the shader code that the backend runs, and `nativeFn` the device's own API objects.
// `nativeTargetsFn`, `nativeTexturesFn` and `nativeBuffersFn` return the kinds of pass target, texture object and
// buffer object that the device hands out, and `adoptedTexturesFn` the kinds of texture object that it adopts. In each
// mask, bit k stands for kind k of the corresponding enum. `shaderLibraryCreateFn` receives the entries whose code
// pr/gpu.h found for the backend; the library takes ownership of them. The pipeline functions receive entries that
// pr/gpu.h has found and whose stages it has checked.
//
// A backend reference-counts each buffer, texture and pipeline. Releasing the last reference retires the resource in
// the same way as destroying it, so the device frees it once previously submitted work is done.
//
// `supportsFormatFn` never sees PrGpuTextureUsageFlag_SrgbViews. `srgbViews` says that the device supports that flag
// for every format that it supports in both its sRGB and its linear form. Such a device creates a texture with the flag
// and views it in the other form. A view's format is never None.
//
// A null `nativeFn` means that the device has no graphics API of its own. A null `textureNativeFn` or `bufferNativeFn`
// means that it hands out no texture or buffer objects. A null `textureAdoptFn` or `bufferAdoptFn` means that it adopts
// none. Each of these is called only with a kind that the device hands out or adopts. A null `texturePlaneFn` means
// that the device holds no textures of planar formats. A null `videoDecoderCreateFn` means that the device decodes no
// video.
//
// The backend's constructor fills in the whole table before returning. `stageFn` and `lostStatusFn` may be called from
// then on. pr/gpu.h calls the other functions only once `stageFn` returns Ready, except `destroyFn`, which waits for
// the device's creation to finish. `lostStatusFn` returns Ok if the device is not lost.
//
// `work` is lib/gpu's state of the device's device work. The backend's constructor makes it (prGpuDeviceWorkInit), and
// its `destroyFn` frees it (prGpuDeviceWorkReset). prGpuDeviceDestroy cancels the device work that no submission ran
// before it calls `destroyFn`. A device that runs work as soon as it is submitted sets `runsOnSubmit`, and lib/gpu then
// submits each block of device work as its outermost block ends: the work submitted before has run by then, and the
// work submitted after has not, so the block runs ahead of the next submission as for any device. Running the work may
// record more device work, as a native draw that realizes a texture does, which runs as its own block ends.
struct PrGpuDevice {
    void (*destroyFn)(PrGpuDevice* device);
    PrGpuDeviceInfo (*infoFn)(const PrGpuDevice* device);
    PrGpuShaderTarget (*shaderTargetFn)(const PrGpuDevice* device);
    PrGpuNativeDevice (*PR_NULLABLE nativeFn)(const PrGpuDevice* device);
    uint32_t (*nativeTargetsFn)(const PrGpuDevice* device);
    uint32_t (*nativeTexturesFn)(const PrGpuDevice* device);
    uint32_t (*nativeBuffersFn)(const PrGpuDevice* device);
    uint32_t (*adoptedTexturesFn)(const PrGpuDevice* device);
    PrGpuDeviceStage (*stageFn)(const PrGpuDevice* device);
    PrStatus (*lostStatusFn)(const PrGpuDevice* device);
    void (*simulateLossFn)(PrGpuDevice* device);
    bool (*isCompleteFn)(const PrGpuDevice* device, PrGpuFence fence);
    void (*waitFn)(PrGpuDevice* device, PrGpuFence fence);
    void (*waitIdleFn)(PrGpuDevice* device);
    uint32_t (*validationErrorsFn)(PrGpuDevice* device);
    bool (*supportsFormatFn)(const PrGpuDevice* device, PrGpuFormat format, PrGpuTextureUsageFlags usage);
    bool srgbViews;
    bool runsOnSubmit;
    PrGpuPipelineCreatedFn PR_NULLABLE pipelineCreated;     // the options' call for each pipeline, which lib/gpu makes
    void* PR_NULLABLE pipelineCreatedContext;

    PrStatus (*bufferCreateFn)(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* out);
    void (*bufferRetainFn)(PrGpuDevice* device, PrGpuBuffer buffer);
    void (*bufferReleaseFn)(PrGpuDevice* device, PrGpuBuffer buffer);
    PrGpuBufferDesc (*bufferDescFn)(const PrGpuDevice* device, PrGpuBuffer buffer);
    uint32_t (*bufferStorageHandleFn)(const PrGpuDevice* device, PrGpuBuffer buffer);
    void* PR_NONNULL (*PR_NONNULL bufferMapFn)(const PrGpuDevice* device, PrGpuBuffer buffer);
    void (*bufferUploadFn)(PrGpuDevice* device, PrGpuBuffer buffer, uint64_t offset, const void* data, uint64_t size);
    bool (*PR_NULLABLE bufferNativeFn)(PrGpuDevice* device, PrGpuBuffer buffer, PrGpuNativeBufferKind kind,
        PrGpuNativeBuffer* out);
    PrStatus (*PR_NULLABLE bufferAdoptFn)(PrGpuDevice* device, const PrGpuNativeBuffer* native,
        const PrGpuBufferDesc* desc, PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuBuffer* out);

    PrStatus (*textureCreateFn)(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out);
    PrStatus (*textureCreateViewFn)(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureViewDesc* desc,
        PrGpuTexture* out);
    void (*textureRetainFn)(PrGpuDevice* device, PrGpuTexture texture);
    void (*textureReleaseFn)(PrGpuDevice* device, PrGpuTexture texture);
    PrGpuTextureDesc (*textureDescFn)(const PrGpuDevice* device, PrGpuTexture texture);
    PrGpuTexture (*PR_NULLABLE texturePlaneFn)(const PrGpuDevice* device, PrGpuTexture texture, uint32_t plane);
    uint32_t (*textureStorageHandleFn)(const PrGpuDevice* device, PrGpuTexture texture);
    void (*textureUploadFn)(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region,
        const void* data, uint32_t rowBytes, uint32_t layerBytes);
    bool (*PR_NULLABLE textureNativeFn)(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeTextureKind kind,
        PrGpuNativeTexture* out);
    PrStatus (*PR_NULLABLE textureAdoptFn)(PrGpuDevice* device, const PrGpuNativeTexture* native,
        const PrGpuTextureDesc* desc, PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out);

    PrStatus (*samplerInternFn)(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out);

    PrStatus (*shaderLibraryCreateFn)(PrGpuDevice* device, PrGpuShaderEntry* entries, uint32_t entryCount,
        PrGpuShaderLibrary* PR_NULLABLE* PR_NONNULL out);
    PrStatus (*graphicsPipelineCreateFn)(PrGpuDevice* device, const PrGpuGraphicsPipelineDesc* desc,
        const PrGpuShaderEntry* vertex, const PrGpuShaderEntry* PR_NULLABLE fragment, PrGpuPipeline* out);
    PrStatus (*computePipelineCreateFn)(PrGpuDevice* device, const PrGpuShaderLibrary* library,
        const PrGpuShaderEntry* compute, const PrGpuSpecialization* specialization, PrStringView name, PrGpuPipeline* out);

    // The state of a pipeline created deferred, or null for a backend that compiles every pipeline in its creation.
    PrGpuPipelineState (*PR_NULLABLE pipelineStateFn)(PrGpuDevice* device, PrGpuPipeline pipeline);

    // Waits for a deferred pipeline's compilation to end, or null for a backend that cannot wait for it.
    void (*PR_NULLABLE pipelineWaitFn)(PrGpuDevice* device, PrGpuPipeline pipeline);

    void (*pipelineRetainFn)(PrGpuDevice* device, PrGpuPipeline pipeline);
    void (*pipelineReleaseFn)(PrGpuDevice* device, PrGpuPipeline pipeline);
    PrGpuExtent (*pipelineGroupSizeFn)(const PrGpuDevice* device, PrGpuPipeline pipeline);

    bool (*commandsBeginFn)(PrGpuDevice* device, const PrGpuCommandsOptions* options,
        PrGpuCommands* PR_NULLABLE* PR_NONNULL out);
    PrStatus (*swapChainCreateFn)(PrGpuDevice* device, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out);
    PrStatus (*PR_NULLABLE videoDecoderCreateFn)(PrGpuDevice* device, const PrGpuVideoDecoderDesc* desc,
        PrGpuVideoDecoder* PR_NULLABLE* PR_NONNULL out);

    // Called only on a device with PrGpuFeatureFlag_RayQuery.
    PrGpuAccelerationSizes (*PR_NULLABLE bottomLevelSizesFn)(PrGpuDevice* device, const PrGpuTriangles* geometries,
        uint32_t count);
    PrGpuAccelerationSizes (*PR_NULLABLE topLevelSizesFn)(PrGpuDevice* device, uint32_t instanceCount);

    // Implements prGpuAccelerationStructureHandle, which returns the buffer's id where it is null.
    uint64_t (*PR_NULLABLE accelerationStructureHandleFn)(const PrGpuDevice* device, PrGpuBuffer buffer);
    PrGpuDeviceWork* PR_NULLABLE work;
};

// Makes and frees a device's `work`.
void prGpuDeviceWorkInit(PrGpuDevice* device);
void prGpuDeviceWorkReset(PrGpuDevice* device);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

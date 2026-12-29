// What every GPU backend's objects hold after their functions, and the functions that the backends share.

#include "gpu/backends/shared/src/gpu_shared_device.h"

#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/sort.h"

#include "gpu/backends/shared/src/kGpuSharedMipmapShaders.h"

namespace pr_impl {

namespace {

GpuSharedDevice* sharedOf(PrGpuDevice* device) {
    return static_cast<GpuSharedDevice*>(device);
}

const GpuSharedDevice* sharedOf(const PrGpuDevice* device) {
    return static_cast<const GpuSharedDevice*>(device);
}

PrGpuDeviceInfo deviceInfo(const PrGpuDevice* device) {
    return sharedOf(device)->info;
}

PrGpuShaderTarget deviceShaderTarget(const PrGpuDevice* device) {
    return sharedOf(device)->shaderTarget;
}

uint32_t deviceNativeTargets(const PrGpuDevice* device) {
    return sharedOf(device)->nativeTargets;
}

uint32_t deviceNativeTextures(const PrGpuDevice* device) {
    return sharedOf(device)->nativeTextures;
}

uint32_t deviceNativeBuffers(const PrGpuDevice* device) {
    return sharedOf(device)->nativeBuffers;
}

uint32_t deviceAdoptedTextures(const PrGpuDevice* device) {
    return sharedOf(device)->adoptedTextures;
}

PrGpuDeviceStage deviceStage(const PrGpuDevice* device) {
    return sharedOf(device)->stage.load();
}

PrStatus deviceLostStatus(const PrGpuDevice* base) {
    const GpuSharedDevice* device = sharedOf(base);
    switch (device->stage.load()) {
        case PrGpuDeviceStage_Ready:
            return device->removed(device) ? PrStatus_Lost : PrStatus_Ok;
        case PrGpuDeviceStage_Failed:
            return device->failure;
        default:
            return PrStatus_Ok;
    }
}

// Waits for the device's creation, including its ready callback, then frees it with the backend's `destroy`.
void deviceDestroy(PrGpuDevice* base) {
    GpuSharedDevice* device = sharedOf(base);
    // A creation that the system finishes later on this thread cannot be waited for, so it frees the device itself.
    if (device->initialize == nullptr && device->stage.load() == PrGpuDeviceStage_Creating) {
        device->abandoned = true;
        return;
    }
    prMutexLock(&device->stageMutex);
    while (!device->created)
        prConditionWait(&device->stageSignal, &device->stageMutex);
    prMutexUnlock(&device->stageMutex);
    prConditionReset(&device->stageSignal);
    prMutexReset(&device->stageMutex);
    device->destroy(device);
}

// Runs the backend's initialization, publishes the stage that it reached, and calls the ready callback.
void deviceInitialize(void* PR_NULLABLE context) {
    GpuSharedDevice* device = static_cast<GpuSharedDevice*>(context);
    gpuSharedDeviceFinish(device, device->initialize(device));
}

bool sameSampler(const PrGpuSamplerDesc& a, const PrGpuSamplerDesc& b) {
    return a.magnify == b.magnify && a.minify == b.minify && a.mip == b.mip && a.address[0] == b.address[0] &&
        a.address[1] == b.address[1] && a.address[2] == b.address[2] && a.maxAnisotropy == b.maxAnisotropy &&
        a.compare == b.compare && a.minLod == b.minLod && a.maxLod == b.maxLod && a.lodBias == b.lodBias;
}

// Returns the sampler for the description, made on its first use.
PrStatus samplerIntern(PrGpuDevice* base, const PrGpuSamplerDesc* desc, PrGpuSampler* out) {
    GpuSharedDevice* device = sharedOf(base);
    prMutexLock(&device->mutex);
    for (uint32_t i = 0; i < device->samplers.count; ++i) {
        if (sameSampler(device->samplers.data[i].desc, *desc)) {
            *out = device->samplers.data[i].sampler;
            prMutexUnlock(&device->mutex);
            return PrStatus_Ok;
        }
    }
    PrStatus status = device->removed(device) ? PrStatus_Lost : device->samplerCreate(device, desc, out);
    if (status == PrStatus_Ok)
        device->samplers.push(GpuSharedSampler{*desc, *out});
    prMutexUnlock(&device->mutex);
    return status;
}

// Returns the pipeline that draws mip levels of `format`, made on first use, or zero if the device cannot make it.
PrGpuPipeline mipmapPipeline(GpuSharedDevice* device, PrGpuFormat format) {
    prMutexLock(&device->mutex);
    PrGpuPipeline pipeline{};
    for (uint32_t i = 0; i < device->mipmapPipelines.count; ++i) {
        if (device->mipmapPipelines.data[i].format == format)
            pipeline = device->mipmapPipelines.data[i].pipeline;
    }
    if (pipeline.id == 0) {
        if (device->mipmapLibrary == nullptr) {
            prGpuShaderLibraryCreate(device, kGpuSharedMipmapShaders, sizeof(kGpuSharedMipmapShaders),
                &device->mipmapLibrary);
        }
        if (device->mipmapLibrary != nullptr) {
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(device->mipmapLibrary);
            desc.vertex = "mipVertex";
            desc.fragment = "mipFragment";
            desc.formats.colorCount = 1;
            desc.formats.color[0] = format;
            desc.name = "mipmaps";
            if (prGpuPipelineCreateGraphics(device, &desc, &pipeline) == PrStatus_Ok)
                device->mipmapPipelines.push(GpuSharedMipmapPipeline{format, pipeline});
        }
    }
    prMutexUnlock(&device->mutex);
    return pipeline;
}

// A capture's function and context, and the swap chain's info for the texels that the read returns.
struct GpuSharedCapture {
    PrGpuCaptureFn capture;
    void* PR_NULLABLE context;
    PrGpuSwapChainInfo info;
};

void captureRead(void* PR_NULLABLE context, PrPixelView texels) {
    GpuSharedCapture* c = static_cast<GpuSharedCapture*>(context);
    c->capture(c->context, texels, c->info);
    prMemoryFree(c);
}

} // namespace

GpuSharedAdoption* PR_NULLABLE gpuSharedAdoptionCreate(PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context) {
    if (release == nullptr)
        return nullptr;
    GpuSharedAdoption* adoption = allocZeroed<GpuSharedAdoption>();
    adoption->references.storeRelaxed(1);
    adoption->release = release;
    adoption->context = context;
    return adoption;
}

void gpuSharedAdoptionRetain(GpuSharedAdoption* PR_NULLABLE adoption) {
    if (adoption != nullptr)
        adoption->references.fetchAdd(1);
}

void gpuSharedAdoptionRelease(GpuSharedAdoption* PR_NULLABLE adoption) {
    if (adoption == nullptr || adoption->references.fetchSub(1) != 1)
        return;
    adoption->release(adoption->context);
    prMemoryFree(adoption);
}

void gpuSharedDeviceInit(GpuSharedDevice* device) {
    device->destroyFn = deviceDestroy;
    device->infoFn = deviceInfo;
    device->shaderTargetFn = deviceShaderTarget;
    device->nativeTargetsFn = deviceNativeTargets;
    device->nativeTexturesFn = deviceNativeTextures;
    device->nativeBuffersFn = deviceNativeBuffers;
    device->adoptedTexturesFn = deviceAdoptedTextures;
    device->stageFn = deviceStage;
    device->lostStatusFn = deviceLostStatus;
    device->validationErrorsFn = gpuSharedDeviceValidationErrors;
    device->samplerInternFn = samplerIntern;
    device->stage.store(PrGpuDeviceStage_Creating);
    prMutexInit(&device->mutex);
    prMutexInit(&device->stageMutex);
    prConditionInit(&device->stageSignal);
    prGpuDeviceWorkInit(device);
}

void gpuSharedDeviceReset(GpuSharedDevice* device) {
    prGpuDeviceWorkReset(device);
    for (uint32_t i = 0; i < device->mipmapPipelines.count; ++i)
        device->pipelineReleaseFn(device, device->mipmapPipelines.data[i].pipeline);
    device->mipmapPipelines.reset();
    prGpuShaderLibraryDestroy(device->mipmapLibrary);
    device->mipmapLibrary = nullptr;
    device->samplers.reset();
    prMutexReset(&device->mutex);
}

uint32_t gpuSharedDeviceValidationErrors(PrGpuDevice* device) {
    return static_cast<GpuSharedDevice*>(device)->validationErrors.load();
}

PrGpuDeviceLimits gpuSharedDeviceLimits(PrGpuDeviceLimits asked) {
    const PrGpuDeviceLimits defaults = prGpuDeviceLimitsDefault();
    return PrGpuDeviceLimits{
        .resources = asked.resources != 0 ? asked.resources : defaults.resources,
        .samplers = asked.samplers != 0 ? asked.samplers : defaults.samplers,
        .pipelines = asked.pipelines != 0 ? asked.pipelines : defaults.pipelines,
    };
}

void gpuSharedDeviceStart(GpuSharedDevice* device, PrTaskPool* PR_NULLABLE pool, PrGpuDeviceReadyFn PR_NULLABLE ready,
        void* PR_NULLABLE readyContext) {
    PR_ASSERT(device->initialize != nullptr && device->removed != nullptr && device->destroy != nullptr);
    device->ready = ready;
    device->readyContext = readyContext;
    if (pool != nullptr)
        prTaskPoolPost(pool, deviceInitialize, device);
    else
        deviceInitialize(device);
}

void gpuSharedDeviceStartLater(GpuSharedDevice* device, PrGpuDeviceReadyFn PR_NULLABLE ready,
        void* PR_NULLABLE readyContext) {
    PR_ASSERT(device->removed != nullptr && device->destroy != nullptr);
    device->ready = ready;
    device->readyContext = readyContext;
}

void gpuSharedDeviceFinish(GpuSharedDevice* device, PrStatus status) {
    device->failure = status;
    device->stage.store(status == PrStatus_Ok ? PrGpuDeviceStage_Ready : PrGpuDeviceStage_Failed);
    if (device->abandoned) {
        device->created = true;
        if (status == PrStatus_Ok)
            device->waitIdleFn(device);
        deviceDestroy(device);
        return;
    }
    if (device->ready != nullptr)
        device->ready(device->readyContext, device);
    prMutexLock(&device->stageMutex);
    device->created = true;
    prConditionBroadcast(&device->stageSignal);
    prMutexUnlock(&device->stageMutex);
}

void gpuSharedSwapChainInit(GpuSharedSwapChain* swapChain, PrGpuDevice* device, const PrSurface* surface,
        const PrGpuSwapChainDesc* desc) {
    swapChain->device = device;
    swapChain->surface = *surface;
    swapChain->desc = *desc;
}

PrGpuDevice* gpuSharedCommandsDevice(const PrGpuCommands* commands) {
    return static_cast<const GpuSharedCommands*>(commands)->device;
}

PrGpuCommands* gpuSharedPassCommands(const PrGpuPass* pass) {
    return static_cast<const GpuSharedPass*>(pass)->commands;
}

PrGpuAttachmentFormats gpuSharedPassFormats(const PrGpuPass* pass) {
    return static_cast<const GpuSharedPass*>(pass)->formats;
}

PrUVec2 gpuSharedPassExtent(const PrGpuPass* pass) {
    return static_cast<const GpuSharedPass*>(pass)->extent;
}

PrGpuDevice* gpuSharedSwapChainDevice(const PrGpuSwapChain* swapChain) {
    return static_cast<const GpuSharedSwapChain*>(swapChain)->device;
}

PrGpuSwapChainInfo gpuSharedSwapChainInfo(const PrGpuSwapChain* swapChain) {
    const GpuSharedSwapChain* sc = static_cast<const GpuSharedSwapChain*>(swapChain);
    PrGpuSwapChainInfo info = sc->info;
    info.intent = sc->desc.intent;
    info.sync = sc->sync;
    // What a linear 1 is (PrGpuSwapChainInfo's unitNits): scRGB's 80 cd/m², PQ's 10000, and on Apple's platforms
    // extended sRGB's SDR white, which EDR keeps colors relative to.
    info.unitNits = 0.0f;
    if (info.space == PrColorSpace_Rec2100Pq)
        info.unitNits = 10000.0f;
#if !defined(__APPLE__)
    else if (info.space == PrColorSpace_SrgbLinear)
        info.unitNits = 80.0f;
#endif
    return info;
}

void gpuSharedSwapChainRequestCapture(PrGpuSwapChain* swapChain, PrGpuCaptureFn capture, void* PR_NULLABLE context) {
    GpuSharedSwapChain* s = static_cast<GpuSharedSwapChain*>(swapChain);
    s->capture = capture;
    s->captureContext = context;
    s->captureRequested = true;
}

void gpuSharedSwapChainCancelCapture(PrGpuSwapChain* swapChain) {
    GpuSharedSwapChain* s = static_cast<GpuSharedSwapChain*>(swapChain);
    s->captureRequested = false;
    if (s->captureTexture.id == 0) {
        s->capture = nullptr;
        s->captureContext = nullptr;
    }
}

bool gpuSharedSwapChainAcquireCapture(GpuSharedSwapChain* swapChain, PrUVec2 extent, PrGpuTexture* out) {
    if (!swapChain->captureRequested)
        return false;
    swapChain->captureRequested = false;
    // The texture has the surface's format, so that every pipeline made for the swap chain draws into it.
    PrGpuTextureDesc desc = prGpuTextureDesc2d(swapChain->info.format, extent,
        PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
    desc.name = "swap chain capture";
    PrGpuTexture texture{};
    if (prGpuTextureCreate(swapChain->device, &desc, &texture) != PrStatus_Ok)
        return false;
    swapChain->captureTexture = texture;
    *out = texture;
    return true;
}

bool gpuSharedSwapChainPresentCapture(GpuSharedSwapChain* swapChain, PrGpuCommands* commands) {
    PrGpuTexture texture = swapChain->captureTexture;
    if (texture.id == 0)
        return false;
    GpuSharedCapture* c = allocZeroed<GpuSharedCapture>();
    *c = GpuSharedCapture{swapChain->capture, swapChain->captureContext, prGpuSwapChainInfo(swapChain)};
    // The frame leaves the texture as it leaves a texture of the surface, in the accesses of Present.
    prGpuCommandsReadTexture(commands, texture, PrGpuAccessFlag_Present, captureRead, c);
    prGpuTextureRelease(swapChain->device, texture);
    swapChain->captureTexture = PrGpuTexture{};
    if (!swapChain->captureRequested) {
        swapChain->capture = nullptr;
        swapChain->captureContext = nullptr;
    }
    return true;
}

const PrGpuShaderEntry* gpuSharedLibraryEntries(const PrGpuShaderLibrary* library, uint32_t* count) {
    const GpuSharedLibrary* shared = static_cast<const GpuSharedLibrary*>(library);
    *count = shared->entryCount;
    return shared->entries;
}

void gpuSharedGenerateMipmaps(PrGpuCommands* commands, PrGpuTexture texture, PrGpuAccessFlags before) {
    GpuSharedDevice* device = sharedOf(static_cast<GpuSharedCommands*>(commands)->device);
    PrGpuTextureDesc desc = prGpuTextureDesc(device, texture);
    PrGpuPipeline pipeline = mipmapPipeline(device, desc.format);
    PrGpuSampler sampler{};
    PrGpuSamplerDesc linear = prGpuSamplerDescDefault(PrGpuFilter_Linear, PrGpuAddress_Clamp);
    linear.mip = PrGpuFilter_Nearest;
    if (pipeline.id == 0 || prGpuSamplerIntern(device, &linear, &sampler) != PrStatus_Ok)
        return;
    PrGpuSubresources first{.levels = 1, .layers = 1};
    prGpuCommandsPushGroup(commands, "mipmaps");
    prGpuCommandsTextureBarrier(commands, texture, first, before, PrGpuAccessFlag_FragmentRead);
    prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{.firstLevel = 1, .layers = 1},
        PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
    for (uint8_t level = 1; level < desc.levels; ++level) {
        PrGpuTexture from{};
        PrGpuTexture into{};
        PrGpuTextureViewDesc fromView{
            .kind = PrGpuTextureKind_2d,
            .subresources = PrGpuSubresources{.firstLevel = uint8_t(level - 1), .levels = 1, .layers = 1},
        };
        prGpuTextureCreateView(device, texture, &fromView, &from);
        PrGpuTextureViewDesc intoView{
            .kind = PrGpuTextureKind_2d,
            .subresources = PrGpuSubresources{.firstLevel = level, .levels = 1, .layers = 1},
        };
        prGpuTextureCreateView(device, texture, &intoView, &into);
        PrGpuPassDesc pass = prGpuPassDescColor(into, PrGpuLoad_Discard, PrColor{});
        pass.name = "mip level";
        prGpuCommandsSetTexture(commands, 0, from, sampler);
        PrGpuPass* p = prGpuPassBegin(commands, &pass);
        prGpuCommandsSetPipeline(commands, pipeline);
        prGpuPassDraw(p, 3, 1, 0, 0);
        prGpuPassEnd(p);
        prGpuTextureRelease(device, from);
        prGpuTextureRelease(device, into);
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{.firstLevel = level, .levels = 1, .layers = 1},
            PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_FragmentRead);
    }
    prGpuCommandsSetTexture(commands, 0, PrGpuTexture{}, PrGpuSampler{});
    prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{.layers = 1}, PrGpuAccessFlag_FragmentRead,
        PrGpuAccessFlag_ShaderRead);
    prGpuCommandsPopGroup(commands);
}

void gpuSharedSpanShares(GpuSpanRun* runs, uint32_t runCount, PrGpuSpanTime* times, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        times[i].share = 0;
    if (runCount == 0)
        return;
    // A sweep over the runs' starts and ends, in time order, with the spans that run between each and the next.
    struct Edge {
        double at;
        uint32_t span;
        bool starts;
    };
    RawArray<Edge> edges;
    edges.reserve(2 * runCount);
    for (uint32_t i = 0; i < runCount; ++i) {
        if (runs[i].span >= count || runs[i].end <= runs[i].begin)
            continue;
        edges.push(Edge{runs[i].begin, runs[i].span, true});
        edges.push(Edge{runs[i].end, runs[i].span, false});
    }
    sortItems(edges.span(), [](const Edge& a, const Edge& b) { return a.at < b.at; });
    RawArray<uint32_t> depth;           // by span, its runs that run
    depth.resize(count);
    prMemZero(depth.data, sizeof(uint32_t) * count);
    RawArray<uint32_t> running;         // the spans with runs that run
    double last = edges.count != 0 ? edges.data[0].at : 0;
    for (const Edge& e : edges.span()) {
        if (running.count != 0 && e.at > last) {
            double share = (e.at - last) / double(running.count);
            for (uint32_t span : running.span())
                times[span].share += share;
        }
        last = e.at;
        if (e.starts) {
            if (depth.data[e.span]++ == 0)
                running.push(e.span);
        } else if (--depth.data[e.span] == 0) {
            for (uint32_t k = 0; k < running.count; ++k) {
                if (running.data[k] == e.span) {
                    running.data[k] = running.last();
                    running.pop();
                    break;
                }
            }
        }
    }
    edges.reset();
    depth.reset();
    running.reset();
}

} // namespace pr_impl

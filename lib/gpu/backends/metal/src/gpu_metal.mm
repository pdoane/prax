// The Metal GPU backend, on Metal 3, which is the default Metal backend. pr/gpu_metal4.h is the same interface on Metal
// 4.
//
// Every encoder binds the heaps, the command buffer's latest root data and its slots, since Metal 3's bindings end with
// their encoder. Metal snapshots them at each draw and dispatch. A device without Metal 3, or one created `slotsOnly`,
// has no bindless: its pipelines may not read the heaps, which their reflection shows.
//
// Metal 3 orders nothing between encoders that use untracked resources, so the device orders them with a chain of
// fences on the queue. Metal evaluates a fence in the order that command buffers are committed, so a wait pairs with
// the last update before it in the queue, whichever thread recorded it and whenever. Each encoder waits on the order
// fence and updates it at its end, so that encoders run in the order of the queue, and a barrier only has to begin a
// new encoder. Render encoders wait on it only before their fragment stage, so that vertex work can overlap the
// fragment work before it, unless a barrier asked otherwise. A barrier that holds the vertex stage updates the vertex
// fence, which render encoders wait on before their vertex stage, and which an empty encoder in the chain updates.
// Dispatches between two barriers share an encoder, and run concurrently, and so do builds of acceleration structures.
//
// Uploads are copied in a command buffer of the device's own, committed just before the next submission, or sooner once
// its staging fills a few blocks. Its encoders join the chain, and it updates the vertex fence as well.
//
// A swap chain that presents with the window's display transaction commits, waits for the command buffer to be
// scheduled, and presents on the thread that runs the window. A threaded one presents through the command buffer.
//
// A span (prGpuCommandsBeginSpan) is timed by the encoders that it holds. Apple's GPUs sample timestamps only at the
// boundaries of an encoder's stages, so a span begins and ends its own encoders, and each of them samples the start and
// the end of each of its stages into the command buffer's counter sample buffer. The span runs from the earliest of
// those samples to the latest.

#include "pr/gpu_metal.h"

#include "pr/alloc.h"
#include "pr/apple_string.h"
#include "pr/assert.h"
#include "pr/mem.h"

#include "gpu/backends/shared/src/gpu_shared_metal.h"
#include "gpu/backends/shared/src/gpu_shared_metal_ray.h"

namespace pr_impl {

namespace {

// The functions of the device's objects, which their creation installs.
extern const PrGpuCommands kCommandsFunctions;
extern const PrGpuPass kPassFunctions;
extern const PrGpuSwapChain kSwapChainFunctions;

// What a binding holds for the next encoders.
struct RootBinding {
    id<MTLBuffer> PR_NULLABLE buffer;   // held by the command buffer's stream
    uint64_t offset;
};

// The samples of a counter sample buffer, which holds at most 32 KB of them.
constexpr uint32_t kSpanSamples = 4096;

// The samples of the encoders of a span: those from `first` up to `end`.
struct SpanSamples {
    uint32_t first;
    uint32_t end;
};

// A function that a command buffer calls with the times of its spans once it is done.
struct SpansDone {
    PrGpuSpansFn spans;
    void* PR_NULLABLE context;
};

// What a command buffer's completion needs to report the times of its spans. The completion frees it.
struct SpanReport {
    id<MTLCounterSampleBuffer> samples; // retained
    uint32_t sampleCount;
    RawArray<SpanSamples> spans;
    RawArray<SpansDone> dones;
};

struct Commands : GpuMetalCommands {
    id<MTLCommandBuffer> buffer;                       // retained
    id<MTLComputeCommandEncoder> PR_NULLABLE compute;  // the open encoder of dispatches, retained
    id<MTLBlitCommandEncoder> PR_NULLABLE blit;        // the open encoder of copies, retained

    // The open encoder of builds of acceleration structures, retained.
    id<MTLAccelerationStructureCommandEncoder> PR_NULLABLE structures;

    RootBinding push;
    RootBinding uniforms;
    uint32_t passGroups;                               // debug groups pushed on the open pass's encoder
    uint32_t passPops;                                 // pops of groups outside the open pass, which wait for its end

    // The timing of spans: whether one is open, the buffer that the encoders sample into, which the device lends at the
    // first span, the samples taken, the spans and the functions that take their times.
    bool inSpan;
    id<MTLCounterSampleBuffer> PR_NULLABLE samples;    // retained
    uint32_t sampleCount;
    RawArray<SpanSamples> spans;
    RawArray<SpansDone> spansDones;
};

struct Device : GpuMetalDevice {
    PrGpuMetalOptions options;              // what the device is created over

    id<MTLFence> orderFence;                // retained
    id<MTLFence> vertexFence;               // retained

    // The open batch of uploads: its command buffer and encoder.
    id<MTLCommandBuffer> PR_NULLABLE uploads;            // retained
    id<MTLBlitCommandEncoder> PR_NULLABLE uploadEncoder; // retained

    id<MTLCommandBuffer> PR_NULLABLE spareUploads;       // retained; the command buffer that the next batch opens with

    // The counter set of timestamps, or nil if the device cannot sample them at the boundaries of an encoder's stages,
    // and the sample buffers that no command buffer holds, under the mutex.
    id<MTLCounterSet> PR_NULLABLE timestamps;            // retained
    RawArray<id<MTLCounterSampleBuffer>> freeSamples;    // retained

    // A CPU time and the GPU's timestamp at that time, taken when the device opened, which convert the GPU's ticks to
    // nanoseconds.
    MTLTimestamp cpuBase;
    MTLTimestamp gpuBase;
};

Device* deviceFrom(PrGpuDevice* device) {
    return static_cast<Device*>(device);
}

Device* deviceFrom(GpuMetalDevice* device) {
    return static_cast<Device*>(device);
}

Commands* commandsFrom(PrGpuCommands* commands) {
    return static_cast<Commands*>(commands);
}

id<MTLRenderCommandEncoder> passEncoder(GpuMetalPass* pass) {
    return pass->encoder;
}

id<MTLCommandBuffer> newCommandBuffer(Device* d) {
    // The device keeps what work uses until the work is done, so the command buffer retains nothing.
    return [[static_cast<id<MTLCommandQueue>>(d->queue) commandBufferWithUnretainedReferences] retain];
}

// Returns true if a sampled timestamp holds a time: a stage that did not run samples none.
bool sampled(MTLTimestamp timestamp) {
    return timestamp != 0 && timestamp != MTLCounterErrorValue;
}

// Returns the ticks during which at least one stage of an encoder sampled from `first` up to `end` ran. The samples are
// pairs of a stage's start and end. The time that a render encoder's fragment stage waits for the work before it, after
// its vertex stage, is not counted.
MTLTimestamp stagesBusy(const MTLCounterResultTimestamp* samples, uint32_t first, uint32_t end) {
    // The stages, sorted by their starts by insertion: a span holds few encoders.
    struct Stage {
        MTLTimestamp start;
        MTLTimestamp end;
    };
    constexpr uint32_t kMostStages = 256;
    Stage stages[kMostStages];
    uint32_t count = 0;
    for (uint32_t i = first; i + 1 < end && count < kMostStages; i += 2) {
        Stage stage{samples[i].timestamp, samples[i + 1].timestamp};
        if (!sampled(stage.start) || !sampled(stage.end) || stage.end < stage.start)
            continue;
        uint32_t at = count++;
        for (; at > 0 && stages[at - 1].start > stage.start; --at)
            stages[at] = stages[at - 1];
        stages[at] = stage;
    }
    MTLTimestamp busy = 0;
    MTLTimestamp covered = 0;   // the latest end of the stages counted so far
    for (uint32_t i = 0; i < count; ++i) {
        if (stages[i].end <= covered)
            continue;
        busy += stages[i].end - (stages[i].start > covered ? stages[i].start : covered);
        covered = stages[i].end;
    }
    return busy;
}

// Calls the functions that take the times of a command buffer's spans, and frees the report. A command buffer that
// failed reports no spans.
void spansReport(Device* d, SpanReport* report, bool failed) {
    uint32_t count = report->spans.count;
    PrGpuSpanTime* times = static_cast<PrGpuSpanTime*>(prMemoryAlloc(sizeof(PrGpuSpanTime) * (count + 1)));
    prMemZero(times, sizeof(PrGpuSpanTime) * (count + 1));
    if (!failed && report->samples != nil && report->sampleCount != 0) {
        NSData* data = [report->samples resolveCounterRange:NSMakeRange(0, report->sampleCount)];
        const MTLCounterResultTimestamp* samples = static_cast<const MTLCounterResultTimestamp*>(data.bytes);
        uint32_t resolved = data != nil ? uint32_t(data.length / sizeof(MTLCounterResultTimestamp)) : 0;
        // The GPU's ticks are converted to nanoseconds over the time since the device opened.
        MTLTimestamp cpu = 0;
        MTLTimestamp gpu = 0;
        [d->device sampleTimestamps:&cpu gpuTimestamp:&gpu];
        double nanoseconds = gpu > d->gpuBase ? double(cpu - d->cpuBase) / double(gpu - d->gpuBase) : 1;
        MTLTimestamp origin = MTLCounterErrorValue;
        for (uint32_t i = 0; i < resolved; ++i) {
            if (sampled(samples[i].timestamp) && samples[i].timestamp < origin)
                origin = samples[i].timestamp;
        }
        for (uint32_t s = 0; s < count; ++s) {
            const SpanSamples& span = report->spans.data[s];
            MTLTimestamp first = MTLCounterErrorValue;
            MTLTimestamp last = 0;
            for (uint32_t i = span.first; i < span.end && i < resolved; ++i) {
                MTLTimestamp t = samples[i].timestamp;
                if (!sampled(t))
                    continue;
                first = t < first ? t : first;
                last = t > last ? t : last;
            }
            if (last >= first && last != 0) {
                times[s].begin = double(first - origin) * nanoseconds * 1e-9;
                times[s].end = double(last - origin) * nanoseconds * 1e-9;
                times[s].busy = double(stagesBusy(samples, span.first, span.end < resolved ? span.end : resolved)) *
                    nanoseconds * 1e-9;
            }
        }
    }
    for (const SpansDone& done : report->dones.span())
        done.spans(done.context, failed ? nullptr : times, failed ? 0 : count);
    prMemoryFree(times);
    if (report->samples != nil) {
        prMutexLock(&d->mutex);
        d->freeSamples.push(report->samples);
        prMutexUnlock(&d->mutex);
    }
    report->spans.reset();
    report->dones.reset();
    prMemoryFree(report);
}

// Commits a command buffer, which reaches `fence` once it is done and the functions that wait for it have run. Takes
// the copied `dones` and the report of the spans. The caller holds the mutex.
void commit(Device* d, id<MTLCommandBuffer> buffer, PrGpuFence fence, GpuMetalDone* PR_NULLABLE dones,
        uint32_t doneCount, SpanReport* PR_NULLABLE report) {
    Device* owner = d;
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
        double seconds = done.error == nil ? done.GPUEndTime - done.GPUStartTime : 0;
        if (report != nullptr)
            spansReport(owner, report, done.error != nil);
        gpuMetalSubmissionDone(owner, fence, dones, doneCount, done.error, PrGpuOutcome_Done, seconds);
    }];
    // Metal calls the handler on a thread of its own, after the commit.
    PR_THREAD_HANDOFF_SEND(dones);
    [buffer commit];
}

// ---------------------------------------------------------------------------------------------------------------------
// Uploads

id<MTLBlitCommandEncoder> newUploadEncoder(Device* d) {
    id<MTLBlitCommandEncoder> encoder = [[d->uploads blitCommandEncoder] retain];
    [encoder waitForFence:d->orderFence];
    return encoder;
}

// Makes the command buffer that the next batch of uploads opens with. The queue makes a command buffer only while fewer
// than its most are incomplete, so a new one can wait for another to complete. The handlers of completed command
// buffers take the mutex, so the command buffer is made without it.
void uploadsPrepare(GpuMetalDevice* device) {
    Device* d = deviceFrom(device);
    if (d->spareUploads != nil)
        return;
    prMutexUnlock(&d->mutex);
    id<MTLCommandBuffer> buffer = newCommandBuffer(d);
    prMutexLock(&d->mutex);
    if (d->spareUploads == nil)
        d->spareUploads = buffer;
    else
        [buffer release];
}

// Opens the batch of uploads if it is not open. It waits for the work before it, which may read what it writes.
void uploadsOpen(GpuMetalDevice* device) {
    Device* d = deviceFrom(device);
    if (d->uploads != nil)
        return;
    d->uploads = d->spareUploads != nil ? d->spareUploads : newCommandBuffer(d);
    d->spareUploads = nil;
    d->uploads.label = @"uploads";
    d->uploadEncoder = newUploadEncoder(d);
    d->uploadSerial = d->serial++;
    d->inFlight.push(GpuMetalInFlight{d->uploadSerial, 0});
}

// Commits the open batch of uploads, ahead of whatever is submitted after it. Its copies into buffers are disjoint, so
// they go at once. Every stage of the work after it waits for it.
void uploadsSubmit(GpuMetalDevice* device) {
    Device* d = deviceFrom(device);
    if (d->uploads == nil)
        return;
    gpuMetalEncodeUploadCopies(d, d->uploadEncoder);
    [d->uploadEncoder updateFence:d->vertexFence];
    [d->uploadEncoder updateFence:d->orderFence];
    [d->uploadEncoder endEncoding];
    [d->uploadEncoder release];
    d->uploadEncoder = nil;
    gpuMetalCommitResidency(d);
    PrGpuFence fence = ++d->submitted;
    commit(d, d->uploads, fence, nullptr, 0, nullptr);
    gpuMetalUploadsRecord(d, fence);
    [d->uploads release];
    d->uploads = nil;
}

void uploadsCopyTexture(GpuMetalDevice* device, const GpuMetalTextureCopy& copy) {
    Device* d = deviceFrom(device);
    if (copy.barrier) {
        [d->uploadEncoder updateFence:d->orderFence];
        [d->uploadEncoder endEncoding];
        [d->uploadEncoder release];
        d->uploadEncoder = newUploadEncoder(d);
    }
    gpuMetalEncodeTextureCopy(d->uploadEncoder, copy);
}

// ---------------------------------------------------------------------------------------------------------------------
// The device

// Frees the device, whether its initialization succeeded or failed.
void destroyDevice(GpuSharedDevice* device) {
    Device* d = static_cast<Device*>(device);
    @autoreleasepool {
        [d->orderFence release];
        [d->vertexFence release];
        [d->spareUploads release];
        [d->timestamps release];
        for (id<MTLCounterSampleBuffer> samples : d->freeSamples.span())
            [samples release];
        d->freeSamples.reset();
        gpuMetalDeviceReset(d);
    }
    prMemoryFree(d);
}

// ---------------------------------------------------------------------------------------------------------------------
// Pipelines

PrStatus graphicsPipelineCreate(PrGpuDevice* device, const PrGpuGraphicsPipelineDesc* desc,
        const PrGpuShaderEntry* vertex, const PrGpuShaderEntry* PR_NULLABLE fragment, PrGpuPipeline* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        id<MTLLibrary> library = static_cast<const GpuMetalLibrary*>(desc->library)->library;
        MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor new] autorelease];
        MTLFunctionConstantValues* constants = gpuMetalFunctionConstants(d);
        pd.vertexFunction = [[library newFunctionWithName:prAppleNSString(vertex->name) constantValues:constants
            error:nil] autorelease];
        if (fragment != nullptr) {
            pd.fragmentFunction = [[library newFunctionWithName:prAppleNSString(fragment->name) constantValues:constants
                error:nil] autorelease];
        }
        pd.vertexDescriptor = gpuMetalVertexDescriptor(desc->vertexLayout);
        pd.rasterSampleCount = desc->formats.samples;
        pd.inputPrimitiveTopology = gpuMetalTopologyClass(desc->topology);
        pd.maxVertexAmplificationCount = gpuMetalAmplification(d, desc->formats.viewCount);
        if (desc->name.size != 0)
            pd.label = prAppleNSString(desc->name);
        for (uint8_t i = 0; i < desc->formats.colorCount; ++i) {
            MTLRenderPipelineColorAttachmentDescriptor* a = pd.colorAttachments[i];
            const PrGpuBlend& blend = desc->blend[i];
            a.blendingEnabled = blend.enabled;
            gpuMetalColorAttachmentFill(a, desc->formats.color[i], blend);
        }
        if (prGpuFormatIsDepthStencil(desc->formats.depthStencil)) {
            pd.depthAttachmentPixelFormat = gpuMetalPixelFormat(desc->formats.depthStencil);
            if (desc->formats.depthStencil == PrGpuFormat_D32FS8)
                pd.stencilAttachmentPixelFormat = pd.depthAttachmentPixelFormat;
        }
        NSError* error = nil;
        MTLRenderPipelineReflection* reflection = nil;
        MTLPipelineOption options = d->bindless ? MTLPipelineOptionNone : MTLPipelineOptionBindingInfo;
        id<MTLRenderPipelineState> state = [d->device newRenderPipelineStateWithDescriptor:pd options:options
            reflection:&reflection error:&error];
        if (state == nil) {
            NSLog(@"lib/gpu: Metal made no pipeline for %@: %@", pd.vertexFunction, error);
            return PrStatus_NotSupported;
        }
        bool readsHeaps = gpuMetalBindingsReadHeaps(reflection.vertexBindings) ||
            gpuMetalBindingsReadHeaps(reflection.fragmentBindings);
        if (!d->bindless && readsHeaps) {
            [state release];
            return PrStatus_NotSupported;
        }
        GpuMetalPipeline p = gpuMetalPipelineFromDesc(d, desc);
        p.state = state;
        uint32_t id = gpuMetalPipelineAdd(d, p);
        if (id == 0) {
            [p.state release];
            [p.depthStencil release];
            return PrStatus_Limit;
        }
        out->id = id;
        return PrStatus_Ok;
    }
}

PrStatus computePipelineCreate(PrGpuDevice* device, const PrGpuShaderLibrary* library, const PrGpuShaderEntry* compute,
        PrStringView name, PrGpuPipeline* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        MTLComputePipelineDescriptor* pd = [[MTLComputePipelineDescriptor new] autorelease];
        id<MTLLibrary> shaders = static_cast<const GpuMetalLibrary*>(library)->library;
        pd.computeFunction = [[shaders newFunctionWithName:prAppleNSString(compute->name)] autorelease];
        if (name.size != 0)
            pd.label = prAppleNSString(name);
        NSError* error = nil;
        MTLComputePipelineReflection* reflection = nil;
        MTLPipelineOption options = d->bindless ? MTLPipelineOptionNone : MTLPipelineOptionBindingInfo;
        id<MTLComputePipelineState> state = [d->device newComputePipelineStateWithDescriptor:pd options:options
            reflection:&reflection error:&error];
        if (state == nil) {
            NSLog(@"lib/gpu: Metal made no compute pipeline: %@", error);
            return PrStatus_NotSupported;
        }
        if (!d->bindless && gpuMetalBindingsReadHeaps(reflection.bindings)) {
            [state release];
            return PrStatus_NotSupported;
        }
        GpuMetalPipeline p{};
        p.compute = true;
        p.state = state;
        p.groupSize = MTLSizeMake(compute->groupSize.width, compute->groupSize.height, compute->groupSize.depth);
        uint32_t id = gpuMetalPipelineAdd(d, p);
        if (id == 0) {
            [state release];
            return PrStatus_Limit;
        }
        out->id = id;
        return PrStatus_Ok;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Command buffers

// Ends the open encoder of dispatches or of copies, joining the chain of fences.
void endEncoders(Device* d, Commands* c) {
    if (c->compute != nil) {
        [c->compute updateFence:d->orderFence];
        [c->compute endEncoding];
        [c->compute release];
        c->compute = nil;
    }
    if (c->blit != nil) {
        [c->blit updateFence:d->orderFence];
        [c->blit endEncoding];
        [c->blit release];
        c->blit = nil;
    }
    if (c->structures != nil) {
        [c->structures updateFence:d->orderFence];
        [c->structures endEncoding];
        [c->structures release];
        c->structures = nil;
    }
}

// The value of spanSamples for an encoder that samples nothing.
constexpr uint32_t kNoSamples = UINT32_MAX;

// Returns the first of `count` samples for an encoder of the open span, or kNoSamples outside a span, past the most
// spans, or once the command buffer's sample buffer is full.
uint32_t spanSamples(Device* d, Commands* c, uint32_t count) {
    if (!c->inSpan || c->spans.count > kPrGpuMaxSpans)
        return kNoSamples;
    if (c->samples == nil) {
        prMutexLock(&d->mutex);
        if (d->freeSamples.count != 0) {
            c->samples = d->freeSamples.last();
            d->freeSamples.pop();
        }
        prMutexUnlock(&d->mutex);
    }
    if (c->samples == nil) {
        MTLCounterSampleBufferDescriptor* desc = [[MTLCounterSampleBufferDescriptor new] autorelease];
        desc.counterSet = d->timestamps;
        desc.storageMode = MTLStorageModeShared;
        desc.sampleCount = kSpanSamples;
        c->samples = [d->device newCounterSampleBufferWithDescriptor:desc error:nil];
    }
    if (c->samples == nil || c->sampleCount + count > kSpanSamples)
        return kNoSamples;
    uint32_t first = c->sampleCount;
    c->sampleCount += count;
    c->spans.last().end = c->sampleCount;
    return first;
}

// Returns the encoder of dispatches, begun after the last barrier.
id<MTLComputeCommandEncoder> computeEncoder(Device* d, Commands* c) {
    if (c->compute == nil) {
        endEncoders(d, c);
        uint32_t sample = spanSamples(d, c, 2);
        if (sample == kNoSamples) {
            c->compute = [[c->buffer computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent] retain];
        } else {
            MTLComputePassDescriptor* cp = [MTLComputePassDescriptor computePassDescriptor];
            cp.dispatchType = MTLDispatchTypeConcurrent;
            cp.sampleBufferAttachments[0].sampleBuffer = c->samples;
            cp.sampleBufferAttachments[0].startOfEncoderSampleIndex = sample;
            cp.sampleBufferAttachments[0].endOfEncoderSampleIndex = sample + 1;
            c->compute = [[c->buffer computeCommandEncoderWithDescriptor:cp] retain];
        }
        [c->compute waitForFence:d->orderFence];
        [c->compute setBuffer:c->push.buffer offset:c->push.offset atIndex:GpuMetalBinding_Push];
        [c->compute setBuffer:c->uniforms.buffer offset:c->uniforms.offset atIndex:GpuMetalBinding_Uniforms];
        [c->compute setBuffer:d->resourceHeap offset:0 atIndex:GpuMetalBinding_Resources];
        [c->compute setBuffer:d->samplerHeap offset:0 atIndex:GpuMetalBinding_Samplers];
        const GpuMetalSlots& slots = c->slots;
        [c->compute setBuffers:slots.buffers offsets:slots.bufferOffsets
            withRange:NSMakeRange(GpuMetalBinding_Buffers, GpuMetalBinding_View - GpuMetalBinding_Buffers)];
        [c->compute setTextures:slots.textures withRange:NSMakeRange(0, GpuMetalTextureBinding_Count)];
        [c->compute setSamplerStates:slots.samplers withRange:NSMakeRange(0, kGpuMetalTextureSlots)];
    }
    return c->compute;
}

// Returns the encoder of copies, begun after the last barrier.
id<MTLBlitCommandEncoder> blitEncoder(Device* d, Commands* c) {
    if (c->blit == nil) {
        endEncoders(d, c);
        uint32_t sample = spanSamples(d, c, 2);
        if (sample == kNoSamples) {
            c->blit = [[c->buffer blitCommandEncoder] retain];
        } else {
            MTLBlitPassDescriptor* bp = [MTLBlitPassDescriptor blitPassDescriptor];
            bp.sampleBufferAttachments[0].sampleBuffer = c->samples;
            bp.sampleBufferAttachments[0].startOfEncoderSampleIndex = sample;
            bp.sampleBufferAttachments[0].endOfEncoderSampleIndex = sample + 1;
            c->blit = [[c->buffer blitCommandEncoderWithDescriptor:bp] retain];
        }
        [c->blit waitForFence:d->orderFence];
    }
    return c->blit;
}

// Returns the encoder of builds of acceleration structures, begun after the last barrier.
id<MTLAccelerationStructureCommandEncoder> structureEncoder(Device* d, Commands* c) {
    if (c->structures == nil) {
        endEncoders(d, c);
        uint32_t sample = spanSamples(d, c, 2);
        if (sample == kNoSamples) {
            c->structures = [[c->buffer accelerationStructureCommandEncoder] retain];
        } else {
            MTLAccelerationStructurePassDescriptor* ap = [MTLAccelerationStructurePassDescriptor
                accelerationStructurePassDescriptor];
            ap.sampleBufferAttachments[0].sampleBuffer = c->samples;
            ap.sampleBufferAttachments[0].startOfEncoderSampleIndex = sample;
            ap.sampleBufferAttachments[0].endOfEncoderSampleIndex = sample + 1;
            c->structures = [[c->buffer accelerationStructureCommandEncoderWithDescriptor:ap] retain];
        }
        [c->structures waitForFence:d->orderFence];
    }
    return c->structures;
}

// Records a build into the encoder of builds. A top level's instances go into the stream. An update refits the
// structure in place.
void commandsBuildStructure(PrGpuCommands* commands, const PrGpuStructureBuild* build) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    @autoreleasepool {
        const GpuMetalStructure& s = d->resources[build->structure.id].structure;
        MTLAccelerationStructureDescriptor* descriptor = nil;
        if (s.kind == PrGpuStructureKind_Bottom) {
            descriptor = gpuMetalBottomDescriptor(d, build->triangles, build->geometryCount, s.flags);
        } else {
            id<MTLBuffer> instances = nil;
            uint64_t offset = 0;
            if (!gpuMetalInstancesWrite(d, c, build, &instances, &offset))
                return;
            MTLInstanceAccelerationStructureDescriptor* top = [MTLInstanceAccelerationStructureDescriptor descriptor];
            top.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeIndirect;
            top.instanceDescriptorBuffer = instances;
            top.instanceDescriptorBufferOffset = offset;
            top.instanceCount = build->instanceCount;
            top.usage = gpuMetalStructureUsage(s.flags);
            descriptor = top;
        }
        id<MTLBuffer> scratch = gpuMetalScratch(d, build->update ? s.updateScratch : s.buildScratch);
        if (scratch == nil)
            return;
        id<MTLAccelerationStructure> structure = gpuMetalStructure(d, build->structure.id);
        id<MTLAccelerationStructureCommandEncoder> e = structureEncoder(d, c);
        if (build->update) {
            [e refitAccelerationStructure:structure descriptor:descriptor destination:nil scratchBuffer:scratch
                scratchBufferOffset:0];
        } else {
            [e buildAccelerationStructure:structure descriptor:descriptor scratchBuffer:scratch scratchBufferOffset:0];
        }
    }
}

bool commandsBegin(PrGpuDevice* device, const PrGpuCommandsOptions* options, PrGpuCommands* PR_NULLABLE* PR_NONNULL out) {
    Device* d = deviceFrom(device);
    @autoreleasepool {
        Commands* c = allocZeroed<Commands>();
        prMutexLock(&d->mutex);
        gpuMetalCollect(d);
        gpuMetalCommandsInit(d, c);
        prMutexUnlock(&d->mutex);
        if (options->native != nullptr) {
            c->native = true;
            c->buffer = [static_cast<id<MTLCommandBuffer>>(options->native) retain];
        } else {
            c->buffer = newCommandBuffer(d);
        }
        *out = c;
        return true;
    }
}

// Copies root data into the stream, and binds it on the encoder that is open.
void setRoot(PrGpuDevice* device, PrGpuCommands* commands, const void* data, uint32_t size, uint32_t binding,
        RootBinding* root) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    Commands* c = commandsFrom(commands);
    uint32_t slot = 0;
    uint64_t offset = 0;
    void* bytes = gpuMetalStream(d, c, size != 0 ? size : 16, kGpuMetalRootAlignment, &slot, &offset);
    prMemCopy(bytes, data, size);
    if (slot == 0)
        return;
    *root = RootBinding{gpuMetalBuffer(d, slot), offset};
    if (c->pass != nullptr) {
        id<MTLRenderCommandEncoder> encoder = passEncoder(c->pass);
        [encoder setVertexBuffer:root->buffer offset:offset atIndex:binding];
        [encoder setFragmentBuffer:root->buffer offset:offset atIndex:binding];
    } else if (c->compute != nil) {
        [c->compute setBuffer:root->buffer offset:offset atIndex:binding];
    }
}

void commandsSetPush(PrGpuCommands* commands, const void* data, uint32_t size) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    setRoot(device, commands, data, size, GpuMetalBinding_Push, &commandsFrom(commands)->push);
}

void commandsSetUniforms(PrGpuCommands* commands, const void* data, uint32_t size) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    setRoot(device, commands, data, size, GpuMetalBinding_Uniforms, &commandsFrom(commands)->uniforms);
}

// Binds a buffer slot on the encoder that is open, as gpuMetalSlotsSetBuffer recorded it at `index`.
void bindBufferSlot(Commands* c, uint32_t index) {
    uint32_t at = index - GpuMetalBinding_Buffers;
    id<MTLBuffer> buffer = c->slots.buffers[at];
    NSUInteger offset = c->slots.bufferOffsets[at];
    if (c->pass != nullptr) {
        id<MTLRenderCommandEncoder> encoder = passEncoder(c->pass);
        [encoder setVertexBuffer:buffer offset:offset atIndex:index];
        [encoder setFragmentBuffer:buffer offset:offset atIndex:index];
        gpuMetalPassChanged(c->pass, PrGpuNativeStateFlag_Bindings);
    } else if (c->compute != nil) {
        [c->compute setBuffer:buffer offset:offset atIndex:index];
    }
}

// Binds a texture slot, and a Texture slot's sampler, on the encoder that is open.
void bindTextureSlot(Commands* c, uint32_t index, bool sampled) {
    id<MTLTexture> texture = c->slots.textures[index];
    id<MTLSamplerState> sampler = sampled ? c->slots.samplers[index] : nil;
    if (c->pass != nullptr) {
        id<MTLRenderCommandEncoder> encoder = passEncoder(c->pass);
        [encoder setVertexTexture:texture atIndex:index];
        [encoder setFragmentTexture:texture atIndex:index];
        if (sampled) {
            [encoder setVertexSamplerState:sampler atIndex:index];
            [encoder setFragmentSamplerState:sampler atIndex:index];
        }
        gpuMetalPassChanged(c->pass, PrGpuNativeStateFlag_Bindings);
    } else if (c->compute != nil) {
        [c->compute setTexture:texture atIndex:index];
        if (sampled)
            [c->compute setSamplerState:sampler atIndex:index];
    }
}

void commandsSetBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    Commands* c = commandsFrom(commands);
    bindBufferSlot(c, gpuMetalSlotsSetBuffer(gpuMetalDeviceFrom(c->device), c, slot, buffer, offset));
}

void passSetVertexBuffer(PrGpuPass* handle, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    const GpuMetalDevice* d = gpuMetalDeviceFrom(pass->commands->device);
    [passEncoder(pass) setVertexBuffer:gpuMetalBuffer(d, buffer.id) offset:offset atIndex:GpuMetalBinding_Vertices + slot];
    gpuMetalPassChanged(pass, PrGpuNativeStateFlag_VertexBuffers);
}

void commandsSetRwBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    Commands* c = commandsFrom(commands);
    bindBufferSlot(c, gpuMetalSlotsSetRwBuffer(gpuMetalDeviceFrom(c->device), c, slot, buffer, offset));
}

void commandsSetTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler) {
    Commands* c = commandsFrom(commands);
    bindTextureSlot(c, gpuMetalSlotsSetTexture(gpuMetalDeviceFrom(c->device), c, slot, texture, sampler), true);
}

void commandsSetRwTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture) {
    Commands* c = commandsFrom(commands);
    bindTextureSlot(c, gpuMetalSlotsSetRwTexture(gpuMetalDeviceFrom(c->device), c, slot, texture), false);
}

void commandsDispatch(PrGpuCommands* commands, PrGpuExtent groups) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    const GpuMetalPipeline& p = d->pipelines[c->pipeline];
    PR_ASSERT(p.compute);
    id<MTLComputeCommandEncoder> e = computeEncoder(d, c);
    [e setComputePipelineState:p.state];
    [e dispatchThreadgroups:MTLSizeMake(groups.width, groups.height, groups.depth) threadsPerThreadgroup:p.groupSize];
}

void commandsDispatchIndirect(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    const GpuMetalPipeline& p = d->pipelines[c->pipeline];
    id<MTLComputeCommandEncoder> e = computeEncoder(d, c);
    [e setComputePipelineState:p.state];
    [e dispatchThreadgroupsWithIndirectBuffer:gpuMetalBuffer(d, buffer.id) indirectBufferOffset:offset
        threadsPerThreadgroup:p.groupSize];
}

void commandsCopyBuffer(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset,
        PrGpuBuffer target, uint64_t targetOffset, uint64_t size) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    [blitEncoder(d, commandsFrom(commands)) copyFromBuffer:gpuMetalBuffer(d, source.id) sourceOffset:sourceOffset
        toBuffer:gpuMetalBuffer(d, target.id) destinationOffset:targetOffset size:size];
}

void commandsCopyTexture(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    gpuMetalEncodeCopyTexture(d, blitEncoder(d, commandsFrom(commands)), source, sourceRegion, target, targetRegion);
}

void commandsCopyBufferToTexture(PrGpuCommands* commands, PrGpuBuffer source,
        uint64_t sourceOffset, uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target,
        const PrGpuTextureRegion* targetRegion) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    gpuMetalEncodeCopyBufferToTexture(d, blitEncoder(d, commandsFrom(commands)), source, sourceOffset, rowBytes,
        layerBytes, target, targetRegion);
}

void commandsCopyTextureToBuffer(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
        uint32_t layerBytes) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    gpuMetalEncodeCopyTextureToBuffer(d, blitEncoder(d, commandsFrom(commands)), source, sourceRegion, target,
        targetOffset, rowBytes, layerBytes);
}

// A command buffer takes debug groups only between encoders, so a group in a pass goes on the pass's encoder, and a
// group begun outside a pass that ends in one ends with the pass. A group begun in a pass ends in it.
void commandsPushGroup(PrGpuCommands* commands, PrStringView name) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    @autoreleasepool {
        if (c->pass != nullptr) {
            [passEncoder(c->pass) pushDebugGroup:prAppleNSString(name)];
            ++c->passGroups;
        } else {
            endEncoders(d, c);
            [c->buffer pushDebugGroup:prAppleNSString(name)];
        }
    }
}

void commandsPopGroup(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    if (c->pass != nullptr) {
        if (c->passGroups != 0) {
            [passEncoder(c->pass) popDebugGroup];
            --c->passGroups;
        } else {
            ++c->passPops;
        }
    } else {
        endEncoders(d, c);
        [c->buffer popDebugGroup];
    }
}

// Begins a new encoder for the work after the barrier, which the chain of fences then orders. A barrier that holds the
// vertex stage brings the vertex fence up to date on an empty encoder of the chain.
void barrier(Device* d, Commands* c, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    MTLStages wait = gpuMetalStages(before);
    MTLStages hold = gpuMetalStages(after);
    if (wait == 0 || hold == 0)
        return;
    PR_ASSERT(c->pass == nullptr);
    endEncoders(d, c);
    if ((hold & MTLStageVertex) != 0) {
        @autoreleasepool {
            id<MTLBlitCommandEncoder> sync = [c->buffer blitCommandEncoder];
            [sync waitForFence:d->orderFence];
            [sync updateFence:d->vertexFence];
            [sync updateFence:d->orderFence];
            [sync endEncoding];
        }
    }
}

void commandsBufferBarrier(PrGpuCommands* commands, PrGpuBuffer, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    barrier(deviceFrom(device), commandsFrom(commands), before, after);
}

void commandsTextureBarrier(PrGpuCommands* commands, PrGpuTexture, PrGpuSubresources,
        PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    barrier(deviceFrom(device), commandsFrom(commands), before, after);
}

void commandsGlobalBarrier(PrGpuCommands* commands, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    barrier(deviceFrom(device), commandsFrom(commands), before, after);
}

void commandsGenerateMipmaps(PrGpuCommands* commands, PrGpuTexture texture, PrGpuAccessFlags before) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    barrier(d, c, before, PrGpuAccessFlag_CopyRead | PrGpuAccessFlag_CopyWrite);
    [blitEncoder(d, c) generateMipmapsForTexture:gpuMetalTexture(d, texture.id)];
    barrier(d, c, PrGpuAccessFlag_CopyRead | PrGpuAccessFlag_CopyWrite, PrGpuAccessFlag_ShaderRead);
}

PrGpuNativeStateFlags nativeStateSync(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Commands* c = commandsFrom(commands);
    @autoreleasepool {
        if (c->pass == nullptr)
            endEncoders(deviceFrom(device), c);
    }
    PrGpuNativeStateFlags changed = c->changed;
    c->changed = 0;
    return changed;
}

// A span begins and ends its own encoders, so that what it times is its own work.
void commandsBeginSpan(PrGpuCommands* commands) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Commands* c = commandsFrom(commands);
    PR_ASSERT(!c->inSpan);
    if (deviceFrom(device)->timestamps == nil)
        return;
    endEncoders(deviceFrom(device), c);
    c->inSpan = true;
    c->spans.push(SpanSamples{c->sampleCount, c->sampleCount});
}

void commandsEndSpan(PrGpuCommands* commands) {
    gpuSharedCheckOutsidePass(commands);
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Commands* c = commandsFrom(commands);
    if (!c->inSpan)
        return;
    endEncoders(deviceFrom(device), c);
    c->inSpan = false;
}

void commandsOnSpans(PrGpuCommands* commands, PrGpuSpansFn spans, void* PR_NULLABLE context) {
    commandsFrom(commands)->spansDones.push(SpansDone{spans, context});
}

// Returns what the completion of a command buffer reports of its spans, which takes the command buffer's sample buffer,
// or null if nothing waits for their times.
SpanReport* PR_NULLABLE spanReportTake(Commands* c) {
    if (c->spansDones.count == 0 && c->samples == nil)
        return nullptr;
    SpanReport* report = allocZeroed<SpanReport>();
    report->samples = c->samples;
    report->sampleCount = c->sampleCount;
    report->spans = c->spans;
    report->dones = c->spansDones;
    c->samples = nil;
    c->spans = RawArray<SpanSamples>{};
    c->spansDones = RawArray<SpansDone>{};
    return report;
}

PrGpuFence commandsSubmit(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    gpuSharedSubmitted(c);
    @autoreleasepool {
        PR_ASSERT(!c->inSpan);
        endEncoders(d, c);
        uint32_t doneCount = c->dones.count;
        GpuMetalDone* dones = gpuMetalDonesCopy(c);
        SpanReport* report = spanReportTake(c);
        c->spans.reset();
        bool transactional = false;
        for (uint32_t i = 0; i < c->drawables.count; ++i) {
            const GpuMetalDrawable& drawable = c->drawables.data[i];
            if (drawable.encodePresent != nullptr)
                drawable.encodePresent(drawable.compositorDrawable, c->buffer);
            else if (drawable.transactional)
                transactional = true;
            else
                [c->buffer presentDrawable:drawable.drawable];
        }
        prMutexLock(&d->mutex);
        uploadsSubmit(d);
        gpuMetalCommitResidency(d);
        PrGpuFence fence = ++d->submitted;
        commit(d, c->buffer, fence, dones, doneCount, report);
        gpuMetalSubmissionRecord(d, c, fence);
        prMutexUnlock(&d->mutex);
        // A present in the window's display transaction takes effect with it, so the drawable must be scheduled by
        // then. The wait holds no lock, since it can last until the work before this command buffer is scheduled.
        if (transactional)
            [c->buffer waitUntilScheduled];
        for (uint32_t i = 0; i < c->drawables.count; ++i) {
            id<CAMetalDrawable> drawable = c->drawables.data[i].drawable;
            if (c->drawables.data[i].transactional)
                [drawable present];
            [drawable release];
        }
        [c->buffer release];
        gpuMetalCommandsDestroy(c);
        return fence;
    }
}

// Drops the recorded work without committing it. The cancel takes the fence that a submission would have, and reaches
// it at once, so that what the recording holds is freed once the command buffers before it are done.
void commandsCancel(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    gpuSharedSubmitted(c);
    PR_ASSERT(c->drawables.count == 0 && "a command buffer that presents is submitted");
    @autoreleasepool {
        endEncoders(d, c);
        uint32_t doneCount = c->dones.count;
        GpuMetalDone* dones = gpuMetalDonesCopy(c);
        prMutexLock(&d->mutex);
        PrGpuFence fence = ++d->submitted;
        gpuMetalSubmissionRecord(d, c, fence);
        prMutexUnlock(&d->mutex);
        PR_THREAD_HANDOFF_SEND(dones);
        if (SpanReport* report = spanReportTake(c))
            spansReport(d, report, true);
        gpuMetalSubmissionDone(d, fence, dones, doneCount, nil, PrGpuOutcome_Cancelled, 0);
        [c->buffer release];
        gpuMetalCommandsDestroy(c);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Joins a render encoder to the chain of fences. An application's pass joins the chain too, so that its draws see the
// work before it.
void renderEncoderWait(Device* d, id<MTLRenderCommandEncoder> encoder) {
    [encoder waitForFence:d->vertexFence beforeStages:MTLRenderStageVertex];
    [encoder waitForFence:d->orderFence beforeStages:MTLRenderStageFragment];
}

// A texture's native object is its id<MTLTexture>.
bool textureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeKind, void* out) {
    *static_cast<void**>(out) = gpuMetalTexture(gpuMetalDeviceFrom(device), texture.id);
    return true;
}

// Binds the view base of the draws after the call (GpuMetalView).
void setView(id<MTLRenderCommandEncoder> encoder, uint32_t view) {
    GpuMetalView base{view, view};
    [encoder setVertexBytes:&base length:sizeof(base) atIndex:GpuMetalBinding_View];
    [encoder setFragmentBytes:&base length:sizeof(base) atIndex:GpuMetalBinding_View];
}

// Records a draw once, or, in a pass that draws each view on its own, once for each view.
template <typename Draw>
void eachView(GpuMetalPass* pass, Draw draw) {
    if (!pass->eachView) {
        draw();
        return;
    }
    for (uint8_t i = 0; i < pass->formats.viewCount; ++i) {
        setView(passEncoder(pass), i);
        draw();
    }
    setView(passEncoder(pass), 0);
}

// Binds the device's buffers in the pass's encoder: the root data, the heaps that its shaders read and the view base,
// and, in a pass of the device's own, the viewport and scissor over the whole attachments.
void passBind(Device* d, Commands* c, GpuMetalPass* pass) {
    id<MTLRenderCommandEncoder> encoder = passEncoder(pass);
    [encoder setVertexBuffer:c->push.buffer offset:c->push.offset atIndex:GpuMetalBinding_Push];
    [encoder setFragmentBuffer:c->push.buffer offset:c->push.offset atIndex:GpuMetalBinding_Push];
    [encoder setVertexBuffer:c->uniforms.buffer offset:c->uniforms.offset atIndex:GpuMetalBinding_Uniforms];
    [encoder setFragmentBuffer:c->uniforms.buffer offset:c->uniforms.offset atIndex:GpuMetalBinding_Uniforms];
    [encoder setVertexBuffer:d->resourceHeap offset:0 atIndex:GpuMetalBinding_Resources];
    [encoder setFragmentBuffer:d->resourceHeap offset:0 atIndex:GpuMetalBinding_Resources];
    [encoder setVertexBuffer:d->samplerHeap offset:0 atIndex:GpuMetalBinding_Samplers];
    [encoder setFragmentBuffer:d->samplerHeap offset:0 atIndex:GpuMetalBinding_Samplers];
    const GpuMetalSlots& slots = c->slots;
    NSRange buffers = NSMakeRange(GpuMetalBinding_Buffers, GpuMetalBinding_View - GpuMetalBinding_Buffers);
    [encoder setVertexBuffers:slots.buffers offsets:slots.bufferOffsets withRange:buffers];
    [encoder setFragmentBuffers:slots.buffers offsets:slots.bufferOffsets withRange:buffers];
    [encoder setVertexTextures:slots.textures withRange:NSMakeRange(0, GpuMetalTextureBinding_Count)];
    [encoder setFragmentTextures:slots.textures withRange:NSMakeRange(0, GpuMetalTextureBinding_Count)];
    [encoder setVertexSamplerStates:slots.samplers withRange:NSMakeRange(0, kGpuMetalTextureSlots)];
    [encoder setFragmentSamplerStates:slots.samplers withRange:NSMakeRange(0, kGpuMetalTextureSlots)];
    setView(encoder, 0);
    gpuMetalPassViewsBegin(d, encoder, pass);
    if (!pass->native) {
        [encoder setViewport:MTLViewport{0, 0, double(pass->extent.x), double(pass->extent.y), 0, 1}];
        [encoder setScissorRect:MTLScissorRect{0, 0, pass->extent.x, pass->extent.y}];
    }
}

PrGpuPass* passBegin(PrGpuCommands* commands, const PrGpuPassDesc* desc) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    gpuSharedPassBegan(c);
    @autoreleasepool {
        GpuMetalPass* pass = allocZeroed<GpuMetalPass>();
        static_cast<PrGpuPass&>(*pass) = kPassFunctions;
        pass->commands = c;
        if (desc->native != nullptr) {
            pass->native = true;
            pass->formats = desc->nativeFormats;
            pass->extent = desc->nativeExtent;
            pass->encoder = [static_cast<id<MTLRenderCommandEncoder>>(desc->native) retain];
            c->changed |= PrGpuNativeStateFlag_Bindings;
        } else {
            MTLRenderPassDescriptor* rp = [[MTLRenderPassDescriptor new] autorelease];
            gpuMetalPassAttachmentsFill(d, rp, desc, pass);
            endEncoders(d, c);
            uint32_t sample = spanSamples(d, c, 4);
            if (sample != kNoSamples) {
                MTLRenderPassSampleBufferAttachmentDescriptor* a = rp.sampleBufferAttachments[0];
                a.sampleBuffer = c->samples;
                a.startOfVertexSampleIndex = sample;
                a.endOfVertexSampleIndex = sample + 1;
                a.startOfFragmentSampleIndex = sample + 2;
                a.endOfFragmentSampleIndex = sample + 3;
            }
            pass->encoder = [[c->buffer renderCommandEncoderWithDescriptor:rp] retain];
            if (desc->name.size != 0)
                [pass->encoder setLabel:prAppleNSString(desc->name)];
        }
        id<MTLRenderCommandEncoder> encoder = passEncoder(pass);
        renderEncoderWait(d, encoder);
        passBind(d, c, pass);
        c->pass = pass;
        c->pipeline = 0;
        return pass;
    }
}

// Hands the pass's encoder to a native draw, then binds the device's buffers again, and leaves the pass's pipeline and
// slots unset. An application's pass reports every state as changed, since the native draw may have changed any of it.
void passNativeDraw(PrGpuPass* handle, PrGpuNativeKind, PrGpuNativeDrawFn draw, void* PR_NULLABLE context) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    Device* d = deviceFrom(device);
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    Commands* c = commandsFrom(pass->commands);
    @autoreleasepool {
        PrGpuMetalNativePass native{.encoder = pass->encoder, .commandBuffer = c->buffer};
        draw(context, &native);
        c->slots = GpuMetalSlots{};
        passBind(d, c, pass);
        c->pipeline = 0;
        gpuMetalPassChanged(pass, PrGpuNativeStateFlags(~0u));
    }
}

void passEnd(PrGpuPass* handle) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    Device* d = deviceFrom(device);
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    Commands* c = commandsFrom(pass->commands);
    gpuSharedPassEnded(c);
    id<MTLRenderCommandEncoder> encoder = passEncoder(pass);
    PR_ASSERT(c->passGroups == 0);
    c->pass = nullptr;
    // An application's pass stays open for the application to end. The work after it still waits for it through the
    // fence.
    [encoder updateFence:d->orderFence afterStages:MTLRenderStageFragment];
    if (!pass->native)
        [encoder endEncoding];
    [encoder release];
    for (; c->passPops != 0; --c->passPops)
        [c->buffer popDebugGroup];
    prMemoryFree(pass);
}

const GpuMetalPipeline& passPipeline(PrGpuDevice* device, GpuMetalPass* pass) {
    return gpuMetalDeviceFrom(device)->pipelines[gpuMetalCommandsFrom(pass->commands)->pipeline];
}

void passDraw(PrGpuPass* handle, uint32_t vertexCount, uint32_t instanceCount,
        uint32_t firstVertex, uint32_t firstInstance) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    eachView(pass, [&] {
        [passEncoder(pass) drawPrimitives:passPipeline(device, pass).primitive vertexStart:firstVertex
            vertexCount:vertexCount instanceCount:instanceCount baseInstance:firstInstance];
    });
}

void passDrawIndexed(PrGpuPass* handle, uint32_t indexCount, uint32_t instanceCount,
        uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    uint64_t at = pass->indexOffset + uint64_t(firstIndex) * (pass->indexType == MTLIndexTypeUInt32 ? 4 : 2);
    eachView(pass, [&] {
        [passEncoder(pass) drawIndexedPrimitives:passPipeline(device, pass).primitive indexCount:indexCount
            indexType:pass->indexType indexBuffer:gpuMetalBuffer(d, pass->indexBuffer.id) indexBufferOffset:at
            instanceCount:instanceCount baseVertex:vertexOffset baseInstance:firstInstance];
    });
}

void passDrawIndirect(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    id<MTLBuffer> arguments = gpuMetalBuffer(d, buffer.id);
    eachView(pass, [&] {
        for (uint32_t i = 0; i < count; ++i)
            [passEncoder(pass) drawPrimitives:passPipeline(device, pass).primitive indirectBuffer:arguments
                indirectBufferOffset:offset + uint64_t(i) * stride];
    });
}

void passDrawIndexedIndirect(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    id<MTLBuffer> arguments = gpuMetalBuffer(d, buffer.id);
    eachView(pass, [&] {
        for (uint32_t i = 0; i < count; ++i)
            [passEncoder(pass) drawIndexedPrimitives:passPipeline(device, pass).primitive indexType:pass->indexType
                indexBuffer:gpuMetalBuffer(d, pass->indexBuffer.id) indexBufferOffset:pass->indexOffset
                indirectBuffer:arguments indirectBufferOffset:offset + uint64_t(i) * stride];
    });
}

// The functions of the device's objects.
constexpr PrGpuCommands kCommandsFunctions = {
    .deviceFn = gpuSharedCommandsDevice,
    .submitFn = commandsSubmit,
    .cancelFn = commandsCancel,
    .streamFn = gpuMetalCommandsStream,
    .setPushFn = commandsSetPush,
    .setUniformsFn = commandsSetUniforms,
    .setPipelineFn = gpuMetalCommandsSetPipeline,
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
    .generateMipmapsFn = commandsGenerateMipmaps,
    .onDoneFn = gpuMetalCommandsOnDone,
    .pushGroupFn = commandsPushGroup,
    .popGroupFn = commandsPopGroup,
    .bufferBarrierFn = commandsBufferBarrier,
    .textureBarrierFn = commandsTextureBarrier,
    .globalBarrierFn = commandsGlobalBarrier,
    .nativeStateSyncFn = nativeStateSync,
    .passBeginFn = passBegin,
    .buildStructureFn = commandsBuildStructure,
    .beginSpanFn = commandsBeginSpan,
    .endSpanFn = commandsEndSpan,
    .onSpansFn = commandsOnSpans,
};

constexpr PrGpuPass kPassFunctions = {
    .commandsFn = gpuSharedPassCommands,
    .formatsFn = gpuSharedPassFormats,
    .extentFn = gpuSharedPassExtent,
    .endFn = passEnd,
    .nativeDrawFn = passNativeDraw,
    .setViewportFn = gpuMetalPassSetViewport,
    .setScissorFn = gpuMetalPassSetScissor,
    .setBlendConstantFn = gpuMetalPassSetBlendConstant,
    .setStencilReferenceFn = gpuMetalPassSetStencilReference,
    .setIndexBufferFn = gpuMetalPassSetIndexBuffer,
    .setVertexBufferFn = passSetVertexBuffer,
    .drawFn = passDraw,
    .drawIndexedFn = passDrawIndexed,
    .drawIndirectFn = passDrawIndirect,
    .drawIndexedIndirectFn = passDrawIndexedIndirect,
};

constexpr PrGpuSwapChain kSwapChainFunctions = {
    .deviceFn = gpuSharedSwapChainDevice,
    .infoFn = gpuSharedSwapChainInfo,
    .destroyFn = gpuMetalSwapChainDestroy,
    .waitFn = gpuMetalSwapChainWait,
    .acquireFn = gpuMetalSwapChainAcquire,
    .presentFn = gpuMetalSwapChainPresent,
    .requestCaptureFn = gpuSharedSwapChainRequestCapture,
    .cancelCaptureFn = gpuSharedSwapChainCancelCapture,
};

// Opens the device over the Metal device that the options name, or over the system's default device. Makes the queue
// and the fences that order the device's work. Returns NotSupported if the system has no Metal device.
PrStatus initializeDevice(GpuSharedDevice* device) {
    Device* d = static_cast<Device*>(device);
    const PrGpuMetalOptions& o = d->options;
    @autoreleasepool {
        id<MTLDevice> metal;
        if (o.device != nullptr)
            metal = [static_cast<id<MTLDevice>>(o.device) retain];
        else
            metal = MTLCreateSystemDefaultDevice();
        if (metal == nil)
            return PrStatus_NotSupported;
        // Metal 3's encoders make resident what they bind, so only a bindless device keeps a residency set.
        GpuMetalDeviceFlags flags = 0;
        if ([metal supportsFamily:MTLGPUFamilyMetal3] && !o.slotsOnly)
            flags = GpuMetalDeviceFlag_Bindless | GpuMetalDeviceFlag_Residency;
        gpuMetalDeviceOpen(d, metal, flags);
        id<MTLCommandQueue> queue;
        if (o.queue != nullptr)
            queue = [static_cast<id<MTLCommandQueue>>(o.queue) retain];
        else
            queue = [metal newCommandQueue];
        gpuMetalDeviceAddQueue(d, queue);
        d->orderFence = [metal newFence];
        d->vertexFence = [metal newFence];
        // Spans are timed where the device samples timestamps at the boundaries of an encoder's stages, as Apple's GPUs
        // do.
        if ([metal supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) {
            for (id<MTLCounterSet> set in metal.counterSets) {
                if ([set.name isEqualToString:MTLCommonCounterSetTimestamp])
                    d->timestamps = [set retain];
            }
        }
        if (d->timestamps != nil) {
            [metal sampleTimestamps:&d->cpuBase gpuTimestamp:&d->gpuBase];
            d->info.features |= PrGpuFeatureFlag_SpanTimestamps;
        }
        // The first wait on each fence pairs with this update.
        id<MTLCommandBuffer> prime = [queue commandBuffer];
        id<MTLBlitCommandEncoder> encoder = [prime blitCommandEncoder];
        [encoder updateFence:d->orderFence];
        [encoder updateFence:d->vertexFence];
        [encoder endEncoding];
        [prime commit];
    }
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrGpuMetalOptions prGpuMetalOptionsDefault(void) {
    return PrGpuMetalOptions{};
}

PrGpuDevice* prGpuMetalCreate(const PrGpuMetalOptions* PR_NULLABLE options) {
    Device* d = allocZeroed<Device>();
    d->options = options != nullptr ? *options : prGpuMetalOptionsDefault();
    gpuMetalDeviceInstall(d, d->options.limits);
    d->initialize = initializeDevice;
    d->destroy = destroyDevice;
    d->uploadsOpen = uploadsOpen;
    d->uploadsPrepare = uploadsPrepare;
    d->uploadsSubmit = uploadsSubmit;
    d->uploadsCopyTexture = uploadsCopyTexture;
    d->graphicsPipelineCreateFn = graphicsPipelineCreate;
    d->computePipelineCreateFn = computePipelineCreate;
    d->commandsBeginFn = commandsBegin;
    d->commandsFunctions = &kCommandsFunctions;
    d->swapChainFunctions = &kSwapChainFunctions;
    d->textureNativeFn = textureNative;
    d->info.backend = "Metal";
    d->compositorPresents = true;
    d->nativeKinds = 1u << PrGpuNativeKind_Metal;
    gpuSharedDeviceStart(d, d->options.pool, d->options.ready, d->options.readyContext);
    return d;
}

void* prGpuMetalDevice(const PrGpuDevice* device) {
    return gpuMetalDeviceFrom(device)->device;
}

void* prGpuMetalQueue(const PrGpuDevice* device) {
    return gpuMetalDeviceFrom(device)->queue;
}

void* prGpuMetalResidencySet(const PrGpuDevice* device) {
    return gpuMetalDeviceFrom(device)->residency;
}

void* prGpuMetalOrderFence(const PrGpuDevice* device) {
    return static_cast<const Device*>(gpuMetalDeviceFrom(device))->orderFence;
}

PrStatus prGpuMetalTextureWrap(PrGpuDevice* device, void* texture, PrGpuTextureUsageFlags usage, PrGpuTexture* out) {
    return gpuMetalTextureWrap(gpuMetalDeviceFrom(device), static_cast<id<MTLTexture>>(texture), usage, out);
}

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
// Dispatches between two barriers share an encoder, and run concurrently.
//
// Uploads are copied in a command buffer of the device's own, committed just before the next submission, or sooner once
// its staging fills a few blocks. Its encoders join the chain, and it updates the vertex fence as well.
//
// A swap chain that presents with the window's display transaction commits, waits for the command buffer to be
// scheduled, and presents on the thread that runs the window. A threaded one presents through the command buffer.

#include "pr/gpu_metal.h"

#include "pr/alloc.h"
#include "pr/apple_string.h"
#include "pr/assert.h"

#include "gpu/backends/shared/src/gpu_shared_metal.h"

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

struct Commands : GpuMetalCommands {
    id<MTLCommandBuffer> buffer;                       // retained
    id<MTLComputeCommandEncoder> PR_NULLABLE compute;  // the open encoder of dispatches, retained
    id<MTLBlitCommandEncoder> PR_NULLABLE blit;        // the open encoder of copies, retained
    RootBinding push;
    RootBinding uniforms;
    uint32_t passGroups;                               // debug groups pushed on the open pass's encoder
    uint32_t passPops;                                 // pops of groups outside the open pass, which wait for its end
};

struct Device : GpuMetalDevice {
    PrGpuMetalOptions options;              // what the device is created over

    id<MTLFence> orderFence;                // retained
    id<MTLFence> vertexFence;               // retained

    // The open batch of uploads: its command buffer and encoder.
    id<MTLCommandBuffer> PR_NULLABLE uploads;            // retained
    id<MTLBlitCommandEncoder> PR_NULLABLE uploadEncoder; // retained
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

// Commits a command buffer, which reaches `fence` once it is done and the functions that wait for it have run. Takes
// the copied `dones`. The caller holds the mutex.
void commit(Device* d, id<MTLCommandBuffer> buffer, PrGpuFence fence, GpuMetalDone* PR_NULLABLE dones,
        uint32_t doneCount) {
    Device* owner = d;
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
        double seconds = done.error == nil ? done.GPUEndTime - done.GPUStartTime : 0;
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

// Opens the batch of uploads if it is not open. It waits for the work before it, which may read what it writes.
void uploadsOpen(GpuMetalDevice* device) {
    Device* d = deviceFrom(device);
    if (d->uploads != nil)
        return;
    d->uploads = newCommandBuffer(d);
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
    commit(d, d->uploads, fence, nullptr, 0);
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
        MTLFunctionConstantValues* constants = gpuMetalFunctionConstants(d, &desc->specialization);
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
        MTLPipelineOption options = d->bindless ? MTLPipelineOptionNone : MTLPipelineOptionBindingInfo;
        if (desc->deferred) {
            // Metal compiles it on a thread of its own and calls the handler, which keeps what it made for the pipeline
            // to adopt (pipelineState).
            GpuMetalPending* pending = allocZeroed<GpuMetalPending>();
            pending->references.storeRelaxed(2);
            GpuMetalPipeline p = gpuMetalPipelineFromDesc(d, desc);
            p.pending = pending;
            uint32_t slot = gpuMetalPipelineAdd(d, p);
            if (slot == 0) {
                [p.depthStencil release];
                prMemoryFree(pending);
                return PrStatus_Limit;
            }
            bool bindless = d->bindless;
            [d->device newRenderPipelineStateWithDescriptor:pd options:options
                completionHandler:^(id<MTLRenderPipelineState> made, MTLRenderPipelineReflection* reflected, NSError* failure) {
                    bool readsHeaps = made != nil && (gpuMetalBindingsReadHeaps(reflected.vertexBindings) ||
                        gpuMetalBindingsReadHeaps(reflected.fragmentBindings));
                    bool usable = made != nil && (bindless || !readsHeaps);
                    if (made == nil)
                        NSLog(@"lib/gpu: Metal made no pipeline: %@", failure);
                    pending->state = usable ? [made retain] : nil;
                    pending->outcome.store(usable ? GpuMetalCompile_Done : GpuMetalCompile_Failed);
                    gpuMetalPendingDrop(pending);
                }];
            out->id = slot;
            return PrStatus_Ok;
        }
        NSError* error = nil;
        MTLRenderPipelineReflection* reflection = nil;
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
        const PrGpuSpecialization* specialization, PrStringView name, PrGpuPipeline* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        MTLComputePipelineDescriptor* pd = [[MTLComputePipelineDescriptor new] autorelease];
        id<MTLLibrary> shaders = static_cast<const GpuMetalLibrary*>(library)->library;
        pd.computeFunction = [[shaders newFunctionWithName:prAppleNSString(compute->name)
            constantValues:gpuMetalFunctionConstants(d, specialization) error:nil] autorelease];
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
}

// Returns the encoder of dispatches, begun after the last barrier.
id<MTLComputeCommandEncoder> computeEncoder(Device* d, Commands* c) {
    if (c->compute == nil) {
        endEncoders(d, c);
        c->compute = [[c->buffer computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent] retain];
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
        c->blit = [[c->buffer blitCommandEncoder] retain];
        [c->blit waitForFence:d->orderFence];
    }
    return c->blit;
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
            PR_ASSERT(options->native->kind == PrGpuNativeCommandsKind_Metal);
            c->buffer = [static_cast<id<MTLCommandBuffer>>(options->native->metal) retain];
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

// Builds in an encoder of their own, after the work before them and before the work after, in the chain of fences.
void buildEncode(Device* d, Commands* c, void (^encode)(id<MTLAccelerationStructureCommandEncoder> encoder)) {
    endEncoders(d, c);
    @autoreleasepool {
        id<MTLAccelerationStructureCommandEncoder> encoder = [c->buffer accelerationStructureCommandEncoder];
        [encoder waitForFence:d->orderFence];
        encode(encoder);
        [encoder updateFence:d->orderFence];
        [encoder endEncoding];
    }
}

void commandsBuildBottomLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuTriangles* geometries, uint32_t count) {
    gpuSharedCheckOutsidePass(commands);
    Device* d = deviceFrom(static_cast<GpuSharedCommands*>(commands)->device);
    @autoreleasepool {
        MTLPrimitiveAccelerationStructureDescriptor* desc = gpuMetalBottomLevelDescriptor(d, geometries, count);
        id<MTLAccelerationStructure> structure = d->resources[target.id].object;
        id<MTLBuffer> scratchBuffer = gpuMetalBuffer(d, scratch.id);
        buildEncode(d, commandsFrom(commands), ^(id<MTLAccelerationStructureCommandEncoder> encoder) {
            [encoder buildAccelerationStructure:structure descriptor:desc scratchBuffer:scratchBuffer
                scratchBufferOffset:0];
        });
    }
}

void commandsBuildTopLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuInstance* instances, uint32_t count) {
    gpuSharedCheckOutsidePass(commands);
    Device* d = deviceFrom(static_cast<GpuSharedCommands*>(commands)->device);
    Commands* c = commandsFrom(commands);
    uint32_t slot = 0;
    uint64_t offset = 0;
    uint64_t bytes = uint64_t(count > 0 ? count : 1) * sizeof(MTLIndirectAccelerationStructureInstanceDescriptor);
    MTLIndirectAccelerationStructureInstanceDescriptor* descs =
        static_cast<MTLIndirectAccelerationStructureInstanceDescriptor*>(gpuMetalStream(d, c, bytes, 16, &slot, &offset));
    gpuMetalWriteInstances(d, instances, count, descs);
    if (slot == 0)
        return;
    @autoreleasepool {
        MTLInstanceAccelerationStructureDescriptor* desc = gpuMetalTopLevelDescriptor(count);
        desc.instanceDescriptorBuffer = gpuMetalBuffer(d, slot);
        desc.instanceDescriptorBufferOffset = offset;
        id<MTLAccelerationStructure> structure = d->resources[target.id].object;
        id<MTLBuffer> scratchBuffer = gpuMetalBuffer(d, scratch.id);
        buildEncode(d, c, ^(id<MTLAccelerationStructureCommandEncoder> encoder) {
            [encoder buildAccelerationStructure:structure descriptor:desc scratchBuffer:scratchBuffer
                scratchBufferOffset:0];
        });
    }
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

PrGpuFence commandsSubmit(PrGpuCommands* commands) {
    PrGpuDevice* device = static_cast<GpuSharedCommands*>(commands)->device;
    Device* d = deviceFrom(device);
    Commands* c = commandsFrom(commands);
    gpuSharedSubmitted(c);
    @autoreleasepool {
        endEncoders(d, c);
        uint32_t doneCount = c->dones.count;
        GpuMetalDone* dones = gpuMetalDonesCopy(c);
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
        commit(d, c->buffer, fence, dones, doneCount);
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

// Drops the recorded work without committing it. The cancel commits the open batch of uploads, as a submission would,
// so that no batch waiting for a later submission holds what was released. It takes the fence that a submission would
// have, and reaches it at once, so that what the recording holds is freed once the command buffers before it are done.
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
        uploadsSubmit(d);
        PrGpuFence fence = ++d->submitted;
        gpuMetalSubmissionRecord(d, c, fence);
        prMutexUnlock(&d->mutex);
        PR_THREAD_HANDOFF_SEND(dones);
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

// The device's own native objects.
PrGpuNativeDevice deviceNative(const PrGpuDevice* device) {
    const Device* d = static_cast<const Device*>(gpuMetalDeviceFrom(device));
    return PrGpuNativeDevice{
        .kind = PrGpuNativeDeviceKind_Metal,
        .metal = {.device = d->device, .queue = d->queue, .residencySet = d->residency, .orderFence = d->orderFence},
    };
}

// A texture's native object is its id<MTLTexture>. A planar texture has none, only the views of its planes.
bool textureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeTextureKind, PrGpuNativeTexture* out) {
    out->metal = gpuMetalTexture(gpuMetalDeviceFrom(device), texture.id);
    return out->metal != nullptr;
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
            PR_ASSERT(desc->native->kind == PrGpuNativeTargetKind_Metal);
            pass->encoder = [static_cast<id<MTLRenderCommandEncoder>>(desc->native->metal.encoder) retain];
            c->changed |= PrGpuNativeStateFlag_Bindings;
        } else {
            MTLRenderPassDescriptor* rp = [[MTLRenderPassDescriptor new] autorelease];
            gpuMetalPassAttachmentsFill(d, rp, desc, pass);
            endEncoders(d, c);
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
void passNativeDraw(PrGpuPass* handle, PrGpuNativeTargetKind, PrGpuNativeDrawFn draw, void* PR_NULLABLE context) {
    PrGpuDevice* device = static_cast<GpuSharedPass*>(handle)->commands->device;
    Device* d = deviceFrom(device);
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    Commands* c = commandsFrom(pass->commands);
    @autoreleasepool {
        PrGpuNativeTarget target{
            .kind = PrGpuNativeTargetKind_Metal,
            .metal = {.encoder = pass->encoder, .commandBuffer = c->buffer},
        };
        draw(context, &target);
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
    .buildBottomLevelFn = commandsBuildBottomLevel,
    .buildTopLevelFn = commandsBuildTopLevel,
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
        // Ray queries reach structures by their resource ids, through the bindless heap. Metal 4's command buffers do
        // not build them yet.
        if ((flags & GpuMetalDeviceFlag_Bindless) != 0 && metal.supportsRaytracing)
            d->info.features |= PrGpuFeatureFlag_RayQuery;
        id<MTLCommandQueue> queue;
        if (o.queue != nullptr)
            queue = [static_cast<id<MTLCommandQueue>>(o.queue) retain];
        else
            queue = [metal newCommandQueue];
        gpuMetalDeviceAddQueue(d, queue);
        d->orderFence = [metal newFence];
        d->vertexFence = [metal newFence];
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
    d->uploadsSubmit = uploadsSubmit;
    d->uploadsCopyTexture = uploadsCopyTexture;
    d->graphicsPipelineCreateFn = graphicsPipelineCreate;
    d->computePipelineCreateFn = computePipelineCreate;
    d->commandsBeginFn = commandsBegin;
    d->commandsFunctions = &kCommandsFunctions;
    d->swapChainFunctions = &kSwapChainFunctions;
    d->nativeFn = deviceNative;
    d->textureNativeFn = textureNative;
    d->info.backend = "Metal";
    d->compositorPresents = true;
    d->nativeTargets = 1u << PrGpuNativeTargetKind_Metal;
    d->nativeTextures = 1u << PrGpuNativeTextureKind_Metal;
    d->adoptedTextures = 1u << PrGpuNativeTextureKind_Metal | 1u << PrGpuNativeTextureKind_IoSurface;
    gpuSharedDeviceStart(d, d->options.pool, d->options.ready, d->options.readyContext);
    return d;
}

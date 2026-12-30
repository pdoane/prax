// What the Metal backends share. The header describes the model that they share.

#include "gpu/backends/shared/src/gpu_shared_metal.h"

#if TARGET_OS_VISION
#include "gpu/backends/shared/src/gpu_shared_metal_compositor.h"
#endif

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/apple_string.h"
#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/search.h"
#include "pr/thread.h"

#include "gpu/backends/shared/src/gpu_shared_metal_display.h"

#import <CoreVideo/CVPixelBuffer.h>
#import <IOSurface/IOSurfaceRef.h>

namespace pr_impl {

namespace {

// The functions of the device's objects, which their creation installs.
extern const PrGpuShaderLibrary kLibraryFunctions;

MTLTextureType textureType(PrGpuTextureKind kind, uint8_t samples) {
    switch (kind) {
        case PrGpuTextureKind_2dArray: return samples > 1 ? MTLTextureType2DMultisampleArray : MTLTextureType2DArray;
        case PrGpuTextureKind_Cube: return MTLTextureTypeCube;
        case PrGpuTextureKind_CubeArray: return MTLTextureTypeCubeArray;
        case PrGpuTextureKind_3d: return MTLTextureType3D;
        default: return samples > 1 ? MTLTextureType2DMultisample : MTLTextureType2D;
    }
}

MTLStencilOperation stencilOp(PrGpuStencilOp op) {
    switch (op) {
        case PrGpuStencilOp_Zero: return MTLStencilOperationZero;
        case PrGpuStencilOp_Replace: return MTLStencilOperationReplace;
        case PrGpuStencilOp_IncrementClamp: return MTLStencilOperationIncrementClamp;
        case PrGpuStencilOp_DecrementClamp: return MTLStencilOperationDecrementClamp;
        case PrGpuStencilOp_Invert: return MTLStencilOperationInvert;
        case PrGpuStencilOp_IncrementWrap: return MTLStencilOperationIncrementWrap;
        case PrGpuStencilOp_DecrementWrap: return MTLStencilOperationDecrementWrap;
        default: return MTLStencilOperationKeep;
    }
}

MTLSamplerAddressMode addressMode(PrGpuAddress address) {
    switch (address) {
        case PrGpuAddress_Repeat: return MTLSamplerAddressModeRepeat;
        case PrGpuAddress_Mirror: return MTLSamplerAddressModeMirrorRepeat;
        case PrGpuAddress_Border: return MTLSamplerAddressModeClampToZero;
        default: return MTLSamplerAddressModeClampToEdge;
    }
}

void setHeapEntry(id<MTLBuffer> heap, uint32_t slot, uint64_t value) {
    static_cast<uint64_t*>(heap.contents)[slot] = value;
}

// Has the queue hold a residency set, which may be null.
void queueAddResidency(GpuMetalDevice* d, id PR_NULLABLE set) {
    if (@available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
        if (set != nil)
            [d->queue addResidencySet:set];
    }
}

void queueRemoveResidency(GpuMetalDevice* d, id PR_NULLABLE set) {
    if (@available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
        if (set != nil)
            [d->queue removeResidencySet:set];
    }
}

// Returns the layer's residency set, which holds its drawables' textures. Returns null for a device without a residency
// set, whose encoders make resident the drawables that they bind, and before version 26 of the systems, whose layers
// have none, so that the device's set holds a drawable's texture.
id PR_NULLABLE layerResidency(GpuMetalDevice* d, CAMetalLayer* layer) {
    if (@available(macOS 26.0, iOS 26.0, tvOS 26.0, visionOS 26.0, *))
        return d->residency != nil ? layer.residencySet : nil;
    return nil;
}

void freeResource(GpuMetalDevice* d, uint32_t slot) {
    GpuMetalResource& r = d->resources[slot];
    if (r.object != nil) {
        [d->residency removeAllocation:r.object];
        d->residencyDirty = true;
        [r.object release];
    }
    [r.surface release];
    for (id plane : r.planes)
        [plane release];
    // A planar texture's planes go with it.
    uint32_t planeIds[3] = {r.planeIds[0], r.planeIds[1], r.planeIds[2]};
    gpuSharedAdoptionRelease(r.adoption);
    r = GpuMetalResource{};
    setHeapEntry(d->resourceHeap, slot, 0);
    d->resources.free(slot);
    for (uint32_t plane : planeIds) {
        if (plane != 0)
            freeResource(d, plane);
    }
}

void freePipeline(GpuMetalDevice* d, uint32_t id) {
    GpuMetalPipeline& p = d->pipelines[id];
    [p.state release];
    [p.depthStencil release];
    p = GpuMetalPipeline{};
    d->pipelines.free(id);
}

// Makes a block of `length` bytes of shared memory, or one without a buffer if the device has no memory or slot for it.
// The caller holds the mutex.
GpuMetalBlock blockMake(GpuMetalDevice* d, uint64_t length) {
    id<MTLBuffer> buffer = [d->device newBufferWithLength:length options:MTLResourceStorageModeShared |
        MTLResourceCPUCacheModeWriteCombined | MTLResourceHazardTrackingModeUntracked];
    if (buffer == nil)
        return GpuMetalBlock{};
    uint32_t slot = gpuMetalResourceAddLocked(d, GpuMetalSlot_Buffer, buffer, buffer.gpuAddress);
    [buffer release];
    if (slot == 0)
        return GpuMetalBlock{};
    d->resources[slot].buffer = PrGpuBufferDesc{.size = length, .memory = PrGpuMemory_Upload};
    return GpuMetalBlock{buffer, slot, 0};
}

// Returns a block of the stream of at least `size` bytes, or one without a buffer if the device has no memory or slot
// for it. A block is kGpuMetalStreamBlock bytes, from the free blocks or new, or made for `size` alone if that is
// larger, which blockRecycle frees rather than keeping. The caller holds the mutex.
GpuMetalBlock blockTake(GpuMetalDevice* d, uint64_t size) {
    if (size <= kGpuMetalStreamBlock && d->streamBlocks.count != 0) {
        GpuMetalBlock block = d->streamBlocks.last();
        d->streamBlocks.pop();
        return block;
    }
    GpuMetalBlock block =
        blockMake(d, size > kGpuMetalStreamBlock ? alignUp(size, uint64_t(256)) : kGpuMetalStreamBlock);
    if (block.buffer != nil)
        d->resources[block.slot].buffer.usage = PrGpuBufferUsageFlag_All;
    return block;
}

// Returns a stream block that no work uses any more to the free blocks, or frees it if blockTake made it for one
// allocation. The caller holds the mutex.
void blockRecycle(GpuMetalDevice* d, GpuMetalBlock block) {
    if (block.buffer.length != kGpuMetalStreamBlock) {
        freeResource(d, block.slot);
        return;
    }
    block.used = 0;
    d->streamBlocks.push(block);
}

// The staging's functions, with the mutex held.
bool stagingMake(void* context, uint64_t size, GpuSharedStagingBlock* out) {
    GpuMetalBlock block = blockMake(static_cast<GpuMetalDevice*>(context), size);
    if (block.buffer == nil)
        return false;
    *out = GpuSharedStagingBlock{static_cast<uint8_t*>(block.buffer.contents), size, block.slot};
    return true;
}

void stagingFree(void* context, const GpuSharedStagingBlock& block) {
    freeResource(static_cast<GpuMetalDevice*>(context), block.id);
}

void stagingSubmit(void* context) {
    GpuMetalDevice* d = static_cast<GpuMetalDevice*>(context);
    d->uploadsSubmit(d);
}

void stagingCollect(void* context) {
    gpuMetalCollect(static_cast<GpuMetalDevice*>(context));
}

// Makes a free staging block volatile, so that the system may reclaim its memory between bursts of uploads, and an idle
// device holds no staging memory. A purged block's contents are not needed, so taking it again only makes it
// nonvolatile.
void stagingIdle(void* context, const GpuSharedStagingBlock& block, bool idle) {
    id<MTLBuffer> buffer = gpuMetalBuffer(static_cast<GpuMetalDevice*>(context), block.id);
    [buffer setPurgeableState:idle ? MTLPurgeableStateVolatile : MTLPurgeableStateNonVolatile];
}

// Returns room for `size` bytes in the batch's staging block, at `*offset` in it, and opens the batch. Returns false if
// the device has no memory for it. The caller holds the mutex.
bool stage(GpuMetalDevice* d, uint64_t size, uint64_t* offset) {
    if (!gpuSharedStage(&d->staging, size, 256, offset))
        return false;
    d->uploadsOpen(d);
    return true;
}

void bufferUpload(PrGpuDevice* device, PrGpuBuffer buffer, uint64_t offset, const void* data, uint64_t size) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        prMutexLock(&d->mutex);
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        while (size != 0) {
            uint64_t n = size < kGpuSharedStagingBlockBytes ? size : kGpuSharedStagingBlockBytes;
            uint64_t at = 0;
            if (!stage(d, n, &at))
                break;
            prMemCopy(d->staging.open.mapped + at, bytes, n);
            gpuSharedUploadAddCopy(&d->uploadBatch, GpuSharedUploadCopy{buffer.id, offset, at, n});
            bytes += n;
            offset += n;
            size -= n;
        }
        prMutexUnlock(&d->mutex);
    }
}

void textureUpload(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region, const void* data,
        uint32_t rowBytes, uint32_t layerBytes) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        // A region of a planar texture is in the texture over its plane.
        const GpuMetalResource& r = d->resources[texture.id];
        const PrGpuTextureDesc& desc = r.texture;
        id<MTLTexture> t = r.planes[0] != nil ? r.planes[region->plane] : gpuMetalTexture(d, texture.id);
        PrGpuFormatBlock b = prGpuFormatBlock(prGpuFormatPlane(desc.format, region->plane));
        uint32_t rows = (region->extent.height + b.height - 1) / b.height;
        uint32_t row = (region->extent.width + b.width - 1) / b.width * b.bytes;
        uint32_t slices = region->extent.depth;
        uint64_t sliceBytes = uint64_t(row) * rows;
        prMutexLock(&d->mutex);
        // Staging holds the texels with rows packed. An upload larger than a block is staged in a block of its size.
        uint64_t at = 0;
        if (!stage(d, sliceBytes * slices, &at)) {
            prMutexUnlock(&d->mutex);
            return;
        }
        id<MTLBuffer> staging = gpuMetalBuffer(d, d->staging.open.id);
        uint8_t* to = d->staging.open.mapped + at;
        const uint8_t* from = static_cast<const uint8_t*>(data);
        for (uint32_t s = 0; s < slices; ++s) {
            for (uint32_t y = 0; y < rows; ++y)
                prMemCopy(to + s * sliceBytes + uint64_t(y) * row,
                    from + uint64_t(s) * layerBytes + uint64_t(y) * rowBytes, row);
        }
        d->uploadsCopyTexture(d, GpuMetalTextureCopy{
            .staging = staging,
            .at = at,
            .rowBytes = row,
            .sliceBytes = sliceBytes,
            .slices = slices,
            .texture = t,
            .region = region,
            .is3d = desc.kind == PrGpuTextureKind_3d,
            .barrier = gpuSharedUploadNeedsTextureBarrier(&d->uploadBatch, texture.id),
        });
        prMutexUnlock(&d->mutex);
    }
}

bool removed(const GpuSharedDevice* device) {
    return static_cast<const GpuMetalDevice*>(device)->lost.load();
}

// Apple silicon's GPU is never removed, so the device only reports that it is lost and refuses new work.
void simulateLoss(PrGpuDevice* device) {
    gpuMetalDeviceFrom(device)->lost.store(true);
}

bool isComplete(const PrGpuDevice* device, PrGpuFence fence) {
    const GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    return d->lost.load() || d->done.load() >= fence;
}

// Returns true if the device creates textures of `format` with `usage`. It creates planar textures over IOSurfaces of
// the formats that it adopts, which pr/gpu.h has checked are only sampled.
bool supportsFormat(const PrGpuDevice* device, PrGpuFormat format, PrGpuTextureUsageFlags usage) {
    const GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    if (prGpuFormatFamily(format) == PrGpuFormatFamily_Planar)
        return true;
    if (gpuMetalPixelFormat(format) == MTLPixelFormatInvalid)
        return false;
    bool compressed = prGpuFormatIsCompressed(format);
    if (compressed && (d->info.features & prGpuFormatFamilyFeature(prGpuFormatFamily(format))) == 0)
        return false;
    if (compressed && (usage & ~PrGpuTextureUsageFlag_Sampled))
        return false;
    bool depth = prGpuFormatIsDepthStencil(format);
    if ((usage & PrGpuTextureUsageFlag_DepthStencil) && !depth)
        return false;
    if ((usage & (PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Storage)) && depth)
        return false;
    return true;
}

// Makes a buffer that holds an acceleration structure: the structure itself, which shaders reach by its resource id.
PrStatus accelerationBufferCreate(GpuMetalDevice* d, const PrGpuBufferDesc* desc, PrGpuBuffer* out) {
    @autoreleasepool {
        id<MTLAccelerationStructure> structure = [d->device newAccelerationStructureWithSize:desc->size];
        if (structure == nil)
            return PrStatus_Limit;
        if (desc->name.size != 0)
            structure.label = prAppleNSString(desc->name);
        uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Buffer, structure, structure.gpuResourceID._impl);
        [structure release];
        if (slot == 0)
            return PrStatus_Limit;
        d->resources[slot].buffer = *desc;
        d->resources[slot].buffer.name = PrStringView{};
        out->id = slot;
        return PrStatus_Ok;
    }
}

PrStatus bufferCreate(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    if (desc->usage & PrGpuBufferUsageFlag_AccelerationStructure)
        return accelerationBufferCreate(d, desc, out);
    @autoreleasepool {
        MTLResourceOptions options = MTLResourceHazardTrackingModeUntracked;
        options |= desc->memory == PrGpuMemory_Device ? MTLResourceStorageModePrivate : MTLResourceStorageModeShared;
        if (desc->memory == PrGpuMemory_Upload)
            options |= MTLResourceCPUCacheModeWriteCombined;
        // Metal zeroes a new buffer's memory.
        id<MTLBuffer> buffer = [d->device newBufferWithLength:alignUp(desc->size, 16) options:options];
        if (buffer == nil)
            return PrStatus_Limit;
        if (desc->name.size != 0)
            buffer.label = prAppleNSString(desc->name);
        uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Buffer, buffer, buffer.gpuAddress);
        [buffer release];
        if (slot == 0)
            return PrStatus_Limit;
        d->resources[slot].buffer = *desc;
        d->resources[slot].buffer.name = PrStringView{};
        out->id = slot;
        return PrStatus_Ok;
    }
}

void bufferRetain(PrGpuDevice* device, PrGpuBuffer buffer) {
    gpuMetalDeviceFrom(device)->resources.retain(buffer.id);
}

void bufferRelease(PrGpuDevice* device, PrGpuBuffer buffer) {
    if (!gpuMetalDeviceFrom(device)->resources.release(buffer.id))
        return;
    gpuMetalRetire(gpuMetalDeviceFrom(device), GpuMetalRetiredKind_Resource, buffer.id);
}

PrGpuBufferDesc bufferDesc(const PrGpuDevice* device, PrGpuBuffer buffer) {
    return gpuMetalDeviceFrom(device)->resources[buffer.id].buffer;
}

// Metal reaches a buffer by its address, for reading and writing alike.
uint32_t bufferStorageHandle(const PrGpuDevice*, PrGpuBuffer buffer) {
    return buffer.id;
}

void* bufferMap(const PrGpuDevice* device, PrGpuBuffer buffer) {
    return gpuMetalBuffer(gpuMetalDeviceFrom(device), buffer.id).contents;
}

// A buffer's native object is its id<MTLBuffer>. An acceleration structure has none.
bool bufferNative(PrGpuDevice* device, PrGpuBuffer buffer, PrGpuNativeBufferKind, PrGpuNativeBuffer* out) {
    if ((bufferDesc(device, buffer).usage & PrGpuBufferUsageFlag_AccelerationStructure) != 0)
        return false;
    out->metal = gpuMetalBuffer(gpuMetalDeviceFrom(device), buffer.id);
    return true;
}

// Adopts an id<MTLBuffer>, which the device retains until the buffer is freed.
PrStatus bufferAdopt(PrGpuDevice* device, const PrGpuNativeBuffer* native, const PrGpuBufferDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuBuffer* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    id<MTLBuffer> buffer = static_cast<id<MTLBuffer>>(native->metal);
    if (buffer.length < desc->size)
        return PrStatus_NotSupported;
    uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Buffer, buffer, buffer.gpuAddress);
    if (slot == 0)
        return PrStatus_Limit;
    d->resources[slot].buffer = *desc;
    d->resources[slot].buffer.name = PrStringView{};
    d->resources[slot].adoption = gpuSharedAdoptionCreate(release, context);
    out->id = slot;
    return PrStatus_Ok;
}

// A texture's native object is its id<MTLTexture>. A planar texture has none, only the views of its planes.
bool textureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeTextureKind, PrGpuNativeTexture* out) {
    out->metal = gpuMetalTexture(gpuMetalDeviceFrom(device), texture.id);
    return out->metal != nullptr;
}

// Returns where a texture of `format` places its channels when a shader samples it.
MTLTextureSwizzleChannels textureSwizzle(PrGpuFormat format) {
    constexpr MTLTextureSwizzle kZero = MTLTextureSwizzleZero;
    constexpr MTLTextureSwizzle kOne = MTLTextureSwizzleOne;
    constexpr MTLTextureSwizzle kRed = MTLTextureSwizzleRed;
    switch (prGpuFormatSwizzle(format)) {
        case PrGpuSwizzle_Alpha: return MTLTextureSwizzleChannelsMake(kZero, kZero, kZero, kRed);
        case PrGpuSwizzle_Luminance: return MTLTextureSwizzleChannelsMake(kRed, kRed, kRed, kOne);
        case PrGpuSwizzle_Intensity: return MTLTextureSwizzleChannelsMake(kRed, kRed, kRed, kRed);
        case PrGpuSwizzle_Mask: return MTLTextureSwizzleChannelsMake(kOne, kOne, kOne, kRed);
        case PrGpuSwizzle_LuminanceAlpha: return MTLTextureSwizzleChannelsMake(kRed, kRed, kRed,
            MTLTextureSwizzleGreen);
        default: return MTLTextureSwizzleChannelsDefault;
    }
}

MTLTextureUsage textureUsage(PrGpuTextureUsageFlags usage) {
    // No texture asks for MTLTextureUsagePixelFormatView, which would keep the GPU from compressing it. A view keeps
    // the pixel format of its texture, or swaps the sRGB form for the other form (PrGpuTextureUsageFlag_SrgbViews).
    // Metal needs the usage for neither.
    MTLTextureUsage u = 0;
#if TARGET_OS_SIMULATOR
    // The simulators' API validation, which Xcode turns on by default, has a bug: it aborts at an sRGB view of a
    // texture without the usage.
    if ((usage & PrGpuTextureUsageFlag_SrgbViews) != 0)
        u |= MTLTextureUsagePixelFormatView;
#endif
    if (usage & PrGpuTextureUsageFlag_Sampled)
        u |= MTLTextureUsageShaderRead;
    if (usage & PrGpuTextureUsageFlag_Storage)
        u |= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    if (usage & (PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_DepthStencil))
        u |= MTLTextureUsageRenderTarget;
    return u;
}

// Returns the format of textures over IOSurfaces of `pixelFormat`, or None for a pixel format that the device does not
// adopt.
PrGpuFormat surfaceFormat(OSType pixelFormat) {
    switch (pixelFormat) {
        case kCVPixelFormatType_32BGRA: return PrGpuFormat_Bgra8;
        case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
        case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange: return PrGpuFormat_Gbr8Biplanar420;
        case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
        case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange: return PrGpuFormat_Gbr10Biplanar420;
        case kCVPixelFormatType_420YpCbCr8Planar:
        case kCVPixelFormatType_420YpCbCr8PlanarFullRange: return PrGpuFormat_Gbr8Triplanar420;
        default: return PrGpuFormat_None;
    }
}

// Returns the pixel format of the IOSurfaces that the device creates textures of the planar `format` over. The range
// that a pixel format names is the description's, which the bits do not depend on, and 16 bits are stored as 10 bits in
// the high bits of 16 are.
OSType planarPixelFormat(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_Gbr8Biplanar420: return kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
        case PrGpuFormat_Gbr10Biplanar420:
        case PrGpuFormat_Gbr16Biplanar420: return kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
        case PrGpuFormat_Gbr8Triplanar420: return kCVPixelFormatType_420YpCbCr8PlanarFullRange;
        default: return 0;
    }
}

// Makes a planar texture of `desc` over `surface`: a texture of its own over each of the surface's planes, which
// uploads write and views share, and the surface, which they keep. `adoption` passes to the texture.
PrStatus holdSurface(GpuMetalDevice* d, IOSurfaceRef surface, const PrGpuTextureDesc* desc,
        GpuSharedAdoption* PR_NULLABLE adoption, PrGpuTexture* out) {
    uint32_t count = prGpuFormatPlaneCount(desc->format);
    id<MTLTexture> planes[3] = {};
    for (uint32_t plane = 0; plane < count; ++plane) {
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
            gpuMetalPixelFormat(prGpuFormatPlane(desc->format, plane)) width:IOSurfaceGetWidthOfPlane(surface, plane)
            height:IOSurfaceGetHeightOfPlane(surface, plane) mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModeShared;
        td.hazardTrackingMode = MTLHazardTrackingModeUntracked;
        planes[plane] = [d->device newTextureWithDescriptor:td iosurface:surface plane:plane];
        if (planes[plane] == nil) {
            for (uint32_t i = 0; i < plane; ++i)
                [planes[i] release];
            gpuSharedAdoptionRelease(adoption);
            return PrStatus_NotSupported;
        }
    }
    // The planar texture's slot, and a slot for each plane's texture, which shaders sample and which go with it.
    prMutexLock(&d->mutex);
    uint32_t slot = d->resources.take();
    uint32_t planeIds[3] = {};
    bool taken = slot != 0;
    for (uint32_t plane = 0; plane < count && taken; ++plane) {
        planeIds[plane] = gpuMetalResourceAddLocked(d, GpuMetalSlot_Texture, planes[plane],
            static_cast<id<MTLTexture>>(planes[plane]).gpuResourceID._impl);
        taken = planeIds[plane] != 0;
    }
    if (taken) {
        GpuMetalResource& r = d->resources[slot];
        r.kind = GpuMetalSlot_Texture;
        r.texture = *desc;
        r.texture.name = PrStringView{};
        r.surface = [(__bridge id)surface retain];
        r.adoption = adoption;
        for (uint32_t plane = 0; plane < count; ++plane) {
            r.planes[plane] = planes[plane];
            r.planeIds[plane] = planeIds[plane];
            PrUVec2 extent{uint32_t(planes[plane].width), uint32_t(planes[plane].height)};
            d->resources[planeIds[plane]].texture = prGpuTextureDesc2d(prGpuFormatPlane(desc->format, plane), extent,
                PrGpuTextureUsageFlag_Sampled);
        }
    } else {
        for (uint32_t plane = 0; plane < count; ++plane) {
            if (planeIds[plane] != 0)
                freeResource(d, planeIds[plane]);
            [planes[plane] release];
        }
        if (slot != 0)
            d->resources.free(slot);
    }
    prMutexUnlock(&d->mutex);
    if (!taken) {
        gpuSharedAdoptionRelease(adoption);
        return PrStatus_Limit;
    }
    out->id = slot;
    return PrStatus_Ok;
}

// A planar texture's plane is the slot of the texture over it.
PrGpuTexture texturePlane(const PrGpuDevice* device, PrGpuTexture texture, uint32_t plane) {
    return PrGpuTexture{gpuMetalDeviceFrom(device)->resources[texture.id].planeIds[plane]};
}

// Creates a planar texture of `desc` over an IOSurface of its own.
PrStatus createPlanar(GpuMetalDevice* d, const PrGpuTextureDesc* desc, PrGpuTexture* out) {
    @autoreleasepool {
        NSDictionary* attributes = @{
            (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
            (id)kCVPixelBufferMetalCompatibilityKey: @YES,
        };
        CVPixelBufferRef buffer = nullptr;
        if (CVPixelBufferCreate(kCFAllocatorDefault, desc->extent.width, desc->extent.height,
                planarPixelFormat(desc->format), (__bridge CFDictionaryRef)attributes, &buffer) != kCVReturnSuccess)
            return PrStatus_Limit;
        PrStatus status = holdSurface(d, CVPixelBufferGetIOSurface(buffer), desc, nullptr, out);
        CVPixelBufferRelease(buffer);
        return status;
    }
}

// Adopts an IOSurface: a texture over its single plane, or a planar texture over its planes.
PrStatus adoptSurface(GpuMetalDevice* d, IOSurfaceRef surface, const PrGpuTextureDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out) {
    PrGpuFormat format = surfaceFormat(IOSurfaceGetPixelFormat(surface));
    bool planar = format != PrGpuFormat_None && prGpuFormatFamily(format) == PrGpuFormatFamily_Planar;
    bool described = format != PrGpuFormat_None && desc->kind == PrGpuTextureKind_2d && desc->format == format &&
        desc->levels == 1 && desc->samples == 1 && desc->extent.width == IOSurfaceGetWidth(surface) &&
        desc->extent.height == IOSurfaceGetHeight(surface) && desc->extent.depth == 1 &&
        (!planar || desc->usage == PrGpuTextureUsageFlag_Sampled);
    if (!described)
        return PrStatus_NotSupported;
    @autoreleasepool {
        if (planar)
            return holdSurface(d, surface, desc, gpuSharedAdoptionCreate(release, context), out);
        MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:gpuMetalPixelFormat(format)
            width:desc->extent.width height:desc->extent.height mipmapped:NO];
        td.usage = textureUsage(desc->usage);
        td.storageMode = MTLStorageModeShared;
        td.hazardTrackingMode = MTLHazardTrackingModeUntracked;
        id<MTLTexture> t = [d->device newTextureWithDescriptor:td iosurface:surface plane:0];
        if (t == nil)
            return PrStatus_NotSupported;
        PrStatus status = gpuMetalTextureWrap(d, t, desc->usage, out);
        [t release];
        if (status != PrStatus_Ok)
            return status;
        prMutexLock(&d->mutex);
        d->resources[out->id].adoption = gpuSharedAdoptionCreate(release, context);
        prMutexUnlock(&d->mutex);
        return PrStatus_Ok;
    }
}

PrStatus textureCreate(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    if (prGpuFormatFamily(desc->format) == PrGpuFormatFamily_Planar)
        return createPlanar(d, desc, out);
    @autoreleasepool {
        MTLPixelFormat format = gpuMetalPixelFormat(desc->format);
        if (format == MTLPixelFormatInvalid)
            return PrStatus_NotSupported;
        MTLTextureDescriptor* td = [[MTLTextureDescriptor new] autorelease];
        td.textureType = textureType(desc->kind, desc->samples);
        td.pixelFormat = format;
        td.width = desc->extent.width;
        td.height = desc->extent.height;
        bool cube = desc->kind == PrGpuTextureKind_Cube || desc->kind == PrGpuTextureKind_CubeArray;
        if (desc->kind == PrGpuTextureKind_3d)
            td.depth = desc->extent.depth;
        else
            td.arrayLength = cube ? desc->extent.depth / 6 : desc->extent.depth;
        td.mipmapLevelCount = desc->levels;
        td.sampleCount = desc->samples;
        td.storageMode = MTLStorageModePrivate;
        td.hazardTrackingMode = MTLHazardTrackingModeUntracked;
        td.usage = textureUsage(desc->usage);
        td.swizzle = textureSwizzle(desc->format);
        id<MTLTexture> texture = [d->device newTextureWithDescriptor:td];
        if (texture == nil)
            return PrStatus_Limit;
        if (desc->name.size != 0)
            texture.label = prAppleNSString(desc->name);
        uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Texture, texture, texture.gpuResourceID._impl);
        [texture release];
        if (slot == 0)
            return PrStatus_Limit;
        d->resources[slot].texture = *desc;
        d->resources[slot].texture.name = PrStringView{};
        out->id = slot;
        return PrStatus_Ok;
    }
}

PrStatus textureCreateView(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureViewDesc* viewDesc,
        PrGpuTexture* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    PrGpuTextureKind kind = viewDesc->kind;
    PrGpuSubresources subresources = viewDesc->subresources;
    @autoreleasepool {
        id<MTLTexture> t = gpuMetalTexture(d, texture.id);
        PrGpuTextureDesc desc = d->resources[texture.id].texture;
        uint8_t levels;
        if (subresources.levels != 0)
            levels = subresources.levels;
        else
            levels = uint8_t(desc.levels - subresources.firstLevel);
        uint32_t layerCount = desc.kind == PrGpuTextureKind_3d ? 1 : desc.extent.depth;
        uint16_t layers;
        if (subresources.layers != 0)
            layers = subresources.layers;
        else
            layers = uint16_t(layerCount - subresources.firstLayer);
        id<MTLTexture> view = [t newTextureViewWithPixelFormat:gpuMetalPixelFormat(viewDesc->format)
            textureType:textureType(kind, desc.samples) levels:NSMakeRange(subresources.firstLevel, levels)
            slices:NSMakeRange(subresources.firstLayer, layers) swizzle:textureSwizzle(viewDesc->format)];
        if (view == nil)
            return PrStatus_Limit;
        uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Texture, view, view.gpuResourceID._impl);
        [view release];
        if (slot == 0)
            return PrStatus_Limit;
        // A view holds a reference to an adopted texture's release callback.
        prMutexLock(&d->mutex);
        d->resources[slot].adoption = d->resources[texture.id].adoption;
        gpuSharedAdoptionRetain(d->resources[slot].adoption);
        prMutexUnlock(&d->mutex);
        PrGpuTextureDesc& v = d->resources[slot].texture;
        v = desc;
        v.name = PrStringView{};
        v.kind = kind;
        v.format = viewDesc->format;
        v.levels = levels;
        uint32_t width = desc.extent.width >> subresources.firstLevel;
        uint32_t height = desc.extent.height >> subresources.firstLevel;
        v.extent.width = width != 0 ? width : 1;
        v.extent.height = height != 0 ? height : 1;
        v.extent.depth = desc.kind == PrGpuTextureKind_3d ? desc.extent.depth : layers;
        out->id = slot;
        return PrStatus_Ok;
    }
}

void textureRetain(PrGpuDevice* device, PrGpuTexture texture) {
    gpuMetalDeviceFrom(device)->resources.retain(texture.id);
}

void textureRelease(PrGpuDevice* device, PrGpuTexture texture) {
    if (!gpuMetalDeviceFrom(device)->resources.release(texture.id))
        return;
    gpuMetalRetire(gpuMetalDeviceFrom(device), GpuMetalRetiredKind_Resource, texture.id);
}

PrGpuTextureDesc textureDesc(const PrGpuDevice* device, PrGpuTexture texture) {
    return gpuMetalDeviceFrom(device)->resources[texture.id].texture;
}

// Metal reaches a texture by its resource id, for sampling and for reading and writing alike.
uint32_t textureStorageHandle(const PrGpuDevice*, PrGpuTexture texture) {
    return texture.id;
}

PrStatus samplerCreate(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        MTLSamplerDescriptor* sd = [[MTLSamplerDescriptor new] autorelease];
        sd.magFilter =
            desc->magnify == PrGpuFilter_Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.minFilter =
            desc->minify == PrGpuFilter_Linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.mipFilter = desc->mip == PrGpuFilter_Linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
        sd.sAddressMode = addressMode(desc->address[0]);
        sd.tAddressMode = addressMode(desc->address[1]);
        sd.rAddressMode = addressMode(desc->address[2]);
        sd.borderColor = MTLSamplerBorderColorTransparentBlack;
        sd.maxAnisotropy = desc->maxAnisotropy > 1 ? desc->maxAnisotropy : 1;
        sd.lodMinClamp = desc->minLod;
        sd.lodMaxClamp = desc->maxLod;
        if (desc->lodBias != 0) {
            if (@available(macOS 26.0, iOS 26.0, tvOS 26.0, visionOS 26.0, *))
                sd.lodBias = desc->lodBias;
            else
                return PrStatus_NotSupported;
        }
        sd.compareFunction = gpuMetalCompare(desc->compare);
        sd.supportArgumentBuffers = YES;
        id<MTLSamplerState> sampler = [d->device newSamplerStateWithDescriptor:sd];
        if (sampler == nil)
            return PrStatus_Limit;
        prMutexLock(&d->mutex);
        uint32_t slot = d->samplers.take();
        if (slot != 0) {
            d->samplers[slot] = sampler;
            setHeapEntry(d->samplerHeap, slot, sampler.gpuResourceID._impl);
        }
        prMutexUnlock(&d->mutex);
        if (slot == 0) {
            [sampler release];
            return PrStatus_Limit;
        }
        out->id = slot;
        return PrStatus_Ok;
    }
}

PrStatus shaderLibraryCreate(PrGpuDevice* device, PrGpuShaderEntry* entries, uint32_t entryCount,
        PrGpuShaderLibrary* PR_NULLABLE* PR_NONNULL out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        if (entryCount == 0)
            return PrStatus_InvalidData;
        // Every entry point shares the one metallib, which the library's bytes hold until the library is destroyed, or
        // the one source. The first bytes tell them apart.
        const uint8_t* code = entries[0].code;
        size_t size = entries[0].codeSize;
        NSError* error = nil;
        id<MTLLibrary> library = nil;
        if (size >= 4 && prMemEquals(code, "MTLB", 4)) {
            dispatch_data_t data = dispatch_data_create(code, size, nullptr, ^{});
            library = [d->device newLibraryWithData:data error:&error];
            dispatch_release(data);
        } else {
            NSString* source = [[NSString alloc] initWithBytes:code length:size encoding:NSUTF8StringEncoding];
            if (source == nil)
                return PrStatus_InvalidData;
            MTLCompileOptions* options = [MTLCompileOptions new];
            options.languageVersion = MTLLanguageVersion3_1;
            library = [d->device newLibraryWithSource:source options:options error:&error];
            [options release];
            [source release];
        }
        if (library == nil) {
            NSLog(@"lib/gpu: Metal took no shader library: %@", error);
            return PrStatus_InvalidData;
        }
        GpuMetalLibrary* m = allocZeroed<GpuMetalLibrary>();
        static_cast<PrGpuShaderLibrary&>(*m) = kLibraryFunctions;
        m->device = device;
        m->entryCount = entryCount;
        m->entries = entries;
        m->library = library;
        *out = m;
        return PrStatus_Ok;
    }
}

void shaderLibraryDestroy(PrGpuShaderLibrary* library) {
    GpuMetalLibrary* m = static_cast<GpuMetalLibrary*>(library);
    [m->library release];
    prMemoryFree(m->entries);
    prMemoryFree(m);
}

void pipelineRetain(PrGpuDevice* device, PrGpuPipeline pipeline) {
    gpuMetalDeviceFrom(device)->pipelines.retain(pipeline.id);
}

void pipelineRelease(PrGpuDevice* device, PrGpuPipeline pipeline) {
    if (!gpuMetalDeviceFrom(device)->pipelines.release(pipeline.id))
        return;
    gpuMetalRetire(gpuMetalDeviceFrom(device), GpuMetalRetiredKind_Pipeline, pipeline.id);
}

PrGpuExtent pipelineGroupSize(const PrGpuDevice* device, PrGpuPipeline pipeline) {
    MTLSize size = gpuMetalDeviceFrom(device)->pipelines[pipeline.id].groupSize;
    return PrGpuExtent{uint32_t(size.width), uint32_t(size.height), uint32_t(size.depth)};
}

#if TARGET_OS_OSX

// Returns what the screen that shows most of the view's window can show, or the main screen if the view is not in a
// window. It reads AppKit, so it must be called on the main thread.
GpuMetalDisplay displayOf(NSView* view) {
    GpuMetalDisplay display{1.0f, PrColorSpace_Srgb};
    NSScreen* screen = view.window != nil ? view.window.screen : NSScreen.mainScreen;
    if (screen != nil) {
        display.potentialHeadroom = float(screen.maximumPotentialExtendedDynamicRangeColorComponentValue);
        if ([screen canRepresentDisplayGamut:NSDisplayGamutP3])
            display.gamut = PrColorSpace_DisplayP3;
    }
    return display;
}

#else

// Returns what the screen of the view's scene can show: SDR in sRGB until the view is in a window, and always on a
// television, whose layers show no extended range, and on visionOS, which has no screens. It reads UIKit, so it must be
// called on the main thread.
GpuMetalDisplay displayOf(UIView* view) {
    GpuMetalDisplay display{1.0f, PrColorSpace_Srgb};
#if TARGET_OS_TV || TARGET_OS_VISION
    (void)view;
#else
    UIScreen* screen = view.window.windowScene.screen;
    if (screen != nil) {
        display.potentialHeadroom = float(screen.potentialEDRHeadroom);
        if (view.traitCollection.displayGamut == UIDisplayGamutP3)
            display.gamut = PrColorSpace_DisplayP3;
    }
#endif
    return display;
}

#endif

// Makes the layer present `info` for `intent`: half floats in scRGB, or 8-bit sRGB. Only HDR turns on EDR, which shows
// past SDR white.
void layerTakeInfo(CAMetalLayer* layer, PrGpuSwapChainInfo info, PrGpuSwapChainIntent intent) {
    bool extended = info.format == PrGpuFormat_Rgba16F;
    layer.pixelFormat = gpuMetalPixelFormat(info.format);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(extended ? kCGColorSpaceExtendedSRGB : kCGColorSpaceSRGB);
    layer.colorspace = space;
    CGColorSpaceRelease(space);
#if TARGET_OS_TV
    (void)intent;
#else
    layer.wantsExtendedDynamicRangeContent = extended && intent == PrGpuSwapChainIntent_Hdr ? YES : NO;
#endif
}

#if TARGET_OS_OSX

// Returns the Metal layer that presents to the view of `surface`, which the view backs or hosts, set for `desc`, or nil
// if the surface is not an AppKit view.
CAMetalLayer* PR_NULLABLE layerOf(const PrSurface* surface, const PrGpuSwapChainDesc* desc) {
    if (surface->kind != PrSurfaceKind_NsView)
        return nil;
    NSView* view = (NSView*)surface->handle;
    // A view that backs itself with a Metal layer keeps that layer, so that AppKit asks the view to display as it
    // resizes. Any other view hosts a new Metal layer.
    CAMetalLayer* layer = [view.layer isKindOfClass:CAMetalLayer.class] ? (CAMetalLayer*)view.layer : [CAMetalLayer layer];
    layer.contentsScale = view.window != nil ? view.window.backingScaleFactor : 1;
    if (view.layer != layer) {
        view.layer = layer;
        view.wantsLayer = YES;
    }
    // AppKit sets the gravity of a layer that backs a view from the view's placement, and that of a layer that a view
    // hosts is the swap chain's to set. A gravity's top is the layer's greatest y, which is the window's bottom where
    // the layer's geometry is flipped.
    bool stretch = desc->anchor == PrGpuSwapChainAnchor_Stretch;
    view.layerContentsPlacement =
        stretch ? NSViewLayerContentsPlacementScaleAxesIndependently : NSViewLayerContentsPlacementTopLeft;
    if (stretch)
        layer.contentsGravity = kCAGravityResize;
    else if ([layer contentsAreFlipped])
        layer.contentsGravity = kCAGravityBottomLeft;
    else
        layer.contentsGravity = kCAGravityTopLeft;
    return layer;
}

#else

// Returns the Metal layer of the view of `surface`, set for `desc`, or nil if the surface is not a UIKit view whose
// layer is a Metal layer, since a UIKit view keeps the layer that its class makes. UIKit sets the layer's gravity from
// the view's content mode, and its scale from the view's, which follows the display once the view is in a window.
CAMetalLayer* PR_NULLABLE layerOf(const PrSurface* surface, const PrGpuSwapChainDesc* desc) {
    if (surface->kind != PrSurfaceKind_UiView)
        return nil;
    UIView* view = (UIView*)surface->handle;
    if (![view.layer isKindOfClass:CAMetalLayer.class])
        return nil;
    view.contentMode =
        desc->anchor == PrGpuSwapChainAnchor_Stretch ? UIViewContentModeScaleToFill : UIViewContentModeTopLeft;
    if (view.window != nil)
        view.contentScaleFactor = view.traitCollection.displayScale;
    return (CAMetalLayer*)view.layer;
}

#endif

PrStatus swapChainCreate(PrGpuDevice* device, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
#if TARGET_OS_VISION
    if (surface->kind == PrSurfaceKind_CompositorServices)
        return gpuMetalCompositorSwapChainCreate(device, surface, desc, out);
#endif
    @autoreleasepool {
        CAMetalLayer* layer = layerOf(surface, desc);
        if (layer == nil)
            return PrStatus_NotSupported;
        decltype(GpuMetalSwapChain::view) view = (decltype(GpuMetalSwapChain::view))surface->handle;
        layer.device = d->device;
        PrGpuSwapChainInfo info = gpuMetalSwapChainInfoFromDisplay(desc->intent, displayOf(view));
        layerTakeInfo(layer, info, desc->intent);
        // A drawable is a render target alone, which the compositor reads fastest. A frame that is read back draws into
        // the swap chain's own texture instead (prGpuSwapChainRequestCapture).
        layer.framebufferOnly = YES;
        layer.presentsWithTransaction = (desc->flags & PrGpuSwapChainFlag_Threaded) == 0;
        // A Mac's layer that does not wait for the display tears. Metal has no mode that replaces a frame that waits,
        // and a layer of UIKit's platforms always waits.
#if TARGET_OS_OSX
        const PrGpuSwapChainSync sync =
            desc->sync == PrGpuSwapChainSync_Immediate ? PrGpuSwapChainSync_Immediate : PrGpuSwapChainSync_Vsync;
        layer.displaySyncEnabled = sync == PrGpuSwapChainSync_Vsync;
#else
        const PrGpuSwapChainSync sync = PrGpuSwapChainSync_Vsync;
#endif
        // The compositor blends a layer that is not opaque by its premultiplied alpha.
        layer.opaque = (desc->flags & PrGpuSwapChainFlag_Transparent) == 0;
        queueAddResidency(d, layerResidency(d, layer));
        GpuMetalSwapChain* sc = allocZeroed<GpuMetalSwapChain>();
        static_cast<PrGpuSwapChain&>(*sc) = *d->swapChainFunctions;
        gpuSharedSwapChainInit(sc, device, surface, desc);
        sc->info = info;
        sc->sync = sync;
        sc->intent = desc->intent;
        sc->layer = [layer retain];
        sc->view = view;
        sc->transactional = layer.presentsWithTransaction;
        *out = sc;
        return PrStatus_Ok;
    }
}

// Lets go of the acquired drawable's texture, whose slot stays until the work that drew into it is done.
void releaseDrawable(GpuMetalDevice* d, GpuMetalSwapChain* sc) {
    if (sc->texture.id != 0)
        gpuMetalRetire(d, GpuMetalRetiredKind_Resource, sc->texture.id);
    sc->texture = PrGpuTexture{};
    [sc->drawable release];
    sc->drawable = nil;
}

// The functions of the device's objects.
constexpr PrGpuShaderLibrary kLibraryFunctions = {
    .destroyFn = shaderLibraryDestroy,
    .entriesFn = gpuSharedLibraryEntries,
};

MTLVertexFormat vertexFormatOf(PrGpuVertexFormat format) {
    switch (format) {
        case PrGpuVertexFormat_Float: return MTLVertexFormatFloat;
        case PrGpuVertexFormat_Float2: return MTLVertexFormatFloat2;
        case PrGpuVertexFormat_Float3: return MTLVertexFormatFloat3;
        case PrGpuVertexFormat_Float4: return MTLVertexFormatFloat4;
        case PrGpuVertexFormat_Half2: return MTLVertexFormatHalf2;
        case PrGpuVertexFormat_Half4: return MTLVertexFormatHalf4;
        case PrGpuVertexFormat_Uint: return MTLVertexFormatUInt;
        case PrGpuVertexFormat_Uint2: return MTLVertexFormatUInt2;
        case PrGpuVertexFormat_Uint3: return MTLVertexFormatUInt3;
        case PrGpuVertexFormat_Uint4: return MTLVertexFormatUInt4;
        case PrGpuVertexFormat_Sint: return MTLVertexFormatInt;
        case PrGpuVertexFormat_Sint2: return MTLVertexFormatInt2;
        case PrGpuVertexFormat_Sint3: return MTLVertexFormatInt3;
        case PrGpuVertexFormat_Sint4: return MTLVertexFormatInt4;
        case PrGpuVertexFormat_Unorm8x4: return MTLVertexFormatUChar4Normalized;
        case PrGpuVertexFormat_Snorm8x4: return MTLVertexFormatChar4Normalized;
        case PrGpuVertexFormat_Uint8x4: return MTLVertexFormatUChar4;
        case PrGpuVertexFormat_Unorm16x2: return MTLVertexFormatUShort2Normalized;
        case PrGpuVertexFormat_Unorm16x4: return MTLVertexFormatUShort4Normalized;
        case PrGpuVertexFormat_Snorm16x2: return MTLVertexFormatShort2Normalized;
        case PrGpuVertexFormat_Snorm16x4: return MTLVertexFormatShort4Normalized;
        default: return MTLVertexFormatInvalid;
    }
}

// The sizes of acceleration structures, which the device reports for their descriptors.
PrGpuAccelerationSizes sizesOf(GpuMetalDevice* d, MTLAccelerationStructureDescriptor* desc) {
    MTLAccelerationStructureSizes sizes = [d->device accelerationStructureSizesWithDescriptor:desc];
    return PrGpuAccelerationSizes{.size = sizes.accelerationStructureSize, .scratchSize = sizes.buildScratchBufferSize};
}

PrGpuAccelerationSizes bottomLevelSizes(PrGpuDevice* device, const PrGpuTriangles* geometries, uint32_t count) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    @autoreleasepool {
        return sizesOf(d, gpuMetalBottomLevelDescriptor(d, geometries, count));
    }
}

PrGpuAccelerationSizes topLevelSizes(PrGpuDevice* device, uint32_t instanceCount) {
    @autoreleasepool {
        return sizesOf(gpuMetalDeviceFrom(device), gpuMetalTopLevelDescriptor(instanceCount));
    }
}

} // namespace

void* gpuMetalCommandsStream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer,
        uint64_t* offset) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(static_cast<GpuSharedCommands*>(commands)->device);
    uint32_t slot = 0;
    void* bytes = gpuMetalStream(d, gpuMetalCommandsFrom(commands), size, gpuSharedStreamAlignment(d, usage), &slot, offset);
    buffer->id = slot;
    return bytes;
}

void gpuMetalCommandsOnDone(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context) {
    gpuMetalCommandsFrom(commands)->dones.push(GpuMetalDone{done, context});
}

void gpuMetalPassSetViewport(PrGpuPass* handle, PrRect viewport, float minDepth, float maxDepth) {
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    [pass->encoder setViewport:MTLViewport{double(viewport.left), double(viewport.top),
        double(viewport.right - viewport.left),
        double(viewport.bottom - viewport.top), double(minDepth), double(maxDepth)}];
    gpuMetalPassChanged(pass, PrGpuNativeStateFlag_Viewport);
}

void gpuMetalPassSetScissor(PrGpuPass* handle, PrIRect scissor) {
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    // Metal requires the scissor within the attachments.
    int32_t left = scissor.left > 0 ? scissor.left : 0;
    int32_t top = scissor.top > 0 ? scissor.top : 0;
    int32_t right = scissor.right < int32_t(pass->extent.x) ? scissor.right : int32_t(pass->extent.x);
    int32_t bottom = scissor.bottom < int32_t(pass->extent.y) ? scissor.bottom : int32_t(pass->extent.y);
    if (right < left)
        right = left;
    if (bottom < top)
        bottom = top;
    [pass->encoder setScissorRect:MTLScissorRect{NSUInteger(left), NSUInteger(top), NSUInteger(right - left),
        NSUInteger(bottom - top)}];
    gpuMetalPassChanged(pass, PrGpuNativeStateFlag_Scissor);
}

void gpuMetalPassSetBlendConstant(PrGpuPass* handle, PrColor constant) {
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    [pass->encoder setBlendColorRed:constant.r green:constant.g blue:constant.b alpha:constant.a];
    gpuMetalPassChanged(pass, PrGpuNativeStateFlag_BlendConstant);
}

void gpuMetalPassSetStencilReference(PrGpuPass* handle, uint8_t reference) {
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    [pass->encoder setStencilReferenceValue:reference];
    gpuMetalPassChanged(pass, PrGpuNativeStateFlag_StencilReference);
}

void gpuMetalPassSetIndexBuffer(PrGpuPass* handle, PrGpuBuffer buffer, uint64_t offset, bool wide) {
    GpuMetalPass* pass = static_cast<GpuMetalPass*>(handle);
    pass->indexBuffer = buffer;
    pass->indexOffset = offset;
    pass->indexType = wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
}

void gpuMetalSwapChainDestroy(PrGpuSwapChain* handle) {
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(handle)->device;
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    GpuMetalSwapChain* sc = static_cast<GpuMetalSwapChain*>(handle);
    gpuMetalWaitIdle(device);
    releaseDrawable(d, sc);
    queueRemoveResidency(d, layerResidency(d, sc->layer));
    [sc->layer release];
    prMemoryFree(sc);
}

// A layer waits for a drawable only when asked for one, at its extent, which the frame gives.
void gpuMetalSwapChainWait(PrGpuSwapChain*) {}

void gpuMetalSwapChainPresent(PrGpuSwapChain* handle, PrGpuCommands* commands) {
    if (gpuSharedSwapChainPresentCapture(static_cast<GpuSharedSwapChain*>(handle), commands))
        return;
    PrGpuDevice* device = static_cast<GpuSharedSwapChain*>(handle)->device;
    GpuMetalSwapChain* sc = static_cast<GpuMetalSwapChain*>(handle);
    if (sc->drawable == nil)
        return;
    gpuMetalCommandsFrom(commands)->drawables.push(GpuMetalDrawable{[sc->drawable retain], sc->transactional});
    releaseDrawable(gpuMetalDeviceFrom(device), sc);
}

MTLPixelFormat gpuMetalPixelFormat(PrGpuFormat format) {
    switch (prGpuFormatStored(format)) {
        case PrGpuFormat_R8: return MTLPixelFormatR8Unorm;
        case PrGpuFormat_Rg8: return MTLPixelFormatRG8Unorm;
        case PrGpuFormat_R16: return MTLPixelFormatR16Unorm;
        case PrGpuFormat_Rg16: return MTLPixelFormatRG16Unorm;
        case PrGpuFormat_Rgba8: return MTLPixelFormatRGBA8Unorm;
        case PrGpuFormat_Rgba8Srgb: return MTLPixelFormatRGBA8Unorm_sRGB;
        case PrGpuFormat_Bgra8: return MTLPixelFormatBGRA8Unorm;
        case PrGpuFormat_Bgra8Srgb: return MTLPixelFormatBGRA8Unorm_sRGB;
        case PrGpuFormat_Rgb10A2: return MTLPixelFormatRGB10A2Unorm;
        case PrGpuFormat_Rg11B10F: return MTLPixelFormatRG11B10Float;
        case PrGpuFormat_R16F: return MTLPixelFormatR16Float;
        case PrGpuFormat_Rg16F: return MTLPixelFormatRG16Float;
        case PrGpuFormat_Rgba16F: return MTLPixelFormatRGBA16Float;
        case PrGpuFormat_R32F: return MTLPixelFormatR32Float;
        case PrGpuFormat_Rg32F: return MTLPixelFormatRG32Float;
        case PrGpuFormat_Rgba32F: return MTLPixelFormatRGBA32Float;
        case PrGpuFormat_R8Uint: return MTLPixelFormatR8Uint;
        case PrGpuFormat_R16Uint: return MTLPixelFormatR16Uint;
        case PrGpuFormat_R32Uint: return MTLPixelFormatR32Uint;
        case PrGpuFormat_Rg32Uint: return MTLPixelFormatRG32Uint;
        case PrGpuFormat_Rgba32Uint: return MTLPixelFormatRGBA32Uint;
        case PrGpuFormat_D16: return MTLPixelFormatDepth16Unorm;
        case PrGpuFormat_D32F: return MTLPixelFormatDepth32Float;
        case PrGpuFormat_D32FS8: return MTLPixelFormatDepth32Float_Stencil8;
        case PrGpuFormat_Bc1: return MTLPixelFormatBC1_RGBA;
        case PrGpuFormat_Bc1Srgb: return MTLPixelFormatBC1_RGBA_sRGB;
        case PrGpuFormat_Bc2: return MTLPixelFormatBC2_RGBA;
        case PrGpuFormat_Bc2Srgb: return MTLPixelFormatBC2_RGBA_sRGB;
        case PrGpuFormat_Bc3: return MTLPixelFormatBC3_RGBA;
        case PrGpuFormat_Bc3Srgb: return MTLPixelFormatBC3_RGBA_sRGB;
        case PrGpuFormat_Bc4: return MTLPixelFormatBC4_RUnorm;
        case PrGpuFormat_Bc4Snorm: return MTLPixelFormatBC4_RSnorm;
        case PrGpuFormat_Bc5: return MTLPixelFormatBC5_RGUnorm;
        case PrGpuFormat_Bc5Snorm: return MTLPixelFormatBC5_RGSnorm;
        case PrGpuFormat_Bc6HUfloat: return MTLPixelFormatBC6H_RGBUfloat;
        case PrGpuFormat_Bc6HSfloat: return MTLPixelFormatBC6H_RGBFloat;
        case PrGpuFormat_Bc7: return MTLPixelFormatBC7_RGBAUnorm;
        case PrGpuFormat_Bc7Srgb: return MTLPixelFormatBC7_RGBAUnorm_sRGB;
        case PrGpuFormat_Etc2Rgb8: return MTLPixelFormatETC2_RGB8;
        case PrGpuFormat_Etc2Rgb8Srgb: return MTLPixelFormatETC2_RGB8_sRGB;
        case PrGpuFormat_Etc2Rgb8A1: return MTLPixelFormatETC2_RGB8A1;
        case PrGpuFormat_Etc2Rgb8A1Srgb: return MTLPixelFormatETC2_RGB8A1_sRGB;
        case PrGpuFormat_Etc2Rgba8: return MTLPixelFormatEAC_RGBA8;
        case PrGpuFormat_Etc2Rgba8Srgb: return MTLPixelFormatEAC_RGBA8_sRGB;
        case PrGpuFormat_EacR11: return MTLPixelFormatEAC_R11Unorm;
        case PrGpuFormat_EacR11Snorm: return MTLPixelFormatEAC_R11Snorm;
        case PrGpuFormat_EacRg11: return MTLPixelFormatEAC_RG11Unorm;
        case PrGpuFormat_EacRg11Snorm: return MTLPixelFormatEAC_RG11Snorm;
        case PrGpuFormat_Astc4x4: return MTLPixelFormatASTC_4x4_LDR;
        case PrGpuFormat_Astc4x4Srgb: return MTLPixelFormatASTC_4x4_sRGB;
        case PrGpuFormat_Astc4x4Hdr: return MTLPixelFormatASTC_4x4_HDR;
        case PrGpuFormat_Astc5x4: return MTLPixelFormatASTC_5x4_LDR;
        case PrGpuFormat_Astc5x4Srgb: return MTLPixelFormatASTC_5x4_sRGB;
        case PrGpuFormat_Astc5x4Hdr: return MTLPixelFormatASTC_5x4_HDR;
        case PrGpuFormat_Astc5x5: return MTLPixelFormatASTC_5x5_LDR;
        case PrGpuFormat_Astc5x5Srgb: return MTLPixelFormatASTC_5x5_sRGB;
        case PrGpuFormat_Astc5x5Hdr: return MTLPixelFormatASTC_5x5_HDR;
        case PrGpuFormat_Astc6x5: return MTLPixelFormatASTC_6x5_LDR;
        case PrGpuFormat_Astc6x5Srgb: return MTLPixelFormatASTC_6x5_sRGB;
        case PrGpuFormat_Astc6x5Hdr: return MTLPixelFormatASTC_6x5_HDR;
        case PrGpuFormat_Astc6x6: return MTLPixelFormatASTC_6x6_LDR;
        case PrGpuFormat_Astc6x6Srgb: return MTLPixelFormatASTC_6x6_sRGB;
        case PrGpuFormat_Astc6x6Hdr: return MTLPixelFormatASTC_6x6_HDR;
        case PrGpuFormat_Astc8x5: return MTLPixelFormatASTC_8x5_LDR;
        case PrGpuFormat_Astc8x5Srgb: return MTLPixelFormatASTC_8x5_sRGB;
        case PrGpuFormat_Astc8x5Hdr: return MTLPixelFormatASTC_8x5_HDR;
        case PrGpuFormat_Astc8x6: return MTLPixelFormatASTC_8x6_LDR;
        case PrGpuFormat_Astc8x6Srgb: return MTLPixelFormatASTC_8x6_sRGB;
        case PrGpuFormat_Astc8x6Hdr: return MTLPixelFormatASTC_8x6_HDR;
        case PrGpuFormat_Astc8x8: return MTLPixelFormatASTC_8x8_LDR;
        case PrGpuFormat_Astc8x8Srgb: return MTLPixelFormatASTC_8x8_sRGB;
        case PrGpuFormat_Astc8x8Hdr: return MTLPixelFormatASTC_8x8_HDR;
        case PrGpuFormat_Astc10x5: return MTLPixelFormatASTC_10x5_LDR;
        case PrGpuFormat_Astc10x5Srgb: return MTLPixelFormatASTC_10x5_sRGB;
        case PrGpuFormat_Astc10x5Hdr: return MTLPixelFormatASTC_10x5_HDR;
        case PrGpuFormat_Astc10x6: return MTLPixelFormatASTC_10x6_LDR;
        case PrGpuFormat_Astc10x6Srgb: return MTLPixelFormatASTC_10x6_sRGB;
        case PrGpuFormat_Astc10x6Hdr: return MTLPixelFormatASTC_10x6_HDR;
        case PrGpuFormat_Astc10x8: return MTLPixelFormatASTC_10x8_LDR;
        case PrGpuFormat_Astc10x8Srgb: return MTLPixelFormatASTC_10x8_sRGB;
        case PrGpuFormat_Astc10x8Hdr: return MTLPixelFormatASTC_10x8_HDR;
        case PrGpuFormat_Astc10x10: return MTLPixelFormatASTC_10x10_LDR;
        case PrGpuFormat_Astc10x10Srgb: return MTLPixelFormatASTC_10x10_sRGB;
        case PrGpuFormat_Astc10x10Hdr: return MTLPixelFormatASTC_10x10_HDR;
        case PrGpuFormat_Astc12x10: return MTLPixelFormatASTC_12x10_LDR;
        case PrGpuFormat_Astc12x10Srgb: return MTLPixelFormatASTC_12x10_sRGB;
        case PrGpuFormat_Astc12x10Hdr: return MTLPixelFormatASTC_12x10_HDR;
        case PrGpuFormat_Astc12x12: return MTLPixelFormatASTC_12x12_LDR;
        case PrGpuFormat_Astc12x12Srgb: return MTLPixelFormatASTC_12x12_sRGB;
        case PrGpuFormat_Astc12x12Hdr: return MTLPixelFormatASTC_12x12_HDR;
        default: return MTLPixelFormatInvalid;
    }
}

PrGpuFormat gpuMetalFormatFromPixelFormat(MTLPixelFormat format) {
    for (uint8_t f = 1; f < PrGpuFormat_Count; ++f) {
        if (gpuMetalPixelFormat(PrGpuFormat(f)) == format)
            return PrGpuFormat(f);
    }
    return PrGpuFormat_None;
}

MTLCompareFunction gpuMetalCompare(PrGpuCompare compare) {
    switch (compare) {
        case PrGpuCompare_Never: return MTLCompareFunctionNever;
        case PrGpuCompare_Less: return MTLCompareFunctionLess;
        case PrGpuCompare_Equal: return MTLCompareFunctionEqual;
        case PrGpuCompare_LessEqual: return MTLCompareFunctionLessEqual;
        case PrGpuCompare_Greater: return MTLCompareFunctionGreater;
        case PrGpuCompare_NotEqual: return MTLCompareFunctionNotEqual;
        case PrGpuCompare_GreaterEqual: return MTLCompareFunctionGreaterEqual;
        default: return MTLCompareFunctionAlways;
    }
}

MTLBlendFactor gpuMetalBlendFactor(PrGpuBlendFactor factor, bool alpha) {
    switch (factor) {
        case PrGpuBlendFactor_Zero: return MTLBlendFactorZero;
        case PrGpuBlendFactor_Source: return alpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorSourceColor;
        case PrGpuBlendFactor_OneMinusSource:
            return alpha ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOneMinusSourceColor;
        case PrGpuBlendFactor_SourceAlpha: return MTLBlendFactorSourceAlpha;
        case PrGpuBlendFactor_OneMinusSourceAlpha: return MTLBlendFactorOneMinusSourceAlpha;
        case PrGpuBlendFactor_Target: return alpha ? MTLBlendFactorDestinationAlpha : MTLBlendFactorDestinationColor;
        case PrGpuBlendFactor_OneMinusTarget:
            return alpha ? MTLBlendFactorOneMinusDestinationAlpha : MTLBlendFactorOneMinusDestinationColor;
        case PrGpuBlendFactor_TargetAlpha: return MTLBlendFactorDestinationAlpha;
        case PrGpuBlendFactor_OneMinusTargetAlpha: return MTLBlendFactorOneMinusDestinationAlpha;
        case PrGpuBlendFactor_SourceAlphaSaturated: return MTLBlendFactorSourceAlphaSaturated;
        case PrGpuBlendFactor_Constant: return alpha ? MTLBlendFactorBlendAlpha : MTLBlendFactorBlendColor;
        case PrGpuBlendFactor_OneMinusConstant:
            return alpha ? MTLBlendFactorOneMinusBlendAlpha : MTLBlendFactorOneMinusBlendColor;
        case PrGpuBlendFactor_Source1: return alpha ? MTLBlendFactorSource1Alpha : MTLBlendFactorSource1Color;
        case PrGpuBlendFactor_OneMinusSource1:
            return alpha ? MTLBlendFactorOneMinusSource1Alpha : MTLBlendFactorOneMinusSource1Color;
        default: return MTLBlendFactorOne;
    }
}

MTLBlendOperation gpuMetalBlendOp(PrGpuBlendOp op) {
    switch (op) {
        case PrGpuBlendOp_Subtract: return MTLBlendOperationSubtract;
        case PrGpuBlendOp_ReverseSubtract: return MTLBlendOperationReverseSubtract;
        case PrGpuBlendOp_Min: return MTLBlendOperationMin;
        case PrGpuBlendOp_Max: return MTLBlendOperationMax;
        default: return MTLBlendOperationAdd;
    }
}

MTLPrimitiveType gpuMetalPrimitive(PrGpuTopology topology) {
    switch (topology) {
        case PrGpuTopology_TriangleStrip: return MTLPrimitiveTypeTriangleStrip;
        case PrGpuTopology_LineList: return MTLPrimitiveTypeLine;
        case PrGpuTopology_LineStrip: return MTLPrimitiveTypeLineStrip;
        case PrGpuTopology_PointList: return MTLPrimitiveTypePoint;
        default: return MTLPrimitiveTypeTriangle;
    }
}

MTLPrimitiveTopologyClass gpuMetalTopologyClass(PrGpuTopology topology) {
    switch (topology) {
        case PrGpuTopology_LineList:
        case PrGpuTopology_LineStrip: return MTLPrimitiveTopologyClassLine;
        case PrGpuTopology_PointList: return MTLPrimitiveTopologyClassPoint;
        default: return MTLPrimitiveTopologyClassTriangle;
    }
}

MTLVertexDescriptor* PR_NULLABLE gpuMetalVertexDescriptor(const PrGpuVertexLayout& layout) {
    if (layout.attributeCount == 0)
        return nil;
    MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
    for (uint32_t i = 0; i < layout.attributeCount; ++i) {
        const PrGpuVertexAttribute& a = layout.attributes[i];
        vd.attributes[i].format = vertexFormatOf(a.format);
        vd.attributes[i].offset = a.offset;
        vd.attributes[i].bufferIndex = GpuMetalBinding_Vertices + a.buffer;
    }
    for (uint32_t i = 0; i < layout.bufferCount; ++i) {
        MTLVertexBufferLayoutDescriptor* b = vd.layouts[GpuMetalBinding_Vertices + i];
        b.stride = layout.buffers[i].stride;
        b.stepFunction = MTLVertexStepFunctionPerVertex;
        if (layout.buffers[i].step == PrGpuVertexStep_Instance)
            b.stepFunction = MTLVertexStepFunctionPerInstance;
        b.stepRate = 1;
    }
    return vd;
}

// Puts an object into a new resource slot, adds it to the residency set and writes its heap entry. Returns zero if no
// slot is left. The caller holds the mutex.
uint32_t gpuMetalResourceAddLocked(GpuMetalDevice* d, GpuMetalSlot kind, id object, uint64_t entry) {
    uint32_t slot = d->resources.take();
    if (slot == 0)
        return 0;
    GpuMetalResource& r = d->resources[slot];
    r.kind = kind;
    r.object = [object retain];
    [d->residency addAllocation:object];
    d->residencyDirty = true;
    setHeapEntry(d->resourceHeap, slot, entry);
    return slot;
}

uint32_t gpuMetalResourceAdd(GpuMetalDevice* d, GpuMetalSlot kind, id object, uint64_t entry) {
    prMutexLock(&d->mutex);
    uint32_t slot = gpuMetalResourceAddLocked(d, kind, object, entry);
    prMutexUnlock(&d->mutex);
    return slot;
}

// Frees what the command buffers that are done held: retired objects, the blocks, allocators and tables of their
// recording, and the staging blocks of their uploads. The caller holds the mutex.
void gpuMetalCollect(GpuMetalDevice* d) {
    uint64_t done = d->done.load();
    uint32_t kept = 0;
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        const GpuMetalInFlight& f = d->inFlight.data[i];
        if (f.fence == 0 || f.fence > done)
            d->inFlight.data[kept++] = f;
    }
    d->inFlight.count = kept;
    uint64_t oldest = kept != 0 ? d->inFlight.data[0].serial : d->serial;
    kept = 0;
    for (uint32_t i = 0; i < d->retired.count; ++i) {
        const GpuMetalRetired& r = d->retired.data[i];
        if (r.serial > oldest) {
            d->retired.data[kept++] = r;
        } else if (r.kind == GpuMetalRetiredKind_Resource) {
            freeResource(d, r.slot);
        } else {
            freePipeline(d, r.slot);
        }
    }
    d->retired.count = kept;
    kept = 0;
    for (uint32_t i = 0; i < d->held.count; ++i) {
        GpuMetalHeld& h = d->held.data[i];
        if (h.fence > done) {
            d->held.data[kept++] = h;
            continue;
        }
        switch (h.kind) {
            case GpuMetalHeldKind_StreamBlock:
                blockRecycle(d, h.block);
                break;
            default:
                d->heldRecycle(d, h);
                break;
        }
    }
    d->held.count = kept;
    gpuSharedStagingCollect(&d->staging, done);
}

// Retires an object, which is freed once the command buffers that began before now are done.
void gpuMetalRetire(GpuMetalDevice* d, GpuMetalRetiredKind kind, uint32_t slot) {
    prMutexLock(&d->mutex);
    d->retired.push(GpuMetalRetired{d->serial, kind, slot});
    gpuMetalCollect(d);
    prMutexUnlock(&d->mutex);
}

void gpuMetalCommitResidency(GpuMetalDevice* d) {
    if (d->residencyDirty) {
        [d->residency commit];
        d->residencyDirty = false;
    }
}

id<MTLBuffer> gpuMetalBuffer(const GpuMetalDevice* d, uint32_t slot) {
    PR_ASSERT(d->resources[slot].kind == GpuMetalSlot_Buffer);
    return d->resources[slot].object;
}

id<MTLTexture> gpuMetalTexture(const GpuMetalDevice* d, uint32_t slot) {
    PR_ASSERT(d->resources[slot].kind == GpuMetalSlot_Texture);
    return d->resources[slot].object;
}

void gpuMetalWait(PrGpuDevice* device, PrGpuFence fence) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    prMutexLock(&d->doneMutex);
    while (d->done.load() < fence)
        prConditionWait(&d->doneSignal, &d->doneMutex);
    prMutexUnlock(&d->doneMutex);
    prMutexLock(&d->mutex);
    gpuMetalCollect(d);
    prMutexUnlock(&d->mutex);
}

void gpuMetalWaitIdle(PrGpuDevice* device) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    prMutexLock(&d->mutex);
    d->uploadsSubmit(d);
    PrGpuFence fence = d->submitted;
    prMutexUnlock(&d->mutex);
    gpuMetalWait(device, fence);
}

uint32_t gpuMetalPipelineAdd(GpuMetalDevice* d, const GpuMetalPipeline& pipeline) {
    prMutexLock(&d->mutex);
    uint32_t id = d->pipelines.take();
    if (id != 0)
        d->pipelines[id] = pipeline;
    prMutexUnlock(&d->mutex);
    return id;
}

MTLPrimitiveAccelerationStructureDescriptor* gpuMetalBottomLevelDescriptor(const GpuMetalDevice* d,
        const PrGpuTriangles* geometries, uint32_t count) {
    NSMutableArray* array = [NSMutableArray arrayWithCapacity:count];
    for (uint32_t i = 0; i < count; i++) {
        const PrGpuTriangles& g = geometries[i];
        MTLAccelerationStructureTriangleGeometryDescriptor* t =
            [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
        t.vertexBuffer = gpuMetalBuffer(d, g.vertices.id);
        t.vertexBufferOffset = g.vertexOffset;
        t.vertexStride = g.vertexStride;
        t.vertexFormat = MTLAttributeFormatFloat3;
        t.opaque = g.opaque;
        t.triangleCount = g.vertexCount / 3;
        if (g.indices.id != 0) {
            t.indexBuffer = gpuMetalBuffer(d, g.indices.id);
            t.indexBufferOffset = g.indexOffset;
            t.indexType = MTLIndexTypeUInt32;
            t.triangleCount = g.indexCount / 3;
        }
        [array addObject:t];
    }
    MTLPrimitiveAccelerationStructureDescriptor* desc = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    desc.geometryDescriptors = array;
    return desc;
}

MTLInstanceAccelerationStructureDescriptor* gpuMetalTopLevelDescriptor(uint32_t count) {
    MTLInstanceAccelerationStructureDescriptor* desc = [MTLInstanceAccelerationStructureDescriptor descriptor];
    desc.instanceCount = count;
    desc.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeIndirect;
    desc.usage = MTLAccelerationStructureUsagePreferFastBuild;
    return desc;
}

void gpuMetalWriteInstances(const GpuMetalDevice* d, const PrGpuInstance* instances, uint32_t count,
        MTLIndirectAccelerationStructureInstanceDescriptor* out) {
    for (uint32_t i = 0; i < count; i++) {
        const PrGpuInstance& instance = instances[i];
        // Made on the stack and copied whole, so that nothing is read back from the stream.
        MTLIndirectAccelerationStructureInstanceDescriptor desc{};
        // Metal's matrix is packed by columns: four columns of three rows.
        for (int column = 0; column < 4; column++)
            for (int row = 0; row < 3; row++)
                desc.transformationMatrix.columns[column].elements[row] = instance.transform[row * 4 + column];
        desc.options = MTLAccelerationStructureInstanceOptionOpaque;
        desc.mask = instance.mask;
        desc.userID = instance.id;
        id<MTLAccelerationStructure> bottom = d->resources[instance.bottomLevel.id].object;
        desc.accelerationStructureID = bottom.gpuResourceID;
        prMemCopy(&out[i], &desc, sizeof(desc));
    }
}

void* gpuMetalStream(GpuMetalDevice* d, GpuMetalCommands* c, uint64_t size, uint64_t alignment, uint32_t* slot,
        uint64_t* offset) {
    GpuMetalBlock* last = c->blocks.count != 0 ? &c->blocks.last() : nullptr;
    uint64_t at = last != nullptr ? alignUp(last->used, alignment) : 0;
    if (last == nullptr || at + size > last->buffer.length) {
        prMutexLock(&d->mutex);
        GpuMetalBlock block = blockTake(d, size);
        prMutexUnlock(&d->mutex);
        if (block.buffer == nil) {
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
    return static_cast<uint8_t*>(last->buffer.contents) + at;
}

void gpuMetalRenderPipelineSet(const GpuMetalPipeline& p, id encoder) {
    [encoder setRenderPipelineState:p.state];
    [encoder setDepthStencilState:p.depthStencil];
    [encoder setCullMode:p.cull];
    [encoder setFrontFacingWinding:p.winding];
    [encoder setDepthBias:p.depthBias slopeScale:p.depthBiasSlope clamp:p.depthBiasClamp];
}

PrStatus gpuMetalSwapChainAcquire(PrGpuSwapChain* handle, PrUVec2 extent, PrGpuSwapChainFrame* out) {
    if (gpuSharedSwapChainAcquireCapture(static_cast<GpuSharedSwapChain*>(handle), extent, &out->color))
        return PrStatus_Ok;
    GpuMetalDevice* d = gpuMetalDeviceFrom(static_cast<GpuSharedSwapChain*>(handle)->device);
    GpuMetalSwapChain* sc = static_cast<GpuMetalSwapChain*>(handle);
    @autoreleasepool {
        releaseDrawable(d, sc);

        // An HDR or wide gamut swap chain follows its window's display, which changes if the window moves to another
        // display or the display's mode changes, and on iOS once the view is in a window. AppKit and UIKit can be read
        // only on the main thread, so an acquire on another thread keeps the choice that was last made on the main
        // thread.
        if (sc->intent != PrGpuSwapChainIntent_Sdr && [NSThread isMainThread]) {
            PrGpuSwapChainInfo info = gpuMetalSwapChainInfoFromDisplay(sc->intent, displayOf(sc->view));
            if (info.format != sc->info.format || info.space != sc->info.space) {
                layerTakeInfo(sc->layer, info, sc->intent);
                sc->info = info;
            }
        }
        CGSize size = CGSizeMake(extent.x, extent.y);
        if (!CGSizeEqualToSize(sc->layer.drawableSize, size))
            sc->layer.drawableSize = size;
        id<CAMetalDrawable> drawable = [sc->layer nextDrawable];
        if (drawable == nil)
            return PrStatus_InvalidState;
        id<MTLTexture> texture = drawable.texture;
        uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Texture, texture, texture.gpuResourceID._impl);
        if (slot == 0)
            return PrStatus_Limit;
        // Where the layer's residency set holds the drawable's texture, the device's does not.
        if (layerResidency(d, sc->layer) != nil) {
            prMutexLock(&d->mutex);
            [d->residency removeAllocation:texture];
            prMutexUnlock(&d->mutex);
        }
        d->resources[slot].texture = PrGpuTextureDesc{
            .format = sc->info.format,
            .usage = PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled,
            .levels = 1,
            .samples = 1,
            .extent = {uint32_t(texture.width), uint32_t(texture.height), 1},
        };
        sc->drawable = [drawable retain];
        sc->texture = PrGpuTexture{slot};
        out->color = sc->texture;
        return PrStatus_Ok;
    }
}

void gpuMetalSubmissionDone(GpuMetalDevice* d, PrGpuFence fence, GpuMetalDone* PR_NULLABLE dones, uint32_t doneCount,
        NSError* PR_NULLABLE error, PrGpuOutcome outcome, double seconds) {
    if (error != nil) {
        NSLog(@"lib/gpu: Metal reported an error from a command buffer: %@", error);
        d->lost.store(true);
    }
    // The thread that committed the work wrote what the functions read (the commit functions of the backends).
    PR_THREAD_HANDOFF_RECEIVE(dones);
    for (uint32_t i = 0; i < doneCount; ++i)
        dones[i].done(dones[i].context, outcome, seconds);
    prMemoryFree(dones);
    prMutexLock(&d->doneMutex);
    uint64_t done = d->done.load();
    if (fence != done + 1) {
        d->doneAhead.push(fence);
    } else {
        // Reaching a fence means that every submission before it is done, so one that completed early waits here.
        ++done;
        for (uint32_t i = 0; i < d->doneAhead.count;) {
            if (d->doneAhead.data[i] == done + 1) {
                ++done;
                d->doneAhead.data[i] = d->doneAhead.last();
                d->doneAhead.pop();
                i = 0;
            } else {
                ++i;
            }
        }
        d->done.store(done);
        prConditionBroadcast(&d->doneSignal);
    }
    prMutexUnlock(&d->doneMutex);
}

void gpuMetalSubmissionRecord(GpuMetalDevice* d, GpuMetalCommands* c, PrGpuFence fence) {
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        if (d->inFlight.data[i].serial == c->serial)
            d->inFlight.data[i].fence = fence;
    }
    for (uint32_t i = 0; i < c->blocks.count; ++i) {
        d->held.push(GpuMetalHeld{.fence = fence, .kind = GpuMetalHeldKind_StreamBlock, .block = c->blocks.data[i]});
    }
}

void gpuMetalUploadsRecord(GpuMetalDevice* d, PrGpuFence fence) {
    for (uint32_t i = 0; i < d->inFlight.count; ++i) {
        if (d->inFlight.data[i].serial == d->uploadSerial)
            d->inFlight.data[i].fence = fence;
    }
    gpuSharedStagingSubmitted(&d->staging, fence);
    gpuSharedUploadBatchClear(&d->uploadBatch);
}

GpuMetalDone* PR_NULLABLE gpuMetalDonesCopy(const GpuMetalCommands* c) {
    if (c->dones.count == 0)
        return nullptr;
    GpuMetalDone* dones = allocArray<GpuMetalDone>(c->dones.count);
    prMemCopy(dones, c->dones.data, sizeof(GpuMetalDone) * c->dones.count);
    return dones;
}

void gpuMetalCommandsInit(GpuMetalDevice* d, GpuMetalCommands* c) {
    static_cast<PrGpuCommands&>(*c) = *d->commandsFunctions;
    c->device = d;
    c->serial = d->serial++;
    d->inFlight.push(GpuMetalInFlight{c->serial, 0});
}

void gpuMetalCommandsDestroy(GpuMetalCommands* c) {
    for (uint32_t i = 0; i < c->scratch.count; ++i)
        prMemoryFree(c->scratch.data[i]);
    c->scratch.reset();
    c->blocks.reset();
    c->drawables.reset();
    c->dones.reset();
    prMemoryFree(c);
}

GpuMetalPipeline gpuMetalPipelineFromDesc(GpuMetalDevice* d, const PrGpuGraphicsPipelineDesc* desc) {
    MTLDepthStencilDescriptor* dd = [[MTLDepthStencilDescriptor new] autorelease];
    dd.depthCompareFunction = desc->depthTest ? gpuMetalCompare(desc->depthCompare) : MTLCompareFunctionAlways;
    dd.depthWriteEnabled = desc->depthWrite;
    if (desc->stencilTest) {
        MTLStencilDescriptor* faces[2] = {
            [[MTLStencilDescriptor new] autorelease],
            [[MTLStencilDescriptor new] autorelease],
        };
        const PrGpuStencilFace* from[2] = {&desc->stencilFront, &desc->stencilBack};
        for (int f = 0; f < 2; ++f) {
            faces[f].stencilFailureOperation = stencilOp(from[f]->fail);
            faces[f].depthFailureOperation = stencilOp(from[f]->depthFail);
            faces[f].depthStencilPassOperation = stencilOp(from[f]->pass);
            faces[f].stencilCompareFunction = gpuMetalCompare(from[f]->compare);
            faces[f].readMask = desc->stencilReadMask;
            faces[f].writeMask = desc->stencilWriteMask;
        }
        dd.frontFaceStencil = faces[0];
        dd.backFaceStencil = faces[1];
    }
    GpuMetalPipeline p{};
    p.depthStencil = [d->device newDepthStencilStateWithDescriptor:dd];
    p.primitive = gpuMetalPrimitive(desc->topology);
    if (desc->cull == PrGpuCull_Front)
        p.cull = MTLCullModeFront;
    else if (desc->cull == PrGpuCull_Back)
        p.cull = MTLCullModeBack;
    else
        p.cull = MTLCullModeNone;
    p.winding = desc->frontClockwise ? MTLWindingClockwise : MTLWindingCounterClockwise;
    p.depthBias = desc->depthBias;
    p.depthBiasSlope = desc->depthBiasSlope;
    p.depthBiasClamp = desc->depthBiasClamp;
    return p;
}

void gpuMetalCommandsSetPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline) {
    GpuMetalCommands* c = gpuMetalCommandsFrom(commands);
    c->pipeline = pipeline.id;
    const GpuMetalPipeline& p = gpuMetalDeviceFrom(c->device)->pipelines[pipeline.id];
    if (GpuMetalPass* pass = c->pass) {
        PR_ASSERT(!p.compute);
        gpuMetalRenderPipelineSet(p, pass->encoder);
        gpuMetalPassChanged(pass, PrGpuNativeStateFlag_Pipeline);
    }
}

uint32_t gpuMetalSlotsSetBuffer(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuBuffer buffer,
        uint64_t offset) {
    c->slots.buffers[slot] = buffer.id != 0 ? gpuMetalBuffer(d, buffer.id) : nil;
    c->slots.bufferOffsets[slot] = NSUInteger(offset);
    return GpuMetalBinding_Buffers + slot;
}

uint32_t gpuMetalSlotsSetRwBuffer(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuBuffer buffer,
        uint64_t offset) {
    uint32_t index = kGpuMetalBufferSlots + slot;
    c->slots.buffers[index] = buffer.id != 0 ? gpuMetalBuffer(d, buffer.id) : nil;
    c->slots.bufferOffsets[index] = NSUInteger(offset);
    return GpuMetalBinding_RwBuffers + slot;
}

uint32_t gpuMetalSlotsSetTexture(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuTexture texture,
        PrGpuSampler sampler) {
    c->slots.textures[GpuMetalTextureBinding_Textures + slot] = texture.id != 0 ? gpuMetalTexture(d, texture.id) : nil;
    c->slots.samplers[slot] = sampler.id != 0 ? d->samplers[sampler.id] : nil;
    return GpuMetalTextureBinding_Textures + slot;
}

uint32_t gpuMetalSlotsSetRwTexture(const GpuMetalDevice* d, GpuMetalCommands* c, uint32_t slot, PrGpuTexture texture) {
    uint32_t index = GpuMetalTextureBinding_RwTextures + slot;
    c->slots.textures[index] = texture.id != 0 ? gpuMetalTexture(d, texture.id) : nil;
    return index;
}

bool gpuMetalBindingsReadHeaps(NSArray<id<MTLBinding>>* PR_NULLABLE bindings) {
    for (id<MTLBinding> binding in bindings) {
        if (binding.used && binding.type == MTLBindingTypeBuffer &&
                (binding.index == GpuMetalBinding_Resources || binding.index == GpuMetalBinding_Samplers))
            return true;
    }
    return false;
}

void gpuMetalEncodeCopyTexture(const GpuMetalDevice* d, id encoder, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    bool is3d = d->resources[source.id].texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : sourceRegion->extent.depth;
    for (uint32_t i = 0; i < images; ++i) {
        NSUInteger depth = is3d ? sourceRegion->extent.depth : 1;
        NSUInteger sourceSlice = is3d ? 0 : sourceRegion->firstLayer + i;
        NSUInteger targetSlice = is3d ? 0 : targetRegion->firstLayer + i;
        [encoder copyFromTexture:gpuMetalTexture(d, source.id) sourceSlice:sourceSlice sourceLevel:sourceRegion->level
            sourceOrigin:MTLOriginMake(sourceRegion->x, sourceRegion->y, is3d ? sourceRegion->z : 0)
            sourceSize:MTLSizeMake(sourceRegion->extent.width, sourceRegion->extent.height, depth)
            toTexture:gpuMetalTexture(d, target.id) destinationSlice:targetSlice destinationLevel:targetRegion->level
            destinationOrigin:MTLOriginMake(targetRegion->x, targetRegion->y, is3d ? targetRegion->z : 0)];
    }
}

void gpuMetalEncodeCopyBufferToTexture(const GpuMetalDevice* d, id encoder, PrGpuBuffer source, uint64_t sourceOffset,
        uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    bool is3d = d->resources[target.id].texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : targetRegion->extent.depth;
    uint64_t imageBytes = layerBytes != 0 ? layerBytes : uint64_t(rowBytes) * targetRegion->extent.height;
    for (uint32_t i = 0; i < images; ++i) {
        NSUInteger depth = is3d ? targetRegion->extent.depth : 1;
        NSUInteger targetSlice = is3d ? 0 : targetRegion->firstLayer + i;
        [encoder copyFromBuffer:gpuMetalBuffer(d, source.id) sourceOffset:sourceOffset + i * imageBytes
            sourceBytesPerRow:rowBytes sourceBytesPerImage:imageBytes
            sourceSize:MTLSizeMake(targetRegion->extent.width, targetRegion->extent.height, depth)
            toTexture:gpuMetalTexture(d, target.id) destinationSlice:targetSlice destinationLevel:targetRegion->level
            destinationOrigin:MTLOriginMake(targetRegion->x, targetRegion->y, is3d ? targetRegion->z : 0)];
    }
}

void gpuMetalEncodeCopyTextureToBuffer(const GpuMetalDevice* d, id encoder, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
        uint32_t layerBytes) {
    bool is3d = d->resources[source.id].texture.kind == PrGpuTextureKind_3d;
    uint32_t images = is3d ? 1 : sourceRegion->extent.depth;
    uint64_t imageBytes = layerBytes != 0 ? layerBytes : uint64_t(rowBytes) * sourceRegion->extent.height;
    for (uint32_t i = 0; i < images; ++i) {
        NSUInteger depth = is3d ? sourceRegion->extent.depth : 1;
        NSUInteger sourceSlice = is3d ? 0 : sourceRegion->firstLayer + i;
        [encoder copyFromTexture:gpuMetalTexture(d, source.id) sourceSlice:sourceSlice sourceLevel:sourceRegion->level
            sourceOrigin:MTLOriginMake(sourceRegion->x, sourceRegion->y, is3d ? sourceRegion->z : 0)
            sourceSize:MTLSizeMake(sourceRegion->extent.width, sourceRegion->extent.height, depth)
            toBuffer:gpuMetalBuffer(d, target.id) destinationOffset:targetOffset + i * imageBytes
            destinationBytesPerRow:rowBytes destinationBytesPerImage:imageBytes];
    }
}

void gpuMetalEncodeUploadCopies(const GpuMetalDevice* d, id encoder) {
    const RawArray<GpuSharedUploadCopy>& copies = d->uploadBatch.copies;
    for (uint32_t i = 0; i < copies.count; ++i) {
        const GpuSharedUploadCopy& c = copies.data[i];
        if (c.size != 0)
            [encoder copyFromBuffer:gpuMetalBuffer(d, d->staging.open.id) sourceOffset:c.source
                toBuffer:gpuMetalBuffer(d, c.buffer) destinationOffset:c.target size:c.size];
    }
}

void gpuMetalEncodeTextureCopy(id encoder, const GpuMetalTextureCopy& copy) {
    const PrGpuTextureRegion* region = copy.region;
    uint32_t images = copy.is3d ? 1 : copy.slices;
    for (uint32_t i = 0; i < images; ++i) {
        NSUInteger depth = copy.is3d ? copy.slices : 1;
        NSUInteger slice = copy.is3d ? 0 : region->firstLayer + i;
        [encoder copyFromBuffer:copy.staging sourceOffset:copy.at + i * copy.sliceBytes
            sourceBytesPerRow:copy.rowBytes sourceBytesPerImage:copy.sliceBytes
            sourceSize:MTLSizeMake(region->extent.width, region->extent.height, depth) toTexture:copy.texture
            destinationSlice:slice destinationLevel:region->level
            destinationOrigin:MTLOriginMake(region->x, region->y, copy.is3d ? region->z : 0)];
    }
}

void gpuMetalPassChanged(GpuMetalPass* pass, PrGpuNativeStateFlags flags) {
    if (pass->native)
        gpuMetalCommandsFrom(pass->commands)->changed |= flags;
}

MTLFunctionConstantValues* gpuMetalFunctionConstants(const GpuMetalDevice* d) {
    MTLFunctionConstantValues* values = [[MTLFunctionConstantValues new] autorelease];
    bool layered = d->layered;
    [values setConstantValue:&layered type:MTLDataTypeBool atIndex:kGpuMetalLayeredConstant];
    return values;
}

void gpuMetalDeviceInstall(GpuMetalDevice* d, PrGpuDeviceLimits limits) {
    gpuSharedDeviceInit(d);
    prMutexInit(&d->doneMutex);
    prConditionInit(&d->doneSignal);
    prMutexInit(&d->mutex);
    limits = gpuSharedDeviceLimits(limits);
    limits.resources = min(limits.resources, kGpuMetalMaxResources);
    limits.samplers = min(limits.samplers, kGpuMetalMaxSamplers);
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
        .idleFn = stagingIdle,
    };

    d->removed = removed;
    d->simulateLossFn = simulateLoss;
    d->isCompleteFn = isComplete;
    d->waitFn = gpuMetalWait;
    d->waitIdleFn = gpuMetalWaitIdle;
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
    d->texturePlaneFn = texturePlane;
    d->srgbViews = true;
    d->textureRetainFn = textureRetain;
    d->textureReleaseFn = textureRelease;
    d->textureDescFn = textureDesc;
    d->textureStorageHandleFn = textureStorageHandle;
    d->textureUploadFn = textureUpload;
    d->samplerCreate = samplerCreate;
    d->shaderLibraryCreateFn = shaderLibraryCreate;
    d->pipelineRetainFn = pipelineRetain;
    d->pipelineReleaseFn = pipelineRelease;
    d->pipelineGroupSizeFn = pipelineGroupSize;
    d->swapChainCreateFn = swapChainCreate;
    d->bottomLevelSizesFn = bottomLevelSizes;
    d->topLevelSizesFn = topLevelSizes;
    d->shaderTarget = PrGpuShaderTarget_Metal;
    d->textureNativeFn = textureNative;
    d->textureAdoptFn = gpuMetalTextureAdopt;
    d->bufferNativeFn = bufferNative;
    d->bufferAdoptFn = bufferAdopt;
    d->nativeTextures = 1u << PrGpuNativeTextureKind_Metal;
    d->adoptedTextures = 1u << PrGpuNativeTextureKind_Metal | 1u << PrGpuNativeTextureKind_IoSurface;
    d->nativeBuffers = 1u << PrGpuNativeBufferKind_Metal;
    d->info.maxTextureSize = 16384;
    d->info.maxBufferSlots = kGpuMetalBufferSlots;
    d->info.maxRwBufferSlots = kGpuMetalRwBufferSlots;
    d->info.maxTextureSlots = kGpuMetalTextureSlots;
    d->info.maxRwTextureSlots = kGpuMetalRwTextureSlots;
    d->info.storageOffsetAlignment = 16;
}

void gpuMetalDeviceOpen(GpuMetalDevice* d, id<MTLDevice> device, GpuMetalDeviceFlags flags) {
    bool bindless = (flags & GpuMetalDeviceFlag_Bindless) != 0;
    PR_ASSERT(!bindless || (flags & GpuMetalDeviceFlag_Residency) != 0);
    d->device = device;
    d->bindless = bindless;
    // Without a residency set, the calls that add to it and commit it do nothing.
    if ((flags & GpuMetalDeviceFlag_Residency) != 0) {
        if (@available(macOS 15.0, iOS 18.0, tvOS 18.0, visionOS 2.0, *)) {
            MTLResidencySetDescriptor* rd = [[MTLResidencySetDescriptor new] autorelease];
            rd.initialCapacity = 256;
            d->residency = [device newResidencySetWithDescriptor:rd error:nil];
        }
    }
    // A heap has an entry for each slot, and slot zero, which is no object.
    d->resourceHeap = [device newBufferWithLength:(d->resources.count + 1) * sizeof(uint64_t)
        options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
    d->samplerHeap = [device newBufferWithLength:(d->samplers.count + 1) * sizeof(uint64_t)
        options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked];
    [d->residency addAllocation:d->resourceHeap];
    [d->residency addAllocation:d->samplerHeap];
    [d->residency commit];
    // The name's UTF-8 lives no longer than the autorelease pool, so the device keeps a copy.
    uint32_t size = prAppleNSStringToWtf8(device.name, d->adapter, uint32_t(sizeof(d->adapter) - 1));
    if (size == 0 || size >= sizeof(d->adapter))
        prMemCopy(d->adapter, "Metal", sizeof("Metal"));
    else
        d->adapter[size] = 0;
    d->info.adapter = PrStringView{d->adapter, strlen(d->adapter)};
    // A pipeline reads its target with framebuffer fetch, which reads in raster order on Apple's GPUs. The simulators'
    // shader compiler has no framebuffer fetch, and their GPUs read no arguments from buffers. An Apple GPU samples
    // ETC2 and EAC, from its second family the LDR profile of ASTC, and from its sixth the HDR profile. A GPU of the
    // Mac's own families samples BC alone, and the device says whether an Apple GPU does. Every family places the
    // channels that a texture is sampled with.
    d->info.features = PrGpuFeatureFlag_Timestamps | PrGpuFeatureFlag_TextureSwizzle | PrGpuFeatureFlag_BorderAddress |
        (bindless ? PrGpuFeatureFlag_Bindless : 0) |
        (device.supportsBCTextureCompression ? PrGpuFeatureFlag_TextureCompressionBc : 0) |
        ([device supportsFamily:MTLGPUFamilyApple1] ? PrGpuFeatureFlag_TextureCompressionEtc2 : 0) |
        ([device supportsFamily:MTLGPUFamilyApple2] ? PrGpuFeatureFlag_TextureCompressionAstc : 0) |
        ([device supportsFamily:MTLGPUFamilyApple6] ? PrGpuFeatureFlag_TextureCompressionAstcHdr : 0);
#if !TARGET_OS_SIMULATOR
    d->info.features |= PrGpuFeatureFlag_TargetReads | PrGpuFeatureFlag_OrderedTargetReads | PrGpuFeatureFlag_Indirect;
#endif
    // A device that cannot amplify vertices draws each view of a pass on its own, into its layer. The simulators of
    // UIKit's platforms other than visionOS have no layers.
#if TARGET_OS_SIMULATOR && !TARGET_OS_VISION
    d->layered = false;
#else
    d->layered = true;
#endif
    d->info.maxViews = d->layered ? kPrGpuMaxViews : 1;
    d->info.sampleCounts = 1;
    for (uint32_t count = 2; count <= 16; count *= 2) {
        if ([device supportsTextureSampleCount:count])
            d->info.sampleCounts |= count;
    }
}

void gpuMetalDeviceAddQueue(GpuMetalDevice* d, id queue) {
    d->queue = queue;
    queueAddResidency(d, d->residency);
}

void gpuMetalDeviceReset(GpuMetalDevice* d) {
    gpuSharedDeviceReset(d);
    prMutexLock(&d->mutex);
    if (gpuSharedDeviceIsReady(d))
        gpuMetalCollect(d);
    for (uint32_t i = 0; i < d->held.count; ++i)
        [d->held.data[i].object release];
    for (uint32_t i = 1; i < d->resources.nextId; ++i) {
        [d->resources[i].object release];
        gpuSharedAdoptionRelease(d->resources[i].adoption);
    }
    for (uint32_t i = 1; i < d->samplers.nextId; ++i)
        [d->samplers[i] release];
    for (uint32_t i = 1; i < d->pipelines.nextId; ++i) {
        [d->pipelines[i].state release];
        [d->pipelines[i].depthStencil release];
    }
    prMutexUnlock(&d->mutex);
    queueRemoveResidency(d, d->residency);
    d->resources.reset();
    d->samplers.reset();
    d->pipelines.reset();
    d->inFlight.reset();
    d->retired.reset();
    d->held.reset();
    d->streamBlocks.reset();
    gpuSharedStagingReset(&d->staging);
    d->doneAhead.reset();
    gpuSharedUploadBatchReset(&d->uploadBatch);
    [d->resourceHeap release];
    [d->samplerHeap release];
    [d->residency release];
    [d->queue release];
    [d->device release];
    prMutexReset(&d->mutex);
    prConditionReset(&d->doneSignal);
    prMutexReset(&d->doneMutex);
}

PrStatus gpuMetalTextureWrap(GpuMetalDevice* d, id<MTLTexture> texture, PrGpuTextureUsageFlags usage, PrGpuTexture* out) {
    id<MTLTexture> t = texture;
    *out = PrGpuTexture{};
    uint32_t slot = gpuMetalResourceAdd(d, GpuMetalSlot_Texture, t, t.gpuResourceID._impl);
    if (slot == 0)
        return PrStatus_Limit;
    bool array = t.textureType == MTLTextureType2DArray;
    d->resources[slot].texture = PrGpuTextureDesc{
        .kind = PrGpuTextureKind(array ? PrGpuTextureKind_2dArray : PrGpuTextureKind_2d),
        .format = gpuMetalFormatFromPixelFormat(t.pixelFormat),
        .usage = usage,
        .levels = uint8_t(t.mipmapLevelCount),
        .samples = uint8_t(t.sampleCount),
        .extent = {uint32_t(t.width), uint32_t(t.height), uint32_t(t.arrayLength)},
    };
    out->id = slot;
    return PrStatus_Ok;
}

PrStatus gpuMetalTextureAdopt(PrGpuDevice* device, const PrGpuNativeTexture* native, const PrGpuTextureDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out) {
    GpuMetalDevice* d = gpuMetalDeviceFrom(device);
    *out = PrGpuTexture{};
    if (native->kind == PrGpuNativeTextureKind_IoSurface)
        return adoptSurface(d, static_cast<IOSurfaceRef>(native->ioSurface), desc, release, context, out);
    id<MTLTexture> t = static_cast<id<MTLTexture>>(native->metal);
    // The description must match the texture as it was created.
    bool array = t.textureType == MTLTextureType2DArray;
    bool described = (t.textureType == MTLTextureType2D || array) &&
        desc->kind == (array ? PrGpuTextureKind_2dArray : PrGpuTextureKind_2d) &&
        desc->format == gpuMetalFormatFromPixelFormat(t.pixelFormat) && desc->levels == t.mipmapLevelCount &&
        desc->samples == t.sampleCount && desc->extent.width == t.width && desc->extent.height == t.height &&
        desc->extent.depth == (array ? t.arrayLength : 1);
    if (!described)
        return PrStatus_NotSupported;
    PrStatus status = gpuMetalTextureWrap(d, t, desc->usage, out);
    if (status != PrStatus_Ok)
        return status;
    prMutexLock(&d->mutex);
    d->resources[out->id].adoption = gpuSharedAdoptionCreate(release, context);
    prMutexUnlock(&d->mutex);
    return PrStatus_Ok;
}

} // namespace pr_impl

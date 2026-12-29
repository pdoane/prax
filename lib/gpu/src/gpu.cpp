// GPU devices: argument checks over the backend's functions, and what pr/gpu.h builds from them for every backend.

#include "pr/gpu.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float16.h"
#include "pr/gpu_backend.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

#include "gpu/src/gpu_device_work.h"
#include "gpu/src/gpu_formats.h"

namespace pr_impl {

namespace {

// The alignment of the rows of a texture's texels in a buffer that a copy reads or writes, which every API accepts.
constexpr uint32_t kRowAlignment = 256;

// The part of a `size` rectangle at `origin` that lies inside `extent`, as its origin and size, and its start within
// the rectangle. Returns false if none of it does.
bool clip(PrIVec2 origin, PrUVec2 size, PrUVec2 extent, PrUVec2* at, PrUVec2* clipped, PrUVec2* from) {
    int64_t left = origin.x > 0 ? origin.x : 0;
    int64_t top = origin.y > 0 ? origin.y : 0;
    int64_t right = int64_t(origin.x) + size.x;
    int64_t bottom = int64_t(origin.y) + size.y;
    right = right < int64_t(extent.x) ? right : int64_t(extent.x);
    bottom = bottom < int64_t(extent.y) ? bottom : int64_t(extent.y);
    if (left >= right || top >= bottom)
        return false;
    *at = PrUVec2{uint32_t(left), uint32_t(top)};
    *clipped = PrUVec2{uint32_t(right - left), uint32_t(bottom - top)};
    *from = PrUVec2{uint32_t(left - origin.x), uint32_t(top - origin.y)};
    return true;
}

// The size of a shader library's header and of each of its slots (cmake/shader_library.cmake).
constexpr uint64_t kLibraryHeaderBytes = 20;
constexpr uint64_t kLibrarySlotBytes = 16;

uint32_t readWord(const uint8_t* bytes, uint64_t at) {
    return prMemReadLeU32(bytes + at);
}

// Returns true if `size` bytes begin with the header of a shader library of the version that this file reads.
bool libraryHeaderIsValid(const uint8_t* bytes, uint64_t size) {
    constexpr uint32_t kMagic = 0x4C535250;
    constexpr uint32_t kVersion = 4;
    return size >= kLibraryHeaderBytes && readWord(bytes, 0) == kMagic && readWord(bytes, 4) == kVersion;
}

const PrGpuShaderEntry* PR_NULLABLE entryNamed(const PrGpuShaderLibrary* library, PrStringView name) {
    uint32_t count = 0;
    const PrGpuShaderEntry* entries = library->entriesFn(library, &count);
    for (uint32_t i = 0; i < count; ++i) {
        if (entries[i].name == name)
            return &entries[i];
    }
    return nullptr;
}

// A read of a texture that a command buffer records: the buffer that the texels are copied into, and where the call
// goes once they are there.
struct GpuTextureRead {
    PrGpuDevice* device;
    PrGpuBuffer buffer;
    uint32_t rowBytes;
    PrUVec2 extent;
    PrGpuFormat format;
    PrGpuReadFn read;
    void* PR_NULLABLE context;
};

void textureReadDone(void* PR_NULLABLE context, PrGpuOutcome outcome, double) {
    GpuTextureRead* r = static_cast<GpuTextureRead*>(context);
    PrPixelView texels{};
    if (outcome == PrGpuOutcome_Done && !prGpuDeviceIsLost(r->device))
        texels = PrPixelView{static_cast<const uint8_t*>(prGpuBufferMap(r->device, r->buffer)), r->rowBytes, r->extent};
    r->read(r->context, texels);
    prGpuBufferRelease(r->device, r->buffer);
    prMemoryFree(r);
}

// Records a copy of the first level of a 2D texture, from `origin` and `extent` in size, into a new readback buffer
// with rows `rowBytes` apart. The texture is in `access` before and after the copy.
PrGpuBuffer recordRead(PrGpuCommands* commands, PrGpuTexture texture, uint32_t access, PrUVec2 origin,
        PrUVec2 extent, uint32_t rowBytes) {
    PrGpuDevice* device = prGpuCommandsDevice(commands);
    PrGpuBufferDesc desc{.size = uint64_t(rowBytes) * extent.y, .memory = PrGpuMemory_Readback, .name = "texture read"};
    PrGpuBuffer buffer{};
    if (prGpuBufferCreate(device, &desc, &buffer) != PrStatus_Ok)
        return buffer;
    PrGpuSubresources first{.levels = 1, .layers = 1};
    if (access != PrGpuAccessFlag_CopyRead)
        prGpuCommandsTextureBarrier(commands, texture, first, access, PrGpuAccessFlag_CopyRead);
    PrGpuTextureRegion region = prGpuTextureRegion2d(origin, extent);
    prGpuCommandsCopyTextureToBuffer(commands, texture, &region, buffer, 0, rowBytes, 0);
    if (access != PrGpuAccessFlag_CopyRead)
        prGpuCommandsTextureBarrier(commands, texture, first, PrGpuAccessFlag_CopyRead, access);
    return buffer;
}

// Returns the status that the device's calls that make objects fail with, or Ok if the device takes work. The status is
// InvalidState while the creation runs, and Lost once the device is lost, which includes a failed creation.
PrStatus refusal(const PrGpuDevice* device) {
    switch (device->stageFn(device)) {
        case PrGpuDeviceStage_Creating:
            return PrStatus_InvalidState;
        case PrGpuDeviceStage_Failed:
            return PrStatus_Lost;
        default:
            return device->lostStatusFn(device) != PrStatus_Ok ? PrStatus_Lost : PrStatus_Ok;
    }
}

// Returns true if the device takes work: its creation succeeded and it is not lost.
bool takesWork(const PrGpuDevice* device) {
    return refusal(device) == PrStatus_Ok;
}

// Returns true if the device's creation succeeded. Only then may the backend's functions be called, whether the device
// is lost or not.
bool created(const PrGpuDevice* device) {
    return device->stageFn(device) == PrGpuDeviceStage_Ready;
}

// Returns true if `buffer` may be bound to a slot at `offset`.
bool bindsToSlot(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset) {
    PrGpuDevice* device = prGpuCommandsDevice(commands);
    if (buffer.id == 0)
        return true;
    PrGpuBufferDesc desc = prGpuBufferDesc(device, buffer);
    return offset % prGpuDeviceInfo(device).storageOffsetAlignment == 0 && offset < desc.size &&
        (desc.usage & PrGpuBufferUsageFlag_Storage) != 0;
}

// The address that stands for the calling thread, as the holder of a buffer of device work.
thread_local const char tThread = 0;

// Returns the buffer that the calling thread holds, or null. The caller holds the mutex.
GpuWorkBuffer* PR_NULLABLE heldBuffer(PrGpuDeviceWork* w) {
    for (uint32_t i = 0; i < w->buffers.count; ++i) {
        if (w->buffers.data[i].holder == &tThread)
            return &w->buffers.data[i];
    }
    return nullptr;
}

// Returns true if `commands` is a buffer of its device's device work, which only another submission submits.
bool isDeviceWork(PrGpuCommands* commands) {
    PrGpuDeviceWork* w = prGpuCommandsDevice(commands)->work;
    prMutexLock(&w->mutex);
    bool is = false;
    for (uint32_t i = 0; i < w->buffers.count && !is; ++i)
        is = w->buffers.data[i].commands == commands;
    prMutexUnlock(&w->mutex);
    return is;
}

// Submits the device work recorded so far, ahead of a submission, once no thread records into it. The mutex stays held
// while it submits, so that a submission on another thread cannot run ahead of the device work.
void submitDeviceWork(PrGpuDevice* device) {
    PrGpuDeviceWork* w = device->work;
    prMutexLock(&w->mutex);
    PR_ASSERT(heldBuffer(w) == nullptr);
    for (;;) {
        bool waits = false;
        for (uint32_t i = 0; i < w->buffers.count && !waits; ++i)
            waits = w->buffers.data[i].holder != nullptr && w->buffers.data[i].ended;
        if (!waits)
            break;
        prConditionWait(&w->released, &w->mutex);
    }
    // A buffer that holds only a block still being recorded waits for a later submission: that block began before this
    // submission, so nothing orders it ahead.
    uint32_t kept = 0;
    for (uint32_t i = 0; i < w->buffers.count; ++i) {
        GpuWorkBuffer buffer = w->buffers.data[i];
        if (buffer.holder != nullptr)
            w->buffers.data[kept++] = buffer;
        else
            buffer.commands->submitFn(buffer.commands);
    }
    w->buffers.count = kept;
    prMutexUnlock(&w->mutex);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Devices

PrGpuNativeDevice prGpuDeviceNative(const PrGpuDevice* device) {
    if (!created(device) || device->nativeFn == nullptr)
        return PrGpuNativeDevice{};
    return device->nativeFn(device);
}

bool prGpuDeviceHasNativeTarget(const PrGpuDevice* device, PrGpuNativeTargetKind kind) {
    return kind < PrGpuNativeTargetKind_Count && created(device) && (device->nativeTargetsFn(device) & (1u << kind)) != 0;
}

bool prGpuDeviceHasNativeTexture(const PrGpuDevice* device, PrGpuNativeTextureKind kind) {
    return kind < PrGpuNativeTextureKind_Count && created(device) && (device->nativeTexturesFn(device) & (1u << kind)) != 0;
}

bool prGpuDeviceAdoptsTexture(const PrGpuDevice* device, PrGpuNativeTextureKind kind) {
    return kind < PrGpuNativeTextureKind_Count && created(device) && (device->adoptedTexturesFn(device) & (1u << kind)) != 0;
}

bool prGpuDeviceHasNativeBuffer(const PrGpuDevice* device, PrGpuNativeBufferKind kind) {
    return kind < PrGpuNativeBufferKind_Count && created(device) && (device->nativeBuffersFn(device) & (1u << kind)) != 0;
}

PrGpuDeviceLimits prGpuDeviceLimitsDefault(void) {
    return PrGpuDeviceLimits{.resources = 65536, .samplers = 2048, .pipelines = 4096};
}

PrGpuDeviceOptions prGpuDeviceOptionsDefault(void) {
    return PrGpuDeviceOptions{.limits = prGpuDeviceLimitsDefault()};
}

void prGpuDeviceDestroy(PrGpuDevice* PR_NULLABLE device) {
    if (device == nullptr)
        return;
    PrGpuDeviceWork* w = device->work;
    for (uint32_t i = 0; i < w->buffers.count; ++i) {
        PR_ASSERT(w->buffers.data[i].holder == nullptr);
        w->buffers.data[i].commands->cancelFn(w->buffers.data[i].commands);
    }
    w->buffers.count = 0;
    if (created(device))
        device->waitIdleFn(device);
    device->destroyFn(device);
}

bool prGpuDeviceIsReady(const PrGpuDevice* device) {
    return device->stageFn(device) != PrGpuDeviceStage_Creating;
}

PrStatus prGpuDeviceLostStatus(const PrGpuDevice* device) {
    return device->lostStatusFn(device);
}

PrGpuDeviceInfo prGpuDeviceInfo(const PrGpuDevice* device) {
    PrGpuDeviceInfo info = device->infoFn(device);
    if (device->pipelineStateFn == nullptr || device->pipelineWaitFn != nullptr)
        info.features |= PrGpuFeatureFlag_PipelineWait;
    return info;
}

bool prGpuDeviceIsLost(const PrGpuDevice* device) {
    return device->lostStatusFn(device) != PrStatus_Ok;
}

void prGpuDeviceSimulateLoss(PrGpuDevice* device) {
    if (created(device))
        device->simulateLossFn(device);
}

bool prGpuDeviceIsComplete(const PrGpuDevice* device, PrGpuFence fence) {
    return fence == 0 || !created(device) || device->isCompleteFn(device, fence);
}

void prGpuDeviceWait(PrGpuDevice* device, PrGpuFence fence) {
    if (fence != 0 && created(device))
        device->waitFn(device, fence);
}

void prGpuDeviceWaitIdle(PrGpuDevice* device) {
    if (created(device))
        device->waitIdleFn(device);
}

uint32_t prGpuDeviceValidationErrors(PrGpuDevice* device) {
    return created(device) ? device->validationErrorsFn(device) : 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Formats

PrGpuFormatBlock prGpuFormatBlock(PrGpuFormat format) {
    PR_ASSERT(format != PrGpuFormat_None && format < PrGpuFormat_Count);
    return kGpuFormats[format].block;
}

PrGpuFormatFamily prGpuFormatFamily(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return kGpuFormats[format].family;
}

bool prGpuFormatIsCompressed(PrGpuFormat format) {
    PrGpuFormatFamily family = prGpuFormatFamily(format);
    return family != PrGpuFormatFamily_Plain && family != PrGpuFormatFamily_Planar;
}

uint32_t prGpuFormatPlaneCount(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    const PrGpuFormat* planes = kGpuFormats[format].planes;
    if (planes[0] == PrGpuFormat_None)
        return 1;
    return planes[2] != PrGpuFormat_None ? 3 : 2;
}

PrGpuFormat prGpuFormatPlane(PrGpuFormat format, uint32_t plane) {
    PR_ASSERT(plane < prGpuFormatPlaneCount(format));
    return kGpuFormats[format].planes[0] != PrGpuFormat_None ? kGpuFormats[format].planes[plane] : format;
}

PrUVec2 prGpuFormatPlaneShift(PrGpuFormat format, uint32_t plane) {
    PR_ASSERT(plane < prGpuFormatPlaneCount(format));
    // Every planar format is 4:2:0, whose chroma plane is half its luma plane on each axis.
    return plane == 0 ? PrUVec2{0, 0} : PrUVec2{1, 1};
}

PrGpuFeatureFlags prGpuFormatFamilyFeature(PrGpuFormatFamily family) {
    constexpr PrGpuFeatureFlags kFeatures[PrGpuFormatFamily_Count] = {
        0, PrGpuFeatureFlag_TextureCompressionBc, PrGpuFeatureFlag_TextureCompressionEtc2,
        PrGpuFeatureFlag_TextureCompressionAstc, PrGpuFeatureFlag_TextureCompressionAstcHdr, 0,
    };
    return kFeatures[family];
}

PrGpuFormat prGpuFormatSrgb(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return kGpuFormats[format].srgb != PrGpuFormat_None ? kGpuFormats[format].srgb : format;
}

PrGpuFormat prGpuFormatPlain(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return kGpuFormats[format].plain != PrGpuFormat_None ? kGpuFormats[format].plain : format;
}

bool prGpuFormatIsSrgb(PrGpuFormat format) {
    return prGpuFormatPlain(format) != format;
}

PrGpuFormat prGpuFormatAstc(PrUVec2 block) {
    for (const GpuFormatInfo& info : kGpuFormats) {
        if (info.family == PrGpuFormatFamily_Astc && info.plain == PrGpuFormat_None && info.block.width == block.x &&
                info.block.height == block.y)
            return info.format;
    }
    return PrGpuFormat_None;
}

uint32_t prGpuFormatRowBytes(PrGpuFormat format, uint32_t width) {
    PrGpuFormatBlock block = prGpuFormatBlock(format);
    return (width + block.width - 1) / block.width * block.bytes;
}

uint32_t prGpuFormatRows(PrGpuFormat format, uint32_t height) {
    PrGpuFormatBlock block = prGpuFormatBlock(format);
    return (height + block.height - 1) / block.height;
}

uint64_t prGpuFormatLevelBytes(PrGpuFormat format, PrUVec2 extent) {
    return uint64_t(prGpuFormatRowBytes(format, extent.x)) * prGpuFormatRows(format, extent.y);
}

PrGpuSwizzle prGpuFormatSwizzle(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return kGpuFormats[format].swizzle;
}

PrGpuFormat prGpuFormatStored(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return kGpuFormats[format].stored != PrGpuFormat_None ? kGpuFormats[format].stored : format;
}

PrGpuFormat prGpuFormatSwizzled(PrGpuFormat stored, PrGpuSwizzle swizzle) {
    if (swizzle == PrGpuSwizzle_None)
        return stored;
    for (const GpuFormatInfo& info : kGpuFormats) {
        if (info.stored == stored && info.swizzle == swizzle && stored != PrGpuFormat_None)
            return info.format;
    }
    return PrGpuFormat_None;
}

bool prGpuFormatIsDepthStencil(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return (kGpuFormats[format].flags & kGpuFormatDepthStencil) != 0;
}

bool prGpuFormatFilters(PrGpuFormat format) {
    PR_ASSERT(format < PrGpuFormat_Count);
    return (kGpuFormats[format].flags & kGpuFormatFilters) != 0;
}

PrGpuFormat prGpuFormatFromPixelFormat(PrPixelFormat format) {
    switch (format) {
        case PrPixelFormat_Rgba8:
            return PrGpuFormat_Rgba8;
        case PrPixelFormat_Bgra8:
            return PrGpuFormat_Bgra8;
        case PrPixelFormat_Rgb10A2:
            return PrGpuFormat_Rgb10A2;
        case PrPixelFormat_RgbaF16:
            return PrGpuFormat_Rgba16F;
        case PrPixelFormat_RgbaF32:
            return PrGpuFormat_Rgba32F;
        case PrPixelFormat_R8:
            return PrGpuFormat_R8;
        case PrPixelFormat_RF32:
            return PrGpuFormat_R32F;
        default:
            return PrGpuFormat_None;
    }
}

bool prGpuFormatToPixelFormat(PrGpuFormat format, PrPixelFormat* out) {
    switch (prGpuFormatStored(format)) {
        case PrGpuFormat_Rgba8:
        case PrGpuFormat_Rgba8Srgb:
            *out = PrPixelFormat_Rgba8;
            return true;
        case PrGpuFormat_Bgra8:
        case PrGpuFormat_Bgra8Srgb:
            *out = PrPixelFormat_Bgra8;
            return true;
        case PrGpuFormat_Rgb10A2:
            *out = PrPixelFormat_Rgb10A2;
            return true;
        case PrGpuFormat_Rgba16F:
            *out = PrPixelFormat_RgbaF16;
            return true;
        case PrGpuFormat_Rgba32F:
            *out = PrPixelFormat_RgbaF32;
            return true;
        case PrGpuFormat_R8:
            *out = PrPixelFormat_R8;
            return true;
        case PrGpuFormat_R32F:
            *out = PrPixelFormat_RF32;
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Buffers

PrStatus prGpuBufferCreate(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* out) {
    *out = PrGpuBuffer{};
    PR_ASSERT(desc->size != 0);
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    return device->bufferCreateFn(device, desc, out);
}

void prGpuBufferRetain(PrGpuDevice* device, PrGpuBuffer buffer) {
    if (buffer.id != 0)
        device->bufferRetainFn(device, buffer);
}

void prGpuBufferRelease(PrGpuDevice* device, PrGpuBuffer buffer) {
    if (buffer.id != 0)
        device->bufferReleaseFn(device, buffer);
}

PrStatus prGpuBufferEnsure(PrGpuDevice* device, const PrGpuBufferDesc* desc, PrGpuBuffer* buffer) {
    if (buffer->id != 0) {
        PrGpuBufferDesc held = device->bufferDescFn(device, *buffer);
        if (held.size == desc->size && held.usage == desc->usage && held.memory == desc->memory)
            return PrStatus_Ok;
        device->bufferReleaseFn(device, *buffer);
    }
    return prGpuBufferCreate(device, desc, buffer);
}

PrGpuBufferDesc prGpuBufferDesc(const PrGpuDevice* device, PrGpuBuffer buffer) {
    PR_ASSERT(buffer.id != 0);
    return device->bufferDescFn(device, buffer);
}

bool prGpuBufferNative(PrGpuDevice* device, PrGpuBuffer buffer, PrGpuNativeBufferKind kind, PrGpuNativeBuffer* out) {
    PR_ASSERT(prGpuDeviceHasNativeBuffer(device, kind));
    PR_ASSERT(buffer.id != 0);
    *out = PrGpuNativeBuffer{.kind = kind};
    return device->bufferNativeFn(device, buffer, kind, out);
}

PrStatus prGpuBufferAdopt(PrGpuDevice* device, const PrGpuNativeBuffer* native, const PrGpuBufferDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuBuffer* out) {
    *out = PrGpuBuffer{};
    PR_ASSERT(prGpuDeviceHasNativeBuffer(device, native->kind));
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    return device->bufferAdoptFn(device, native, desc, release, context, out);
}

uint32_t prGpuBufferStorageHandle(const PrGpuDevice* device, PrGpuBuffer buffer) {
    PR_ASSERT(buffer.id != 0);
    PR_ASSERT(device->bufferDescFn(device, buffer).usage & PrGpuBufferUsageFlag_Storage);
    PR_ASSERT(device->bufferDescFn(device, buffer).memory == PrGpuMemory_Device);
    return device->bufferStorageHandleFn(device, buffer);
}

void* prGpuBufferMap(const PrGpuDevice* device, PrGpuBuffer buffer) {
    PR_ASSERT(buffer.id != 0);
    PR_ASSERT(device->bufferDescFn(device, buffer).memory != PrGpuMemory_Device);
    return device->bufferMapFn(device, buffer);
}

// ---------------------------------------------------------------------------------------------------------------------
// Textures

PrGpuTextureDesc prGpuTextureDesc2d(PrGpuFormat format, PrUVec2 extent, PrGpuTextureUsageFlags usage) {
    return PrGpuTextureDesc{
        .format = format,
        .usage = usage,
        .levels = 1,
        .samples = 1,
        .extent = {extent.x, extent.y, 1},
    };
}

bool prGpuTextureDescMatches(const PrGpuTextureDesc* a, const PrGpuTextureDesc* b) {
    return a->kind == b->kind && a->format == b->format && a->usage == b->usage && a->levels == b->levels &&
        a->samples == b->samples && a->extent.width == b->extent.width && a->extent.height == b->extent.height &&
        a->extent.depth == b->extent.depth;
}

PrStatus prGpuTextureEnsure(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* texture) {
    if (texture->id != 0 && refusal(device) == PrStatus_Ok) {
        PrGpuTextureDesc held = device->textureDescFn(device, *texture);
        if (prGpuTextureDescMatches(&held, desc))
            return PrStatus_Ok;
    }
    prGpuTextureRelease(device, *texture);
    return prGpuTextureCreate(device, desc, texture);
}

uint8_t prGpuMipLevels(PrUVec2 extent) {
    uint32_t side = extent.x > extent.y ? extent.x : extent.y;
    uint8_t levels = 1;
    while (side > 1) {
        side >>= 1;
        ++levels;
    }
    return levels;
}

bool prGpuTextureRecordMake(const PrGpuTextureDesc* desc, PrGpuTextureLayout layout, PrGpuTextureRecord* out) {
    *out = PrGpuTextureRecord{};
    const PrGpuExtent& extent = desc->extent;
    if (desc->samples != 1 || layout >= PrGpuTextureLayout_Count || desc->format == PrGpuFormat_None ||
            desc->format >= PrGpuFormat_Count || desc->kind > PrGpuTextureKind_3d || extent.width == 0 ||
            extent.height == 0 || extent.depth == 0 || extent.width > kPrGpuTextureRecordMaxSide ||
            extent.height > kPrGpuTextureRecordMaxSide || extent.depth > kPrGpuTextureRecordMaxDepth ||
            desc->levels == 0 || desc->levels > kPrGpuTextureRecordMaxLevels)
        return false;
    out->words[0] = uint32_t(layout) | uint32_t(desc->kind) << 8 | uint32_t(desc->format) << 12 | (extent.depth - 1) << 20;
    out->words[1] = (extent.width - 1) | (extent.height - 1) << 14 | uint32_t(desc->levels - 1) << 28;
    return true;
}

bool prGpuTextureRecordRead(PrGpuTextureRecord record, PrGpuTextureDesc* desc, PrGpuTextureLayout* layout) {
    *desc = PrGpuTextureDesc{};
    *layout = PrGpuTextureLayout_DeviceOptimal;
    uint32_t storedLayout = record.words[0] & 0xFF;
    uint32_t kind = record.words[0] >> 8 & 0xF;
    uint32_t format = record.words[0] >> 12 & 0xFF;
    if (storedLayout >= PrGpuTextureLayout_Count || kind > PrGpuTextureKind_3d || format == PrGpuFormat_None ||
            format >= PrGpuFormat_Count || (record.words[0] >> 31) != 0)
        return false;
    *layout = PrGpuTextureLayout(storedLayout);
    *desc = PrGpuTextureDesc{
        .kind = PrGpuTextureKind(kind),
        .format = PrGpuFormat(format),
        .usage = PrGpuTextureUsageFlag_Sampled,
        .levels = uint8_t((record.words[1] >> 28) + 1),
        .samples = 1,
        .extent = {
            (record.words[1] & 0x3FFF) + 1, (record.words[1] >> 14 & 0x3FFF) + 1, (record.words[0] >> 20 & 0x7FF) + 1,
        },
    };
    return true;
}

uint64_t prGpuTextureRecordBytes(PrGpuTextureRecord record) {
    PrGpuTextureDesc desc;
    PrGpuTextureLayout layout;
    if (!prGpuTextureRecordRead(record, &desc, &layout) || layout == PrGpuTextureLayout_DeviceOptimal)
        return 0;
    bool volume = desc.kind == PrGpuTextureKind_3d;
    uint64_t bytes = 0;
    for (uint32_t level = 0; level < desc.levels; ++level) {
        uint32_t width = desc.extent.width >> level != 0 ? desc.extent.width >> level : 1;
        uint32_t height = desc.extent.height >> level != 0 ? desc.extent.height >> level : 1;
        uint32_t depth = desc.extent.depth;
        if (volume)
            depth = depth >> level != 0 ? depth >> level : 1;
        uint64_t row = prGpuFormatRowBytes(desc.format, width);
        if (layout == PrGpuTextureLayout_LinearPitch256)
            row = alignUp(row, uint64_t(kRowAlignment));
        bytes += row * prGpuFormatRows(desc.format, height) * depth;
    }
    return bytes;
}

bool prGpuDeviceSupportsFormat(const PrGpuDevice* device, PrGpuFormat format, PrGpuTextureUsageFlags usage) {
    if (format == PrGpuFormat_None || format >= PrGpuFormat_Count || !created(device))
        return false;
    // A planar texture is only sampled.
    if (prGpuFormatFamily(format) == PrGpuFormatFamily_Planar && usage != PrGpuTextureUsageFlag_Sampled)
        return false;
    // A swizzled format is its stored format, sampled, on a device that places the channels.
    if (prGpuFormatSwizzle(format) != PrGpuSwizzle_None) {
        if ((device->infoFn(device).features & PrGpuFeatureFlag_TextureSwizzle) == 0 ||
                (usage & ~PrGpuTextureUsageFlag_Sampled) != 0)
            return false;
        format = prGpuFormatStored(format);
    }
    if ((usage & PrGpuTextureUsageFlag_SrgbViews) != 0) {
        usage &= PrGpuTextureUsageFlags(~PrGpuTextureUsageFlag_SrgbViews);
        PrGpuFormat other = prGpuFormatIsSrgb(format) ? prGpuFormatPlain(format) : prGpuFormatSrgb(format);
        if (!device->srgbViews || other == format || !device->supportsFormatFn(device, other, usage))
            return false;
    }
    return device->supportsFormatFn(device, format, usage);
}

PrStatus prGpuTextureCreate(PrGpuDevice* device, const PrGpuTextureDesc* desc, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PR_ASSERT(desc->format != PrGpuFormat_None && desc->format < PrGpuFormat_Count);
    PR_ASSERT(desc->levels >= 1 && desc->samples >= 1);
    PR_ASSERT(desc->extent.width != 0 && desc->extent.height != 0 && desc->extent.depth != 0);
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    // A texture of a planar format is a 2D picture, sampled through views of its planes, on a device that holds them.
    if (prGpuFormatFamily(desc->format) == PrGpuFormatFamily_Planar &&
            (desc->kind != PrGpuTextureKind_2d || desc->levels != 1 || desc->samples != 1 ||
                !prGpuDeviceSupportsFormat(device, desc->format, desc->usage)))
        return PrStatus_NotSupported;
    if (desc->kind != PrGpuTextureKind_3d && (desc->extent.width > device->infoFn(device).maxTextureSize ||
            desc->extent.height > device->infoFn(device).maxTextureSize))
        return PrStatus_Limit;
    // Direct3D and WebGPU take only whole blocks in the first level, so no device takes less.
    PrGpuFormatBlock block = kGpuFormats[desc->format].block;
    if (desc->extent.width % block.width != 0 || desc->extent.height % block.height != 0)
        return PrStatus_NotSupported;
    // A backend places the channels of a swizzled format only if the device supports the format. The same holds for a
    // view of a texture through its other sRGB form.
    bool checked = prGpuFormatSwizzle(desc->format) != PrGpuSwizzle_None ||
        (desc->usage & PrGpuTextureUsageFlag_SrgbViews) != 0;
    if (checked && !prGpuDeviceSupportsFormat(device, desc->format, desc->usage))
        return PrStatus_NotSupported;
    return device->textureCreateFn(device, desc, out);
}

PrStatus prGpuTextureCreateView(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureViewDesc* desc,
        PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PR_ASSERT(texture.id != 0);
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    PrGpuTextureViewDesc view = *desc;
    PrGpuTextureDesc of = device->textureDescFn(device, texture);
    PR_ASSERT(prGpuFormatFamily(of.format) != PrGpuFormatFamily_Planar);
    if (view.format == PrGpuFormat_None)
        view.format = of.format;
    PrGpuSwizzle swizzle = prGpuFormatSwizzle(view.format);
    PR_ASSERT(view.format == of.format || ((of.usage & PrGpuTextureUsageFlag_SrgbViews) != 0 &&
        (view.format == prGpuFormatSrgb(of.format) || view.format == prGpuFormatPlain(of.format))) ||
        (swizzle != PrGpuSwizzle_None && prGpuFormatSwizzle(of.format) == PrGpuSwizzle_None &&
            view.format == prGpuFormatSwizzled(of.format, swizzle)));
    if (swizzle != PrGpuSwizzle_None && !prGpuDeviceSupportsFormat(device, view.format, PrGpuTextureUsageFlag_Sampled))
        return PrStatus_NotSupported;
    return device->textureCreateViewFn(device, texture, &view, out);
}

void prGpuTextureRetain(PrGpuDevice* device, PrGpuTexture texture) {
    if (texture.id != 0)
        device->textureRetainFn(device, texture);
}

void prGpuTextureRelease(PrGpuDevice* device, PrGpuTexture texture) {
    if (texture.id != 0)
        device->textureReleaseFn(device, texture);
}

PrGpuTextureDesc prGpuTextureDesc(const PrGpuDevice* device, PrGpuTexture texture) {
    PR_ASSERT(texture.id != 0);
    return device->textureDescFn(device, texture);
}

PrUVec2 prGpuTextureExtent(const PrGpuDevice* device, PrGpuTexture texture) {
    PrGpuTextureDesc desc = prGpuTextureDesc(device, texture);
    return PrUVec2{desc.extent.width, desc.extent.height};
}

PrGpuTexture prGpuTexturePlane(const PrGpuDevice* device, PrGpuTexture texture, uint32_t plane) {
    PR_ASSERT(texture.id != 0 && device->texturePlaneFn != nullptr);
    PR_ASSERT(plane < prGpuFormatPlaneCount(prGpuTextureDesc(device, texture).format));
    return device->texturePlaneFn(device, texture, plane);
}

uint32_t prGpuTextureStorageHandle(const PrGpuDevice* device, PrGpuTexture texture) {
    PR_ASSERT(texture.id != 0);
    PR_ASSERT(device->textureDescFn(device, texture).usage & PrGpuTextureUsageFlag_Storage);
    return device->textureStorageHandleFn(device, texture);
}

PrStatus prGpuTextureSetPixels(PrGpuDevice* device, PrGpuFormat format, PrPixelView pixels, PrGpuTexture* texture) {
    PR_ASSERT(pixels.extent.x != 0 && pixels.extent.y != 0);
    if (texture->id != 0) {
        PrGpuTextureDesc held = prGpuTextureDesc(device, *texture);
        if (held.format == format && held.extent.width == pixels.extent.x && held.extent.height == pixels.extent.y) {
            prGpuTextureWrite(device, *texture, PrIVec2{0, 0}, pixels);
            return PrStatus_Ok;
        }
    }
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, pixels.extent, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture made{};
    PrStatus status = prGpuTextureCreate(device, &desc, &made);
    if (status != PrStatus_Ok)
        return status;
    prGpuTextureWrite(device, made, PrIVec2{0, 0}, pixels);
    if (texture->id != 0)
        prGpuTextureRelease(device, *texture);
    *texture = made;
    return PrStatus_Ok;
}

bool prGpuTextureNative(PrGpuDevice* device, PrGpuTexture texture, PrGpuNativeTextureKind kind, PrGpuNativeTexture* out) {
    PR_ASSERT(prGpuDeviceHasNativeTexture(device, kind));
    PR_ASSERT(texture.id != 0);
    *out = PrGpuNativeTexture{.kind = kind};
    return device->textureNativeFn(device, texture, kind, out);
}

PrStatus prGpuTextureAdopt(PrGpuDevice* device, const PrGpuNativeTexture* native, const PrGpuTextureDesc* desc,
        PrGpuReleaseFn PR_NULLABLE release, void* PR_NULLABLE context, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PR_ASSERT(prGpuDeviceAdoptsTexture(device, native->kind));
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    return device->textureAdoptFn(device, native, desc, release, context, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Samplers

PrGpuSamplerDesc prGpuSamplerDescDefault(PrGpuFilter filter, PrGpuAddress address) {
    return PrGpuSamplerDesc{
        .magnify = filter,
        .minify = filter,
        .mip = filter,
        .address = {address, address, address},
        .maxAnisotropy = 1,
        .maxLod = 1000,
    };
}

PrStatus prGpuSamplerIntern(PrGpuDevice* device, const PrGpuSamplerDesc* desc, PrGpuSampler* out) {
    *out = PrGpuSampler{};
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    bool border = desc->address[0] == PrGpuAddress_Border || desc->address[1] == PrGpuAddress_Border ||
        desc->address[2] == PrGpuAddress_Border;
    if (border && (device->infoFn(device).features & PrGpuFeatureFlag_BorderAddress) == 0)
        return PrStatus_NotSupported;
    return device->samplerInternFn(device, desc, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Uploads

void prGpuBufferUpload(PrGpuDevice* device, PrGpuBuffer buffer, uint64_t offset, const void* data, uint64_t size) {
    PR_ASSERT(buffer.id != 0);
    PR_ASSERT(offset + size <= device->bufferDescFn(device, buffer).size);
    if (size != 0 && takesWork(device))
        device->bufferUploadFn(device, buffer, offset, data, size);
}

PrGpuTextureRegion prGpuTextureRegion2d(PrUVec2 origin, PrUVec2 extent) {
    return PrGpuTextureRegion{.x = origin.x, .y = origin.y, .extent = {extent.x, extent.y, 1}};
}

void prGpuTextureUpload(PrGpuDevice* device, PrGpuTexture texture, const PrGpuTextureRegion* region,
        const void* data, uint32_t rowBytes, uint32_t layerBytes) {
    PR_ASSERT(texture.id != 0);
    if (region->extent.width == 0 || region->extent.height == 0 || region->extent.depth == 0)
        return;
    if (!takesWork(device))
        return;
    // A region of a planar texture is in its plane's texels, in the plane's format.
    PrGpuFormat format = prGpuTextureDesc(device, texture).format;
    PR_ASSERT(region->plane < prGpuFormatPlaneCount(format));
    PrGpuFormatBlock block = kGpuFormats[prGpuFormatPlane(format, region->plane)].block;
    uint32_t rows = (region->extent.height + block.height - 1) / block.height;
    PR_ASSERT(rowBytes >= (region->extent.width + block.width - 1) / block.width * block.bytes);
    PR_ASSERT(layerBytes % rowBytes == 0);
    if (layerBytes == 0)
        layerBytes = rowBytes * rows;
    device->textureUploadFn(device, texture, region, data, rowBytes, layerBytes);
}

void prGpuTextureWrite(PrGpuDevice* device, PrGpuTexture texture, PrIVec2 origin, PrPixelView texels) {
    PrGpuTextureDesc desc = prGpuTextureDesc(device, texture);
    PrUVec2 at{};
    PrUVec2 size{};
    PrUVec2 from{};
    if (!clip(origin, texels.extent, PrUVec2{desc.extent.width, desc.extent.height}, &at, &size, &from))
        return;
    uint32_t bytes = kGpuFormats[desc.format].block.bytes;
    PrGpuTextureRegion region = prGpuTextureRegion2d(at, size);
    const uint8_t* first = texels.data + from.y * texels.stride + size_t(from.x) * bytes;
    prGpuTextureUpload(device, texture, &region, first, uint32_t(texels.stride), uint32_t(texels.stride * size.y));
}

// ---------------------------------------------------------------------------------------------------------------------
// Shaders and pipelines

PrStatus prGpuShaderLibraryCreate(PrGpuDevice* device, const void* bytes, uint64_t size,
        PrGpuShaderLibrary* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const uint8_t* b = static_cast<const uint8_t*>(bytes);
    if (!libraryHeaderIsValid(b, size))
        return PrStatus_InvalidData;
    uint32_t entryCount = readWord(b, 8);
    uint32_t targetCount = readWord(b, 12);
    uint32_t slotCount = readWord(b, 16);
    uint64_t targetsAt = kLibraryHeaderBytes + uint64_t(entryCount) * 24 + uint64_t(slotCount) * kLibrarySlotBytes;
    uint64_t targetSize = 4 + uint64_t(entryCount) * 8;
    if (targetsAt + targetSize * targetCount > size)
        return PrStatus_InvalidData;
    uint64_t codesAt = 0;
    for (uint32_t t = 0; t < targetCount && codesAt == 0; ++t) {
        if (readWord(b, targetsAt + targetSize * t) == device->shaderTargetFn(device))
            codesAt = targetsAt + targetSize * t + 4;
    }
    if (codesAt == 0)
        return PrStatus_NotSupported;
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    PrGpuShaderEntry* entries = allocArray<PrGpuShaderEntry>(entryCount);
    for (uint32_t i = 0; i < entryCount; ++i) {
        uint64_t at = kLibraryHeaderBytes + uint64_t(i) * 24;
        uint64_t nameAt = readWord(b, at);
        uint64_t nameSize = readWord(b, at + 4);
        uint64_t codeAt = readWord(b, codesAt + uint64_t(i) * 8);
        uint64_t codeSize = readWord(b, codesAt + uint64_t(i) * 8 + 4);
        uint32_t stage = readWord(b, at + 8);
        if (nameAt + nameSize > size || codeAt + codeSize > size || stage >= PrGpuShaderStage_Count) {
            prMemoryFree(entries);
            return PrStatus_InvalidData;
        }
        entries[i] = PrGpuShaderEntry{
            .name = {reinterpret_cast<const char*>(b + nameAt), size_t(nameSize)},
            .stage = PrGpuShaderStage(stage),
            .groupSize = {readWord(b, at + 12), readWord(b, at + 16), readWord(b, at + 20)},
            .code = b + codeAt,
            .codeSize = codeSize,
        };
    }
    PrGpuShaderLibrary* library = nullptr;
    PrStatus status = device->shaderLibraryCreateFn(device, entries, entryCount, &library);
    if (status != PrStatus_Ok) {
        prMemoryFree(entries);
        return status;
    }
    *out = library;
    return PrStatus_Ok;
}

void prGpuShaderLibraryDestroy(PrGpuShaderLibrary* PR_NULLABLE library) {
    if (library == nullptr)
        return;
    library->destroyFn(library);
}

uint32_t prGpuShaderLibrarySlots(PrByteView library, PrGpuShaderSlot* PR_NULLABLE out, uint32_t capacity) {
    const uint8_t* b = library.data;
    uint64_t size = library.size;
    if (b == nullptr || !libraryHeaderIsValid(b, size))
        return 0;
    uint32_t entryCount = readWord(b, 8);
    uint32_t slotCount = readWord(b, 16);
    uint64_t slotsAt = kLibraryHeaderBytes + uint64_t(entryCount) * 24;
    if (slotsAt + uint64_t(slotCount) * kLibrarySlotBytes > size)
        return 0;
    for (uint32_t i = 0; i < slotCount; ++i) {
        uint64_t at = slotsAt + uint64_t(i) * kLibrarySlotBytes;
        uint64_t nameAt = readWord(b, at);
        uint64_t nameSize = readWord(b, at + 4);
        uint32_t kind = readWord(b, at + 8);
        if (nameAt + nameSize > size || kind >= PrGpuSlotKind_Count)
            return 0;
        if (i < capacity) {
            out[i] = PrGpuShaderSlot{
                .name = {reinterpret_cast<const char*>(b + nameAt), size_t(nameSize)},
                .kind = PrGpuSlotKind(kind),
                .slot = readWord(b, at + 12),
            };
        }
    }
    return slotCount;
}

PrGpuBlend prGpuBlendPremultiplied(void) {
    return PrGpuBlend{
        .enabled = true,
        .colorSource = PrGpuBlendFactor_One,
        .colorTarget = PrGpuBlendFactor_OneMinusSourceAlpha,
        .colorOp = PrGpuBlendOp_Add,
        .alphaSource = PrGpuBlendFactor_One,
        .alphaTarget = PrGpuBlendFactor_OneMinusSourceAlpha,
        .alphaOp = PrGpuBlendOp_Add,
        .write = PrGpuColorWriteFlag_All,
    };
}

PrGpuBlend prGpuBlendAdditive(void) {
    PrGpuBlend blend = prGpuBlendPremultiplied();
    blend.colorTarget = PrGpuBlendFactor_One;
    blend.alphaTarget = PrGpuBlendFactor_One;
    return blend;
}

uint32_t prGpuVertexFormatSize(PrGpuVertexFormat format) {
    PR_ASSERT(format != PrGpuVertexFormat_None && format < PrGpuVertexFormat_Count);
    constexpr uint8_t kSizes[PrGpuVertexFormat_Count] = {
        0, 4, 8, 12, 16, 4, 8, 4, 8, 12, 16, 4, 8, 12, 16, 4, 4, 4, 4, 8, 4, 8,
    };
    return kSizes[format];
}

PrGpuGraphicsPipelineDesc prGpuGraphicsPipelineDescDefault(const PrGpuShaderLibrary* library) {
    PrGpuGraphicsPipelineDesc desc{};
    desc.library = library;
    desc.depthCompare = PrGpuCompare_Always;
    desc.stencilReadMask = 0xff;
    desc.stencilWriteMask = 0xff;
    desc.stencilFront.compare = PrGpuCompare_Always;
    desc.stencilBack.compare = PrGpuCompare_Always;
    desc.formats.samples = 1;
    desc.formats.viewCount = 1;
    for (PrGpuBlend& blend : desc.blend)
        blend.write = PrGpuColorWriteFlag_All;
    return desc;
}

PrStatus prGpuPipelineCreateGraphics(PrGpuDevice* device, const PrGpuGraphicsPipelineDesc* desc, PrGpuPipeline* out) {
    *out = PrGpuPipeline{};
    PR_ASSERT(desc->formats.colorCount <= kPrGpuMaxColorAttachments && desc->formats.samples >= 1);
    PR_ASSERT(desc->formats.viewCount >= 1);
    PR_ASSERT(desc->specialization.count <= kPrGpuMaxSpecializationWords);
    const PrGpuShaderEntry* vertex = entryNamed(desc->library, desc->vertex);
    const PrGpuShaderEntry* fragment = desc->fragment.size != 0 ? entryNamed(desc->library, desc->fragment) : nullptr;
    if (vertex == nullptr || (desc->fragment.size != 0 && fragment == nullptr))
        return PrStatus_NotFound;
    if (vertex->stage != PrGpuShaderStage_Vertex ||
            (fragment != nullptr && fragment->stage != PrGpuShaderStage_Fragment))
        return PrStatus_WrongType;
    if (desc->readsTarget && (device->infoFn(device).features & PrGpuFeatureFlag_TargetReads) == 0)
        return PrStatus_NotSupported;
    const PrGpuVertexLayout& layout = desc->vertexLayout;
    PR_ASSERT(layout.bufferCount <= kPrGpuMaxVertexBuffers && layout.attributeCount <= kPrGpuMaxVertexAttributes);
    for (uint32_t i = 0; i < layout.attributeCount; ++i) {
        const PrGpuVertexAttribute& a = layout.attributes[i];
        PR_ASSERT(a.format != PrGpuVertexFormat_None && a.format < PrGpuVertexFormat_Count);
        PR_ASSERT(a.buffer < layout.bufferCount && a.offset % 4 == 0);
        PR_ASSERT(a.offset + prGpuVertexFormatSize(a.format) <= layout.buffers[a.buffer].stride);
        (void)a;
    }
    if (desc->formats.viewCount > device->infoFn(device).maxViews)
        return PrStatus_NotSupported;
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    PrStatus created = device->graphicsPipelineCreateFn(device, desc, vertex, fragment, out);
    if (created == PrStatus_Ok && device->pipelineCreated != nullptr)
        device->pipelineCreated(device->pipelineCreatedContext, desc);
    return created;
}

PrStatus prGpuPipelineCreateCompute(PrGpuDevice* device, const PrGpuShaderLibrary* library, PrStringView compute,
        const PrGpuSpecialization* PR_NULLABLE specialization, PrStringView name, PrGpuPipeline* out) {
    *out = PrGpuPipeline{};
    const PrGpuSpecialization none{};
    PR_ASSERT(specialization == nullptr || specialization->count <= kPrGpuMaxSpecializationWords);
    const PrGpuShaderEntry* entry = entryNamed(library, compute);
    if (entry == nullptr)
        return PrStatus_NotFound;
    if (entry->stage != PrGpuShaderStage_Compute)
        return PrStatus_WrongType;
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    return device->computePipelineCreateFn(device, library, entry, specialization != nullptr ? specialization : &none,
        name, out);
}

PrGpuPipelineState prGpuPipelineState(PrGpuDevice* device, PrGpuPipeline pipeline) {
    PR_ASSERT(pipeline.id != 0);
    return device->pipelineStateFn != nullptr ? device->pipelineStateFn(device, pipeline) : PrGpuPipelineState_Ready;
}

PrGpuPipelineState prGpuPipelineWait(PrGpuDevice* device, PrGpuPipeline pipeline) {
    PR_ASSERT(pipeline.id != 0);
    if (device->pipelineWaitFn != nullptr && prGpuPipelineState(device, pipeline) == PrGpuPipelineState_Compiling)
        device->pipelineWaitFn(device, pipeline);
    return prGpuPipelineState(device, pipeline);
}

void prGpuPipelineRetain(PrGpuDevice* device, PrGpuPipeline pipeline) {
    if (pipeline.id != 0)
        device->pipelineRetainFn(device, pipeline);
}

void prGpuPipelineRelease(PrGpuDevice* device, PrGpuPipeline pipeline) {
    if (pipeline.id != 0)
        device->pipelineReleaseFn(device, pipeline);
}

PrGpuExtent prGpuPipelineGroupSize(const PrGpuDevice* device, PrGpuPipeline pipeline) {
    PR_ASSERT(pipeline.id != 0);
    return device->pipelineGroupSizeFn(device, pipeline);
}

// ---------------------------------------------------------------------------------------------------------------------
// Command buffers

PrGpuCommandsOptions prGpuCommandsOptionsDefault(void) {
    return PrGpuCommandsOptions{};
}

bool prGpuCommandsBegin(PrGpuDevice* device, const PrGpuCommandsOptions* PR_NULLABLE options,
        PrGpuCommands* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (!takesWork(device))
        return false;
    PrGpuCommandsOptions o = options != nullptr ? *options : prGpuCommandsOptionsDefault();
    return device->commandsBeginFn(device, &o, out);
}

PrGpuDevice* prGpuCommandsDevice(const PrGpuCommands* commands) {
    return commands->deviceFn(commands);
}

PrGpuNativeStateFlags prGpuNativeStateSync(PrGpuCommands* commands) {
    return commands->nativeStateSyncFn(commands);
}

PrGpuFence prGpuCommandsSubmit(PrGpuCommands* commands) {
    PR_ASSERT(!isDeviceWork(commands));
    submitDeviceWork(prGpuCommandsDevice(commands));
    return commands->submitFn(commands);
}

void prGpuCommandsCancel(PrGpuCommands* commands) {
    PR_ASSERT(!isDeviceWork(commands));
    submitDeviceWork(prGpuCommandsDevice(commands));
    commands->cancelFn(commands);
}

void* prGpuCommandsStream(PrGpuCommands* commands, uint64_t size, PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer,
        uint64_t* offset) {
    return commands->streamFn(commands, size, usage, buffer, offset);
}

void* prGpuCommandsStreamGather(PrGpuCommands* commands, const PrByteView* parts, uint32_t count,
        PrGpuBufferUsageFlags usage, PrGpuBuffer* buffer, uint64_t* offsets) {
    uint64_t alignment = 16;
    if ((usage & PrGpuBufferUsageFlag_Storage) != 0)
        alignment = prGpuDeviceInfo(prGpuCommandsDevice(commands)).storageOffsetAlignment;
    uint64_t size = 0;
    for (uint32_t i = 0; i < count; ++i) {
        size = alignUp(size, alignment);
        offsets[i] = size;
        size += parts[i].size;
    }
    uint64_t offset = 0;
    uint8_t* bytes = static_cast<uint8_t*>(commands->streamFn(commands, size, usage, buffer, &offset));
    for (uint32_t i = 0; i < count; ++i) {
        if (parts[i].data != nullptr && parts[i].size != 0)
            prMemCopy(bytes + offsets[i], parts[i].data, parts[i].size);
        offsets[i] += offset;
    }
    return bytes;
}

void prGpuCommandsSetPush(PrGpuCommands* commands, const void* data, uint32_t size) {
    PR_ASSERT(size <= kPrGpuMaxPushBytes);
    commands->setPushFn(commands, data, size);
}

void prGpuCommandsSetUniforms(PrGpuCommands* commands, const void* data, uint32_t size) {
    PR_ASSERT(size <= kPrGpuMaxUniformBytes);
    commands->setUniformsFn(commands, data, size);
}

void prGpuCommandsSetPipeline(PrGpuCommands* commands, PrGpuPipeline pipeline) {
    PR_ASSERT(pipeline.id != 0);
    commands->setPipelineFn(commands, pipeline);
}

void prGpuCommandsSetBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    PR_ASSERT(slot < prGpuDeviceInfo(prGpuCommandsDevice(commands)).maxBufferSlots);
    PR_ASSERT(bindsToSlot(commands, buffer, offset));
    commands->setBufferFn(commands, slot, buffer, offset);
}

void prGpuCommandsSetRwBuffer(PrGpuCommands* commands, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    PR_ASSERT(slot < prGpuDeviceInfo(prGpuCommandsDevice(commands)).maxRwBufferSlots);
    PR_ASSERT(bindsToSlot(commands, buffer, offset));
    PR_ASSERT(buffer.id == 0 || prGpuBufferDesc(prGpuCommandsDevice(commands), buffer).memory == PrGpuMemory_Device);
    commands->setRwBufferFn(commands, slot, buffer, offset);
}

void prGpuCommandsSetTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture, PrGpuSampler sampler) {
    PR_ASSERT(slot < prGpuDeviceInfo(prGpuCommandsDevice(commands)).maxTextureSlots);
    PR_ASSERT(texture.id == 0 ||
        (prGpuTextureDesc(prGpuCommandsDevice(commands), texture).usage & PrGpuTextureUsageFlag_Sampled) != 0);
    commands->setTextureFn(commands, slot, texture, sampler);
}

void prGpuCommandsSetRwTexture(PrGpuCommands* commands, uint32_t slot, PrGpuTexture texture) {
    PR_ASSERT(slot < prGpuDeviceInfo(prGpuCommandsDevice(commands)).maxRwTextureSlots);
    PR_ASSERT(texture.id == 0 ||
        (prGpuTextureDesc(prGpuCommandsDevice(commands), texture).usage & PrGpuTextureUsageFlag_Storage) != 0);
    commands->setRwTextureFn(commands, slot, texture);
}

void prGpuCommandsDispatch(PrGpuCommands* commands, PrGpuExtent groups) {
    if (groups.width != 0 && groups.height != 0 && groups.depth != 0)
        commands->dispatchFn(commands, groups);
}

void prGpuCommandsDispatchIndirect(PrGpuCommands* commands, PrGpuBuffer buffer, uint64_t offset) {
    PR_ASSERT(buffer.id != 0);
    commands->dispatchIndirectFn(commands, buffer, offset);
}

PrGpuAccelerationSizes prGpuBottomLevelSizes(PrGpuDevice* device, const PrGpuTriangles* geometries, uint32_t count) {
    PR_ASSERT(device->bottomLevelSizesFn != nullptr);
    return device->bottomLevelSizesFn(device, geometries, count);
}

PrGpuAccelerationSizes prGpuTopLevelSizes(PrGpuDevice* device, uint32_t instanceCount) {
    PR_ASSERT(device->topLevelSizesFn != nullptr);
    return device->topLevelSizesFn(device, instanceCount);
}

uint64_t prGpuAccelerationStructureHandle(const PrGpuDevice* device, PrGpuBuffer buffer) {
    PR_ASSERT(buffer.id != 0);
    PR_ASSERT(device->bufferDescFn(device, buffer).usage & PrGpuBufferUsageFlag_AccelerationStructure);
    if (device->accelerationStructureHandleFn == nullptr)
        return buffer.id;
    return device->accelerationStructureHandleFn(device, buffer);
}

void prGpuCommandsBuildBottomLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuTriangles* geometries, uint32_t count) {
    PR_ASSERT(target.id != 0 && scratch.id != 0 && commands->buildBottomLevelFn != nullptr);
    commands->buildBottomLevelFn(commands, target, scratch, geometries, count);
}

void prGpuCommandsBuildTopLevel(PrGpuCommands* commands, PrGpuBuffer target, PrGpuBuffer scratch,
        const PrGpuInstance* instances, uint32_t count) {
    PR_ASSERT(target.id != 0 && scratch.id != 0 && commands->buildTopLevelFn != nullptr);
    commands->buildTopLevelFn(commands, target, scratch, instances, count);
}

void prGpuCommandsCopyBuffer(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset, PrGpuBuffer target,
        uint64_t targetOffset, uint64_t size) {
    PR_ASSERT(source.id != 0 && target.id != 0);
    PR_ASSERT((source.id != target.id || sourceOffset + size <= targetOffset || targetOffset + size <= sourceOffset) &&
        "a copy within one buffer is between ranges that do not overlap");
    if (size != 0)
        commands->copyBufferFn(commands, source, sourceOffset, target, targetOffset, size);
}

void prGpuCommandsCopyTexture(PrGpuCommands* commands, PrGpuTexture source, const PrGpuTextureRegion* sourceRegion,
        PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    PR_ASSERT(source.id != 0 && target.id != 0);
    PR_ASSERT(prGpuFormatPlain(prGpuTextureDesc(prGpuCommandsDevice(commands), source).format) ==
        prGpuFormatPlain(prGpuTextureDesc(prGpuCommandsDevice(commands), target).format) &&
        "a copy between textures keeps their bits, in one format");
    commands->copyTextureFn(commands, source, sourceRegion, target, targetRegion);
}

void prGpuCommandsCopyBufferToTexture(PrGpuCommands* commands, PrGpuBuffer source, uint64_t sourceOffset,
        uint32_t rowBytes, uint32_t layerBytes, PrGpuTexture target, const PrGpuTextureRegion* targetRegion) {
    PR_ASSERT(source.id != 0 && target.id != 0);
    commands->copyBufferToTextureFn(commands, source, sourceOffset, rowBytes, layerBytes, target, targetRegion);
}

void prGpuCommandsCopyTextureToBuffer(PrGpuCommands* commands, PrGpuTexture source,
        const PrGpuTextureRegion* sourceRegion, PrGpuBuffer target, uint64_t targetOffset, uint32_t rowBytes,
        uint32_t layerBytes) {
    PR_ASSERT(source.id != 0 && target.id != 0);
    commands->copyTextureToBufferFn(commands, source, sourceRegion, target, targetOffset, rowBytes, layerBytes);
}

void prGpuCommandsGenerateMipmaps(PrGpuCommands* commands, PrGpuTexture texture, uint32_t before) {
    PrGpuTextureDesc desc = prGpuTextureDesc(prGpuCommandsDevice(commands), texture);
    PR_ASSERT(desc.kind == PrGpuTextureKind_2d);
    PR_ASSERT((desc.usage & PrGpuTextureUsageFlag_Sampled) && (desc.usage & PrGpuTextureUsageFlag_RenderTarget));
    if (desc.levels > 1) {
        commands->generateMipmapsFn(commands, texture, before);
    } else if (before != PrGpuAccessFlag_ShaderRead) {
        prGpuCommandsTextureBarrier(commands, texture, PrGpuSubresources{.levels = 1, .layers = 1}, before,
            PrGpuAccessFlag_ShaderRead);
    }
}

void prGpuCommandsOnDone(PrGpuCommands* commands, PrGpuDoneFn done, void* PR_NULLABLE context) {
    commands->onDoneFn(commands, done, context);
}

uint32_t prGpuCommandsBeginSpan(PrGpuCommands* commands) {
    return commands->beginSpanFn != nullptr ? commands->beginSpanFn(commands) : uint32_t(kPrGpuSpanUntimed);
}

void prGpuCommandsEndSpan(PrGpuCommands* commands) {
    if (commands->endSpanFn != nullptr)
        commands->endSpanFn(commands);
}

void prGpuCommandsOnSpans(PrGpuCommands* commands, PrGpuSpansFn spans, void* PR_NULLABLE context) {
    PR_ASSERT(commands->onSpansFn != nullptr);
    commands->onSpansFn(commands, spans, context);
}

void prGpuCommandsReadTexture(PrGpuCommands* commands, PrGpuTexture texture, uint32_t access, PrGpuReadFn read,
        void* PR_NULLABLE context) {
    PrGpuDevice* device = prGpuCommandsDevice(commands);
    PrGpuTextureDesc desc = prGpuTextureDesc(device, texture);
    PrUVec2 extent{desc.extent.width, desc.extent.height};
    uint32_t rowBytes = alignUp(extent.x * kGpuFormats[desc.format].block.bytes, kRowAlignment);
    PrGpuBuffer buffer = recordRead(commands, texture, access, PrUVec2{0, 0}, extent, rowBytes);
    if (buffer.id == 0) {
        read(context, PrPixelView{});
        return;
    }
    GpuTextureRead* r = alloc<GpuTextureRead>();
    *r = GpuTextureRead{device, buffer, rowBytes, extent, desc.format, read, context};
    prGpuCommandsOnDone(commands, textureReadDone, r);
}

void prGpuCommandsPushGroup(PrGpuCommands* commands, PrStringView name) {
    commands->pushGroupFn(commands, name);
}

void prGpuCommandsPopGroup(PrGpuCommands* commands) {
    commands->popGroupFn(commands);
}

PrGpuCommands* PR_NULLABLE prGpuCommandsBeginDeviceWork(PrGpuDevice* device) {
    if (!takesWork(device))
        return nullptr;
    PrGpuDeviceWork* w = device->work;
    prMutexLock(&w->mutex);
    GpuWorkBuffer* buffer = heldBuffer(w);
    if (buffer != nullptr) {
        ++buffer->depth;
    } else if (w->buffers.count != 0 && w->buffers.last().holder == nullptr) {
        buffer = &w->buffers.last();
        buffer->holder = &tThread;
        buffer->depth = 1;
    } else {
        PrGpuCommandsOptions options = prGpuCommandsOptionsDefault();
        PrGpuCommands* made = nullptr;
        if (!device->commandsBeginFn(device, &options, &made)) {
            prMutexUnlock(&w->mutex);
            return nullptr;
        }
        w->buffers.push(GpuWorkBuffer{.commands = made, .holder = &tThread, .depth = 1});
        buffer = &w->buffers.last();
    }
    PrGpuCommands* commands = buffer->commands;
    prMutexUnlock(&w->mutex);
    return commands;
}

void prGpuCommandsEndDeviceWork(PrGpuCommands* commands) {
    PrGpuDeviceWork* w = prGpuCommandsDevice(commands)->work;
    prMutexLock(&w->mutex);
    GpuWorkBuffer* buffer = heldBuffer(w);
    PR_ASSERT(buffer != nullptr && buffer->commands == commands && buffer->depth != 0);
    if (--buffer->depth != 0) {
        prMutexUnlock(&w->mutex);
        return;
    }
    buffer->holder = nullptr;
    buffer->ended = true;
    // A device that runs work as it is submitted runs the block now, outside the mutex, as running it may record more.
    bool now = prGpuCommandsDevice(commands)->runsOnSubmit;
    if (now)
        w->buffers.erase(uint32_t(buffer - w->buffers.data));
    prConditionBroadcast(&w->released);
    prMutexUnlock(&w->mutex);
    if (now)
        commands->submitFn(commands);
}

// ---------------------------------------------------------------------------------------------------------------------
// Barriers

void prGpuCommandsBufferBarrier(PrGpuCommands* commands, PrGpuBuffer buffer, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    PR_ASSERT(buffer.id != 0);
    commands->bufferBarrierFn(commands, buffer, before, after);
}

void prGpuCommandsTextureBarrier(PrGpuCommands* commands, PrGpuTexture texture, PrGpuSubresources subresources,
        PrGpuAccessFlags before, PrGpuAccessFlags after) {
    PR_ASSERT(texture.id != 0);
    commands->textureBarrierFn(commands, texture, subresources, before, after);
}

void prGpuCommandsGlobalBarrier(PrGpuCommands* commands, PrGpuAccessFlags before, PrGpuAccessFlags after) {
    commands->globalBarrierFn(commands, before, after);
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

PrGpuPassDesc prGpuPassDescColor(PrGpuTexture texture, PrGpuLoad load, PrColor clear) {
    PrGpuPassDesc desc{};
    desc.viewCount = 1;
    desc.colorCount = 1;
    desc.color[0] = PrGpuAttachment{.texture = texture, .load = load, .store = PrGpuStore_Keep};
    desc.clearColor[0] = clear;
    return desc;
}

PrGpuPass* prGpuPassBegin(PrGpuCommands* commands, const PrGpuPassDesc* desc) {
    PR_ASSERT(desc->native != nullptr || desc->colorCount != 0 || desc->depthStencil.texture.id != 0);
    PrGpuDevice* device = commands->deviceFn(commands);
    uint8_t views = desc->native != nullptr ? desc->nativeFormats.viewCount : desc->viewCount;
    PR_ASSERT(views >= 1 && views <= device->infoFn(device).maxViews);
    if (desc->native == nullptr && views > 1) {
        // Each view draws into its own layer of every attachment.
        for (uint8_t i = 0; i <= desc->colorCount; ++i) {
            const PrGpuAttachment& a = i < desc->colorCount ? desc->color[i] : desc->depthStencil;
            if (a.texture.id == 0)
                continue;
            PrGpuTextureDesc t = device->textureDescFn(device, a.texture);
            PR_ASSERT(a.layer == 0 && t.kind == PrGpuTextureKind_2dArray && t.extent.depth >= views);
        }
    }
    return commands->passBeginFn(commands, desc);
}

void prGpuPassEnd(PrGpuPass* pass) {
    pass->endFn(pass);
}

void prGpuPassNativeDraw(PrGpuPass* pass, PrGpuNativeTargetKind kind, PrGpuNativeDrawFn draw, void* PR_NULLABLE context) {
    PR_ASSERT(prGpuDeviceHasNativeTarget(prGpuCommandsDevice(prGpuPassCommands(pass)), kind));
    PR_ASSERT(pass->formatsFn(pass).colorCount != 0);
    pass->nativeDrawFn(pass, kind, draw, context);
}

PrGpuCommands* prGpuPassCommands(const PrGpuPass* pass) {
    return pass->commandsFn(pass);
}

PrGpuAttachmentFormats prGpuPassFormats(const PrGpuPass* pass) {
    return pass->formatsFn(pass);
}

PrUVec2 prGpuPassExtent(const PrGpuPass* pass) {
    return pass->extentFn(pass);
}

void prGpuPassSetViewport(PrGpuPass* pass, PrRect viewport, float minDepth, float maxDepth) {
    pass->setViewportFn(pass, viewport, minDepth, maxDepth);
}

void prGpuPassSetScissor(PrGpuPass* pass, PrIRect scissor) {
    pass->setScissorFn(pass, scissor);
}

void prGpuPassSetBlendConstant(PrGpuPass* pass, PrColor constant) {
    pass->setBlendConstantFn(pass, constant);
}

void prGpuPassSetStencilReference(PrGpuPass* pass, uint8_t reference) {
    pass->setStencilReferenceFn(pass, reference);
}

void prGpuPassSetIndexBuffer(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, bool wide) {
    PR_ASSERT(buffer.id != 0);
    pass->setIndexBufferFn(pass, buffer, offset, wide);
}

void prGpuPassSetVertexBuffer(PrGpuPass* pass, uint32_t slot, PrGpuBuffer buffer, uint64_t offset) {
    PR_ASSERT(slot < kPrGpuMaxVertexBuffers && buffer.id != 0 && offset % 4 == 0);
    pass->setVertexBufferFn(pass, slot, buffer, offset);
}

void prGpuPassDraw(PrGpuPass* pass, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex,
        uint32_t firstInstance) {
    if (vertexCount != 0 && instanceCount != 0)
        pass->drawFn(pass, vertexCount, instanceCount, firstVertex, firstInstance);
}

void prGpuPassDrawIndexed(PrGpuPass* pass, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex,
        int32_t vertexOffset, uint32_t firstInstance) {
    if (indexCount != 0 && instanceCount != 0)
        pass->drawIndexedFn(pass, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
}

void prGpuPassDrawIndirect(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PR_ASSERT(buffer.id != 0);
    if (count != 0)
        pass->drawIndirectFn(pass, buffer, offset, count, stride);
}

void prGpuPassDrawIndexedIndirect(PrGpuPass* pass, PrGpuBuffer buffer, uint64_t offset, uint32_t count, uint32_t stride) {
    PR_ASSERT(buffer.id != 0);
    if (count != 0)
        pass->drawIndexedIndirectFn(pass, buffer, offset, count, stride);
}

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

PrStatus prGpuSwapChainCreate(PrGpuDevice* device, PrSurface surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    return device->swapChainCreateFn(device, &surface, desc, out);
}

PrStatus prGpuSwapChainEnsure(PrGpuDevice* device, PrSurface surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL swapChain) {
    PrGpuSwapChain* held = *swapChain;
    if (held != nullptr && refusal(device) == PrStatus_Ok && held->deviceFn(held) == device &&
            held->surface.kind == surface.kind && held->surface.handle == surface.handle && held->desc == *desc)
        return PrStatus_Ok;
    prGpuSwapChainDestroy(held);
    return prGpuSwapChainCreate(device, surface, desc, swapChain);
}

void prGpuSwapChainDestroy(PrGpuSwapChain* PR_NULLABLE swapChain) {
    if (swapChain != nullptr)
        swapChain->destroyFn(swapChain);
}

PrGpuSwapChainInfo prGpuSwapChainInfo(const PrGpuSwapChain* swapChain) {
    return swapChain->infoFn(swapChain);
}

float prGpuSdrWhite(PrGpuSwapChainInfo info, float sdrWhiteNits) {
    if (info.unitNits <= 0)
        return 1;
    if (sdrWhiteNits > 0)
        return sdrWhiteNits / info.unitNits;
    return (info.space == PrColorSpace_Rec2100Pq ? 203.0f : 80.0f) / info.unitNits;
}

void prGpuSwapChainWait(PrGpuSwapChain* swapChain) {
    swapChain->waitFn(swapChain);
}

PrStatus prGpuSwapChainAcquire(PrGpuSwapChain* swapChain, PrUVec2 extent, PrGpuSwapChainFrame* out) {
    *out = PrGpuSwapChainFrame{};
    PrGpuDevice* device = swapChain->deviceFn(swapChain);
    PrStatus refused = refusal(device);
    if (refused != PrStatus_Ok)
        return refused;
    if (!swapChain->compositorExtent) {
        if (extent.x == 0 || extent.y == 0)
            return PrStatus_InvalidState;
        if (extent.x > device->infoFn(device).maxTextureSize || extent.y > device->infoFn(device).maxTextureSize)
            return PrStatus_Limit;
        // A window's frame: one view of the whole extent.
        out->viewCount = 1;
        out->views[0].viewport = PrIRect{0, 0, int32_t(extent.x), int32_t(extent.y)};
    }
    PrStatus status = swapChain->acquireFn(swapChain, extent, out);
    if (status != PrStatus_Ok)
        *out = PrGpuSwapChainFrame{};
    return status;
}

void prGpuSwapChainPresent(PrGpuSwapChain* swapChain, PrGpuCommands* commands) {
    PR_ASSERT(prGpuCommandsDevice(commands) == swapChain->deviceFn(swapChain));
    PR_ASSERT(!isDeviceWork(commands));
    swapChain->presentFn(swapChain, commands);
}

void prGpuSwapChainRequestCapture(PrGpuSwapChain* swapChain, PrGpuCaptureFn capture, void* PR_NULLABLE context) {
    swapChain->requestCaptureFn(swapChain, capture, context);
}

void prGpuSwapChainCancelCapture(PrGpuSwapChain* swapChain) {
    swapChain->cancelCaptureFn(swapChain);
}


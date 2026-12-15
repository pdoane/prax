// The pictures of frames of a planar format that decoders give: textures that a GPU decoded, and planes in memory.

#include "pr/media_picture.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// A picture of a planar format, which its texture source holds: a texture that a GPU decoded, or its planes in memory.
struct GpuPicture {
    PrGpuDevice* PR_NULLABLE device;    // null for planes in memory
    PrGpuTexture texture;               // of a planar format, held, on `device`
    PrGpuFormat format;
    PrUVec2 extent;                     // of the picture, in the top left of the texture
    PrColorYcbcr ycbcr;
    const PrTextureSource* source;      // the picture's own source, which frees the picture

    // The planes in memory, read back once for a device other than the picture's, or given: rows without padding.
    PrMutex mutex;
    bool readBack;
    bool readFailed;
    RawArray<uint8_t> planes[2];
};

// Returns the extent of plane `plane` of the picture.
PrUVec2 planeExtent(const GpuPicture& p, uint32_t plane) {
    PrUVec2 shift = prGpuFormatPlaneShift(p.format, plane);
    return PrUVec2{(p.extent.x + (1u << shift.x) - 1) >> shift.x, (p.extent.y + (1u << shift.y) - 1) >> shift.y};
}

// Reads the picture's planes into memory, once. Returns false if the device could not read them.
bool readBack(GpuPicture& p) {
    prMutexLock(&p.mutex);
    for (uint32_t plane = 0; plane < 2 && !p.readBack; ++plane) {
        struct Read {
            RawArray<uint8_t>* out;
            PrUVec2 extent;
            uint32_t bytes;
            bool done;
        };
        PrGpuTexture view = prGpuTexturePlane(p.device, p.texture, plane);
        Read read{
            .out = &p.planes[plane],
            .extent = planeExtent(p, plane),
            .bytes = prGpuFormatBlock(prGpuFormatPlane(p.format, plane)).bytes,
        };
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(p.device, nullptr, &commands)) {
            p.readFailed = true;
            break;
        }
        prGpuCommandsReadTexture(commands, view, PrGpuAccessFlag_ShaderRead, [](void* PR_NULLABLE context, PrPixelView texels) {
            Read& r = *static_cast<Read*>(context);
            if (texels.extent.x < r.extent.x || texels.extent.y < r.extent.y)
                return;
            size_t row = size_t(r.extent.x) * r.bytes;
            r.out->resize(uint32_t(row * r.extent.y));
            for (uint32_t y = 0; y < r.extent.y; ++y)
                prMemCopy(r.out->data + y * row, texels.data + size_t(y) * texels.stride, row);
            r.done = true;
        }, &read);
        prGpuDeviceWait(p.device, prGpuCommandsSubmit(commands));
        if (!read.done)
            p.readFailed = true;
        if (plane == 1 || p.readFailed)
            p.readBack = true;
    }
    bool ok = !p.readFailed;
    prMutexUnlock(&p.mutex);
    return ok;
}

// Provides the picture's texture: its own on its device, and a copy of its planes on another that holds the format.
void pictureRead(void* PR_NULLABLE context, PrTextureRead* read) {
    GpuPicture& p = *static_cast<GpuPicture*>(context);
    PrGpuDevice* device = prTextureReadInfo(read)->device;
    if (p.device != nullptr && device == p.device) {
        prGpuTextureRetain(device, p.texture);
        prTextureReadCompleteTexture(read, p.texture);
        return;
    }
    if (device == nullptr || !prGpuDeviceSupportsFormat(device, p.format, PrGpuTextureUsageFlag_Sampled) ||
            !readBack(p)) {
        prTextureReadComplete(read, PrStatus_NotSupported);
        return;
    }
    PrUVec2 even{alignUp(p.extent.x, 2u), alignUp(p.extent.y, 2u)};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(p.format, even, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    PrStatus status = prGpuTextureCreate(device, &desc, &texture);
    if (status != PrStatus_Ok) {
        prTextureReadComplete(read, status);
        return;
    }
    for (uint8_t plane = 0; plane < 2; ++plane) {
        PrUVec2 extent = planeExtent(p, plane);
        PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, extent);
        region.plane = plane;
        uint32_t row = extent.x * prGpuFormatBlock(prGpuFormatPlane(p.format, plane)).bytes;
        prGpuTextureUpload(device, texture, &region, p.planes[plane].data, row, 0);
    }
    prTextureReadCompleteTexture(read, texture);
}

// Reads the picture converted to BGRA into a read's storage, from its planes in memory, with the chroma of each pair of
// rows and columns.
void bgraRead(void* PR_NULLABLE context, PrTextureRead* read) {
    GpuPicture& p = *static_cast<GpuPicture*>(context);
    if (!readBack(p)) {
        prTextureReadComplete(read, PrStatus_NotSupported);
        return;
    }
    bool deep = prGpuFormatBlock(prGpuFormatPlane(p.format, 0)).bytes == 2;
    float m[12];
    prColorYcbcrMatrix(&p.ycbcr, deep ? 16 : 8, m);
    float scale = deep ? 1.0f / 65535 : 1.0f / 255;
    PrUVec2 chroma = planeExtent(p, 1);
    uint8_t* to = prTextureReadStorage(read);
    auto sample = [&](const RawArray<uint8_t>& plane, size_t index) {
        if (!deep)
            return float(plane.data[index]) * scale;
        return float(uint32_t(plane.data[2 * index]) | uint32_t(plane.data[2 * index + 1]) << 8) * scale;
    };
    for (uint32_t y = 0; y < p.extent.y; ++y) {
        for (uint32_t x = 0; x < p.extent.x; ++x) {
            float luma = sample(p.planes[0], size_t(y) * p.extent.x + x);
            size_t at = (size_t(y / 2) * chroma.x + x / 2) * 2;
            float cb = sample(p.planes[1], at);
            float cr = sample(p.planes[1], at + 1);
            uint8_t* texel = to + (size_t(y) * p.extent.x + x) * 4;
            for (uint32_t c = 0; c < 3; ++c) {
                float value = m[4 * c] * luma + m[4 * c + 1] * cb + m[4 * c + 2] * cr + m[4 * c + 3];
                // BGRA: blue, green and red, of the rows of red, green and blue.
                texel[2 - c] = uint8_t(prF32Clamp(value, 0, 1) * 255 + 0.5f);
            }
            texel[3] = 255;
        }
    }
    prTextureReadComplete(read, PrStatus_Ok);
}

// Releases the reference of a BGRA source to the picture's own source.
void bgraRelease(void* PR_NULLABLE context) {
    prTextureSourceRelease(static_cast<GpuPicture*>(context)->source);
}

// Serves a need that samples the planar format as encoded color with the picture itself, and any other with BGRA.
PrStatus pictureAnswer(void* PR_NULLABLE context, const PrTextureSource* source, const PrTextureNeed* need,
        const PrTextureSource* PR_NULLABLE* PR_NONNULL out) {
    GpuPicture& p = *static_cast<GpuPicture*>(context);
    if (need->values == PrTextureValues_Encoded && need->samples(need->context, p.format, p.extent)) {
        prTextureSourceRetain(source);
        *out = source;
        return PrStatus_Ok;
    }
    prTextureSourceRetain(source);
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(PrGpuFormat_Bgra8, p.extent, PrTextureAlpha_None),
        .read = bgraRead,
        .release = bgraRelease,
        .context = &p,
    };
    *out = prTextureSourceCreate(&desc);
    return PrStatus_Ok;
}

void pictureRelease(void* PR_NULLABLE context) {
    GpuPicture* p = static_cast<GpuPicture*>(context);
    if (p->device != nullptr)
        prGpuTextureRelease(p->device, p->texture);
    for (RawArray<uint8_t>& plane : p->planes)
        plane.reset();
    prMutexReset(&p->mutex);
    prMemoryFree(p);
}

// Makes the source of a picture.
const PrTextureSource* pictureCreate(GpuPicture* p) {
    prMutexInit(&p->mutex);
    PrTextureSourceDesc desc{
        .texture = prTextureDesc2d(p->format, p->extent, PrTextureAlpha_None),
        .flags = PrTextureSourceFlag_ProvidesTextures,
        .read = pictureRead,
        .answer = pictureAnswer,
        .release = pictureRelease,
        .context = p,
    };
    desc.texture.ycbcr = p->ycbcr;
    p->source = prTextureSourceCreate(&desc);
    return p->source;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

const PrTextureSource* prMediaGpuPicture(PrGpuDevice* device, PrGpuTexture texture, PrUVec2 extent, const PrColorYcbcr* ycbcr) {
    GpuPicture* p = allocZeroed<GpuPicture>();
    p->device = device;
    p->texture = texture;
    p->format = prGpuTextureDesc(device, texture).format;
    p->extent = extent;
    p->ycbcr = *ycbcr;
    return pictureCreate(p);
}

const PrTextureSource* prMediaPlanarPicture(PrGpuFormat format, PrUVec2 extent, const PrColorYcbcr* ycbcr,
        const PrPixelView planes[2]) {
    GpuPicture* p = allocZeroed<GpuPicture>();
    p->format = format;
    p->extent = extent;
    p->ycbcr = *ycbcr;
    p->readBack = true;
    for (uint32_t plane = 0; plane < 2; ++plane) {
        PrUVec2 size = planeExtent(*p, plane);
        size_t row = size_t(size.x) * prGpuFormatBlock(prGpuFormatPlane(format, plane)).bytes;
        p->planes[plane].resize(uint32_t(row * size.y));
        for (uint32_t y = 0; y < size.y; ++y)
            prMemCopy(p->planes[plane].data + y * row, planes[plane].data + y * planes[plane].stride, row);
    }
    return pictureCreate(p);
}

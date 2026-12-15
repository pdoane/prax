// The web media codec: a resource played in a page's video element (media_web.js), whose frames are the page's images.

#include "pr/media_web.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/media_backend.h"
#include "pr/memory.h"

#if defined(PR_MEDIA_HAS_BUILTIN)
#endif

// The codec's JavaScript half (media_web.js). A player plays a resource's bytes, of MIME type `type`, in a video
// element, and keeps an image of its latest frame until the next one, which it draws into a device's canvas.
extern "C" bool prMediaWebAvailable(void);
extern "C" uint32_t prMediaWebCanPlay(const char* PR_NULLABLE type, size_t typeSize);
extern "C" uint32_t prMediaWebOpen(const uint8_t* bytes, size_t size, const char* type, size_t typeSize);
extern "C" void prMediaWebClose(uint32_t player);
extern "C" bool prMediaWebFrame(uint32_t player, double seconds, double* time, uint32_t* serial, uint32_t* width,
    uint32_t* height);
extern "C" void prMediaWebDraw(uint32_t player, uint32_t canvas);

namespace pr_impl {

namespace {

// The codec, and the codec that reads its resources' metadata.
struct WebCodec : PrMediaCodec {
    PrMediaCodec* PR_NULLABLE metadata;
};

// How long after the time asked for a frame ends, as the decoder reports it: the page's player gives no signal of a new
// frame, so the frame is asked for again at about the next display frame.
constexpr double kAskAgain = 1.0 / 120;

struct WebDecoder : PrMediaDecoder {
    uint32_t player;

    // The picture of the frame last returned, which a return of the same frame returns again.
    const PrTextureSource* PR_NULLABLE shown;
    uint64_t shownSerial;
};

void destroy(PrMediaCodec* codec) {
    WebCodec* c = static_cast<WebCodec*>(codec);
    prMediaCodecDestroy(c->metadata);
    prMemoryFree(c);
}

// The page's answer (html/#dom-navigator-canplaytype): "probably", "maybe" or nothing.
PrMediaSupport supportsType(PrMediaCodec*, PrStringView type) {
    return PrMediaSupport(prMediaWebCanPlay(type.data, type.size));
}

// Returns the MIME type of a resource by its signature, MP4's ftyp box or WebM's EBML header, or the null view if it
// has neither.
PrStringView typeOf(PrByteView bytes) {
    if (bytes.size >= 8 && bytes.data[4] == 'f' && bytes.data[5] == 't' && bytes.data[6] == 'y' && bytes.data[7] == 'p')
        return "video/mp4";
    if (bytes.size >= 4 && bytes.data[0] == 0x1a && bytes.data[1] == 0x45 && bytes.data[2] == 0xdf && bytes.data[3] == 0xa3)
        return "video/webm";
    return PrStringView{};
}

void decoderDestroy(PrMediaDecoder* decoder) {
    WebDecoder* d = static_cast<WebDecoder*>(decoder);
    prTextureSourceRelease(d->shown);
    if (d->player != 0)
        prMediaWebClose(d->player);
    prMemoryFree(d);
}

// Draws the player's frame into the pass's canvas. A closed player draws nothing.
void drawFrame(void* PR_NULLABLE context, const PrGpuNativeTarget* target) {
    prMediaWebDraw(uint32_t(reinterpret_cast<uintptr_t>(context)), target->canvas);
}

// Fills the texture of a read with the player's frame, by a native draw into the texture's canvas, as device work. The
// page keeps only the player's latest frame, so a picture read after the player moves on shows the frame it moved to.
void pictureRead(void* PR_NULLABLE context, PrTextureRead* read) {
    const PrTextureReadDesc* info = prTextureReadInfo(read);
    if (info->device == nullptr || !prGpuDeviceHasNativeTarget(info->device, PrGpuNativeTargetKind_Canvas)) {
        prTextureReadComplete(read, PrStatus_NotSupported);
        return;
    }
    PrGpuCommands* commands = prGpuCommandsBeginDeviceWork(info->device);
    if (commands == nullptr) {
        prTextureReadComplete(read, PrStatus_Lost);
        return;
    }
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, info->texture, all, PrGpuAccessFlag_ShaderRead,
        PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc pass = prGpuPassDescColor(info->texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 1});
    PrGpuPass* drawn = prGpuPassBegin(commands, &pass);
    prGpuPassNativeDraw(drawn, PrGpuNativeTargetKind_Canvas, drawFrame, context);
    prGpuPassEnd(drawn);
    prGpuCommandsTextureBarrier(commands, info->texture, all, PrGpuAccessFlag_ColorAttachment,
        PrGpuAccessFlag_ShaderRead);
    prGpuCommandsEndDeviceWork(commands);
    prTextureReadComplete(read, PrStatus_Ok);
}

// The frame that the video shows, once it has one: its picture fills a texture with the page's image of it.
bool decoderFrame(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out) {
    WebDecoder* d = static_cast<WebDecoder*>(decoder);
    double time = 0;
    uint32_t serial = 0;
    PrUVec2 extent{};
    if (!prMediaWebFrame(d->player, seconds, &time, &serial, &extent.x, &extent.y))
        return false;
    // The page counts frames from zero, which names no frame (PrMediaFrame::serial).
    uint64_t frame = uint64_t(serial) + 1;
    if (frame != d->shownSerial) {
        prTextureSourceRelease(d->shown);
        PrTextureSourceDesc desc{
            .texture = prTextureDesc2d(PrGpuFormat_Rgba8, extent, PrTextureAlpha_None),
            .flags = PrTextureSourceFlag_FillsTextures,
            .usage = PrGpuTextureUsageFlag_RenderTarget,
            .read = pictureRead,
            .context = reinterpret_cast<void*>(uintptr_t(d->player)),
        };
        d->shown = prTextureSourceCreate(&desc);
        d->shownSerial = frame;
    }
    prTextureSourceRetain(d->shown);
    *out = PrMediaFrame{
        .picture = d->shown,
        .time = time,
        .serial = frame,
        .end = seconds + kAskAgain,
        .current = true,
    };
    return true;
}

// The page's player decodes, and a native draw copies its frames to the device that reads them.
PrStatus decoderCreate(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecodeFlags decodes, PrGpuDevice* PR_NULLABLE,
        PrMediaDecoder* PR_NULLABLE* PR_NONNULL out, PrMediaInfo* info) {
    WebCodec* c = static_cast<WebCodec*>(codec);
    *out = nullptr;
    // The page's player reads a copy of the bytes, which it takes into a blob of the page's own.
    PrByteView bytes = prBlobBytes(blob);
    PrStringView type = typeOf(bytes);
    if (type.isNull())
        return PrStatus_NotSupported;
    // The metadata codec reads the resource's metadata now; the page provides the video's metadata only later.
    *info = PrMediaInfo{.duration = kPrF64Nan, .hasVideo = true};
    PrMediaDecoder* metadata = nullptr;
    if (c->metadata != nullptr && prMediaDecoderCreate(c->metadata, blob, 0, nullptr, &metadata, info) == PrStatus_Ok)
        prMediaDecoderDestroy(metadata);
    info->videoDecoder = "the page's video element";
    // The page's player plays the frames, and the codec decodes no audio. A decoder of no frames opens no player.
    uint32_t player = 0;
    if ((decodes & PrMediaDecodeFlag_Frames) != 0) {
        player = prMediaWebOpen(bytes.data, bytes.size, type.data, type.size);
        if (player == 0)
            return PrStatus_NotSupported;
    }
    WebDecoder* d = allocZeroed<WebDecoder>();
    d->destroyFn = decoderDestroy;
    if (player != 0)
        d->frameFn = decoderFrame;
    d->player = player;
    *out = d;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMediaCodec* PR_NULLABLE prMediaWebCreate(PrMediaCodec* PR_NULLABLE metadata) {
    if (!prMediaWebAvailable()) {
        prMediaCodecDestroy(metadata);
        return nullptr;
    }
    WebCodec* codec = allocZeroed<WebCodec>();
    codec->destroyFn = destroy;
    codec->supportsTypeFn = supportsType;
    codec->decoderCreateFn = decoderCreate;
    codec->metadata = metadata;
    return codec;
}

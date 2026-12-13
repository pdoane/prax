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

struct WebDecoder : PrMediaDecoder {
    uint32_t player;
    PrUVec2 extent;         // of the most recently returned frame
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
    prMediaWebClose(d->player);
    prMemoryFree(d);
}

// The frame that the video shows, once it has one: an image of the page, with no pixels.
bool decoderFrame(PrMediaDecoder* decoder, double seconds, PrMediaFrame* out) {
    WebDecoder* d = static_cast<WebDecoder*>(decoder);
    double time = 0;
    uint32_t serial = 0;
    if (!prMediaWebFrame(d->player, seconds, &time, &serial, &d->extent.x, &d->extent.y))
        return false;
    *out = PrMediaFrame{.image = d, .time = time, .serial = serial, .current = true};
    return true;
}

// Draws the player's frame into the pass's canvas.
void drawFrame(void* PR_NULLABLE context, const PrGpuNativeTarget* target) {
    prMediaWebDraw(static_cast<WebDecoder*>(context)->player, target->canvas);
}

// A frame is a page image, which a native draw copies into a device texture's canvas. The texture from the previous
// call is reused if it has the frame's extent.
PrStatus decoderFrameTexture(PrMediaDecoder* decoder, const PrMediaFrame*, PrGpuDevice* device, PrGpuTexture* texture) {
    WebDecoder* d = static_cast<WebDecoder*>(decoder);
    if (!prGpuDeviceHasNativeTarget(device, PrGpuNativeTargetKind_Canvas))
        return PrStatus_NotSupported;
    PrGpuTexture target = *texture;
    if (target.id != 0) {
        PrGpuExtent held = prGpuTextureDesc(device, target).extent;
        if (held.width != d->extent.x || held.height != d->extent.y)
            target = PrGpuTexture{};
    }
    if (target.id == 0) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, d->extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        PrStatus status = prGpuTextureCreate(device, &desc, &target);
        if (status != PrStatus_Ok)
            return status;
    }
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(device, nullptr, &commands)) {
        if (target.id != texture->id)
            prGpuTextureRelease(device, target);
        return PrStatus_Lost;
    }
    PrGpuPassDesc pass = prGpuPassDescColor(target, PrGpuLoad_Clear, PrColor{0, 0, 0, 1});
    PrGpuPass* drawn = prGpuPassBegin(commands, &pass);
    prGpuPassNativeDraw(drawn, PrGpuNativeTargetKind_Canvas, drawFrame, d);
    prGpuPassEnd(drawn);
    prGpuCommandsSubmit(commands);
    if (target.id != texture->id) {
        if (texture->id != 0)
            prGpuTextureRelease(device, *texture);
        *texture = target;
    }
    return PrStatus_Ok;
}

PrStatus decoderCreate(PrMediaCodec* codec, const PrBlob* blob, PrMediaDecoder* PR_NULLABLE* PR_NONNULL out,
        PrMediaInfo* info) {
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
    if (c->metadata != nullptr && prMediaDecoderCreate(c->metadata, blob, &metadata, info) == PrStatus_Ok)
        prMediaDecoderDestroy(metadata);
    uint32_t player = prMediaWebOpen(bytes.data, bytes.size, type.data, type.size);
    if (player == 0)
        return PrStatus_NotSupported;
    WebDecoder* d = allocZeroed<WebDecoder>();
    d->destroyFn = decoderDestroy;
    d->frameFn = decoderFrame;
    d->frameTextureFn = decoderFrameTexture;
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

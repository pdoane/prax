#include "tools/shell/device_render.h"

#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_gpu.h"

using namespace harness;
using namespace pr;

namespace shell {

struct DeviceRender {
    PrGpuDevice* device;
    PrTextureCache* textures;
    PrDrawGlyphDecoderSet* glyphs;    // draws bitmap and SVG glyphs, with their images in textures of `textures`
    PrDrawRenderer* renderer;
    PrDrawFrame* frame;
    double gpuSeconds;              // the device's time on the command buffer of the last render
    double prepareSeconds;          // the CPU's time preparing the last render's frame
};

namespace {

// Returns a renderer that lib/draw's selector creates on `device`, which draws glyphs with `glyphs`, or null if the
// build has none for the device.
PrDrawRenderer* PR_NULLABLE rendererOn(PrGpuDevice* device, const PrDrawGlyphDecoderSet* glyphs) {
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoders = glyphs;
    PrDrawRenderer* renderer = nullptr;
    if (prDrawRendererCreateForDevice(device, &options, &renderer) == PrStatus_Ok)
        return renderer;
    prDrawRendererDestroy(renderer);
    return nullptr;
}

// Prepares `frame` for `play` and renders it into a texture of `extent` cleared to transparent, and reads it back into
// `rgba`. Writes the CPU's time preparing it and the device's time on its command buffer. Returns false if the render
// fails.
bool renderFrame(PrGpuDevice* device, PrDrawFrame* frame, const PrDrawPlay* play, PrUVec2 extent, uint8_t* rgba,
        double* prepareSeconds, double* gpuSeconds) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    PrGpuTexture texture{};
    if (prGpuTextureCreate(device, &desc, &texture) != PrStatus_Ok)
        return false;
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(device, nullptr, &commands)) {
        prGpuTextureRelease(device, texture);
        return false;
    }
    PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
    PrClockTime start = prClockNow(systemClock());
    bool ok = prDrawFramePrepare(frame, play, &target) == PrStatus_Ok;
    *prepareSeconds = (prClockNow(systemClock()) - start) / 1000;
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
    PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
    if (ok)
        prDrawFrameRender(frame, encoder, PrIVec2{0, 0});
    prGpuPassEnd(encoder);
    prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    *gpuSeconds = gpuSubmitAndWait(commands);
    PrPixels texels{rgba, size_t(extent.x) * 4, extent};
    gpuTextureRead(device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, texels);
    prGpuTextureRelease(device, texture);
    return ok;
}

} // namespace

DeviceRender* PR_NULLABLE deviceRenderCreate(const PrImageCodecSet* images, const PrCompressCodecSet* compress) {
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
        return nullptr;
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(device);
    PrTextureCache* textures = prTextureCacheCreate(&texturesDesc);
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(compress, textures),
        prDrawGlyphBitmapCreate(images, textures),
    };
    PrDrawGlyphDecoderSet* glyphs = prDrawGlyphDecoderSetCreate(decoders, 2);
    PrDrawRenderer* renderer = rendererOn(device, glyphs);
    if (renderer == nullptr) {
        prDrawGlyphDecoderSetDestroy(glyphs);
        prTextureCacheDestroy(textures);
        prGpuDeviceDestroy(device);
        return nullptr;
    }
    return new DeviceRender{device, textures, glyphs, renderer, prDrawFrameCreate(renderer), 0, 0};
}

void deviceRenderDestroy(DeviceRender* PR_NULLABLE render) {
    if (render == nullptr)
        return;
    // The renderer uses the glyph decoder, and the decoder uses the cache, so they are destroyed in that order.
    prDrawFrameDestroy(render->frame);
    prDrawRendererDestroy(render->renderer);
    prDrawGlyphDecoderSetDestroy(render->glyphs);
    prTextureCacheDestroy(render->textures);
    prGpuDeviceDestroy(render->device);
    delete render;
}

PrTextureCache* deviceRenderTextures(DeviceRender* render) {
    return render->textures;
}

PrDrawRenderer* deviceRenderRenderer(DeviceRender* render) {
    return render->renderer;
}

bool deviceRenderPixels(DeviceRender* render, const PrDrawPlay* play, PrUVec2 extent, uint8_t* rgba) {
    return renderFrame(render->device, render->frame, play, extent, rgba, &render->prepareSeconds, &render->gpuSeconds);
}

bool deviceRenderFresh(DeviceRender* render, const PrDrawPlay* play, PrUVec2 extent, uint8_t* rgba) {
    PrDrawRenderer* fresh = rendererOn(render->device, render->glyphs);
    if (fresh == nullptr)
        return false;
    PrDrawFrame* frame = prDrawFrameCreate(fresh);
    double prepareSeconds = 0;
    double gpuSeconds = 0;
    bool ok = renderFrame(render->device, frame, play, extent, rgba, &prepareSeconds, &gpuSeconds);
    prDrawFrameDestroy(frame);
    prDrawRendererDestroy(fresh);
    return ok;
}

const PrDrawPlan* PR_NULLABLE deviceRenderPlan(const DeviceRender* render) {
    return prDrawFramePlan(render->frame);
}

PrDrawStats deviceRenderStats(const DeviceRender* render) {
    return prDrawFrameStats(render->frame);
}

double deviceRenderGpuSeconds(const DeviceRender* render) {
    return render->gpuSeconds;
}

double deviceRenderPrepareSeconds(const DeviceRender* render) {
    return render->prepareSeconds;
}

} // namespace shell

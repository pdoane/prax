#include "tools/shell/device_render.h"

#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/svg_glyph.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_gpu.h"

using namespace harness;
using namespace pr;

namespace shell {

struct DeviceRender {
    PrGpuDevice* device;
    PrTextureCache* textures;
    PrDrawGlyphDecoder* glyphs; // decodes SVG and bitmap glyphs into textures of `textures`
    PrDrawRenderer* renderer;
    PrDrawFrame* frame;
    double gpuSeconds;          // the device's time on the command buffer of the last render
    double prepareSeconds;      // the CPU's time preparing the last render's frame
};

DeviceRender* PR_NULLABLE deviceRenderCreate(PrDrawRendererBackend backend, const PrImageCodecSet* images,
        const PrCompressCodecSet* compress) {
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
        return nullptr;
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(device);
    PrTextureCache* textures = prTextureCacheCreate(&texturesDesc);
    PrDrawGlyphDecoder* glyphs = prSvgGlyphDecoderCreate(images, compress, textures);
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoder = glyphs;
    PrDrawRenderer* renderer = nullptr;
    if (prDrawRendererCreate(backend, device, &options, &renderer) != PrStatus_Ok) {
        prDrawGlyphDecoderDestroy(glyphs);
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
    prDrawGlyphDecoderDestroy(render->glyphs);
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

bool deviceRenderPixels(DeviceRender* render, const PrDrawList* list, PrUVec2 extent, uint8_t* rgba) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    PrGpuTexture texture{};
    if (prGpuTextureCreate(render->device, &desc, &texture) != PrStatus_Ok)
        return false;
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(render->device, nullptr, &commands)) {
        prGpuTextureRelease(render->device, texture);
        return false;
    }
    PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
    PrClockTime start = prClockNow(systemClock());
    bool ok = prDrawFramePrepare(render->frame, list, &target) == PrStatus_Ok;
    render->prepareSeconds = (prClockNow(systemClock()) - start) / 1000;
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc pass = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
    PrGpuPass* encoder = prGpuPassBegin(commands, &pass);
    if (ok)
        prDrawFrameRender(render->frame, encoder, PrIVec2{0, 0});
    prGpuPassEnd(encoder);
    prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    render->gpuSeconds = gpuSubmitAndWait(commands);
    PrPixels texels{rgba, size_t(extent.x) * 4, extent};
    gpuTextureRead(render->device, texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0}, texels);
    prGpuTextureRelease(render->device, texture);
    return ok;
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

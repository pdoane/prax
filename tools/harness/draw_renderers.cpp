// The renderers of lib/draw, in their configurations (draw_renderers.h).

#include "tools/harness/draw_renderers.h"

#include "pr/compress_select.h"
#include "pr/draw_cpu.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_gpu.h"
#include "pr/draw_renderer_backend.h"
#include "pr/gpu_memory.h"
#include "pr/image_select.h"
#include "pr/task_select.h"
#include "pr/thread.h"

#include <cstring>
#include <vector>

namespace harness {

namespace {

PrCompressCodecSet* compressCodec;
PrImageCodecSet* imageCodec;

// The memory device that the renderers in memory share, the cache on that device, and the cache on the GPU device.
PrGpuDevice* memoryDevice;
PrTextureCache* memoryTextures;
PrTextureCache* deviceTextures;

// The threads that the CPU executor of `cpu-threads` draws a pass's bands on, with the thread that renders.
PrTaskPool* cpuThreads;

// The glyph decoders of the renderers on each texture cache, since a decoder draws images from one cache.
std::vector<PrDrawGlyphDecoderSet*> glyphDecoders;

// The renderers that pages draw their own content with on each device.
PrDrawRenderer* memoryContent;
PrDrawRenderer* deviceContent;

// Returns options of a renderer with decoders of bitmap and SVG glyphs, whose images realize in `textures`.
PrDrawRendererOptions optionsFor(PrTextureCache* textures) {
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(compressCodec, textures),
        prDrawGlyphBitmapCreate(imageCodec, textures),
    };
    glyphDecoders.push_back(prDrawGlyphDecoderSetCreate(decoders, 2));
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoders = glyphDecoders.back();
    return options;
}

// Returns a cache on `device` that packs as `pack` says. The cache has no task pool, so it realizes a source inside the
// ask, and a drawing has its images in its first render.
PrTextureCache* cacheOn(PrGpuDevice* device, PrTextureCachePack pack) {
    PrTextureCacheDesc desc = prTextureCacheDescDefault(device);
    desc.pack = pack;
    return prTextureCacheCreate(&desc);
}

// Adds the configuration of a renderer that runs `executor`, unless either fails to be created.
void add(std::vector<RendererConfig>& configs, const char* name, PrStatus created,
        PrDrawExecutor* PR_NULLABLE executor, const char* familyName, uint32_t family, PrTextureCache* textures,
        PrDrawRenderer* content) {
    if (created != PrStatus_Ok)
        return;
    PrDrawRendererOptions options = optionsFor(textures);
    PrDrawRenderer* renderer = nullptr;
    if (prDrawRendererCreate(executor, &options, &renderer) != PrStatus_Ok)
        return;
    configs.push_back(RendererConfig{
        .name = name,
        .renderer = renderer,
        .familyName = familyName,
        .family = family,
        .textures = textures,
        .content = content,
        .rasterizer = memoryContent,
        .rasterizerTextures = memoryTextures,
    });
}

} // namespace

std::vector<RendererConfig> createConfigs(PrGpuDevice* PR_NULLABLE device, PrTextureCachePack pack) {
    compressCodec = prCompressCodecSetCreateDefault();
    imageCodec = prImageCodecSetCreateDefault(compressCodec);
    memoryDevice = prGpuMemoryCreate(nullptr);
    memoryTextures = cacheOn(memoryDevice, pack);
    deviceTextures = device != nullptr ? cacheOn(device, pack) : nullptr;
    PrDrawExecutor* executor = nullptr;
    if (prDrawCpuCreate(memoryDevice, nullptr, &executor) == PrStatus_Ok)
        prDrawRendererCreate(executor, nullptr, &memoryContent);
    if (device != nullptr && prDrawGpuCreate(device, nullptr, &executor) == PrStatus_Ok)
        prDrawRendererCreate(executor, nullptr, &deviceContent);
    // Families in the order that the viewer's number keys choose them.
    std::vector<RendererConfig> configs;
    if (memoryContent != nullptr) {
        add(configs, "cpu", prDrawCpuCreate(memoryDevice, nullptr, &executor), executor, "cpu", 0,
            memoryTextures, memoryContent);
        // The same executor on a thread for each core, which measures what its bands and steps share.
        uint32_t cores = prThreadHardwareCount();
        cpuThreads = cores > 1 ? prTaskPoolCreate(PrTaskPoolBackend_Default, cores - 1) : nullptr;
        if (cpuThreads != nullptr) {
            PrDrawCpuOptions threads{.pool = cpuThreads};
            add(configs, "cpu-threads", prDrawCpuCreate(memoryDevice, &threads, &executor), executor, "cpu", 0,
                memoryTextures, memoryContent);
        }
    }
    if (deviceContent != nullptr) {
        // The GPU executor's default, then with every surface in a texture and a pass of its own, which measures what
        // packing surfaces saves.
        add(configs, "gpu", prDrawGpuCreate(device, nullptr, &executor), executor, "gpu", 1, deviceTextures,
            deviceContent);
        PrDrawGpuOptions own{.reference = PrDrawGpuReferenceFlag_OwnTextures};
        add(configs, "gpu-own", prDrawGpuCreate(device, &own, &executor), executor, "gpu", 1, deviceTextures,
            deviceContent);
    }
    return configs;
}

void trimConfigs() {
    if (memoryTextures != nullptr)
        prTextureCacheTrim(memoryTextures);
    if (deviceTextures != nullptr)
        prTextureCacheTrim(deviceTextures);
}

void destroyConfigs(std::vector<RendererConfig>& configs) {
    for (RendererConfig& config : configs)
        prDrawRendererDestroy(config.renderer);
    configs.clear();
    prTaskPoolDestroy(cpuThreads);
    cpuThreads = nullptr;
    for (PrDrawGlyphDecoderSet* decoders : glyphDecoders)
        prDrawGlyphDecoderSetDestroy(decoders);
    glyphDecoders.clear();
    prDrawRendererDestroy(memoryContent);
    prDrawRendererDestroy(deviceContent);
    memoryContent = nullptr;
    deviceContent = nullptr;
    prTextureCacheDestroy(memoryTextures);
    prTextureCacheDestroy(deviceTextures);
    prGpuDeviceDestroy(memoryDevice);
    memoryTextures = nullptr;
    deviceTextures = nullptr;
    memoryDevice = nullptr;
    prImageCodecSetDestroy(imageCodec);
    prCompressCodecSetDestroy(compressCodec);
    imageCodec = nullptr;
    compressCodec = nullptr;
}

uint32_t defaultConfig(const std::vector<RendererConfig>& configs) {
    for (uint32_t b = 0; b < uint32_t(configs.size()); ++b)
        if (std::strcmp(configs[b].familyName, "gpu") == 0)
            return b;
    return 0;
}

uint32_t familyCount(const std::vector<RendererConfig>& configs) {
    return configs.empty() ? 0 : configs.back().family + 1;
}

uint32_t nextInFamily(const std::vector<RendererConfig>& configs, uint32_t index) {
    uint32_t family = configs[index].family;
    if (index + 1 < configs.size() && configs[index + 1].family == family)
        return index + 1;
    while (index > 0 && configs[index - 1].family == family)
        --index;
    return index;
}

PrDrawFrame* PR_NONNULL frameFor(PrDrawFrame* PR_NULLABLE& frame, PrDrawRenderer* PR_NULLABLE& madeBy,
        PrDrawRenderer* PR_NONNULL renderer) {
    if (frame != nullptr && madeBy != renderer) {
        prDrawFrameDestroy(frame);
        frame = nullptr;
    }
    if (frame == nullptr) {
        frame = prDrawFrameCreate(renderer);
        madeBy = renderer;
    }
    return frame;
}

} // namespace harness

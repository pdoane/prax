// Pictures in planes of Y'CbCr: their conversion to R'G'B', and their resolve into RGB textures.

#include "pr/texture_ycbcr.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/memory.h"
#include "pr/raw_array.h"

#include "texture/src/kTextureYcbcrShaders.h"

namespace pr_impl {

// The resolver's pipeline for targets of a format, or zero if the device cannot render to the format.
struct TextureYcbcrPipeline {
    PrGpuFormat format;
    PrGpuPipeline pipeline;
};

struct TextureYcbcrResolver {
    PrGpuDevice* device;
    bool loaded;                            // the library was created, or creating it failed
    PrGpuShaderLibrary* PR_NULLABLE library;
    PrGpuSampler sampler;
    RawArray<TextureYcbcrPipeline> pipelines;
};

namespace {

// The arguments of the resolve's shader (texture_ycbcr.slang).
struct ResolveArguments {
    float rows[12];
    PrVec2 chromaScale;
    PrVec2 chromaShift;
    uint32_t planes;
    uint32_t _pad[3];
};
static_assert(kTextureYcbcrShadersUniformBytes == 0 || sizeof(ResolveArguments) == kTextureYcbcrShadersUniformBytes);

// Returns the pipeline that renders into targets of `format`, made the first time that one is resolved into.
PrGpuPipeline pipelineFor(TextureYcbcrResolver& r, PrGpuFormat format) {
    for (const TextureYcbcrPipeline& held : r.pipelines) {
        if (held.format == format)
            return held.pipeline;
    }
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(r.library);
    desc.vertex = "wholeVertex";
    desc.fragment = "resolvePixel";
    desc.formats.colorCount = 1;
    desc.formats.color[0] = format;
    desc.name = "ycbcr resolve";
    PrGpuPipeline pipeline{};
    prGpuPipelineCreateGraphics(r.device, &desc, &pipeline);
    r.pipelines.push(TextureYcbcrPipeline{.format = format, .pipeline = pipeline});
    return pipeline;
}

// Creates the library and the sampler on the first resolve. Returns false if the device takes none of the shaders.
bool load(TextureYcbcrResolver& r) {
    if (!r.loaded) {
        r.loaded = true;
        PrGpuShaderLibrary* library = nullptr;
        if (prGpuShaderLibraryCreate(r.device, kTextureYcbcrShaders, sizeof(kTextureYcbcrShaders), &library) !=
                PrStatus_Ok)
            return false;
        PrGpuSamplerDesc linear = prGpuSamplerDescDefault(PrGpuFilter_Linear, PrGpuAddress_Clamp);
        if (prGpuSamplerIntern(r.device, &linear, &r.sampler) != PrStatus_Ok) {
            prGpuShaderLibraryDestroy(library);
            return false;
        }
        r.library = library;
    }
    return r.library != nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrTextureYcbcrResolver : TextureYcbcrResolver {};

void prTextureYcbcrMatrix(const PrColorYcbcr* ycbcr, float out[PR_NONNULL 12]) {
    prColorYcbcrMatrix(ycbcr, ycbcr->bitDepth > 8 ? 16 : 8, out);
}

PrTextureYcbcrResolver* prTextureYcbcrResolverCreate(PrGpuDevice* device) {
    PrTextureYcbcrResolver* resolver = allocZeroed<PrTextureYcbcrResolver>();
    resolver->device = device;
    return resolver;
}

void prTextureYcbcrResolverDestroy(PrTextureYcbcrResolver* PR_NULLABLE resolver) {
    if (resolver == nullptr)
        return;
    for (const TextureYcbcrPipeline& held : resolver->pipelines)
        prGpuPipelineRelease(resolver->device, held.pipeline);
    resolver->pipelines.reset();
    prGpuShaderLibraryDestroy(resolver->library);
    prMemoryFree(resolver);
}

PrStatus prTextureYcbcrResolve(PrTextureYcbcrResolver* resolver, const PrTextureView* texture, PrGpuTexture target) {
    TextureYcbcrResolver& r = *resolver;
    PrGpuDevice* device = r.device;
    if (prGpuDeviceIsLost(device))
        return PrStatus_Lost;
    if (!load(r))
        return PrStatus_NotSupported;
    PrGpuTextureDesc targetDesc = prGpuTextureDesc(device, target);
    PrGpuPipeline pipeline = pipelineFor(r, targetDesc.format);
    if (pipeline.id == 0)
        return PrStatus_NotSupported;
    PrGpuFormat format = prGpuTextureDesc(device, texture->texture).format;
    uint32_t planes = prGpuFormatPlaneCount(format);
    PR_ASSERT(prGpuFormatFamily(format) == PrGpuFormatFamily_Planar);
    PrGpuTexture luma = prGpuTexturePlane(device, texture->texture, 0);
    PrGpuTexture chroma = prGpuTexturePlane(device, texture->texture, 1);
    PrGpuTexture chromaR = planes == 3 ? prGpuTexturePlane(device, texture->texture, 2) : chroma;
    PR_ASSERT((prGpuTextureExtent(device, texture->texture) ==
        PrUVec2{targetDesc.extent.width, targetDesc.extent.height}));
    ResolveArguments arguments{};
    const PrColorYcbcr& ycbcr = texture->ycbcr;
    prTextureYcbcrMatrix(&ycbcr, arguments.rows);
    arguments.chromaScale = PrVec2{1.0f / float(1u << ycbcr.subsamplingX), 1.0f / float(1u << ycbcr.subsamplingY)};
    arguments.chromaShift = prColorYcbcrChromaShift(&ycbcr);
    arguments.planes = planes;

    PrGpuCommands* commands = prGpuCommandsBeginDeviceWork(device);
    if (commands == nullptr)
        return PrStatus_Lost;
    PrGpuSubresources first{.levels = 1};
    prGpuCommandsTextureBarrier(commands, target, first, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc passDesc = prGpuPassDescColor(target, PrGpuLoad_Discard, PrColor{});
    PrGpuPass* pass = prGpuPassBegin(commands, &passDesc);
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetUniforms(commands, &arguments, sizeof(arguments));
    prGpuCommandsSetTexture(commands, 0, luma, r.sampler);
    prGpuCommandsSetTexture(commands, 1, chroma, r.sampler);
    prGpuCommandsSetTexture(commands, 2, chromaR, r.sampler);
    prGpuPassDraw(pass, 3, 1, 0, 0);
    prGpuPassEnd(pass);
    prGpuCommandsTextureBarrier(commands, target, first, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    prGpuCommandsEndDeviceWork(commands);
    return PrStatus_Ok;
}

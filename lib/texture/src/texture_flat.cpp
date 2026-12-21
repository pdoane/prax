// Flat textures: views of array layers, resolves of pictures of Y'CbCr, and copies, each made once and shared.

#include "pr/texture_flat.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/texture_ycbcr.h"

#include "texture/src/kTextureFlatShaders.h"

namespace pr_impl {

// What a copy holds: the texels of a view of its source, as an ask asks for them.
PR_NO_PADDING_BEGIN
struct FlatCopy {
    uint64_t changes;
    PrRect region;
    PrUVec2 extent;
    float limit;
    uint32_t levels;
    uint32_t cubic;
    uint32_t parts;
    float cutsX[2];
    float cutsY[2];
};
PR_NO_PADDING_END

// A texture that the set made from a texture's layer, and the references that consumers hold to it. A copy holds a
// reference to the plain flat texture that it was copied from, which it returns with its last.
struct TextureFlat {
    PrGpuTexture source;            // which the set holds a reference to, so that no other texture takes its id
    uint32_t layer;
    bool copy;
    FlatCopy held;
    PrGpuTexture plain;             // of a copy
    PrGpuTexture flat;
    uint32_t references;
};

// The pipeline of copies into targets of a format, or zero if the device cannot render to the format.
struct FlatPipeline {
    PrGpuFormat format;
    PrGpuPipeline pipeline;
};

struct TextureFlats {
    PrGpuDevice* device;
    PrTextureYcbcrResolver* PR_NULLABLE resolver;  // made on the first picture of Y'CbCr
    bool loaded;                                   // the copies' library was created, or creating it failed
    PrGpuShaderLibrary* PR_NULLABLE library;
    PrGpuSampler sampler;
    RawArray<FlatPipeline> pipelines;
    RawArray<TextureFlat> flats;
};

namespace {

// The arguments of the copy's shader (texture_flat.slang).
struct CopyArguments {
    PrRect region;
    PrRect texels;
    PrVec2 scale;
    float limit;
    uint32_t alpha;
    uint32_t cubic;
    uint32_t _pad[3];
};
static_assert(kTextureFlatShadersUniformBytes == 0 || sizeof(CopyArguments) == kTextureFlatShadersUniformBytes);

bool planar(const PrTextureView& view) {
    return prGpuFormatFamily(view.format) == PrGpuFormatFamily_Planar;
}

// Returns true if a format's texels can hold more than 8 bits a channel, or values past 1.
bool deep(PrGpuFormat format) {
    if (format >= PrGpuFormat_R16 && format <= PrGpuFormat_Rgba32F)
        return true;
    switch (format) {
        case PrGpuFormat_Rgb10A2:
        case PrGpuFormat_Bgr10A2:
        case PrGpuFormat_Rg11B10F:
        case PrGpuFormat_Rgb9E5F:
        case PrGpuFormat_Bc6HUfloat:
        case PrGpuFormat_Bc6HSfloat:
            return true;
        default:
            return prGpuFormatFamily(format) == PrGpuFormatFamily_AstcHdr;
    }
}

// Returns true if a format's texels may be brighter than `limit`.
bool passes(PrGpuFormat format, float limit) {
    return limit > 0 && (limit < 1 || deep(format));
}

// Returns true if the view's picture, as `ask` asks for it, is a copy.
bool copied(const PrTextureView& view, const PrTextureFlatAsk* PR_NULLABLE ask) {
    if (view.alpha == PrTextureAlpha_Straight)
        return true;
    return ask != nullptr && (!prRectIsEmpty(ask->region) || passes(view.format, ask->limit));
}

PrGpuFormat copyFormat(PrGpuFormat format) {
    if (prGpuFormatFamily(format) == PrGpuFormatFamily_Planar)
        return PrGpuFormat_Rgba8;
    if (deep(format))
        return PrGpuFormat_Rgba16F;
    return prGpuFormatIsSrgb(format) ? PrGpuFormat_Rgba8Srgb : PrGpuFormat_Rgba8;
}

// Makes the flat texture of a picture that is not its texture: a view of its layer, or its resolve.
PrStatus makePlain(TextureFlats& s, const PrTextureView& view, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    if (prGpuDeviceIsLost(s.device))
        return PrStatus_Lost;
    if (!planar(view)) {
        PrGpuTextureDesc desc = prGpuTextureDesc(s.device, view.texture);
        PrGpuTextureViewDesc layer{
            .kind = PrGpuTextureKind_2d,
            .subresources = {.firstLevel = 0, .levels = desc.levels, .firstLayer = uint16_t(view.layer), .layers = 1},
        };
        return prGpuTextureCreateView(s.device, view.texture, &layer, out);
    }
    if (s.resolver == nullptr)
        s.resolver = prTextureYcbcrResolverCreate(s.device);
    PrUVec2 extent = prGpuTextureExtent(s.device, view.texture);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    desc.name = "flat picture";
    PrGpuTexture resolved{};
    PrStatus status = prGpuTextureCreate(s.device, &desc, &resolved);
    if (status != PrStatus_Ok)
        return status;
    status = prTextureYcbcrResolve(s.resolver, &view, resolved);
    if (status != PrStatus_Ok) {
        prGpuTextureRelease(s.device, resolved);
        return status;
    }
    *out = resolved;
    return PrStatus_Ok;
}

// Takes a reference to the picture's texels as they are: its texture, or a view of its layer or its resolve.
PrStatus takePlain(TextureFlats& s, const PrTextureView& view, PrGpuTexture* out) {
    // A 2D texture of one plane is its own flat texture.
    if (!planar(view) && prGpuTextureDesc(s.device, view.texture).kind == PrGpuTextureKind_2d) {
        prGpuTextureRetain(s.device, view.texture);
        *out = view.texture;
        return PrStatus_Ok;
    }
    uint32_t layer = planar(view) ? 0 : view.layer;
    for (TextureFlat& f : s.flats) {
        if (!f.copy && f.source.id == view.texture.id && f.layer == layer) {
            ++f.references;
            *out = f.flat;
            return PrStatus_Ok;
        }
    }
    PrGpuTexture made{};
    PrStatus status = makePlain(s, view, &made);
    if (status != PrStatus_Ok)
        return status;
    prGpuTextureRetain(s.device, view.texture);
    s.flats.push(TextureFlat{.source = view.texture, .layer = layer, .flat = made, .references = 1});
    *out = made;
    return PrStatus_Ok;
}

// Returns the pipeline that copies into targets of `format`, made the first time that one is copied into, after the
// library and the sampler on the first copy. Returns zero if the device takes none of the shaders.
PrGpuPipeline pipelineFor(TextureFlats& s, PrGpuFormat format) {
    if (!s.loaded) {
        s.loaded = true;
        PrGpuShaderLibrary* library = nullptr;
        PrGpuSamplerDesc nearest = prGpuSamplerDescDefault(PrGpuFilter_Nearest, PrGpuAddress_Clamp);
        if (prGpuShaderLibraryCreate(s.device, kTextureFlatShaders, sizeof(kTextureFlatShaders), &library) !=
                PrStatus_Ok)
            return PrGpuPipeline{};
        if (prGpuSamplerIntern(s.device, &nearest, &s.sampler) != PrStatus_Ok) {
            prGpuShaderLibraryDestroy(library);
            return PrGpuPipeline{};
        }
        s.library = library;
    }
    if (s.library == nullptr)
        return PrGpuPipeline{};
    for (const FlatPipeline& held : s.pipelines) {
        if (held.format == format)
            return held.pipeline;
    }
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(s.library);
    desc.vertex = "wholeVertex";
    desc.fragment = "copyPixel";
    desc.formats.colorCount = 1;
    desc.formats.color[0] = format;
    desc.name = "flat copy";
    PrGpuPipeline pipeline{};
    prGpuPipelineCreateGraphics(s.device, &desc, &pipeline);
    s.pipelines.push(FlatPipeline{.format = format, .pipeline = pipeline});
    return pipeline;
}

// The parts along an axis of a region from `from` to `to` cut at `cuts`: the first texel of each and its count, and
// where its cell places it in a copy in parts.
struct PartAxis {
    float first[3];
    float count[3];
    float start[3];
    float extent;
};

PartAxis partAxis(float from, float to, const float cuts[2]) {
    constexpr float kGutter = float(kPrTextureFlatPartGutter);
    constexpr float kAlign = float(kPrTextureFlatPartGutter / 2);
    const float edges[4] = {from, prF32Clamp(cuts[0], from, to), prF32Clamp(cuts[1], prF32Clamp(cuts[0], from, to), to), to};
    PartAxis a{};
    float at = kGutter;
    for (uint32_t i = 0; i < 3; ++i) {
        a.first[i] = prF32Floor(edges[i]);
        a.count[i] = edges[i + 1] > edges[i] ? prF32Ceil(edges[i + 1]) - a.first[i] : 0;
        a.start[i] = at;
        // The next cell's gutter starts past this one's, at a multiple of every level's texel but the last's.
        at = prF32Ceil((at + a.count[i] + 2 * kGutter) / kAlign) * kAlign;
    }
    a.extent = a.start[2] + a.count[2] + kGutter;
    return a;
}

// Makes a copy of `plain`, the picture's texels as they are, as `held` asks for it.
PrStatus makeCopy(TextureFlats& s, const PrTextureView& view, PrGpuTexture plain, const FlatCopy& held, PrGpuTexture* out) {
    *out = PrGpuTexture{};
    PrGpuFormat format = copyFormat(view.format);
    PrGpuPipeline pipeline = pipelineFor(s, format);
    if (pipeline.id == 0)
        return PrStatus_NotSupported;
    PrUVec2 size = prGpuTextureExtent(s.device, plain);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, held.extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    if (held.levels != 0) {
        desc.levels = prGpuMipLevels(held.extent);
        if (held.parts != 0 && desc.levels > kPrTextureFlatPartLevels)
            desc.levels = kPrTextureFlatPartLevels;
    }
    desc.name = "flat copy";
    PrGpuTexture made{};
    PrStatus status = prGpuTextureCreate(s.device, &desc, &made);
    if (status != PrStatus_Ok)
        return status;
    PrRect texels{
        prF32Max(prF32Floor(held.region.left), 0), prF32Max(prF32Floor(held.region.top), 0),
        prF32Min(prF32Ceil(held.region.right), float(size.x)), prF32Min(prF32Ceil(held.region.bottom), float(size.y)),
    };
    CopyArguments arguments{
        .region = held.region,
        .texels = texels,
        .scale =
            PrVec2{prRectWidth(held.region) / float(held.extent.x), prRectHeight(held.region) / float(held.extent.y)},
        .limit = passes(view.format, held.limit) ? held.limit : 0,
        .alpha = view.alpha,
        .cubic = held.cubic,
    };
    PrGpuCommands* commands = prGpuCommandsBeginDeviceWork(s.device);
    if (commands == nullptr) {
        prGpuTextureRelease(s.device, made);
        return PrStatus_Lost;
    }
    PrGpuSubresources first{.levels = 1};
    prGpuCommandsTextureBarrier(commands, made, first, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_ColorAttachment);
    PrGpuPassDesc passDesc = prGpuPassDescColor(made, held.parts != 0 ? PrGpuLoad_Clear : PrGpuLoad_Discard, PrColor{});
    PrGpuPass* pass = prGpuPassBegin(commands, &passDesc);
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetTexture(commands, 0, plain, s.sampler);
    if (held.parts == 0) {
        prGpuCommandsSetUniforms(commands, &arguments, sizeof(arguments));
        prGpuPassDraw(pass, 3, 1, 0, 0);
    } else {
        // Each part's cell, its texels at their own and its gutter their edge's, as the copy's clamp to them extends
        // them.
        PartAxis x = partAxis(held.region.left, held.region.right, held.cutsX);
        PartAxis y = partAxis(held.region.top, held.region.bottom, held.cutsY);
        constexpr float kGutter = float(kPrTextureFlatPartGutter);
        for (uint32_t row = 0; row < 3; ++row) {
            for (uint32_t column = 0; column < 3; ++column) {
                if (x.count[column] == 0 || y.count[row] == 0)
                    continue;
                PrRect cell{
                    x.start[column] - kGutter, y.start[row] - kGutter,
                    x.start[column] + x.count[column] + kGutter, y.start[row] + y.count[row] + kGutter,
                };
                CopyArguments part = arguments;
                part.region = PrRect{
                    x.first[column] - x.start[column], y.first[row] - y.start[row],
                    x.first[column] + x.count[column], y.first[row] + y.count[row],
                };
                part.texels = PrRect{
                    prF32Max(x.first[column], 0), prF32Max(y.first[row], 0),
                    prF32Min(x.first[column] + x.count[column], float(size.x)),
                    prF32Min(y.first[row] + y.count[row], float(size.y)),
                };
                part.scale = PrVec2{1, 1};
                prGpuPassSetViewport(pass, cell, 0, 1);
                prGpuPassSetScissor(pass,
                    PrIRect{int32_t(cell.left), int32_t(cell.top), int32_t(cell.right), int32_t(cell.bottom)});
                prGpuCommandsSetUniforms(commands, &part, sizeof(part));
                prGpuPassDraw(pass, 3, 1, 0, 0);
            }
        }
    }
    prGpuPassEnd(pass);
    if (desc.levels > 1)
        prGpuCommandsGenerateMipmaps(commands, made, PrGpuAccessFlag_ColorAttachment);
    else
        prGpuCommandsTextureBarrier(commands, made, first, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_ShaderRead);
    prGpuCommandsEndDeviceWork(commands);
    *out = made;
    return PrStatus_Ok;
}

// Returns a reference to a flat texture. The last return of a texture that the set made frees it, and a copy's returns
// the plain flat texture that it was copied from.
void returnFlat(TextureFlats& s, PrGpuTexture flat) {
    if (flat.id == 0)
        return;
    for (uint32_t i = 0; i < s.flats.count; ++i) {
        TextureFlat& f = s.flats.data[i];
        if (f.flat.id != flat.id)
            continue;
        if (--f.references == 0) {
            TextureFlat gone = f;
            f = s.flats.last();
            s.flats.pop();
            prGpuTextureRelease(s.device, gone.flat);
            prGpuTextureRelease(s.device, gone.source);
            if (gone.copy)
                returnFlat(s, gone.plain);
        }
        return;
    }
    // A texture that the set did not make is its own flat texture.
    prGpuTextureRelease(s.device, flat);
}

// Takes a reference to a copy of the picture as `ask` asks for it.
PrStatus takeCopy(TextureFlats& s, const PrTextureView& view, const PrTextureFlatAsk* PR_NULLABLE ask, PrGpuTexture* out) {
    PrUVec2 size = planar(view) ? prGpuTextureExtent(s.device, view.texture) : view.extent;
    FlatCopy held{.changes = view.changes, .region = PrRect{0, 0, float(size.x), float(size.y)}, .extent = size};
    if (ask != nullptr) {
        if (!prRectIsEmpty(ask->region)) {
            held.region = ask->region;
            held.extent = PrUVec2{ask->extent.x > 0 ? ask->extent.x : 1, ask->extent.y > 0 ? ask->extent.y : 1};
        }
        held.limit = passes(view.format, ask->limit) ? ask->limit : 0;
        held.levels = ask->levels ? 1 : 0;
        held.cubic = ask->cubic && !prRectIsEmpty(ask->region) ? 1 : 0;
        if (ask->parts && !prRectIsEmpty(ask->region)) {
            held.cubic = 0;
            held.parts = 1;
            prMemCopy(held.cutsX, ask->cutsX, sizeof(held.cutsX));
            prMemCopy(held.cutsY, ask->cutsY, sizeof(held.cutsY));
            float shiftX[3];
            float shiftY[3];
            prTextureFlatPlaceParts(ask, shiftX, shiftY, &held.extent);
        }
    }
    uint32_t layer = planar(view) ? 0 : view.layer;
    for (TextureFlat& f : s.flats) {
        if (f.copy && f.source.id == view.texture.id && f.layer == layer && prMemEquals(&f.held, &held, sizeof(held))) {
            ++f.references;
            *out = f.flat;
            return PrStatus_Ok;
        }
    }
    PrGpuTexture plain{};
    PrStatus status = takePlain(s, view, &plain);
    if (status != PrStatus_Ok)
        return status;
    PrGpuTexture made{};
    status = makeCopy(s, view, plain, held, &made);
    if (status != PrStatus_Ok) {
        returnFlat(s, plain);
        return status;
    }
    prGpuTextureRetain(s.device, view.texture);
    s.flats.push(TextureFlat{
        .source = view.texture,
        .layer = layer,
        .copy = true,
        .held = held,
        .plain = plain,
        .flat = made,
        .references = 1,
    });
    *out = made;
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrTextureFlats : TextureFlats {};

PrTextureFlats* prTextureFlatsCreate(PrGpuDevice* device) {
    PrTextureFlats* flats = allocZeroed<PrTextureFlats>();
    flats->device = device;
    return flats;
}

void prTextureFlatsDestroy(PrTextureFlats* PR_NULLABLE flats) {
    if (flats == nullptr)
        return;
    PR_ASSERT(flats->flats.count == 0 && "every flat texture is returned before its set is destroyed");
    flats->flats.reset();
    for (const FlatPipeline& held : flats->pipelines)
        prGpuPipelineRelease(flats->device, held.pipeline);
    flats->pipelines.reset();
    prGpuShaderLibraryDestroy(flats->library);
    prTextureYcbcrResolverDestroy(flats->resolver);
    prMemoryFree(flats);
}

PrStatus prTextureFlatsTake(PrTextureFlats* flats, const PrTextureView* view, const PrTextureFlatAsk* PR_NULLABLE ask,
        PrGpuTexture* out) {
    TextureFlats& s = *flats;
    *out = PrGpuTexture{};
    if (view->texture.id == 0)
        return PrStatus_Ok;
    if (prGpuDeviceIsLost(s.device))
        return PrStatus_Lost;
    return copied(*view, ask) ? takeCopy(s, *view, ask, out) : takePlain(s, *view, out);
}

void prTextureFlatsReturn(PrTextureFlats* flats, PrGpuTexture flat) {
    returnFlat(*flats, flat);
}

void prTextureFlatPlaceParts(const PrTextureFlatAsk* ask, float* shiftX, float* shiftY, PrUVec2* extent) {
    PartAxis x = partAxis(ask->region.left, ask->region.right, ask->cutsX);
    PartAxis y = partAxis(ask->region.top, ask->region.bottom, ask->cutsY);
    for (uint32_t i = 0; i < 3; ++i) {
        shiftX[i] = x.start[i] - x.first[i];
        shiftY[i] = y.start[i] - y.first[i];
    }
    *extent = PrUVec2{uint32_t(x.extent), uint32_t(y.extent)};
}

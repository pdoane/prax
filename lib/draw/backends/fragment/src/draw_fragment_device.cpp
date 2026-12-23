// The fragment renderer's work on a GPU device.
//
// A frame's data, every array of its records, goes into the stream of the command buffer that prepares it, as one
// allocation, and the shaders read each array from its offset there (draw_fragment.slang). Instances and records name
// textures by their index in the frame's table. On a device with bindless, the table is an array of texture handles, so
// that any instance can read any texture. On a device of slots alone, the shaders compiled for slots read the data
// through Buffer slot 0, and each kind of texture that an instance reads has a Texture slot of its own (FragmentSlot),
// with an Image paint's sampler beside its texture, so a run of instances is split into a draw for each run of them
// that reads one texture and one sampler in each slot. A pass draws its instances as instanced strips. It issues one
// draw for each run of instances that either all read the destination or all do not, with a pipeline for its target's
// format and that mode. A run that blends over the destination draws with the pipeline of its instances' class
// (FragmentClass), whose shader holds only the code that they need, and the builder orders a pass's instances so that
// instances of one class form runs. Where the device's reads of the target are not ordered within a draw, a run that
// reads the destination is drawn in batches of instances that cover disjoint pixels.
//
// The textures that the frames request are the renderer's own, and rest in the accesses of shader reads. Layers come
// from a pool. The queue executes the commands that read a returned layer before those of the frame that takes it next,
// and a pass into a layer begins with a barrier, so a layer is free as soon as its frame returns it.
//
// A kept layer (FragmentLayer::kept) is taken from the pool and never returned: once its frame has drawn it, its
// texture joins the renderer's own textures under the layer's number, where later builds of the same frame find it,
// until the frame releases it. A frame is prepared again only once its last command buffer was submitted or cancelled,
// and the pass that draws the layer ends with a barrier into the accesses of fragment reads, so a build that reads a
// kept layer runs after the work that drew it and sees what it drew. The device keeps a released texture until the work
// that reads it is done (pr/gpu.h).

#include "draw/backends/fragment/src/draw_fragment_device.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/texture_ycbcr.h"

#include "draw/backends/fragment/src/kDrawFragmentShaders.h"
#include "draw/backends/fragment/src/kDrawFragmentSlotShaders.h"

namespace pr_impl {

// How a pipeline draws: painting blended over the destination by the entry point of an instance class (FragmentClass),
// painting added to the destination by such an entry point (FragmentInstanceFlag_Adds), painting that reads the
// destination from the target, a filter step that replaces the destination, painting that reads the destination from a
// snapshot of the layer, or painting that replaces the destination (FragmentInstanceFlag_Writes).
enum {
    FragmentMode_Blend,
    FragmentMode_Add,
    FragmentMode_Read,
    FragmentMode_Filter,
    FragmentMode_Snapshot,
    FragmentMode_Write,
    FragmentMode_Count,
};
typedef uint8_t FragmentMode;

// The entry points of the modes, and of each class for Blend and Add.
constexpr const char* kFragmentEntries[FragmentMode_Count] = {
    "fragmentShade",
    "fragmentShade",
    "fragmentBlend",
    "filterStep",
    "fragmentBlendSnapshot",
    "fragmentShade",
};
constexpr const char* kFragmentClassEntries[FragmentClass_Count] = {
    "fragmentShade",
    "fragmentShadeBasic",
    "fragmentShadeLayer",
    "fragmentShadeImage",
    "fragmentShadeRound",
    "fragmentShadeShadow",
    "fragmentShadeBasicClipped",
    "fragmentShadeLayerClipped",
    "fragmentShadeImageClipped",
    "fragmentShadeRoundClipped",
    "fragmentShadeShadowClipped",
    "fragmentShadeBasic",
};

// The entry point of each filter operation (FragmentFilterOp), which holds only that operation's code, or null for the
// operations that the general entry point carries out. Morphology, convolution, turbulence, displacement and lighting
// share the general one.
constexpr const char* kFragmentFilterOpEntries[] = {
    "filterOffset",
    "filterFlood",
    "filterColorMatrix",
    "filterTransfer",
    "filterComposite",
    "filterArithmetic",
    "filterBlur",
    "filterBlur",
    "filterReduce",
    "filterExpand",
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    "filterTile",
    "filterAlpha",
    "filterAlphaRed",
    "filterDropShadow",
    "filterInverseAlpha",
    "filterColorize",
    "filterOver",
    "filterAtop",
    "filterMask",
    nullptr,
    nullptr,
    "filterMix",
    "filterConvert",
    "filterBlurShadow",
};
static_assert(countOf(kFragmentFilterOpEntries) == FragmentFilterOp_BlurShadow + 1);

struct FragmentPipeline {
    PrGpuFormat format;
    FragmentMode mode;
    uint32_t variant;               // Blend: the FragmentClass whose entry point it runs; Filter: a FragmentFilterEntry
    PrGpuPipeline pipeline;
};

// A texture that a frame's requests created, or the texture of a kept layer.
struct FragmentOwnTexture {
    uint32_t id;                    // the texture's number in the frames' requests
    PrGpuTexture texture;
};

// The granularity of a pooled layer's size, so that frames of similar sizes reuse layers, and the number of prepares
// for which a pooled layer stays unused before it is destroyed.
constexpr uint32_t kLayerGranule = 64;
constexpr uint64_t kLayerIdlePrepares = 8;

// A layer texture that the renderer keeps between frames, or a free slot in the pool if it has no texture.
struct FragmentPooledLayer {
    PrGpuTexture texture;
    uint32_t width;
    uint32_t height;
    PrGpuFormat format;
    bool exact;                     // made for a layer whose texture is exactly its extent
    bool mipmapped;
    uint64_t lastUsed;              // the prepare that last used the texture
    bool taken;                     // currently a layer of a frame
};

// The frame's arrays, in the order of the shaders' FrameParts.
enum {
    FragmentPart_Instances,
    FragmentPart_Clips,
    FragmentPart_Paints,
    FragmentPart_ClipShapes,
    FragmentPart_Shapes,
    FragmentPart_Values,
    FragmentPart_RampColors,
    FragmentPart_Coverage,
    FragmentPart_Tiles,
    FragmentPart_Pieces,
    FragmentPart_Maps,
    FragmentPart_MapData,
    FragmentPart_MapIndices,
    FragmentPart_Table,
    FragmentPart_Entries,
    FragmentPart_Filters,
    FragmentPart_FilterData,
    FragmentPart_RampPieces,
    FragmentPart_RampTables,
    FragmentPart_RampCells,
    FragmentPart_Count,
};
typedef uint32_t FragmentPart;

// The uniforms of a frame's draws: each array's offset in the buffer that holds the frame's data, the samplers, and
// that buffer. The shaders read the arrays as arrays of 4-vectors, as root data's arrays are (pr/gpu.slang). Through
// slots, the offsets are from where the data is bound, and the samplers and the buffer are unused: each draw binds the
// sampler of its Image paints beside their texture.
struct FragmentUniforms {
    uint32_t parts[FragmentPart_Count];   // by FragmentPart, in bytes
    uint32_t samplers[kFragmentSamplers];
    uint32_t data;
    uint32_t _pad[3];
};
static_assert(FragmentPart_Count % 4 == 0 && kFragmentSamplers % 4 == 0);

// The push data of each draw: the pass's target, its top left in the target's pixels and its size; the offset from a
// pixel of the pass's attachment to the target's pixel; the filter step; and the draw's first instance.
struct FragmentPush {
    float into[4];
    float origin[2];
    uint32_t filter;
    uint32_t first;
};

// The resources that a prepared frame draws with until it is prepared again or released.
struct FragmentFrameState {
    const FragmentFrame* frame;
    FragmentUniforms uniforms;
    PrGpuBuffer data;                  // the buffer of the frame's data and its offset there, bound to Buffer slot 0
    uint64_t dataOffset;
    bool prepared;
    RawArray<PrGpuTexture> textures;   // the frame's table, by index, zero for a texture that is gone

    // For each of the frame's layers, the index in the pool of its texture or of its atlas's, or kArrayMissing if not
    // from the pool.
    RawArray<uint32_t> layers;

    // For each of the frame's layers, its texture if it is not the pool's: the host's texture, or the texture of a kept
    // layer. Zero for a layer from the pool.
    RawArray<PrGpuTexture> heldLayers;

    KeyIndex layerIds;                 // the frame's layers, by their textures

    // The textures that the host's textures of Y'CbCr were resolved into for the frame's last prepare, which the work
    // that read them keeps alive.
    RawArray<PrGpuTexture> resolved;
};

struct FragmentDevice {
    PrGpuDevice* device;
    PrGpuShaderLibrary* library;
    bool targetReads;               // the device reads the target (PrGpuFeatureFlag_TargetReads)
    bool orderedReads;              // the device's reads of the target are ordered within a draw
    bool border;                    // the device's samplers address by Border (PrGpuFeatureFlag_BorderAddress)
    bool slots;                     // the device has no bindless, so the shaders read through slots
    PrGpuTexture blank;             // slots: a transparent texel, bound to the slots that a draw leaves empty
    uint32_t samplers[kFragmentSamplers];
    RawArray<FragmentPipeline> pipelines;
    RawArray<FragmentOwnTexture> textures;
    KeyIndex textureIds;            // `textures`, by id
    RawArray<FragmentFrameState> frames;
    RawArray<FragmentPooledLayer> pool;
    uint64_t prepares;
    PrTextureYcbcrResolver* PR_NULLABLE resolver;   // made on the first texture of Y'CbCr that a frame resolves

    // Scratch for takeLayers: the frame's layers and atlases from the pool, by their first pass and by their last, and
    // the pool's index of each atlas's texture.
    RawArray<uint32_t> spans;
    RawArray<uint32_t> ending;
    RawArray<uint32_t> atlases;
};

namespace {

PrGpuFormat gpuFormatOf(PrPixelFormat format) {
    PrGpuFormat f = prGpuFormatFromPixelFormat(format);
    return f != PrGpuFormat_None ? f : PrGpuFormat_Rgba8;
}

uint32_t textureIndex(const FragmentDevice* d, uint32_t id) {
    uint32_t at = d->textureIds.find(id, [&](uint32_t i) { return uint64_t(d->textures.data[i].id); });
    return at != kHashMissing ? at : kArrayMissing;
}

// Returns the pipeline that draws into targets of `format` in `mode`, for Blend and Add with the entry point of the
// class `variant` and for Filter with the entry point of the operation `variant` less one (kFragmentFilterOpEntries),
// created on first use, or zero if the device cannot create it. Zero is the general entry point of either. Every class
// but General runs the vertex shader classVertex, which passes what those classes read (ClassVertexOut).
PrGpuPipeline pipelineFor(FragmentDevice* d, PrGpuFormat format, FragmentMode mode, uint32_t variant) {
    bool classes = mode == FragmentMode_Blend || mode == FragmentMode_Add;
    if (!classes && mode != FragmentMode_Filter)
        variant = 0;
    for (uint32_t i = 0; i < d->pipelines.count; ++i) {
        const FragmentPipeline& p = d->pipelines.data[i];
        if (p.format == format && p.mode == mode && p.variant == variant)
            return p.pipeline;
    }
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(d->library);
    desc.vertex = "instanceVertex";
    desc.fragment = kFragmentEntries[mode];
    if (classes) {
        desc.fragment = kFragmentClassEntries[variant];
        if (variant != FragmentClass_General)
            desc.vertex = "classVertex";
    } else if (mode == FragmentMode_Filter && variant != 0) {
        desc.fragment = kFragmentFilterOpEntries[variant - 1];
    }
    desc.topology = PrGpuTopology_TriangleStrip;
    desc.formats.colorCount = 1;
    desc.formats.color[0] = format;
    if (mode == FragmentMode_Blend && variant != FragmentClass_Opaque)
        desc.blend[0] = prGpuBlendPremultiplied();
    if (mode == FragmentMode_Add)
        desc.blend[0] = prGpuBlendAdditive();
    desc.readsTarget = mode == FragmentMode_Read;
    desc.name = "fragment";
    PrGpuPipeline pipeline{};
    prGpuPipelineCreateGraphics(d->device, &desc, &pipeline);
    d->pipelines.push(FragmentPipeline{format, mode, variant, pipeline});
    return pipeline;
}

// Returns the texture that the frame's layer draws into: the host's, a kept layer's, the pool's, or zero for none.
PrGpuTexture layerTexture(const FragmentDevice* d, const FragmentFrameState& state, uint32_t layer) {
    if (state.heldLayers.data[layer].id != 0)
        return state.heldLayers.data[layer];
    uint32_t pooled = state.layers.data[layer];
    return pooled == kArrayMissing ? PrGpuTexture{} : d->pool.data[pooled].texture;
}

// Returns the frame's layers to the pool.
void returnLayers(FragmentDevice* d, FragmentFrameState& f) {
    for (uint32_t i = 0; i < f.layers.count; ++i) {
        if (f.layers.data[i] != kArrayMissing)
            d->pool.data[f.layers.data[i]].taken = false;
    }
    f.layers.clear();
}

// Releases the textures that the frame's textures of Y'CbCr were resolved into. The work that read them keeps them
// until it is done.
void releaseResolved(FragmentDevice* d, FragmentFrameState& f) {
    for (const PrGpuTexture& texture : f.resolved)
        prGpuTextureRelease(d->device, texture);
    f.resolved.clear();
}

// Makes the frame's table read the textures of the planes that its paints sample, in place of the textures that they
// are planes of. Resolves each of the host's textures of Y'CbCr that its paints cannot sample into an RGB texture of
// its own, as device work that runs ahead of the frame's, and makes the frame's table read that. A texture that the
// device cannot resolve leaves its entry empty, and the frame draws nothing of it.
void resolvePictures(FragmentDevice* d, const FragmentFrame* frame, FragmentFrameState& f) {
    for (uint32_t i = 0; i < frame->planeCount; ++i) {
        const FragmentPlane& plane = frame->planes[i];
        if (plane.entry < f.textures.count)
            f.textures.data[plane.entry] = prGpuTexturePlane(d->device, plane.texture, plane.plane);
    }
    releaseResolved(d, f);
    if (frame->ycbcrCount != 0 && d->resolver == nullptr)
        d->resolver = prTextureYcbcrResolverCreate(d->device);
    for (uint32_t i = 0; i < frame->ycbcrCount; ++i) {
        const FragmentYcbcr& picture = frame->ycbcrs[i];
        if (picture.entry >= f.textures.count)
            continue;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, picture.extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        desc.name = "fragment picture";
        PrGpuTexture texture{};
        if (prGpuTextureCreate(d->device, &desc, &texture) != PrStatus_Ok)
            continue;
        if (prTextureYcbcrResolve(d->resolver, &picture.texture, texture) != PrStatus_Ok) {
            prGpuTextureRelease(d->device, texture);
            continue;
        }
        f.resolved.push(texture);
        f.textures.data[picture.entry] = texture;
    }
}

// Takes a texture for the layer, from the pool or newly created, and returns its index in the pool. The texture is of
// `format`, and is exactly the layer's extent if the layer needs that, or at least its extent otherwise. Returns
// kArrayMissing if the device cannot create one.
uint32_t takeLayer(FragmentDevice* d, const FragmentLayer& layer, PrGpuFormat format) {
    const uint32_t width = layer.extent.x;
    const uint32_t height = layer.extent.y;
    const bool exact = layer.exact || layer.mipmapped;
    uint32_t best = kArrayMissing;
    for (uint32_t i = 0; i < d->pool.count; ++i) {
        const FragmentPooledLayer& l = d->pool.data[i];
        if (l.texture.id == 0 || l.taken || l.format != format || l.width < width || l.height < height ||
                l.exact != exact || l.mipmapped != layer.mipmapped || (exact && (l.width != width || l.height != height)))
            continue;
        // A pass clears and stores its whole attachment, so a texture much larger than the layer costs more than a new
        // one.
        uint64_t granted = uint64_t(alignUp(width, kLayerGranule)) * alignUp(height, kLayerGranule);
        if (uint64_t(l.width) * l.height > 2 * granted)
            continue;
        if (best == kArrayMissing ||
                uint64_t(l.width) * l.height < uint64_t(d->pool.data[best].width) * d->pool.data[best].height)
            best = i;
    }
    if (best == kArrayMissing) {
        uint32_t w = exact ? width : alignUp(width, kLayerGranule);
        uint32_t h = exact ? height : alignUp(height, kLayerGranule);
        if (w == 0 || h == 0)
            return kArrayMissing;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(
            format, PrUVec2{w, h}, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        desc.name = "fragment layer";
        if (layer.mipmapped)
            desc.levels = prGpuMipLevels(PrUVec2{w, h});
        PrGpuTexture texture{};
        if (prGpuTextureCreate(d->device, &desc, &texture) != PrStatus_Ok)
            return kArrayMissing;
        best = 0;
        while (best < d->pool.count && d->pool.data[best].texture.id != 0)
            ++best;
        FragmentPooledLayer added{
            .texture = texture,
            .width = w,
            .height = h,
            .format = format,
            .exact = exact,
            .mipmapped = layer.mipmapped,
        };
        if (best == d->pool.count)
            d->pool.push(added);
        else
            d->pool.data[best] = added;
    }
    FragmentPooledLayer& l = d->pool.data[best];
    l.taken = true;
    l.lastUsed = d->prepares;
    return best;
}

// Destroys the pooled layers that have gone unused too long, leaving their slots free.
void trimPool(FragmentDevice* d) {
    for (uint32_t i = 0; i < d->pool.count; ++i) {
        FragmentPooledLayer& l = d->pool.data[i];
        if (l.texture.id != 0 && !l.taken && d->prepares - l.lastUsed > kLayerIdlePrepares) {
            prGpuTextureRelease(d->device, l.texture);
            l = FragmentPooledLayer{};
        }
    }
}

FragmentFrameState* PR_NULLABLE stateOf(FragmentDevice* d, const FragmentFrame* frame) {
    for (uint32_t i = 0; i < d->frames.count; ++i) {
        if (d->frames.data[i].frame == frame)
            return &d->frames.data[i];
    }
    return nullptr;
}

// Returns the format of a layer of the frame. The host's texture keeps its own format, which the layer's precision does
// not describe. If the host draws into the layer, it is the target's format, so that the host draws as it draws into
// the target. A snapshot holds a copy of its layer's texels, so it is its layer's format. Otherwise the layer's
// precision decides it.
PrGpuFormat layerFormat(const FragmentDevice* d, const FragmentFrame* frame, uint32_t layer, PrGpuFormat target) {
    uint32_t host = frame->layers[layer].hostTexture;
    if (host != 0)
        return prGpuTextureDesc(d->device, frame->hostTextures[host - 1]).format;
    for (uint32_t i = 0; i < frame->passCount; ++i) {
        const FragmentPass& p = frame->passes[i];
        if (p.beneath && p.layer == layer + 1)
            return target;
        if (p.copy == layer + 1)
            return layerFormat(d, frame, p.layer - 1, target);
    }
    if (frame->layers[layer].single)
        return PrGpuFormat_R16F;
    return frame->layers[layer].precise ? PrGpuFormat_Rgba16F : PrGpuFormat_Rgba8;
}

bool rectsOverlap(const PrIRect& a, const PrIRect& b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

PrIRect intersection(const PrIRect& a, const PrIRect& b) {
    PrIRect c{
        a.left > b.left ? a.left : b.left, a.top > b.top ? a.top : b.top,
        a.right < b.right ? a.right : b.right, a.bottom < b.bottom ? a.bottom : b.bottom,
    };
    if (c.right < c.left)
        c.right = c.left;
    if (c.bottom < c.top)
        c.bottom = c.top;
    return c;
}

// What the Texture slots of a pass hold, by FragmentSlot: zero for a slot that holds no texture yet.
struct SlotBindings {
    PrGpuTexture textures[FragmentSlot_Count];
    PrGpuSampler samplers[FragmentSlot_Count];
};

// Binds what a draw reads to its slots. A slot that the draw does not read keeps what it holds, or holds the blank
// texture and the first sampler, since a draw reads every slot that its shaders use (pr/gpu.h). A texture that is gone
// reads as the blank one.
void bindSlotTextures(const FragmentDevice* d, const FragmentFrameState& state, PrGpuCommands* commands,
        const FragmentSlotTextures& s, SlotBindings& bindings) {
    for (uint32_t k = FragmentSlot_Coverage; k < FragmentSlot_Count; ++k) {
        PrGpuTexture texture = bindings.textures[k].id != 0 ? bindings.textures[k] : d->blank;
        if (s.at[k] != kFragmentSlotAny) {
            texture = d->blank;
            if (s.at[k] < state.textures.count && state.textures.data[s.at[k]].id != 0)
                texture = state.textures.data[s.at[k]];
        }
        PrGpuSampler sampler = bindings.samplers[k].id != 0 ? bindings.samplers[k] : PrGpuSampler{d->samplers[0]};
        if (s.samplers[k] != kFragmentSlotAny)
            sampler = PrGpuSampler{d->samplers[s.samplers[k]]};
        if (bindings.textures[k].id == texture.id && bindings.samplers[k].id == sampler.id)
            continue;
        prGpuCommandsSetTexture(commands, k, texture, sampler);
        bindings.textures[k] = texture;
        bindings.samplers[k] = sampler;
    }
}

// Returns the end of the instances from `first`, before `end`, that one draw through slots binds textures for: the
// longest run of them that reads one texture and one sampler in each slot. `s` receives what they read.
uint32_t slotRunEnd(const FragmentFrame* frame, uint32_t first, uint32_t end, FragmentSlotTextures& s) {
    s = fragmentNoSlotTextures();
    uint32_t stop = first;
    while (stop < end && fragmentMergeSlotTextures(s, fragmentInstanceTextures(frame, frame->instances[stop])))
        ++stop;
    return stop;
}

// Draws `count` instances from `first` with the push data. Through slots, it binds the textures that they read, and
// issues a draw for each run of them that reads one texture and one sampler in each slot (slotRunEnd). A filter step's
// draw reads its inputs.
void drawInstances(const FragmentDevice* d, const FragmentFrame* frame, const FragmentFrameState& state,
        SlotBindings& bindings, PrGpuPass* pass, FragmentPush& push, uint32_t first, uint32_t count,
        const FragmentFilter* PR_NULLABLE filter) {
    PrGpuCommands* commands = prGpuPassCommands(pass);
    if (!d->slots) {
        push.first = first;
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuPassDraw(pass, 4, count, 0, 0);
        return;
    }
    if (filter != nullptr) {
        FragmentSlotTextures s = fragmentNoSlotTextures();
        for (uint32_t k = 0; k < 3; ++k)
            fragmentSetSlotLayer(frame, FragmentSlot_Layer0 + 2 * k, filter->inputs[k], s);
        // A step filters its inputs through this sampler where it reads them bilinearly.
        for (uint32_t k = 0; k < 3; ++k)
            s.samplers[FragmentSlot_Layer0 + 2 * k] = kFragmentFilterSampler;
        bindSlotTextures(d, state, commands, s, bindings);
        push.first = first;
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuPassDraw(pass, 4, count, 0, 0);
        return;
    }
    uint32_t end = first + count;
    while (first < end) {
        FragmentSlotTextures s;
        uint32_t stop = slotRunEnd(frame, first, end, s);
        bindSlotTextures(d, state, commands, s, bindings);
        push.first = first;
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuPassDraw(pass, 4, stop - first, 0, 0);
        first = stop;
    }
}

// Calls `fn(mode, instanceClass, first, count)` with each run of the pass's instances that one pipeline draws, in
// order. A pass with a filter is one run of its step. Otherwise the runs follow the instances: runs that replace the
// destination, runs that read it, from the target or from the pass's snapshot, and runs that blend over it or add to
// it, each with the entry point of its instances' class. This is the one place that chooses a run's pipeline.
template <typename Fn>
void eachRun(const FragmentFrame* frame, const FragmentPass& fp, Fn fn) {
    if (fp.count == 0)
        return;
    if (fp.filter != 0) {
        fn(FragmentMode_Filter, FragmentClass_General, fp.first, fp.count);
        return;
    }
    uint32_t start = fp.first;
    uint32_t end = fp.first + fp.count;
    constexpr FragmentInstanceFlags kRun =
        FragmentInstanceFlag_ReadsDestination | FragmentInstanceFlag_Writes | FragmentInstanceFlag_Adds;
    while (start < end) {
        FragmentInstanceFlags kind = frame->instances[start].flags & kRun;
        uint32_t stop = start + 1;
        while (stop < end && (frame->instances[stop].flags & kRun) == kind)
            ++stop;
        if ((kind & FragmentInstanceFlag_Writes) != 0) {
            fn(FragmentMode_Write, FragmentClass_General, start, stop - start);
        } else if ((kind & FragmentInstanceFlag_ReadsDestination) != 0) {
            FragmentMode mode = fp.snapshot != 0 ? FragmentMode_Snapshot : FragmentMode_Read;
            fn(mode, FragmentClass_General, start, stop - start);
        } else {
            FragmentMode mode = (kind & FragmentInstanceFlag_Adds) != 0 ? FragmentMode_Add : FragmentMode_Blend;
            uint32_t at = start;
            while (at < stop) {
                FragmentClass c = fragmentInstanceClass(frame->instances[at]);
                uint32_t to = at + 1;
                while (to < stop && fragmentInstanceClass(frame->instances[to]) == c)
                    ++to;
                fn(mode, c, at, to - at);
                at = to;
            }
        }
        start = stop;
    }
}

// The most instances in one batch of a run that reads the destination on a device whose reads are not ordered.
constexpr uint32_t kReadBatchMax = 64;

// Returns the end of the batch of instances from `start`, before `stop`, whose pixels are disjoint, so that one draw
// reads what the draws before it left. `offset` moves the target's pixels to the attachment's, within `limit`. Writes
// the bounds of the batch's pixels to `bounds`.
uint32_t readBatchEnd(const FragmentFrame* frame, uint32_t start, uint32_t stop, PrVec2 offset, PrIRect limit, PrIRect* bounds) {
    PrIRect rects[kReadBatchMax];
    uint32_t batch = start;
    uint32_t count = 0;
    while (batch < stop && count < kReadBatchMax) {
        PrIRect rect = fragmentInstancePixels(frame->instances[batch], offset, limit);
        bool overlaps = false;
        for (uint32_t k = 0; k < count && !overlaps; ++k)
            overlaps = rectsOverlap(rect, rects[k]);
        if (overlaps)
            break;
        if (count == 0)
            *bounds = rect;
        else
            *bounds = PrIRect{
                bounds->left < rect.left ? bounds->left : rect.left,
                bounds->top < rect.top ? bounds->top : rect.top,
                bounds->right > rect.right ? bounds->right : rect.right,
                bounds->bottom > rect.bottom ? bounds->bottom : rect.bottom,
            };
        rects[count++] = rect;
        ++batch;
    }
    return batch;
}

// Draws the pass's instances into `pass`, whose attachment is the target or the pass's layer, as eachRun divides them.
// The target's pixel (0, 0) is at `at` of the attachment, and `scissor` limits the draws.
void encodePass(FragmentDevice* d, const FragmentFrame* frame, const FragmentFrameState& state, const FragmentPass& fp,
        PrGpuPass* pass, PrIVec2 at, PrIRect scissor) {
    if (fp.count == 0)
        return;
    PrGpuCommands* commands = prGpuPassCommands(pass);
    if (fp.snapshot != 0)
        prGpuCommandsSetTexture(commands, FragmentSlot_Snapshot, layerTexture(d, state, fp.snapshot - 1),
            PrGpuSampler{});
    SlotBindings bindings{};
    PrGpuFormat format = prGpuPassFormats(pass).color[0];
    // The target's pixels that are drawn into, and their position in the pass's attachment.
    float into[4] = {0, 0, float(frame->extent.x), float(frame->extent.y)};
    float view[2] = {float(at.x), float(at.y)};
    if (fp.layer != 0) {
        const FragmentLayer& l = frame->layers[fp.layer - 1];
        float place[4] = {float(l.origin.x), float(l.origin.y), float(l.extent.x), float(l.extent.y)};
        for (uint32_t k = 0; k < 4; ++k)
            into[k] = place[k];
        // A shared layer's pixel (0, 0) is its atlas's texel `at`.
        view[0] = float(l.at.x);
        view[1] = float(l.at.y);
    }
    prGpuPassSetViewport(pass, PrRect{view[0], view[1], view[0] + into[2], view[1] + into[3]}, 0, 1);
    prGpuPassSetScissor(pass, scissor);
    FragmentPush push{
        {into[0], into[1], into[2], into[3]},
        {into[0] - view[0], into[1] - view[1]},
        fp.filter != 0 ? fp.filter - 1 : 0,
        fp.first,
    };
    // The pixels that a draw may touch, which bound the batches of a run that reads the destination.
    PrIRect limit = intersection(PrIRect{
        int32_t(view[0]), int32_t(view[1]), int32_t(view[0] + into[2]),
        int32_t(view[1] + into[3]),
    }, scissor);
    const PrVec2 offset{view[0] - into[0], view[1] - into[1]};
    eachRun(frame, fp, [&](FragmentMode mode, FragmentClass instanceClass, uint32_t first, uint32_t count) {
        uint32_t variant = instanceClass;
        if (mode == FragmentMode_Filter) {
            uint32_t op = frame->filters[fp.filter - 1].op;
            bool own = op < countOf(kFragmentFilterOpEntries) && kFragmentFilterOpEntries[op] != nullptr;
            variant = own ? op + 1 : 0;
        }
        PrGpuPipeline pipeline = pipelineFor(d, format, mode, variant);
        if (pipeline.id == 0 && variant != 0)
            pipeline = pipelineFor(d, format, mode, 0);
        if (pipeline.id == 0)
            return;
        prGpuCommandsSetPipeline(commands, pipeline);
        if (mode == FragmentMode_Filter) {
            drawInstances(d, frame, state, bindings, pass, push, first, count, &frame->filters[fp.filter - 1]);
            return;
        }
        if (mode != FragmentMode_Read || d->orderedReads) {
            drawInstances(d, frame, state, bindings, pass, push, first, count, nullptr);
            return;
        }
        // Batches of instances whose pixels are disjoint, each with the scissor over its pixels.
        uint32_t end = first + count;
        while (first < end) {
            PrIRect bounds{};
            uint32_t batch = readBatchEnd(frame, first, end, offset, limit, &bounds);
            prGpuPassSetScissor(pass, bounds);
            drawInstances(d, frame, state, bindings, pass, push, first, batch - first, nullptr);
            first = batch;
        }
        prGpuPassSetScissor(pass, scissor);
    });
}

// A pipeline in the statistics: a mode, and for Blend the class whose entry point it runs.
struct FragmentStatsPipeline {
    const char* name;
    FragmentMode mode;
    FragmentClass instanceClass;
};

// The pipelines in the order that the statistics report them: the classes' from the smallest, then the other modes'.
constexpr FragmentStatsPipeline kFragmentStatsPipelines[] = {
    {"basic", FragmentMode_Blend, FragmentClass_Basic},
    {"basic clipped", FragmentMode_Blend, FragmentClass_BasicClipped},
    {"layer", FragmentMode_Blend, FragmentClass_Layer},
    {"layer clipped", FragmentMode_Blend, FragmentClass_LayerClipped},
    {"image", FragmentMode_Blend, FragmentClass_Image},
    {"image clipped", FragmentMode_Blend, FragmentClass_ImageClipped},
    {"round", FragmentMode_Blend, FragmentClass_Round},
    {"round clipped", FragmentMode_Blend, FragmentClass_RoundClipped},
    {"shadow", FragmentMode_Blend, FragmentClass_Shadow},
    {"shadow clipped", FragmentMode_Blend, FragmentClass_ShadowClipped},
    {"opaque", FragmentMode_Blend, FragmentClass_Opaque},
    {"general", FragmentMode_Blend, FragmentClass_General},
    {"add", FragmentMode_Add, FragmentClass_General},
    {"read", FragmentMode_Read, FragmentClass_General},
    {"snapshot", FragmentMode_Snapshot, FragmentClass_General},
    {"write", FragmentMode_Write, FragmentClass_General},
    {"filter", FragmentMode_Filter, FragmentClass_General},
};
constexpr uint32_t kFragmentStatsPipelineCount = uint32_t(countOf(kFragmentStatsPipelines));
static_assert(kFragmentStatsPipelineCount == uint32_t(FragmentClass_Count) + uint32_t(FragmentMode_Count) - 1);
static_assert(kFragmentStatsPipelineCount <= uint32_t(kPrDrawStatsMaxPipelines));

// Returns the index in kFragmentStatsPipelines of the pipeline that draws in `mode` with `instanceClass`.
uint32_t statsPipelineIndex(FragmentMode mode, FragmentClass instanceClass) {
    for (uint32_t k = 0; k < kFragmentStatsPipelineCount; ++k) {
        const FragmentStatsPipeline& p = kFragmentStatsPipelines[k];
        if (p.mode == mode && (mode != FragmentMode_Blend || p.instanceClass == instanceClass))
            return k;
    }
    return kFragmentStatsPipelineCount - 1;
}

// Returns the number of draws that the device issues for a run of `count` instances from `first` in `mode`, as
// encodePass issues them into an attachment that `offset` and `limit` place.
uint32_t drawsOf(const FragmentDevice* d, const FragmentFrame* frame, FragmentMode mode, uint32_t first,
        uint32_t count, PrVec2 offset, PrIRect limit) {
    if (mode == FragmentMode_Filter || (!d->slots && (mode != FragmentMode_Read || d->orderedReads)))
        return 1;
    uint32_t draws = 0;
    uint32_t end = first + count;
    while (first < end) {
        PrIRect bounds{};
        uint32_t batch = end;
        if (mode == FragmentMode_Read && !d->orderedReads)
            batch = readBatchEnd(frame, first, end, offset, limit, &bounds);
        if (!d->slots) {
            ++draws;
        } else {
            for (uint32_t at = first; at < batch; ++draws) {
                FragmentSlotTextures s;
                at = slotRunEnd(frame, at, batch, s);
            }
        }
        first = batch;
    }
    return draws;
}

// Copies the box of a copy pass from its layer into its snapshot layer, between the passes that draw into the layer.
// Both are read by fragments between passes, and at the same place, so a texel of one is the texel of the other.
void copySnapshot(FragmentDevice* d, const FragmentFrame* frame, const FragmentFrameState& state, const FragmentPass& fp,
        PrGpuTexture layer, PrGpuCommands* commands) {
    PrGpuTexture snapshot = layerTexture(d, state, fp.copy - 1);
    const FragmentLayer& l = frame->layers[fp.layer - 1];
    PrIRect box = intersection(fp.box, PrIRect{
        l.origin.x, l.origin.y, int32_t(int64_t(l.origin.x) + l.extent.x), int32_t(int64_t(l.origin.y) + l.extent.y),
    });
    if (snapshot.id == 0 || box.right <= box.left || box.bottom <= box.top)
        return;
    PrGpuSubresources all{};
    PrGpuTextureRegion region = prGpuTextureRegion2d(
        PrUVec2{uint32_t(box.left - l.origin.x), uint32_t(box.top - l.origin.y)},
        PrUVec2{uint32_t(box.right - box.left), uint32_t(box.bottom - box.top)});
    prGpuCommandsTextureBarrier(commands, layer, all, PrGpuAccessFlag_FragmentRead, PrGpuAccessFlag_CopyRead);
    prGpuCommandsTextureBarrier(commands, snapshot, all, PrGpuAccessFlag_FragmentRead, PrGpuAccessFlag_CopyWrite);
    prGpuCommandsCopyTexture(commands, layer, &region, snapshot, &region);
    prGpuCommandsTextureBarrier(commands, layer, all, PrGpuAccessFlag_CopyRead, PrGpuAccessFlag_FragmentRead);
    prGpuCommandsTextureBarrier(commands, snapshot, all, PrGpuAccessFlag_CopyWrite, PrGpuAccessFlag_FragmentRead);
}

// Frees the kept layers' textures of the `count` texture numbers.
void releaseKept(FragmentDevice* d, const uint32_t* ids, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = ids[i];
        uint32_t at = textureIndex(d, id);
        if (at == kArrayMissing)
            continue;
        prGpuTextureRelease(d->device, d->textures.data[at].texture);
        d->textureIds.index.erase(KeyIndex::hashOf(id), at);
        uint32_t last = d->textures.count - 1;
        if (at != last) {
            d->textureIds.index.relocate(KeyIndex::hashOf(d->textures.data[last].id), last, at);
            d->textures.data[at] = d->textures.data[last];
        }
        d->textures.pop();
    }
}

// Takes a texture for the frame's kept layer from the pool, and moves it out of the pool into the renderer's own
// textures under the layer's number. Returns the texture, or zero if the device cannot create one.
PrGpuTexture takeKept(FragmentDevice* d, const FragmentLayer& layer, PrGpuFormat format) {
    PR_ASSERT(textureIndex(d, layer.texture) == kArrayMissing && "a kept layer is drawn once");
    uint32_t pooled = takeLayer(d, layer, format);
    if (pooled == kArrayMissing)
        return PrGpuTexture{};
    PrGpuTexture texture = d->pool.data[pooled].texture;
    d->pool.data[pooled] = FragmentPooledLayer{};
    d->textureIds.insert(layer.texture, d->textures.count);
    d->textures.push(FragmentOwnTexture{layer.texture, texture});
    return texture;
}

// Takes the textures of the frame's layers: the host's, a kept layer's, or one from the pool, which an atlas's layers
// share. A layer or an atlas takes its texture from the pool as its first pass begins, and gives it back once its last
// pass has run (FragmentLayer::firstPass), so that a later layer of the frame takes the same texture. At each pass, the
// layers that start there take their textures before the layers that end there give theirs back, since the pass may
// read a layer that ends there as it draws into a layer that starts there. The passes into layers run in order, and
// each begins with a barrier after the reads of what its texture held, so the texture is free for the next layer once
// its last reader has been recorded.
void takeLayers(FragmentDevice* d, const FragmentFrame* frame, FragmentFrameState& state, PrGpuTexture hostBeneath,
        PrGpuFormat target) {
    state.heldLayers.clear();
    // The pool's users by number: the frame's layers, then its atlases.
    const uint32_t layerCount = frame->layerCount;
    auto firstOf = [&](uint32_t i) {
        return i < layerCount ? frame->layers[i].firstPass : frame->atlases[i - layerCount].firstPass;
    };
    auto lastOf = [&](uint32_t i) {
        return i < layerCount ? frame->layers[i].lastPass : frame->atlases[i - layerCount].lastPass;
    };
    RawArray<uint32_t>& order = d->spans;
    order.clear();
    for (uint32_t i = 0; i < layerCount; ++i) {
        const FragmentLayer& l = frame->layers[i];
        PrGpuTexture held = l.hostTexture != 0 ? frame->hostTextures[l.hostTexture - 1] : PrGpuTexture{};
        bool host = (i + 1 == frame->beneath && hostBeneath.id != 0) || held.id != 0;
        if (l.kept && !host)
            held = takeKept(d, l, layerFormat(d, frame, i, target));
        state.layers.push(kArrayMissing);
        state.heldLayers.push(held);
        if (!host && !l.kept && l.atlas == 0)
            order.push(i);
    }
    RawArray<uint32_t>& atlases = d->atlases;
    atlases.clear();
    for (uint32_t a = 0; a < frame->atlasCount; ++a) {
        atlases.push(kArrayMissing);
        order.push(layerCount + a);
    }
    // The users in the order that they start, and in the order that they end.
    sortItems(order.span(), [&](uint32_t a, uint32_t b) { return firstOf(a) < firstOf(b); });
    RawArray<uint32_t>& ending = d->ending;
    ending.clear();
    for (uint32_t i : order)
        ending.push(i);
    sortItems(ending.span(), [&](uint32_t a, uint32_t b) { return lastOf(a) < lastOf(b); });
    auto pooledOf = [&](uint32_t i) { return i < layerCount ? state.layers.data[i] : atlases.data[i - layerCount]; };
    uint32_t ended = 0;
    for (uint32_t i : order) {
        uint32_t start = firstOf(i);
        // The users whose last pass came before this one's first pass give their textures back.
        for (; ended < ending.count && lastOf(ending.data[ended]) < start; ++ended) {
            uint32_t pooled = pooledOf(ending.data[ended]);
            if (pooled != kArrayMissing)
                d->pool.data[pooled].taken = false;
        }
        if (i < layerCount) {
            state.layers.data[i] = takeLayer(d, frame->layers[i], layerFormat(d, frame, i, target));
            continue;
        }
        const FragmentAtlas& a = frame->atlases[i - layerCount];
        FragmentLayer surface{.extent = a.extent, .precise = a.precise, .single = a.single};
        PrGpuFormat format = a.single ? PrGpuFormat_R16F : a.precise ? PrGpuFormat_Rgba16F : PrGpuFormat_Rgba8;
        atlases.data[i - layerCount] = takeLayer(d, surface, format);
    }
    // A shared layer's texture is its atlas's.
    for (uint32_t i = 0; i < layerCount; ++i) {
        if (frame->layers[i].atlas != 0)
            state.layers.data[i] = atlases.data[frame->layers[i].atlas - 1];
    }
}

// Carries out the frame's texture requests. The requests create textures and upload texels to them. The frame's
// commands read those textures.
void runRequests(FragmentDevice* d, const FragmentFrame* frame) {
    for (uint32_t i = 0; i < frame->requestCount; ++i) {
        const FragmentTextureRequest& q = frame->requests[i];
        uint32_t at = textureIndex(d, q.texture);
        switch (q.op) {
            case FragmentTextureOp_Create: {
                PrGpuTextureDesc desc = prGpuTextureDesc2d(gpuFormatOf(q.format), q.texels.extent,
                    PrGpuTextureUsageFlag_Sampled);
                desc.name = "fragment texture";
                PrGpuTexture texture{};
                if (q.texels.extent.x == 0 || q.texels.extent.y == 0 ||
                        prGpuTextureCreate(d->device, &desc, &texture) != PrStatus_Ok)
                    break;
                prGpuTextureWrite(d->device, texture, PrIVec2{0, 0}, q.texels);
                d->textureIds.insert(q.texture, d->textures.count);
                d->textures.push(FragmentOwnTexture{q.texture, texture});
                break;
            }
            case FragmentTextureOp_Update:
                if (at != kArrayMissing)
                    prGpuTextureWrite(d->device, d->textures.data[at].texture,
                        PrIVec2{int32_t(q.origin.x), int32_t(q.origin.y)}, q.texels);
                break;
        }
    }
}

// Copies the frame's arrays into the stream of `commands`, with the table of texture handles, and fills the uniforms
// with where they are. Through slots, they are where the data is bound.
void writeData(const FragmentDevice* d, const FragmentFrame* frame, const PrDrawBeneath* PR_NULLABLE beneath,
        PrGpuTexture hostBeneath, uint32_t beneathId, PrGpuCommands* commands, FragmentFrameState* state) {
    auto view = [](const void* PR_NULLABLE bytes, size_t size) {
        return PrByteView{static_cast<const uint8_t*>(bytes), size};
    };
    // The table of texture handles is written below, once its place is known.
    const PrByteView parts[FragmentPart_Count] = {
        view(frame->instances, sizeof(FragmentInstance) * frame->instanceCount),
        view(frame->clips, sizeof(FragmentClip) * frame->clipCount),
        view(frame->paints, sizeof(FragmentPaint) * frame->paintCount),
        view(frame->clipShapes, sizeof(uint32_t) * frame->clipShapeCount),
        view(frame->shapes, sizeof(FragmentClipShape) * frame->shapeCount),
        view(frame->values, sizeof(float) * frame->valueCount),
        view(frame->rampColors, sizeof(PrColor16) * frame->rampColorCount),
        view(frame->coverage, frame->coverageCount),
        view(frame->tileData, sizeof(float) * frame->tileDataCount),
        view(frame->pieces, sizeof(FragmentPiece) * frame->pieceCount),
        view(frame->maps, sizeof(FragmentMap) * frame->mapCount),
        view(frame->mapData, sizeof(float) * frame->mapDataCount),
        view(frame->mapIndices, sizeof(uint32_t) * frame->mapIndexCount),
        view(nullptr, sizeof(uint32_t) * frame->textureCount),
        view(frame->textures, sizeof(FragmentTexture) * frame->textureCount),
        view(frame->filters, sizeof(FragmentFilter) * frame->filterCount),
        view(frame->filterData, sizeof(float) * frame->filterDataCount),
        view(frame->rampPieces, sizeof(PrDrawRampPiece) * frame->rampPieceCount),
        view(frame->rampTables, sizeof(PrColor16) * (kFragmentRampResolution + 1) * frame->rampCount),
        view(frame->rampCells, sizeof(uint32_t) * (kFragmentRampResolution + 2) * frame->rampCount),
    };
    PrGpuBuffer buffer{};
    uint64_t offsets[FragmentPart_Count];
    PrGpuBufferUsageFlags usage = d->slots ? PrGpuBufferUsageFlag_Storage : 0;
    uint8_t* bytes =
        static_cast<uint8_t*>(prGpuCommandsStreamGather(commands, parts, FragmentPart_Count, usage, &buffer, offsets));
    uint64_t base = d->slots ? offsets[0] : 0;
    for (uint32_t part = 0; part < FragmentPart_Count; ++part)
        state->uniforms.parts[part] = uint32_t(offsets[part] - base);
    state->uniforms.data = buffer.id;
    state->data = buffer;
    state->dataOffset = base;
    // The host's texture beneath the render is placed so that its texels line up with the target's pixels.
    FragmentTexture* entries = reinterpret_cast<FragmentTexture*>(bytes + (offsets[FragmentPart_Entries] - offsets[0]));
    for (uint32_t i = 0; i < frame->textureCount && hostBeneath.id != 0 && beneathId != 0; ++i) {
        if (entries[i].texture == beneathId && entries[i].hostTexture == 0) {
            entries[i].origin = -beneath->origin;
            entries[i].extent = beneath->extent;
        }
    }
    uint32_t* table = reinterpret_cast<uint32_t*>(bytes + (offsets[FragmentPart_Table] - offsets[0]));
    for (uint32_t i = 0; i < state->textures.count; ++i)
        table[i] = state->textures.data[i].id;
}

// Sets the frame's uniforms for the draws recorded after the call, and through slots binds its data.
void bindFrame(const FragmentDevice* d, const FragmentFrameState& state, PrGpuCommands* commands) {
    prGpuCommandsSetUniforms(commands, &state.uniforms, sizeof(state.uniforms));
    if (d->slots)
        prGpuCommandsSetBuffer(commands, 0, state.data, state.dataOffset);
}

} // namespace

PrStatus fragmentDeviceCreate(PrGpuDevice* device, FragmentDevice* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    // The shaders reach the frame's resources by handle, or through slots: the data's buffer, the snapshot's texture
    // and a draw's textures.
    const PrGpuDeviceInfo& info = prGpuDeviceInfo(device);
    bool slots = (info.features & PrGpuFeatureFlag_Bindless) == 0;
    if (slots && (info.maxBufferSlots < 1 || info.maxTextureSlots < FragmentSlot_Count))
        return PrStatus_NotSupported;
    const unsigned char* shaders = slots ? kDrawFragmentSlotShaders : kDrawFragmentShaders;
    uint64_t size = slots ? sizeof(kDrawFragmentSlotShaders) : sizeof(kDrawFragmentShaders);
    PrGpuShaderLibrary* library = nullptr;
    PrStatus status = prGpuShaderLibraryCreate(device, shaders, size, &library);
    if (status != PrStatus_Ok)
        return status;
    FragmentDevice* d = allocZeroed<FragmentDevice>();
    d->device = device;
    d->library = library;
    d->slots = slots;
    d->targetReads = (info.features & PrGpuFeatureFlag_TargetReads) != 0;
    d->orderedReads = (info.features & PrGpuFeatureFlag_OrderedTargetReads) != 0;
    d->border = (info.features & PrGpuFeatureFlag_BorderAddress) != 0;
    if (slots) {
        // The texture of the slots that a draw does not read.
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
        desc.name = "fragment blank";
        status = prGpuTextureCreate(device, &desc, &d->blank);
        if (status != PrStatus_Ok) {
            fragmentDeviceDestroy(d);
            return status;
        }
        const uint8_t transparent[4] = {};
        prGpuTextureWrite(device, d->blank, PrIVec2{0, 0}, PrPixelView{transparent, 4, {1, 1}});
    }
    // By FragmentAddress. A device without border addressing clamps in place of Zero, which no read relies on there.
    PrGpuAddress zero = d->border ? PrGpuAddress_Border : PrGpuAddress_Clamp;
    const PrGpuAddress modes[4] = {PrGpuAddress_Clamp, PrGpuAddress_Repeat, PrGpuAddress_Mirror, zero};
    for (uint32_t i = 0; i < kFragmentSamplers; ++i) {
        bool anisotropic = i >= kFragmentAnisotropicSamplers;
        uint32_t pair = i % kFragmentAnisotropicSamplers;
        PrGpuSamplerDesc desc = prGpuSamplerDescDefault(PrGpuFilter_Linear, modes[pair / 4]);
        desc.address[1] = modes[pair % 4];
        desc.maxAnisotropy = anisotropic ? 16 : 1;
        PrGpuSampler sampler{};
        status = prGpuSamplerIntern(device, &desc, &sampler);
        if (status != PrStatus_Ok) {
            fragmentDeviceDestroy(d);
            return status;
        }
        d->samplers[i] = sampler.id;
    }
    *out = d;
    return PrStatus_Ok;
}

void fragmentDeviceDestroy(FragmentDevice* PR_NULLABLE device) {
    if (device == nullptr)
        return;
    FragmentDevice* d = device;
    fragmentDeviceDropResources(d);
    for (uint32_t i = 0; i < d->pipelines.count; ++i)
        prGpuPipelineRelease(d->device, d->pipelines.data[i].pipeline);
    d->pipelines.reset();
    prGpuTextureRelease(d->device, d->blank);
    prGpuShaderLibraryDestroy(d->library);
    prMemoryFree(d);
}

bool fragmentDeviceReadsTarget(const FragmentDevice* device) {
    return device->targetReads;
}

bool fragmentDeviceAddressesBorder(const FragmentDevice* device) {
    return device->border;
}

bool fragmentDeviceHasSlots(const FragmentDevice* device) {
    return device->slots;
}

void fragmentDeviceStats(const FragmentDevice* d, const FragmentFrame* frame, PrDrawStats* out) {
    out->passes = 1;
    out->listSplits = frame->listSplits;
    for (const FragmentPooledLayer& l : d->pool) {
        if (l.texture.id == 0)
            continue;
        uint64_t level = uint64_t(l.width) * l.height * prGpuFormatBlock(l.format).bytes;
        // A chain of mip levels adds a third.
        out->layerBytes += l.mipmapped ? level + level / 3 : level;
    }
    // The beneath layer is the host's texture, which no pass draws into.
    out->layers = frame->layerCount - (frame->beneath != 0 ? 1 : 0);
    for (uint32_t i = 0; i < frame->layerCount; ++i) {
        if (i + 1 == frame->beneath)
            continue;
        const FragmentLayer& l = frame->layers[i];
        uint64_t pixels = uint64_t(l.extent.x) * l.extent.y;
        out->layerPixels += pixels;
        PrDrawLayerStats& cause = out->layerCauses[l.cause];
        ++cause.count;
        cause.pixels += pixels;
    }
    out->pipelineCount = kFragmentStatsPipelineCount;
    for (uint32_t k = 0; k < kFragmentStatsPipelineCount; ++k)
        out->pipelines[k] = PrDrawPipelineStats{.name = kFragmentStatsPipelines[k].name};
    const PrIRect target{0, 0, int32_t(frame->extent.x), int32_t(frame->extent.y)};
    for (uint32_t i = 0; i < frame->layerCount; ++i)
        out->sharedLayers += frame->layers[i].atlas != 0 ? 1 : 0;
    uint32_t atlas = 0;             // the atlas of the render pass that the last pass into a layer drew in
    for (uint32_t i = 0; i < frame->passCount; ++i) {
        const FragmentPass& fp = frame->passes[i];
        // A copy and the filling of mip levels are not render passes. The passes of an atlas are one.
        if (fp.layer != 0 && fp.copy == 0 && !fp.mipmaps) {
            uint32_t shared = frame->layers[fp.layer - 1].atlas;
            if (shared == 0 || shared != atlas) {
                ++out->passes;
                ++out->layerPasses;
                out->sharedPasses += shared != 0 ? 1 : 0;
            }
            atlas = shared;
        } else if (fp.layer != 0) {
            atlas = 0;
        }
        // The surface that the pass draws into, in target pixels, and where the attachment holds it.
        PrIRect surface = target;
        PrVec2 offset{0, 0};
        if (fp.layer != 0) {
            const FragmentLayer& l = frame->layers[fp.layer - 1];
            surface = prIRectAt(l.origin, l.extent);
            offset = PrVec2{-float(l.origin.x), -float(l.origin.y)};
        }
        PrIRect limit{0, 0, int32_t(prIRectWidth(surface)), int32_t(prIRectHeight(surface))};
        eachRun(frame, fp, [&](FragmentMode mode, FragmentClass instanceClass, uint32_t first, uint32_t count) {
            uint32_t draws = drawsOf(d, frame, mode, first, count, offset, limit);
            out->draws += draws;
            PrDrawPipelineStats& p = out->pipelines[statsPipelineIndex(mode, instanceClass)];
            p.draws += draws;
            p.primitives += count;
            for (uint32_t k = first; k < first + count; ++k) {
                const FragmentInstance& instance = frame->instances[k];
                PrIRect box = fragmentInstancePixels(instance, PrVec2{0, 0}, surface);
                if (instance.clip != 0)
                    box = prIRectIntersect(box, prIRectRoundOut(frame->clips[instance.clip - 1].rect));
                if (!prIRectIsEmpty(box))
                    p.pixels += uint64_t(prIRectWidth(box)) * uint64_t(prIRectHeight(box));
            }
        });
    }
}

void fragmentDevicePrepare(FragmentDevice* d, const FragmentFrame* frame, PrGpuCommands* commands,
        PrPixelFormat format, const PrDrawBeneath* PR_NULLABLE beneath) {
    PrGpuFormat target = gpuFormatOf(format);
    prGpuCommandsPushGroup(commands, "fragment prepare");
    releaseKept(d, frame->releases, frame->releaseCount);
    runRequests(d, frame);
    // The frame's layers, which replace those that it last drew with.
    ++d->prepares;
    FragmentFrameState* state = stateOf(d, frame);
    if (state == nullptr) {
        state = &d->frames.emplace();
        *state = FragmentFrameState{};
        state->frame = frame;
    } else {
        returnLayers(d, *state);
    }
    trimPool(d);
    // The beneath layer is the host's texture.
    PrGpuTexture hostBeneath;
    if (beneath != nullptr && beneath->kind == PrDrawBeneathKind_Texture)
        hostBeneath = beneath->texture;
    else
        hostBeneath = PrGpuTexture{};
    uint32_t beneathId = frame->beneath != 0 ? frame->layers[frame->beneath - 1].texture : 0;
    takeLayers(d, frame, *state, hostBeneath, target);
    // The table's textures: a host texture, a texture that the requests created, or a layer's texture.
    state->textures.clear();
    state->layerIds.rebuild(frame->layerCount, [&](uint32_t k) { return uint64_t(frame->layers[k].texture); });
    for (uint32_t i = 0; i < frame->textureCount; ++i) {
        uint32_t id = frame->textures[i].texture;
        uint32_t hostIndex = frame->textures[i].hostTexture;
        PrGpuTexture texture = hostIndex != 0 ? frame->hostTextures[hostIndex - 1] : PrGpuTexture{};
        if (texture.id == 0 && id == beneathId && beneathId != 0)
            texture = hostBeneath;
        if (texture.id == 0) {
            uint32_t k = state->layerIds.find(id, [&](uint32_t at) { return uint64_t(frame->layers[at].texture); });
            if (k != kHashMissing)
                texture = layerTexture(d, *state, k);
        }
        uint32_t at = texture.id == 0 ? textureIndex(d, id) : kArrayMissing;
        if (at != kArrayMissing)
            texture = d->textures.data[at].texture;
        state->textures.push(texture);
    }
    resolvePictures(d, frame, *state);
    for (uint32_t i = 0; i < kFragmentSamplers; ++i)
        state->uniforms.samplers[i] = d->samplers[i];
    writeData(d, frame, beneath, hostBeneath, beneathId, commands, state);
    state->prepared = true;
    bindFrame(d, *state, commands);
    // The passes into layers. Each begins and ends with a barrier, since the passes after read what it draws. The
    // consecutive passes of an atlas's layers are one render pass, which clears the atlas and draws each layer within
    // its box.
    PrGpuPass* open = nullptr;
    PrGpuTexture openTexture{};
    uint32_t openAtlas = 0;
    auto close = [&]() {
        if (open == nullptr)
            return;
        prGpuPassEnd(open);
        prGpuCommandsTextureBarrier(commands, openTexture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_FragmentRead);
        open = nullptr;
        openAtlas = 0;
    };
    for (uint32_t i = 0; i < frame->passCount; ++i) {
        const FragmentPass& fp = frame->passes[i];
        if (fp.layer == 0)
            continue;
        const FragmentLayer& l = frame->layers[fp.layer - 1];
        if (open != nullptr && (l.atlas == 0 || l.atlas != openAtlas))
            close();
        PrGpuTexture layer = layerTexture(d, *state, fp.layer - 1);
        if (layer.id == 0)
            continue;
        PrGpuSubresources all{};
        if (fp.mipmaps) {
            prGpuCommandsGenerateMipmaps(commands, layer, PrGpuAccessFlag_FragmentRead);
            continue;
        }
        if (fp.copy != 0) {
            copySnapshot(d, frame, *state, fp, layer, commands);
            continue;
        }
        if (open == nullptr) {
            prGpuCommandsTextureBarrier(commands, layer, all, PrGpuAccessFlag_FragmentRead,
                PrGpuAccessFlag_ColorAttachment);
            bool clear = fp.clear || l.atlas != 0;
            PrGpuPassDesc desc = prGpuPassDescColor(layer, clear ? PrGpuLoad_Clear : PrGpuLoad_Keep, PrColor{});
            desc.name = l.atlas != 0 ? "fragment atlas" : "fragment layer";
            open = prGpuPassBegin(commands, &desc);
            openTexture = layer;
            openAtlas = l.atlas;
        }
        PrUVec2 extent = prGpuPassExtent(open);
        PrIRect whole{0, 0, int32_t(extent.x), int32_t(extent.y)};
        if (l.atlas != 0)
            whole = intersection(whole, prIRectAt(l.at, l.extent));
        if (fp.beneath && beneath != nullptr && beneath->kind == PrDrawBeneathKind_Draw) {
            // The host draws first, in the same pass, and may leave any state, so the pass binds its frame again.
            beneath->draw(beneath->context, open, prIRectAt(l.origin, l.extent));
            bindFrame(d, *state, commands);
        }
        encodePass(d, frame, *state, fp, open, PrIVec2{0, 0}, whole);
        if (l.atlas == 0)
            close();
    }
    close();
    prGpuCommandsPopGroup(commands);
}

void fragmentDeviceRender(FragmentDevice* d, const FragmentFrame* frame, PrGpuPass* pass, PrIVec2 origin) {
    FragmentFrameState* state = stateOf(d, frame);
    if (state == nullptr || !state->prepared || frame->extent.x == 0 || frame->extent.y == 0)
        return;
    PrUVec2 extent = prGpuPassExtent(pass);
    // The scissor keeps the render within its rectangle, and within the attachments.
    PrIRect whole{0, 0, int32_t(extent.x), int32_t(extent.y)};
    PrIRect scissor = intersection(PrIRect{
        origin.x, origin.y, int32_t(int64_t(origin.x) + frame->extent.x),
        int32_t(int64_t(origin.y) + frame->extent.y),
    }, whole);
    if (scissor.right <= scissor.left || scissor.bottom <= scissor.top)
        return;
    bindFrame(d, *state, prGpuPassCommands(pass));
    for (uint32_t i = 0; i < frame->passCount; ++i) {
        if (frame->passes[i].layer == 0)
            encodePass(d, frame, *state, frame->passes[i], pass, origin, scissor);
    }
    // The viewport and scissor over the whole attachments, so that the host can continue to draw in the pass.
    prGpuPassSetViewport(pass, PrRect{0, 0, float(extent.x), float(extent.y)}, 0, 1);
    prGpuPassSetScissor(pass, whole);
}

void fragmentDeviceReleaseKept(FragmentDevice* d, const uint32_t* ids, uint32_t count) {
    releaseKept(d, ids, count);
}

void fragmentDeviceReleaseFrame(FragmentDevice* d, const FragmentFrame* frame) {
    FragmentFrameState* state = stateOf(d, frame);
    if (state == nullptr)
        return;
    returnLayers(d, *state);
    releaseResolved(d, *state);
    state->resolved.reset();
    state->layers.reset();
    state->heldLayers.reset();
    state->layerIds.reset();
    state->textures.reset();
    *state = d->frames.last();
    d->frames.pop();
}

void fragmentDeviceDropResources(FragmentDevice* d) {
    for (uint32_t i = 0; i < d->frames.count; ++i) {
        FragmentFrameState& f = d->frames.data[i];
        releaseResolved(d, f);
        f.resolved.reset();
        f.layers.reset();
        f.heldLayers.reset();
        f.layerIds.reset();
        f.textures.reset();
    }
    d->frames.reset();
    prTextureYcbcrResolverDestroy(d->resolver);
    d->resolver = nullptr;
    for (uint32_t i = 0; i < d->pool.count; ++i)
        prGpuTextureRelease(d->device, d->pool.data[i].texture);
    d->pool.reset();
    d->spans.reset();
    d->ending.reset();
    d->atlases.reset();
    for (uint32_t i = 0; i < d->textures.count; ++i)
        prGpuTextureRelease(d->device, d->textures.data[i].texture);
    d->textures.reset();
    d->textureIds.reset();
}

} // namespace pr_impl

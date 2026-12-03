// The forward frame renderer: the passes that draw a frame's views of its contents, each surface shaded as it is drawn,
// on every device.

#include "pr/render_forward.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/render_clusters.h"
#include "pr/render_content.h"
#include "pr/render_records.h"
#include "pr/render_shaders.h"
#include "pr/time.h"

#include "render_forward/src/kRenderForwardBackgroundShaders.h"
#include "render_forward/src/kRenderForwardBackgroundSlotShaders.h"
#include "render_forward/src/kRenderForwardProbesShaders.h"
#include "render_forward/src/render_forward_uniforms.h"
#include "render_forward_shaders/RenderLibraryForwardShaders.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The formats of a view's color and its depth.
constexpr PrGpuFormat kColorFormat = PrGpuFormat_Rgba16F;
constexpr PrGpuFormat kDepthFormat = PrGpuFormat_D32F;

// The shader libraries, one for each pass's entry points. The first is the renderer's own, and the others are its
// passes that call the shader set's materials (PrRenderForwardShaders).
enum {
    Library_Background,
    Library_Probes,
    Library_DepthMask,
    Library_Surfaces,
    Library_Count,
};
typedef uint8_t Library;
constexpr uint32_t kOwnLibraryCount = Library_DepthMask;

// What a pipeline draws.
enum {
    PipelineKind_Depth,         // depth alone, of materials that are opaque everywhere
    PipelineKind_DepthMask,     // depth alone, of masked materials
    PipelineKind_Surface,       // the surfaces of one material type on one geometry, shaded as they are drawn
    PipelineKind_Background,
    PipelineKind_Probes,        // the spheres of a probe volume's view (PrRenderForwardProbeView)
};
typedef uint8_t PipelineKind;

// The states that a pipeline is made for.
struct PipelineKey {
    PipelineKind kind;
    PrRenderDrawCullFlags cull;
    uint8_t samples;
    bool shadow;                  // draws the light's view, whose depth grows with distance
    bool blend;                   // blends over the target, and tests depth without writing it
    uint32_t geometry;            // the geometry of the shader set that the pipeline draws
    uint32_t shader;              // the shader of the set that a surface's pipeline shades with
    PrRenderShadingClass shading; // the class of a surface's pipeline
};

// A pipeline that the renderer made, and the states that it was made for, as one number.
struct Pipeline {
    uint64_t packed;
    PrGpuPipeline pipeline;
};

// A forward renderer: its shader libraries, its pipelines, and what stands in for a texture that a pass does not have.
struct RenderForward {
    PrRender* render;
    PrGpuDevice* device;
    const PrRenderShaderSet* shaders;
    const PrRenderForwardShaders* passes;                     // the passes compiled with `shaders`
    bool bindless;                                            // the shaders reach resources by handle, not by slot
    PrGpuShaderLibrary* PR_NULLABLE libraries[Library_Count]; // by library

    // The pipelines of the draws, which a pass makes when it first draws with one, and the time that making them took.
    RawArray<Pipeline> pipelines;
    double pipelineSeconds;

    PrGpuTexture white;             // one white texel, which a pass binds for a texture that it does not read
    PrGpuSampler whiteSampler;
    PrGpuSampler behindSampler;     // filters the scene behind a surface between texels and between levels
};

// A library's bytes for a device with bindless, and for the slots alone.
struct LibraryBytes {
    PrByteView handles;
    PrByteView slots;
};

// The libraries that are the renderer's own, whatever its shader set. The probes' spheres read a volume, which only a
// device with bindless has.
constexpr LibraryBytes kLibraries[kOwnLibraryCount] = {
    {
        {kRenderForwardBackgroundShaders, sizeof(kRenderForwardBackgroundShaders)},
        {kRenderForwardBackgroundSlotShaders, sizeof(kRenderForwardBackgroundSlotShaders)},
    },
    {{kRenderForwardProbesShaders, sizeof(kRenderForwardProbesShaders)}, {}},
};

// Makes the shader libraries and the white texel.
PrStatus createDeviceObjects(RenderForward* f) {
    for (uint32_t i = 0; i < Library_Count; ++i) {
        PrByteView code{};
        if (i < kOwnLibraryCount) {
            code = f->bindless ? kLibraries[i].handles : kLibraries[i].slots;
        } else {
            const PrRenderForwardShaders& p = *f->passes;
            if (i == Library_DepthMask)
                code = f->bindless ? p.depthMaskHandles : p.depthMaskSlots;
            else
                code = f->bindless ? p.surfaceHandles : p.surfaceSlots;
        }
        if (code.size == 0)
            continue;
        PrStatus status = prGpuShaderLibraryCreate(f->device, code.data, code.size, &f->libraries[i]);
        if (status != PrStatus_Ok)
            return status == PrStatus_InvalidData ? PrStatus_NotSupported : status;
    }
    PrGpuTextureDesc whiteDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
    whiteDesc.name = "render forward white";
    PrStatus status = prGpuTextureCreate(f->device, &whiteDesc, &f->white);
    if (status != PrStatus_Ok)
        return status;
    const uint8_t white[4] = {255, 255, 255, 255};
    PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{1, 1});
    prGpuTextureUpload(f->device, f->white, &region, white, 4, 4);
    PrGpuSamplerDesc sampler = prGpuSamplerDescDefault(PrGpuFilter_Nearest, PrGpuAddress_Repeat);
    status = prGpuSamplerIntern(f->device, &sampler, &f->whiteSampler);
    if (status != PrStatus_Ok)
        return status;
    PrGpuSamplerDesc behind = prGpuSamplerDescDefault(PrGpuFilter_Linear, PrGpuAddress_Clamp);
    behind.mip = PrGpuFilter_Linear;
    return prGpuSamplerIntern(f->device, &behind, &f->behindSampler);
}

// ---------------------------------------------------------------------------------------------------------------------
// Pipelines

uint64_t packKey(const PipelineKey& key) {
    return uint64_t(key.kind) | uint64_t(key.cull) << 4 | uint64_t(key.samples) << 8 | uint64_t(key.shadow) << 12 |
        uint64_t(key.blend) << 13 | uint64_t(key.shading) << 14 | uint64_t(key.geometry) << 16 | uint64_t(key.shader) << 32;
}

// Sets the states of a pipeline that draws a geometry with a depth test. A triangle faces front if its vertices run
// counterclockwise on the target, or clockwise for a mirrored draw. The light's view keeps both faces, so that a
// surface shadows what lies behind its back faces too.
void setDrawStates(const RenderForward* f, PrGpuGraphicsPipelineDesc* desc, const PipelineKey& key) {
    prRenderGeometryVertexLayout(f->shaders, key.geometry, &desc->vertexLayout);
    desc->depthTest = true;
    desc->formats.depthStencil = kDepthFormat;
    desc->formats.samples = key.samples;
    desc->frontClockwise = (key.cull & PrRenderDrawCullFlag_Mirrored) != 0;
    desc->cull = (key.cull & PrRenderDrawCullFlag_DoubleSided) != 0 || key.shadow ? PrGpuCull_None : PrGpuCull_Back;
}

PrGpuGraphicsPipelineDesc describePipeline(const RenderForward* f, const PipelineKey& key) {
    switch (key.kind) {
        case PipelineKind_Depth:
        case PipelineKind_DepthMask: {
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(f->libraries[Library_DepthMask]);
            setDrawStates(f, &desc, key);
            desc.vertex = f->passes->depthMaskVertex[key.geometry];
            if (key.kind == PipelineKind_DepthMask)
                desc.fragment = f->passes->depthMaskFragment[key.geometry];
            desc.depthWrite = true;
            desc.depthCompare = key.shadow ? PrGpuCompare_Less : PrGpuCompare_Greater;
            desc.name = "render depth";
            return desc;
        }
        case PipelineKind_Surface: {
            // Surfaces shade only where they are the nearest that the depth pass drew. The fragment shader is the one
            // that the shader set compiled for the geometry and the material type.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(f->libraries[Library_Surfaces]);
            setDrawStates(f, &desc, key);
            desc.vertex = f->passes->surfaceVertex[key.geometry];
            desc.fragment = f->passes->surfaceFragment[key.shading][key.shader];
            desc.depthCompare = PrGpuCompare_GreaterEqual;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            if (key.blend)
                desc.blend[0] = prGpuBlendPremultiplied();
            desc.name = "render forward";
            return desc;
        }
        case PipelineKind_Probes: {
            // The spheres write their own depth, and hide and are hidden by the surfaces.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(f->libraries[Library_Probes]);
            desc.vertex = "probesVertex";
            desc.fragment = "probesPixel";
            desc.depthTest = true;
            desc.depthWrite = true;
            desc.depthCompare = PrGpuCompare_Greater;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.formats.depthStencil = kDepthFormat;
            desc.formats.samples = key.samples;
            desc.name = "render forward probes";
            return desc;
        }
        default: {
            // The background lies at the far plane, whose depth is 0: it passes only where no surface was drawn.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(f->libraries[Library_Background]);
            desc.vertex = "backgroundVertex";
            desc.fragment = "backgroundPixel";
            desc.depthTest = true;
            desc.depthCompare = PrGpuCompare_GreaterEqual;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.formats.depthStencil = kDepthFormat;
            desc.formats.samples = key.samples;
            desc.name = "render background";
            return desc;
        }
    }
}

// Returns the pipeline for `key`, which the call makes if the renderer has none. Returns zero if the device makes no
// such pipeline.
PrGpuPipeline pipelineFor(RenderForward* f, const PipelineKey& key) {
    uint64_t packed = packKey(key);
    for (uint32_t i = 0; i < f->pipelines.count; ++i) {
        if (f->pipelines.data[i].packed == packed)
            return f->pipelines.data[i].pipeline;
    }
    PrGpuGraphicsPipelineDesc desc = describePipeline(f, key);
    PrGpuPipeline made{};
    PrTimePerf began = prTimePerfNow();
    prGpuPipelineCreateGraphics(f->device, &desc, &made);
    f->pipelineSeconds += prTimePerfSeconds(began, prTimePerfNow());
    f->pipelines.push(Pipeline{.packed = packed, .pipeline = made});
    return made;
}

// ---------------------------------------------------------------------------------------------------------------------
// Draws

// What the passes of one view read while the graph records them, in the graph's memory. The light's view has one for
// the shadow map's pass.
struct ViewContext {
    RenderForward* forward;
    PrGpuGraph* graph;
    RenderForwardUniforms uniforms;
    PrRenderContentView* const* contents;   // by content of the frame
    uint32_t contentCount;
    PrGpuGraphBuffer materials;             // the renderer's materials' records
    PrRenderClusters clusters;              // the view's lights
    PrRenderShadingClass shading;           // the class that the view's lights take (prRenderShadingClass)

    // The cube that a pass binds as the environment on a device without bindless, and its sampler.
    PrGpuTexture environment;
    PrGpuSampler environmentSampler;

    uint8_t samples;
    bool shadow;                                  // the light's view
    PrGpuGraphTexture shadowMap;                  // the shadow map that the view's surfaces read, or none
    PrGpuGraphBuffer shadowRanges;                // the ranges of the shadow map's depths, or none
    PrGpuGraphTexture behind;                     // the scene behind the view's blended draws, or none
    const PrRenderProbeFrame* PR_NULLABLE probes; // the probe volume that the view's surfaces read, or none
    PrUVec2 extent;
};

// What a pass binds through slots of the renderer's own, on a device without bindless.
enum {
    BindFlag_Shadows = 1u << 0,     // the shaders read the shadow map
    BindFlag_Environment = 1u << 1, // the shaders read the environment
    BindFlag_Tables = 1u << 2,      // the shaders read the shader set's tables
    BindFlag_Lights = 1u << 3,      // the shaders read the light set and its clusters
    BindFlag_Shading = BindFlag_Shadows | BindFlag_Environment | BindFlag_Tables | BindFlag_Lights,
};
typedef uint32_t BindFlags;

// What a pass draws with while the graph records it: the view's uniforms with the handles of the frame's textures that
// the pass reads, the states of its pipelines, and the pipeline that it has bound.
struct PassState {
    const ViewContext* view;
    PrGpuPass* pass;
    RenderForwardUniforms uniforms;
    PrGpuTexture shadowMap;         // the shadow map, or the white texel for a pass without one
    PipelineKey key;                // the pass's states, with the request's for each draw
    BindFlags binds;
    PrGpuPipeline bound;
    bool slotsBound;                // the pass bound the frame's resources to slots
};

// Returns the state that a pass of a view starts from. A pass that `shades` reads the view's shadow map, and one that
// `readsBehind` the scene behind the view's blended draws, where the view has them.
PassState passState(const ViewContext& c, PrGpuPass* pass, bool shades, bool readsBehind) {
    PassState state{.view = &c, .pass = pass, .uniforms = c.uniforms, .shadowMap = c.forward->white};
    state.key = PipelineKey{.samples = c.samples, .shadow = c.shadow};
    if (shades && c.shadowMap.id != 0) {
        state.shadowMap = prGpuGraphTexture(c.graph, c.shadowMap);
        state.uniforms.shadow.map = state.shadowMap.id;
        if (c.shadowRanges.id != 0)
            state.uniforms.shadow.ranges = prGpuGraphBuffer(c.graph, c.shadowRanges).id;
    }
    if (shades && c.clusters.cells.id != 0)
        state.uniforms.clusters = prRenderClustersRecord(&c.clusters, c.graph);
    if (readsBehind && c.behind.id != 0) {
        state.uniforms.behind = PrRenderBehindRecord{
            .texture = prGpuGraphTexture(c.graph, c.behind).id,
            .sampler = c.forward->behindSampler.id,
            .lastLevel = float(prGpuMipLevels(c.extent) - 1),
        };
    }
    return state;
}

// The slots of the renderer's pipelines at which a content binds its records and its materials' textures
// (render_forward_uniforms.h).
constexpr PrRenderContentSlots kContentSlots = {
    .instances = PR_RENDER_SLOT_INSTANCES,
    .draws = PR_RENDER_SLOT_DRAWS,
    .parts = PR_RENDER_SLOT_PARTS,
    .materialTextureCount = PR_RENDER_SLOT_MATERIAL_TEXTURES,
    .materialTextures = {
        PR_RENDER_SLOT_MATERIAL_TEXTURE_0,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_1,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_2,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_3,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_4,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_5,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_6,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_7,
        PR_RENDER_SLOT_MATERIAL_TEXTURE_8,
    },
};
static_assert(PR_RENDER_SLOT_MATERIAL_TEXTURES == 9);

// Makes a pipeline current with the pass's uniforms and, through slots, the frame's resources that the pass reads.
// Every pipeline of the renderer declares each resource at the slot of render_forward_uniforms.h.
void usePipeline(PassState* state, PrGpuPipeline pipeline) {
    if (state->bound.id == pipeline.id)
        return;
    const ViewContext& c = *state->view;
    const RenderForward* f = c.forward;
    PrGpuCommands* commands = prGpuPassCommands(state->pass);
    state->bound = pipeline;
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetUniforms(commands, &state->uniforms, sizeof(state->uniforms));
    if (f->bindless || state->slotsBound)
        return;
    state->slotsBound = true;
    PrGpuBuffer materials = prGpuGraphBuffer(c.graph, c.materials);
    prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_MATERIALS, materials, 0);
    if ((state->binds & BindFlag_Shadows) != 0)
        prGpuCommandsSetTexture(commands, PR_RENDER_SLOT_SHADOW_MAP, state->shadowMap, PrGpuSampler{});
    if ((state->binds & BindFlag_Environment) != 0)
        prGpuCommandsSetTexture(commands, PR_RENDER_SLOT_ENVIRONMENT, c.environment, c.environmentSampler);
    if ((state->binds & BindFlag_Tables) != 0)
        prGpuCommandsSetTexture(commands, PR_RENDER_SLOT_TABLES, prRenderTableTexture(f->render), PrGpuSampler{});
    if ((state->binds & BindFlag_Lights) != 0) {
        // A view without a light set, or of an empty one, reads neither buffer, and the materials' stand in for them.
        PrGpuBuffer lights = c.clusters.lights.id != 0 ? prGpuGraphBuffer(c.graph, c.clusters.lights) : materials;
        PrGpuBuffer cells = c.clusters.cells.id != 0 ? prGpuGraphBuffer(c.graph, c.clusters.cells) : materials;
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_LIGHTS, lights, 0);
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_LIGHT_CLUSTERS, cells, 0);
    }
}

// Unbinds the textures and the light buffers that a pass bound to slots, so that a later pass may write them.
void unbindSlots(PassState* state) {
    if (!state->slotsBound)
        return;
    PrGpuCommands* commands = prGpuPassCommands(state->pass);
    if ((state->binds & BindFlag_Shadows) != 0)
        prGpuCommandsSetTexture(commands, PR_RENDER_SLOT_SHADOW_MAP, PrGpuTexture{}, PrGpuSampler{});
    if ((state->binds & BindFlag_Environment) != 0)
        prGpuCommandsSetTexture(commands, PR_RENDER_SLOT_ENVIRONMENT, PrGpuTexture{}, PrGpuSampler{});
    if ((state->binds & BindFlag_Tables) != 0)
        prGpuCommandsSetTexture(commands, PR_RENDER_SLOT_TABLES, PrGpuTexture{}, PrGpuSampler{});
    if ((state->binds & BindFlag_Lights) != 0) {
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_LIGHTS, PrGpuBuffer{}, 0);
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_LIGHT_CLUSTERS, PrGpuBuffer{}, 0);
    }
}

// Returns the pipeline of a content's draw in the pass (PrRenderPipelineFn): of the pass's kind, for the draw's
// geometry, material and culling. A surface's pipeline is the shader set's for the geometry and the variant's type.
PrRenderPassPipeline passPipeline(void* PR_NULLABLE context, const PrRenderPipelineRequest* request) {
    PassState* state = static_cast<PassState*>(context);
    RenderForward* f = state->view->forward;
    PipelineKey key = state->key;
    key.cull = request->cull;
    key.geometry = request->geometry;
    if (key.kind == PipelineKind_Surface) {
        key.shader = prRenderShaderSetShader(f->shaders, request->geometry, request->variant);
        key.shading = state->view->shading;
        if (key.shader == kPrRenderNoShader || f->passes->surfaceFragment[key.shading][key.shader].size == 0)
            return PrRenderPassPipeline{};
    }
    PrGpuPipeline pipeline = pipelineFor(f, key);
    if (pipeline.id == 0)
        return PrRenderPassPipeline{};
    usePipeline(state, pipeline);
    return PrRenderPassPipeline{pipeline, f->bindless ? nullptr : &kContentSlots};
}

// Issues every content's draws of `category` with pipelines of `kind`.
void drawContents(PassState* state, PrRenderDrawCategory category, PipelineKind kind, bool blend) {
    const ViewContext& c = *state->view;
    state->key.kind = kind;
    state->key.blend = blend;
    PrRenderDrawPass draw{
        .graph = c.graph,
        .pass = state->pass,
        .category = category,
        .pipeline = passPipeline,
        .context = state,
    };
    if (state->uniforms.behind.lastLevel >= 0) {
        draw.behind = PrGpuTexture{state->uniforms.behind.texture};
        draw.behindSampler = c.forward->behindSampler;
    }
    for (uint32_t i = 0; i < c.contentCount; ++i)
        prRenderContentDraw(c.contents[i], &draw);
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Draws the depth of a view's opaque and masked draws, and of the light's view of the blended draws too. A blended draw
// stops the part of the light that it covers (renderAlphaStopsLight).
void drawDepth(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, false, false);
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Depth, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_DepthMask, false);
    if (c.shadow)
        drawContents(&state, PrRenderDrawCategory_Blend, PipelineKind_DepthMask, false);
    unbindSlots(&state);
}

// Draws the frame's environment wherever the pass's depth holds no surface.
void drawBackground(PassState* state) {
    PipelineKey key{.kind = PipelineKind_Background, .samples = state->view->samples};
    PrGpuPipeline pipeline = pipelineFor(state->view->forward, key);
    if (pipeline.id == 0)
        return;
    usePipeline(state, pipeline);
    prGpuPassDraw(state->pass, 3, 1, 0, 0);
}

// Draws a sphere at each probe of the frame's volume, if the view shows them.
void drawProbes(PassState* state) {
    const ViewContext& c = *state->view;
    const PrRenderProbeRecord& probes = state->uniforms.probes;
    if (state->uniforms.probeView == kRenderForwardProbeViewNone || probes.countX == 0)
        return;
    PipelineKey key{.kind = PipelineKind_Probes, .samples = c.samples};
    PrGpuPipeline pipeline = pipelineFor(c.forward, key);
    if (pipeline.id == 0)
        return;
    usePipeline(state, pipeline);
    prGpuPassDraw(state->pass, 6, probes.countX * probes.countY * probes.countZ, 0, 0);
}

// Draws the view's surfaces: the opaque and masked draws where the depth pass drew them, then the background behind
// them, and then the blended draws over both, unless a pass of their own draws those.
void drawSurfaces(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    // A view with the scene behind its blended draws draws them in a pass of their own, which reads it.
    PassState state = passState(c, pass, true, false);
    state.binds = BindFlag_Shading;
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Surface, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_Surface, false);
    drawProbes(&state);
    drawBackground(&state);
    if (c.behind.id == 0)
        drawContents(&state, PrRenderDrawCategory_Blend, PipelineKind_Surface, true);
    unbindSlots(&state);
}

// Draws the blended draws alone, over the color that the surfaces' pass drew, where the draws that read the scene
// behind them sample that texture.
void drawBlendedOver(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, true, true);
    state.binds = BindFlag_Shading;
    drawContents(&state, PrRenderDrawCategory_Blend, PipelineKind_Surface, true);
    unbindSlots(&state);
}

// Declares that a pass draws a view's contents, and if it shades, that it reads the view's shadow map.
void useDraws(PrGpuGraph* graph, PrGpuGraphPass pass, const ViewContext& c, bool shades) {
    prGpuGraphUseBuffer(graph, pass, c.materials, PrGpuAccessFlag_ShaderRead);
    if (shades && c.clusters.cells.id != 0) {
        prGpuGraphUseBuffer(graph, pass, c.clusters.cells, PrGpuAccessFlag_FragmentRead);
        prGpuGraphUseBuffer(graph, pass, c.clusters.lights, PrGpuAccessFlag_FragmentRead);
    }
    for (uint32_t i = 0; i < c.contentCount; ++i)
        prRenderContentUse(c.contents[i], graph, pass);
    if (shades && c.shadowMap.id != 0)
        prGpuGraphUseTexture(graph, pass, c.shadowMap, PrGpuAccessFlag_FragmentRead);
    if (shades && c.shadowRanges.id != 0)
        prGpuGraphUseBuffer(graph, pass, c.shadowRanges, PrGpuAccessFlag_FragmentRead);
    if (shades && c.probes != nullptr)
        prRenderProbeFrameUse(c.probes, graph, pass, PrGpuAccessFlag_FragmentRead);
}

// Selects what a view sees of each of the frame's contents, and returns the contents' views in the graph's memory, with
// the sums of their blended draws and of those that read the scene behind them.
PrRenderContentView* const* selectContents(PrGpuGraph* graph, const PrRenderForwardDesc& desc,
        const PrRenderContentViewDesc& view, uint32_t* blended, uint32_t* behind) {
    PrRenderContentView** views = static_cast<PrRenderContentView**>(
        prGpuGraphAlloc(graph, sizeof(PrRenderContentView*) * (desc.contentCount > 0 ? desc.contentCount : 1)));
    *blended = 0;
    *behind = 0;
    for (uint32_t i = 0; i < desc.contentCount; ++i) {
        PrRenderContentViewInfo info{};
        views[i] = prRenderContentSelect(desc.contents[i], graph, &view, &info);
        *blended += info.blended;
        *behind += info.behind;
    }
    return views;
}

// Returns a copy of the context of a view's passes in the graph's memory, which the view's passes share.
ViewContext* viewContext(PrGpuGraph* graph, const ViewContext& context) {
    ViewContext* held = static_cast<ViewContext*>(prGpuGraphAlloc(graph, sizeof(ViewContext)));
    *held = context;
    return held;
}

// What a pass that fills the scene behind a view's blended draws reads while the graph records it.
struct BehindContext {
    PrGpuGraph* graph;
    PrGpuGraphTexture source;       // the view's color
    PrGpuGraphTexture behind;
    PrUVec2 extent;
};

// Copies the view's color into the first level of the scene behind its blended draws.
void recordBehindCopy(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const BehindContext& c = *static_cast<const BehindContext*>(context);
    PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, c.extent);
    prGpuCommandsCopyTexture(commands, prGpuGraphTexture(c.graph, c.source), &region,
        prGpuGraphTexture(c.graph, c.behind), &region);
}

// Fills the levels of the scene behind the view's blended draws, each from the one before it.
void recordBehindLevels(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const BehindContext& c = *static_cast<const BehindContext*>(context);
    prGpuCommandsGenerateMipmaps(commands, prGpuGraphTexture(c.graph, c.behind), PrGpuAccessFlag_ShaderRead);
}

// Adds the work that fills the scene behind a view's blended draws: a copy of `source`, the view's color, into its
// first level, unless a pass resolved into that level and `source` is none, and then its other levels.
void addBehindFill(PrGpuGraph* graph, PrGpuGraphTexture source, PrGpuGraphTexture behind, PrUVec2 extent) {
    BehindContext* context = static_cast<BehindContext*>(prGpuGraphAlloc(graph, sizeof(BehindContext)));
    *context = BehindContext{graph, source, behind, extent};
    if (source.id != 0) {
        PrGpuGraphPass copy = prGpuGraphAddWork(graph, "render behind copy", recordBehindCopy, context);
        prGpuGraphUseTexture(graph, copy, source, PrGpuAccessFlag_CopyRead);
        prGpuGraphUseTexture(graph, copy, behind, PrGpuAccessFlag_CopyWrite);
    }
    PrGpuGraphPass levels = prGpuGraphAddWork(graph, "render behind levels", recordBehindLevels, context);
    prGpuGraphUseTexture(graph, levels, behind, PrGpuAccessFlag_ShaderRead);
}

// ---------------------------------------------------------------------------------------------------------------------
// The frame

// Returns the uniforms that every view of the frame starts from: the frame's lights, environment and time, the handles
// of the renderer's records, and the stand-ins of the textures that a pass reads only if it has them. Writes the index
// of the light that casts the shadow to the shadow, or kPrRenderNoLight if none does.
RenderForwardUniforms frameUniforms(const RenderForward* f, const PrRenderForwardDesc& desc,
        const PrRenderFrameEnvironment& environment, const PrRenderFrameLights& lights) {
    PrRender* r = f->render;
    RenderForwardUniforms u{};
    u.materials = prRenderMaterialBuffer(r).id;
    u.tables = prRenderTableTexture(r).id;
    u.time = desc.time;
    u.environment = prRenderEnvironmentRecordFromFrame(&environment);
    u.shadow.map = f->white.id;
    u.behind = PrRenderBehindRecord{.texture = f->white.id, .sampler = f->whiteSampler.id, .lastLevel = -1};
    u.camera.exposure = 1;
    u.clusters.lights = lights.buffer.id;
    u.clusters.lightCount = lights.count;
    u.shadow.light = lights.shadowCaster;
    if (desc.probes != nullptr && f->bindless)
        u.probes = desc.probes->record;
    return u;
}

// Adds the frame's shadow map, each content's light view and the pass that draws the map in the light's view of
// `uniforms`, and returns the map.
PrGpuGraphTexture addShadowMap(RenderForward* f, PrGpuGraph* graph, const PrRenderForwardDesc& desc,
        const RenderForwardUniforms& uniforms, const PrMatrix4& worldToLight, PrGpuGraphBuffer materials) {
    uint32_t mapSize = desc.shadowMapSize;
    PrGpuTextureDesc mapDesc = prGpuTextureDesc2d(kDepthFormat, PrUVec2{mapSize, mapSize},
        PrGpuTextureUsageFlag_DepthStencil | PrGpuTextureUsageFlag_Sampled);
    mapDesc.name = "render shadow map";
    PrGpuGraphTexture shadowMap = prGpuGraphAddTexture(graph, &mapDesc);
    PrRenderContentViewDesc view{
        .area = prRenderAreaFromLight(&worldToLight, uniforms.shadow.texel),
        .mask = kPrRenderVisibilityShadow,
        .casters = true,
    };
    uint32_t blended = 0;
    uint32_t behind = 0;
    RenderForwardUniforms lightUniforms = uniforms;
    lightUniforms.view = kPrRenderViewLight;
    ViewContext* context = viewContext(graph, ViewContext{
        .forward = f,
        .graph = graph,
        .uniforms = lightUniforms,
        .contents = selectContents(graph, desc, view, &blended, &behind),
        .contentCount = desc.contentCount,
        .materials = materials,
        .samples = 1,
        .shadow = true,
    });
    PrGpuGraphPassDesc passDesc{
        .name = "render shadow map",
        .viewCount = 1,
        .depthStencil = {.texture = shadowMap, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep},
        .clearDepth = 1,
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &passDesc, drawDepth, context);
    useDraws(graph, pass, *context, false);
    return shadowMap;
}

// ---------------------------------------------------------------------------------------------------------------------
// Views

// Returns the uniforms of a view: the frame's, with the view's camera, its extent and its exposure. A view that is not
// `shadowed` shades without the shadow map.
RenderForwardUniforms viewUniforms(const RenderForwardUniforms& frame, const PrRenderForwardViewDesc& view,
        bool shadowed) {
    RenderForwardUniforms u = frame;
    u.camera = prRenderCameraRecordFromCamera(&view.camera, view.extent, view.exposure > 0 ? view.exposure : 1);
    u.view = kPrRenderViewCamera;
    if (!shadowed)
        u.shadow.light = kPrRenderNoLight;
    if (u.probes.countX != 0 && view.probeView != PrRenderForwardProbeView_None) {
        u.probeView = kRenderForwardProbeViewIrradiance;
        if (view.probeView == PrRenderForwardProbeView_Kinds)
            u.probeView = kRenderForwardProbeViewKinds;
        else if (view.probeView == PrRenderForwardProbeView_Offsets)
            u.probeView = kRenderForwardProbeViewOffsets;
        else if (view.probeView == PrRenderForwardProbeView_Residuals)
            u.probeView = kRenderForwardProbeViewResiduals;
        float smallest = u.probes.spacing.x < u.probes.spacing.y ? u.probes.spacing.x : u.probes.spacing.y;
        u.probeRadius = 0.15f * (smallest < u.probes.spacing.z ? smallest : u.probes.spacing.z);
    }
    return u;
}

// Returns the most samples per pixel, of at most `samples`, that the device draws with.
uint8_t supportedSamples(const RenderForward* f, uint8_t samples) {
    uint32_t counts = prGpuDeviceInfo(f->device).sampleCounts;
    for (uint8_t count = 8; count > 1; count /= 2) {
        if (count <= samples && (counts & count) != 0)
            return count;
    }
    return 1;
}

// Adds a texture of the frame of `extent`, with `samples` per pixel and `levels` levels, and returns it.
PrGpuGraphTexture addTarget(PrGpuGraph* graph, PrGpuFormat format, PrUVec2 extent, PrGpuTextureUsageFlags usage,
        uint8_t samples, uint8_t levels) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent, usage);
    desc.samples = samples;
    desc.levels = levels;
    return prGpuGraphAddTexture(graph, &desc);
}

// Adds the pass that draws the depth of a view's opaque and masked draws into `depth`.
void addDepthPass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture depth) {
    PrGpuGraphPassDesc desc{
        .name = "render depth",
        .viewCount = 1,
        .depthStencil = {.texture = depth, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep},
        .clearDepth = 0,
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawDepth, context);
    useDraws(graph, pass, *context, false);
}

// Returns the color attachment of a pass that draws into `color`, or with more than one sample into `multisampled`,
// which it resolves into `resolve` and keeps if `keepsSamples`.
PrGpuGraphAttachment colorAttachment(PrGpuGraphTexture color, PrGpuGraphTexture multisampled, PrGpuGraphTexture resolve,
        PrGpuLoad load, bool keepsSamples) {
    if (multisampled.id == 0)
        return PrGpuGraphAttachment{.texture = color, .load = load, .store = PrGpuStore_Keep};
    PrGpuStore store = keepsSamples ? PrGpuStore_ResolveKeep : PrGpuStore_Resolve;
    return PrGpuGraphAttachment{.texture = multisampled, .resolve = resolve, .load = load, .store = store};
}

// Adds the pass that draws a view's surfaces where they are the nearest that the depth pass drew, over the background.
// With the scene behind the view's blended draws, the pass draws what does not blend, and its color becomes that scene:
// with more than one sample it resolves into `behind` and keeps its samples. Otherwise it draws the blended draws too.
void addSurfacesPass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture color, PrGpuGraphTexture multisampled,
        PrGpuGraphTexture depth, PrGpuGraphTexture behind, PrGpuStore depthStore) {
    // The blended pass draws over this pass's color and depth.
    bool resolvesBehind = behind.id != 0;
    PrGpuGraphTexture resolve = resolvesBehind ? behind : color;
    PrGpuStore store = resolvesBehind ? PrGpuStore_Keep : depthStore;
    PrGpuGraphPassDesc desc{
        .name = "render surfaces",
        .viewCount = 1,
        .colorCount = 1,
        .color = {colorAttachment(color, multisampled, resolve, PrGpuLoad_Clear, resolvesBehind)},
        .depthStencil = {.texture = depth, .load = PrGpuLoad_Keep, .store = store},
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawSurfaces, context);
    useDraws(graph, pass, *context, true);
}

// Adds the pass that draws a view's blended draws over the color and the depth that the surfaces' pass drew, where the
// draws that read the scene behind them sample `behind`.
void addBlendedPass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture color, PrGpuGraphTexture multisampled,
        PrGpuGraphTexture depth, PrGpuGraphTexture behind, PrGpuStore depthStore) {
    PrGpuGraphPassDesc desc{
        .name = "render blended",
        .viewCount = 1,
        .colorCount = 1,
        .color = {colorAttachment(color, multisampled, color, PrGpuLoad_Keep, false)},
        .depthStencil = {.texture = depth, .load = PrGpuLoad_Keep, .store = depthStore},
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawBlendedOver, context);
    useDraws(graph, pass, *context, true);
    prGpuGraphUseTexture(graph, pass, behind, PrGpuAccessFlag_FragmentRead);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderForward : RenderForward {};

PrStatus prRenderForwardCreate(PrRender* render, const PrRenderForwardShaders* PR_NULLABLE shaders,
        PrRenderForward* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrRenderForwardShaders* passes = shaders != nullptr ? shaders : renderLibraryForwardShaders();
    PR_ASSERT(passes->set == prRenderShaderSet(render));
    PrRenderForward* f = allocZeroed<PrRenderForward>();
    f->render = render;
    f->device = prRenderDevice(render);
    f->shaders = prRenderShaderSet(render);
    f->passes = passes;
    f->bindless = (prGpuDeviceInfo(f->device).features & PrGpuFeatureFlag_Bindless) != 0;
    PrStatus status = createDeviceObjects(f);
    if (status != PrStatus_Ok) {
        prRenderForwardDestroy(f);
        return status;
    }
    *out = f;
    return PrStatus_Ok;
}

void prRenderForwardDestroy(PrRenderForward* PR_NULLABLE forward) {
    if (forward == nullptr)
        return;
    RenderForward* f = forward;
    for (uint32_t i = 0; i < f->pipelines.count; ++i)
        prGpuPipelineRelease(f->device, f->pipelines.data[i].pipeline);
    f->pipelines.reset();
    prGpuTextureRelease(f->device, f->white);
    for (PrGpuShaderLibrary* library : f->libraries)
        prGpuShaderLibraryDestroy(library);
    prMemoryFree(forward);
}

PrRenderForwardPipelineInfo prRenderForwardPipelineInfo(const PrRenderForward* forward) {
    return PrRenderForwardPipelineInfo{.count = forward->pipelines.count, .seconds = forward->pipelineSeconds};
}

PrRenderForwardViewDesc prRenderForwardViewDescDefault(void) {
    return PrRenderForwardViewDesc{
        .camera = {.view = prMatrix4Identity(), .projection = prMatrix4Identity()},
        .samples = 4,
        .mask = 0xffffffffu,
        .exposure = 1,
        .shadows = true,
    };
}

PrRenderForwardDesc prRenderForwardDescDefault(void) {
    return PrRenderForwardDesc{.shadowMapSize = 2048, .clusters = prRenderClusterOptionsDefault()};
}

void prRenderForwardAdd(PrRenderForward* forward, PrGpuGraph* graph, const PrRenderForwardDesc* desc,
        PrRenderForwardViewTextures* PR_NULLABLE out) {
    RenderForward* f = forward;
    PrRender* r = f->render;
    for (uint32_t i = 0; i < desc->viewCount; ++i)
        out[i] = PrRenderForwardViewTextures{};

    // The frame: its uniforms, the renderer's records in the graph, and the shadow map.
    PrRenderFrameEnvironment environment = desc->environment;
    if (environment.cube.id == 0)
        environment = prRenderFrameEnvironmentBlack(r);
    PrRenderFrameLights lights = prRenderSceneFrameLights(r, desc->lights);
    RenderForwardUniforms uniforms = frameUniforms(f, *desc, environment, lights);
    PrGpuGraphBuffer materials = prGpuGraphImportBuffer(graph, prRenderMaterialBuffer(r), PrGpuAccessFlag_ShaderRead);
    PrGpuGraphTexture shadowMap{};
    PrGpuGraphBuffer shadowRanges{};
    if (uniforms.shadow.light != kPrRenderNoLight && desc->shadowMapSize != 0) {
        PrMatrix4 worldToLight{};
        uint32_t light = uniforms.shadow.light;
        uniforms.shadow = prRenderShadowFit(&lights.lights[light], desc->contents, desc->contentCount,
            desc->shadowMapSize, &worldToLight);
        uniforms.shadow.light = light;
        uniforms.shadow.map = f->white.id;
        shadowMap = addShadowMap(f, graph, *desc, uniforms, worldToLight, materials);
        shadowRanges = prRenderShadowRangesAdd(r, graph, shadowMap, desc->shadowMapSize);
    }
    if (shadowMap.id == 0)
        uniforms.shadow.light = kPrRenderNoLight;

    for (uint32_t i = 0; i < desc->viewCount; ++i) {
        const PrRenderForwardViewDesc& view = desc->views[i];
        PrUVec2 extent = view.extent;
        if (extent.x == 0 || extent.y == 0)
            continue;
        // The view: its uniforms, what it sees of each content, and its targets.
        bool shadowed = view.shadows && shadowMap.id != 0;
        RenderForwardUniforms viewed = viewUniforms(uniforms, view, shadowed);
        uint8_t samples = supportedSamples(f, view.samples);
        PrRenderContentViewDesc seen{
            .area = prRenderAreaFromCamera(&view.camera, extent),
            .mask = view.mask & ~kPrRenderVisibilityShadow,
        };
        uint32_t blended = 0;
        uint32_t readsBehind = 0;
        PrRenderContentView* const* contents = selectContents(graph, *desc, seen, &blended, &readsBehind);
        PrRenderClusters clusters = prRenderClustersAdd(r, graph, &lights, &view.camera, &desc->clusters);
        PrGpuTextureUsageFlags sampledTarget = PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled;
        PrGpuGraphTexture behind{};
        if (readsBehind != 0 && blended != 0)
            behind = addTarget(graph, kColorFormat, extent, sampledTarget, 1, uint8_t(prGpuMipLevels(extent)));
        PrGpuGraphTexture color = addTarget(graph, kColorFormat, extent, sampledTarget, 1, 1);
        PrGpuTextureUsageFlags depthUsage = PrGpuTextureUsageFlag_DepthStencil;
        if (view.keepsDepth)
            depthUsage |= PrGpuTextureUsageFlag_Sampled;
        PrGpuGraphTexture depth = addTarget(graph, kDepthFormat, extent, depthUsage, samples, 1);
        PrGpuGraphTexture multisampled{};
        if (samples > 1)
            multisampled = addTarget(graph, kColorFormat, extent, PrGpuTextureUsageFlag_RenderTarget, samples, 1);
        PrGpuStore depthStore = view.keepsDepth ? PrGpuStore_Keep : PrGpuStore_Discard;

        ViewContext* context = viewContext(graph, ViewContext{
            .forward = f,
            .graph = graph,
            .uniforms = viewed,
            .contents = contents,
            .contentCount = desc->contentCount,
            .materials = materials,
            .clusters = clusters,
            .shading = prRenderShadingClass(&lights),
            .environment = environment.cube,
            .environmentSampler = environment.sampler,
            .samples = samples,
            .shadowMap = shadowed ? shadowMap : PrGpuGraphTexture{},
            .shadowRanges = shadowed ? shadowRanges : PrGpuGraphBuffer{},
            .behind = behind,
            .probes = uniforms.probes.countX != 0 ? desc->probes : nullptr,
            .extent = extent,
        });
        addDepthPass(graph, context, depth);
        addSurfacesPass(graph, context, color, multisampled, depth, behind, depthStore);
        if (behind.id != 0) {
            addBehindFill(graph, multisampled.id != 0 ? PrGpuGraphTexture{} : color, behind, extent);
            addBlendedPass(graph, context, color, multisampled, depth, behind, depthStore);
        }
        out[i] = PrRenderForwardViewTextures{.color = color, .depth = view.keepsDepth ? depth : PrGpuGraphTexture{}};
    }
}

// The deferred frame renderer: the passes that draw a frame's views of its contents, each pixel of a stored surface lit
// once from what the G-buffer holds, on a device with bindless.

#include "pr/render_gbuffer.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/render_clusters.h"
#include "pr/render_content.h"
#include "pr/render_ray_shadows.h"
#include "pr/render_records.h"
#include "pr/render_shaders.h"
#include "pr/time.h"

#include "render_gbuffer/src/render_gbuffer_uniforms.h"
#include "render_gbuffer_shaders/RenderLibraryGbufferShaders.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The formats of a view's color and its depth. The G-buffer's targets are in the layout's formats.
constexpr PrGpuFormat kColorFormat = PrGpuFormat_Rgba16F;
constexpr PrGpuFormat kDepthFormat = PrGpuFormat_D32F;

// The shader libraries, one for each pass's entry points, which call the shader set's materials
// (PrRenderGbufferShaders).
enum {
    Library_DepthMask,
    Library_Geometry,
    Library_Light,
    Library_Surfaces,
    Library_Count,
};
typedef uint8_t Library;

// What a pipeline draws.
enum {
    PipelineKind_Depth,         // depth alone, of materials that are opaque everywhere
    PipelineKind_DepthMask,     // depth alone, of masked materials
    PipelineKind_Geometry,      // the G-buffer's surfaces of one material type that the layout stores, on one geometry
    PipelineKind_Surface,       // the surfaces of one material type on one geometry, shaded as they are drawn
    PipelineKind_Light,         // each pixel's surface, lit from what the G-buffer holds
};
typedef uint8_t PipelineKind;

// The states that a pipeline is made for.
struct PipelineKey {
    PipelineKind kind;
    PrRenderDrawCullFlags cull;
    bool shadow;                // draws the light's view, whose depth grows with distance
    bool blend;                 // a surface's pipeline that blends over what lies behind it

    // A depth pipeline of the camera's view that draws the types that the layout does not store, and a surface's
    // pipeline that draws them over the depth that it wrote.
    bool unstored;

    uint32_t geometry;            // the geometry of the shader set that the pipeline draws
    uint32_t shader;              // the shader of the set that a G-buffer's or a surface's pipeline draws with
    PrRenderShadingClass shading; // the class of a surface's or the lighting's pipeline
};

// A pipeline that the renderer made, and the states that it was made for, as one number.
struct Pipeline {
    uint64_t packed;
    PrGpuPipeline pipeline;
};

// A deferred renderer: its shader libraries, its pipelines, and what stands in for a texture that a pass does not have.
struct RenderGbuffer {
    PrRender* render;
    PrGpuDevice* device;
    const PrRenderShaderSet* shaders;
    const PrRenderGbufferShaders* passes;                     // the passes compiled with `shaders` and a layout
    PrGpuShaderLibrary* PR_NULLABLE libraries[Library_Count]; // by library

    // The pipelines of the draws, which a pass makes when it first draws with one, and the time that making them took.
    RawArray<Pipeline> pipelines;
    double pipelineSeconds;

    PrGpuTexture white;             // one white texel, which a pass reads for a texture that it does not have
    PrGpuSampler whiteSampler;
    PrGpuSampler behindSampler;     // filters the scene behind a surface between texels and between levels
};

// Makes the shader libraries and the white texel.
PrStatus createDeviceObjects(RenderGbuffer* v) {
    const PrRenderGbufferShaders& p = *v->passes;
    const PrByteView libraries[Library_Count] = {
        p.depthMaskHandles, p.geometryHandles, p.lightHandles, p.surfaceHandles,
    };
    for (uint32_t i = 0; i < Library_Count; ++i) {
        PrStatus status = prGpuShaderLibraryCreate(v->device, libraries[i].data, libraries[i].size, &v->libraries[i]);
        if (status != PrStatus_Ok)
            return status == PrStatus_InvalidData ? PrStatus_NotSupported : status;
    }
    PrGpuTextureDesc whiteDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
    whiteDesc.name = "render gbuffer white";
    PrStatus status = prGpuTextureCreate(v->device, &whiteDesc, &v->white);
    if (status != PrStatus_Ok)
        return status;
    const uint8_t white[4] = {255, 255, 255, 255};
    PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{1, 1});
    prGpuTextureUpload(v->device, v->white, &region, white, 4, 4);
    PrGpuSamplerDesc sampler = prGpuSamplerDescDefault(PrGpuFilter_Nearest, PrGpuAddress_Repeat);
    status = prGpuSamplerIntern(v->device, &sampler, &v->whiteSampler);
    if (status != PrStatus_Ok)
        return status;
    PrGpuSamplerDesc behind = prGpuSamplerDescDefault(PrGpuFilter_Linear, PrGpuAddress_Clamp);
    behind.mip = PrGpuFilter_Linear;
    return prGpuSamplerIntern(v->device, &behind, &v->behindSampler);
}

// ---------------------------------------------------------------------------------------------------------------------
// Pipelines

uint64_t packKey(const PipelineKey& key) {
    return uint64_t(key.kind) | uint64_t(key.cull) << 4 | uint64_t(key.shadow) << 12 | uint64_t(key.blend) << 13 |
        uint64_t(key.unstored) << 14 | uint64_t(key.shading) << 15 | uint64_t(key.geometry) << 16 | uint64_t(key.shader) << 32;
}

// Sets the states of a pipeline that draws with a depth test, at one sample per pixel. A triangle faces front if its
// vertices run counterclockwise on the target, or clockwise for a mirrored draw. The light's view keeps both faces, so
// that a surface shadows what lies behind its back faces too.
void setDrawStates(PrGpuGraphicsPipelineDesc* desc, const PipelineKey& key) {
    desc->depthTest = true;
    desc->formats.depthStencil = kDepthFormat;
    desc->formats.samples = 1;
    desc->frontClockwise = (key.cull & PrRenderDrawCullFlag_Mirrored) != 0;
    desc->cull = (key.cull & PrRenderDrawCullFlag_DoubleSided) != 0 || key.shadow ? PrGpuCull_None : PrGpuCull_Back;
}

PrGpuGraphicsPipelineDesc describePipeline(const RenderGbuffer* v, const PipelineKey& key) {
    switch (key.kind) {
        case PipelineKind_Depth:
        case PipelineKind_DepthMask: {
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_DepthMask]);
            prRenderGeometryVertexLayout(v->shaders, key.geometry, &desc.vertexLayout);
            setDrawStates(&desc, key);
            desc.vertex = v->passes->depthMaskVertex[key.geometry];
            if (key.kind == PipelineKind_DepthMask)
                desc.fragment = v->passes->depthMaskFragment[key.geometry];
            desc.depthWrite = true;
            desc.depthCompare = key.shadow ? PrGpuCompare_Less : PrGpuCompare_Greater;
            desc.name = "render depth";
            return desc;
        }
        case PipelineKind_Geometry: {
            // The fragment shader is the one that the layout compiled for the geometry and the material type, which
            // writes each of the layout's targets.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_Geometry]);
            prRenderGeometryVertexLayout(v->shaders, key.geometry, &desc.vertexLayout);
            setDrawStates(&desc, key);
            desc.vertex = v->passes->geometryVertex[key.geometry];
            desc.fragment = v->passes->geometryFragment[key.shader];
            desc.depthWrite = true;
            desc.depthCompare = PrGpuCompare_Greater;
            desc.formats.colorCount = uint8_t(v->passes->targetCount);
            for (uint32_t i = 0; i < v->passes->targetCount; ++i)
                desc.formats.color[i] = v->passes->targetFormats[i];
            desc.name = "render geometry";
            return desc;
        }
        case PipelineKind_Surface: {
            // A surface that does not blend writes its depth where it is the nearest, and a blended one shades where it
            // is nearer than what the passes before drew. The fragment shader is the one that the shader set compiled
            // for the geometry and the material type.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_Surfaces]);
            prRenderGeometryVertexLayout(v->shaders, key.geometry, &desc.vertexLayout);
            setDrawStates(&desc, key);
            desc.vertex = v->passes->surfaceVertex[key.geometry];
            desc.fragment = v->passes->surfaceFragment[key.shading][key.shader];
            desc.depthWrite = !key.blend && !key.unstored;
            desc.depthCompare = key.blend || key.unstored ? PrGpuCompare_GreaterEqual : PrGpuCompare_Greater;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            if (key.blend)
                desc.blend[0] = prGpuBlendPremultiplied();
            desc.name = "render forward";
            return desc;
        }
        default: {
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_Light]);
            desc.vertex = "lightVertex";
            desc.fragment = key.shading == PrRenderShadingClass_Punctual ? "lightPunctualPixel" : "lightPixel";
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.name = "render light";
            return desc;
        }
    }
}

// Returns the pipeline for `key`, which the call makes if the renderer has none. Returns zero if the device makes no
// such pipeline.
PrGpuPipeline pipelineFor(RenderGbuffer* v, const PipelineKey& key) {
    uint64_t packed = packKey(key);
    for (uint32_t i = 0; i < v->pipelines.count; ++i) {
        if (v->pipelines.data[i].packed == packed)
            return v->pipelines.data[i].pipeline;
    }
    PrGpuGraphicsPipelineDesc desc = describePipeline(v, key);
    PrGpuPipeline made{};
    PrTimePerf began = prTimePerfNow();
    prGpuPipelineCreateGraphics(v->device, &desc, &made);
    v->pipelineSeconds += prTimePerfSeconds(began, prTimePerfNow());
    v->pipelines.push(Pipeline{.packed = packed, .pipeline = made});
    return made;
}

// ---------------------------------------------------------------------------------------------------------------------
// Draws

// What the passes of one view read while the graph records them, in the graph's memory. The light's view has one for
// the shadow map's pass.
struct ViewContext {
    RenderGbuffer* gbuffer;
    PrGpuGraph* graph;
    RenderGbufferUniforms uniforms;
    PrRenderContentView* const* contents;   // by content of the frame
    uint32_t contentCount;
    PrGpuGraphBuffer materials;                   // the renderer's materials' records
    PrRenderClusters clusters;                    // the view's lights
    PrRenderShadingClass shading;                 // the class that the view's lights take (prRenderShadingClass)
    bool shadow;                                  // the light's view
    PrGpuGraphTexture shadowMap;                  // the shadow map that the view's surfaces read, or none
    PrGpuGraphBuffer shadowRanges;                // the ranges of the shadow map's depths, or none
    PrGpuGraphTexture depth;                      // the view's depth, which the lighting reads
    PrGpuGraphTexture behind;                     // the scene behind the view's blended draws, or none
    const PrRenderProbeFrame* PR_NULLABLE probes; // the probe volume that the view's surfaces read, or none
    PrGpuGraphTexture areaShadows;                // the ratio of the view's traced shadows, or none
    PrGpuGraphTexture showTexture;                // what the view shows of its traced shadows, or none
    bool unstoredDepth;                           // the depth of the unstored draws is drawn before the lighting
    PrUVec2 extent;

    // The G-buffer's targets, which the lighting reads.
    PrGpuGraphTexture targets[kPrRenderGbufferMaxTargets];
    uint32_t targetCount;
};

// What a pass draws with while the graph records it: the view's uniforms with the handles of the frame's textures that
// the pass reads, the states of its pipelines, and the pipeline that it has bound.
struct PassState {
    const ViewContext* view;
    PrGpuPass* pass;
    RenderGbufferUniforms uniforms;
    PipelineKey key;                // the pass's states, with the request's for each draw
    PrGpuPipeline bound;
};

// Returns the state that a pass of a view starts from. A pass that `shades` reads the view's shadow map, its depth and
// its G-buffer, and one that `readsBehind` the scene behind the view's blended draws, where the view has them.
PassState passState(const ViewContext& c, PrGpuPass* pass, bool shades, bool readsBehind) {
    PassState state{.view = &c, .pass = pass, .uniforms = c.uniforms};
    state.key = PipelineKey{.shadow = c.shadow};
    if (!shades)
        return state;
    if (c.shadowMap.id != 0)
        state.uniforms.shadow.map = prGpuGraphTexture(c.graph, c.shadowMap).id;
    if (c.shadowRanges.id != 0)
        state.uniforms.shadow.ranges = prGpuGraphBuffer(c.graph, c.shadowRanges).id;
    if (readsBehind && c.behind.id != 0) {
        state.uniforms.behind = PrRenderBehindRecord{
            .texture = prGpuGraphTexture(c.graph, c.behind).id,
            .sampler = c.gbuffer->behindSampler.id,
            .lastLevel = float(prGpuMipLevels(c.extent) - 1),
        };
    }
    if (c.depth.id != 0)
        state.uniforms.depth = prGpuGraphTexture(c.graph, c.depth).id;
    if (c.areaShadows.id != 0)
        state.uniforms.areaShadows = prGpuGraphTexture(c.graph, c.areaShadows).id;
    if (c.showTexture.id != 0)
        state.uniforms.shown = prGpuGraphTexture(c.graph, c.showTexture).id;
    if (c.clusters.cells.id != 0)
        state.uniforms.clusters = prRenderClustersRecord(&c.clusters, c.graph);
    uint32_t* targets = &state.uniforms.targets[0].x;
    for (uint32_t i = 0; i < c.targetCount; ++i)
        targets[i] = prGpuGraphTexture(c.graph, c.targets[i]).id;
    return state;
}

// Makes a pipeline current with the pass's uniforms.
void usePipeline(PassState* state, PrGpuPipeline pipeline) {
    if (state->bound.id == pipeline.id)
        return;
    PrGpuCommands* commands = prGpuPassCommands(state->pass);
    state->bound = pipeline;
    prGpuCommandsSetPipeline(commands, pipeline);
    prGpuCommandsSetUniforms(commands, &state->uniforms, sizeof(state->uniforms));
}

// Returns the pipeline of a content's draw in the pass (PrRenderPipelineFn): of the pass's kind, for the draw's
// geometry, its material and its culling. A G-buffer's pipeline is the layout's for the geometry and the variant's
// type, which a type that the layout does not store has none of, and a surface's is the shader set's, which the
// G-buffer's pass of unstored surfaces gives only for a type that the layout does not store.
PrRenderPassPipeline passPipeline(void* PR_NULLABLE context, const PrRenderPipelineRequest* request) {
    PassState* state = static_cast<PassState*>(context);
    RenderGbuffer* v = state->view->gbuffer;
    PipelineKey key = state->key;
    key.cull = request->cull;
    key.geometry = request->geometry;
    if ((key.kind == PipelineKind_Depth || key.kind == PipelineKind_DepthMask) && key.unstored) {
        // The depth of the camera's view is drawn for the types that the G-buffer's pass does not draw.
        uint32_t shader = prRenderShaderSetShader(v->shaders, request->geometry, request->variant);
        if (shader == kPrRenderNoShader || v->passes->geometryFragment[shader].size != 0)
            return PrRenderPassPipeline{};
    }
    if (key.kind == PipelineKind_Geometry || key.kind == PipelineKind_Surface) {
        key.shader = prRenderShaderSetShader(v->shaders, request->geometry, request->variant);
        if (key.shader == kPrRenderNoShader)
            return PrRenderPassPipeline{};
        bool stored = v->passes->geometryFragment[key.shader].size != 0;
        if (key.kind == PipelineKind_Geometry && !stored)
            return PrRenderPassPipeline{};
        key.shading = state->view->shading;
        if (key.kind == PipelineKind_Surface &&
                ((stored && !key.blend) || v->passes->surfaceFragment[key.shading][key.shader].size == 0))
            return PrRenderPassPipeline{};
    }
    PrGpuPipeline pipeline = pipelineFor(v, key);
    if (pipeline.id == 0)
        return PrRenderPassPipeline{};
    usePipeline(state, pipeline);
    return PrRenderPassPipeline{pipeline, nullptr};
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
    for (uint32_t i = 0; i < c.contentCount; ++i)
        prRenderContentDraw(c.contents[i], &draw);
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Draws the depth of the light's view of the opaque, masked and blended draws. A blended draw stops the part of the
// light that it covers (renderAlphaStopsLight).
void drawDepth(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, false, false);
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Depth, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_DepthMask, false);
    drawContents(&state, PrRenderDrawCategory_Blend, PipelineKind_DepthMask, false);
}

// Draws the surfaces of the opaque and masked draws that the layout stores into the G-buffer.
void drawGeometry(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, false, false);
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Geometry, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_Geometry, false);
}

// Lights each pixel of the view's color from the G-buffer.
void drawLight(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PrGpuPipeline pipeline = pipelineFor(c.gbuffer, PipelineKey{.kind = PipelineKind_Light, .shading = c.shading});
    if (pipeline.id == 0)
        return;
    PassState state = passState(c, pass, true, false);
    usePipeline(&state, pipeline);
    // The pass's library declares the draws' push data, which a draw of no content leaves zero.
    PrRenderDrawPush push{};
    prGpuCommandsSetPush(prGpuPassCommands(pass), &push, sizeof(push));
    prGpuPassDraw(pass, 3, 1, 0, 0);
}

// Draws the depth of the opaque and masked draws that the layout does not store, so that a pass between the G-buffer's
// pass and the lighting sees every surface of the view in its depth.
void drawUnstoredDepth(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, false, false);
    state.key.unstored = true;
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Depth, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_DepthMask, false);
}

// Draws the opaque and masked draws that the layout does not store over the lit color, each shaded as it is drawn, over
// their own depth if a pass drew it first.
void drawUnstored(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, true, false);
    state.key.unstored = c.unstoredDepth;
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Surface, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_Surface, false);
}

// Draws the blended draws alone, over the color that the passes before drew, from the farthest to the nearest of each
// content. With the scene behind them, the draws that read it sample that texture.
void drawBlended(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, true, true);
    drawContents(&state, PrRenderDrawCategory_Blend, PipelineKind_Surface, true);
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
PrRenderContentView* const* selectContents(PrGpuGraph* graph, const PrRenderGbufferDesc& desc,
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
// first level, and then its other levels.
void addBehindFill(PrGpuGraph* graph, PrGpuGraphTexture source, PrGpuGraphTexture behind, PrUVec2 extent) {
    BehindContext* context = static_cast<BehindContext*>(prGpuGraphAlloc(graph, sizeof(BehindContext)));
    *context = BehindContext{graph, source, behind, extent};
    PrGpuGraphPass copy = prGpuGraphAddWork(graph, "render behind copy", recordBehindCopy, context);
    prGpuGraphUseTexture(graph, copy, source, PrGpuAccessFlag_CopyRead);
    prGpuGraphUseTexture(graph, copy, behind, PrGpuAccessFlag_CopyWrite);
    PrGpuGraphPass levels = prGpuGraphAddWork(graph, "render behind levels", recordBehindLevels, context);
    prGpuGraphUseTexture(graph, levels, behind, PrGpuAccessFlag_ShaderRead);
}

// ---------------------------------------------------------------------------------------------------------------------
// The frame

// Returns the uniforms that every view of the frame starts from: the frame's lights, environment and time, the handles
// of the renderer's records, and the stand-ins of the textures that a pass reads only if it has them. Writes the index
// of the light that casts the shadow to the shadow, or kPrRenderNoLight if none does.
RenderGbufferUniforms frameUniforms(const RenderGbuffer* v, const PrRenderGbufferDesc& desc,
        const PrRenderFrameEnvironment& environment, const PrRenderFrameLights& lights) {
    PrRender* r = v->render;
    RenderGbufferUniforms u{};
    u.materials = prRenderMaterialBuffer(r).id;
    u.tables = prRenderTableTexture(r).id;
    u.time = desc.time;
    u.environment = prRenderEnvironmentRecordFromFrame(&environment);
    u.shadow.map = v->white.id;
    u.behind = PrRenderBehindRecord{.texture = v->white.id, .sampler = v->whiteSampler.id, .lastLevel = -1};
    u.camera.exposure = 1;
    u.clusters.lights = lights.buffer.id;
    u.clusters.lightCount = lights.count;
    u.shadow.light = lights.shadowCaster;
    if (desc.probes != nullptr)
        u.probes = desc.probes->record;
    return u;
}

// Adds the frame's shadow map, each content's light view and the pass that draws the map in the light's view of
// `uniforms`, and returns the map.
PrGpuGraphTexture addShadowMap(RenderGbuffer* v, PrGpuGraph* graph, const PrRenderGbufferDesc& desc,
        const RenderGbufferUniforms& uniforms, const PrMatrix4& worldToLight, PrGpuGraphBuffer materials) {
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
    RenderGbufferUniforms lightUniforms = uniforms;
    lightUniforms.view = kPrRenderViewLight;
    PrRenderContentView* const* contents = selectContents(graph, desc, view, &blended, &behind);
    ViewContext* context = viewContext(graph, ViewContext{
        .gbuffer = v,
        .graph = graph,
        .uniforms = lightUniforms,
        .contents = contents,
        .contentCount = desc.contentCount,
        .materials = materials,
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

// Returns the uniforms of a view: the frame's, with the view's camera, its extent and its exposure, and what its color
// shows of a layout of `targetCount` targets. A view that is not `shadowed` shades without the shadow map.
RenderGbufferUniforms viewUniforms(const RenderGbufferUniforms& frame, const PrRenderGbufferViewDesc& view,
        bool shadowed, uint32_t targetCount) {
    RenderGbufferUniforms u = frame;
    u.camera = prRenderCameraRecordFromCamera(&view.camera, view.extent, view.exposure > 0 ? view.exposure : 1);
    u.view = kPrRenderViewCamera;
    if (!shadowed)
        u.shadow.light = kPrRenderNoLight;
    // The lighting finds the point of each pixel by the inverse of the camera's matrix. A camera whose matrix has no
    // inverse sees nothing that the lighting can place.
    PrMatrix4 viewProjection = prMatrix4Concat(&view.camera.view, &view.camera.projection);
    PrMatrix4 clipToWorld{};
    prMatrix4Invert(&viewProjection, &clipToWorld);
    for (uint32_t row = 0; row < 4; ++row) {
        const float* m = clipToWorld.m[row];
        u.clipToWorld[row] = {m[0], m[1], m[2], m[3]};
    }
    u.show = view.show;
    u.showTarget = view.showTarget < targetCount ? view.showTarget : 0;
    return u;
}

// Adds a texture of the frame of `extent`, with `levels` levels, and returns it.
PrGpuGraphTexture addTarget(PrGpuGraph* graph, PrGpuFormat format, PrUVec2 extent, PrGpuTextureUsageFlags usage, uint8_t levels) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent, usage);
    desc.levels = levels;
    return prGpuGraphAddTexture(graph, &desc);
}

// Adds the pass that draws the surfaces that the layout stores into a view's G-buffer, with their depth into the view's
// depth.
void addGeometryPass(PrGpuGraph* graph, ViewContext* context) {
    PrGpuGraphPassDesc desc{
        .name = "render geometry",
        .viewCount = 1,
        .colorCount = uint8_t(context->targetCount),
        .depthStencil = {.texture = context->depth, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep},
        .clearDepth = 0,
    };
    for (uint32_t i = 0; i < context->targetCount; ++i)
        desc.color[i] = {.texture = context->targets[i], .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep};
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawGeometry, context);
    useDraws(graph, pass, *context, false);
}

// Adds the pass that lights each pixel of a view's color from its G-buffer and its depth.
void addLightPass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture color) {
    PrGpuGraphPassDesc desc{
        .name = "render light",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = color, .load = PrGpuLoad_Discard, .store = PrGpuStore_Keep}},
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawLight, context);
    prGpuGraphUseBuffer(graph, pass, context->materials, PrGpuAccessFlag_ShaderRead);
    if (context->clusters.cells.id != 0) {
        prGpuGraphUseBuffer(graph, pass, context->clusters.cells, PrGpuAccessFlag_FragmentRead);
        prGpuGraphUseBuffer(graph, pass, context->clusters.lights, PrGpuAccessFlag_FragmentRead);
    }
    if (context->shadowMap.id != 0)
        prGpuGraphUseTexture(graph, pass, context->shadowMap, PrGpuAccessFlag_FragmentRead);
    if (context->shadowRanges.id != 0)
        prGpuGraphUseBuffer(graph, pass, context->shadowRanges, PrGpuAccessFlag_FragmentRead);
    if (context->probes != nullptr)
        prRenderProbeFrameUse(context->probes, graph, pass, PrGpuAccessFlag_FragmentRead);
    prGpuGraphUseTexture(graph, pass, context->depth, PrGpuAccessFlag_FragmentRead);
    if (context->areaShadows.id != 0)
        prGpuGraphUseTexture(graph, pass, context->areaShadows, PrGpuAccessFlag_FragmentRead);
    if (context->showTexture.id != 0)
        prGpuGraphUseTexture(graph, pass, context->showTexture, PrGpuAccessFlag_FragmentRead);
    for (uint32_t i = 0; i < context->targetCount; ++i)
        prGpuGraphUseTexture(graph, pass, context->targets[i], PrGpuAccessFlag_FragmentRead);
}

// Adds a pass that draws a view's draws over its lit color by `draw`, tested against the depth that the passes before
// wrote, where the draws that read the scene behind them sample `behind` if it is not none.
void addForwardPass(PrGpuGraph* graph, ViewContext* context, PrStringView name, PrGpuGraphDrawFn draw,
        PrGpuGraphTexture color, PrGpuGraphTexture behind, PrGpuStore depthStore) {
    PrGpuGraphPassDesc desc{
        .name = name,
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = color, .load = PrGpuLoad_Keep, .store = PrGpuStore_Keep}},
        .depthStencil = {.texture = context->depth, .load = PrGpuLoad_Keep, .store = depthStore},
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, draw, context);
    useDraws(graph, pass, *context, true);
    if (behind.id != 0)
        prGpuGraphUseTexture(graph, pass, behind, PrGpuAccessFlag_FragmentRead);
    if (context->areaShadows.id != 0)
        prGpuGraphUseTexture(graph, pass, context->areaShadows, PrGpuAccessFlag_FragmentRead);
}

// Adds the pass that draws the depth of the draws that the layout does not store into a view's depth.
void addUnstoredDepthPass(PrGpuGraph* graph, ViewContext* context) {
    PrGpuGraphPassDesc desc{
        .name = "render unstored depth",
        .viewCount = 1,
        .depthStencil = {.texture = context->depth, .load = PrGpuLoad_Keep, .store = PrGpuStore_Keep},
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawUnstoredDepth, context);
    useDraws(graph, pass, *context, false);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderGbuffer : RenderGbuffer {};

PrStatus prRenderGbufferCreate(PrRender* render, const PrRenderGbufferShaders* PR_NULLABLE shaders,
        PrRenderGbuffer* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrRenderGbufferShaders* passes = shaders != nullptr ? shaders : renderLibraryGbufferShaders();
    PR_ASSERT(passes->set == prRenderShaderSet(render));
    PR_ASSERT(passes->targetCount <= kPrRenderGbufferMaxTargets);
    PrGpuDevice* device = prRenderDevice(render);
    if ((prGpuDeviceInfo(device).features & PrGpuFeatureFlag_Bindless) == 0)
        return PrStatus_NotSupported;
    PrRenderGbuffer* v = allocZeroed<PrRenderGbuffer>();
    v->render = render;
    v->device = device;
    v->shaders = prRenderShaderSet(render);
    v->passes = passes;
    PrStatus status = createDeviceObjects(v);
    if (status != PrStatus_Ok) {
        prRenderGbufferDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

void prRenderGbufferDestroy(PrRenderGbuffer* PR_NULLABLE gbuffer) {
    if (gbuffer == nullptr)
        return;
    RenderGbuffer* v = gbuffer;
    for (uint32_t i = 0; i < v->pipelines.count; ++i)
        prGpuPipelineRelease(v->device, v->pipelines.data[i].pipeline);
    v->pipelines.reset();
    prGpuTextureRelease(v->device, v->white);
    for (PrGpuShaderLibrary* library : v->libraries)
        prGpuShaderLibraryDestroy(library);
    prMemoryFree(gbuffer);
}

PrRenderGbufferPipelineInfo prRenderGbufferPipelineInfo(const PrRenderGbuffer* gbuffer) {
    return PrRenderGbufferPipelineInfo{.count = gbuffer->pipelines.count, .seconds = gbuffer->pipelineSeconds};
}

PrRenderGbufferViewDesc prRenderGbufferViewDescDefault(void) {
    return PrRenderGbufferViewDesc{
        .camera = {.view = prMatrix4Identity(), .projection = prMatrix4Identity()},
        .mask = 0xffffffffu,
        .exposure = 1,
        .shadows = true,
        .show = PrRenderGbufferShow_Lit,
    };
}

PrRenderGbufferDesc prRenderGbufferDescDefault(void) {
    return PrRenderGbufferDesc{
        .shadowMapSize = 2048,
        .clusters = prRenderClusterOptionsDefault(),
        .denoise = prRenderRayShadowsDenoiseDescDefault(),
    };
}

void prRenderGbufferAdd(PrRenderGbuffer* gbuffer, PrGpuGraph* graph, const PrRenderGbufferDesc* desc,
        PrRenderGbufferViewTextures* PR_NULLABLE out) {
    RenderGbuffer* v = gbuffer;
    PrRender* r = v->render;
    for (uint32_t i = 0; i < desc->viewCount; ++i)
        out[i] = PrRenderGbufferViewTextures{};

    // The frame: its uniforms, the renderer's records in the graph, and the shadow map.
    PrRenderFrameEnvironment environment = desc->environment;
    if (environment.cube.id == 0)
        environment = prRenderFrameEnvironmentBlack(r);
    PrRenderFrameLights lights = prRenderSceneFrameLights(r, desc->lights);
    RenderGbufferUniforms uniforms = frameUniforms(v, *desc, environment, lights);
    PrGpuGraphBuffer materials = prGpuGraphImportBuffer(graph, prRenderMaterialBuffer(r), PrGpuAccessFlag_ShaderRead);
    PrGpuGraphTexture shadowMap{};
    PrGpuGraphBuffer shadowRanges{};
    if (uniforms.shadow.light != kPrRenderNoLight && desc->shadowMapSize != 0) {
        PrMatrix4 worldToLight{};
        uint32_t light = uniforms.shadow.light;
        uniforms.shadow = prRenderShadowFit(&lights.lights[light], desc->contents, desc->contentCount,
            desc->shadowMapSize, &worldToLight);
        uniforms.shadow.light = light;
        uniforms.shadow.map = v->white.id;
        shadowMap = addShadowMap(v, graph, *desc, uniforms, worldToLight, materials);
        shadowRanges = prRenderShadowRangesAdd(r, graph, shadowMap, desc->shadowMapSize);
    }
    if (shadowMap.id == 0)
        uniforms.shadow.light = kPrRenderNoLight;

    for (uint32_t i = 0; i < desc->viewCount; ++i) {
        const PrRenderGbufferViewDesc& view = desc->views[i];
        PrUVec2 extent = view.extent;
        if (extent.x == 0 || extent.y == 0)
            continue;
        // The view: its uniforms, what it sees of each content, and its targets. A view that shows the G-buffer draws
        // nothing over it.
        bool shadowed = view.shadows && shadowMap.id != 0;
        bool lit = view.show == PrRenderGbufferShow_Lit;
        RenderGbufferUniforms viewed = viewUniforms(uniforms, view, shadowed, v->passes->targetCount);
        PrRenderContentViewDesc seen{
            .area = prRenderAreaFromCamera(&view.camera, extent),
            .mask = view.mask & ~kPrRenderVisibilityShadow,
        };
        uint32_t blended = 0;
        uint32_t readsBehind = 0;
        PrRenderContentView* const* contents = selectContents(graph, *desc, seen, &blended, &readsBehind);
        if (!lit)
            blended = 0;
        PrGpuTextureUsageFlags sampledTarget = PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled;
        PrGpuGraphTexture depth = addTarget(graph, kDepthFormat, extent,
            PrGpuTextureUsageFlag_DepthStencil | PrGpuTextureUsageFlag_Sampled, 1);
        PrGpuGraphTexture color = addTarget(graph, kColorFormat, extent, sampledTarget, 1);
        PrGpuGraphTexture behind{};
        if (readsBehind != 0 && blended != 0)
            behind = addTarget(graph, kColorFormat, extent, sampledTarget, uint8_t(prGpuMipLevels(extent)));
        PrGpuStore depthStore = view.keepsDepth ? PrGpuStore_Keep : PrGpuStore_Discard;

        ViewContext* context = viewContext(graph, ViewContext{
            .gbuffer = v,
            .graph = graph,
            .uniforms = viewed,
            .contents = contents,
            .contentCount = desc->contentCount,
            .materials = materials,
            .clusters = prRenderClustersAdd(r, graph, &lights, &view.camera, &desc->clusters),
            .shading = prRenderShadingClass(&lights),
            .shadowMap = shadowed ? shadowMap : PrGpuGraphTexture{},
            .shadowRanges = shadowed ? shadowRanges : PrGpuGraphBuffer{},
            .depth = depth,
            .behind = behind,
            .probes = desc->probes,
            .extent = extent,
            .targetCount = v->passes->targetCount,
        });
        PrRenderGbufferViewTextures* textures = &out[i];
        for (uint32_t t = 0; t < context->targetCount; ++t) {
            context->targets[t] = addTarget(graph, v->passes->targetFormats[t], extent, sampledTarget, 1);
            textures->targets[t] = context->targets[t];
        }
        textures->targetCount = context->targetCount;

        addGeometryPass(graph, context);
        bool traces = view.areaShadows && view.frame != nullptr && desc->rays != nullptr;
        PR_ASSERT(view.frame == nullptr || (view.frame->extent.x == extent.x && view.frame->extent.y == extent.y));
        if (traces) {
            // The trace finds each pixel's point from the depth, so the depth holds the unstored surfaces too, which
            // the forward pass then draws over it.
            if (lit) {
                addUnstoredDepthPass(graph, context);
                context->unstoredDepth = true;
            }
            // The trace and the denoiser are two steps, so that an application gives its own denoiser.
            PrGpuGraphTexture motion = prRenderViewFrameMotion(r, graph, view.frame, depth);
            PrRenderRayShadowsTraceDesc trace{
                .rays = desc->rays,
                .view = view.frame,
                .clusters = &context->clusters,
                .depth = depth,
            };
            PrGpuGraphTexture samples = prRenderRayShadowsTrace(r, graph, &trace);
            PrRenderRayShadowsDenoiseDesc denoise = desc->denoise;
            denoise.view = view.frame;
            denoise.depth = depth;
            denoise.motion = motion;
            denoise.samples = samples;
            PrRenderRayShadowsDenoised denoised{};
            if (samples.id != 0 && motion.id != 0 && desc->denoiser != nullptr)
                denoised = desc->denoiser(desc->denoiserContext, r, graph, &denoise);
            else if (samples.id != 0 && motion.id != 0)
                denoised = prRenderRayShadowsDenoise(r, graph, &denoise);
            context->areaShadows = denoised.ratio;
            const PrGpuGraphTexture shows[PrRenderGbufferShow_Count] = {
                {}, {}, {}, samples, denoised.ratio, motion, denoised.history, denoised.history,
            };
            context->showTexture = shows[view.show < PrRenderGbufferShow_Count ? view.show : 0];
        }
        addLightPass(graph, context, color);
        if (lit) {
            PrGpuStore store = blended != 0 ? PrGpuStore_Keep : depthStore;
            addForwardPass(graph, context, "render unstored", drawUnstored, color, PrGpuGraphTexture{}, store);
        }
        if (blended != 0) {
            // The lit color is the scene behind the blended draws that read it.
            if (behind.id != 0)
                addBehindFill(graph, color, behind, extent);
            addForwardPass(graph, context, "render blended", drawBlended, color, behind, depthStore);
        }
        textures->color = color;
        textures->depth = view.keepsDepth ? depth : PrGpuGraphTexture{};
    }
}

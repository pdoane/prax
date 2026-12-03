// The visibility buffer frame renderer: the passes that draw a frame's views of its contents, each pixel shaded once
// from the triangle that it shows, on a device with bindless.
//
// The visibility pass writes the shader of the set that each pixel's triangle is drawn with to the stencil: one plus
// the shader, or zero where the pixel shows no surface. The shading pass then draws the whole view once for the
// background and once for each shader that the visibility pass drew, each draw with the shader's own pipeline and a
// stencil test that keeps that shader's pixels alone. A shader's pipeline is made when a view first draws with the
// shader.

#include "pr/render_visbuffer.h"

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

#include "render_visbuffer/src/render_visbuffer_uniforms.h"
#include "render_visbuffer_shaders/RenderLibraryVisbufferShaders.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The formats of a view's color, its depth and stencil, its visibility buffer, the shadow map, and its motion.
constexpr PrGpuFormat kColorFormat = PrGpuFormat_Rgba16F;
constexpr PrGpuFormat kDepthFormat = PrGpuFormat_D32FS8;
constexpr PrGpuFormat kVisibilityFormat = PrGpuFormat_Rg32Uint;
constexpr PrGpuFormat kShadowFormat = PrGpuFormat_D32F;
constexpr PrGpuFormat kMotionFormat = PrGpuFormat_Rg16F;

// The most shaders of a set that the stencil holds, beside the value of no surface.
constexpr uint32_t kMaxShaders = 255;

// The shader libraries, one for each pass's entry points, which call the shader set's materials
// (PrRenderVisbufferShaders).
enum {
    Library_DepthMask,
    Library_Surfaces,
    Library_Visibility,
    Library_Count,
};
typedef uint8_t Library;

// What a pipeline draws.
enum {
    PipelineKind_Depth,         // depth alone, of materials that are opaque everywhere
    PipelineKind_DepthMask,     // depth alone, of masked materials
    PipelineKind_Surface,       // the blended surfaces of one material type on one geometry, shaded as they are drawn
    PipelineKind_Visibility,    // which triangle each pixel shows, and its shader in the stencil
    PipelineKind_Shade,         // the surfaces of the pixels of one shader, shaded from the triangles that they show
    PipelineKind_Background,    // the environment, where the pixels show no surface
};
typedef uint8_t PipelineKind;

// The states that a pipeline is made for.
struct PipelineKey {
    PipelineKind kind;
    PrRenderDrawCullFlags cull;
    bool shadow;                  // draws the light's view, whose depth grows with distance
    bool mask;                    // a visibility pipeline that tests a masked material's alpha
    uint32_t geometry;            // the geometry of the shader set that the pipeline draws, or a visibility's kind
    uint32_t shader;              // the shader of the set that a surface's or a shading's pipeline shades with
    PrRenderShadingClass shading; // the class of a surface's or a shading's pipeline
};

// A pipeline that the renderer made, and the states that it was made for, as one number.
struct Pipeline {
    uint64_t packed;
    PrGpuPipeline pipeline;
};

// A visibility buffer renderer: its shader libraries, its pipelines, and what stands in for a texture that a pass does
// not have.
struct RenderVisbuffer {
    PrRender* render;
    PrGpuDevice* device;
    const PrRenderShaderSet* shaders;
    const PrRenderVisbufferShaders* passes;                   // the passes compiled with `shaders`
    PrGpuShaderLibrary* PR_NULLABLE libraries[Library_Count]; // by library

    // The pipelines of the draws, which a pass makes when it first draws with one, and the time that making them took.
    RawArray<Pipeline> pipelines;
    double pipelineSeconds;

    // The pipeline of the motion of a view's pixels, which the renderer makes when a view first needs it.
    PrGpuPipeline motion;
    bool motionTried;

    PrGpuTexture white;             // one white texel, which a pass reads for a texture that it does not have
    PrGpuSampler whiteSampler;
    PrGpuSampler behindSampler;     // filters the scene behind a surface between texels and between levels
};

// Makes the shader libraries and the white texel.
PrStatus createDeviceObjects(RenderVisbuffer* v) {
    const PrRenderVisbufferShaders& p = *v->passes;
    const PrByteView libraries[Library_Count] = {p.depthMaskHandles, p.surfaceHandles, p.visibilityHandles};
    for (uint32_t i = 0; i < Library_Count; ++i) {
        PrStatus status = prGpuShaderLibraryCreate(v->device, libraries[i].data, libraries[i].size, &v->libraries[i]);
        if (status != PrStatus_Ok)
            return status == PrStatus_InvalidData ? PrStatus_NotSupported : status;
    }
    PrGpuTextureDesc whiteDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
    whiteDesc.name = "render visbuffer white";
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
    return uint64_t(key.kind) | uint64_t(key.cull) << 4 | uint64_t(key.shadow) << 12 | uint64_t(key.mask) << 13 |
        uint64_t(key.shading) << 14 | uint64_t(key.geometry) << 16 | uint64_t(key.shader) << 32;
}

// Sets the states of a pipeline that draws with a depth test, at one sample per pixel. A triangle faces front if its
// vertices run counterclockwise on the target, or clockwise for a mirrored draw. The light's view keeps both faces, so
// that a surface shadows what lies behind its back faces too.
void setDrawStates(PrGpuGraphicsPipelineDesc* desc, const PipelineKey& key) {
    desc->depthTest = true;
    desc->formats.depthStencil = key.shadow ? kShadowFormat : kDepthFormat;
    desc->formats.samples = 1;
    desc->frontClockwise = (key.cull & PrRenderDrawCullFlag_Mirrored) != 0;
    desc->cull = (key.cull & PrRenderDrawCullFlag_DoubleSided) != 0 || key.shadow ? PrGpuCull_None : PrGpuCull_Back;
}

PrGpuGraphicsPipelineDesc describePipeline(const RenderVisbuffer* v, const PipelineKey& key) {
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
        case PipelineKind_Surface: {
            // A blended surface shades where it is nearer than what the visibility pass drew. The fragment shader is
            // the one that the shader set compiled for the geometry and the material type.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_Surfaces]);
            prRenderGeometryVertexLayout(v->shaders, key.geometry, &desc.vertexLayout);
            setDrawStates(&desc, key);
            desc.vertex = v->passes->surfaceVertex[key.geometry];
            desc.fragment = v->passes->surfaceFragment[key.shading][key.shader];
            desc.depthCompare = PrGpuCompare_GreaterEqual;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.blend[0] = prGpuBlendPremultiplied();
            desc.name = "render forward";
            return desc;
        }
        case PipelineKind_Visibility: {
            // The visibility pass draws each kind's triangles from vertex zero, so its pipeline has no vertex layout. A
            // masked draw's fragment shader finds its point on the triangle and the attributes there, as the shading
            // does, and tests its alpha.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_Visibility]);
            setDrawStates(&desc, key);
            desc.vertex = v->passes->visibilityVertex[key.geometry];
            desc.fragment = v->passes->visibilityFragment[key.geometry];
            if (key.mask)
                desc.fragment = v->passes->visibilityMaskFragment[key.geometry];
            desc.depthWrite = true;
            desc.depthCompare = PrGpuCompare_Greater;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kVisibilityFormat;
            // The nearest triangle's draw writes its shader, which the pass sets as the reference.
            desc.stencilTest = true;
            desc.stencilReadMask = 0xff;
            desc.stencilWriteMask = 0xff;
            desc.stencilFront = PrGpuStencilFace{
                .fail = PrGpuStencilOp_Keep,
                .depthFail = PrGpuStencilOp_Keep,
                .pass = PrGpuStencilOp_Replace,
                .compare = PrGpuCompare_Always,
            };
            desc.stencilBack = desc.stencilFront;
            desc.name = "render visibility";
            return desc;
        }
        default: {
            // A shading draw covers the view, and the stencil test keeps the pixels of its shader, which the pass sets
            // as the reference.
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(v->libraries[Library_Visibility]);
            desc.vertex = "shadeVertex";
            desc.fragment = "shadeBackground";
            if (key.kind == PipelineKind_Shade)
                desc.fragment = v->passes->shadeFragment[key.shading][key.shader];
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.formats.depthStencil = kDepthFormat;
            desc.formats.samples = 1;
            desc.stencilTest = true;
            desc.stencilReadMask = 0xff;
            desc.stencilWriteMask = 0;
            desc.stencilFront = PrGpuStencilFace{
                .fail = PrGpuStencilOp_Keep,
                .depthFail = PrGpuStencilOp_Keep,
                .pass = PrGpuStencilOp_Keep,
                .compare = PrGpuCompare_Equal,
            };
            desc.stencilBack = desc.stencilFront;
            desc.name = key.kind == PipelineKind_Background ? "render background" : "render shade";
            return desc;
        }
    }
}

// Returns the pipeline for `key`, which the call makes if the renderer has none. Returns zero if the device makes no
// such pipeline.
PrGpuPipeline pipelineFor(RenderVisbuffer* v, const PipelineKey& key) {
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
    RenderVisbuffer* visbuffer;
    PrGpuGraph* graph;
    RenderVisbufferUniforms uniforms;
    PrRenderContentView* const* contents;   // by content of the frame
    uint32_t contentCount;
    PrGpuGraphBuffer materials;                   // the renderer's materials' records
    PrRenderClusters clusters;                    // the view's lights
    PrRenderShadingClass shading;                 // the class that the view's lights take (prRenderShadingClass)
    bool shadow;                                  // the light's view
    PrGpuGraphTexture shadowMap;                  // the shadow map that the view's surfaces read, or none
    PrGpuGraphBuffer shadowRanges;                // the ranges of the shadow map's depths, or none
    PrGpuGraphTexture visibility;                 // which content, draw and triangle each pixel of the view shows
    PrGpuGraphTexture behind;                     // the scene behind the view's blended draws, or none
    const PrRenderProbeFrame* PR_NULLABLE probes; // the probe volume that the view's surfaces read, or none
    PrGpuGraphTexture areaShadows;                // the ratio of the view's traced shadows, or none
    PrGpuGraphTexture showTexture;                // what the view shows in place of its color, or none
    PrUVec2 extent;

    // The shaders that the visibility pass drew with, one bit each, in the graph's memory. The visibility pass writes
    // them while the graph records it, and the shading pass, which the graph records after it, reads them.
    uint32_t* shown;
};

// What a pass draws with while the graph records it: the view's uniforms with the handles of the frame's textures that
// the pass reads, the states of its pipelines, and the pipeline that it has bound.
struct PassState {
    const ViewContext* view;
    PrGpuPass* pass;
    RenderVisbufferUniforms uniforms;
    PipelineKey key;                // the pass's states, with the request's for each draw
    PrGpuPipeline bound;
    uint32_t stencil;               // the stencil reference that the visibility pass has set
};

// Returns the state that a pass of a view starts from. A pass that `shades` reads the view's shadow map and its
// visibility buffer, and one that `readsBehind` the scene behind the view's blended draws, where the view has them.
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
            .sampler = c.visbuffer->behindSampler.id,
            .lastLevel = float(prGpuMipLevels(c.extent) - 1),
        };
    }
    if (c.visibility.id != 0)
        state.uniforms.visibility = prGpuGraphTexture(c.graph, c.visibility).id;
    if (c.areaShadows.id != 0)
        state.uniforms.areaShadows = prGpuGraphTexture(c.graph, c.areaShadows).id;
    if (c.showTexture.id != 0)
        state.uniforms.shown = prGpuGraphTexture(c.graph, c.showTexture).id;
    if (c.clusters.cells.id != 0)
        state.uniforms.clusters = prRenderClustersRecord(&c.clusters, c.graph);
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
// geometry, or its kind in the visibility pass, its material and its culling. A blended surface's pipeline is the
// shader set's for the geometry and the variant's type.
PrRenderPassPipeline passPipeline(void* PR_NULLABLE context, const PrRenderPipelineRequest* request) {
    PassState* state = static_cast<PassState*>(context);
    RenderVisbuffer* v = state->view->visbuffer;
    PipelineKey key = state->key;
    key.cull = request->cull;
    key.geometry = request->geometry;
    if (key.kind == PipelineKind_Visibility) {
        key.geometry = request->kind;
        if (v->passes->visibilityVertex[request->kind].size == 0)
            return PrRenderPassPipeline{};
        uint32_t shader = prRenderShaderSetShader(v->shaders, request->geometry, request->variant);
        if (shader == kPrRenderNoShader || v->passes->shadeFragment[PrRenderShadingClass_General][shader].size == 0)
            return PrRenderPassPipeline{};
        state->view->shown[shader / 32] |= 1u << (shader % 32);
        if (state->stencil != shader + 1) {
            state->stencil = shader + 1;
            prGpuPassSetStencilReference(state->pass, uint8_t(state->stencil));
        }
    } else if (key.kind == PipelineKind_Surface) {
        key.shader = prRenderShaderSetShader(v->shaders, request->geometry, request->variant);
        key.shading = state->view->shading;
        if (key.shader == kPrRenderNoShader || v->passes->surfaceFragment[key.shading][key.shader].size == 0)
            return PrRenderPassPipeline{};
    }
    PrGpuPipeline pipeline = pipelineFor(v, key);
    if (pipeline.id == 0)
        return PrRenderPassPipeline{};
    usePipeline(state, pipeline);
    return PrRenderPassPipeline{pipeline, nullptr};
}

// Issues every content's draws of `category` with pipelines of `kind`. The visibility pass draws each content with
// uniforms that name it, which its fragment shaders store.
void drawContents(PassState* state, PrRenderDrawCategory category, PipelineKind kind, bool mask) {
    const ViewContext& c = *state->view;
    state->key.kind = kind;
    state->key.mask = mask;
    PrRenderDrawPass draw{
        .graph = c.graph,
        .pass = state->pass,
        .category = category,
        .triangles = kind == PipelineKind_Visibility,
        .pipeline = passPipeline,
        .context = state,
    };
    for (uint32_t i = 0; i < c.contentCount; ++i) {
        if (kind == PipelineKind_Visibility) {
            state->uniforms.content = i;
            state->bound = PrGpuPipeline{};
        }
        prRenderContentDraw(c.contents[i], &draw);
    }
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

// Draws which content, draw and triangle each pixel shows, for the opaque and masked draws.
void drawVisibility(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, false, false);
    drawContents(&state, PrRenderDrawCategory_Opaque, PipelineKind_Visibility, false);
    drawContents(&state, PrRenderDrawCategory_Mask, PipelineKind_Visibility, true);
}

// Shades each pixel of the view's color from the visibility buffer: the background, and then each shader that the
// visibility pass drew with, each over the pixels whose stencil holds it.
void drawShade(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, true, false);
    // The pass's library declares the draws' push data, which a draw of no content leaves zero.
    PrRenderDrawPush push{};
    uint32_t shaderCount = c.visbuffer->shaders->shaderCount;
    for (uint32_t i = 0; i <= shaderCount; ++i) {
        // The background is drawn where the stencil holds zero, and shader i - 1 where it holds i.
        PipelineKey key{.kind = PipelineKind_Background};
        if (i > 0) {
            if ((c.shown[(i - 1) / 32] & (1u << ((i - 1) % 32))) == 0)
                continue;
            key = PipelineKey{.kind = PipelineKind_Shade, .shader = i - 1, .shading = c.shading};
        }
        PrGpuPipeline pipeline = pipelineFor(c.visbuffer, key);
        if (pipeline.id == 0)
            continue;
        bool first = state.bound.id == 0;
        usePipeline(&state, pipeline);
        if (first)
            prGpuCommandsSetPush(prGpuPassCommands(pass), &push, sizeof(push));
        prGpuPassSetStencilReference(pass, uint8_t(i));
        prGpuPassDraw(pass, 3, 1, 0, 0);
    }
}

// Draws the blended draws alone, over the color that the shading drew, from the farthest to the nearest of each
// content. With the scene behind them, the draws that read it sample that texture.
void drawBlended(void* PR_NULLABLE context, PrGpuPass* pass) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    PassState state = passState(c, pass, true, true);
    drawContents(&state, PrRenderDrawCategory_Blend, PipelineKind_Surface, false);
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
    if (shades && c.areaShadows.id != 0)
        prGpuGraphUseTexture(graph, pass, c.areaShadows, PrGpuAccessFlag_FragmentRead);
    if (shades && c.showTexture.id != 0)
        prGpuGraphUseTexture(graph, pass, c.showTexture, PrGpuAccessFlag_FragmentRead);
}

// Selects what a view sees of each of the frame's contents, and returns the contents' views in the graph's memory, with
// the sums of their blended draws and of those that read the scene behind them. Writes each content's kind and words to
// the view's uniforms.
PrRenderContentView* const* selectContents(PrGpuGraph* graph, const PrRenderVisbufferDesc& desc,
        const PrRenderContentViewDesc& view, RenderVisbufferUniforms* uniforms, uint32_t* blended, uint32_t* behind) {
    PrRenderContentView** views = static_cast<PrRenderContentView**>(
        prGpuGraphAlloc(graph, sizeof(PrRenderContentView*) * (desc.contentCount > 0 ? desc.contentCount : 1)));
    *blended = 0;
    *behind = 0;
    for (uint32_t i = 0; i < desc.contentCount; ++i) {
        PrRenderContentViewInfo info{};
        views[i] = prRenderContentSelect(desc.contents[i], graph, &view, &info);
        *blended += info.blended;
        *behind += info.behind;
        uint32_t* kinds = &uniforms->contentKinds[i / 4].x;
        kinds[i % 4] = info.kind;
        uniforms->contentWords[i] = RenderVisbufferWords{info.words[0], info.words[1], info.words[2], info.words[3]};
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
RenderVisbufferUniforms frameUniforms(const RenderVisbuffer* v, const PrRenderVisbufferDesc& desc,
        const PrRenderFrameEnvironment& environment, const PrRenderFrameLights& lights) {
    PrRender* r = v->render;
    RenderVisbufferUniforms u{};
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
PrGpuGraphTexture addShadowMap(RenderVisbuffer* v, PrGpuGraph* graph, const PrRenderVisbufferDesc& desc,
        const RenderVisbufferUniforms& uniforms, const PrMatrix4& worldToLight, PrGpuGraphBuffer materials) {
    uint32_t mapSize = desc.shadowMapSize;
    PrGpuTextureDesc mapDesc = prGpuTextureDesc2d(kShadowFormat, PrUVec2{mapSize, mapSize},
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
    RenderVisbufferUniforms lightUniforms = uniforms;
    lightUniforms.view = kPrRenderViewLight;
    PrRenderContentView* const* contents = selectContents(graph, desc, view, &lightUniforms, &blended, &behind);
    ViewContext* context = viewContext(graph, ViewContext{
        .visbuffer = v,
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

// Returns the uniforms of a view: the frame's, with the view's camera, its extent and its exposure. A view that is not
// `shadowed` shades without the shadow map.
RenderVisbufferUniforms viewUniforms(const RenderVisbufferUniforms& frame, const PrRenderVisbufferViewDesc& view,
        bool shadowed) {
    RenderVisbufferUniforms u = frame;
    u.camera = prRenderCameraRecordFromCamera(&view.camera, view.extent, view.exposure > 0 ? view.exposure : 1);
    u.view = kPrRenderViewCamera;
    if (!shadowed)
        u.shadow.light = kPrRenderNoLight;
    return u;
}

// Adds a texture of the frame of `extent`, with `levels` levels, and returns it.
PrGpuGraphTexture addTarget(PrGpuGraph* graph, PrGpuFormat format, PrUVec2 extent, PrGpuTextureUsageFlags usage, uint8_t levels) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent, usage);
    desc.levels = levels;
    return prGpuGraphAddTexture(graph, &desc);
}

// Adds the pass that draws which triangle each pixel of a view shows into `visibility`, with its depth and its shader
// into `depth`, which the pass keeps for the shading.
void addVisibilityPass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture visibility, PrGpuGraphTexture depth) {
    PrGpuGraphPassDesc desc{
        .name = "render visibility",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = visibility, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep}},
        .depthStencil = {.texture = depth, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep},
        .stencilLoad = PrGpuLoad_Clear,
        .stencilStore = PrGpuStore_Keep,
        .clearDepth = 0,
        .clearStencil = 0,
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawVisibility, context);
    useDraws(graph, pass, *context, false);
}

// Adds the pass that shades each pixel of a view's color from its visibility buffer, by the shaders that the stencil of
// `depth` holds.
void addShadePass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture color, PrGpuGraphTexture visibility,
        PrGpuGraphTexture depth, PrGpuStore depthStore) {
    PrGpuGraphPassDesc desc{
        .name = "render shade",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = color, .load = PrGpuLoad_Discard, .store = PrGpuStore_Keep}},
        .depthStencil = {.texture = depth, .load = PrGpuLoad_Keep, .store = depthStore},
        .stencilLoad = PrGpuLoad_Keep,
        .stencilStore = PrGpuStore_Discard,
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawShade, context);
    useDraws(graph, pass, *context, true);
    prGpuGraphUseTexture(graph, pass, visibility, PrGpuAccessFlag_FragmentRead);
}

// Adds the pass that draws a view's blended draws over its shaded color, tested against the depth that the visibility
// pass wrote, where the draws that read the scene behind them sample `behind` if it is not none.
void addBlendedPass(PrGpuGraph* graph, ViewContext* context, PrGpuGraphTexture color, PrGpuGraphTexture depth,
        PrGpuGraphTexture behind, PrGpuStore depthStore) {
    PrGpuGraphPassDesc desc{
        .name = "render blended",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = color, .load = PrGpuLoad_Keep, .store = PrGpuStore_Keep}},
        .depthStencil = {.texture = depth, .load = PrGpuLoad_Keep, .store = depthStore},
        .stencilLoad = PrGpuLoad_Discard,
        .stencilStore = PrGpuStore_Discard,
    };
    PrGpuGraphPass pass = prGpuGraphAddPass(graph, &desc, drawBlended, context);
    useDraws(graph, pass, *context, true);
    if (behind.id != 0)
        prGpuGraphUseTexture(graph, pass, behind, PrGpuAccessFlag_FragmentRead);
}

// ---------------------------------------------------------------------------------------------------------------------
// Motion and traced shadows

PrRenderVec4 rowOf(const PrMatrix4& matrix, uint32_t row) {
    const float* m = matrix.m[row];
    return PrRenderVec4{m[0], m[1], m[2], m[3]};
}

// Returns the pipeline of the motion pass, which the call makes if the renderer has not tried to.
PrGpuPipeline motionPipeline(RenderVisbuffer* v) {
    if (!v->motionTried) {
        v->motionTried = true;
        PrTimePerf began = prTimePerfNow();
        if (prGpuPipelineCreateCompute(v->device, v->libraries[Library_Visibility], "visibilityMotion",
                "render visbuffer motion", &v->motion) != PrStatus_Ok)
            v->motion = PrGpuPipeline{};
        v->pipelineSeconds += prTimePerfSeconds(began, prTimePerfNow());
    }
    return v->motion;
}

// What the motion pass reads while the graph records it.
struct MotionContext {
    const ViewContext* view;
    PrGpuPipeline pipeline;
    PrGpuGraphTexture visibility;
    PrGpuGraphTexture depth;
    PrGpuGraphTexture motion;
};

void recordMotion(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const MotionContext& c = *static_cast<const MotionContext*>(context);
    const ViewContext& view = *c.view;
    RenderVisbufferUniforms uniforms = view.uniforms;
    uniforms.visibility = prGpuGraphTexture(view.graph, c.visibility).id;
    uniforms.depth = prGpuGraphTexture(view.graph, c.depth).id;
    uniforms.motion = prGpuTextureStorageHandle(view.visbuffer->device, prGpuGraphTexture(view.graph, c.motion));
    prGpuCommandsSetPipeline(commands, c.pipeline);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    prGpuCommandsDispatch(commands, PrGpuExtent{(view.extent.x + 7) / 8, (view.extent.y + 7) / 8, 1});
}

// Adds the pass that writes the motion of each pixel of a view from its visibility buffer, and returns the motion, or
// none if the device makes no such pipeline.
PrGpuGraphTexture addMotionPass(RenderVisbuffer* v, PrGpuGraph* graph, ViewContext* view,
        PrGpuGraphTexture visibility, PrGpuGraphTexture depth) {
    PrGpuPipeline pipeline = motionPipeline(v);
    if (pipeline.id == 0)
        return PrGpuGraphTexture{};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(kMotionFormat, view->extent,
        PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
    desc.name = "render visbuffer motion";
    PrGpuGraphTexture motion = prGpuGraphAddTexture(graph, &desc);
    MotionContext* context = static_cast<MotionContext*>(prGpuGraphAlloc(graph, sizeof(MotionContext)));
    *context = MotionContext{view, pipeline, visibility, depth, motion};
    PrGpuGraphPass pass = prGpuGraphAddWork(graph, "render visbuffer motion", recordMotion, context);
    useDraws(graph, pass, *view, false);
    prGpuGraphUseTexture(graph, pass, visibility, PrGpuAccessFlag_ComputeRead);
    prGpuGraphUseTexture(graph, pass, depth, PrGpuAccessFlag_ComputeRead);
    prGpuGraphUseTexture(graph, pass, motion, PrGpuAccessFlag_ComputeWrite);
    return motion;
}

// Sets the rows of a view's uniforms that its motion pass reads, from its frame.
void setMotionRows(RenderVisbufferUniforms* u, const PrRenderViewFrame& frame) {
    PrMatrix4 current = prMatrix4Concat(&frame.camera.view, &frame.camera.projection);
    PrMatrix4 previous = prMatrix4Concat(&frame.previousCamera.view, &frame.previousCamera.projection);
    PrCamera jittered = prRenderViewFrameCamera(&frame);
    PrMatrix4 worldToClip = prMatrix4Concat(&jittered.view, &jittered.projection);
    PrMatrix4 clipToWorld = prMatrix4Identity();
    prMatrix4Invert(&worldToClip, &clipToWorld);
    for (uint32_t row = 0; row < 4; ++row) {
        u->current[row] = rowOf(current, row);
        u->previous[row] = rowOf(previous, row);
        u->clipToWorld[row] = rowOf(clipToWorld, row);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderVisbuffer : RenderVisbuffer {};

PrStatus prRenderVisbufferCreate(PrRender* render, const PrRenderVisbufferShaders* PR_NULLABLE shaders,
        PrRenderVisbuffer* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrRenderVisbufferShaders* passes = shaders != nullptr ? shaders : renderLibraryVisbufferShaders();
    PR_ASSERT(passes->set == prRenderShaderSet(render));
    PR_ASSERT(passes->set->shaderCount <= kMaxShaders);
    PrGpuDevice* device = prRenderDevice(render);
    if ((prGpuDeviceInfo(device).features & PrGpuFeatureFlag_Bindless) == 0)
        return PrStatus_NotSupported;
    PrRenderVisbuffer* v = allocZeroed<PrRenderVisbuffer>();
    v->render = render;
    v->device = device;
    v->shaders = prRenderShaderSet(render);
    v->passes = passes;
    PrStatus status = createDeviceObjects(v);
    if (status != PrStatus_Ok) {
        prRenderVisbufferDestroy(v);
        return status;
    }
    *out = v;
    return PrStatus_Ok;
}

void prRenderVisbufferDestroy(PrRenderVisbuffer* PR_NULLABLE visbuffer) {
    if (visbuffer == nullptr)
        return;
    RenderVisbuffer* v = visbuffer;
    for (uint32_t i = 0; i < v->pipelines.count; ++i)
        prGpuPipelineRelease(v->device, v->pipelines.data[i].pipeline);
    v->pipelines.reset();
    prGpuPipelineRelease(v->device, v->motion);
    prGpuTextureRelease(v->device, v->white);
    for (PrGpuShaderLibrary* library : v->libraries)
        prGpuShaderLibraryDestroy(library);
    prMemoryFree(visbuffer);
}

PrRenderVisbufferPipelineInfo prRenderVisbufferPipelineInfo(const PrRenderVisbuffer* visbuffer) {
    return PrRenderVisbufferPipelineInfo{.count = visbuffer->pipelines.count, .seconds = visbuffer->pipelineSeconds};
}

PrRenderVisbufferViewDesc prRenderVisbufferViewDescDefault(void) {
    return PrRenderVisbufferViewDesc{
        .camera = {.view = prMatrix4Identity(), .projection = prMatrix4Identity()},
        .mask = 0xffffffffu,
        .exposure = 1,
        .shadows = true,
    };
}

PrRenderVisbufferDesc prRenderVisbufferDescDefault(void) {
    return PrRenderVisbufferDesc{
        .shadowMapSize = 2048,
        .clusters = prRenderClusterOptionsDefault(),
        .denoise = prRenderRayShadowsDenoiseDescDefault(),
    };
}

void prRenderVisbufferAdd(PrRenderVisbuffer* visbuffer, PrGpuGraph* graph, const PrRenderVisbufferDesc* desc,
        PrRenderVisbufferViewTextures* PR_NULLABLE out) {
    RenderVisbuffer* v = visbuffer;
    PrRender* r = v->render;
    for (uint32_t i = 0; i < desc->viewCount; ++i)
        out[i] = PrRenderVisbufferViewTextures{};
    PR_ASSERT(desc->contentCount <= kRenderVisbufferMaxContents);

    // The frame: its uniforms, the renderer's records in the graph, and the shadow map.
    PrRenderFrameEnvironment environment = desc->environment;
    if (environment.cube.id == 0)
        environment = prRenderFrameEnvironmentBlack(r);
    PrRenderFrameLights lights = prRenderSceneFrameLights(r, desc->lights);
    RenderVisbufferUniforms uniforms = frameUniforms(v, *desc, environment, lights);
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
        const PrRenderVisbufferViewDesc& view = desc->views[i];
        PrUVec2 extent = view.extent;
        if (extent.x == 0 || extent.y == 0)
            continue;
        // The view: its uniforms, what it sees of each content, and its targets.
        bool shadowed = view.shadows && shadowMap.id != 0;
        RenderVisbufferUniforms viewed = viewUniforms(uniforms, view, shadowed);
        PrRenderContentViewDesc seen{
            .area = prRenderAreaFromCamera(&view.camera, extent),
            .mask = view.mask & ~kPrRenderVisibilityShadow,
        };
        uint32_t blended = 0;
        uint32_t readsBehind = 0;
        PrRenderContentView* const* contents = selectContents(graph, *desc, seen, &viewed, &blended, &readsBehind);
        PrGpuTextureUsageFlags sampledTarget = PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled;
        PrGpuGraphTexture visibility = addTarget(graph, kVisibilityFormat, extent, sampledTarget, 1);
        // Traced shadows read the view's depth, and the motion of its pixels.
        bool traces = view.areaShadows && view.frame != nullptr && desc->rays != nullptr;
        PR_ASSERT(view.frame == nullptr || (view.frame->extent.x == extent.x && view.frame->extent.y == extent.y));
        PrGpuTextureUsageFlags depthUsage = PrGpuTextureUsageFlag_DepthStencil;
        if (view.keepsDepth || traces)
            depthUsage |= PrGpuTextureUsageFlag_Sampled;
        PrGpuGraphTexture depth = addTarget(graph, kDepthFormat, extent, depthUsage, 1);
        PrGpuGraphTexture color = addTarget(graph, kColorFormat, extent, sampledTarget, 1);
        PrGpuGraphTexture behind{};
        if (readsBehind != 0 && blended != 0)
            behind = addTarget(graph, kColorFormat, extent, sampledTarget, uint8_t(prGpuMipLevels(extent)));
        // The blended draws test the depth that the visibility pass wrote.
        PrGpuStore depthStore = view.keepsDepth ? PrGpuStore_Keep : PrGpuStore_Discard;
        PrGpuStore shadeDepthStore = blended != 0 ? PrGpuStore_Keep : depthStore;
        uint32_t shownWords = (v->shaders->shaderCount + 31) / 32 + 1;
        uint32_t* shown = static_cast<uint32_t*>(prGpuGraphAlloc(graph, sizeof(uint32_t) * shownWords));
        for (uint32_t w = 0; w < shownWords; ++w)
            shown[w] = 0;

        PrRenderClusters clusters = prRenderClustersAdd(r, graph, &lights, &view.camera, &desc->clusters);
        viewed.show = view.show;
        if (view.frame != nullptr)
            setMotionRows(&viewed, *view.frame);
        ViewContext* context = viewContext(graph, ViewContext{
            .visbuffer = v,
            .graph = graph,
            .uniforms = viewed,
            .contents = contents,
            .contentCount = desc->contentCount,
            .materials = materials,
            .clusters = clusters,
            .shading = prRenderShadingClass(&lights),
            .shadowMap = shadowed ? shadowMap : PrGpuGraphTexture{},
            .shadowRanges = shadowed ? shadowRanges : PrGpuGraphBuffer{},
            .visibility = visibility,
            .behind = behind,
            .probes = desc->probes,
            .extent = extent,
            .shown = shown,
        });
        addVisibilityPass(graph, context, visibility, depth);
        if (traces) {
            // The trace and the denoiser are two steps, so that an application gives its own denoiser.
            PrGpuGraphTexture motion = addMotionPass(v, graph, context, visibility, depth);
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
            denoise.ids = visibility;
            PrRenderRayShadowsDenoised denoised{};
            if (samples.id != 0 && motion.id != 0 && desc->denoiser != nullptr)
                denoised = desc->denoiser(desc->denoiserContext, r, graph, &denoise);
            else if (samples.id != 0 && motion.id != 0)
                denoised = prRenderRayShadowsDenoise(r, graph, &denoise);
            context->areaShadows = denoised.ratio;
            const PrGpuGraphTexture shows[PrRenderVisbufferShow_Count] = {
                {}, samples, denoised.ratio, motion, denoised.history, denoised.history,
            };
            context->showTexture = shows[view.show < PrRenderVisbufferShow_Count ? view.show : 0];
        }
        addShadePass(graph, context, color, visibility, depth, shadeDepthStore);
        if (blended != 0) {
            // The shaded color is the scene behind the blended draws that read it.
            if (behind.id != 0)
                addBehindFill(graph, color, behind, extent);
            addBlendedPass(graph, context, color, depth, behind, depthStore);
        }
        out[i] = PrRenderVisbufferViewTextures{.color = color, .depth = view.keepsDepth ? depth : PrGpuGraphTexture{}};
    }
}

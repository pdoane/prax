// Traced shadows of the lights of an area: the trace of a view's samples of the ratio estimator, and the denoiser that
// turns them into each pixel's ratio.

#include "pr/render_ray_shadows.h"
#include "render/src/render_ray_shadows.h"

#include "pr/assert.h"
#include "pr/mem.h"

#include "render/src/kRenderShadowDenoiseShaders.h"
#include "render/src/kRenderShadowRangesShaders.h"
#include "render/src/kRenderShadowTraceRayShaders.h"
#include "render/src/kRenderShadowTraceShaders.h"

namespace pr_impl {

namespace {

// The formats of the trace's samples, of the denoiser's sums and surfaces, and of its ratio.
constexpr PrGpuFormat kSamplesFormat = PrGpuFormat_Rg16F;
constexpr PrGpuFormat kSumsFormat = PrGpuFormat_Rgba16F;
constexpr PrGpuFormat kRatioFormat = PrGpuFormat_R16F;

// The names of the denoiser's histories among the view's.
constexpr PrStringView kSumsName = "render ray shadows sums";
constexpr PrStringView kSurfacesName = "render ray shadows surfaces";

// What each pipeline is made from: its library's bytes and its entry point.
struct ShadowPipelineSource {
    PrByteView bytes;
    PrStringView entry;
    PrStringView name;
};

constexpr ShadowPipelineSource kSources[RenderShadowPipeline_Count] = {
    {{kRenderShadowTraceShaders, sizeof(kRenderShadowTraceShaders)}, "shadowTrace", "render ray shadows trace"},
    {{kRenderShadowTraceRayShaders, sizeof(kRenderShadowTraceRayShaders)}, "shadowTrace", "render ray shadows trace"},
    {{kRenderShadowDenoiseShaders, sizeof(kRenderShadowDenoiseShaders)}, "motionStatic", "render motion"},
    {{kRenderShadowDenoiseShaders, sizeof(kRenderShadowDenoiseShaders)}, "shadowTemporal", "render ray shadows temporal"},
    {{kRenderShadowDenoiseShaders, sizeof(kRenderShadowDenoiseShaders)}, "shadowFilter", "render ray shadows filter"},
    {{kRenderShadowRangesShaders, sizeof(kRenderShadowRangesShaders)}, "shadowRanges", "render shadow ranges"},
};

PrRenderVec4 rowOf(const PrMatrix4& matrix, uint32_t row, float sign) {
    const float* m = matrix.m[row];
    return PrRenderVec4{sign * m[0], sign * m[1], sign * m[2], sign * m[3]};
}

// What a pass reads while the graph records it.
struct ShadowPass {
    PrGpuGraph* graph;
    const Render* render;
    PrGpuPipeline pipeline;
    PrUVec2 extent;
    const RenderShadowBinding* bindings;
    uint32_t bindingCount;
    const PrRenderClusters* PR_NULLABLE clusters;
    uint32_t clustersOffset;
    uint32_t size;
    uint8_t* uniforms;
};

void recordShadowPass(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const ShadowPass& p = *static_cast<const ShadowPass*>(context);
    for (uint32_t i = 0; i < p.bindingCount; ++i) {
        const RenderShadowBinding& binding = p.bindings[i];
        uint32_t handle = 0;
        if (binding.texture.id != 0) {
            PrGpuTexture texture = prGpuGraphTexture(p.graph, binding.texture);
            handle = binding.writes ? prGpuTextureStorageHandle(p.render->device, texture) : texture.id;
        }
        prMemCopy(p.uniforms + binding.offset, &handle, sizeof(handle));
    }
    if (p.clusters != nullptr) {
        PrRenderClusterRecord record = prRenderClustersRecord(p.clusters, p.graph);
        prMemCopy(p.uniforms + p.clustersOffset, &record, sizeof(record));
    }
    prGpuCommandsSetPipeline(commands, p.pipeline);
    prGpuCommandsSetUniforms(commands, p.uniforms, p.size);
    prGpuCommandsDispatch(commands, PrGpuExtent{(p.extent.x + 7) / 8, (p.extent.y + 7) / 8, 1});
}

// Adds a texture of the frame at a view's extent that passes write and read.
PrGpuGraphTexture addTexture(PrGpuGraph* graph, PrGpuFormat format, PrUVec2 extent, PrStringView name) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent,
        PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
    desc.name = name;
    return prGpuGraphAddTexture(graph, &desc);
}

} // namespace

RenderShadowView renderShadowView(const PrRenderViewFrame* frame) {
    RenderShadowView view{};
    PrCamera jittered = prRenderViewFrameCamera(frame);
    PrMatrix4 worldToClip = prMatrix4Concat(&jittered.view, &jittered.projection);
    PrMatrix4 clipToWorld = prMatrix4Identity();
    prMatrix4Invert(&worldToClip, &clipToWorld);
    PrMatrix4 current = prMatrix4Concat(&frame->camera.view, &frame->camera.projection);
    PrMatrix4 previous = prMatrix4Concat(&frame->previousCamera.view, &frame->previousCamera.projection);
    for (uint32_t row = 0; row < 4; ++row) {
        view.clipToWorld[row] = rowOf(clipToWorld, row, 1);
        view.current[row] = rowOf(current, row, 1);
        view.previous[row] = rowOf(previous, row, 1);
    }
    // The camera looks along its space's negative z axis, so a point's distance along the axis is its negated z.
    view.axis = rowOf(frame->camera.view, 2, -1);
    view.previousAxis = rowOf(frame->previousCamera.view, 2, -1);
    PrVec3 eye = prCameraPosition(&frame->camera);
    view.position = PrRenderVec4{eye.x, eye.y, eye.z, 1};
    view.jitterX = frame->previousJitter.x - frame->jitter.x;
    view.jitterY = frame->previousJitter.y - frame->jitter.y;
    view.width = frame->extent.x;
    view.height = frame->extent.y;
    return view;
}

PrGpuPipeline renderShadowPipeline(Render* render, RenderShadowPipeline pipeline) {
    Render* r = render;
    if (!r->bindless)
        return PrGpuPipeline{};
    if (!r->shadowTried[pipeline]) {
        r->shadowTried[pipeline] = true;
        const ShadowPipelineSource& source = kSources[pipeline];
        bool rays = pipeline == RenderShadowPipeline_TraceStructures;
        if (rays && (prGpuDeviceInfo(r->device).features & PrGpuFeatureFlag_RayQuery) == 0)
            return PrGpuPipeline{};
        if (prGpuShaderLibraryCreate(r->device, source.bytes.data, source.bytes.size, &r->shadowLibraries[pipeline]) !=
                PrStatus_Ok)
            return PrGpuPipeline{};
        if (prGpuPipelineCreateCompute(r->device, r->shadowLibraries[pipeline], source.entry, source.name,
                &r->shadowPipelines[pipeline]) != PrStatus_Ok)
            r->shadowPipelines[pipeline] = PrGpuPipeline{};
    }
    return r->shadowPipelines[pipeline];
}

PrGpuGraphPass renderShadowPass(Render* render, PrGpuGraph* graph, PrStringView name, PrGpuPipeline pipeline,
        const void* uniforms, uint32_t size, PrUVec2 extent, Span<const RenderShadowBinding> bindings,
        const PrRenderClusters* PR_NULLABLE clusters, uint32_t clustersOffset) {
    ShadowPass* pass = static_cast<ShadowPass*>(prGpuGraphAlloc(graph, sizeof(ShadowPass)));
    uint8_t* held = static_cast<uint8_t*>(prGpuGraphAlloc(graph, size));
    prMemCopy(held, uniforms, size);
    RenderShadowBinding* heldBindings =
        static_cast<RenderShadowBinding*>(prGpuGraphAlloc(graph, sizeof(RenderShadowBinding) * bindings.count()));
    for (uint32_t i = 0; i < bindings.count(); ++i)
        heldBindings[i] = bindings[i];
    const PrRenderClusters* heldClusters = nullptr;
    if (clusters != nullptr) {
        PrRenderClusters* copy = static_cast<PrRenderClusters*>(prGpuGraphAlloc(graph, sizeof(PrRenderClusters)));
        *copy = *clusters;
        heldClusters = copy;
    }
    *pass = ShadowPass{
        .graph = graph,
        .render = render,
        .pipeline = pipeline,
        .extent = extent,
        .bindings = heldBindings,
        .bindingCount = uint32_t(bindings.count()),
        .clusters = heldClusters,
        .clustersOffset = clustersOffset,
        .size = size,
        .uniforms = held,
    };
    PrGpuGraphPass added = prGpuGraphAddWork(graph, name, recordShadowPass, pass);
    for (const RenderShadowBinding& binding : bindings) {
        if (binding.texture.id != 0) {
            prGpuGraphUseTexture(graph, added, binding.texture,
                binding.writes ? PrGpuAccessFlag_ComputeWrite : PrGpuAccessFlag_ComputeRead);
        }
    }
    if (clusters != nullptr && clusters->cells.id != 0) {
        prGpuGraphUseBuffer(graph, added, clusters->cells, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, added, clusters->lights, PrGpuAccessFlag_ComputeRead);
    }
    return added;
}

} // namespace pr_impl

using namespace pr_impl;

PrGpuGraphTexture prRenderRayShadowsTrace(PrRender* render, PrGpuGraph* graph, const PrRenderRayShadowsTraceDesc* desc) {
    Render* r = render;
    const PrRenderRayFrame* rays = desc->rays;
    PrGpuPipeline pipeline = renderShadowPipeline(r,
        rays->hardware ? RenderShadowPipeline_TraceStructures : RenderShadowPipeline_TraceBuffers);
    PrUVec2 extent = desc->view->extent;
    if (pipeline.id == 0 || extent.x == 0 || extent.y == 0)
        return PrGpuGraphTexture{};
    PrGpuGraphTexture samples = addTexture(graph, kSamplesFormat, extent, "render ray shadows samples");
    RenderShadowTraceUniforms u{};
    u.view = renderShadowView(desc->view);
    u.rays = rays->record;
    u.clusters = desc->clusters->record;
    u.tables = r->tables.id;
    u.index = desc->view->index;
    u.seed = desc->seed;
    const RenderShadowBinding bindings[] = {
        {desc->depth, offsetof(RenderShadowTraceUniforms, depth), false},
        {samples, offsetof(RenderShadowTraceUniforms, samples), true},
    };
    PrGpuGraphPass pass = renderShadowPass(r, graph, "render ray shadows trace", pipeline, &u, sizeof(u), extent,
        bindings, desc->clusters, offsetof(RenderShadowTraceUniforms, clusters));
    prRenderRayFrameUse(rays, graph, pass, PrGpuAccessFlag_ComputeRead);
    return samples;
}

PrRenderRayShadowsDenoiseDesc prRenderRayShadowsDenoiseDescDefault(void) {
    return PrRenderRayShadowsDenoiseDesc{.iterations = 3, .maxFrames = 32, .clamp = 1, .variance = 4};
}

PrRenderRayShadowsDenoised prRenderRayShadowsDenoise(PrRender* render, PrGpuGraph* graph,
        const PrRenderRayShadowsDenoiseDesc* desc) {
    Render* r = render;
    PrGpuPipeline temporal = renderShadowPipeline(r, RenderShadowPipeline_Temporal);
    PrGpuPipeline filter = renderShadowPipeline(r, RenderShadowPipeline_Filter);
    PrUVec2 extent = desc->view->extent;
    if (temporal.id == 0 || filter.id == 0 || extent.x == 0 || extent.y == 0)
        return PrRenderRayShadowsDenoised{};
    const PrByteView noKey{};
    PrRenderViewTextures sums = prRenderViewFrameTextures(desc->view, graph, kSumsName, kSumsFormat, noKey);
    PrRenderViewTextures surfaces = prRenderViewFrameTextures(desc->view, graph, kSurfacesName, kSumsFormat, noKey);
    if (sums.next.id == 0 || surfaces.next.id == 0)
        return PrRenderRayShadowsDenoised{};

    RenderShadowUniforms u{};
    u.view = renderShadowView(desc->view);
    u.maxFrames = desc->maxFrames > 1 ? desc->maxFrames : 1;
    u.clamp = desc->clamp;
    u.variance = desc->variance;
    bool continues = sums.previous.id != 0 && surfaces.previous.id != 0;
    const RenderShadowBinding temporalBindings[] = {
        {desc->depth, offsetof(RenderShadowUniforms, depth), false},
        {desc->motion, offsetof(RenderShadowUniforms, motion), false},
        {desc->ids, offsetof(RenderShadowUniforms, ids), false},
        {desc->samples, offsetof(RenderShadowUniforms, samples), false},
        {continues ? sums.previous : PrGpuGraphTexture{}, offsetof(RenderShadowUniforms, previous), false},
        {continues ? surfaces.previous : PrGpuGraphTexture{}, offsetof(RenderShadowUniforms, previousSurfaces), false},
        {sums.next, offsetof(RenderShadowUniforms, next), true},
        {surfaces.next, offsetof(RenderShadowUniforms, nextSurfaces), true},
    };
    renderShadowPass(r, graph, "render ray shadows temporal", temporal, &u, sizeof(u), extent, temporalBindings,
        nullptr, 0);

    PrGpuGraphTexture ratio = addTexture(graph, kRatioFormat, extent, "render ray shadows ratio");
    PrGpuGraphTexture input = sums.next;
    uint32_t iterations = desc->iterations > 0 ? desc->iterations : 1;
    for (uint32_t i = 0; i < iterations; ++i) {
        bool last = i + 1 == iterations;
        PrGpuGraphTexture output = last ? ratio : addTexture(graph, kSumsFormat, extent, "render ray shadows filtered");
        RenderShadowUniforms iteration = u;
        iteration.step = 1u << i;
        iteration.last = last ? 1 : 0;
        const RenderShadowBinding bindings[] = {
            {desc->depth, offsetof(RenderShadowUniforms, depth), false},
            {surfaces.next, offsetof(RenderShadowUniforms, surfaces), false},
            {input, offsetof(RenderShadowUniforms, input), false},
            {output, offsetof(RenderShadowUniforms, output), true},
        };
        renderShadowPass(r, graph, "render ray shadows filter", filter, &iteration, sizeof(iteration), extent, bindings,
            nullptr, 0);
        input = output;
    }
    return PrRenderRayShadowsDenoised{.ratio = ratio, .history = sums.next};
}

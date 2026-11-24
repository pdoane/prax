// The ray tracing debug renderer: a compute pass for each view that traces a ray scene, and shades what the rays meet
// or accumulates the occlusion about it.

#include "pr/render_trace.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/gpu_ray.h"
#include "pr/render_frame.h"
#include "pr/render_records.h"

#include "render_trace/src/kRenderTraceOcclusionRayShaders.h"
#include "render_trace/src/kRenderTraceOcclusionShaders.h"
#include "render_trace/src/kRenderTraceOcclusionSlotShaders.h"
#include "render_trace/src/render_trace_uniforms.h"
#include "render_trace_shaders/RenderLibraryTraceShaders.h"

namespace pr_impl {

namespace {

// The format of a view's color.
constexpr PrGpuFormat kColorFormat = PrGpuFormat_Rgba16F;

// What a pipeline traces: by mode, through the scene in buffers or the device's structures.
enum {
    Pipeline_ShadeBuffers,
    Pipeline_ShadeStructures,
    Pipeline_OcclusionBuffers,
    Pipeline_OcclusionStructures,
    Pipeline_Count,
};
typedef uint8_t Pipeline;

struct RenderTrace {
    PrRender* render;
    PrGpuDevice* device;
    const PrRenderTraceShaders* passes;
    bool bindless;

    // The libraries and pipelines, by Pipeline, which a device makes only of those that it runs.
    PrGpuShaderLibrary* PR_NULLABLE libraries[Pipeline_Count];
    PrGpuPipeline pipelines[Pipeline_Count];

    PrGpuTexture white;             // one white texel, the scene behind a surface, which no pass has
    PrGpuSampler whiteSampler;
};

// Makes a pipeline from a library's bytes, or leaves it none if the device runs no such library.
void makePipeline(RenderTrace* t, Pipeline pipeline, PrByteView bytes, PrStringView entry, PrStringView name) {
    if (prGpuShaderLibraryCreate(t->device, bytes.data, bytes.size, &t->libraries[pipeline]) != PrStatus_Ok)
        return;
    if (prGpuPipelineCreateCompute(t->device, t->libraries[pipeline], entry, name, &t->pipelines[pipeline]) !=
            PrStatus_Ok)
        t->pipelines[pipeline] = PrGpuPipeline{};
}

// What a view's pass reads while the graph records it.
struct ViewContext {
    RenderTrace* trace;
    PrGpuGraph* graph;
    const PrRenderRayFrame* rays;
    RenderTraceUniforms uniforms;
    PrGpuPipeline pipeline;
    PrGpuGraphTexture color;
    PrGpuGraphTexture accumulation;
    PrGpuGraphBuffer lights;
    bool occlusion;
};

// Records a view's dispatch, one thread for each pixel.
void recordView(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    const RenderTrace* t = c.trace;
    PrGpuTexture color = prGpuGraphTexture(c.graph, c.color);
    PrGpuTexture accumulation = prGpuGraphTexture(c.graph, c.accumulation);
    RenderTraceUniforms uniforms = c.uniforms;
    if (t->bindless) {
        uniforms.color = prGpuTextureStorageHandle(t->device, color);
        if (accumulation.id != 0)
            uniforms.accumulation = prGpuTextureStorageHandle(t->device, accumulation);
    }
    prGpuCommandsSetPipeline(commands, c.pipeline);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    if (!t->bindless) {
        prRenderRayFrameBindSlots(c.rays, c.graph, commands, PR_RENDER_SLOT_RAYS);
        prGpuCommandsSetRwTexture(commands, RENDER_TRACE_SLOT_COLOR, color);
        prGpuCommandsSetRwTexture(commands, RENDER_TRACE_SLOT_ACCUMULATION, accumulation);
    }
    PrGpuExtent group = prGpuPipelineGroupSize(t->device, c.pipeline);
    prGpuCommandsDispatch(commands, PrGpuExtent{
        (uniforms.width + group.width - 1) / group.width,
        (uniforms.height + group.height - 1) / group.height, 1,
    });
    if (!t->bindless) {
        prGpuCommandsSetRwTexture(commands, RENDER_TRACE_SLOT_COLOR, PrGpuTexture{});
        prGpuCommandsSetRwTexture(commands, RENDER_TRACE_SLOT_ACCUMULATION, PrGpuTexture{});
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_RAYS, PrGpuBuffer{}, 0);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderTrace : RenderTrace {};

PrStatus prRenderTraceCreate(PrRender* render, const PrRenderTraceShaders* PR_NULLABLE shaders,
        PrRenderTrace* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrRenderTraceShaders* passes = shaders != nullptr ? shaders : renderLibraryTraceShaders();
    PR_ASSERT(passes->set == prRenderShaderSet(render));
    PrRenderTrace* t = allocZeroed<PrRenderTrace>();
    t->render = render;
    t->device = prRenderDevice(render);
    t->passes = passes;
    PrGpuFeatureFlags features = prGpuDeviceInfo(t->device).features;
    t->bindless = (features & PrGpuFeatureFlag_Bindless) != 0;
    if (t->bindless) {
        makePipeline(t, Pipeline_ShadeBuffers, passes->shadeHandles, "traceShade", "render trace shade");
        makePipeline(t, Pipeline_OcclusionBuffers, PrByteView{
            kRenderTraceOcclusionShaders,
            sizeof(kRenderTraceOcclusionShaders),
        }, "traceOcclusion", "render trace occlusion");
        if ((features & PrGpuFeatureFlag_RayQuery) != 0) {
            makePipeline(t, Pipeline_ShadeStructures, passes->shadeRays, "traceShade", "render trace shade");
            makePipeline(t, Pipeline_OcclusionStructures, PrByteView{
                kRenderTraceOcclusionRayShaders,
                sizeof(kRenderTraceOcclusionRayShaders),
            }, "traceOcclusion", "render trace occlusion");
        }
    } else {
        makePipeline(t, Pipeline_OcclusionBuffers, PrByteView{
            kRenderTraceOcclusionSlotShaders,
            sizeof(kRenderTraceOcclusionSlotShaders),
        }, "traceOcclusion", "render trace occlusion");
    }
    PrGpuTextureDesc whiteDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
    whiteDesc.name = "render trace white";
    PrStatus status = prGpuTextureCreate(t->device, &whiteDesc, &t->white);
    if (status == PrStatus_Ok) {
        const uint8_t white[4] = {255, 255, 255, 255};
        PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{1, 1});
        prGpuTextureUpload(t->device, t->white, &region, white, 4, 4);
        PrGpuSamplerDesc sampler = prGpuSamplerDescDefault(PrGpuFilter_Nearest, PrGpuAddress_Repeat);
        status = prGpuSamplerIntern(t->device, &sampler, &t->whiteSampler);
    }
    if (status == PrStatus_Ok && t->pipelines[Pipeline_OcclusionBuffers].id == 0)
        status = PrStatus_NotSupported;
    if (status != PrStatus_Ok) {
        prRenderTraceDestroy(t);
        return status;
    }
    *out = t;
    return PrStatus_Ok;
}

void prRenderTraceDestroy(PrRenderTrace* PR_NULLABLE trace) {
    if (trace == nullptr)
        return;
    RenderTrace* t = trace;
    for (uint32_t i = 0; i < Pipeline_Count; ++i) {
        prGpuPipelineRelease(t->device, t->pipelines[i]);
        prGpuShaderLibraryDestroy(t->libraries[i]);
    }
    prGpuTextureRelease(t->device, t->white);
    prMemoryFree(trace);
}

PrRenderTraceViewDesc prRenderTraceViewDescDefault(void) {
    return PrRenderTraceViewDesc{
        .camera = {.view = prMatrix4Identity(), .projection = prMatrix4Identity()},
        .mask = 0xffu,
        .exposure = 1,
        .shadowLight = kPrRenderNoLight,
        .radius = 1,
        .samples = 4,
    };
}

PrRenderTraceDesc prRenderTraceDescDefault(void) {
    return PrRenderTraceDesc{};
}

void prRenderTraceAdd(PrRenderTrace* trace, PrGpuGraph* graph, const PrRenderTraceDesc* desc,
        PrGpuGraphTexture* PR_NULLABLE colors) {
    RenderTrace* t = trace;
    PrRender* r = t->render;
    for (uint32_t i = 0; i < desc->viewCount; ++i)
        colors[i] = PrGpuGraphTexture{};
    if (desc->rays == nullptr)
        return;
    const PrRenderRayFrame* rays = desc->rays;
    PrRenderFrameEnvironment environment = desc->environment;
    if (environment.cube.id == 0)
        environment = prRenderFrameEnvironmentBlack(r);
    PrRenderFrameLights lights = prRenderSceneFrameLights(r, desc->lights);
    PrGpuGraphBuffer materials = prGpuGraphImportBuffer(graph, prRenderMaterialBuffer(r), PrGpuAccessFlag_ShaderRead);
    PrGpuGraphBuffer lightBuffer{};
    if (lights.buffer.id != 0)
        lightBuffer = prGpuGraphImportBuffer(graph, lights.buffer, PrGpuAccessFlag_ShaderRead);

    for (uint32_t i = 0; i < desc->viewCount; ++i) {
        const PrRenderTraceViewDesc& view = desc->views[i];
        if (view.extent.x == 0 || view.extent.y == 0)
            continue;
        bool occlusion = view.mode == PrRenderTraceMode_Occlusion;
        Pipeline kind = occlusion ? Pipeline_OcclusionBuffers : Pipeline_ShadeBuffers;
        if (rays->hardware)
            kind = occlusion ? Pipeline_OcclusionStructures : Pipeline_ShadeStructures;
        PrGpuPipeline pipeline = t->pipelines[kind];
        if (pipeline.id == 0 || (occlusion && view.accumulation.id == 0))
            continue;
        RenderTraceUniforms u{};
        u.camera = prRenderCameraRecordFromCamera(&view.camera, view.extent, view.exposure > 0 ? view.exposure : 1);
        u.shadow.map = t->white.id;
        u.shadow.light = kPrRenderNoLight;
        u.environment = prRenderEnvironmentRecordFromFrame(&environment);
        u.behind = PrRenderBehindRecord{.texture = t->white.id, .sampler = t->whiteSampler.id, .lastLevel = -1};
        if (desc->probes != nullptr && !occlusion)
            u.probes = desc->probes->record;
        u.clusters.lights = lights.buffer.id;
        u.clusters.lightCount = lights.count;
        u.rays = rays->record;
        u.materials = prRenderMaterialBuffer(r).id;
        u.tables = prRenderTableTexture(r).id;
        u.time = desc->time;
        u.mask = view.mask & 0xffu;
        u.shadowLight = view.shadowLight;
        u.sample = view.sample;
        u.radius = view.radius;
        u.samples = view.samples;
        u.width = view.extent.x;
        u.height = view.extent.y;

        PrGpuTextureDesc colorDesc = prGpuTextureDesc2d(kColorFormat, view.extent,
            PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
        colorDesc.name = "render trace color";
        PrGpuGraphTexture color = prGpuGraphAddTexture(graph, &colorDesc);
        ViewContext* context = static_cast<ViewContext*>(prGpuGraphAlloc(graph, sizeof(ViewContext)));
        *context = ViewContext{
            .trace = t,
            .graph = graph,
            .rays = rays,
            .uniforms = u,
            .pipeline = pipeline,
            .color = color,
            .accumulation = occlusion ? view.accumulation : PrGpuGraphTexture{},
            .lights = lightBuffer,
            .occlusion = occlusion,
        };
        PrGpuGraphPass pass = prGpuGraphAddWork(graph, occlusion ? "render trace occlusion" : "render trace shade",
            recordView, context);
        prRenderRayFrameUse(rays, graph, pass, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, pass, materials, PrGpuAccessFlag_ComputeRead);
        if (lightBuffer.id != 0)
            prGpuGraphUseBuffer(graph, pass, lightBuffer, PrGpuAccessFlag_ComputeRead);
        if (desc->probes != nullptr && !occlusion)
            prRenderProbeFrameUse(desc->probes, graph, pass, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseTexture(graph, pass, color, PrGpuAccessFlag_ComputeWrite);
        if (occlusion)
            prGpuGraphUseTexture(graph, pass, view.accumulation, PrGpuAccessFlag_ComputeWrite);
        colors[i] = color;
    }
}

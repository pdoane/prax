// The path tracer: a compute pass for each view that traces paths through a ray scene and adds them to the view's
// accumulation.

#include "pr/render_pathtrace.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/gpu_ray.h"
#include "pr/raw_array.h"
#include "pr/render_frame.h"
#include "pr/render_records.h"
#include "pr/render_view.h"

#include "render_pathtrace/src/render_pathtrace_uniforms.h"
#include "render_pathtrace_shaders/RenderLibraryPathtraceShaders.h"

namespace pr_impl {

namespace {

static_assert(kRenderPathtraceCombined == PrRenderPathtraceEstimator_Combined);
static_assert(kRenderPathtraceSamples == PrRenderPathtraceEstimator_Samples);
static_assert(kRenderPathtraceRays == PrRenderPathtraceEstimator_Rays);

// The format of a view's color.
constexpr PrGpuFormat kColorFormat = PrGpuFormat_Rgba16F;

// The bytes of a pixel's sum of samples in a view's accumulation: three floats.
constexpr uint64_t kAccumulationBytes = 12;

// The name of a view's accumulation among the view's histories.
constexpr PrStringView kAccumulationName = "render pathtrace accumulation";

// The passes that find the emitters (render_pathtrace_trace.slang, "Emitters"), in the order that they run.
enum {
    EmitterPass_Powers,
    EmitterPass_Blocks,
    EmitterPass_Scan,
    EmitterPass_List,
    EmitterPass_Count,
};
typedef uint8_t EmitterPass;

// The entry point of each emitters' pass, by EmitterPass.
constexpr PrStringView kEmitterEntries[EmitterPass_Count] = {
    "pathtraceEmitterPowers", "pathtraceEmitterBlocks", "pathtraceEmitterScan", "pathtraceEmitterList",
};

// The triangles of a block of the powers' sums, and the threads of a row of a dispatch over the triangles, as the
// shaders count them (kPathtraceEmitterBlock, kPathtraceEmitterRow).
constexpr uint32_t kEmitterBlock = 256;
constexpr uint32_t kEmitterRow = 65536;

// The buffers of the emitters (render_pathtrace_trace.slang, "Emitters").
enum {
    EmitterBuffer_Firsts,
    EmitterBuffer_Powers,
    EmitterBuffer_Blocks,
    EmitterBuffer_List,
    EmitterBuffer_Count,
};
typedef uint8_t EmitterBuffer;

// The emitters of the scene that a frame traced last: the buffers, by EmitterBuffer, which grow and never shrink, their
// sizes in bytes, and what the list was found for. The tracer finds the list again when the renderer's revision, the
// scene, or the number of its draws or triangles changes.
struct Emitters {
    PrGpuBuffer buffers[EmitterBuffer_Count];
    uint64_t sizes[EmitterBuffer_Count];
    uint64_t revision;
    uint32_t scene;
    uint32_t drawCount;
    uint32_t triangleCount;
    bool found;
};

// What a pipeline traces: the scene in buffers, or the device's structures.
enum {
    Pipeline_Buffers,
    Pipeline_Structures,
    Pipeline_Count,
};
typedef uint8_t Pipeline;

struct RenderPathtrace {
    PrRender* render;
    PrGpuDevice* device;

    // The libraries and pipelines, by Pipeline, which a device makes only of those that it runs.
    PrGpuShaderLibrary* PR_NULLABLE libraries[Pipeline_Count];
    PrGpuPipeline pipelines[Pipeline_Count];

    PrGpuTexture white;             // one white texel, the shadow map of no light

    // The pipelines of the passes that find the emitters, by EmitterPass, from the library that traces the scene in
    // buffers.
    PrGpuPipeline emitterPipelines[EmitterPass_Count];
    Emitters emitters;
};

// What a view's samples were traced with, the key of its accumulation. A frame whose key differs begins the
// accumulation again. The key is compared as bytes.
PR_NO_PADDING_BEGIN
struct PathtraceKey {
    PrRenderEnvironmentRecord environment;
    PrCamera camera;
    uint64_t revision;
    PrUVec2 extent;
    uint32_t mask;
    uint32_t lights;
    float time;
    float lensRadius;
    float focusDistance;
    uint32_t maxBounces;
    uint32_t rouletteBounces;
    float clamp;
    uint32_t seed;
    PrRenderPathtraceEstimator estimator;
    uint8_t _pad0[3];
    uint32_t _pad1[2];
};
PR_NO_PADDING_END

// Makes a pipeline from a library's bytes, or leaves it none if the device runs no such library.
void makePipeline(RenderPathtrace* p, Pipeline pipeline, PrByteView bytes) {
    if (prGpuShaderLibraryCreate(p->device, bytes.data, bytes.size, &p->libraries[pipeline]) != PrStatus_Ok)
        return;
    if (prGpuPipelineCreateCompute(p->device, p->libraries[pipeline], "pathtraceTrace", "render pathtrace",
            &p->pipelines[pipeline]) != PrStatus_Ok)
        p->pipelines[pipeline] = PrGpuPipeline{};
}

// What a view's pass reads while the graph records it.
struct ViewContext {
    RenderPathtrace* pathtrace;
    PrGpuGraph* graph;
    RenderPathtraceUniforms uniforms;
    PrGpuPipeline pipeline;
    PrGpuGraphTexture color;
    PrGpuGraphBuffer accumulation;
};

// Records a view's dispatch, one thread for each pixel.
void recordView(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const ViewContext& c = *static_cast<const ViewContext*>(context);
    const RenderPathtrace* p = c.pathtrace;
    RenderPathtraceUniforms uniforms = c.uniforms;
    uniforms.color = prGpuTextureStorageHandle(p->device, prGpuGraphTexture(c.graph, c.color));
    uniforms.accumulation = prGpuBufferStorageHandle(p->device, prGpuGraphBuffer(c.graph, c.accumulation));
    prGpuCommandsSetPipeline(commands, c.pipeline);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    PrGpuExtent group = prGpuPipelineGroupSize(p->device, c.pipeline);
    prGpuCommandsDispatch(commands, PrGpuExtent{
        (uniforms.width + group.width - 1) / group.width,
        (uniforms.height + group.height - 1) / group.height, 1,
    });
}

// What a pass of the emitters reads while the graph records it.
struct EmitterContext {
    const RenderPathtrace* pathtrace;
    RenderPathtraceUniforms uniforms;
    EmitterPass pass;
    uint32_t threads;
};

// Records a pass of the emitters: `threads` threads in groups of 64, in rows of kEmitterRow threads.
void recordEmitters(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const EmitterContext& c = *static_cast<const EmitterContext*>(context);
    prGpuCommandsSetPipeline(commands, c.pathtrace->emitterPipelines[c.pass]);
    prGpuCommandsSetUniforms(commands, &c.uniforms, sizeof(c.uniforms));
    uint32_t groups = (c.threads + 63) / 64;
    uint32_t rowGroups = kEmitterRow / 64;
    PrGpuExtent extent{groups < rowGroups ? groups : rowGroups, (groups + rowGroups - 1) / rowGroups, 1};
    prGpuCommandsDispatch(commands, extent);
}

// Makes a buffer of the emitters at least `size` bytes, keeping it if it is. Returns false if the device has no memory
// for it.
bool reserveEmitterBuffer(RenderPathtrace* p, EmitterBuffer which, uint64_t size) {
    Emitters& e = p->emitters;
    if (e.buffers[which].id != 0 && e.sizes[which] >= size)
        return true;
    prGpuBufferRelease(p->device, e.buffers[which]);
    e.buffers[which] = PrGpuBuffer{};
    e.sizes[which] = 0;
    uint64_t grown = size + size / 2;
    PrGpuBufferDesc desc{
        .size = grown,
        .usage = PrGpuBufferUsageFlag_Storage,
        .memory = PrGpuMemory_Device,
        .name = "render pathtrace emitters",
    };
    if (prGpuBufferCreate(p->device, &desc, &e.buffers[which]) != PrStatus_Ok) {
        e.buffers[which] = PrGpuBuffer{};
        return false;
    }
    e.sizes[which] = grown;
    return true;
}

// Adds the passes that find the emitters of the frame's ray scene to `graph` if the list is out of date, and fills the
// emitters' fields of `u`. A frame without emitters leaves the handles zero, which the shaders read as no emitters.
void addEmitters(RenderPathtrace* p, PrGpuGraph* graph, const PrRenderRayFrame* rays, PrGpuGraphBuffer materials,
        RenderPathtraceUniforms* u) {
    PrRender* r = p->render;
    Emitters& e = p->emitters;
    PrRenderSceneDraws draws = prRenderSceneDraws(r, rays->scene);
    const PrRenderPartRecord* parts = prRenderParts(r);
    uint32_t partCount = prRenderPartCount(r);
    // The first triangle of each draw, and after the last the number of triangles.
    RawArray<uint32_t> firsts{};
    firsts.resize(draws.count + 1);
    uint64_t triangles = 0;
    for (uint32_t d = 0; d < draws.count; ++d) {
        firsts.data[d] = uint32_t(triangles);
        uint32_t part = draws.draws[d].part;
        if (parts != nullptr && part < partCount)
            triangles += parts[part].indexCount / 3;
    }
    firsts.data[draws.count] = uint32_t(triangles);
    if (draws.count == 0 || triangles == 0 || triangles > 0xffffffffu) {
        firsts.reset();
        return;
    }
    uint32_t triangleCount = uint32_t(triangles);
    uint32_t blockCount = (triangleCount + kEmitterBlock - 1) / kEmitterBlock;
    uint64_t revision = prRenderRevision(r);
    bool current = e.found && e.revision == revision && e.scene == rays->scene.id && e.drawCount == draws.count &&
        e.triangleCount == triangleCount;
    if (!current) {
        e.found = false;
        bool reserved = reserveEmitterBuffer(p, EmitterBuffer_Firsts, uint64_t(draws.count + 1) * 4) &&
            reserveEmitterBuffer(p, EmitterBuffer_Powers, uint64_t(triangleCount) * 4) &&
            reserveEmitterBuffer(p, EmitterBuffer_Blocks, uint64_t(blockCount) * 8) &&
            reserveEmitterBuffer(p, EmitterBuffer_List, 16 + uint64_t(triangleCount) * 8);
        for (uint32_t i = 0; reserved && i < EmitterPass_Count; ++i)
            reserved = p->emitterPipelines[i].id != 0;
        if (!reserved) {
            firsts.reset();
            return;
        }
        prGpuBufferUpload(p->device, e.buffers[EmitterBuffer_Firsts], 0, firsts.data, uint64_t(draws.count + 1) * 4);
    }
    firsts.reset();
    u->drawCount = draws.count;
    u->triangleCount = triangleCount;
    u->emitterFirsts = prGpuBufferStorageHandle(p->device, e.buffers[EmitterBuffer_Firsts]);
    u->emitterPowers = prGpuBufferStorageHandle(p->device, e.buffers[EmitterBuffer_Powers]);
    u->emitterBlocks = prGpuBufferStorageHandle(p->device, e.buffers[EmitterBuffer_Blocks]);
    u->emitters = prGpuBufferStorageHandle(p->device, e.buffers[EmitterBuffer_List]);
    PrGpuGraphBuffer buffers[EmitterBuffer_Count];
    for (uint32_t i = 0; i < EmitterBuffer_Count; ++i)
        buffers[i] = prGpuGraphImportBuffer(graph, e.buffers[i], PrGpuAccessFlag_ComputeRead);
    if (current)
        return;

    // Each pass writes one buffer, and the scan the list's header too, and reads those that the passes before it wrote.
    const uint32_t threads[EmitterPass_Count] = {triangleCount, blockCount, 1, blockCount};
    const EmitterBuffer writes[EmitterPass_Count] = {
        EmitterBuffer_Powers, EmitterBuffer_Blocks, EmitterBuffer_Blocks, EmitterBuffer_List,
    };
    for (uint32_t i = 0; i < EmitterPass_Count; ++i) {
        EmitterContext* context = static_cast<EmitterContext*>(prGpuGraphAlloc(graph, sizeof(EmitterContext)));
        *context = EmitterContext{.pathtrace = p, .uniforms = *u, .pass = EmitterPass(i), .threads = threads[i]};
        PrGpuGraphPass pass = prGpuGraphAddWork(graph, "render pathtrace emitters", recordEmitters, context);
        for (uint32_t b = 0; b < EmitterBuffer_Count; ++b) {
            bool written = b == writes[i] || (i == EmitterPass_Scan && b == EmitterBuffer_List);
            prGpuGraphUseBuffer(graph, pass, buffers[b],
                written ? PrGpuAccessFlag_ComputeWrite : PrGpuAccessFlag_ComputeRead);
        }
        if (i == EmitterPass_Powers) {
            prRenderRayFrameUse(rays, graph, pass, PrGpuAccessFlag_ComputeRead);
            prGpuGraphUseBuffer(graph, pass, materials, PrGpuAccessFlag_ComputeRead);
        }
    }
    for (uint32_t i = 0; i < EmitterBuffer_Count; ++i)
        prGpuGraphLeaveBuffer(graph, buffers[i], PrGpuAccessFlag_ComputeRead);
    e.found = true;
    e.revision = revision;
    e.scene = rays->scene.id;
    e.drawCount = draws.count;
    e.triangleCount = triangleCount;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderPathtrace : RenderPathtrace {};

PrStatus prRenderPathtraceCreate(PrRender* render, const PrRenderPathtraceShaders* PR_NULLABLE shaders,
        PrRenderPathtrace* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrRenderPathtraceShaders* passes = shaders != nullptr ? shaders : renderLibraryPathtraceShaders();
    PR_ASSERT(passes->set == prRenderShaderSet(render));
    PrGpuDevice* device = prRenderDevice(render);
    PrGpuFeatureFlags features = prGpuDeviceInfo(device).features;
    if ((features & PrGpuFeatureFlag_Bindless) == 0)
        return PrStatus_NotSupported;
    PrRenderPathtrace* p = allocZeroed<PrRenderPathtrace>();
    p->render = render;
    p->device = device;
    makePipeline(p, Pipeline_Buffers, passes->traceHandles);
    for (uint32_t i = 0; p->libraries[Pipeline_Buffers] != nullptr && i < EmitterPass_Count; ++i) {
        if (prGpuPipelineCreateCompute(device, p->libraries[Pipeline_Buffers], kEmitterEntries[i],
                "render pathtrace emitters", &p->emitterPipelines[i]) != PrStatus_Ok)
            p->emitterPipelines[i] = PrGpuPipeline{};
    }
    if ((features & PrGpuFeatureFlag_RayQuery) != 0)
        makePipeline(p, Pipeline_Structures, passes->traceRays);
    PrGpuTextureDesc whiteDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
    whiteDesc.name = "render pathtrace white";
    PrStatus status = prGpuTextureCreate(device, &whiteDesc, &p->white);
    if (status == PrStatus_Ok) {
        const uint8_t white[4] = {255, 255, 255, 255};
        PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, PrUVec2{1, 1});
        prGpuTextureUpload(device, p->white, &region, white, 4, 4);
    }
    if (status == PrStatus_Ok && p->pipelines[Pipeline_Buffers].id == 0)
        status = PrStatus_NotSupported;
    if (status != PrStatus_Ok) {
        prRenderPathtraceDestroy(p);
        return status;
    }
    *out = p;
    return PrStatus_Ok;
}

void prRenderPathtraceDestroy(PrRenderPathtrace* PR_NULLABLE pathtrace) {
    if (pathtrace == nullptr)
        return;
    RenderPathtrace* p = pathtrace;
    for (uint32_t i = 0; i < Pipeline_Count; ++i) {
        prGpuPipelineRelease(p->device, p->pipelines[i]);
        prGpuShaderLibraryDestroy(p->libraries[i]);
    }
    for (uint32_t i = 0; i < EmitterPass_Count; ++i)
        prGpuPipelineRelease(p->device, p->emitterPipelines[i]);
    for (uint32_t i = 0; i < EmitterBuffer_Count; ++i)
        prGpuBufferRelease(p->device, p->emitters.buffers[i]);
    prGpuTextureRelease(p->device, p->white);
    prMemoryFree(pathtrace);
}

PrRenderPathtraceViewDesc prRenderPathtraceViewDescDefault(void) {
    return PrRenderPathtraceViewDesc{.mask = 0xffu, .exposure = 1, .focusDistance = 1, .samples = 1};
}

PrRenderPathtraceDesc prRenderPathtraceDescDefault(void) {
    return PrRenderPathtraceDesc{.maxBounces = 16, .rouletteBounces = 3};
}

void prRenderPathtraceAdd(PrRenderPathtrace* pathtrace, PrGpuGraph* graph, const PrRenderPathtraceDesc* desc,
        PrRenderPathtraceViewResult* PR_NULLABLE out) {
    RenderPathtrace* p = pathtrace;
    PrRender* r = p->render;
    for (uint32_t i = 0; i < desc->viewCount; ++i)
        out[i] = PrRenderPathtraceViewResult{};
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
    PrGpuGraphBuffer sampling{};
    if (environment.sampling.id != 0)
        sampling = prGpuGraphImportBuffer(graph, environment.sampling, PrGpuAccessFlag_ShaderRead);
    PrRenderEnvironmentRecord environmentRecord = prRenderEnvironmentRecordFromFrame(&environment);
    PrGpuPipeline pipeline = p->pipelines[rays->hardware ? Pipeline_Structures : Pipeline_Buffers];
    if (pipeline.id == 0)
        return;
    RenderPathtraceUniforms emitterUniforms{};
    emitterUniforms.rays = rays->record;
    emitterUniforms.materials = prRenderMaterialBuffer(r).id;
    emitterUniforms.tables = prRenderTableTexture(r).id;
    emitterUniforms.time = desc->time;
    if (desc->estimator != PrRenderPathtraceEstimator_Rays)
        addEmitters(p, graph, rays, materials, &emitterUniforms);

    for (uint32_t i = 0; i < desc->viewCount; ++i) {
        const PrRenderPathtraceViewDesc& view = desc->views[i];
        if (view.frame == nullptr || view.frame->extent.x == 0 || view.frame->extent.y == 0)
            continue;
        const PrRenderViewFrame& frame = *view.frame;
        PathtraceKey key{};
        key.environment = environmentRecord;
        key.camera = frame.camera;
        key.revision = prRenderRevision(r);
        key.extent = frame.extent;
        key.mask = view.mask & 0xffu;
        key.lights = desc->lights.id;
        key.time = desc->time;
        key.lensRadius = view.lensRadius;
        key.focusDistance = view.focusDistance;
        key.maxBounces = desc->maxBounces;
        key.rouletteBounces = desc->rouletteBounces;
        key.clamp = desc->clamp;
        key.seed = desc->seed;
        key.estimator = desc->estimator;
        PrRenderViewBuffer held = prRenderViewFrameBuffer(view.frame, graph, kAccumulationName,
            uint64_t(frame.extent.x) * frame.extent.y * kAccumulationBytes,
            PrByteView{reinterpret_cast<const uint8_t*>(&key), sizeof(key)});
        if (held.buffer.id == 0)
            continue;
        // The history's count is the samples of each pixel that the accumulation holds.
        uint32_t before = *held.count;
        uint32_t samples = view.samples;
        if (view.sampleLimit != 0) {
            uint32_t left = before < view.sampleLimit ? view.sampleLimit - before : 0;
            if (samples > left)
                samples = left;
        }
        *held.count = before + samples;

        RenderPathtraceUniforms u{};
        u.camera = prRenderCameraRecordFromCamera(&frame.camera, frame.extent, view.exposure > 0 ? view.exposure : 1);
        u.shadow.map = p->white.id;
        u.shadow.light = kPrRenderNoLight;
        u.environment = environmentRecord;
        u.rays = rays->record;
        u.materials = prRenderMaterialBuffer(r).id;
        u.tables = prRenderTableTexture(r).id;
        u.time = desc->time;
        u.mask = view.mask & 0xffu;
        u.lights = lights.buffer.id;
        u.lightCount = lights.count;
        u.sample = before;
        u.samples = samples;
        u.seed = desc->seed;
        u.maxBounces = desc->maxBounces;
        u.clamp = desc->clamp;
        u.lensRadius = view.lensRadius;
        u.focusDistance = view.focusDistance;
        u.rouletteBounces = desc->rouletteBounces;
        u.estimator = desc->estimator;
        u.width = frame.extent.x;
        u.height = frame.extent.y;
        u.drawCount = emitterUniforms.drawCount;
        u.triangleCount = emitterUniforms.triangleCount;
        u.emitterFirsts = emitterUniforms.emitterFirsts;
        u.emitterPowers = emitterUniforms.emitterPowers;
        u.emitterBlocks = emitterUniforms.emitterBlocks;
        u.emitters = emitterUniforms.emitters;

        PrGpuTextureDesc colorDesc = prGpuTextureDesc2d(kColorFormat, frame.extent,
            PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
        colorDesc.name = "render pathtrace color";
        PrGpuGraphTexture color = prGpuGraphAddTexture(graph, &colorDesc);
        ViewContext* context = static_cast<ViewContext*>(prGpuGraphAlloc(graph, sizeof(ViewContext)));
        *context = ViewContext{
            .pathtrace = p,
            .graph = graph,
            .uniforms = u,
            .pipeline = pipeline,
            .color = color,
            .accumulation = held.buffer,
        };
        // The accumulation is a result of the frame, which the next frame adds to, so the pass runs whether or not the
        // frame reads the view's color.
        PrGpuGraphPass pass = prGpuGraphAddWork(graph, "render pathtrace", recordView, context);
        prRenderRayFrameUse(rays, graph, pass, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, pass, materials, PrGpuAccessFlag_ComputeRead);
        if (lightBuffer.id != 0)
            prGpuGraphUseBuffer(graph, pass, lightBuffer, PrGpuAccessFlag_ComputeRead);
        if (sampling.id != 0)
            prGpuGraphUseBuffer(graph, pass, sampling, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseTexture(graph, pass, color, PrGpuAccessFlag_ComputeWrite);
        prGpuGraphUseBuffer(graph, pass, held.buffer, PrGpuAccessFlag_ComputeWrite);
        out[i] = PrRenderPathtraceViewResult{.color = color, .samples = before + samples};
    }
}

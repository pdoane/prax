// Probe volumes (pr/render_probes.h): the atlases and the probes' states on the device, and a frame's update. Each
// round of updates is three compute passes: the trace of the probes' rays, which calls the shader set's materials, the
// blends into the atlases, and the placing of new probes. After the frame's rounds, a pass measures the volume's
// convergence, which the device's thread reads back.

#include "pr/render_probes.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/float.h"
#include "pr/gpu_ray.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/mutex.h"
#include "pr/render_frame.h"

#include "render/src/kRenderProbeUpdateShaders.h"
#include "render/src/render_probe_uniforms.h"
#include "render_shaders/RenderLibraryProbeShaders.h"

namespace pr_impl {

namespace {

// The format of both atlases: an irradiance and a visibility, and two moments of depth.
constexpr PrGpuFormat kAtlasFormat = PrGpuFormat_Rgba16F;

// The most rays of a probe, which a blend's group holds in its memory.
constexpr uint32_t kMaxRays = 512;

PR_STATIC_ASSERT(offsetof(PrRenderProbeState, residual) == kRenderProbeResidualOffset);

// The trace's pipelines: through the scene in buffers or the device's structures.
enum {
    Trace_Buffers,
    Trace_Structures,
    Trace_Count,
};
typedef uint8_t Trace;

// The measures of a volume's convergence, which outlive the volume while a read is in flight.
struct RenderProbeMeasure {
    Atomic<uint32_t> references;
    PrMutex lock;
    PrRenderProbeConvergence latest;    // guarded by `lock`
    uint32_t generation;                // of the latest, guarded by `lock`
};

// A read of a frame's measure in flight, which the device's thread completes.
struct RenderProbeRead {
    RenderProbeMeasure* measure;
    uint32_t generation;                // the volume's generation when the frame ran
    uint32_t updates;
};

void measureRelease(RenderProbeMeasure* measure) {
    if (measure->references.fetchSub(1) != 1)
        return;
    prMutexReset(&measure->lock);
    prMemoryFree(measure);
}

struct RenderProbeVolume {
    PrRender* render;
    PrGpuDevice* device;
    const PrRenderProbeShaders* passes;
    PrRenderProbeVolumeDesc desc;
    PrRenderProbeOptions options;
    uint32_t probes;
    uint32_t budget;                // the probes of each frame's update
    uint32_t settleBudget;          // the probes of each frame's update while the volume settles
    uint32_t columns;               // of each atlas, in probes
    uint32_t rows;

    PrGpuShaderLibrary* PR_NULLABLE traceLibraries[Trace_Count];
    PrGpuPipeline trace[Trace_Count];
    PrGpuShaderLibrary* PR_NULLABLE updateLibrary;
    PrGpuPipeline blendIrradiance;
    PrGpuPipeline blendDepth;
    PrGpuPipeline place;
    PrGpuPipeline measurePipeline;

    PrGpuTexture irradiance;
    PrGpuTexture depth;
    PrGpuBuffer states;
    PrGpuBuffer rays;               // float4s for the rays of the most probes that a round updates
    PrGpuSampler sampler;

    uint32_t next;                  // the first probe of the next frame's update once settled
    uint32_t updates;

    // The volume settles (PrRenderProbeFlag_Settle), or a measure ended its latest settling. A reset begins a new
    // generation, whose measures alone count.
    bool settling;
    bool settled;
    uint32_t generation;
    uint64_t seenSerial;            // the serial of the latest measure that the frames have acted on
    RenderProbeMeasure* measure;
};

// What a round's passes read while the graph records them.
struct UpdateContext {
    RenderProbeVolume* volume;
    PrGpuGraph* graph;
    RenderProbeUniforms uniforms;
    PrGpuPipeline trace;
    PrGpuGraphTexture measured;     // the texture of the frame's measure, for the measure's passes
    RenderProbeRead read;
};

// Returns the uniforms with the storage handles of the device's resources, which exist only once the graph records.
RenderProbeUniforms recordedUniforms(const UpdateContext& c) {
    const RenderProbeVolume* v = c.volume;
    RenderProbeUniforms u = c.uniforms;
    u.rayBuffer = prGpuBufferStorageHandle(v->device, v->rays);
    u.irradianceStorage = prGpuTextureStorageHandle(v->device, v->irradiance);
    u.depthStorage = prGpuTextureStorageHandle(v->device, v->depth);
    u.statesStorage = prGpuBufferStorageHandle(v->device, v->states);
    return u;
}

// Records the trace: a thread for each ray of each probe of the budget.
void recordTrace(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const UpdateContext& c = *static_cast<const UpdateContext*>(context);
    RenderProbeUniforms u = recordedUniforms(c);
    prGpuCommandsSetPipeline(commands, c.trace);
    prGpuCommandsSetUniforms(commands, &u, sizeof(u));
    PrGpuExtent group = prGpuPipelineGroupSize(c.volume->device, c.trace);
    prGpuCommandsDispatch(commands, PrGpuExtent{(u.rayCount + group.width - 1) / group.width, u.budget, 1});
}

// Records the blends into the two atlases, a group for each probe of the budget.
void recordBlend(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const UpdateContext& c = *static_cast<const UpdateContext*>(context);
    RenderProbeUniforms u = recordedUniforms(c);
    prGpuCommandsSetUniforms(commands, &u, sizeof(u));
    prGpuCommandsSetPipeline(commands, c.volume->blendIrradiance);
    prGpuCommandsDispatch(commands, PrGpuExtent{1, 1, u.budget});
    prGpuCommandsSetPipeline(commands, c.volume->blendDepth);
    prGpuCommandsDispatch(commands, PrGpuExtent{1, 1, u.budget});
}

// Records the placing of the probes, a thread for each probe of the budget.
void recordPlace(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const UpdateContext& c = *static_cast<const UpdateContext*>(context);
    RenderProbeUniforms u = recordedUniforms(c);
    prGpuCommandsSetPipeline(commands, c.volume->place);
    prGpuCommandsSetUniforms(commands, &u, sizeof(u));
    PrGpuExtent group = prGpuPipelineGroupSize(c.volume->device, c.volume->place);
    prGpuCommandsDispatch(commands, PrGpuExtent{(u.budget + group.width - 1) / group.width, 1, 1});
}

// Records the measure of the volume's convergence: one group over every probe.
void recordMeasure(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const UpdateContext& c = *static_cast<const UpdateContext*>(context);
    RenderProbeUniforms u = recordedUniforms(c);
    u.measureStorage = prGpuTextureStorageHandle(c.volume->device, prGpuGraphTexture(c.graph, c.measured));
    prGpuCommandsSetPipeline(commands, c.volume->measurePipeline);
    prGpuCommandsSetUniforms(commands, &u, sizeof(u));
    prGpuCommandsDispatch(commands, PrGpuExtent{1, 1, 1});
}

// Takes the measure from its texel of four floats. Called on the device's thread.
void finishMeasure(void* PR_NULLABLE context, PrPixelView texels) {
    RenderProbeRead* read = static_cast<RenderProbeRead*>(context);
    RenderProbeMeasure* measure = read->measure;
    if (texels.extent.x != 0 && texels.extent.y != 0) {
        float sums[4];
        prMemCopy(sums, texels.data, sizeof(sums));
        PrRenderProbeConvergence c{.updates = read->updates, .awake = uint32_t(sums[2]), .placing = uint32_t(sums[3])};
        if (c.awake != 0) {
            c.residual = sums[0] / sums[2];
            c.spread = sums[1] / sums[2];
        }
        prMutexLock(&measure->lock);
        if (read->generation == measure->generation) {
            c.serial = measure->latest.serial + 1;
            measure->latest = c;
        }
        prMutexUnlock(&measure->lock);
    }
    prMemoryFree(read);
    measureRelease(measure);
}

// Records the read of the frame's measure.
void recordMeasureRead(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const UpdateContext& c = *static_cast<const UpdateContext*>(context);
    PrGpuTexture measured = prGpuGraphTexture(c.graph, c.measured);
    if (measured.id == 0)
        return;
    c.volume->measure->references.fetchAdd(1);
    RenderProbeRead* read = alloc<RenderProbeRead>();
    *read = c.read;
    prGpuCommandsReadTexture(commands, measured, PrGpuAccessFlag_ShaderRead, finishMeasure, read);
}

// Makes a compute pipeline from a library, or leaves it none if the device runs no such library.
PrStatus makePipeline(PrGpuDevice* device, PrByteView bytes, PrStringView entry, PrStringView name,
        PrGpuShaderLibrary* PR_NULLABLE* PR_NONNULL library, PrGpuPipeline* pipeline) {
    PrStatus status = prGpuShaderLibraryCreate(device, bytes.data, bytes.size, library);
    if (status == PrStatus_Ok)
        status = prGpuPipelineCreateCompute(device, *library, entry, name, pipeline);
    return status;
}

// Returns a number from 0 to 1 that a counter and a stream decide, by a 32-bit integer hash (Wellons's lowbias32).
float hashUnit(uint32_t counter, uint32_t stream) {
    uint32_t x = counter * 0x9e3779b9u + stream * 0x85ebca6bu;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x >> 8) * (1.0f / 16777216.0f);
}

// Writes the rows of a rotation drawn uniformly at random for update `update`, from a unit quaternion of three uniform
// numbers (Shoemake, "Uniform Random Rotations", Graphics Gems III, 1992).
void randomTurn(uint32_t update, PrRenderVec4 rows[3]) {
    float u1 = hashUnit(update, 1);
    float u2 = hashUnit(update, 2) * 2 * kPrF32Pi;
    float u3 = hashUnit(update, 3) * 2 * kPrF32Pi;
    float a = prF32Sqrt(1 - u1);
    float b = prF32Sqrt(u1);
    float x = a * prF32Sin(u2);
    float y = a * prF32Cos(u2);
    float z = b * prF32Sin(u3);
    float w = b * prF32Cos(u3);
    rows[0] = PrRenderVec4{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 0};
    rows[1] = PrRenderVec4{2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 0};
    rows[2] = PrRenderVec4{2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), 0};
}

// Returns the most probes that a round of updates traces.
uint32_t roundProbes(const RenderProbeVolume* v) {
    if ((v->options.flags & PrRenderProbeFlag_Settle) == 0)
        return v->budget;
    return min(max(v->budget, v->settleBudget), v->probes);
}

// Writes zero into every probe's state and every texel of the atlases.
void clearVolume(RenderProbeVolume* v) {
    size_t stateBytes = size_t(v->probes) * kPrRenderProbeStateBytes;
    void* zeros = prMemoryAlloc(stateBytes);
    prMemZero(zeros, stateBytes);
    prGpuBufferUpload(v->device, v->states, 0, zeros, stateBytes);
    prMemoryFree(zeros);
    const PrGpuTexture textures[2] = {v->irradiance, v->depth};
    const uint32_t texels[2] = {kPrRenderProbeIrradianceTexels, kPrRenderProbeDepthTexels};
    for (uint32_t i = 0; i < 2; ++i) {
        PrUVec2 extent{v->columns * (texels[i] + 2), v->rows * (texels[i] + 2)};
        uint32_t rowBytes = extent.x * 8;
        size_t bytes = size_t(rowBytes) * extent.y;
        void* clear = prMemoryAlloc(bytes);
        prMemZero(clear, bytes);
        PrGpuTextureRegion region = prGpuTextureRegion2d(PrUVec2{0, 0}, extent);
        prGpuTextureUpload(v->device, textures[i], &region, clear, rowBytes, 0);
        prMemoryFree(clear);
    }
    v->next = 0;
    v->updates = 0;
    v->settling = (v->options.flags & PrRenderProbeFlag_Settle) != 0;
    v->settled = false;
    ++v->generation;
    v->seenSerial = 0;
    prMutexLock(&v->measure->lock);
    v->measure->generation = v->generation;
    v->measure->latest = PrRenderProbeConvergence{};
    prMutexUnlock(&v->measure->lock);
}

// Returns true if a measure finds the volume converged by the bound of its options.
bool measuresConverged(const RenderProbeVolume* v, const PrRenderProbeConvergence& c) {
    return c.serial != 0 && c.placing == 0 && prF32Abs(c.residual) < v->options.converged;
}

// Returns the latest measure of the volume's convergence. A volume that settles has converged once a measure ended its
// settling, until a measure finds its residual past the bound that settles it again.
PrRenderProbeConvergence latestMeasure(const RenderProbeVolume* v) {
    prMutexLock(&v->measure->lock);
    PrRenderProbeConvergence c = v->measure->latest;
    prMutexUnlock(&v->measure->lock);
    c.settling = v->settling;
    if ((v->options.flags & PrRenderProbeFlag_Settle) == 0)
        c.converged = measuresConverged(v, c);
    else
        c.converged = v->settled && c.placing == 0 && prF32Abs(c.residual) <= v->options.unsettled;
    return c;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderProbeVolume : RenderProbeVolume {};

PrRenderProbeVolumeDesc prRenderProbeVolumeDescFromBox(PrBox3 box, float spacing, uint32_t maxProbes) {
    PR_ASSERT(spacing > 0 && maxProbes >= 8);
    PrVec3 size{max(box.max.x - box.min.x, 0.0f), max(box.max.y - box.min.y, 0.0f), max(box.max.z - box.min.z, 0.0f)};
    const float sizes[3] = {size.x, size.y, size.z};
    PrRenderProbeVolumeDesc desc{};
    for (;;) {
        // The grid is centered on the box. floor(cells) + 4 probes along an axis put each face of the box between one
        // and one and a half cells inside the outer plane, past the second plane, and halfway between two planes where
        // the box holds a whole number of cells.
        uint64_t total = 1;
        for (uint32_t axis = 0; axis < 3; ++axis) {
            desc.counts[axis] = uint32_t(prF32Floor(sizes[axis] / spacing)) + 4;
            total *= desc.counts[axis];
        }
        if (total <= maxProbes)
            break;
        spacing *= 1.1f;
    }
    desc.spacing = PrVec3{spacing, spacing, spacing};
    // The grid is centered on the box.
    PrVec3 center{(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f, (box.min.z + box.max.z) * 0.5f};
    desc.origin = PrVec3{
        center.x - float(desc.counts[0] - 1) * spacing * 0.5f,
        center.y - float(desc.counts[1] - 1) * spacing * 0.5f,
        center.z - float(desc.counts[2] - 1) * spacing * 0.5f,
    };
    return desc;
}

PrRenderProbeOptions prRenderProbeOptionsDefault(void) {
    return PrRenderProbeOptions{
        .rays = 128,
        .flags = PrRenderProbeFlag_All,
        .hysteresis = 0.97f,
        .settleHysteresis = 0.5f,
        .converged = 0.005f,
        .unsettled = 0.05f,
        .bias = 0.3f,
        .sharpness = 50,
        .backfaceRatio = 0.25f,
        .mask = 0xffu,
    };
}

PrStatus prRenderProbeVolumeCreate(PrRender* render, const PrRenderProbeShaders* PR_NULLABLE shaders,
        const PrRenderProbeVolumeDesc* desc, const PrRenderProbeOptions* PR_NULLABLE options,
        PrRenderProbeVolume* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrRenderProbeShaders* passes = shaders != nullptr ? shaders : renderLibraryProbeShaders();
    PR_ASSERT(passes->set == prRenderShaderSet(render));
    PR_ASSERT(desc->counts[0] >= 2 && desc->counts[1] >= 2 && desc->counts[2] >= 2);
    PR_ASSERT(desc->spacing.x > 0 && desc->spacing.y > 0 && desc->spacing.z > 0);
    PrGpuDevice* device = prRenderDevice(render);
    PrGpuDeviceInfo info = prGpuDeviceInfo(device);
    if ((info.features & PrGpuFeatureFlag_Bindless) == 0)
        return PrStatus_NotSupported;
    PrRenderProbeOptions o = options != nullptr ? *options : prRenderProbeOptionsDefault();
    PR_ASSERT(o.rays >= 1 && o.rays <= kMaxRays);
    uint32_t probes = desc->counts[0] * desc->counts[1] * desc->counts[2];
    uint32_t columns = desc->counts[0] * desc->counts[1];
    uint32_t rows = desc->counts[2];
    if (columns * (kPrRenderProbeDepthTexels + 2) > info.maxTextureSize ||
            rows * (kPrRenderProbeDepthTexels + 2) > info.maxTextureSize)
        return PrStatus_Limit;

    PrRenderProbeVolume* v = allocZeroed<PrRenderProbeVolume>();
    v->render = render;
    v->device = device;
    v->passes = passes;
    v->desc = *desc;
    v->options = o;
    v->probes = probes;
    v->budget = o.budget == 0 || o.budget > probes ? probes : o.budget;
    v->settleBudget = o.settleBudget == 0 ? probes : o.settleBudget;
    v->columns = columns;
    v->rows = rows;
    v->measure = allocZeroed<RenderProbeMeasure>();
    v->measure->references.store(1);
    prMutexInit(&v->measure->lock);

    PrStatus status = makePipeline(device, passes->traceHandles, "probeTrace", "render probe trace",
        &v->traceLibraries[Trace_Buffers], &v->trace[Trace_Buffers]);
    if (status == PrStatus_Ok && (info.features & PrGpuFeatureFlag_RayQuery) != 0) {
        makePipeline(device, passes->traceRays, "probeTrace", "render probe trace",
            &v->traceLibraries[Trace_Structures], &v->trace[Trace_Structures]);
    }
    if (status == PrStatus_Ok) {
        PrByteView update{kRenderProbeUpdateShaders, sizeof(kRenderProbeUpdateShaders)};
        status = prGpuShaderLibraryCreate(device, update.data, update.size, &v->updateLibrary);
    }
    if (status == PrStatus_Ok)
        status = prGpuPipelineCreateCompute(device, v->updateLibrary, "probeBlendIrradiance",
            "render probe blend irradiance", &v->blendIrradiance);
    if (status == PrStatus_Ok)
        status = prGpuPipelineCreateCompute(device, v->updateLibrary, "probeBlendDepth", "render probe blend depth",
            &v->blendDepth);
    if (status == PrStatus_Ok)
        status = prGpuPipelineCreateCompute(device, v->updateLibrary, "probePlace", "render probe place", &v->place);
    if (status == PrStatus_Ok)
        status = prGpuPipelineCreateCompute(device, v->updateLibrary, "probeMeasure", "render probe measure",
            &v->measurePipeline);

    const uint32_t texels[2] = {kPrRenderProbeIrradianceTexels, kPrRenderProbeDepthTexels};
    PrGpuTexture* textures[2] = {&v->irradiance, &v->depth};
    const char* names[2] = {"render probe irradiance", "render probe depth"};
    for (uint32_t i = 0; i < 2 && status == PrStatus_Ok; ++i) {
        PrGpuTextureDesc atlas = prGpuTextureDesc2d(kAtlasFormat, PrUVec2{columns * (texels[i] + 2), rows * (texels[i] + 2)},
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_Storage);
        atlas.name = names[i];
        status = prGpuTextureCreate(device, &atlas, textures[i]);
    }
    if (status == PrStatus_Ok) {
        PrGpuBufferDesc states{
            .size = uint64_t(probes) * kPrRenderProbeStateBytes,
            .usage = PrGpuBufferUsageFlag_Storage,
            .name = "render probe states",
        };
        status = prGpuBufferCreate(device, &states, &v->states);
    }
    if (status == PrStatus_Ok) {
        PrGpuBufferDesc rays{
            .size = uint64_t(roundProbes(v)) * o.rays * 16,
            .usage = PrGpuBufferUsageFlag_Storage,
            .name = "render probe rays",
        };
        status = prGpuBufferCreate(device, &rays, &v->rays);
    }
    if (status == PrStatus_Ok) {
        PrGpuSamplerDesc sampler = prGpuSamplerDescDefault(PrGpuFilter_Linear, PrGpuAddress_Clamp);
        status = prGpuSamplerIntern(device, &sampler, &v->sampler);
    }
    if (status != PrStatus_Ok) {
        prRenderProbeVolumeDestroy(v);
        return status;
    }
    clearVolume(v);
    *out = v;
    return PrStatus_Ok;
}

void prRenderProbeVolumeDestroy(PrRenderProbeVolume* PR_NULLABLE volume) {
    if (volume == nullptr)
        return;
    RenderProbeVolume* v = volume;
    for (uint32_t i = 0; i < Trace_Count; ++i) {
        prGpuPipelineRelease(v->device, v->trace[i]);
        prGpuShaderLibraryDestroy(v->traceLibraries[i]);
    }
    prGpuPipelineRelease(v->device, v->blendIrradiance);
    prGpuPipelineRelease(v->device, v->blendDepth);
    prGpuPipelineRelease(v->device, v->place);
    prGpuPipelineRelease(v->device, v->measurePipeline);
    prGpuShaderLibraryDestroy(v->updateLibrary);
    prGpuTextureRelease(v->device, v->irradiance);
    prGpuTextureRelease(v->device, v->depth);
    prGpuBufferRelease(v->device, v->states);
    prGpuBufferRelease(v->device, v->rays);
    measureRelease(v->measure);
    prMemoryFree(volume);
}

void prRenderProbeVolumeReset(PrRenderProbeVolume* volume) {
    clearVolume(volume);
}

void prRenderProbeVolumeSettle(PrRenderProbeVolume* volume) {
    RenderProbeVolume* v = volume;
    if ((v->options.flags & PrRenderProbeFlag_Settle) == 0)
        return;
    v->settling = true;
    v->settled = false;
    // A measure taken before the call does not end the settling.
    v->seenSerial = latestMeasure(v).serial;
}

PrRenderProbeFrameDesc prRenderProbeFrameDescDefault(void) {
    return PrRenderProbeFrameDesc{.exposure = 1};
}

const PrRenderProbeFrame* prRenderProbeVolumeFrame(PrRenderProbeVolume* volume, PrGpuGraph* graph,
        const PrRenderProbeFrameDesc* desc) {
    RenderProbeVolume* v = volume;
    PrRender* r = v->render;
    const PrRenderProbeVolumeDesc& d = v->desc;
    PrRenderProbeFrame* frame = static_cast<PrRenderProbeFrame*>(prGpuGraphAlloc(graph, sizeof(PrRenderProbeFrame)));
    *frame = PrRenderProbeFrame{};
    PrRenderProbeRecord& record = frame->record;
    record.origin = PrRenderVec4{d.origin.x, d.origin.y, d.origin.z, 0};
    record.spacing = PrRenderVec4{d.spacing.x, d.spacing.y, d.spacing.z, 0};
    float smallest = min(min(d.spacing.x, d.spacing.y), d.spacing.z);
    record.bias = 0.75f * smallest * v->options.bias;
    record.flags = v->options.readFlags;
    record.columns = v->columns;
    record.countX = d.counts[0];
    record.countY = d.counts[1];
    record.countZ = d.counts[2];
    record.states = v->states.id;
    record.irradiance = v->irradiance.id;
    record.depth = v->depth.id;
    record.sampler = v->sampler.id;
    record.rows = v->rows;
    frame->irradiance = prGpuGraphImportTexture(graph, v->irradiance, PrGpuAccessFlag_ShaderRead);
    frame->depth = prGpuGraphImportTexture(graph, v->depth, PrGpuAccessFlag_ShaderRead);
    frame->states = prGpuGraphImportBuffer(graph, v->states, PrGpuAccessFlag_ShaderRead);

    const PrRenderRayFrame* rays = desc->rays;
    PrGpuPipeline trace =
        rays == nullptr ? PrGpuPipeline{} : v->trace[rays->hardware ? Trace_Structures : Trace_Buffers];
    if (trace.id == 0)
        return frame;

    PrRenderFrameEnvironment environment = desc->environment;
    if (environment.cube.id == 0)
        environment = prRenderFrameEnvironmentBlack(r);
    PrRenderFrameLights lights = prRenderSceneFrameLights(r, desc->lights);

    // The latest measure that the frames have not acted on ends the settling, or begins it again.
    PrRenderProbeConvergence measured = latestMeasure(v);
    if ((v->options.flags & PrRenderProbeFlag_Settle) != 0 && measured.serial > v->seenSerial) {
        v->seenSerial = measured.serial;
        if (v->settling && measuresConverged(v, measured)) {
            v->settling = false;
            v->settled = true;
        } else if (!v->settling && measured.placing == 0 && prF32Abs(measured.residual) > v->options.unsettled) {
            v->settling = true;
            v->settled = false;
        }
    }

    RenderProbeUniforms u{};
    u.volume = record;
    PrCamera camera{.view = prMatrix4Identity(), .projection = prMatrix4Identity()};
    u.camera = prRenderCameraRecordFromCamera(&camera, PrUVec2{1, 1}, desc->exposure > 0 ? desc->exposure : 1);
    u.shadow.light = kPrRenderNoLight;
    u.environment = prRenderEnvironmentRecordFromFrame(&environment);
    u.behind = PrRenderBehindRecord{.lastLevel = -1};
    u.clusters.lights = lights.buffer.id;
    u.clusters.lightCount = lights.count;
    u.rays = rays->record;
    u.materials = prRenderMaterialBuffer(r).id;
    u.tables = prRenderTableTexture(r).id;
    u.time = desc->time;
    u.mask = v->options.mask & 0xffu;
    u.rayCount = v->options.rays;
    u.sharpness = v->options.sharpness;
    // A point that a probe lights lies within the diagonal of a cell, so a depth beyond twice the diagonal is as good
    // as none.
    u.maxDistance = 2 * prF32Sqrt(d.spacing.x * d.spacing.x + d.spacing.y * d.spacing.y + d.spacing.z * d.spacing.z);
    u.backfaceRatio = v->options.backfaceRatio;
    float largest = max(max(d.spacing.x, d.spacing.y), d.spacing.z);
    u.nearDistance = prF32Sqrt(3.0f) * largest;
    if ((v->options.flags & PrRenderProbeFlag_Relocate) != 0)
        u.options |= kRenderProbeRelocate;
    if ((v->options.flags & PrRenderProbeFlag_Classify) != 0)
        u.options |= kRenderProbeClassify;
    if ((v->options.flags & PrRenderProbeFlag_FastConvergence) != 0)
        u.options |= kRenderProbeFastConvergence;

    PrGpuGraphBuffer rayBuffer = prGpuGraphImportBuffer(graph, v->rays, PrGpuAccessFlag_ShaderRead);
    PrGpuGraphBuffer materials = prGpuGraphImportBuffer(graph, prRenderMaterialBuffer(r), PrGpuAccessFlag_ShaderRead);
    PrGpuGraphBuffer lightBuffer{};
    if (lights.buffer.id != 0)
        lightBuffer = prGpuGraphImportBuffer(graph, lights.buffer, PrGpuAccessFlag_ShaderRead);

    // The frame updates its budget of probes in rounds, each of which updates a probe once at most, from where the
    // round before stopped.
    uint32_t remaining = v->settling ? v->settleBudget : v->budget;
    UpdateContext* context = nullptr;
    while (remaining != 0) {
        u.first = v->next;
        u.budget = min(remaining, v->probes);
        u.hysteresis = v->settling ? v->options.settleHysteresis : v->options.hysteresis;
        u.update = v->updates;
        randomTurn(v->updates, u.turn);
        v->next = (v->next + u.budget) % v->probes;
        remaining -= u.budget;
        ++v->updates;

        context = static_cast<UpdateContext*>(prGpuGraphAlloc(graph, sizeof(UpdateContext)));
        *context = UpdateContext{.volume = v, .graph = graph, .uniforms = u, .trace = trace};
        PrGpuGraphPass tracePass = prGpuGraphAddWork(graph, "render probe trace", recordTrace, context);
        prRenderRayFrameUse(rays, graph, tracePass, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, tracePass, materials, PrGpuAccessFlag_ComputeRead);
        if (lightBuffer.id != 0)
            prGpuGraphUseBuffer(graph, tracePass, lightBuffer, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseTexture(graph, tracePass, frame->irradiance, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseTexture(graph, tracePass, frame->depth, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, tracePass, frame->states, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, tracePass, rayBuffer, PrGpuAccessFlag_ComputeWrite);

        PrGpuGraphPass blendPass = prGpuGraphAddWork(graph, "render probe blend", recordBlend, context);
        prGpuGraphUseBuffer(graph, blendPass, rayBuffer, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, blendPass, frame->states, PrGpuAccessFlag_ComputeWrite);
        prGpuGraphUseTexture(graph, blendPass, frame->irradiance, PrGpuAccessFlag_ComputeWrite);
        prGpuGraphUseTexture(graph, blendPass, frame->depth, PrGpuAccessFlag_ComputeWrite);

        PrGpuGraphPass placePass = prGpuGraphAddWork(graph, "render probe place", recordPlace, context);
        prGpuGraphUseBuffer(graph, placePass, rayBuffer, PrGpuAccessFlag_ComputeRead);
        prGpuGraphUseBuffer(graph, placePass, frame->states, PrGpuAccessFlag_ComputeWrite);
    }

    // The measure of the frame, after its last round, is read back into the volume's measures.
    PrGpuTextureDesc measureDesc = prGpuTextureDesc2d(PrGpuFormat_Rgba32F, PrUVec2{1, 1},
        PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
    measureDesc.name = "render probe measure";
    context->measured = prGpuGraphAddTexture(graph, &measureDesc);
    context->read = RenderProbeRead{.measure = v->measure, .generation = v->generation, .updates = v->updates};
    PrGpuGraphPass measurePass = prGpuGraphAddWork(graph, "render probe measure", recordMeasure, context);
    prGpuGraphUseBuffer(graph, measurePass, frame->states, PrGpuAccessFlag_ComputeRead);
    prGpuGraphUseTexture(graph, measurePass, context->measured, PrGpuAccessFlag_ComputeWrite);
    PrGpuGraphPass readPass = prGpuGraphAddWork(graph, "render probe measure read", recordMeasureRead, context);
    prGpuGraphUseTexture(graph, readPass, context->measured, PrGpuAccessFlag_ShaderRead);

    prGpuGraphLeaveTexture(graph, frame->irradiance, PrGpuAccessFlag_ShaderRead);
    prGpuGraphLeaveTexture(graph, frame->depth, PrGpuAccessFlag_ShaderRead);
    prGpuGraphLeaveBuffer(graph, frame->states, PrGpuAccessFlag_ShaderRead);
    return frame;
}

void prRenderProbeFrameUse(const PrRenderProbeFrame* frame, PrGpuGraph* graph, PrGpuGraphPass pass,
        PrGpuAccessFlags accesses) {
    prGpuGraphUseTexture(graph, pass, frame->irradiance, accesses);
    prGpuGraphUseTexture(graph, pass, frame->depth, accesses);
    prGpuGraphUseBuffer(graph, pass, frame->states, accesses);
}

PrRenderProbeVolumeInfo prRenderProbeVolumeInfo(const PrRenderProbeVolume* volume) {
    const RenderProbeVolume* v = volume;
    uint64_t irradianceTexels = uint64_t(v->columns * (kPrRenderProbeIrradianceTexels + 2)) * v->rows *
        (kPrRenderProbeIrradianceTexels + 2);
    uint64_t depthTexels = uint64_t(v->columns * (kPrRenderProbeDepthTexels + 2)) * v->rows * (kPrRenderProbeDepthTexels + 2);
    return PrRenderProbeVolumeInfo{
        .desc = v->desc,
        .probes = v->probes,
        .budget = v->budget,
        .updates = v->updates,
        .bytes = (irradianceTexels + depthTexels) * 8 + uint64_t(v->probes) * kPrRenderProbeStateBytes +
            uint64_t(roundProbes(v)) * v->options.rays * 16,
        .irradiance = v->irradiance,
        .depth = v->depth,
        .states = v->states,
    };
}

PrRenderProbeConvergence prRenderProbeVolumeConvergence(const PrRenderProbeVolume* volume) {
    return latestMeasure(volume);
}

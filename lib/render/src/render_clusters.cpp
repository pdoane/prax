// The clusters of a view's lights (prRenderClustersAdd): their record, the work that bins the light set into them on
// the device, and the cluster of a point on the CPU, as the shaders find it.

#include "pr/render_clusters.h"

#include "pr/float.h"

#include "render/src/render.h"
#include "render/src/render_light_cluster.h"

namespace pr_impl {

namespace {

// What the clustering reads while the graph records it.
struct LightCluster {
    const Render* render;
    PrGpuGraph* graph;
    PrRenderClusters clusters;
    RenderLightClusterUniforms uniforms;
};

void recordCluster(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const LightCluster& c = *static_cast<const LightCluster*>(context);
    const Render* r = c.render;
    RenderLightClusterUniforms uniforms = c.uniforms;
    uniforms.clusters = prRenderClustersRecord(&c.clusters, c.graph);
    PrGpuBuffer cells = prGpuGraphBuffer(c.graph, c.clusters.cells);
    PrGpuBuffer lights = prGpuGraphBuffer(c.graph, c.clusters.lights);
    if (r->bindless)
        uniforms.cellsWrite = prGpuBufferStorageHandle(r->device, cells);
    prGpuCommandsSetPipeline(commands, r->lightCluster);
    prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
    if (!r->bindless) {
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_LIGHTS, lights, 0);
        prGpuCommandsSetRwBuffer(commands, RENDER_LIGHT_CLUSTER_SLOT_CLUSTERS, cells, 0);
    }
    uint32_t total = uniforms.clusters.tilesX * uniforms.clusters.tilesY * uniforms.clusters.slices;
    uint32_t groupSize = prGpuPipelineGroupSize(r->device, r->lightCluster).width;
    prGpuCommandsDispatch(commands, PrGpuExtent{(total + groupSize - 1) / groupSize, 1, 1});
    if (!r->bindless) {
        prGpuCommandsSetBuffer(commands, PR_RENDER_SLOT_LIGHTS, PrGpuBuffer{}, 0);
        prGpuCommandsSetRwBuffer(commands, RENDER_LIGHT_CLUSTER_SLOT_CLUSTERS, PrGpuBuffer{}, 0);
    }
}

PrRenderVec4 rowOf(const PrMatrix4& matrix, uint32_t row, float sign) {
    const float* m = matrix.m[row];
    return PrRenderVec4{sign * m[0], sign * m[1], sign * m[2], sign * m[3]};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrRenderClusterOptions prRenderClusterOptionsDefault(void) {
    return PrRenderClusterOptions{.tiles = {16, 9}, .slices = 24, .capacity = 256, .nearDepth = 0.1f, .farDepth = 1000};
}

PrRenderClusters prRenderClustersAdd(PrRender* render, PrGpuGraph* graph, const PrRenderFrameLights* lights,
        const PrCamera* camera, const PrRenderClusterOptions* PR_NULLABLE options) {
    const Render* r = render;
    PrRenderClusterOptions o = options != nullptr ? *options : prRenderClusterOptionsDefault();
    PrRenderClusters clusters{};
    clusters.record.lightCount = lights->count;
    if (lights->buffer.id != 0)
        clusters.lights = prGpuGraphImportBuffer(graph, lights->buffer, PrGpuAccessFlag_ShaderRead);
    if (lights->buffer.id == 0)
        return clusters;
    PR_ASSERT(o.tiles.x > 0 && o.tiles.y > 0 && o.slices > 0 && o.capacity > 0);
    PR_ASSERT(o.nearDepth > 0 && o.farDepth > o.nearDepth);
    PrRenderClusterRecord& record = clusters.record;
    PrMatrix4 viewProjection = prMatrix4Concat(&camera->view, &camera->projection);
    for (uint32_t row = 0; row < 4; ++row)
        record.viewProjection[row] = rowOf(viewProjection, row, 1);
    // The viewer looks along its space's negative z axis, so a point's depth is its negated z.
    record.depth = rowOf(camera->view, 2, -1);
    record.tilesX = o.tiles.x;
    record.tilesY = o.tiles.y;
    record.slices = o.slices;
    record.capacity = o.capacity;
    float span = prF32Log2(o.farDepth / o.nearDepth);
    record.sliceScale = float(o.slices) / span;
    record.sliceBias = -float(o.slices) * prF32Log2(o.nearDepth) / span;
    uint32_t total = o.tiles.x * o.tiles.y * o.slices;
    PrGpuBufferDesc cells{
        .size = uint64_t(total) * (1 + o.capacity) * sizeof(uint32_t),
        .usage = PrGpuBufferUsageFlag_Storage,
        .memory = PrGpuMemory_Device,
        .name = "render light clusters",
    };
    clusters.cells = prGpuGraphAddBuffer(graph, &cells);

    LightCluster* cluster = static_cast<LightCluster*>(prGpuGraphAlloc(graph, sizeof(LightCluster)));
    *cluster = LightCluster{.render = r, .graph = graph, .clusters = clusters};
    RenderLightClusterUniforms& u = cluster->uniforms;
    for (uint32_t row = 0; row < 3; ++row)
        u.worldToView[row] = rowOf(camera->view, row, 1);
    PrMatrix4 clipToView{};
    prMatrix4Invert(&camera->projection, &clipToView);
    for (uint32_t row = 0; row < 4; ++row)
        u.clipToView[row] = rowOf(clipToView, row, 1);
    u.nearDepth = o.nearDepth;
    u.farDepth = o.farDepth;
    u.cutoff = o.cutoff;
    PrGpuGraphPass pass = prGpuGraphAddWork(graph, "render light clusters", recordCluster, cluster);
    prGpuGraphUseBuffer(graph, pass, clusters.lights, PrGpuAccessFlag_ComputeRead);
    prGpuGraphUseBuffer(graph, pass, clusters.cells, PrGpuAccessFlag_ComputeWrite);
    return clusters;
}

PrRenderClusterRecord prRenderClustersRecord(const PrRenderClusters* clusters, PrGpuGraph* graph) {
    PrRenderClusterRecord record = clusters->record;
    if (clusters->cells.id != 0)
        record.cells = prGpuGraphBuffer(graph, clusters->cells).id;
    if (clusters->lights.id != 0)
        record.lights = prGpuGraphBuffer(graph, clusters->lights).id;
    return record;
}

uint32_t prRenderClusterIndex(const PrRenderClusterRecord* record, PrVec3 point) {
    const PrRenderClusterRecord& c = *record;
    float clip[4];
    for (uint32_t row = 0; row < 4; ++row) {
        const PrRenderVec4& m = c.viewProjection[row];
        clip[row] = m.x * point.x + m.y * point.y + m.z * point.z + m.w;
    }
    float tileX = prF32Clamp(prF32Floor((clip[0] / clip[3] * 0.5f + 0.5f) * float(c.tilesX)), 0, float(c.tilesX - 1));
    float tileY = prF32Clamp(prF32Floor((clip[1] / clip[3] * 0.5f + 0.5f) * float(c.tilesY)), 0, float(c.tilesY - 1));
    float depth = prF32Max(c.depth.x * point.x + c.depth.y * point.y + c.depth.z * point.z + c.depth.w, 1e-6f);
    float slice = prF32Clamp(prF32Floor(prF32Log2(depth) * c.sliceScale + c.sliceBias), 0, float(c.slices - 1));
    return (uint32_t(slice) * c.tilesY + uint32_t(tileY)) * c.tilesX + uint32_t(tileX);
}

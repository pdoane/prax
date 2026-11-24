// The pipelines of a renderer's own draws: what each kind's states are, and the table that holds the ones made.

#include "render/src/render_pipeline.h"

namespace pr_impl {

namespace {

PrGpuGraphicsPipelineDesc describePipeline(const Render* r, const RenderPipelineKey& key) {
    switch (key.kind) {
        case RenderPipelineKind_Meter: {
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(r->libraries[RenderLibrary_Meter]);
            desc.vertex = "meterVertex";
            desc.fragment = "meterPixel";
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kRenderColorFormat;
            desc.name = "render meter";
            return desc;
        }
        default: {
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(r->libraries[RenderLibrary_Display]);
            desc.vertex = "displayVertex";
            desc.fragment = "displayPixel";
            desc.formats.colorCount = 1;
            desc.formats.color[0] = key.format;
            desc.name = "render display";
            return desc;
        }
    }
}

} // namespace

PrGpuPipeline renderPipelineFor(Render* render, const RenderPipelineKey& key) {
    Render* r = render;
    // The renderer has few pipelines of its own, so one is made under the lock.
    prMutexLock(&r->pipelineLock);
    PrGpuPipeline pipeline{};
    bool found = false;
    for (uint32_t i = 0; i < r->pipelines.count && !found; ++i) {
        const RenderPipelineKey& made = r->pipelines.data[i].key;
        found = made.kind == key.kind && made.format == key.format;
        if (found)
            pipeline = r->pipelines.data[i].pipeline;
    }
    if (!found) {
        PrGpuGraphicsPipelineDesc desc = describePipeline(r, key);
        prGpuPipelineCreateGraphics(r->device, &desc, &pipeline);
        r->pipelines.push(RenderPipeline{.key = key, .pipeline = pipeline});
    }
    prMutexUnlock(&r->pipelineLock);
    return pipeline;
}

void renderPipelinesReset(Render* render) {
    for (uint32_t i = 0; i < render->pipelines.count; ++i)
        prGpuPipelineRelease(render->device, render->pipelines.data[i].pipeline);
    render->pipelines.reset();
}

} // namespace pr_impl

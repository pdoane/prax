// The shadow map of a directional light: its bounds in the light's space, and the view that covers them.

#include "pr/render_shadow.h"

#include "pr/float.h"
#include "pr/render_content.h"
#include "pr/render_frame.h"

#include "render/src/render.h"
#include "render/src/render_ray_shadows.h"
#include "render/src/render_shadow_ranges.h"

namespace pr_impl {

namespace {

// The steps that the half width of a shadow map's view takes between one power of two and the next.
constexpr float kShadowWidthSteps = 32;

// The threads of a group of the ranges' dispatch along each axis (render_shadow_ranges.slang).
constexpr uint32_t kRangesGroup = 8;

// The width in blocks of a level of the ranges of a map of `size` texels a side (pr/render_shadow_ranges.slang).
uint32_t rangeWidth(uint32_t size, uint32_t level) {
    return (size + (1u << level) - 1) >> level;
}

// What the ranges' work reads while the graph records it.
struct ShadowRanges {
    Render* render;
    PrGpuGraph* graph;
    PrGpuGraphTexture map;
    PrGpuGraphBuffer ranges;
    uint32_t size;
    uint32_t levels;
};

// Fills the levels of the ranges in turn, each from the one before.
void recordRanges(void* PR_NULLABLE context, PrGpuCommands* commands) {
    const ShadowRanges& c = *static_cast<const ShadowRanges*>(context);
    Render* r = c.render;
    PrGpuPipeline pipeline = renderShadowPipeline(r, RenderShadowPipeline_Ranges);
    PrGpuBuffer ranges = prGpuGraphBuffer(c.graph, c.ranges);
    RenderShadowRangesUniforms uniforms{
        .map = prGpuGraphTexture(c.graph, c.map).id,
        .ranges = ranges.id,
        .rangesWrite = prGpuBufferStorageHandle(r->device, ranges),
        .size = c.size,
    };
    prGpuCommandsSetPipeline(commands, pipeline);
    for (uint32_t level = kPrRenderShadowRangeFirstLevel; level <= c.levels; ++level) {
        if (level > kPrRenderShadowRangeFirstLevel)
            prGpuCommandsBufferBarrier(commands, ranges, PrGpuAccessFlag_ComputeWrite, PrGpuAccessFlag_ComputeRead);
        uniforms.level = level;
        prGpuCommandsSetUniforms(commands, &uniforms, sizeof(uniforms));
        uint32_t groups = (rangeWidth(c.size, level) + kRangesGroup - 1) / kRangesGroup;
        prGpuCommandsDispatch(commands, PrGpuExtent{groups, groups, 1});
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prRenderShadowBoundsAddSphere(PrRenderShadowBounds* bounds, const PrMatrix4* toLight, PrVec3 center, float radius) {
    const float (*m)[4] = toLight->m;
    PrVec3 at{
        m[0][0] * center.x + m[0][1] * center.y + m[0][2] * center.z + m[0][3],
        m[1][0] * center.x + m[1][1] * center.y + m[1][2] * center.z + m[1][3],
        -(m[2][0] * center.x + m[2][1] * center.y + m[2][2] * center.z + m[2][3]),
    };
    PrVec3 low = at - PrVec3{radius, radius, radius};
    PrVec3 high = at + PrVec3{radius, radius, radius};
    if (!bounds->any) {
        bounds->low = low;
        bounds->high = high;
        bounds->any = true;
    }
    bounds->low = {prF32Min(bounds->low.x, low.x), prF32Min(bounds->low.y, low.y), prF32Min(bounds->low.z, low.z)};
    bounds->high = {
        prF32Max(bounds->high.x, high.x), prF32Max(bounds->high.y, high.y),
        prF32Max(bounds->high.z, high.z),
    };
}

PrRenderShadowRecord prRenderShadowFit(const PrRenderLightDesc* light,
        PrRenderContentFrame* PR_NONNULL const* PR_NULLABLE contents,
        uint32_t contentCount, uint32_t mapSize, PrMatrix4* worldToLight) {
    // The direction as the light's record holds it (prRenderLightRecordFromDesc).
    PrRenderVec4 direction = prRenderLightRecordFromDesc(light).direction;
    PrVec3 shines{direction.x, direction.y, direction.z};
    PrMatrix4 lightView = prMatrix4LookAt(PrVec3{-shines.x, -shines.y, -shines.z}, PrVec3{});
    PrRenderShadowBounds box{};
    if (light->shadowBounds.radius > 0) {
        prRenderShadowBoundsAddSphere(&box, &lightView, light->shadowBounds.center, light->shadowBounds.radius);
    } else {
        for (uint32_t i = 0; i < contentCount; ++i)
            prRenderContentBounds(contents[i], &lightView, &box);
        if (!box.any)
            box = PrRenderShadowBounds{{-1e-3f, -1e-3f, -1e-3f}, {1e-3f, 1e-3f, 1e-3f}, true};
    }
    float size = float(mapSize);
    // A texel to each side is room for the rounding of the middle.
    float half = prF32Max(box.high.x - box.low.x, box.high.y - box.low.y) * 0.5f * (1 + 2 / size);
    float step = prF32Exp2(prF32Ceil(prF32Log2(half))) / kShadowWidthSteps;
    half = prF32Ceil(half / step) * step;
    float texel = 2 * half / size;
    lightView.m[0][3] -= prF32Round((box.low.x + box.high.x) * 0.5f / texel) * texel;
    lightView.m[1][3] -= prF32Round((box.low.y + box.high.y) * 0.5f / texel) * texel;
    // The distances are exchanged, so the map's depth grows with the distance from the light.
    PrMatrix4 lightProjection = prMatrix4OrthographicProjection(PrVec2{half, half}, box.high.z + texel, box.low.z - texel);
    *worldToLight = prMatrix4Concat(&lightView, &lightProjection);
    PrRenderShadowRecord shadow{};
    shadow.view = prRenderViewRecordFromMatrix(worldToLight);
    shadow.size = size;
    shadow.texel = texel;
    shadow.depth = box.high.z - box.low.z + 2 * texel;
    shadow.spread = prF32Tan(prF32Clamp(light->angularRadius, 0, 1));
    return shadow;
}

PrGpuGraphBuffer prRenderShadowRangesAdd(PrRender* render, PrGpuGraph* graph, PrGpuGraphTexture map, uint32_t mapSize) {
    Render* r = render;
    if (mapSize < 2 || renderShadowPipeline(r, RenderShadowPipeline_Ranges).id == 0)
        return PrGpuGraphBuffer{};
    // From the first level, as many as it takes for one block to cover the map, each block two floats.
    uint32_t levels = kPrRenderShadowRangeFirstLevel;
    uint64_t blocks = 0;
    for (;; ++levels) {
        uint64_t width = rangeWidth(mapSize, levels);
        blocks += width * width;
        if (width == 1)
            break;
    }
    PrGpuBufferDesc desc{
        .size = blocks * 2 * sizeof(float),
        .usage = PrGpuBufferUsageFlag_Storage,
        .memory = PrGpuMemory_Device,
        .name = "render shadow ranges",
    };
    ShadowRanges* context = static_cast<ShadowRanges*>(prGpuGraphAlloc(graph, sizeof(ShadowRanges)));
    *context = ShadowRanges{
        .render = r,
        .graph = graph,
        .map = map,
        .ranges = prGpuGraphAddBuffer(graph, &desc),
        .size = mapSize,
        .levels = levels,
    };
    PrGpuGraphPass pass = prGpuGraphAddWork(graph, "render shadow ranges", recordRanges, context);
    prGpuGraphUseTexture(graph, pass, map, PrGpuAccessFlag_ComputeRead);
    prGpuGraphUseBuffer(graph, pass, context->ranges, PrGpuAccessFlag_ComputeWrite);
    return context->ranges;
}

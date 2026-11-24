// The shadow map of a directional light: its bounds in the light's space, and the view that covers them.

#include "pr/render_shadow.h"

#include "pr/float.h"
#include "pr/render_content.h"
#include "pr/render_frame.h"

namespace pr_impl {

namespace {

// The steps that the half width of a shadow map's view takes between one power of two and the next.
constexpr float kShadowWidthSteps = 32;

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

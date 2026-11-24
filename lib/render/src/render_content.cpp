// What every kind of content shares: the dispatch of the interface to a content's functions, areas of interest, bounds
// in a light's space, and the slots that a shader library declares by lib/render's names.

#include "pr/render_content.h"

#include "pr/assert.h"
#include "pr/float.h"
#include "pr/raw_array.h"
#include "pr/render_content_backend.h"
#include "pr/render_shaders.h"

namespace pr_impl {

namespace {

// Returns the point of the world that the inverse of a view's matrix maps a point of clip space with a w of 1 to.
PrVec3 unproject(const PrMatrix4& inverse, float x, float y, float z) {
    const float (*m)[4] = inverse.m;
    float w = m[3][0] * x + m[3][1] * y + m[3][2] * z + m[3][3];
    return PrVec3{
        (m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3]) / w,
        (m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3]) / w,
        (m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3]) / w,
    };
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrRenderArea prRenderAreaFromCamera(const PrCamera* camera, PrUVec2 extent) {
    PrMatrix4 viewProjection = prMatrix4Concat(&camera->view, &camera->projection);
    PrRenderArea area{.view = prRenderViewRecordFromMatrix(&viewProjection)};
    PrMatrix4 inverse{};
    if (!prMatrix4Invert(&viewProjection, &inverse))
        return area;
    // The eye is where the rays through two points of the near plane meet, which for an orthographic camera is nowhere:
    // its pixels are of one size, the width of the view over its pixels.
    PrVec3 nearCenter = unproject(inverse, 0, 0, 1);
    PrVec3 farCenter = unproject(inverse, 0, 0, 0.5f);
    PrVec3 nearEdge = unproject(inverse, 1, 0, 1);
    PrVec3 farEdge = unproject(inverse, 1, 0, 0.5f);
    float nearHalf = prVec3Length(nearEdge - nearCenter);
    float farHalf = prVec3Length(farEdge - farCenter);
    float depth = prVec3Length(farCenter - nearCenter);
    float pixels = float(extent.x > 0 ? extent.x : 1) * 0.5f;
    if (prF32Abs(farHalf - nearHalf) <= 1e-6f * prF32Max(farHalf, 1e-6f) || depth <= 0) {
        area.eye = nearCenter;
        area.pixelSize = nearHalf / pixels;
        return area;
    }
    // The half width grows linearly from the eye: it is nearHalf at the near center and farHalf one `depth` beyond.
    float slope = (farHalf - nearHalf) / depth;
    PrVec3 forward = (farCenter - nearCenter) * (1 / depth);
    area.eye = nearCenter - forward * (nearHalf / slope);
    area.pixelSpread = slope / pixels;
    return area;
}

PrRenderArea prRenderAreaFromLight(const PrMatrix4* worldToLight, float pixelSize) {
    PrRenderArea area{.view = prRenderViewRecordFromMatrix(worldToLight), .pixelSize = pixelSize};
    PrMatrix4 inverse{};
    if (prMatrix4Invert(worldToLight, &inverse))
        area.eye = unproject(inverse, 0, 0, 1);
    return area;
}

float prRenderAreaPixelSize(const PrRenderArea* area, PrVec3 point) {
    return prF32Max(area->pixelSize, prVec3Length(point - area->eye) * area->pixelSpread);
}

bool prRenderAreaSeesSphere(const PrRenderArea* area, PrVec3 center, float radius) {
    for (uint32_t i = 0; i < kPrRenderViewPlanes; ++i) {
        const PrRenderVec4& p = area->view.planes[i];
        if (p.x * center.x + p.y * center.y + p.z * center.z + p.w < -radius)
            return false;
    }
    return true;
}

PrRenderContentFrame* prRenderContentPrepare(PrRenderContent* content, PrGpuGraph* graph,
        const PrRenderArea* PR_NULLABLE areas, uint32_t areaCount) {
    PR_ASSERT(areas != nullptr || areaCount == 0);
    return content->prepareFn(content, graph, areas, areaCount);
}

void prRenderContentDestroy(PrRenderContent* PR_NULLABLE content) {
    if (content != nullptr)
        content->destroyFn(content);
}

PrRenderContentView* prRenderContentSelect(PrRenderContentFrame* frame, PrGpuGraph* graph,
        const PrRenderContentViewDesc* desc, PrRenderContentViewInfo* info) {
    *info = PrRenderContentViewInfo{};
    return frame->selectFn(frame, graph, desc, info);
}

void prRenderContentUse(PrRenderContentView* view, PrGpuGraph* graph, PrGpuGraphPass pass) {
    if (view->useFn != nullptr)
        view->useFn(view, graph, pass);
}

void prRenderContentDraw(PrRenderContentView* view, const PrRenderDrawPass* pass) {
    view->drawFn(view, pass);
}

void prRenderContentBounds(PrRenderContentFrame* frame, const PrMatrix4* toLight, PrRenderShadowBounds* bounds) {
    if (frame->boundsFn != nullptr)
        frame->boundsFn(frame, toLight, bounds);
}

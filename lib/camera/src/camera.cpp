// Cameras: their projections, and what a view needs of them.

#include "pr/camera.h"

#include "pr/float.h"

namespace pr_impl {

namespace {

// Returns the point that a point of clip space maps from, through `inverse`, the inverse of the camera's matrix.
PrVec3 unproject(const PrMatrix4& inverse, float x, float y, float depth) {
    float in[4] = {x, y, depth, 1};
    float out[4] = {};
    for (uint32_t row = 0; row < 4; ++row) {
        for (uint32_t k = 0; k < 4; ++k)
            out[row] += inverse.m[row][k] * in[k];
    }
    return PrVec3{out[0] / out[3], out[1] / out[3], out[2] / out[3]};
}

// Returns the plane of the sum of row `a` of `m` and `sign` times row `b`, normalized. A row of -1 is none.
PrVec4 planeOf(const PrMatrix4& m, int a, int b, float sign) {
    float p[4];
    for (uint32_t k = 0; k < 4; ++k)
        p[k] = m.m[a][k] + (b >= 0 ? sign * m.m[b][k] : 0);
    float length = prF32Sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    if (length == 0)
        return PrVec4{0, 0, 0, 1};
    return PrVec4{p[0] / length, p[1] / length, p[2] / length, p[3] / length};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrMatrix4 prCameraPerspective(float verticalFov, float aspect, float nearDistance) {
    return prMatrix4PerspectiveProjection(verticalFov, aspect, nearDistance);
}

PrMatrix4 prCameraOrthographic(float height, float aspect, float nearDistance, float farDistance) {
    return prMatrix4OrthographicProjection(PrVec2{height * aspect * 0.5f, height * 0.5f}, nearDistance, farDistance);
}

PrCamera prCameraLookAt(PrVec3 eye, PrVec3 target, PrMatrix4 projection) {
    return PrCamera{.view = prMatrix4LookAt(eye, target), .projection = projection};
}

PrVec3 prCameraPosition(const PrCamera* camera) {
    // The view matrix turns and moves the world, so the camera stands at minus its translation, turned back.
    const float (*m)[4] = camera->view.m;
    return PrVec3{
        -(m[0][0] * m[0][3] + m[1][0] * m[1][3] + m[2][0] * m[2][3]),
        -(m[0][1] * m[0][3] + m[1][1] * m[1][3] + m[2][1] * m[2][3]),
        -(m[0][2] * m[0][3] + m[1][2] * m[1][3] + m[2][2] * m[2][3]),
    };
}

PrVec3 prCameraDirection(const PrCamera* camera) {
    // The camera looks along its negative z axis, which is the third row of the view's turn, negated.
    const float (*m)[4] = camera->view.m;
    return PrVec3{-m[2][0], -m[2][1], -m[2][2]};
}

bool prCameraRayAt(const PrCamera* camera, PrVec2 point, PrVec2 extent, PrCameraRay* out) {
    *out = PrCameraRay{};
    if (extent.x <= 0 || extent.y <= 0)
        return false;
    PrMatrix4 clip = prMatrix4Concat(&camera->view, &camera->projection);
    PrMatrix4 inverse{};
    if (!prMatrix4Invert(&clip, &inverse))
        return false;
    // The ray runs from depth 1, the nearest that the camera sees, through depth one half, which is finite for every
    // projection.
    float x = point.x / extent.x * 2 - 1;
    float y = 1 - point.y / extent.y * 2;
    PrVec3 nearest = unproject(inverse, x, y, 1);
    PrVec3 farther = unproject(inverse, x, y, 0.5f);
    PrVec3 direction = farther - nearest;
    float length = prVec3Length(direction);
    if (!(length > 0))
        return false;
    *out = PrCameraRay{.origin = nearest, .direction = direction * (1 / length)};
    return true;
}

void prCameraFrustum(const PrCamera* camera, PrVec4 out[PR_NONNULL 6]) {
    PrMatrix4 clip = prMatrix4Concat(&camera->view, &camera->projection);
    // Clip space holds -w <= x <= w, -w <= y <= w and 0 <= z <= w.
    out[0] = planeOf(clip, 3, 0, 1);
    out[1] = planeOf(clip, 3, 0, -1);
    out[2] = planeOf(clip, 3, 1, 1);
    out[3] = planeOf(clip, 3, 1, -1);
    out[4] = planeOf(clip, 3, 2, -1);
    out[5] = planeOf(clip, 2, -1, 0);
}

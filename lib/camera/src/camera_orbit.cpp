// The orbit controller.

#include "pr/camera_orbit.h"

#include "pr/float.h"

namespace pr_impl {

namespace {

// The view's height in pixels that a pan follows where the input gives none.
constexpr float kDefaultExtent = 1000;

// Returns the unit direction from the target toward a camera of `yaw` and `pitch`.
PrVec3 directionOf(float yaw, float pitch) {
    return PrVec3{prF32Cos(pitch) * prF32Sin(yaw), prF32Sin(pitch), prF32Cos(pitch) * prF32Cos(yaw)};
}

// Returns the part of the way to a goal that a damped motion of `halfLife` closes in `seconds`.
float approach(float seconds, float halfLife) {
    if (halfLife <= 0 || seconds < 0)
        return 1;
    return 1 - prF32Exp2(-seconds / halfLife);
}

void clampGoal(PrCameraOrbit* orbit) {
    orbit->pitch = prF32Clamp(orbit->pitch, -orbit->maxPitch, orbit->maxPitch);
    orbit->distance = prF32Clamp(orbit->distance, orbit->minDistance, orbit->maxDistance);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrCameraOrbit prCameraOrbitDefault(void) {
    PrCameraOrbit orbit{
        .yaw = 0.25f,
        .pitch = 0.2f,
        .distance = 1,
        .minDistance = 1e-4f,
        .maxDistance = 1e9f,
        .maxPitch = 1.5f,
        .verticalFov = 0.7f,
        .turnRate = 0.008f,
        .zoomRate = 0.9f,
        .halfLife = 0.04f,
    };
    orbit.shownTarget = orbit.target;
    orbit.shownYaw = orbit.yaw;
    orbit.shownPitch = orbit.pitch;
    orbit.shownDistance = orbit.distance;
    return orbit;
}

void prCameraOrbitFit(PrCameraOrbit* orbit, PrSphere sphere) {
    float radius = prF32Max(sphere.radius, 1e-6f);
    float fit = radius / prF32Sin(orbit->verticalFov * 0.5f);
    orbit->target = sphere.center;
    orbit->distance = fit;
    orbit->fitDistance = fit;
    orbit->minDistance = fit * 0.02f;
    orbit->maxDistance = fit * 8;
    clampGoal(orbit);
    orbit->shownTarget = orbit->target;
    orbit->shownYaw = orbit->yaw;
    orbit->shownPitch = orbit->pitch;
    orbit->shownDistance = orbit->distance;
}

void prCameraOrbitAdvance(PrCameraOrbit* orbit, const PrCameraInput* PR_NULLABLE input, float seconds) {
    if (input != nullptr) {
        orbit->yaw -= input->drag.x * orbit->turnRate;
        orbit->pitch += input->drag.y * orbit->turnRate;
        if (input->wheel != 0)
            orbit->distance *= prF32Pow(orbit->zoomRate, input->wheel);
        if (input->pinch > 0)
            orbit->distance /= input->pinch;
        if (input->move.z != 0)
            orbit->distance *= prF32Exp(-input->move.z * seconds);
        // A pan moves the target in the view's plane, so the point under the pointer follows it.
        PrVec3 toCamera = directionOf(orbit->yaw, orbit->pitch);
        PrVec3 right = prVec3Normalize(prVec3Cross(PrVec3{0, 1, 0}, toCamera));
        PrVec3 up = prVec3Cross(toCamera, right);
        float extent = input->extent > 0 ? input->extent : kDefaultExtent;
        float perPixel = 2 * orbit->distance * prF32Tan(orbit->verticalFov * 0.5f) / extent;
        float across = -input->pan.x * perPixel + input->move.x * orbit->distance * seconds;
        float rise = input->pan.y * perPixel + input->move.y * orbit->distance * seconds;
        orbit->target = orbit->target + right * across + up * rise;
    }
    clampGoal(orbit);
    float t = approach(seconds, orbit->halfLife);
    orbit->shownTarget = orbit->shownTarget + (orbit->target - orbit->shownTarget) * t;
    orbit->shownYaw += (orbit->yaw - orbit->shownYaw) * t;
    orbit->shownPitch += (orbit->pitch - orbit->shownPitch) * t;
    // Distance moves by its ratio, so a zoom feels the same near and far.
    orbit->shownDistance = orbit->shownDistance * prF32Pow(orbit->distance / orbit->shownDistance, t);
}

PrCamera prCameraOrbitCamera(const PrCameraOrbit* orbit, float aspect) {
    PrVec3 eye = orbit->shownTarget + directionOf(orbit->shownYaw, orbit->shownPitch) * orbit->shownDistance;
    PrMatrix4 projection = prCameraPerspective(orbit->verticalFov, aspect, orbit->shownDistance * 0.01f);
    return prCameraLookAt(eye, orbit->shownTarget, projection);
}

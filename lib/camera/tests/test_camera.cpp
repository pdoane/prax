#include "pr/camera.h"
#include "pr/camera_orbit.h"
#include "pr/float.h"

#include "tools/harness/test.h"

extern "C" int prTestCameraCApi(void);

namespace pr_impl {

namespace {

bool near(PrVec3 a, PrVec3 b, float tolerance) {
    return prF32Abs(a.x - b.x) <= tolerance && prF32Abs(a.y - b.y) <= tolerance && prF32Abs(a.z - b.z) <= tolerance;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_SUITE_BEGIN("camera");

TEST_CASE("the public headers compile as C") {
    CHECK(prTestCameraCApi() == 0);
}

TEST_CASE("a camera knows its position and its direction, and casts a ray through a point of its view") {
    PrCamera camera = prCameraLookAt({1, 2, 5}, {1, 2, 0}, prCameraPerspective(0.7f, 2, 0.1f));
    CHECK(near(prCameraPosition(&camera), {1, 2, 5}, 1e-5f));
    CHECK(near(prCameraDirection(&camera), {0, 0, -1}, 1e-6f));
    // The middle of the view looks straight ahead, from the nearest point that the camera sees.
    PrCameraRay ray{};
    REQUIRE(prCameraRayAt(&camera, {100, 50}, {200, 100}, &ray));
    CHECK(near(ray.direction, {0, 0, -1}, 1e-5f));
    CHECK(near(ray.origin, {1, 2, 4.9f}, 1e-4f));
    // The right edge of the view leans right by half the horizontal field.
    REQUIRE(prCameraRayAt(&camera, {200, 50}, {200, 100}, &ray));
    float half = prF32Atan(prF32Tan(0.35f) * 2);
    CHECK(prF32Abs(ray.direction.x - prF32Sin(half)) < 1e-4f);
}

TEST_CASE("a camera's frustum holds what it sees, and a perspective has no far plane") {
    PrCamera camera = prCameraLookAt({0, 0, 0}, {0, 0, -1}, prCameraPerspective(1, 1, 0.5f));
    PrVec4 planes[6];
    prCameraFrustum(&camera, planes);
    auto inside = [&](PrVec3 p) {
        for (const PrVec4& plane : planes) {
            if (plane.x * p.x + plane.y * p.y + plane.z * p.z + plane.w < 0)
                return false;
        }
        return true;
    };
    CHECK(inside({0, 0, -10}));
    CHECK(inside({0, 0, -1e6f}));
    CHECK_FALSE(inside({0, 0, -0.25f}));
    CHECK_FALSE(inside({0, 0, 1}));
    CHECK_FALSE(inside({20, 0, -10}));
    CHECK(planes[5].x == 0);
    CHECK(planes[5].w == 1);
    // An orthographic box has a far plane.
    PrCamera box = prCameraLookAt({0, 0, 0}, {0, 0, -1}, prCameraOrthographic(2, 1, 1, 10));
    prCameraFrustum(&box, planes);
    CHECK(planes[5].z != 0);
}

TEST_CASE("an orbit fits a sphere, turns by a drag, and zooms within the limits that the fit set") {
    PrCameraOrbit orbit = prCameraOrbitDefault();
    orbit.halfLife = 0;
    prCameraOrbitFit(&orbit, PrSphere{{1, 2, 3}, 2});
    float fit = 2 / prF32Sin(0.35f);
    CHECK(prF32Abs(orbit.distance - fit) < 1e-4f);
    PrCamera camera = prCameraOrbitCamera(&orbit, 1);
    CHECK(prF32Abs(prVec3Length(prCameraPosition(&camera) - PrVec3{1, 2, 3}) - fit) < 1e-3f);
    // A drag turns the camera, and the pitch stops short of the pole.
    PrCameraInput input{.drag = {100, -1000}};
    prCameraOrbitAdvance(&orbit, &input, 0.016f);
    CHECK(prF32Abs(orbit.yaw - (0.25f - 0.8f)) < 1e-5f);
    CHECK(orbit.pitch == -orbit.maxPitch);
    // Many wheel steps stop at the nearest limit.
    input = PrCameraInput{.wheel = 1000};
    prCameraOrbitAdvance(&orbit, &input, 0.016f);
    CHECK(prF32Abs(orbit.distance - fit * 0.02f) < 1e-4f);
}

TEST_CASE("an orbit's damping is the same at any frame rate") {
    auto run = [](uint32_t steps) {
        PrCameraOrbit orbit = prCameraOrbitDefault();
        prCameraOrbitFit(&orbit, PrSphere{{0, 0, 0}, 1});
        PrCameraInput turn{.drag = {50, 0}};
        prCameraOrbitAdvance(&orbit, &turn, 0);
        for (uint32_t i = 0; i < steps; ++i)
            prCameraOrbitAdvance(&orbit, nullptr, 0.1f / float(steps));
        return orbit.shownYaw;
    };
    float coarse = run(2);
    float fine = run(50);
    CHECK(prF32Abs(coarse - fine) < 1e-4f);
    // The camera has moved most of the way, and not all of it.
    PrCameraOrbit goal = prCameraOrbitDefault();
    CHECK(coarse < goal.yaw);
    CHECK(coarse > goal.yaw - 0.4f);
}

TEST_CASE("an orbit pans its target in the view's plane") {
    PrCameraOrbit orbit = prCameraOrbitDefault();
    orbit.yaw = 0;
    orbit.pitch = 0;
    orbit.halfLife = 0;
    prCameraOrbitFit(&orbit, PrSphere{{0, 0, 0}, 1});
    // The camera looks along -z, so a pan to the right moves the target to its left, along -x.
    PrCameraInput input{.pan = {100, 0}, .extent = 1000};
    prCameraOrbitAdvance(&orbit, &input, 0);
    CHECK(orbit.target.x < 0);
    CHECK(prF32Abs(orbit.target.y) < 1e-6f);
    CHECK(prF32Abs(orbit.target.z) < 1e-6f);
}

TEST_SUITE_END();

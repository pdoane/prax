// Cameras: what a 3D view sees by. A camera is two matrices in lib/geom's conventions (pr/geom.h). It holds no
// controller, no input and no target, so an asset's camera, a controller's and an application's are the same type. A
// controller moves a camera (pr/camera_orbit.h).

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A camera. `view` maps the world to the camera's space, and `projection` maps that space to clip space. The camera
// looks along its negative z axis, with x to its right and y up. `view` turns and moves the world and does not scale
// it, so the camera's place in the world follows from it. Depth is reversed: z / w is 1 at the nearest that the camera
// sees and falls toward 0 with distance.
typedef struct PrCamera {
    PrMatrix4 view;
    PrMatrix4 projection;
} PrCamera;

// A ray of the world: a point, and a unit direction.
typedef struct PrCameraRay {
    PrVec3 origin;
    PrVec3 direction;
} PrCameraRay;

// Returns a perspective projection with no far plane. `verticalFov` is in radians, from the bottom of the view to its
// top. `aspect` is the view's width over its height. The projection shows what lies `nearDistance` or more ahead.
PrMatrix4 prCameraPerspective(float verticalFov, float aspect, float nearDistance);

// Returns an orthographic projection of a box `height` tall, `height * aspect` wide, from `nearDistance` to
// `farDistance` ahead.
PrMatrix4 prCameraOrthographic(float height, float aspect, float nearDistance, float farDistance);

// Returns a camera at `eye` that looks toward `target`, with the world's y axis up, through `projection`. `target`
// differs from `eye`.
PrCamera prCameraLookAt(PrVec3 eye, PrVec3 target, PrMatrix4 projection);

// Returns the camera's position in the world.
PrVec3 prCameraPosition(const PrCamera* camera);

// Returns the unit direction in the world that the camera looks along.
PrVec3 prCameraDirection(const PrCamera* camera);

// Returns the ray through `point` of a view of `extent`, both in pixels from the view's top left. The ray starts at the
// nearest point that the camera sees and runs away from the camera. It is for picking. Returns false if the camera's
// matrices do not invert.
bool prCameraRayAt(const PrCamera* camera, PrVec2 point, PrVec2 extent, PrCameraRay* out);

// Writes the planes of the camera's frustum to `out`: left, right, bottom, top, near and far. A point p is inside a
// plane (a, b, c, d) if a * p.x + b * p.y + c * p.z + d is at least zero, and (a, b, c) is a unit vector. A projection
// with no far plane has a far plane of (0, 0, 0, 1), which holds every point.
void prCameraFrustum(const PrCamera* camera, PrVec4 out[PR_NONNULL 6]);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

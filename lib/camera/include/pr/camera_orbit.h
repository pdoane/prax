// The orbit controller: a camera that turns about a target, at a distance, and pans the target in the view's plane.
//
// A controller takes input as values (PrCameraInput), which the application makes of its own events. So it depends on
// no windowing library, and a test drives it with numbers. Each advance moves the camera toward where the input puts
// it, by the time that passed. The motion's damping is the same at any frame rate, and a capture that advances by fixed
// steps is reproducible.

#pragma once

#include "pr/base.h"
#include "pr/camera.h"
#include "pr/geom.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What moves a camera between two advances.
typedef struct PrCameraInput {
    PrVec2 drag;        // a drag that turns the camera, in pixels: x turns it about the target, y tilts it
    PrVec2 pan;         // a drag that pans the target in the view's plane, in pixels
    float wheel;        // wheel steps: positive moves the camera nearer
    float pinch;        // a pinch's scale since the last advance: above 1 moves nearer; zero means no pinch
    PrVec3 move;        // directions held, each in [-1, 1]: x pans right, y pans up, z moves nearer
    float extent;       // the height of the view in pixels, which a pan follows; zero means 1000
} PrCameraInput;

// An orbit camera. The fields that a caller sets are the goal. An advance moves the current pose toward the goal.
typedef struct PrCameraOrbit {
    PrVec3 target;              // the point that the camera turns about
    float yaw;                  // the turn about the world's y axis, in radians; zero looks along negative z
    float pitch;                // the height above the target's horizon, in radians, within maxPitch of zero
    float distance;             // from the target, within minDistance and maxDistance
    float minDistance;
    float maxDistance;
    float maxPitch;             // short of a pole, so the view never looks straight down its up axis
    float fitDistance;          // where the last fit put the camera, or zero before a fit

    float verticalFov;          // in radians
    float turnRate;             // radians of yaw and pitch for each pixel of a drag
    float zoomRate;             // the factor of distance for each wheel step, below 1
    float halfLife;             // seconds in which the camera closes half the way to its goal, or zero for at once

    // The current pose, which an advance moves toward the goal.
    PrVec3 shownTarget;
    float shownYaw;
    float shownPitch;
    float shownDistance;
} PrCameraOrbit;

// Returns a controller that looks at the origin from a distance of 1, turned and raised a little, with a field of view
// of 0.7 radians, a pitch limit of 1.5 radians, and a damping half-life of 0.04 seconds.
PrCameraOrbit prCameraOrbitDefault(void);

// Frames `sphere`: puts the target at its center and the distance where the sphere fills the field of view, and sets
// the distance limits around that distance. The camera moves there at once. The yaw and the pitch stay.
void prCameraOrbitFit(PrCameraOrbit* orbit, PrSphere sphere);

// Applies `input` to the goal, and moves the current pose toward the goal by `seconds`. A null `input` applies none.
void prCameraOrbitAdvance(PrCameraOrbit* orbit, const PrCameraInput* PR_NULLABLE input, float seconds);

// Returns the camera of the current pose, for a view whose width over its height is `aspect`. It sees from a hundredth
// of its distance.
PrCamera prCameraOrbitCamera(const PrCameraOrbit* orbit, float aspect);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

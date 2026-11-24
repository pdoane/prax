#include "pr/camera.h"
#include "pr/camera_orbit.h"

int prTestCameraCApi(void);

// The public headers compile as C. A camera at +z that looks at the origin looks along -z.
int prTestCameraCApi(void) {
    PrVec3 eye = {0, 0, 5};
    PrVec3 target = {0, 0, 0};
    PrCamera camera = prCameraLookAt(eye, target, prCameraPerspective(0.7f, 1, 0.1f));
    PrVec3 direction = prCameraDirection(&camera);
    PrCameraOrbit orbit = prCameraOrbitDefault();
    prCameraOrbitAdvance(&orbit, NULL, 0);
    return direction.z > -0.99f || orbit.verticalFov <= 0;
}

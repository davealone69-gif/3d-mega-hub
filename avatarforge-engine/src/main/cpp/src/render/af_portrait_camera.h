#ifndef AF_PORTRAIT_CAMERA_H
#define AF_PORTRAIT_CAMERA_H

#include "af_render.h"
#include <algorithm>
#include <cmath>

namespace af {

/* A review camera, not a reconstruction algorithm. Callers supply finite head bounds in the
   asset's coordinates. A sphere enclosing the head fits every review angle at the same scale;
   switching to profile therefore does not zoom or crop the head. No assumed metres/body height. */
inline bool fitPortraitReview(const float minimum[3], const float maximum[3],
                              int viewportWidth, int viewportHeight, float frontYaw,
                              float yawOffset, CameraState* output) {
    if (!minimum || !maximum || !output || viewportWidth <= 0 || viewportHeight <= 0 ||
        !std::isfinite(frontYaw) || !std::isfinite(yawOffset)) return false;
    double radiusSquared = 0.0;
    CameraState camera = *output;
    float* targets[] = {&camera.targetX, &camera.targetY, &camera.targetZ};
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(minimum[axis]) || !std::isfinite(maximum[axis]) ||
            maximum[axis] < minimum[axis]) return false;
        const double extent = static_cast<double>(maximum[axis]) - minimum[axis];
        radiusSquared += extent * extent * 0.25;
        *targets[axis] = static_cast<float>((static_cast<double>(minimum[axis]) + maximum[axis]) * 0.5);
    }
    if (!(radiusSquared > 1e-16)) return false;
    constexpr double pi = 3.14159265358979323846;
    camera.fovDeg = 26.0f; // narrow portrait lens; perspective still uses viewport aspect
    const double halfVertical = camera.fovDeg * pi / 360.0;
    const double aspect = static_cast<double>(viewportWidth) / viewportHeight;
    const double halfHorizontal = std::atan(std::tan(halfVertical) * aspect);
    // Enclosing sphere tangent, plus 12% breathing room for blinks/jaw motion (not a guarantee
    // for arbitrary deformation or hair outside the supplied bounds).
    const double distance = 1.12 * std::sqrt(radiusSquared) /
        std::sin(std::min(halfVertical, halfHorizontal));
    camera.distance = static_cast<float>(distance);
    if (!std::isfinite(camera.distance) || camera.distance <= 0.0f) return false;
    camera.yawDeg = std::fmod(std::fmod(frontYaw + yawOffset, 360.0f) + 360.0f, 360.0f);
    camera.pitchDeg = 0.0f;
    camera.rollDeg = 0.0f;
    *output = camera;
    return true;
}

} // namespace af
#endif

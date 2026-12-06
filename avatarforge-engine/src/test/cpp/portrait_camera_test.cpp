#include "af_portrait_camera.h"
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

int main() {
    int failures = 0;
    auto check = [&](bool condition, const char* message) {
        if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
    };
    const float lo[3] = {-0.12f, 1.45f, -0.10f};
    const float hi[3] = {0.12f, 1.78f, 0.14f};
    for (const auto& viewport : {std::pair<int, int>{1080, 600}, {600, 1080}, {1080, 1080}}) {
        float previous = 0.0f;
        for (float yaw : {0.0f, -35.0f, 90.0f}) {
            af::CameraState camera{};
            check(af::fitPortraitReview(lo, hi, viewport.first, viewport.second, 180.0f, yaw, &camera), "valid bounds fit");
            check(std::fabs(camera.targetY - 1.615f) < 1e-5f, "target uses head not total height");
            check(std::fabs(camera.targetZ - 0.02f) < 1e-5f, "target uses head depth");
            check(camera.fovDeg == 26.0f && camera.pitchDeg == 0.0f, "fixed review lens");
            check(std::fabs(camera.yawDeg - (180.0f + yaw)) < 1e-5f, "review angle follows asset front");
            if (previous > 0.0f) check(camera.distance == previous, "angles retain identical scale");
            previous = camera.distance;
            const double radius = std::sqrt(0.12*0.12 + 0.165*0.165 + 0.12*0.12);
            const double v = 26.0 * 3.141592653589793 / 360.0;
            const double h = std::atan(std::tan(v) * viewport.first / viewport.second);
            check(std::asin(radius / camera.distance) < std::min(v, h), "head sphere fits both viewport axes");
        }
    }
    af::CameraState ordinary{}, scaled{};
    float largeLo[3], largeHi[3];
    for (int i = 0; i < 3; ++i) { largeLo[i] = lo[i] * 100; largeHi[i] = hi[i] * 100; }
    af::fitPortraitReview(lo, hi, 1080, 600, 0, 0, &ordinary);
    af::fitPortraitReview(largeLo, largeHi, 1080, 600, 0, 0, &scaled);
    check(std::fabs(scaled.distance / ordinary.distance - 100.0f) < 0.001f, "no assumed model units");
    af::CameraState untouched{};
    const float originalDistance = untouched.distance;
    float invalid[3] = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    check(!af::fitPortraitReview(invalid, hi, 10, 10, 0, 0, &untouched), "reject NaN");
    check(!af::fitPortraitReview(lo, hi, 0, 10, 0, 0, &untouched), "reject empty viewport");
    check(!af::fitPortraitReview(hi, lo, 10, 10, 0, 0, &untouched), "reject inverted bounds");
    check(!af::fitPortraitReview(lo, lo, 10, 10, 0, 0, &untouched), "reject point bounds");
    check(untouched.distance == originalDistance, "failure does not change camera");
    std::printf("portrait camera: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}

/*
 * af_normal_test - host regression for generated vertex normals.
 *
 * The kit bundle carries no normals, and the engine used to substitute a constant (0,1,0) for any
 * vertex without one. These assertions pin the replacement: area-weighted generation from the index
 * buffer, correct winding, unit output, and a finite fallback where geometry cannot define a normal.
 */
#include <cmath>
#include <cstdio>
#include <vector>

#include "af_normal.h"

using af::Vec3;
using af::dot;

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}
bool unit(const Vec3& v) { return std::fabs(std::sqrt(dot(v, v)) - 1.0f) < 1e-3f; }
bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
}  // namespace

int main() {
    /* A flat grid in XY: every normal must be +Z. */
    {
        const int S = 4;
        std::vector<Vec3> pos;
        std::vector<uint32_t> idx;
        for (int y = 0; y <= S; ++y)
            for (int x = 0; x <= S; ++x)
                pos.push_back(Vec3(float(x) / S, float(y) / S, 0.0f));
        for (int y = 0; y < S; ++y)
            for (int x = 0; x < S; ++x) {
                const uint32_t i0 = uint32_t(y * (S + 1) + x), i1 = i0 + 1;
                const uint32_t i2 = i0 + uint32_t(S + 1), i3 = i2 + 1;
                idx.push_back(i0); idx.push_back(i1); idx.push_back(i2);
                idx.push_back(i1); idx.push_back(i3); idx.push_back(i2);
            }
        std::vector<Vec3> n;
        const bool ok = af::computeNormals(pos, idx, &n);
        check(ok, "plane: accumulation reported");
        check(n.size() == pos.size(), "plane: one normal per vertex");
        bool allZ = true;
        for (const Vec3& v : n) allZ = allZ && v.z > 0.999f && std::fabs(v.x) < 1e-3f;
        check(allZ, "plane: every normal is +Z");
    }
    /* Reversing winding must reverse the normal - the renderer culls by it. */
    {
        std::vector<Vec3> pos = {Vec3(0, 0, 0), Vec3(1, 0, 0), Vec3(0, 1, 0)};
        std::vector<uint32_t> idx = {0, 2, 1};
        std::vector<Vec3> n;
        af::computeNormals(pos, idx, &n);
        bool negZ = true;
        for (const Vec3& v : n) negZ = negZ && unit(v) && v.z < -0.999f;
        check(negZ, "reversed winding: normals flip to -Z");
    }
    /* A sphere exercises every direction; normals must be unit and point outward. */
    {
        const int rings = 16, segs = 24;
        std::vector<Vec3> pos;
        std::vector<uint32_t> idx;
        for (int r = 0; r <= rings; ++r)
            for (int s = 0; s <= segs; ++s) {
                const float phi = float(M_PI) * r / rings, th = 2.0f * float(M_PI) * s / segs;
                pos.push_back(Vec3(std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th)));
            }
        for (int r = 0; r < rings; ++r)
            for (int s = 0; s < segs; ++s) {
                const uint32_t i0 = uint32_t(r * (segs + 1) + s), i1 = i0 + 1;
                const uint32_t i2 = i0 + uint32_t(segs + 1), i3 = i2 + 1;
                idx.push_back(i0); idx.push_back(i1); idx.push_back(i2);
                idx.push_back(i1); idx.push_back(i3); idx.push_back(i2);
            }
        std::vector<Vec3> n;
        af::computeNormals(pos, idx, &n);
        bool allUnit = true, outward = true, allFinite = true;
        for (size_t i = 0; i < pos.size(); ++i) {
            allUnit = allUnit && unit(n[i]);
            allFinite = allFinite && finite(n[i]);
            /* On a unit sphere the outward normal equals the position. The two pole rings are
               excluded because their triangles are zero-area in this parameterisation, so the
               surface genuinely carries no direction there and +Y is the documented fallback. */
            if (std::fabs(pos[i].y) < 0.999f) outward = outward && dot(n[i], pos[i]) > 0.9f;
        }
        check(allUnit, "sphere: every normal is unit length");
        check(outward, "sphere: normals point outward");
        check(allFinite, "sphere: no NaN or Inf");
    }
    /* Degenerate geometry cannot define a normal: fall back, do not emit NaN or zero. */
    {
        std::vector<Vec3> pos = {Vec3(0, 0, 0), Vec3(1, 0, 0), Vec3(2, 0, 0)};
        std::vector<uint32_t> idx = {0, 1, 2};
        std::vector<Vec3> n;
        const bool ok = af::computeNormals(pos, idx, &n);
        bool good = !ok;
        for (const Vec3& v : n) good = good && unit(v) && finite(v);
        check(good, "colinear triangle: no accumulation claimed, unit fallback emitted");
    }
    /* Empty input must not crash the rebuild path. */
    {
        std::vector<Vec3> pos, n;
        std::vector<uint32_t> idx;
        check(!af::computeNormals(pos, idx, &n) && n.empty(), "empty input: no crash, empty output");
    }
    /* Indices larger than the vertex array are ignored, not dereferenced. */
    {
        std::vector<Vec3> pos = {Vec3(0, 0, 0), Vec3(1, 0, 0), Vec3(0, 1, 0)};
        std::vector<uint32_t> idx = {0, 1, 2, 0, 1, 99};
        std::vector<Vec3> n;
        const bool ok = af::computeNormals(pos, idx, &n);
        bool good = ok;
        for (const Vec3& v : n) good = good && unit(v) && finite(v) && v.z > 0.999f;
        check(good, "out-of-range index: ignored, valid normals remain");
    }
    std::printf("\n%s (%d failure%s)\n", g_failures ? "FAILED" : "ALL PASS", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}

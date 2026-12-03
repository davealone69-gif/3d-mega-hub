/*
 * af_tangent_test - host regression for generated vertex tangents.
 *
 * The renderer used to write tangent = (1,0,0), w = +1 for every mesh that arrived without a
 * TANGENT attribute. That is a valid basis only for a surface whose normal is exactly +Z, so normal
 * maps lit incorrectly on everything else and did so with no error. These assertions pin the
 * replacement: UV-derived tangents, correct handedness, and a safe fallback for degenerate input.
 */
#include <cmath>
#include <cstdio>
#include <vector>

#include "af_tangent.h"

using af::Vec3;
using af::Vec4;
using af::dot;

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_failures;
}

/* A UV-parameterised plane in XY with normal +Z: the tangent must come out as +X. */
void plane() {
    const int S = 4;
    std::vector<Vec3> pos, nrm;
    std::vector<float> uv;
    std::vector<uint32_t> idx;
    for (int y = 0; y <= S; ++y) {
        for (int x = 0; x <= S; ++x) {
            const float fx = x / float(S), fy = y / float(S);
            pos.push_back(Vec3(fx, fy, 0));
            nrm.push_back(Vec3(0, 0, 1));
            uv.push_back(fx);
            uv.push_back(fy);
        }
    }
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            const uint32_t i0 = uint32_t(y * (S + 1) + x), i1 = i0 + 1;
            const uint32_t i2 = i0 + uint32_t(S + 1), i3 = i2 + 1;
            idx.push_back(i0); idx.push_back(i2); idx.push_back(i1);
            idx.push_back(i1); idx.push_back(i2); idx.push_back(i3);
        }
    }
    std::vector<Vec4> t;
    const bool accumulated = af::computeTangents(pos, nrm, uv, idx, &t);
    check(accumulated, "plane: UV accumulation reported");
    check(t.size() == pos.size(), "plane: one tangent per vertex");
    bool isX = true, isW = true;
    for (const Vec4& v : t) {
        isX = isX && v.x > 0.999f && std::fabs(v.y) < 1e-3f && std::fabs(v.z) < 1e-3f;
        isW = isW && v.w == 1.0f;
    }
    check(isX, "plane: tangent is +X everywhere");
    check(isW, "plane: handedness is +1");
}

/* Mirroring u must flip the handedness term, which is what the shader uses for the bitangent. */
void mirroredUv() {
    std::vector<Vec3> pos = {Vec3(0, 0, 0), Vec3(1, 0, 0), Vec3(0, 1, 0)};
    std::vector<Vec3> nrm = {Vec3(0, 0, 1), Vec3(0, 0, 1), Vec3(0, 0, 1)};
    std::vector<float> uv = {0, 0, -1, 0, 0, 1};
    std::vector<uint32_t> idx = {0, 1, 2};
    std::vector<Vec4> t;
    af::computeTangents(pos, nrm, uv, idx, &t);
    check(std::fabs(t[0].x) > 0.99f || std::fabs(t[0].y) > 0.99f, "mirrored UV: unit tangent lies in surface");
    check(t[0].w == -1.0f, "mirrored UV: handedness flips to -1");
}

/* A sphere exercises every normal direction, so it catches any axis-specific assumption. */
void sphere() {
    const int rings = 16, segs = 24;
    std::vector<Vec3> pos, nrm;
    std::vector<float> uv;
    std::vector<uint32_t> idx;
    for (int r = 0; r <= rings; ++r) {
        for (int s = 0; s <= segs; ++s) {
            const float phi = float(M_PI) * r / rings, th = 2.0f * float(M_PI) * s / segs;
            const Vec3 p(std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th));
            pos.push_back(p);
            nrm.push_back(p);
            uv.push_back(s / float(segs));
            uv.push_back(r / float(rings));
        }
    }
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segs; ++s) {
            const uint32_t i0 = uint32_t(r * (segs + 1) + s), i1 = i0 + 1;
            const uint32_t i2 = i0 + uint32_t(segs + 1), i3 = i2 + 1;
            idx.push_back(i0); idx.push_back(i1); idx.push_back(i2);
            idx.push_back(i1); idx.push_back(i3); idx.push_back(i2);
        }
    }
    std::vector<Vec4> t;
    af::computeTangents(pos, nrm, uv, idx, &t);
    bool unit = true, perp = true, handed = true, finite = true;
    for (size_t i = 0; i < pos.size(); ++i) {
        const Vec3 tv(t[i].x, t[i].y, t[i].z);
        unit = unit && std::fabs(std::sqrt(dot(tv, tv)) - 1.0f) < 1e-3f;
        perp = perp && std::fabs(dot(tv, nrm[i])) < 1e-3f;
        handed = handed && (t[i].w == 1.0f || t[i].w == -1.0f);
        finite = finite && std::isfinite(tv.x) && std::isfinite(tv.y) && std::isfinite(tv.z);
    }
    check(unit, "sphere: every tangent is unit length");
    check(perp, "sphere: every tangent is perpendicular to its normal");
    check(handed, "sphere: handedness is +/-1");
    check(finite, "sphere: no NaN or Inf");
}

/* Coincident UVs carry no basis information: say so, and still emit something usable. */
void degenerateUvs() {
    std::vector<Vec3> pos = {Vec3(0, 0, 0), Vec3(1, 0, 0), Vec3(0, 1, 0)};
    std::vector<Vec3> nrm = {Vec3(0, 0, 1), Vec3(0, 0, 1), Vec3(0, 0, 1)};
    std::vector<float> uv = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
    std::vector<uint32_t> idx = {0, 1, 2};
    std::vector<Vec4> t;
    const bool accumulated = af::computeTangents(pos, nrm, uv, idx, &t);
    bool ok = !accumulated;
    for (size_t i = 0; i < pos.size(); ++i) {
        const Vec3 tv(t[i].x, t[i].y, t[i].z);
        ok = ok && std::fabs(std::sqrt(dot(tv, tv)) - 1.0f) < 1e-3f && std::fabs(dot(tv, nrm[i])) < 1e-3f;
    }
    check(ok, "degenerate UVs: no accumulation claimed, perpendicular unit tangent emitted");
}

/* An empty mesh must not crash the rebuild path. */
void emptyInput() {
    std::vector<Vec3> pos, nrm;
    std::vector<float> uv;
    std::vector<uint32_t> idx;
    std::vector<Vec4> t;
    check(!af::computeTangents(pos, nrm, uv, idx, &t) && t.empty(), "empty input: no crash, empty output");
}

}  // namespace

int main() {
    plane();
    mirroredUv();
    sphere();
    degenerateUvs();
    emptyInput();
    std::printf("\n%s (%d failure%s)\n", g_failures ? "FAILED" : "ALL PASS", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}

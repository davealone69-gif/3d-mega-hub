/*
 * af_tangent.h - tangent generation for imported meshes that carry no TANGENT attribute.
 *
 * Why this exists: af_vertex reserves tangent.xyz + handedness in w. rebuildVertexBuffers used to
 * write tangent = (1,0,0), w = +1 whenever a mesh had no tangents, which is not a tangent for any
 * surface except the one whose normal happens to be +Z. A normal map sampled with that basis lights
 * incorrectly and does so silently: no error, no warning, just wrong shading that reads as "flat".
 *
 * The generation below is the standard UV-derivative accumulation (Lengyel): per triangle, solve
 * dP/du and dP/dv from the UV deltas, accumulate per vertex, then orthonormalise against the vertex
 * normal and take the handedness from the accumulated bitangent. Degenerate input (coincident UVs,
 * zero-area triangles) falls back to a tangent perpendicular to the normal, never to (1,0,0).
 *
 * Header-only and dependency-free apart from af_math.h, so it can be unit-tested on the host.
 */
#ifndef AF_TANGENT_H
#define AF_TANGENT_H

#include <cmath>
#include <cstdint>
#include <vector>

#include "af_math.h"

namespace af {

/** A unit vector perpendicular to `n`, chosen to be stable for any normal direction. */
inline Vec3 perpendicularTo(const Vec3& n) {
    const Vec3 axis = (std::fabs(n.x) < 0.9f) ? Vec3(1, 0, 0) : Vec3(0, 1, 0);
    Vec3 t = n.cross(axis);
    const float len = std::sqrt(dot(t, t));
    if (!(len > 1e-8f)) return Vec3(1, 0, 0);
    return Vec3(t.x / len, t.y / len, t.z / len);
}

/**
 * Fills `out` with one tangent per vertex: xyz orthonormal to `normals`, w = +1 or -1 handedness.
 * Returns false when the inputs are too small or UVs are absent, in which case a valid
 * perpendicular-per-normal basis is still written for every vertex.
 */
inline bool computeTangents(const std::vector<Vec3>& positions,
                           const std::vector<Vec3>& normals,
                           const std::vector<float>& uvs,
                           const std::vector<uint32_t>& indices,
                           std::vector<Vec4>* out) {
    const size_t n = positions.size();
    out->assign(n, Vec4(1, 0, 0, 1));
    if (n == 0) return false;

    const bool haveUv = uvs.size() >= n * 2;
    std::vector<Vec3> tanAcc(n, Vec3(0, 0, 0));
    std::vector<Vec3> bitAcc(n, Vec3(0, 0, 0));
    bool accumulated = false;

    if (haveUv && indices.size() >= 3) {
        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            const uint32_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
            if (i0 >= n || i1 >= n || i2 >= n) continue;
            const Vec3 e1 = positions[i1] - positions[i0];
            const Vec3 e2 = positions[i2] - positions[i0];
            const float du1 = uvs[i1 * 2 + 0] - uvs[i0 * 2 + 0];
            const float dv1 = uvs[i1 * 2 + 1] - uvs[i0 * 2 + 1];
            const float du2 = uvs[i2 * 2 + 0] - uvs[i0 * 2 + 0];
            const float dv2 = uvs[i2 * 2 + 1] - uvs[i0 * 2 + 1];
            const float det = du1 * dv2 - du2 * dv1;
            /* Near-zero determinant: the triangle has no UV area, so it carries no basis
               information. Skipping is correct; inventing one is not. */
            if (std::fabs(det) < 1e-12f) continue;
            const float r = 1.0f / det;
            const Vec3 t = Vec3((e1.x * dv2 - e2.x * dv1) * r,
                                (e1.y * dv2 - e2.y * dv1) * r,
                                (e1.z * dv2 - e2.z * dv1) * r);
            const Vec3 b = Vec3((e2.x * du1 - e1.x * du2) * r,
                                (e2.y * du1 - e1.y * du2) * r,
                                (e2.z * du1 - e1.z * du2) * r);
            tanAcc[i0] = tanAcc[i0] + t; tanAcc[i1] = tanAcc[i1] + t; tanAcc[i2] = tanAcc[i2] + t;
            bitAcc[i0] = bitAcc[i0] + b; bitAcc[i1] = bitAcc[i1] + b; bitAcc[i2] = bitAcc[i2] + b;
            accumulated = true;
        }
    }

    for (size_t i = 0; i < n; ++i) {
        const Vec3 nrm = (i < normals.size()) ? normals[i] : Vec3(0, 1, 0);
        float nlen = std::sqrt(dot(nrm, nrm));
        const Vec3 un = (nlen > 1e-8f) ? Vec3(nrm.x / nlen, nrm.y / nlen, nrm.z / nlen) : Vec3(0, 1, 0);

        Vec3 t = tanAcc[i];
        /* Gram-Schmidt against the normal: the tangent must be perpendicular to it by definition. */
        t = Vec3(t.x - un.x * dot(un, t), t.y - un.y * dot(un, t), t.z - un.z * dot(un, t));
        float len = std::sqrt(dot(t, t));
        if (!(len > 1e-8f)) {
            /* No usable accumulation for this vertex: any perpendicular is a valid basis, and it is
               at least perpendicular, unlike the (1,0,0) it replaces. */
            const Vec3 p = perpendicularTo(un);
            const float w = accumulated ? 1.0f : 1.0f;
            (*out)[i] = Vec4(p.x, p.y, p.z, w);
            continue;
        }
        t = Vec3(t.x / len, t.y / len, t.z / len);
        const float hand = (un.cross(t).dot(bitAcc[i]) < 0.0f) ? -1.0f : 1.0f;
        (*out)[i] = Vec4(t.x, t.y, t.z, hand);
    }
    return accumulated;
}

}  // namespace af

#endif  // AF_TANGENT_H

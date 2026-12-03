/*
 * af_normal.h - vertex normals for meshes that arrive without them.
 *
 * The kit bundle stores position, UV and a base-vertex index; it carries no normals and no tangents.
 * rebuildVertexBuffers used to fall back to a constant (0,1,0) for any vertex without a normal, which
 * makes every light in the scene lie about the surface. This generates area-weighted normals from the
 * index buffer instead: cross products are left un-normalised while accumulating so that large
 * triangles carry proportionally more weight, then each vertex normal is normalised once.
 *
 * Winding defines the front face (CCW). Degenerate geometry - colinear or zero-area triangles - cannot
 * define a normal and falls back to +Y, which is a stable value rather than NaN.
 *
 * Header-only and dependency-free apart from af_math.h, so it can be unit-tested on the host.
 */
#ifndef AF_NORMAL_H
#define AF_NORMAL_H

#include <cmath>
#include <cstdint>
#include <vector>

#include "af_math.h"

namespace af {

/**
 * Fills `out` with one unit normal per vertex. Returns false when normal accumulation was impossible
 * (empty mesh, no indices, or every triangle degenerate); a valid unit fallback is still written.
 */
inline bool computeNormals(const std::vector<Vec3>& positions,
                           const std::vector<uint32_t>& indices,
                           std::vector<Vec3>* out) {
    const size_t n = positions.size();
    out->assign(n, Vec3(0, 1, 0));
    if (n == 0 || indices.size() < 3) return false;

    std::vector<Vec3> acc(n, Vec3(0, 0, 0));
    bool any = false;
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const uint32_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
        if (i0 >= n || i1 >= n || i2 >= n) continue;
        const Vec3 e1 = positions[i1] - positions[i0];
        const Vec3 e2 = positions[i2] - positions[i0];
        /* Not normalised: the magnitude is twice the triangle area, which is the weight we want. */
        const Vec3 fn = e1.cross(e2);
        if (!(std::isfinite(fn.x) && std::isfinite(fn.y) && std::isfinite(fn.z))) continue;
        if (dot(fn, fn) < 1e-20f) continue;  /* colinear / zero area: carries no direction */
        acc[i0] = acc[i0] + fn;
        acc[i1] = acc[i1] + fn;
        acc[i2] = acc[i2] + fn;
        any = true;
    }
    if (!any) return false;

    for (size_t i = 0; i < n; ++i) {
        const float len = std::sqrt(dot(acc[i], acc[i]));
        if (len > 1e-12f) {
            (*out)[i] = Vec3(acc[i].x / len, acc[i].y / len, acc[i].z / len);
        }
        /* else: the vertex belongs to no non-degenerate triangle; keep the +Y fallback. */
    }
    return true;
}

}  // namespace af

#endif  // AF_NORMAL_H

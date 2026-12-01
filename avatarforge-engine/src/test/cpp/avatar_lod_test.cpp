#include "af_avatar_lod.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

namespace {
int failures = 0;
void check(const char* label, bool ok) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) ++failures;
}

std::map<std::pair<uint32_t, uint32_t>, int> orientedBoundary(const uint32_t* indices, size_t first, size_t count) {
    std::map<std::pair<uint32_t, uint32_t>, int> boundary;
    for (size_t t = first; t + 2 < first + count; t += 3) {
        const uint32_t tri[3] = {indices[t], indices[t + 1], indices[t + 2]};
        for (int e = 0; e < 3; ++e) {
            const uint32_t a = tri[e];
            const uint32_t b = tri[(e + 1) % 3];
            const auto rev = std::make_pair(b, a);
            auto it = boundary.find(rev);
            if (it != boundary.end() && it->second > 0) {
                if (--(it->second) == 0) boundary.erase(it);
            } else {
                ++boundary[std::make_pair(a, b)];
            }
        }
    }
    return boundary;
}
}

int main() {
    constexpr int side = 24;
    std::vector<af_vertex> vertices;
    std::vector<uint32_t> indices;
    vertices.reserve(side * side);
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            af_vertex v{};
            v.pos[0] = float(x) / float(side - 1);
            v.pos[1] = float(y) / float(side - 1);
            v.pos[2] = 0.0f;
            v.normal[2] = 1.0f;
            v.weights[0] = 1.0f;
            vertices.push_back(v);
        }
    }
    for (int y = 0; y < side - 1; ++y) {
        for (int x = 0; x < side - 1; ++x) {
            const uint32_t a = uint32_t(y * side + x);
            const uint32_t b = a + 1;
            const uint32_t c = a + uint32_t(side);
            const uint32_t d = c + 1;
            indices.insert(indices.end(), {a, b, c, b, d, c});
        }
    }
    af_submesh submesh{};
    submesh.vertex_offset = 0;
    submesh.vertex_count = static_cast<int32_t>(vertices.size());
    submesh.index_offset = 0;
    submesh.index_count = static_cast<int32_t>(indices.size());

    af::AvatarLodSet lod;
    check("valid indexed mesh builds", lod.build(vertices.data(), vertices.size(),
          indices.data(), indices.size(), &submesh, 1));
    check("LOD0 exactly preserves source index count",
          lod.levelCount() >= 1 && lod.level(0).indexCount == indices.size());
    check("coarser LOD is generated when topology permits",
          lod.levelCount() >= 2 && lod.level(1).indexCount < indices.size());
    bool valid = true;
    for (uint32_t index : lod.indices()) valid = valid && index < vertices.size();
    check("all LOD indices reference original vertices", valid);
    bool ranges = true;
    for (int level = 0; level < lod.levelCount(); ++level) {
        const auto& item = lod.level(level);
        ranges = ranges && item.firstIndex + item.indexCount <= lod.indices().size();
        ranges = ranges && item.submeshes.size() == 1;
        if (!item.submeshes.empty()) {
            const auto& range = item.submeshes[0];
            ranges = ranges && range.firstIndex >= item.firstIndex;
            ranges = ranges && range.firstIndex + range.indexCount <= item.firstIndex + item.indexCount;
        }
    }
    check("each LOD has bounded submesh index ranges", ranges);

    af::AvatarLodSet rejected;
    check("malformed index count is rejected",
          !rejected.build(vertices.data(), vertices.size(), indices.data(), indices.size() - 1,
                          &submesh, 1));
    check("failed build leaves no partial levels", rejected.levelCount() == 0);

    {
        std::vector<uint32_t> pairedIndices = indices;
        pairedIndices.insert(pairedIndices.end(), indices.begin(), indices.end());
        af_submesh skinAndHair[2]{};
        skinAndHair[0] = submesh;
        skinAndHair[0].region = 0; /* skin */
        skinAndHair[1] = submesh;
        skinAndHair[1].region = 15; /* hair card */
        skinAndHair[1].index_offset = static_cast<int32_t>(indices.size());

        af::AvatarLodSet regionLod;
        check("multi-region indexed mesh builds",
              regionLod.build(vertices.data(), vertices.size(), pairedIndices.data(),
                              pairedIndices.size(), skinAndHair, 2));
        check("hair-card submesh keeps denser silhouette than skin at LOD1",
              regionLod.levelCount() >= 2 &&
              regionLod.level(1).submeshes.size() == 2 &&
              regionLod.level(1).submeshes[1].indexCount > regionLod.level(1).submeshes[0].indexCount);
        check("hair-card submesh still simplifies below LOD0",
              regionLod.levelCount() >= 2 &&
              regionLod.level(1).submeshes[1].indexCount < indices.size());
    }

    /* Multi-chart UV-seamed limb with continuous bone-weight gradient:
       verifies zero interior cracks across bone-weight iso-contours AND exact UV-seam pinning. */
    {
        constexpr int rings = 32;
        constexpr int segsPerChart = 16;
        std::vector<af_vertex> limbVerts;
        std::vector<uint32_t> limbIndices;
        for (int chart = 0; chart < 2; ++chart) {
            const uint32_t base = static_cast<uint32_t>(limbVerts.size());
            const float theta0 = chart * 3.14159265f;
            for (int r = 0; r < rings; ++r) {
                const float y = static_cast<float>(r) / static_cast<float>(rings - 1);
                for (int s = 0; s <= segsPerChart; ++s) {
                    const float u = static_cast<float>(s) / static_cast<float>(segsPerChart);
                    const float theta = theta0 + u * 3.14159265f;
                    af_vertex v{};
                    v.pos[0] = 0.08f * std::cos(theta);
                    v.pos[1] = y * 0.55f;
                    v.pos[2] = 0.08f * std::sin(theta);
                    v.normal[0] = std::cos(theta);
                    v.normal[2] = std::sin(theta);
                    v.uv[0] = chart * 0.5f + u * 0.45f;
                    v.uv[1] = y;
                    v.joints[0] = 7;
                    v.joints[1] = 8;
                    v.weights[0] = 1.0f - y;
                    v.weights[1] = y;
                    limbVerts.push_back(v);
                }
            }
            const uint32_t stride = static_cast<uint32_t>(segsPerChart + 1);
            for (int r = 0; r < rings - 1; ++r) {
                for (int s = 0; s < segsPerChart; ++s) {
                    const uint32_t a = base + uint32_t(r) * stride + uint32_t(s);
                    const uint32_t b = a + 1;
                    const uint32_t c = a + stride;
                    const uint32_t d = c + 1;
                    limbIndices.insert(limbIndices.end(), {a, b, c, b, d, c});
                }
            }
        }
        af_submesh limbSub{};
        limbSub.vertex_offset = 0;
        limbSub.vertex_count = static_cast<int32_t>(limbVerts.size());
        limbSub.index_offset = 0;
        limbSub.index_count = static_cast<int32_t>(limbIndices.size());

        af::AvatarLodSet limbLod;
        check("UV-seamed weighted limb builds",
              limbLod.build(limbVerts.data(), limbVerts.size(),
                            limbIndices.data(), limbIndices.size(), &limbSub, 1));
        check("UV-seamed weighted limb produces LOD1 and LOD2", limbLod.levelCount() == 3);
        const auto lod0Boundary = orientedBoundary(
            limbLod.indices().data(), limbLod.level(0).firstIndex, limbLod.level(0).indexCount);
        for (int lvl = 1; lvl < limbLod.levelCount(); ++lvl) {
            const auto lvlBoundary = orientedBoundary(
                limbLod.indices().data(), limbLod.level(lvl).firstIndex, limbLod.level(lvl).indexCount);
            check(lvl == 1 ? "LOD1 preserves exact UV-seam boundary with zero interior cracks"
                           : "LOD2 preserves exact UV-seam boundary with zero interior cracks",
                  lvlBoundary == lod0Boundary);
        }
    }

    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
                failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}

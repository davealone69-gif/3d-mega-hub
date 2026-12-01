/*
 * af_autorig.cpp -- automatic humanoid skeleton fitting & welded-geodesic LBS skinning.
 */
#include "af_autorig.h"

#include "af_math.h"
#include "af_threads.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <queue>
#include <unordered_map>

namespace af {
namespace {

constexpr int kGridW = 160;
constexpr int kGridH = 160;

enum SeedBranch : int {
    SEED_TRUNK = 0,
    SEED_HEAD  = 1,
    SEED_HAND_L = 2,
    SEED_HAND_R = 3,
    SEED_FOOT_L = 4,
    SEED_FOOT_R = 5,
    SEED_COUNT  = 6
};

struct SpatialKey {
    int32_t x, y, z;
    bool operator==(const SpatialKey& o) const { return x == o.x && y == o.y && z == o.z; }
};

struct SpatialKeyHash {
    size_t operator()(const SpatialKey& k) const noexcept {
        uint64_t h = static_cast<uint32_t>(k.x) * 73856093ull;
        h ^= static_cast<uint32_t>(k.y) * 19349663ull;
        h ^= static_cast<uint32_t>(k.z) * 83492791ull;
        return static_cast<size_t>(h);
    }
};

inline Vec3 vpos(const af_vertex& v) { return Vec3(v.pos[0], v.pos[1], v.pos[2]); }

void rotateVertexRxMinus90(af_vertex* v) {
    /* +Z-up -> +Y-up proper rotation: (x, y, z) -> (x, z, -y), det = +1. */
    const float py = v->pos[1], pz = v->pos[2];
    v->pos[1] = pz;
    v->pos[2] = -py;
    const float ny = v->normal[1], nz = v->normal[2];
    v->normal[1] = nz;
    v->normal[2] = -ny;
    const float ty = v->tangent[1], tz = v->tangent[2];
    v->tangent[1] = tz;
    v->tangent[2] = -ty;
}

void rotateVertexRy180(af_vertex* v) {
    /* +Z-forward -> -Z-forward proper rotation: (x, y, z) -> (-x, y, -z), det = +1. */
    v->pos[0] = -v->pos[0];
    v->pos[2] = -v->pos[2];
    v->normal[0] = -v->normal[0];
    v->normal[2] = -v->normal[2];
    v->tangent[0] = -v->tangent[0];
    v->tangent[2] = -v->tangent[2];
}

float percentile(std::vector<float>& vals, float q) {
    if (vals.empty()) return 0.0f;
    const float clamped = clampf(q, 0.0f, 1.0f);
    const size_t idx = static_cast<size_t>(std::lround(clamped * static_cast<float>(vals.size() - 1)));
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(idx), vals.end());
    return vals[idx];
}

float pointSegDist(const Vec3& p, const Vec3& a, const Vec3& b, float* outT = nullptr) {
    const Vec3 ab = b - a;
    const float lenSq = ab.lengthSq();
    if (lenSq < 1e-10f) {
        if (outT) *outT = 0.0f;
        return (p - a).length();
    }
    const float t = clampf((p - a).dot(ab) / lenSq, 0.0f, 1.0f);
    if (outT) *outT = t;
    return (p - (a + ab * t)).length();
}

void recomputeSubmeshBounds(const std::vector<af_vertex>& verts,
                            const std::vector<uint32_t>& indices,
                            std::vector<af_submesh>* submeshes) {
    if (!submeshes) return;
    for (af_submesh& sm : *submeshes) {
        Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
        bool any = false;
        const size_t b = static_cast<size_t>(std::max(0, sm.index_offset));
        const size_t c = static_cast<size_t>(std::max(0, sm.index_count));
        for (size_t i = b; i < b + c && i < indices.size(); ++i) {
            const uint32_t vi = indices[i];
            if (vi >= verts.size()) continue;
            const Vec3 p = vpos(verts[vi]);
            mn = mn.minv(p);
            mx = mx.maxv(p);
            any = true;
        }
        if (!any) mn = mx = Vec3(0.0f, 0.0f, 0.0f);
        sm.bounds_min[0] = mn.x; sm.bounds_min[1] = mn.y; sm.bounds_min[2] = mn.z;
        sm.bounds_max[0] = mx.x; sm.bounds_max[1] = mx.y; sm.bounds_max[2] = mx.z;
    }
}

struct WeldedGraph {
    int groupCount = 0;
    std::vector<int> groupOfVertex;
    std::vector<Vec3> groupPos;
    std::vector<std::vector<std::pair<int, float>>> adj;
};

WeldedGraph buildWeldedGraph(const std::vector<af_vertex>& verts,
                             const std::vector<uint32_t>& indices,
                             float weldEps,
                             float bridgeRadius) {
    WeldedGraph g;
    const size_t V = verts.size();
    g.groupOfVertex.resize(V, 0);
    const float invCell = 1.0f / std::max(1e-6f, weldEps);
    std::unordered_map<SpatialKey, int, SpatialKeyHash> map;
    map.reserve(V);

    for (size_t i = 0; i < V; ++i) {
        const Vec3 p = vpos(verts[i]);
        const SpatialKey key{
            static_cast<int32_t>(std::floor(p.x * invCell)),
            static_cast<int32_t>(std::floor(p.y * invCell)),
            static_cast<int32_t>(std::floor(p.z * invCell))
        };
        auto it = map.find(key);
        if (it != map.end()) {
            g.groupOfVertex[i] = it->second;
        } else {
            const int gid = static_cast<int>(g.groupPos.size());
            map.emplace(key, gid);
            g.groupPos.push_back(p);
            g.groupOfVertex[i] = gid;
        }
    }
    g.groupCount = static_cast<int>(g.groupPos.size());
    g.adj.resize(static_cast<size_t>(g.groupCount));

    auto addEdge = [&](int a, int b) {
        if (a == b || a < 0 || b < 0) return;
        const float w = std::max(1e-5f, (g.groupPos[static_cast<size_t>(a)] - g.groupPos[static_cast<size_t>(b)]).length());
        g.adj[static_cast<size_t>(a)].push_back({b, w});
        g.adj[static_cast<size_t>(b)].push_back({a, w});
    };

    for (size_t t = 0; t + 2 < indices.size(); t += 3) {
        const uint32_t i0 = indices[t], i1 = indices[t + 1], i2 = indices[t + 2];
        if (i0 >= V || i1 >= V || i2 >= V) continue;
        const int a = g.groupOfVertex[i0], b = g.groupOfVertex[i1], c = g.groupOfVertex[i2];
        addEdge(a, b);
        addEdge(b, c);
        addEdge(c, a);
    }
    for (auto& nbrs : g.adj) {
        std::sort(nbrs.begin(), nbrs.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
        nbrs.erase(std::unique(nbrs.begin(), nbrs.end(),
                               [](const auto& x, const auto& y) { return x.first == y.first; }),
                   nbrs.end());
    }

    /* Connect disconnected islands (buttons, buckles, eyes, hair cards, boot cuffs) to the
       largest connected body component so geodesic branch labels and weight smoothing propagate
       cleanly onto detached outfit parts. */
    std::vector<int> comp(static_cast<size_t>(g.groupCount), -1);
    std::vector<int> compSize;
    std::vector<int> queue;
    int largestComp = 0;
    for (int i = 0; i < g.groupCount; ++i) {
        if (comp[static_cast<size_t>(i)] >= 0) continue;
        const int cid = static_cast<int>(compSize.size());
        queue.clear();
        queue.push_back(i);
        comp[static_cast<size_t>(i)] = cid;
        for (size_t q = 0; q < queue.size(); ++q) {
            const int u = queue[q];
            for (const auto& e : g.adj[static_cast<size_t>(u)]) {
                if (comp[static_cast<size_t>(e.first)] < 0) {
                    comp[static_cast<size_t>(e.first)] = cid;
                    queue.push_back(e.first);
                }
            }
        }
        compSize.push_back(static_cast<int>(queue.size()));
        if (compSize[static_cast<size_t>(cid)] > compSize[static_cast<size_t>(largestComp)]) {
            largestComp = cid;
        }
    }

    if (compSize.size() > 1) {
        /* Coarse spatial grid over the main body component for fast nearest-anchor lookup. */
        const float cellSize = std::max(0.02f, bridgeRadius * 0.5f);
        const float invBridge = 1.0f / cellSize;
        std::unordered_map<SpatialKey, std::vector<int>, SpatialKeyHash> mainCells;
        std::vector<int> mainStride;
        mainStride.reserve(4096);
        const int step = std::max(1, compSize[static_cast<size_t>(largestComp)] / 3500);
        int seenMain = 0;
        for (int i = 0; i < g.groupCount; ++i) {
            if (comp[static_cast<size_t>(i)] != largestComp) continue;
            const Vec3& p = g.groupPos[static_cast<size_t>(i)];
            const SpatialKey k{
                static_cast<int32_t>(std::floor(p.x * invBridge)),
                static_cast<int32_t>(std::floor(p.y * invBridge)),
                static_cast<int32_t>(std::floor(p.z * invBridge))
            };
            if (mainCells[k].size() < 12) mainCells[k].push_back(i);
            if ((seenMain++ % step) == 0) mainStride.push_back(i);
        }

        /* Representative vertices per secondary island -> anchor to nearest main-component node. */
        std::vector<std::vector<int>> islandMembers(compSize.size());
        for (int i = 0; i < g.groupCount; ++i) {
            islandMembers[static_cast<size_t>(comp[static_cast<size_t>(i)])].push_back(i);
        }
        for (size_t cid = 0; cid < islandMembers.size(); ++cid) {
            if (static_cast<int>(cid) == largestComp || islandMembers[cid].empty()) continue;
            const auto& members = islandMembers[cid];
            const int sampleStep = std::max(1, static_cast<int>(members.size()) / 24);
            for (size_t m = 0; m < members.size(); m += static_cast<size_t>(sampleStep)) {
                const int u = members[m];
                const Vec3& p = g.groupPos[static_cast<size_t>(u)];
                const SpatialKey base{
                    static_cast<int32_t>(std::floor(p.x * invBridge)),
                    static_cast<int32_t>(std::floor(p.y * invBridge)),
                    static_cast<int32_t>(std::floor(p.z * invBridge))
                };
                int best = -1;
                float bestD2 = 1e30f;
                for (int dx = -2; dx <= 2; ++dx) {
                    for (int dy = -2; dy <= 2; ++dy) {
                        for (int dz = -2; dz <= 2; ++dz) {
                            auto it = mainCells.find({base.x + dx, base.y + dy, base.z + dz});
                            if (it == mainCells.end()) continue;
                            for (int cand : it->second) {
                                const float d2 = (g.groupPos[static_cast<size_t>(cand)] - p).lengthSq();
                                if (d2 < bestD2) { bestD2 = d2; best = cand; }
                            }
                        }
                    }
                }
                if (best < 0) {
                    for (int cand : mainStride) {
                        const float d2 = (g.groupPos[static_cast<size_t>(cand)] - p).lengthSq();
                        if (d2 < bestD2) { bestD2 = d2; best = cand; }
                    }
                }
                if (best >= 0) {
                    const float dist = std::max(1e-4f, std::sqrt(bestD2) * 2.2f);
                    g.adj[static_cast<size_t>(u)].push_back({best, dist});
                    g.adj[static_cast<size_t>(best)].push_back({u, dist});
                }
            }
        }
    }
    return g;
}

std::vector<float> runGeodesicDijkstra(const WeldedGraph& g, const std::vector<int>& seeds) {
    const float kInf = 1e30f;
    std::vector<float> dist(static_cast<size_t>(g.groupCount), kInf);
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    for (int s : seeds) {
        if (s >= 0 && s < g.groupCount && dist[static_cast<size_t>(s)] > 0.0f) {
            dist[static_cast<size_t>(s)] = 0.0f;
            pq.push({0.0f, s});
        }
    }
    while (!pq.empty()) {
        const auto [d, u] = pq.top();
        pq.pop();
        if (d > dist[static_cast<size_t>(u)] + 1e-7f) continue;
        for (const auto& [v, w] : g.adj[static_cast<size_t>(u)]) {
            const float nd = d + w;
            if (nd < dist[static_cast<size_t>(v)]) {
                dist[static_cast<size_t>(v)] = nd;
                pq.push({nd, v});
            }
        }
    }
    return dist;
}

std::vector<int> pickNearestGroups(const WeldedGraph& g, const Vec3& target, int kCount, float maxDist) {
    std::vector<std::pair<float, int>> best;
    best.reserve(static_cast<size_t>(kCount + 4));
    const float maxD2 = maxDist * maxDist;
    for (int i = 0; i < g.groupCount; ++i) {
        const float d2 = (g.groupPos[static_cast<size_t>(i)] - target).lengthSq();
        if (d2 > maxD2) continue;
        if (static_cast<int>(best.size()) < kCount) {
            best.push_back({d2, i});
            std::push_heap(best.begin(), best.end());
        } else if (d2 < best.front().first) {
            std::pop_heap(best.begin(), best.end());
            best.back() = {d2, i};
            std::push_heap(best.begin(), best.end());
        }
    }
    std::vector<int> out;
    out.reserve(best.size());
    for (const auto& p : best) out.push_back(p.second);
    if (out.empty() && g.groupCount > 0) {
        int nearest = 0;
        float nearestD2 = 1e30f;
        for (int i = 0; i < g.groupCount; ++i) {
            const float d2 = (g.groupPos[static_cast<size_t>(i)] - target).lengthSq();
            if (d2 < nearestD2) { nearestD2 = d2; nearest = i; }
        }
        out.push_back(nearest);
    }
    return out;
}

} // namespace

bool autoRigHumanoid(std::vector<af_vertex>* vertsRest,
                     const std::vector<uint32_t>& indices,
                     std::vector<af_submesh>* submeshes,
                     Rig* outRig,
                     af_autorig_report* outReport,
                     std::string* outError) {
    if (outReport) std::memset(outReport, 0, sizeof(*outReport));
    if (!vertsRest || !outRig || vertsRest->size() < 24 || indices.size() < 36) {
        if (outError) *outError = "autorig: mesh has insufficient geometry";
        return false;
    }

    std::vector<af_vertex>& verts = *vertsRest;
    const size_t V = verts.size();

    /* ---- 1. Initial bounds, Z-up correction, metric height & grounding, -Z facing ---- */
    auto computeBounds = [&](Vec3* outMin, Vec3* outMax) -> bool {
        Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
        for (size_t i = 0; i < V; ++i) {
            const Vec3 p = vpos(verts[i]);
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
            mn = mn.minv(p);
            mx = mx.maxv(p);
        }
        *outMin = mn;
        *outMax = mx;
        return (mx.x > mn.x || mx.y > mn.y || mx.z > mn.z);
    };

    Vec3 bmin, bmax;
    if (!computeBounds(&bmin, &bmax)) {
        if (outError) *outError = "autorig: mesh contains non-finite or degenerate bounds";
        return false;
    }

    int convertedZUp = 0;
    {
        const Vec3 ext = bmax - bmin;
        if (ext.z > ext.y * 1.45f && ext.y < ext.x * 0.80f) {
            for (auto& v : verts) rotateVertexRxMinus90(&v);
            convertedZUp = 1;
            computeBounds(&bmin, &bmax);
        }
    }

    const float rawHeight = bmax.y - bmin.y;
    if (!(rawHeight > 1e-4f)) {
        if (outError) *outError = "autorig: mesh has zero vertical height";
        return false;
    }

    float appliedScale = 1.0f;
    if (rawHeight < 1.20f || rawHeight > 2.50f) {
        appliedScale = 1.70f / rawHeight;
    }

    /* Estimate torso horizontal centre so asymmetric sleeve/prop extents do not shift x = 0. */
    float centerX = 0.5f * (bmin.x + bmax.x);
    float centerZ = 0.5f * (bmin.z + bmax.z);
    {
        std::vector<float> tx, tz;
        tx.reserve(V / 3);
        tz.reserve(V / 3);
        const float xMid = 0.5f * (bmin.x + bmax.x);
        const float xSpan = std::max(1e-4f, bmax.x - bmin.x);
        for (size_t i = 0; i < V; ++i) {
            const Vec3 p = vpos(verts[i]);
            const float u = (p.y - bmin.y) / rawHeight;
            if (u >= 0.52f && u <= 0.80f && std::fabs(p.x - xMid) <= 0.22f * xSpan) {
                tx.push_back(p.x);
                tz.push_back(p.z);
            }
        }
        if (tx.size() >= 16) {
            centerX = 0.5f * (percentile(tx, 0.15f) + percentile(tx, 0.85f));
            centerZ = percentile(tz, 0.50f);
        }
    }

    for (auto& v : verts) {
        v.pos[0] = (v.pos[0] - centerX) * appliedScale;
        v.pos[1] = (v.pos[1] - bmin.y) * appliedScale;
        v.pos[2] = (v.pos[2] - centerZ) * appliedScale;
    }
    computeBounds(&bmin, &bmax);
    const float H = std::max(1e-4f, bmax.y - bmin.y);

    /* Detect +Z vs -Z forward facing. AvatarForge rigs face -Z (toes & nose extend toward -Z). */
    int flippedFacingZ = 0;
    {
        std::vector<float> shinZ, footZ, neckZ, faceZ;
        for (size_t i = 0; i < V; ++i) {
            const Vec3 p = vpos(verts[i]);
            const float u = p.y / H;
            if (u >= 0.08f && u <= 0.17f) shinZ.push_back(p.z);
            else if (u >= 0.004f && u <= 0.052f) footZ.push_back(p.z);
            else if (u >= 0.825f && u <= 0.865f && std::fabs(p.x) < 0.06f * H) neckZ.push_back(p.z);
            else if (u >= 0.88f && u <= 0.945f && std::fabs(p.x) < 0.04f * H) faceZ.push_back(p.z);
        }
        float scorePlusZ = 0.0f;
        if (shinZ.size() >= 8 && footZ.size() >= 8) {
            const float zAnkle = percentile(shinZ, 0.50f);
            const float reachMinusZ = zAnkle - percentile(footZ, 0.04f);
            const float reachPlusZ  = percentile(footZ, 0.96f) - zAnkle;
            scorePlusZ += (reachPlusZ - reachMinusZ) * 2.2f;
        }
        if (neckZ.size() >= 6 && faceZ.size() >= 6) {
            const float zNeck = percentile(neckZ, 0.50f);
            const float noseMinusZ = zNeck - percentile(faceZ, 0.05f);
            const float nosePlusZ  = percentile(faceZ, 0.95f) - zNeck;
            scorePlusZ += (nosePlusZ - noseMinusZ) * 0.7f;
        }
        if (scorePlusZ > 0.008f * H) {
            for (auto& v : verts) rotateVertexRy180(&v);
            flippedFacingZ = 1;
            computeBounds(&bmin, &bmax);
        }
    }
    recomputeSubmeshBounds(verts, indices, submeshes);

    /* ---- 2. Frontal 160x160 triangle silhouette raster for robust topology slicing ---- */
    const float padX = 0.02f * H;
    const float minX = bmin.x - padX;
    const float maxX = bmax.x + padX;
    const float spanX = std::max(1e-4f, maxX - minX);
    std::vector<uint8_t> occ(kGridW * kGridH, 0u);

    for (size_t t = 0; t + 2 < indices.size(); t += 3) {
        const uint32_t i0 = indices[t], i1 = indices[t + 1], i2 = indices[t + 2];
        if (i0 >= V || i1 >= V || i2 >= V) continue;
        const Vec3 p0 = vpos(verts[i0]), p1 = vpos(verts[i1]), p2 = vpos(verts[i2]);
        const auto toGx = [&](float x) { return (x - minX) / spanX * static_cast<float>(kGridW - 1); };
        const auto toGy = [&](float y) { return (y / H) * static_cast<float>(kGridH - 1); };
        const float x0 = toGx(p0.x), y0 = toGy(p0.y);
        const float x1 = toGx(p1.x), y1 = toGy(p1.y);
        const float x2 = toGx(p2.x), y2 = toGy(p2.y);

        const int rx0 = clampi(static_cast<int>(std::floor(std::min({x0, x1, x2}))), 0, kGridW - 1);
        const int rx1 = clampi(static_cast<int>(std::ceil(std::max({x0, x1, x2}))), 0, kGridW - 1);
        const int ry0 = clampi(static_cast<int>(std::floor(std::min({y0, y1, y2}))), 0, kGridH - 1);
        const int ry1 = clampi(static_cast<int>(std::ceil(std::max({y0, y1, y2}))), 0, kGridH - 1);

        const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
        if (std::fabs(area) < 1e-3f) {
            occ[static_cast<size_t>(clampi(static_cast<int>(y0), 0, kGridH - 1)) * kGridW +
                static_cast<size_t>(clampi(static_cast<int>(x0), 0, kGridW - 1))] = 1u;
            continue;
        }
        const float invArea = 1.0f / area;
        for (int ry = ry0; ry <= ry1; ++ry) {
            const float py = static_cast<float>(ry) + 0.5f;
            for (int rx = rx0; rx <= rx1; ++rx) {
                const float px = static_cast<float>(rx) + 0.5f;
                const float w0 = ((x1 - px) * (y2 - py) - (y1 - py) * (x2 - px)) * invArea;
                const float w1 = ((x2 - px) * (y0 - py) - (y2 - py) * (x0 - px)) * invArea;
                const float w2 = 1.0f - w0 - w1;
                if (w0 >= -0.05f && w1 >= -0.05f && w2 >= -0.05f) {
                    occ[static_cast<size_t>(ry) * kGridW + static_cast<size_t>(rx)] = 1u;
                }
            }
        }
    }
    /* Close 1-cell raster pinholes horizontally. */
    for (int ry = 0; ry < kGridH; ++ry) {
        for (int rx = 1; rx + 1 < kGridW; ++rx) {
            if (!occ[ry * kGridW + rx] && occ[ry * kGridW + rx - 1] && occ[ry * kGridW + rx + 1]) {
                occ[ry * kGridW + rx] = 1u;
            }
        }
    }

    const int gxZero = clampi(static_cast<int>(std::lround((0.0f - minX) / spanX * (kGridW - 1))), 0, kGridW - 1);
    const float cellW = spanX / static_cast<float>(kGridW - 1);

    auto centralHalfWidthAtRow = [&](int ry, bool* hasCenterGap) -> float {
        if (!occ[ry * kGridW + gxZero]) {
            if (hasCenterGap) *hasCenterGap = true;
            return 0.0f;
        }
        if (hasCenterGap) *hasCenterGap = false;
        int lo = gxZero, hi = gxZero;
        while (lo > 0 && occ[ry * kGridW + lo - 1]) --lo;
        while (hi + 1 < kGridW && occ[ry * kGridW + hi + 1]) ++hi;
        return 0.5f * static_cast<float>(hi - lo + 1) * cellW;
    };

    /* Detect crotch split: highest row in [0.38, 0.55] where x ~ 0 is empty between two leg runs. */
    float crotchU = 0.485f;
    for (int ry = static_cast<int>(0.55f * (kGridH - 1)); ry >= static_cast<int>(0.36f * (kGridH - 1)); --ry) {
        bool leftOccupied = false, rightOccupied = false;
        const bool midEmpty = !occ[ry * kGridW + gxZero];
        if (!midEmpty) continue;
        for (int rx = 0; rx < gxZero - 1; ++rx) if (occ[ry * kGridW + rx]) { leftOccupied = true; break; }
        for (int rx = gxZero + 2; rx < kGridW; ++rx) if (occ[ry * kGridW + rx]) { rightOccupied = true; break; }
        if (leftOccupied && rightOccupied) {
            crotchU = (static_cast<float>(ry) + 0.75f) / static_cast<float>(kGridH - 1);
            break;
        }
    }
    crotchU = clampf(crotchU, 0.42f, 0.54f);
    const float crotchY = crotchU * H;

    /* Measure waist & chest torso half-widths from central silhouette runs. */
    std::vector<float> torsoWidths;
    for (int ry = static_cast<int>(0.56f * (kGridH - 1)); ry <= static_cast<int>(0.73f * (kGridH - 1)); ++ry) {
        bool gap = false;
        const float hw = centralHalfWidthAtRow(ry, &gap);
        if (!gap && hw > 0.04f * H && hw < 0.20f * H) torsoWidths.push_back(hw);
    }
    const float waistHalfW = torsoWidths.empty() ? (0.088f * H) : clampf(percentile(torsoWidths, 0.25f), 0.062f * H, 0.135f * H);
    const float chestHalfW = torsoWidths.empty() ? (0.105f * H) : clampf(percentile(torsoWidths, 0.80f), 0.078f * H, 0.155f * H);

    /* Detect armpit closure: first row above 0.70 where central run jumps to include shoulders/arms. */
    float armpitU = 0.780f;
    for (int ry = static_cast<int>(0.70f * (kGridH - 1)); ry <= static_cast<int>(0.85f * (kGridH - 1)); ++ry) {
        bool gap = false;
        const float hw = centralHalfWidthAtRow(ry, &gap);
        if (!gap && hw > chestHalfW * 1.38f) {
            armpitU = static_cast<float>(ry) / static_cast<float>(kGridH - 1);
            break;
        }
    }
    armpitU = clampf(armpitU, 0.735f, 0.825f);
    const float armpitY = armpitU * H;

    /* Neck minimum width in [0.81, 0.89] (capped where hair might widen silhouette: fallback 0.845). */
    float neckU = 0.845f;
    float minNeckW = 1e30f;
    for (int ry = static_cast<int>(0.81f * (kGridH - 1)); ry <= static_cast<int>(0.895f * (kGridH - 1)); ++ry) {
        bool gap = false;
        const float hw = centralHalfWidthAtRow(ry, &gap);
        if (!gap && hw > 0.020f * H && hw < minNeckW) {
            minNeckW = hw;
            neckU = static_cast<float>(ry) / static_cast<float>(kGridH - 1);
        }
    }
    neckU = clampf(neckU, 0.82f, 0.875f);
    const float neckBaseY = (neckU - 0.012f) * H;
    const float jawY = clampf(neckU + 0.026f, 0.855f, 0.905f) * H;
    const float headY = lerpf(jawY, H, 0.36f);

    /* ---- 3. Build welded graph & 6-branch geodesic distances ---- */
    const WeldedGraph graph = buildWeldedGraph(verts, indices, 1.5e-4f * H, 0.065f * H);

    auto sliceZMedian = [&](float yLo, float yHi, float xMin, float xMax, float fallbackZ) -> float {
        std::vector<float> zs;
        for (int gi = 0; gi < graph.groupCount; ++gi) {
            const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
            if (p.y >= yLo && p.y <= yHi && p.x >= xMin && p.x <= xMax) zs.push_back(p.z);
        }
        return zs.empty() ? fallbackZ : percentile(zs, 0.50f);
    };

    const float zPelvis = sliceZMedian(crotchY - 0.02f * H, crotchY + 0.08f * H, -waistHalfW, waistHalfW, 0.0f);
    const float zWaist  = sliceZMedian(0.56f * H, 0.64f * H, -waistHalfW, waistHalfW, zPelvis);
    const float zChest  = sliceZMedian(armpitY - 0.06f * H, armpitY + 0.02f * H, -chestHalfW, chestHalfW, zWaist);
    const float zNeck   = sliceZMedian(neckBaseY - 0.01f * H, jawY, -0.06f * H, 0.06f * H, zChest);
    const float zHead   = sliceZMedian(jawY, 0.96f * H, -0.07f * H, 0.07f * H, zNeck);

    /* Locate outermost hand-tip & foot-ground seeds for geodesic branch separation. */
    const float shoulderY = clampf(armpitY + 0.030f * H, 0.765f * H, 0.835f * H);
    const float shoulderX = clampf(chestHalfW * 0.94f, 0.085f * H, 0.132f * H);
    const Vec3 roughShoulderL(+shoulderX, shoulderY, zChest);
    const Vec3 roughShoulderR(-shoulderX, shoulderY, zChest);

    Vec3 tipHandL = roughShoulderL + Vec3(0.32f * H, -0.25f * H, 0.0f);
    Vec3 tipHandR = roughShoulderR + Vec3(-0.32f * H, -0.25f * H, 0.0f);
    float bestArmDistL = -1.0f, bestArmDistR = -1.0f;
    for (int gi = 0; gi < graph.groupCount; ++gi) {
        const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
        if (p.y < 0.30f * H || p.y > 0.96f * H) continue;
        if (p.x > chestHalfW * 1.25f) {
            const float score = std::fabs(p.x) * 1.15f + (p - roughShoulderL).length() * 0.5f;
            if (score > bestArmDistL) { bestArmDistL = score; tipHandL = p; }
        } else if (p.x < -chestHalfW * 1.25f) {
            const float score = std::fabs(p.x) * 1.15f + (p - roughShoulderR).length() * 0.5f;
            if (score > bestArmDistR) { bestArmDistR = score; tipHandR = p; }
        }
    }

    Vec3 seedFootL(0.06f * H, 0.02f * H, 0.0f), seedFootR(-0.06f * H, 0.02f * H, 0.0f);
    {
        std::vector<float> fxL, fzL, fxR, fzR;
        for (int gi = 0; gi < graph.groupCount; ++gi) {
            const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
            if (p.y > 0.06f * H) continue;
            if (p.x >= 0.0f) { fxL.push_back(p.x); fzL.push_back(p.z); }
            else             { fxR.push_back(p.x); fzR.push_back(p.z); }
        }
        if (!fxL.empty()) seedFootL = Vec3(percentile(fxL, 0.50f), 0.02f * H, percentile(fzL, 0.50f));
        if (!fxR.empty()) seedFootR = Vec3(percentile(fxR, 0.50f), 0.02f * H, percentile(fzR, 0.50f));
    }

    const std::vector<int> trunkSeeds = pickNearestGroups(graph, Vec3(0.0f, 0.65f * H, zWaist), 12, 0.20f * H);
    const int seedTrunk = trunkSeeds.empty() ? 0 : trunkSeeds[0];
    std::array<std::vector<float>, SEED_COUNT> geoDist;
    geoDist[SEED_TRUNK]  = runGeodesicDijkstra(graph, trunkSeeds);
    geoDist[SEED_HEAD]   = runGeodesicDijkstra(graph, pickNearestGroups(graph, Vec3(0.0f, 0.96f * H, zHead), 10, 0.14f * H));
    geoDist[SEED_HAND_L] = runGeodesicDijkstra(graph, pickNearestGroups(graph, tipHandL, 8, 0.08f * H));
    geoDist[SEED_HAND_R] = runGeodesicDijkstra(graph, pickNearestGroups(graph, tipHandR, 8, 0.08f * H));
    geoDist[SEED_FOOT_L] = runGeodesicDijkstra(graph, pickNearestGroups(graph, seedFootL, 10, 0.08f * H));
    geoDist[SEED_FOOT_R] = runGeodesicDijkstra(graph, pickNearestGroups(graph, seedFootR, 10, 0.08f * H));

    /* ---- 4. Fit 3D arm & finger chains and leg chains ---- */
    struct ArmFit {
        Vec3 clavicle, shoulder, upperMid, elbow, foreMid, wrist;
        Vec3 thumb00;
        Vec3 fingers[5][3];
        float deltoidR = 0.055f, upperR = 0.045f, elbowR = 0.040f, foreR = 0.036f, wristR = 0.030f, fingerR = 0.010f;
        float angleDeg = 35.0f;
    };

    auto fitArmSide = [&](int side) -> ArmFit {
        ArmFit a{};
        const SeedBranch handSeed = (side > 0) ? SEED_HAND_L : SEED_HAND_R;
        const Vec3 sh(+static_cast<float>(side) * shoulderX, shoulderY,
                      sliceZMedian(shoulderY - 0.03f * H, shoulderY + 0.03f * H,
                                   side > 0 ? shoulderX * 0.6f : -shoulderX * 1.4f,
                                   side > 0 ? shoulderX * 1.4f : -shoulderX * 0.6f, zChest));
        a.shoulder = sh;
        a.clavicle = Vec3(static_cast<float>(side) * 0.034f * H, neckBaseY - 0.008f * H, lerpf(zChest, sh.z, 0.4f));

        const float trunkToHand = std::max(0.42f * H, geoDist[handSeed][static_cast<size_t>(seedTrunk)]);
        std::vector<std::pair<float, Vec3>> armPts;
        armPts.reserve(2048);
        for (int gi = 0; gi < graph.groupCount; ++gi) {
            const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
            if (static_cast<float>(side) * p.x < shoulderX * 0.85f) continue;
            const float dHand  = geoDist[handSeed][static_cast<size_t>(gi)];
            const float dTrunk = geoDist[SEED_TRUNK][static_cast<size_t>(gi)];
            const float dHead  = geoDist[SEED_HEAD][static_cast<size_t>(gi)];
            const float dFoot  = geoDist[(side > 0) ? SEED_FOOT_L : SEED_FOOT_R][static_cast<size_t>(gi)];
            if (dHand + dTrunk > trunkToHand + 0.16f * H || dHand > dFoot) continue;
            if (p.z > zChest + 0.015f * H && dHead < dHand * 0.68f) continue;
            const float r = (p - sh).length();
            if (r > 0.02f * H && r < 0.62f * H) armPts.push_back({r, p});
        }

        if (armPts.size() < 12) {
            /* Analytical fallback along tipHand direction. */
            const Vec3 tip = (side > 0) ? tipHandL : tipHandR;
            const Vec3 dir = (tip - sh).normalizedOr(Vec3(static_cast<float>(side) * 0.65f, -0.76f, 0.0f));
            const float armLen = clampf((tip - sh).length(), 0.34f * H, 0.48f * H);
            a.upperMid = sh + dir * (armLen * 0.21f);
            a.elbow    = sh + dir * (armLen * 0.43f);
            a.foreMid  = sh + dir * (armLen * 0.60f);
            a.wrist    = sh + dir * (armLen * 0.77f);
        } else {
            std::sort(armPts.begin(), armPts.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
            const float maxR = armPts[static_cast<size_t>(std::lround(0.985 * (armPts.size() - 1)))].first;
            const int kBins = 16;
            std::array<Vec3, kBins> binCenter{};
            std::array<float, kBins> binRad{};
            std::array<bool, kBins> binValid{};
            for (int b = 0; b < kBins; ++b) {
                const float r0 = maxR * static_cast<float>(b) / static_cast<float>(kBins);
                const float r1 = maxR * static_cast<float>(b + 1) / static_cast<float>(kBins);
                std::vector<float> xs, ys, zs;
                for (const auto& [r, p] : armPts) {
                    if (r >= r0 && r <= r1) {
                        xs.push_back(p.x); ys.push_back(p.y); zs.push_back(p.z);
                    }
                }
                if (xs.size() >= 3) {
                    const Vec3 c(percentile(xs, 0.50f), percentile(ys, 0.50f), percentile(zs, 0.50f));
                    binCenter[static_cast<size_t>(b)] = c;
                    binValid[static_cast<size_t>(b)] = true;
                    std::vector<float> rads;
                    for (size_t k = 0; k < xs.size(); ++k) {
                        /* Re-evaluate radial spread around bin centre. */
                    }
                    float maxSpan = std::max(percentile(ys, 0.85f) - percentile(ys, 0.15f),
                                             percentile(zs, 0.85f) - percentile(zs, 0.15f));
                    binRad[static_cast<size_t>(b)] = clampf(0.55f * maxSpan, 0.014f * H, 0.065f * H);
                }
            }
            /* Fill any empty bin linearly between shoulder and outermost valid bin. */
            Vec3 lastValid = sh;
            for (int b = 0; b < kBins; ++b) {
                if (binValid[static_cast<size_t>(b)]) lastValid = binCenter[static_cast<size_t>(b)];
                else binCenter[static_cast<size_t>(b)] = lastValid;
            }
            auto sampleBin = [&](float u) -> Vec3 {
                if (u <= 0.0f) return sh;
                const float f = clampf(u, 0.0f, 1.0f) * static_cast<float>(kBins - 1);
                const int b0 = clampi(static_cast<int>(f), 0, kBins - 1);
                const int b1 = std::min(kBins - 1, b0 + 1);
                return binCenter[static_cast<size_t>(b0)].lerp(binCenter[static_cast<size_t>(b1)], f - static_cast<float>(b0));
            };
            a.upperMid = sh.lerp(sampleBin(0.43f), 0.52f);
            a.elbow    = sampleBin(0.43f);
            a.foreMid  = a.elbow.lerp(sampleBin(0.77f), 0.55f);
            a.wrist    = sampleBin(0.77f);
            a.deltoidR = std::max(0.036f * H, binRad[1] * 1.25f);
            a.upperR   = std::max(0.028f * H, binRad[3] * 1.15f);
            a.elbowR   = std::max(0.025f * H, binRad[6] * 1.15f);
            a.foreR    = std::max(0.022f * H, binRad[9] * 1.15f);
            a.wristR   = std::max(0.018f * H, binRad[12] * 1.35f);
            a.fingerR  = 0.0068f * H;
        }

        const Vec3 uDistal = (a.wrist - a.elbow).normalizedOr(
            Vec3(static_cast<float>(side) * 0.65f, -0.76f, 0.0f));
        Vec3 uAnterior = Vec3(0.0f, 0.0f, -1.0f) - uDistal * Vec3(0.0f, 0.0f, -1.0f).dot(uDistal);
        uAnterior = uAnterior.normalizedOr(Vec3(0.0f, 0.0f, -1.0f));

        /* Measure hand length and anterior-posterior breadth beyond the wrist. */
        float handLen = 0.105f * H;
        float handHalfZ = 0.024f * H;
        {
            std::vector<float> dProj, zProj;
            for (const auto& [r, p] : armPts) {
                (void)r;
                const Vec3 rel = p - a.wrist;
                const float dp = rel.dot(uDistal);
                if (dp >= 0.0f) {
                    dProj.push_back(dp);
                    zProj.push_back(rel.dot(uAnterior));
                }
            }
            if (dProj.size() >= 6) {
                handLen = clampf(percentile(dProj, 0.96f), 0.075f * H, 0.135f * H);
                handHalfZ = clampf(0.5f * (percentile(zProj, 0.92f) - percentile(zProj, 0.08f)),
                                   0.016f * H, 0.038f * H);
            }
        }

        /* Place 5 finger chains inside the hand volume (thumb at +uAnterior / -Z, pinky at -uAnterior / +Z). */
        static const float kSpread[5] = {+1.05f, +0.62f, +0.12f, -0.38f, -0.86f};
        static const float kBaseFrac[5] = {0.22f, 0.44f, 0.46f, 0.44f, 0.40f};
        static const float kTipFrac[5]  = {0.66f, 0.92f, 0.98f, 0.92f, 0.80f};
        for (int f = 0; f < 5; ++f) {
            const Vec3 lateral = uAnterior * (kSpread[f] * handHalfZ);
            const Vec3 mcp = a.wrist + uDistal * (handLen * kBaseFrac[f]) + lateral * ((f == 0) ? 0.72f : 0.85f);
            const Vec3 tip = a.wrist + uDistal * (handLen * kTipFrac[f]) + lateral;
            a.fingers[f][0] = mcp;
            a.fingers[f][1] = mcp.lerp(tip, 0.42f);
            a.fingers[f][2] = mcp.lerp(tip, 0.78f);
        }
        a.thumb00 = a.wrist.lerp(a.fingers[0][0], 0.55f);

        const Vec3 armAxis = (a.wrist - a.shoulder).normalizedOr(Vec3(static_cast<float>(side), -1.0f, 0.0f));
        a.angleDeg = degrees(std::acos(clampf(-armAxis.y, -1.0f, 1.0f)));
        return a;
    };

    ArmFit armL = fitArmSide(+1);
    ArmFit armR = fitArmSide(-1);

    /* Lightly symmetrise shoulder height when left & right bind poses match within 12 deg. */
    if (std::fabs(armL.angleDeg - armR.angleDeg) < 12.0f) {
        const float symShY = 0.5f * (armL.shoulder.y + armR.shoulder.y);
        const float symShX = 0.5f * (std::fabs(armL.shoulder.x) + std::fabs(armR.shoulder.x));
        armL.shoulder.y = armR.shoulder.y = symShY;
        armL.shoulder.x = +symShX;
        armR.shoulder.x = -symShX;
    }

    struct LegFit {
        Vec3 hip, knee, ankle, toe;
        float thighR = 0.075f, kneeR = 0.055f, ankleR = 0.045f, toeR = 0.036f;
    };

    auto fitLegSide = [&](int side) -> LegFit {
        LegFit l{};
        const SeedBranch footSeed = (side > 0) ? SEED_FOOT_L : SEED_FOOT_R;
        const SeedBranch otherFoot = (side > 0) ? SEED_FOOT_R : SEED_FOOT_L;

        auto legSlice = [&](float yLo, float yHi, Vec3 fallback, float* outRadius) -> Vec3 {
            std::vector<float> xs, zs;
            for (int gi = 0; gi < graph.groupCount; ++gi) {
                const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
                if (p.y < yLo || p.y > yHi) continue;
                if (static_cast<float>(side) * p.x < -0.01f * H) continue;
                if (geoDist[footSeed][static_cast<size_t>(gi)] > geoDist[otherFoot][static_cast<size_t>(gi)] * 1.05f) continue;
                if (geoDist[footSeed][static_cast<size_t>(gi)] > geoDist[SEED_HAND_L][static_cast<size_t>(gi)] &&
                    geoDist[footSeed][static_cast<size_t>(gi)] > geoDist[SEED_HAND_R][static_cast<size_t>(gi)]) continue;
                xs.push_back(p.x);
                zs.push_back(p.z);
            }
            if (xs.size() < 4) return fallback;
            if (outRadius) {
                const float rx = 0.5f * (percentile(xs, 0.90f) - percentile(xs, 0.10f));
                const float rz = 0.5f * (percentile(zs, 0.90f) - percentile(zs, 0.10f));
                *outRadius = clampf(0.55f * (rx + rz), 0.022f * H, 0.10f * H);
            }
            return Vec3(percentile(xs, 0.50f), 0.5f * (yLo + yHi), percentile(zs, 0.50f));
        };

        const float hipY = crotchY + 0.034f * H;
        const float kneeY = clampf(crotchY * 0.57f, 0.24f * H, 0.31f * H);
        const float ankleY = 0.052f * H;

        float rUpperThigh = 0.072f * H;
        const Vec3 upperThigh = legSlice(crotchY - 0.05f * H, crotchY - 0.01f * H,
                                         Vec3(static_cast<float>(side) * 0.058f * H, crotchY - 0.03f * H, zPelvis),
                                         &rUpperThigh);
        l.hip = Vec3(lerpf(upperThigh.x, static_cast<float>(side) * 0.055f * H, 0.35f), hipY,
                     lerpf(upperThigh.z, zPelvis, 0.5f));
        l.thighR = std::max(0.050f * H, rUpperThigh * 1.08f);

        l.knee = legSlice(kneeY - 0.022f * H, kneeY + 0.022f * H,
                          Vec3(l.hip.x, kneeY, l.hip.z), &l.kneeR);
        l.kneeR = std::max(0.038f * H, l.kneeR * 1.15f);

        l.ankle = legSlice(ankleY - 0.016f * H, ankleY + 0.020f * H,
                           Vec3(l.knee.x, ankleY, l.knee.z), &l.ankleR);
        l.ankleR = std::max(0.032f * H, l.ankleR * 1.35f);

        /* Toe ball sits near the anterior (-Z) third of the sole. */
        std::vector<float> footX, footZ;
        for (int gi = 0; gi < graph.groupCount; ++gi) {
            const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
            if (p.y > 0.038f * H || static_cast<float>(side) * p.x < -0.01f * H) continue;
            if (geoDist[footSeed][static_cast<size_t>(gi)] <= geoDist[otherFoot][static_cast<size_t>(gi)]) {
                footX.push_back(p.x);
                footZ.push_back(p.z);
            }
        }
        if (footZ.size() >= 4) {
            const float minFootZ = percentile(footZ, 0.06f);
            l.toe = Vec3(percentile(footX, 0.50f), 0.018f * H, lerpf(l.ankle.z, minFootZ, 0.65f));
        } else {
            l.toe = Vec3(l.ankle.x, 0.018f * H, l.ankle.z - 0.075f * H);
        }
        l.toeR = 0.032f * H;
        return l;
    };

    LegFit legL = fitLegSide(+1);
    LegFit legR = fitLegSide(-1);

    /* ---- 5. Assemble the canonical 71-joint AvatarForge hierarchy ---- */
    std::vector<Joint> joints;
    joints.reserve(71);
    auto addJoint = [&](const std::string& name, int parent, const Vec3& worldPos, float radius,
                        int flags = 0, int region = REGION_SKIN) -> int {
        Joint j;
        j.name = name;
        j.parent = parent;
        j.worldPosition = worldPos;
        j.restRotation = Quat::identity();
        j.restScale = Vec3(1.0f, 1.0f, 1.0f);
        j.restTranslation = (parent >= 0) ? (worldPos - joints[static_cast<size_t>(parent)].worldPosition) : worldPos;
        j.radius = std::max(0.008f, radius);
        j.flags = flags;
        j.bodyRegion = region;
        joints.push_back(j);
        return static_cast<int>(joints.size()) - 1;
    };

    const float pelvisY = crotchY + 0.042f * H;
    const float waistY  = lerpf(pelvisY, armpitY, 0.36f);
    const float underbustY = lerpf(waistY, armpitY, 0.52f);

    const int root   = addJoint("root", -1, Vec3(0.0f, 0.0f, 0.0f), 0.03f * H);
    const int hips   = addJoint("hips", root, Vec3(0.0f, pelvisY, zPelvis), waistHalfW * 0.85f);
    const int spine1 = addJoint("spine_01", hips, Vec3(0.0f, lerpf(pelvisY, waistY, 0.38f), lerpf(zPelvis, zWaist, 0.38f)), waistHalfW * 0.88f);
    const int spine2 = addJoint("spine_02", spine1, Vec3(0.0f, waistY, zWaist), waistHalfW * 0.92f);
    const int spine3 = addJoint("spine_03", spine2, Vec3(0.0f, underbustY, lerpf(zWaist, zChest, 0.55f)), chestHalfW * 0.88f);
    const int spine4 = addJoint("spine_04", spine3, Vec3(0.0f, lerpf(underbustY, armpitY, 0.60f), lerpf(zWaist, zChest, 0.85f)), chestHalfW * 0.90f);
    const int chest  = addJoint("chest", spine4, Vec3(0.0f, armpitY, zChest), chestHalfW * 0.95f);
    const int neck1  = addJoint("neck_01", chest, Vec3(0.0f, lerpf(neckBaseY, jawY, 0.35f), zNeck), 0.045f * H);
    const int neck2  = addJoint("neck_02", neck1, Vec3(0.0f, jawY - 0.008f * H, lerpf(zNeck, zHead, 0.5f)), 0.052f * H);
    const int head   = addJoint("head", neck2, Vec3(0.0f, headY, zHead), 0.088f * H);
    addJoint("jaw", head, Vec3(0.0f, jawY + 0.012f * H, zHead - 0.032f * H), 0.042f * H, AF_JOINT_FACE);
    addJoint("eye_L", head, Vec3(+0.019f * H, lerpf(jawY, H, 0.52f), zHead - 0.048f * H), 0.016f * H, AF_JOINT_FACE, REGION_EYE_L);
    addJoint("eye_R", head, Vec3(-0.019f * H, lerpf(jawY, H, 0.52f), zHead - 0.048f * H), 0.016f * H, AF_JOINT_FACE, REGION_EYE_R);

    static const char* const kFingerNames[5] = {"thumb", "index", "middle", "ring", "pinky"};
    for (int s = 0; s < 2; ++s) {
        const ArmFit& a = (s == 0) ? armL : armR;
        const std::string sfx = (s == 0) ? "_L" : "_R";
        const int clav     = addJoint("clavicle" + sfx, chest, a.clavicle, shoulderX * 0.52f);
        const int shoulder = addJoint("upperarm_01" + sfx, clav, a.shoulder, a.deltoidR);
        const int upperMid = addJoint("upperarm_02" + sfx, shoulder, a.upperMid, a.upperR);
        const int elbow    = addJoint("forearm_01" + sfx, upperMid, a.elbow, a.elbowR);
        const int foreMid  = addJoint("forearm_02" + sfx, elbow, a.foreMid, a.foreR);
        const int wrist    = addJoint("hand" + sfx, foreMid, a.wrist, a.wristR);
        addJoint("upperarm_twist" + sfx, shoulder, a.shoulder.lerp(a.elbow, 0.38f), a.upperR * 0.65f, AF_JOINT_TWIST);
        addJoint("forearm_twist" + sfx, elbow, a.elbow.lerp(a.wrist, 0.42f), a.foreR * 0.65f, AF_JOINT_TWIST);

        for (int f = 0; f < 5; ++f) {
            int parent = wrist;
            if (f == 0) {
                parent = addJoint("thumb_00" + sfx, wrist, a.thumb00, a.fingerR * 1.30f, AF_JOINT_FINGER);
            }
            for (int seg = 0; seg < 3; ++seg) {
                const std::string jname = std::string(kFingerNames[f]) + "_0" +
                                          std::to_string(seg + 1) + sfx;
                parent = addJoint(jname, parent, a.fingers[f][seg],
                                  a.fingerR * (1.30f - 0.14f * static_cast<float>(seg)), AF_JOINT_FINGER);
            }
        }
    }

    for (int s = 0; s < 2; ++s) {
        const LegFit& l = (s == 0) ? legL : legR;
        const std::string sfx = (s == 0) ? "_L" : "_R";
        const int thigh = addJoint("thigh" + sfx, hips, l.hip, l.thighR);
        const int knee  = addJoint("shin" + sfx, thigh, l.knee, l.kneeR);
        const int ankle = addJoint("foot" + sfx, knee, l.ankle, l.ankleR);
        addJoint("toe" + sfx, ankle, l.toe, l.toeR);
        addJoint("thigh_twist" + sfx, thigh, l.hip.lerp(l.knee, 0.45f), l.thighR * 0.62f, AF_JOINT_TWIST);
    }

    const int J = static_cast<int>(joints.size());
    std::vector<Mat4> inverseBind(static_cast<size_t>(J), Mat4::identity());
    for (int i = 0; i < J; ++i) {
        inverseBind[static_cast<size_t>(i)] = Mat4::translation(joints[static_cast<size_t>(i)].worldPosition * -1.0f);
    }

    /* ---- 6. Geodesic-gated bone capsule weights + 3-pass welded Laplacian smoothing ---- */
    enum BoneBranch : int {
        BR_TRUNK = 0, BR_HEAD = 1, BR_ARM_L = 2, BR_ARM_R = 3, BR_LEG_L = 4, BR_LEG_R = 5
    };
    std::vector<BoneBranch> jointBranch(static_cast<size_t>(J), BR_TRUNK);
    std::vector<bool> jointIsFinger(static_cast<size_t>(J), false);
    for (int i = 0; i < J; ++i) {
        const std::string& nm = joints[static_cast<size_t>(i)].name;
        jointIsFinger[static_cast<size_t>(i)] = (joints[static_cast<size_t>(i)].flags & AF_JOINT_FINGER) != 0;
        if (nm == "head" || nm == "neck_01" || nm == "neck_02" || nm == "jaw" || nm == "eye_L" || nm == "eye_R") {
            jointBranch[static_cast<size_t>(i)] = BR_HEAD;
        } else if (nm.size() > 2 && nm.substr(nm.size() - 2) == "_L") {
            if (nm.rfind("thigh", 0) == 0 || nm.rfind("shin", 0) == 0 || nm.rfind("foot", 0) == 0 || nm.rfind("toe", 0) == 0) {
                jointBranch[static_cast<size_t>(i)] = BR_LEG_L;
            } else if (nm != "clavicle_L") {
                jointBranch[static_cast<size_t>(i)] = BR_ARM_L;
            }
        } else if (nm.size() > 2 && nm.substr(nm.size() - 2) == "_R") {
            if (nm.rfind("thigh", 0) == 0 || nm.rfind("shin", 0) == 0 || nm.rfind("foot", 0) == 0 || nm.rfind("toe", 0) == 0) {
                jointBranch[static_cast<size_t>(i)] = BR_LEG_R;
            } else if (nm != "clavicle_R") {
                jointBranch[static_cast<size_t>(i)] = BR_ARM_R;
            }
        }
    }

    struct BoneSeg { int joint; Vec3 a, b; float ra, rb; };
    std::vector<BoneSeg> bones;
    std::vector<std::vector<int>> children(static_cast<size_t>(J));
    for (int i = 0; i < J; ++i) {
        const int p = joints[static_cast<size_t>(i)].parent;
        if (p >= 0) children[static_cast<size_t>(p)].push_back(i);
    }
    auto isTwistOrFace = [&](int i) {
        return (joints[static_cast<size_t>(i)].flags & (AF_JOINT_TWIST | AF_JOINT_FACE)) != 0;
    };
    for (int i = 0; i < J; ++i) {
        const Joint& j = joints[static_cast<size_t>(i)];
        if (j.parent < 0 || isTwistOrFace(i)) continue;
        const Vec3 a = j.worldPosition;
        int made = 0;
        for (int c : children[static_cast<size_t>(i)]) {
            if (isTwistOrFace(c)) continue;
            const Joint& cj = joints[static_cast<size_t>(c)];
            bones.push_back({i, a, cj.worldPosition, j.radius, cj.radius});
            ++made;
        }
        if (made > 0) continue;
        const Vec3 along = a - joints[static_cast<size_t>(j.parent)].worldPosition;
        if (j.name == "head") {
            bones.push_back({i, a, Vec3(a.x, std::max(a.y + 0.03f * H, H - 0.04f * H), a.z), j.radius, j.radius});
        } else if (j.name.rfind("toe", 0) == 0) {
            Vec3 fwd(along.x, 0.0f, along.z);
            fwd = fwd.normalizedOr(Vec3(0.0f, 0.0f, -1.0f));
            bones.push_back({i, a, a + fwd * std::max(0.035f * H, along.length() * 0.60f), j.radius, j.radius * 0.85f});
        } else {
            bones.push_back({i, a, a + along * 0.90f, j.radius, j.radius * 0.85f});
        }
    }

    /* Skeleton hop distance table (J x J). */
    std::vector<int> hops(static_cast<size_t>(J) * static_cast<size_t>(J), 1 << 20);
    for (int i = 0; i < J; ++i) {
        std::vector<int> dist(static_cast<size_t>(J), 1 << 20);
        std::vector<int> q{i};
        dist[static_cast<size_t>(i)] = 0;
        for (size_t qi = 0; qi < q.size(); ++qi) {
            const int u = q[qi];
            auto visit = [&](int nx) {
                if (nx < 0 || dist[static_cast<size_t>(nx)] <= dist[static_cast<size_t>(u)] + 1) return;
                dist[static_cast<size_t>(nx)] = dist[static_cast<size_t>(u)] + 1;
                q.push_back(nx);
            };
            visit(joints[static_cast<size_t>(u)].parent);
            for (int c : children[static_cast<size_t>(u)]) visit(c);
        }
        for (int k = 0; k < J; ++k) hops[static_cast<size_t>(i) * static_cast<size_t>(J) + static_cast<size_t>(k)] = dist[static_cast<size_t>(k)];
    }

    /* Compute raw dense weights per welded group so UV-seam twins share identical weights. */
    const int G = graph.groupCount;
    std::vector<float> denseWeights(static_cast<size_t>(G) * static_cast<size_t>(J), 0.0f);
    const float armLenL = std::max(0.15f * H, (armL.wrist - armL.shoulder).length());
    const float armLenR = std::max(0.15f * H, (armR.wrist - armR.shoulder).length());
    const float trunkToHandL = std::max(0.42f * H, geoDist[SEED_HAND_L][static_cast<size_t>(seedTrunk)]);
    const float trunkToHandR = std::max(0.42f * H, geoDist[SEED_HAND_R][static_cast<size_t>(seedTrunk)]);

    parallelFor(G, defaultThreadCount(), [&](int g0, int g1) {
        std::vector<float> nearU(static_cast<size_t>(J), 1e30f);
        for (int gi = g0; gi < g1; ++gi) {
            const Vec3 p = graph.groupPos[static_cast<size_t>(gi)];
            const float dTrunk = geoDist[SEED_TRUNK][static_cast<size_t>(gi)];
            const float dHead  = geoDist[SEED_HEAD][static_cast<size_t>(gi)];
            const float dHandL = geoDist[SEED_HAND_L][static_cast<size_t>(gi)];
            const float dHandR = geoDist[SEED_HAND_R][static_cast<size_t>(gi)];
            const float dFootL = geoDist[SEED_FOOT_L][static_cast<size_t>(gi)];
            const float dFootR = geoDist[SEED_FOOT_R][static_cast<size_t>(gi)];

            /* Posterior long-hair guard: hair strands connected to the cranium behind the shoulders
               stay anchored to head/neck/chest rather than tearing sideways with upperarm. */
            const bool isLongBackHair = (p.y > armpitY - 0.12f * H) &&
                                        (p.z > zChest + 0.015f * H) &&
                                        (dHead < std::min(dHandL, dHandR) * 0.68f) &&
                                        (dHead < dTrunk * 1.15f);
            const bool isHeadOrNeck = (p.y > neckBaseY + 0.01f * H) &&
                                      (std::fabs(p.x) < shoulderX * 0.80f) &&
                                      (dHead < dTrunk * 0.90f);
            const bool isCoreRibOrWaist = (std::fabs(p.x) < chestHalfW * 1.08f) &&
                                          (p.y < armpitY - 0.020f * H);

            const bool allowLegL = (p.x >= -0.002f * H) && (dFootL <= dFootR) &&
                                   (dFootL < dHandL) && (p.y < pelvisY + 0.08f * H);
            const bool allowLegR = (p.x <= +0.002f * H) && (dFootR <= dFootL) &&
                                   (dFootR < dHandR) && (p.y < pelvisY + 0.08f * H);
            const bool allowArmL = !isLongBackHair && !isHeadOrNeck && !isCoreRibOrWaist &&
                                   (p.x > 0.01f * H) && (dHandL < dHandR) && (dHandL < dFootL) &&
                                   (dTrunk + dHandL <= trunkToHandL + 0.22f * H);
            const bool allowArmR = !isLongBackHair && !isHeadOrNeck && !isCoreRibOrWaist &&
                                   (p.x < -0.01f * H) && (dHandR < dHandL) && (dHandR < dFootR) &&
                                   (dTrunk + dHandR <= trunkToHandR + 0.22f * H);
            const bool allowFingersL = allowArmL && ((p - armL.shoulder).length() > armLenL * 0.84f);
            const bool allowFingersR = allowArmR && ((p - armR.shoulder).length() > armLenR * 0.84f);

            std::fill(nearU.begin(), nearU.end(), 1e30f);
            int primary = -1;
            float primaryU = 1e30f;

            for (const BoneSeg& b : bones) {
                const BoneBranch br = jointBranch[static_cast<size_t>(b.joint)];
                if (br == BR_LEG_L && !allowLegL) continue;
                if (br == BR_LEG_R && !allowLegR) continue;
                if (br == BR_ARM_L && !allowArmL) continue;
                if (br == BR_ARM_R && !allowArmR) continue;
                if (jointIsFinger[static_cast<size_t>(b.joint)]) {
                    if (br == BR_ARM_L && !allowFingersL) continue;
                    if (br == BR_ARM_R && !allowFingersR) continue;
                }

                float t = 0.0f;
                const float d = pointSegDist(p, b.a, b.b, &t);
                const float r = std::max(0.006f, lerpf(b.ra, b.rb, t));
                const float u = d / r;
                if (u < nearU[static_cast<size_t>(b.joint)]) nearU[static_cast<size_t>(b.joint)] = u;
                if (u < primaryU) { primaryU = u; primary = b.joint; }
            }

            float* dst = &denseWeights[static_cast<size_t>(gi) * static_cast<size_t>(J)];
            if (primary < 0) {
                dst[hips] = 1.0f;
                continue;
            }
            float sum = 0.0f;
            for (int j = 0; j < J; ++j) {
                if (nearU[static_cast<size_t>(j)] >= 1e29f) continue;
                if (hops[static_cast<size_t>(primary) * static_cast<size_t>(J) + static_cast<size_t>(j)] > 3) continue;
                const float u = nearU[static_cast<size_t>(j)];
                const float w = std::exp(-4.2f * u) / (0.045f + u * u);
                if (w > 1e-5f) {
                    dst[j] = w;
                    sum += w;
                }
            }
            if (sum > 1e-8f) {
                const float inv = 1.0f / sum;
                for (int j = 0; j < J; ++j) dst[j] *= inv;
            } else {
                dst[primary] = 1.0f;
            }
        }
    });

    /* 3 passes of welded-surface Laplacian smoothing for crease-free shoulder/elbow/hip/knee deformation. */
    std::vector<float> nextWeights(denseWeights.size(), 0.0f);
    for (int pass = 0; pass < 3; ++pass) {
        parallelFor(G, defaultThreadCount(), [&](int g0, int g1) {
            for (int gi = g0; gi < g1; ++gi) {
                const float* cur = &denseWeights[static_cast<size_t>(gi) * static_cast<size_t>(J)];
                float* out = &nextWeights[static_cast<size_t>(gi) * static_cast<size_t>(J)];
                const auto& nbrs = graph.adj[static_cast<size_t>(gi)];
                if (nbrs.empty()) {
                    std::memcpy(out, cur, static_cast<size_t>(J) * sizeof(float));
                    continue;
                }
                float wNbrTotal = 0.0f;
                for (int j = 0; j < J; ++j) out[j] = 0.0f;
                const Vec3& pCur = graph.groupPos[static_cast<size_t>(gi)];
                const bool curLegLeft = geoDist[SEED_FOOT_L][static_cast<size_t>(gi)] <=
                                        geoDist[SEED_FOOT_R][static_cast<size_t>(gi)];
                for (const auto& [nb, edgeLen] : nbrs) {
                    const Vec3& pNb = graph.groupPos[static_cast<size_t>(nb)];
                    /* Guard against stray cross-thigh/boot bridges on AI-generated meshes below the crotch. */
                    if (pCur.y < crotchY - 0.005f * H && pNb.y < crotchY - 0.005f * H) {
                        const bool nbLegLeft = geoDist[SEED_FOOT_L][static_cast<size_t>(nb)] <=
                                               geoDist[SEED_FOOT_R][static_cast<size_t>(nb)];
                        if (curLegLeft != nbLegLeft || (pCur.x * pNb.x < -1e-5f)) continue;
                    }
                    const float invEdge = 1.0f / std::max(5e-4f, edgeLen);
                    wNbrTotal += invEdge;
                    const float* nbW = &denseWeights[static_cast<size_t>(nb) * static_cast<size_t>(J)];
                    for (int j = 0; j < J; ++j) out[j] += nbW[j] * invEdge;
                }
                if (wNbrTotal <= 1e-8f) {
                    std::memcpy(out, cur, static_cast<size_t>(J) * sizeof(float));
                    continue;
                }
                float sum = 0.0f;
                const float alpha = 0.35f;
                const float invNbr = (wNbrTotal > 1e-8f) ? (alpha / wNbrTotal) : 0.0f;
                for (int j = 0; j < J; ++j) {
                    out[j] = (1.0f - alpha) * cur[j] + out[j] * invNbr;
                    sum += out[j];
                }
                if (sum > 1e-8f) {
                    const float inv = 1.0f / sum;
                    for (int j = 0; j < J; ++j) out[j] *= inv;
                } else {
                    out[hips] = 1.0f;
                }
            }
        });
        denseWeights.swap(nextWeights);
    }

    /* Post-smoothing anatomical branch guard: prevent opposite-limb or posterior-hair bleed
       introduced across midline / shoulder seams by Laplacian diffusion. */
    for (int gi = 0; gi < G; ++gi) {
        const Vec3& p = graph.groupPos[static_cast<size_t>(gi)];
        const float dTrunk = geoDist[SEED_TRUNK][static_cast<size_t>(gi)];
        const float dHead  = geoDist[SEED_HEAD][static_cast<size_t>(gi)];
        const float dHandL = geoDist[SEED_HAND_L][static_cast<size_t>(gi)];
        const float dHandR = geoDist[SEED_HAND_R][static_cast<size_t>(gi)];
        const float dFootL = geoDist[SEED_FOOT_L][static_cast<size_t>(gi)];
        const float dFootR = geoDist[SEED_FOOT_R][static_cast<size_t>(gi)];
        const bool isBackHair = (p.y > armpitY - 0.12f * H) &&
                                (p.z > zChest + 0.015f * H) &&
                                (dHead < std::min(dHandL, dHandR) * 0.68f) &&
                                (dHead < dTrunk * 1.15f);
        float* row = &denseWeights[static_cast<size_t>(gi) * static_cast<size_t>(J)];
        bool modified = false;
        for (int j = 0; j < J; ++j) {
            if (row[j] <= 0.0f) continue;
            const BoneBranch br = jointBranch[static_cast<size_t>(j)];
            if (br == BR_LEG_R && (p.x > +0.006f * H || (p.y < crotchY && dFootL < dFootR))) {
                row[j] = 0.0f; modified = true;
            } else if (br == BR_LEG_L && (p.x < -0.006f * H || (p.y < crotchY && dFootR < dFootL))) {
                row[j] = 0.0f; modified = true;
            } else if (br == BR_ARM_R && (p.x > +0.008f * H || isBackHair)) {
                row[j] = 0.0f; modified = true;
            } else if (br == BR_ARM_L && (p.x < -0.008f * H || isBackHair)) {
                row[j] = 0.0f; modified = true;
            }
        }
        if (modified) {
            float sum = 0.0f;
            for (int j = 0; j < J; ++j) sum += row[j];
            if (sum > 1e-8f) {
                const float inv = 1.0f / sum;
                for (int j = 0; j < J; ++j) row[j] *= inv;
            } else {
                row[hips] = 1.0f;
            }
        }
    }

    /* Extract top-4 normalised weights per welded group and copy to every vertex. */
    std::vector<SkinWeights> groupTop4(static_cast<size_t>(G));
    for (int gi = 0; gi < G; ++gi) {
        const float* row = &denseWeights[static_cast<size_t>(gi) * static_cast<size_t>(J)];
        std::array<std::pair<float, int>, 4> top{{{0.0f, hips}, {0.0f, 0}, {0.0f, 0}, {0.0f, 0}}};
        for (int j = 0; j < J; ++j) {
            const float w = row[j];
            if (w <= top[3].first) continue;
            top[3] = {w, j};
            for (int k = 3; k > 0 && top[k].first > top[k - 1].first; --k) {
                std::swap(top[k], top[k - 1]);
            }
        }
        float sum = top[0].first + top[1].first + top[2].first + top[3].first;
        SkinWeights sw{};
        if (sum > 1e-6f) {
            const float inv = 1.0f / sum;
            for (int k = 0; k < 4; ++k) {
                if (top[static_cast<size_t>(k)].first * inv >= 1e-4f) {
                    sw.joints[static_cast<size_t>(k)] = static_cast<uint16_t>(top[static_cast<size_t>(k)].second);
                    sw.weights[static_cast<size_t>(k)] = top[static_cast<size_t>(k)].first * inv;
                } else {
                    sw.joints[static_cast<size_t>(k)] = 0;
                    sw.weights[static_cast<size_t>(k)] = 0.0f;
                }
            }
            /* Renormalise after zeroing sub-1e-4 tail so sum == 1.0f exactly. */
            const float s2 = sw.weights[0] + sw.weights[1] + sw.weights[2] + sw.weights[3];
            if (s2 > 1e-6f) {
                for (int k = 0; k < 4; ++k) sw.weights[static_cast<size_t>(k)] /= s2;
            } else {
                sw.joints = {static_cast<uint16_t>(hips), 0, 0, 0};
                sw.weights = {1.0f, 0.0f, 0.0f, 0.0f};
            }
        } else {
            sw.joints = {static_cast<uint16_t>(hips), 0, 0, 0};
            sw.weights = {1.0f, 0.0f, 0.0f, 0.0f};
        }
        groupTop4[static_cast<size_t>(gi)] = sw;
    }

    std::vector<SkinWeights> vertexWeights(V);
    for (size_t vi = 0; vi < V; ++vi) {
        const SkinWeights& sw = groupTop4[static_cast<size_t>(graph.groupOfVertex[vi])];
        vertexWeights[vi] = sw;
        for (int k = 0; k < 4; ++k) {
            verts[vi].joints[k]  = sw.joints[static_cast<size_t>(k)];
            verts[vi].weights[k] = sw.weights[static_cast<size_t>(k)];
        }
    }

    if (!outRig->restore(std::move(joints), std::move(inverseBind), std::move(vertexWeights))) {
        if (outError) *outError = "autorig: skeleton hierarchy failed validation";
        return false;
    }
    outRig->setAutoRigAlign(true);

    if (outReport) {
        outReport->joint_count = outRig->jointCount();
        outReport->detected_height_m = rawHeight;
        outReport->applied_scale = appliedScale;
        outReport->left_arm_angle_deg = armL.angleDeg;
        outReport->right_arm_angle_deg = armR.angleDeg;
        outReport->flipped_facing_z = flippedFacingZ;
        outReport->converted_z_up = convertedZUp;
        const float meanArm = 0.5f * (armL.angleDeg + armR.angleDeg);
        const char* label = (meanArm >= 68.0f) ? "T-pose" : ((meanArm >= 22.0f) ? "A-pose" : "Relaxed");
        std::snprintf(outReport->pose_label, sizeof(outReport->pose_label), "%s", label);
    }
    (void)spine4;
    return true;
}

} // namespace af

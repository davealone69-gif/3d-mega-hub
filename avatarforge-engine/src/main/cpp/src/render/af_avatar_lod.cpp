/*
 * Deterministic index-only clustering for the single-avatar render path, plus the rest-pose
 * surface-area measurement each level needs for screen-space LOD selection (af_lod_select.h).
 */
#include "af_avatar_lod.h"

#include <algorithm>
#include <cmath>
#include <climits>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace af {
namespace {

/*
 * Sums the areas of the triangles an index range selects, from the rest-pose positions.
 *
 * This is a measurement of the level as built, not an estimate from its bounding box: a bbox says
 * nothing about how much surface is folded inside it, and the whole point of the number is to
 * relate triangle size to pixel size. Returns false -- and leaves *outAreaM2 untouched -- when an
 * index is out of range or a coordinate is not finite, so a caller can never report an area it did
 * not actually measure.
 */
bool measureIndexRangeAreaM2(const af_vertex* vertices, size_t vertexCount,
                             const uint32_t* indices, size_t first, size_t count,
                             float* outAreaM2) {
    if (!vertices || !indices || !outAreaM2) return false;
    if (count % 3 != 0) return false;
    if (first > std::numeric_limits<size_t>::max() - count) return false;
    double area = 0.0;
    for (size_t t = first; t + 2 < first + count; t += 3) {
        const uint32_t i0 = indices[t], i1 = indices[t + 1], i2 = indices[t + 2];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) return false;
        const float* a = vertices[i0].pos;
        const float* b = vertices[i1].pos;
        const float* c = vertices[i2].pos;
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(a[axis]) || !std::isfinite(b[axis]) || !std::isfinite(c[axis])) {
                return false;
            }
        }
        const double ux = double(b[0]) - double(a[0]);
        const double uy = double(b[1]) - double(a[1]);
        const double uz = double(b[2]) - double(a[2]);
        const double vx = double(c[0]) - double(a[0]);
        const double vy = double(c[1]) - double(a[1]);
        const double vz = double(c[2]) - double(a[2]);
        const double cx = uy * vz - uz * vy;
        const double cy = uz * vx - ux * vz;
        const double cz = ux * vy - uy * vx;
        area += 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    if (!std::isfinite(area) || area < 0.0) return false;
    *outAreaM2 = static_cast<float>(area);
    return true;
}

/* Mobile-first simplification targets: approximately 20% and 8% of source triangles for general
   surface submeshes (well within the [5%, 100%] screen-density policy band while keeping smooth
   curved limbs). Hair, lash, hair-card, and facial detail submeshes carry silhouettes made of
   many narrow shapes rather than smooth sheets, so those regions keep higher fractions. */
constexpr float kLodFractions[2] = {0.20f, 0.08f};
constexpr float kFibreLodFractions[2] = {0.55f, 0.28f};
constexpr float kDetailLodFractions[2] = {0.75f, 0.50f};

constexpr int32_t kRegionEyeL     = 1;
constexpr int32_t kRegionEyeR     = 2;
constexpr int32_t kRegionTeeth    = 3;
constexpr int32_t kRegionLips     = 5;
constexpr int32_t kRegionHair     = 6;
constexpr int32_t kRegionLash     = 7;
constexpr int32_t kRegionCorneaL  = 13;
constexpr int32_t kRegionCorneaR  = 14;
constexpr int32_t kRegionHairCard = 15;

float lodFractionForRegion(int32_t region, size_t pass) {
    if (region == kRegionHair || region == kRegionLash || region == kRegionHairCard) {
        return kFibreLodFractions[pass];
    }
    if (region == kRegionEyeL || region == kRegionEyeR ||
        region == kRegionCorneaL || region == kRegionCorneaR ||
        region == kRegionLips || region == kRegionTeeth) {
        return kDetailLodFractions[pass];
    }
    return kLodFractions[pass];
}

struct EdgeKey {
    uint32_t a;
    uint32_t b;
    bool operator==(const EdgeKey& other) const { return a == other.a && b == other.b; }
};

struct EdgeHash {
    size_t operator()(const EdgeKey& edge) const {
        const uint64_t key = (static_cast<uint64_t>(edge.a) << 32) | edge.b;
        return static_cast<size_t>(key ^ (key >> 33));
    }
};

struct EdgeIncidence {
    int32_t firstFace = -1;
    uint32_t count = 0;
};

struct UnorderedTriKey {
    uint32_t v[3];
    bool operator==(const UnorderedTriKey& other) const {
        return v[0] == other.v[0] && v[1] == other.v[1] && v[2] == other.v[2];
    }
};

struct UnorderedTriHash {
    size_t operator()(const UnorderedTriKey& triangle) const {
        uint64_t x = (static_cast<uint64_t>(triangle.v[0]) << 32) | triangle.v[1];
        x ^= static_cast<uint64_t>(triangle.v[2]) + 0x9e3779b97f4a7c15ull + (x << 6) + (x >> 2);
        return static_cast<size_t>(x ^ (x >> 32));
    }
};

/* Pure spatial + chart-component cluster key for strictly interior manifold vertices.
   Boundary / UV-seam vertices are pinned to themselves so adjacent UV islands never separate,
   and omitting quantized bone-weight bins prevents tearing contour-ring cracks across limbs. */
struct ClusterKey {
    int32_t chart;
    int32_t x, y, z;

    bool operator==(const ClusterKey& other) const {
        return chart == other.chart && x == other.x && y == other.y && z == other.z;
    }
};

struct ClusterHash {
    size_t operator()(const ClusterKey& key) const {
        uint64_t h = static_cast<uint32_t>(key.chart);
        auto mix = [&h](uint64_t value) {
            h ^= value + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        };
        mix(static_cast<uint32_t>(key.x));
        mix(static_cast<uint32_t>(key.y));
        mix(static_cast<uint32_t>(key.z));
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

int32_t findRoot(std::vector<int32_t>* parent, int32_t value) {
    int32_t root = value;
    while ((*parent)[static_cast<size_t>(root)] != root) {
        root = (*parent)[static_cast<size_t>(root)];
    }
    while ((*parent)[static_cast<size_t>(value)] != value) {
        const int32_t next = (*parent)[static_cast<size_t>(value)];
        (*parent)[static_cast<size_t>(value)] = root;
        value = next;
    }
    return root;
}

void join(std::vector<int32_t>* parent, int32_t a, int32_t b) {
    a = findRoot(parent, a);
    b = findRoot(parent, b);
    if (a != b) (*parent)[static_cast<size_t>(std::max(a, b))] = std::min(a, b);
}

bool finitePosition(const af_vertex& vertex) {
    return std::isfinite(vertex.pos[0]) && std::isfinite(vertex.pos[1]) && std::isfinite(vertex.pos[2]);
}

ClusterKey makeKey(const af_vertex& vertex, int32_t chart, const float lo[3],
                   const float invCell[3], int cells) {
    ClusterKey key{};
    key.chart = chart;
    for (int axis = 0; axis < 3; ++axis) {
        const float relative = std::max(0.0f, vertex.pos[axis] - lo[axis]);
        const float quantized = relative * invCell[axis];
        const int coordinate = std::isfinite(quantized) ? static_cast<int>(quantized) : 0;
        const int bounded = std::max(0, std::min(cells, coordinate));
        if (axis == 0) key.x = bounded;
        else if (axis == 1) key.y = bounded;
        else key.z = bounded;
    }
    return key;
}

/*
 * Watertight simplicial clustering for one submesh:
 *   1. Every vertex incident to a boundary / UV-seam / non-manifold edge (incidence != 2) or a
 *      pinch point between charts is PINNED to itself (remap(v) = v), locking all UV chart seams
 *      and garment hems vertex-for-vertex with zero cracks.
 *   2. Interior manifold vertices map via a single-valued chart+voxel key to the cluster member
 *      closest to the cluster's 3D centroid, avoiding both bone-weight contour tears and arbitrary
 *      voxel-corner snapping.
 *   3. Opposite-winding folded triangle pairs cancel so exact oriented boundary homology is kept.
 */
std::vector<uint32_t> simplifySubmesh(const af_vertex* vertices, size_t vertexCount,
                                      const uint32_t* indices, size_t first, size_t count,
                                      float fraction) {
    std::vector<uint32_t> source(indices + first, indices + first + count);
    const size_t triangleCount = count / 3;
    if (triangleCount < 8 || fraction <= 0.0f || fraction >= 1.0f) return source;
    for (uint32_t index : source) if (index >= vertexCount) return source;

    std::vector<int32_t> parent(triangleCount);
    for (size_t i = 0; i < triangleCount; ++i) parent[i] = static_cast<int32_t>(i);
    std::unordered_map<EdgeKey, EdgeIncidence, EdgeHash> edgeMap;
    edgeMap.reserve(count);
    for (size_t face = 0; face < triangleCount; ++face) {
        const uint32_t* tri = &source[face * 3];
        for (int edge = 0; edge < 3; ++edge) {
            uint32_t a = tri[edge];
            uint32_t b = tri[(edge + 1) % 3];
            if (a > b) std::swap(a, b);
            EdgeIncidence& inc = edgeMap[EdgeKey{a, b}];
            if (inc.count == 0) {
                inc.firstFace = static_cast<int32_t>(face);
            } else if (inc.count == 1) {
                join(&parent, static_cast<int32_t>(face), inc.firstFace);
            }
            ++inc.count;
        }
    }

    std::unordered_map<int32_t, int32_t> chartIds;
    std::vector<int32_t> charts(triangleCount);
    for (size_t face = 0; face < triangleCount; ++face) {
        const int32_t root = findRoot(&parent, static_cast<int32_t>(face));
        auto it = chartIds.emplace(root, static_cast<int32_t>(chartIds.size()));
        charts[face] = it.first->second;
    }

    struct LocalVertInfo {
        int32_t chart = -1;
        bool pinned = false;
    };
    std::unordered_map<uint32_t, LocalVertInfo> localVerts;
    localVerts.reserve(triangleCount + 16);

    float lo[3] = {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
                   std::numeric_limits<float>::infinity()};
    float hi[3] = {-std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                   -std::numeric_limits<float>::infinity()};

    for (size_t face = 0; face < triangleCount; ++face) {
        const int32_t fc = charts[face];
        for (int corner = 0; corner < 3; ++corner) {
            const uint32_t vIdx = source[face * 3 + static_cast<size_t>(corner)];
            const af_vertex& vertex = vertices[vIdx];
            if (!finitePosition(vertex)) return source;
            for (int axis = 0; axis < 3; ++axis) {
                lo[axis] = std::min(lo[axis], vertex.pos[axis]);
                hi[axis] = std::max(hi[axis], vertex.pos[axis]);
            }
            LocalVertInfo& info = localVerts[vIdx];
            if (info.chart < 0) info.chart = fc;
            else if (info.chart != fc) info.pinned = true; /* bowtie / pinch vertex across charts */
        }
    }

    /* Pin every vertex on any boundary / UV-split / non-manifold edge (incidence != 2). */
    for (const auto& kv : edgeMap) {
        if (kv.second.count != 2) {
            localVerts[kv.first.a].pinned = true;
            localVerts[kv.first.b].pinned = true;
        }
    }

    const size_t target = std::max<size_t>(1, static_cast<size_t>(triangleCount * fraction));
    const int cells = std::max(2, std::min(1024,
        static_cast<int>(std::sqrt(static_cast<double>(target) * 0.5))));
    float invCell[3] = {};
    for (int axis = 0; axis < 3; ++axis) {
        const float extent = hi[axis] - lo[axis];
        invCell[axis] = extent > 1e-8f ? static_cast<float>(cells) / extent : 0.0f;
    }

    struct ClusterAccum {
        double sumX = 0.0, sumY = 0.0, sumZ = 0.0;
        uint32_t count = 0;
        uint32_t bestVertex = 0;
        double bestDistSq = std::numeric_limits<double>::infinity();
    };
    std::unordered_map<ClusterKey, ClusterAccum, ClusterHash> clusters;
    clusters.reserve(localVerts.size());

    for (const auto& kv : localVerts) {
        if (kv.second.pinned) continue;
        const af_vertex& v = vertices[kv.first];
        ClusterAccum& acc = clusters[makeKey(v, kv.second.chart, lo, invCell, cells)];
        acc.sumX += v.pos[0];
        acc.sumY += v.pos[1];
        acc.sumZ += v.pos[2];
        ++acc.count;
    }

    for (const auto& kv : localVerts) {
        if (kv.second.pinned) continue;
        const uint32_t vIdx = kv.first;
        const af_vertex& v = vertices[vIdx];
        ClusterAccum& acc = clusters[makeKey(v, kv.second.chart, lo, invCell, cells)];
        if (acc.count == 0) continue;
        const double invN = 1.0 / static_cast<double>(acc.count);
        const double dx = double(v.pos[0]) - acc.sumX * invN;
        const double dy = double(v.pos[1]) - acc.sumY * invN;
        const double dz = double(v.pos[2]) - acc.sumZ * invN;
        const double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < acc.bestDistSq || (d2 == acc.bestDistSq && vIdx < acc.bestVertex)) {
            acc.bestDistSq = d2;
            acc.bestVertex = vIdx;
        }
    }

    std::unordered_map<uint32_t, uint32_t> remap;
    remap.reserve(localVerts.size());
    for (const auto& kv : localVerts) {
        const uint32_t vIdx = kv.first;
        if (kv.second.pinned) {
            remap[vIdx] = vIdx;
        } else {
            const auto it = clusters.find(makeKey(vertices[vIdx], kv.second.chart, lo, invCell, cells));
            remap[vIdx] = (it != clusters.end() && it->second.count > 0) ? it->second.bestVertex : vIdx;
        }
    }

    struct OrientedAccum {
        uint32_t posOrder[3] = {0, 0, 0};
        int32_t netSign = 0;
        size_t firstOrder = 0;
    };
    std::unordered_map<UnorderedTriKey, OrientedAccum, UnorderedTriHash> emitted;
    emitted.reserve(triangleCount);

    for (size_t face = 0; face < triangleCount; ++face) {
        const uint32_t m0 = remap[source[face * 3 + 0]];
        const uint32_t m1 = remap[source[face * 3 + 1]];
        const uint32_t m2 = remap[source[face * 3 + 2]];
        if (m0 == m1 || m1 == m2 || m0 == m2) continue;

        /* Sort vertices to form canonical unordered key and track permutation parity (+1 / -1)
           so folded opposite-orientation pairs (A,B,C) + (A,C,B) cancel without leaving flaps. */
        uint32_t s[3] = {m0, m1, m2};
        int swaps = 0;
        if (s[0] > s[1]) { std::swap(s[0], s[1]); ++swaps; }
        if (s[1] > s[2]) { std::swap(s[1], s[2]); ++swaps; }
        if (s[0] > s[1]) { std::swap(s[0], s[1]); ++swaps; }
        const int32_t sign = (swaps % 2 == 0) ? 1 : -1;

        const UnorderedTriKey ukey{{s[0], s[1], s[2]}};
        auto [it, inserted] = emitted.emplace(ukey, OrientedAccum{});
        if (inserted) {
            it->second.posOrder[0] = s[0];
            it->second.posOrder[1] = s[1];
            it->second.posOrder[2] = s[2];
            it->second.firstOrder = face;
        }
        it->second.netSign += sign;
    }

    struct OrderedTri {
        size_t order;
        uint32_t v[3];
    };
    std::vector<OrderedTri> kept;
    kept.reserve(emitted.size());
    for (const auto& kv : emitted) {
        if (kv.second.netSign == 0) continue;
        OrderedTri tri{};
        tri.order = kv.second.firstOrder;
        tri.v[0] = kv.second.posOrder[0];
        if (kv.second.netSign > 0) {
            tri.v[1] = kv.second.posOrder[1];
            tri.v[2] = kv.second.posOrder[2];
        } else {
            tri.v[1] = kv.second.posOrder[2];
            tri.v[2] = kv.second.posOrder[1];
        }
        kept.push_back(tri);
    }
    std::sort(kept.begin(), kept.end(), [](const OrderedTri& a, const OrderedTri& b) {
        return a.order < b.order;
    });

    std::vector<uint32_t> simplified;
    simplified.reserve(kept.size() * 3);
    for (const OrderedTri& tri : kept) {
        simplified.push_back(tri.v[0]);
        simplified.push_back(tri.v[1]);
        simplified.push_back(tri.v[2]);
    }

    /* Keep a usable source submesh if clustering collapses too much or makes no progress. */
    if (simplified.size() < 3 || simplified.size() >= source.size()) return source;
    return simplified;
}

} /* namespace */

void AvatarLodSet::clear() {
    indices_.clear();
    levels_.clear();
    levelAreaM2_.clear();
    areasValid_ = false;
}

const AvatarLodLevel& AvatarLodSet::level(int index) const {
    static const AvatarLodLevel empty{};
    if (index < 0 || static_cast<size_t>(index) >= levels_.size()) return empty;
    return levels_[static_cast<size_t>(index)];
}

int AvatarLodSet::triangleCount(int index) const {
    return static_cast<int>(level(index).indexCount / 3);
}

float AvatarLodSet::surfaceAreaM2(int index) const {
    if (!areasValid_ || index < 0 || static_cast<size_t>(index) >= levelAreaM2_.size()) return 0.0f;
    return levelAreaM2_[static_cast<size_t>(index)];
}

float AvatarLodSet::meanTriangleAreaM2(int index) const {
    const int triangles = triangleCount(index);
    if (!areasValid_ || triangles <= 0) return 0.0f;
    const float area = surfaceAreaM2(index);
    if (!(area > 0.0f)) return 0.0f;
    return area / static_cast<float>(triangles);
}

bool AvatarLodSet::build(const af_vertex* restVertices, size_t vertexCount,
                         const uint32_t* sourceIndices, size_t indexCount,
                         const af_submesh* submeshes, size_t submeshCount) {
    clear();
    try {
        if ((vertexCount > 0 && !restVertices) || (indexCount > 0 && !sourceIndices) ||
            indexCount % 3 != 0 || indexCount > std::numeric_limits<uint32_t>::max()) return false;

        std::vector<af_submesh> fallback;
        if (submeshCount == 0 || !submeshes) {
            af_submesh all{};
            all.vertex_offset = 0;
            all.vertex_count = static_cast<int32_t>(std::min<size_t>(vertexCount, INT32_MAX));
            all.index_offset = 0;
            all.index_count = static_cast<int32_t>(std::min<size_t>(indexCount, INT32_MAX));
            fallback.push_back(all);
            submeshes = fallback.data();
            submeshCount = fallback.size();
        }
        if (submeshCount > static_cast<size_t>(INT32_MAX)) return false;

        std::vector<uint8_t> covered(indexCount, 0);
        for (size_t i = 0; i < submeshCount; ++i) {
            const af_submesh& submesh = submeshes[i];
            if (submesh.index_offset < 0 || submesh.index_count < 0 || submesh.index_count % 3 != 0) return false;
            const size_t first = static_cast<size_t>(submesh.index_offset);
            const size_t count = static_cast<size_t>(submesh.index_count);
            if (first > indexCount || count > indexCount - first) return false;
            for (size_t k = first; k < first + count; ++k) {
                if (covered[k]) return false;
                covered[k] = 1;
            }
        }
        if (std::find(covered.begin(), covered.end(), uint8_t{0}) != covered.end()) return false;
        for (size_t i = 0; i < indexCount; ++i) if (sourceIndices[i] >= vertexCount) return false;

        AvatarLodLevel full;
        full.firstIndex = 0;
        full.indexCount = static_cast<uint32_t>(indexCount);
        full.submeshes.resize(submeshCount);
        if (indexCount > 0) indices_.assign(sourceIndices, sourceIndices + indexCount);
        for (size_t i = 0; i < submeshCount; ++i) {
            full.submeshes[i] = AvatarLodRange{static_cast<uint32_t>(submeshes[i].index_offset),
                                               static_cast<uint32_t>(submeshes[i].index_count)};
        }
        levels_.push_back(std::move(full));
        if (indexCount == 0 || vertexCount == 0) return true;

        for (size_t pass = 0; pass < 2; ++pass) {
            AvatarLodLevel candidate;
            candidate.firstIndex = static_cast<uint32_t>(indices_.size());
            candidate.submeshes.resize(submeshCount);
            std::vector<std::vector<uint32_t>> simplifiedSubmeshes(submeshCount);
            size_t candidateCount = 0;
            for (size_t i = 0; i < submeshCount; ++i) {
                const size_t first = static_cast<size_t>(submeshes[i].index_offset);
                const size_t count = static_cast<size_t>(submeshes[i].index_count);
                const float fraction = lodFractionForRegion(submeshes[i].region, pass);
                simplifiedSubmeshes[i] = simplifySubmesh(restVertices, vertexCount, sourceIndices,
                                                           first, count, fraction);
                candidateCount += simplifiedSubmeshes[i].size();
            }
            if (candidateCount >= levels_.back().indexCount || candidateCount == 0 ||
                indices_.size() + candidateCount > std::numeric_limits<uint32_t>::max()) continue;

            size_t offset = indices_.size();
            for (size_t i = 0; i < submeshCount; ++i) {
                const auto& data = simplifiedSubmeshes[i];
                candidate.submeshes[i] = AvatarLodRange{static_cast<uint32_t>(offset),
                                                        static_cast<uint32_t>(data.size())};
                indices_.insert(indices_.end(), data.begin(), data.end());
                offset += data.size();
            }
            candidate.indexCount = static_cast<uint32_t>(candidateCount);
            levels_.push_back(std::move(candidate));
        }

        /* Measure every level's rest-pose surface area while the source geometry is still in hand.
           The renderer uses these to pick a level from the size its triangles land on the screen
           (af_lod_select.h). A level whose area cannot be measured makes the whole set unusable for
           screen-space selection: the renderer would have to compare a measured level against an
           unmeasured one, so it is told "no areas" instead and keeps its existing behaviour. */
        std::vector<float> areas;
        areas.reserve(levels_.size());
        bool measured = true;
        for (const AvatarLodLevel& item : levels_) {
            float area = 0.0f;
            if (!measureIndexRangeAreaM2(restVertices, vertexCount, indices_.data(),
                                         item.firstIndex, item.indexCount, &area)) {
                measured = false;
                break;
            }
            areas.push_back(area);
        }
        if (measured) {
            levelAreaM2_ = std::move(areas);
            areasValid_ = true;
        }
        return true;
    } catch (...) {
        /* A renderer allocation failure must degrade to the exact source index stream, not escape
           across the C/JNI boundary and terminate the host or app. */
        clear();
        return false;
    }
}

} /* namespace af */

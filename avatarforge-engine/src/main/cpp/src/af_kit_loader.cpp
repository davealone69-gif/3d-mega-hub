/*
 * af_kit_loader.cpp -- AFHKIT01 decoder and engine-asset builder.
 *
 * This decoder is intentionally separate from the GLB reader: AFHKIT01 is a bounded binary
 * container with its own seam-expanded render stream, base-vertex skin table and quantized sparse
 * morph tables. No renderer or filesystem dependency is introduced here.
 */
#include "af_kit_loader.h"

#include "af_json.h"
#include "af_texture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <unordered_map>
#include <utility>

namespace af {
namespace {

static_assert(sizeof(af_vertex) == 88, "AFHKIT01 must expand to the engine's 88-byte vertex ABI");
static_assert(sizeof(float) == 4, "AFHKIT01 requires 32-bit float support");

constexpr size_t kHeaderBytes = 24;
constexpr uint32_t kMaxBaseVertices = 1'000'000;
constexpr uint32_t kMaxRenderVertices = 1'000'000;
constexpr uint32_t kMaxIndices = 12'000'000;
constexpr uint32_t kMaxJoints = 512;
constexpr uint32_t kMaxMorphs = 256;
constexpr uint32_t kMaxMorphDeltasPerTarget = 1'000'000;
constexpr uint32_t kMaxMetadataBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxBundleBytes = 512u * 1024u * 1024u;

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

float readF32(const uint8_t* p) {
    const uint32_t bits = readU32(p);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

int32_t readI16(const uint8_t* p) {
    const uint16_t u = readU16(p);
    return (u & 0x8000u) ? static_cast<int32_t>(u) - 65536 : static_cast<int32_t>(u);
}

bool checkedBytes(size_t start, size_t count, size_t stride, size_t limit, size_t* end) {
    if (!end || start > limit || stride == 0 || count > (limit - start) / stride) return false;
    *end = start + count * stride;
    return true;
}

bool readIndex(const json::Json& value, size_t* out) {
    return value.asIndex(out);
}

bool readObjectIndex(const json::Json& value, const char* key, size_t* out) {
    const json::Json* member = value.find(key);
    return member && member->asIndex(out);
}

bool readVec3Array(const json::Json& value, Vec3* out) {
    if (!out || !value.isArray() || value.size() != 3) return false;
    const json::Json& x = value.at(0);
    const json::Json& y = value.at(1);
    const json::Json& z = value.at(2);
    if (!x.isNumber() || !y.isNumber() || !z.isNumber()) return false;
    const double dx = x.asNumber(), dy = y.asNumber(), dz = z.asNumber();
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz) ||
        std::fabs(dx) > 10000.0 || std::fabs(dy) > 10000.0 || std::fabs(dz) > 10000.0) return false;
    *out = Vec3(static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz));
    return out->isFinite();
}

/*
 * The MPFB2 mesh is Y-up while the Blender rig metadata stores anchors in Z-up coordinates.
 * Convert a metadata point back to the mesh frame: (x, y, z)_mesh = (x, z, -y)_rig.
 *
 * For CUBE anchors, `cube_name` must resolve through the bundle's joint_cubes table. AFHKIT01
 * deliberately omits the helper-only base-vertex positions, so the compiler's default_position
 * (the position it computed for that named joint-cube group) is the only coordinate carried in the
 * bundle. MEAN and VERTEX anchors likewise validate their base-domain references, then use their
 * serialized rest coordinate; no helper ID is ever mistaken for a render-record index.
 */
bool readRigAnchor(const json::Json& anchor,
                   const std::unordered_map<std::string, std::vector<uint32_t>>& helperGroups,
                   size_t baseVertexCount, Vec3* out) {
    if (!out || !anchor.isObject()) return false;
    const json::Json& strategy = anchor["strategy"];
    if (!strategy.isString()) return false;
    if (strategy.asString() == "CUBE") {
        const json::Json& cubeName = anchor["cube_name"];
        if (!cubeName.isString()) return false;
        const auto group = helperGroups.find(cubeName.asString());
        if (group == helperGroups.end() || group->second.empty()) return false;
    } else if (strategy.asString() == "MEAN") {
        const json::Json& ids = anchor["vertex_indices"];
        if (!ids.isArray() || ids.size() == 0) return false;
        for (const json::Json& value : ids.items()) {
            size_t id = 0;
            if (!readIndex(value, &id) || id >= baseVertexCount) return false;
        }
    } else if (strategy.asString() == "VERTEX") {
        size_t id = 0;
        if (!readObjectIndex(anchor, "vertex_index", &id) || id >= baseVertexCount) return false;
    } else {
        return false;
    }
    const json::Json* p = anchor.find("default_position");
    Vec3 rigPoint;
    if (!p || !readVec3Array(*p, &rigPoint)) return false;
    *out = Vec3(rigPoint.x, rigPoint.z, -rigPoint.y);
    return out->isFinite();
}

bool parseBundle(const uint8_t* bytes, size_t size, HumanKitAsset* out, std::string* error) {
    if (!bytes || !out) return fail(error, "AFHKIT01: null input or output");
    if (size < kHeaderBytes) return fail(error, "AFHKIT01: truncated 24-byte header");
    if (size > kMaxBundleBytes) return fail(error, "AFHKIT01: bundle exceeds 512 MiB safety limit");
    if (std::memcmp(bytes, "AFHKIT01", 8) != 0) return fail(error, "AFHKIT01: bad magic");

    const uint32_t metaBytes = readU32(bytes + 8);
    const uint32_t renderVertexCount = readU32(bytes + 12);
    const uint32_t indexCount = readU32(bytes + 16);
    const uint32_t morphCount = readU32(bytes + 20);
    if (metaBytes == 0 || metaBytes > kMaxMetadataBytes || metaBytes > size - kHeaderBytes) {
        return fail(error, "AFHKIT01: invalid metadata byte length");
    }
    if (renderVertexCount == 0 || renderVertexCount > kMaxRenderVertices) {
        return fail(error, "AFHKIT01: render vertex count outside supported range");
    }
    if (indexCount == 0 || indexCount > kMaxIndices || (indexCount % 3) != 0) {
        return fail(error, "AFHKIT01: index count is empty, excessive, or not triangles");
    }
    if (morphCount == 0 || morphCount > kMaxMorphs) {
        return fail(error, "AFHKIT01: morph count outside supported range");
    }

    json::Json meta;
    std::string jsonError;
    const std::string jsonText(reinterpret_cast<const char*>(bytes + kHeaderBytes), metaBytes);
    if (!json::Json::parse(jsonText, &meta, &jsonError) || !meta.isObject()) {
        return fail(error, std::string("AFHKIT01: malformed metadata JSON: ") + jsonError);
    }
    if (meta["magic"].asString() != "AFHKIT01") return fail(error, "AFHKIT01: metadata magic mismatch");

    size_t baseCountSize = 0;
    size_t bodyRenderVertexCount = 0, tongueRenderVertexCount = 0, totalRenderVertexCount = 0;
    size_t bodyTriangleCount = 0, tongueTriangleCount = 0, totalTriangleCount = 0;
    size_t cubeCount = 0, boneCountSize = 0, rigCount = 0, faceCount = 0, bodyCount = 0;
    if (!readObjectIndex(meta, "base_vertex_count", &baseCountSize) || baseCountSize == 0 ||
        baseCountSize > kMaxBaseVertices || baseCountSize > 65536u) {
        return fail(error, "AFHKIT01: base_vertex_count is invalid or exceeds the u16 morph address space");
    }
    if (!readObjectIndex(meta, "gpu_body_vertex_count", &bodyRenderVertexCount) || bodyRenderVertexCount == 0 ||
        !readObjectIndex(meta, "gpu_helper_tongue_vertex_count", &tongueRenderVertexCount) ||
        !readObjectIndex(meta, "gpu_render_vertex_count", &totalRenderVertexCount) ||
        !readObjectIndex(meta, "gpu_body_triangle_count", &bodyTriangleCount) || bodyTriangleCount == 0 ||
        !readObjectIndex(meta, "gpu_helper_tongue_triangle_count", &tongueTriangleCount) ||
        !readObjectIndex(meta, "gpu_render_triangle_count", &totalTriangleCount) ||
        bodyRenderVertexCount > renderVertexCount || tongueRenderVertexCount > renderVertexCount ||
        bodyTriangleCount > indexCount / 3u || tongueTriangleCount > indexCount / 3u ||
        totalRenderVertexCount != renderVertexCount || totalTriangleCount != indexCount / 3u ||
        bodyRenderVertexCount + tongueRenderVertexCount != renderVertexCount ||
        bodyTriangleCount + tongueTriangleCount != indexCount / 3u) {
        return fail(error, "AFHKIT01: header geometry counts disagree with body/tongue metadata");
    }

    std::vector<KitRenderGroup> renderGroups;
    const json::Json& renderGroupJson = meta["render_groups"];
    if (!renderGroupJson.isArray() || renderGroupJson.size() < 1 || renderGroupJson.size() > 2) {
        return fail(error, "AFHKIT01: render_groups must contain body and optional helper-tongue ranges");
    }
    size_t expectedVertexOffset = 0, expectedIndexOffset = 0;
    for (const json::Json& groupJson : renderGroupJson.items()) {
        const json::Json& nameJson = groupJson["name"];
        size_t vertexOffset = 0, vertexCount = 0, indexOffset = 0, groupIndexCount = 0;
        if (!nameJson.isString() ||
            !readObjectIndex(groupJson, "vertex_offset", &vertexOffset) ||
            !readObjectIndex(groupJson, "vertex_count", &vertexCount) ||
            !readObjectIndex(groupJson, "index_offset", &indexOffset) ||
            !readObjectIndex(groupJson, "index_count", &groupIndexCount) ||
            vertexOffset != expectedVertexOffset || indexOffset != expectedIndexOffset ||
            vertexCount == 0 || groupIndexCount == 0 || groupIndexCount % 3u != 0u) {
            return fail(error, "AFHKIT01: malformed or non-contiguous render-group range");
        }
        KitRenderGroup group;
        group.name = nameJson.asString();
        group.vertexOffset = static_cast<uint32_t>(vertexOffset);
        group.vertexCount = static_cast<uint32_t>(vertexCount);
        group.indexOffset = static_cast<uint32_t>(indexOffset);
        group.indexCount = static_cast<uint32_t>(groupIndexCount);
        if (renderGroups.empty() && group.name == "body") {
            group.region = REGION_SKIN;
            if (vertexCount != bodyRenderVertexCount || groupIndexCount / 3u != bodyTriangleCount) {
                return fail(error, "AFHKIT01: body render-group counts disagree with metadata");
            }
        } else if (renderGroups.size() == 1 && group.name == "helper-tongue") {
            group.region = REGION_TONGUE;
            if (vertexCount != tongueRenderVertexCount || groupIndexCount / 3u != tongueTriangleCount) {
                return fail(error, "AFHKIT01: helper-tongue render-group counts disagree with metadata");
            }
        } else {
            return fail(error, "AFHKIT01: unsupported, duplicate, or out-of-order render group");
        }
        expectedVertexOffset += vertexCount;
        expectedIndexOffset += groupIndexCount;
        renderGroups.push_back(std::move(group));
    }
    if (renderGroups.front().name != "body" || expectedVertexOffset != renderVertexCount ||
        expectedIndexOffset != indexCount ||
        (tongueRenderVertexCount == 0) != (tongueTriangleCount == 0) ||
        (renderGroups.size() == 1) != (tongueRenderVertexCount == 0)) {
        return fail(error, "AFHKIT01: render-group coverage disagrees with header counts");
    }
    if (!readObjectIndex(meta, "joint_cube_count", &cubeCount) || !meta["joint_cubes"].isArray() ||
        meta["joint_cubes"].size() != cubeCount) {
        return fail(error, "AFHKIT01: joint helper group count disagrees with metadata");
    }
    if (!readObjectIndex(meta, "skin_bone_count", &boneCountSize) || boneCountSize == 0 ||
        boneCountSize > kMaxJoints || boneCountSize > 65535u ||
        !readObjectIndex(meta, "rig_joint_count", &rigCount) || rigCount != boneCountSize) {
        return fail(error, "AFHKIT01: bone and rig counts are invalid or inconsistent");
    }
    if (!readObjectIndex(meta, "arkit_morph_count", &faceCount) || faceCount != 52u ||
        !readObjectIndex(meta, "body_morph_count", &bodyCount) || bodyCount != 48u ||
        faceCount + bodyCount != morphCount || morphCount != 100u) {
        return fail(error, "AFHKIT01: facial/body morph counts disagree with the header");
    }
    if (!meta["bone_names"].isArray() || meta["bone_names"].size() != boneCountSize ||
        !meta["rig"].isObject() || meta["rig"].members().size() != rigCount ||
        !meta["morphs"].isArray() || meta["morphs"].size() != morphCount) {
        return fail(error, "AFHKIT01: missing or inconsistent bone, rig, or morph table");
    }
    const json::Json& scaleJson = meta["quantization_meters_per_lsb"];
    const double quantScaleDouble = scaleJson.asNumber(-1.0);
    if (!scaleJson.isNumber() || !std::isfinite(quantScaleDouble) ||
        !(quantScaleDouble > 0.0 && quantScaleDouble <= 0.01)) {
        return fail(error, "AFHKIT01: invalid quantization_meters_per_lsb");
    }
    const float quantScale = static_cast<float>(quantScaleDouble);
    const size_t baseCount = baseCountSize;
    const size_t boneCount = boneCountSize;

    std::vector<std::string> boneNames;
    boneNames.reserve(boneCount);
    std::unordered_map<std::string, size_t> boneIndex;
    boneIndex.reserve(boneCount * 2);
    for (size_t i = 0; i < boneCount; ++i) {
        const json::Json& nameValue = meta["bone_names"].at(i);
        if (!nameValue.isString() || nameValue.asString().empty() || nameValue.asString().size() >= 64) {
            return fail(error, "AFHKIT01: bone name is empty or exceeds af_joint_info.name");
        }
        const std::string name = nameValue.asString();
        if (!boneIndex.emplace(name, i).second) return fail(error, "AFHKIT01: duplicate bone name");
        boneNames.push_back(name);
        if (!meta["rig"].find(name.c_str())) return fail(error, std::string("AFHKIT01: rig definition missing for bone ") + name);
    }

    std::unordered_map<std::string, std::vector<uint32_t>> helperGroups;
    helperGroups.reserve(cubeCount * 2 + 1);
    for (size_t gi = 0; gi < cubeCount; ++gi) {
        const json::Json& group = meta["joint_cubes"].at(gi);
        const json::Json& nameValue = group["name"];
        const json::Json& idsValue = group["vertex_indices"];
        if (!nameValue.isString() || nameValue.asString().empty() || !idsValue.isArray() || idsValue.size() == 0) {
            return fail(error, "AFHKIT01: malformed joint helper group");
        }
        std::vector<uint32_t> ids;
        ids.reserve(idsValue.size());
        for (const json::Json& idValue : idsValue.items()) {
            size_t id = 0;
            if (!readIndex(idValue, &id) || id >= baseCount) {
                return fail(error, std::string("AFHKIT01: helper group index outside base vertex table: ") + nameValue.asString());
            }
            ids.push_back(static_cast<uint32_t>(id));
        }
        if (!helperGroups.emplace(nameValue.asString(), std::move(ids)).second) {
            return fail(error, "AFHKIT01: duplicate joint helper group name");
        }
    }

    struct SourceJoint {
        std::string name;
        std::string parentName;
        int parent = -1;
        Vec3 head{0, 0, 0};
        Vec3 tail{0, 0, 0};
    };
    std::vector<SourceJoint> sourceJoints(boneCount);
    int rootCount = 0;
    for (size_t i = 0; i < boneCount; ++i) {
        SourceJoint& src = sourceJoints[i];
        src.name = boneNames[i];
        const json::Json& def = meta["rig"][src.name.c_str()];
        if (!def.isObject() || !def["head"].isObject() || !def["tail"].isObject() ||
            !readRigAnchor(def["head"], helperGroups, baseCount, &src.head) ||
            !readRigAnchor(def["tail"], helperGroups, baseCount, &src.tail)) {
            return fail(error, std::string("AFHKIT01: missing/invalid joint-cube/rest anchor for ") + src.name);
        }
        const json::Json& parent = def["parent"];
        if (parent.isString()) src.parentName = parent.asString();
        else if (!parent.isNull()) return fail(error, std::string("AFHKIT01: invalid parent type for ") + src.name);
        if (src.parentName.empty()) {
            ++rootCount;
        } else {
            auto it = boneIndex.find(src.parentName);
            if (it == boneIndex.end()) return fail(error, std::string("AFHKIT01: missing parent bone ") + src.parentName);
            src.parent = static_cast<int>(it->second);
        }
    }
    if (rootCount != 1) return fail(error, "AFHKIT01: rig must contain exactly one root bone");

    /* Rigify's serialized bone order is lexical, not parent-first. Rig::computeWorld requires a
       topological parent-first array, so validate cycles and produce an explicit remap. */
    std::vector<uint8_t> visit(boneCount, 0);
    std::vector<size_t> order;
    order.reserve(boneCount);
    std::function<bool(size_t)> visitBone = [&](size_t i) {
        if (visit[i] == 2) return true;
        if (visit[i] == 1) return false;
        visit[i] = 1;
        if (sourceJoints[i].parent >= 0 && !visitBone(static_cast<size_t>(sourceJoints[i].parent))) return false;
        visit[i] = 2;
        order.push_back(i);
        return true;
    };
    for (size_t i = 0; i < boneCount; ++i) {
        if (!visitBone(i)) return fail(error, "AFHKIT01: rig parent graph contains a cycle");
    }
    if (order.size() != boneCount) return fail(error, "AFHKIT01: rig parent graph is incomplete");
    std::vector<int> oldToNew(boneCount, -1);
    for (size_t ni = 0; ni < order.size(); ++ni) oldToNew[order[ni]] = static_cast<int>(ni);

    std::vector<Joint> joints(boneCount);
    std::vector<Mat4> inverseBind(boneCount, Mat4::identity());
    std::vector<Vec3> jointWorldPositions(boneCount);
    for (size_t ni = 0; ni < order.size(); ++ni) {
        const size_t old = order[ni];
        const SourceJoint& src = sourceJoints[old];
        Joint& joint = joints[ni];
        joint.name = src.name;
        joint.parent = src.parent >= 0 ? oldToNew[static_cast<size_t>(src.parent)] : -1;
        joint.worldPosition = src.head;
        joint.restRotation = Quat::identity();
        joint.restScale = Vec3(1.0f, 1.0f, 1.0f);
        joint.restTranslation = joint.parent >= 0
            ? (src.head - jointWorldPositions[static_cast<size_t>(joint.parent)])
            : src.head;
        joint.radius = std::max(0.01f, (src.tail - src.head).length() * 0.25f);
        joint.bodyRegion = REGION_SKIN;
        if (src.name.find("thumb_") != std::string::npos || src.name.find("index_") != std::string::npos ||
            src.name.find("middle_") != std::string::npos || src.name.find("ring_") != std::string::npos ||
            src.name.find("pinky_") != std::string::npos) {
            joint.flags |= AF_JOINT_FINGER;
        }
        if (src.name == "head" || src.name.find("eye") != std::string::npos || src.name == "jaw") {
            joint.flags |= AF_JOINT_FACE;
        }
        jointWorldPositions[ni] = src.head;
        inverseBind[ni] = Mat4::translation(src.head).inverse();
    }

    size_t cursor = kHeaderBytes + static_cast<size_t>(metaBytes);
    if (cursor > std::numeric_limits<size_t>::max() - 15u) return fail(error, "AFHKIT01: metadata alignment overflow");
    cursor = (cursor + 15u) & ~static_cast<size_t>(15u);
    size_t end = 0;
    if (!checkedBytes(cursor, renderVertexCount, 24u, size, &end)) return fail(error, "AFHKIT01: truncated render vertex table");
    const size_t vertexOffset = cursor;
    cursor = end;
    if (!checkedBytes(cursor, indexCount, 4u, size, &end)) return fail(error, "AFHKIT01: truncated index table");
    const size_t indexOffset = cursor;
    cursor = end;
    if (!checkedBytes(cursor, baseCount, 16u, size, &end)) return fail(error, "AFHKIT01: truncated base skin table");
    const size_t skinOffset = cursor;
    cursor = end;

    HumanKitAsset asset;
    asset.baseVertexCount = static_cast<uint32_t>(baseCount);
    asset.triangleCount = indexCount / 3u;
    asset.vertices.resize(renderVertexCount);
    asset.baseVertexForRender.resize(renderVertexCount);
    asset.indices.resize(indexCount);
    asset.mesh.positions.resize(renderVertexCount);
    asset.mesh.uvs.resize(static_cast<size_t>(renderVertexCount) * 2u);
    asset.mesh.regions.assign(renderVertexCount, REGION_SKIN);
    asset.mesh.curvature.assign(renderVertexCount, 1.0f);
    asset.renderGroups = renderGroups;
    for (const KitRenderGroup& group : asset.renderGroups) {
        for (uint32_t i = group.vertexOffset; i < group.vertexOffset + group.vertexCount; ++i) {
            asset.mesh.regions[i] = group.region;
        }
    }
    std::vector<std::vector<uint32_t>> baseToRender(baseCount);
    for (uint32_t i = 0; i < renderVertexCount; ++i) {
        const uint8_t* src = bytes + vertexOffset + static_cast<size_t>(i) * 24u;
        const Vec3 p(readF32(src), readF32(src + 4), readF32(src + 8));
        const float u = readF32(src + 12), v = readF32(src + 16);
        const uint32_t baseId = readU32(src + 20);
        if (!p.isFinite() || !std::isfinite(u) || !std::isfinite(v) || baseId >= baseCount) {
            return fail(error, "AFHKIT01: non-finite vertex or base_vid outside base vertex table");
        }
        asset.mesh.positions[i] = p;
        asset.mesh.uvs[static_cast<size_t>(i) * 2u] = u;
        asset.mesh.uvs[static_cast<size_t>(i) * 2u + 1u] = v;
        asset.baseVertexForRender[i] = baseId;
        baseToRender[baseId].push_back(i);
    }
    for (uint32_t i = 0; i < indexCount; ++i) {
        const uint32_t idx = readU32(bytes + indexOffset + static_cast<size_t>(i) * 4u);
        if (idx >= renderVertexCount) return fail(error, "AFHKIT01: triangle index outside render vertex table");
        asset.indices[i] = idx;
    }
    for (const KitRenderGroup& group : asset.renderGroups) {
        const uint32_t vertexEnd = group.vertexOffset + group.vertexCount;
        for (uint32_t i = group.indexOffset; i < group.indexOffset + group.indexCount; ++i) {
            const uint32_t idx = asset.indices[i];
            if (idx < group.vertexOffset || idx >= vertexEnd) {
                return fail(error, "AFHKIT01: render-group index references a vertex outside its group range");
            }
        }
    }
    /* Orient through the source base-vertex domain, not the seam-split render indices: UV seams
       duplicate render vertices, but their common base IDs still preserve the actual edge graph. */
    Mesh topology;
    topology.positions.assign(baseCount, Vec3(0, 0, 0));
    std::vector<uint8_t> positionPresent(baseCount, 0);
    topology.indices.resize(indexCount);
    for (uint32_t i = 0; i < renderVertexCount; ++i) {
        const uint32_t baseId = asset.baseVertexForRender[i];
        if (!positionPresent[baseId]) {
            topology.positions[baseId] = asset.mesh.positions[i];
            positionPresent[baseId] = 1;
        }
    }
    for (uint32_t i = 0; i < indexCount; ++i) {
        topology.indices[i] = asset.baseVertexForRender[asset.indices[i]];
    }
    topology.orientConsistently();
    for (size_t face = 0; face < static_cast<size_t>(indexCount) / 3u; ++face) {
        const size_t at = face * 3u;
        const uint32_t old0 = asset.baseVertexForRender[asset.indices[at]];
        const uint32_t old1 = asset.baseVertexForRender[asset.indices[at + 1u]];
        const uint32_t old2 = asset.baseVertexForRender[asset.indices[at + 2u]];
        const uint32_t new0 = topology.indices[at];
        const uint32_t new1 = topology.indices[at + 1u];
        const uint32_t new2 = topology.indices[at + 2u];
        if (new0 == old0 && new1 == old2 && new2 == old1) {
            std::swap(asset.indices[at + 1u], asset.indices[at + 2u]);
        } else if (new0 != old0 || new1 != old1 || new2 != old2) {
            return fail(error, "AFHKIT01: topology orientation lost render/base vertex correspondence");
        }
    }
    asset.mesh.indices = asset.indices;

    /* All closed body components must now have positive signed volume (outward-facing). */
    double signedVolume = 0.0;
    for (size_t i = 0; i + 2 < asset.indices.size(); i += 3) {
        const Vec3& a = asset.mesh.positions[asset.indices[i]];
        const Vec3& b = asset.mesh.positions[asset.indices[i + 1]];
        const Vec3& c = asset.mesh.positions[asset.indices[i + 2]];
        signedVolume += static_cast<double>(a.dot(b.cross(c))) / 6.0;
    }
    if (!std::isfinite(signedVolume) || signedVolume <= 1e-9) {
        return fail(error, "AFHKIT01: mesh winding has no stable outward signed volume");
    }

    std::vector<SkinWeights> renderWeights(renderVertexCount);
    for (uint32_t i = 0; i < renderVertexCount; ++i) {
        const uint32_t baseId = asset.baseVertexForRender[i];
        const uint8_t* row = bytes + skinOffset + static_cast<size_t>(baseId) * 16u;
        SkinWeights weights;
        float total = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const uint16_t oldJoint = readU16(row + static_cast<size_t>(k) * 2u);
            const uint16_t quantizedWeight = readU16(row + 8u + static_cast<size_t>(k) * 2u);
            if (oldJoint >= boneCount) return fail(error, "AFHKIT01: skin joint index >= jointCount");
            const int newJoint = oldToNew[oldJoint];
            if (newJoint < 0 || static_cast<size_t>(newJoint) >= boneCount) {
                return fail(error, "AFHKIT01: skin joint remap outside jointCount");
            }
            weights.joints[static_cast<size_t>(k)] = static_cast<uint16_t>(newJoint);
            weights.weights[static_cast<size_t>(k)] = static_cast<float>(quantizedWeight) / 65535.0f;
            total += weights.weights[static_cast<size_t>(k)];
        }
        if (!std::isfinite(total) || total <= 1e-8f) return fail(error, "AFHKIT01: skin row has zero/non-finite weight sum");
        for (float& weight : weights.weights) weight /= total;  /* unorm16 rounding requires re-normalisation */
        const float check = weights.weights[0] + weights.weights[1] + weights.weights[2] + weights.weights[3];
        if (!std::isfinite(check) || std::fabs(check - 1.0f) > 5e-3f) {
            return fail(error, "AFHKIT01: renormalised skin row is outside 1.0 +/- 5e-3");
        }
        renderWeights[i] = weights;
    }

    asset.mesh.normals.assign(renderVertexCount, Vec3(0, 0, 0));
    std::vector<Vec3> baseNormal(baseCount, Vec3(0, 0, 0));
    for (size_t i = 0; i + 2 < asset.indices.size(); i += 3) {
        const uint32_t i0 = asset.indices[i], i1 = asset.indices[i + 1], i2 = asset.indices[i + 2];
        const Vec3 fn = (asset.mesh.positions[i1] - asset.mesh.positions[i0]).cross(
                        asset.mesh.positions[i2] - asset.mesh.positions[i0]);
        if (!fn.isFinite() || fn.lengthSq() < 1e-24f) continue;
        baseNormal[asset.baseVertexForRender[i0]] += fn;
        baseNormal[asset.baseVertexForRender[i1]] += fn;
        baseNormal[asset.baseVertexForRender[i2]] += fn;
    }
    for (uint32_t i = 0; i < renderVertexCount; ++i) {
        const Vec3& accumulated = baseNormal[asset.baseVertexForRender[i]];
        if (!accumulated.isFinite() || accumulated.lengthSq() < 1e-20f) {
            return fail(error, "AFHKIT01: render vertex has no stable area-weighted normal");
        }
        const Vec3 n = accumulated.normalized();
        if (!n.isFinite() || std::fabs(n.length() - 1.0f) > 1e-3f) {
            return fail(error, "AFHKIT01: failed to generate a unit outward normal");
        }
        asset.mesh.normals[i] = n;
    }
    asset.mesh.computeTangents();
    for (uint32_t i = 0; i < renderVertexCount; ++i) {
        const Vec3 n = asset.mesh.normals[i];
        const Vec4 t = asset.mesh.tangents[i];
        if (!t.xyz().isFinite() || !std::isfinite(t.w) || std::fabs(t.xyz().length() - 1.0f) > 1e-3f ||
            std::fabs(n.dot(t.xyz())) > 1e-3f || std::fabs(std::fabs(t.w) - 1.0f) > 1e-3f) {
            return fail(error, "AFHKIT01: failed to generate a unit orthogonal tangent");
        }
    }

    asset.rig = Rig();
    if (!asset.rig.restore(std::move(joints), std::move(inverseBind), std::move(renderWeights))) {
        return fail(error, "AFHKIT01: engine Rig rejected the derived hierarchy/skin table");
    }

    for (uint32_t i = 0; i < renderVertexCount; ++i) {
        af_vertex& v = asset.vertices[i];
        const Vec3 p = asset.mesh.positions[i];
        const Vec3 n = asset.mesh.normals[i];
        const Vec4 t = asset.mesh.tangents[i];
        v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = p.z;
        v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
        v.tangent[0] = t.x; v.tangent[1] = t.y; v.tangent[2] = t.z; v.tangent[3] = t.w;
        v.uv[0] = asset.mesh.uvs[static_cast<size_t>(i) * 2u];
        v.uv[1] = asset.mesh.uvs[static_cast<size_t>(i) * 2u + 1u];
        v.color[0] = v.color[1] = v.color[2] = v.color[3] = 1.0f;
        const SkinWeights& sw = asset.rig.weights()[i];
        for (int k = 0; k < 4; ++k) {
            v.joints[k] = sw.joints[static_cast<size_t>(k)];
            v.weights[k] = sw.weights[static_cast<size_t>(k)];
            if (v.joints[k] >= boneCount || !std::isfinite(v.weights[k])) {
                return fail(error, "AFHKIT01: expanded af_vertex has invalid joint or weight");
            }
        }
    }

    Vec3 boundsMin(1e30f, 1e30f, 1e30f), boundsMax(-1e30f, -1e30f, -1e30f);
    for (const Vec3& p : asset.mesh.positions) { boundsMin = boundsMin.minv(p); boundsMax = boundsMax.maxv(p); }
    const float height = boundsMax.y - boundsMin.y;
    if (!std::isfinite(height) || height < 0.5f || height > 3.0f) {
        return fail(error, "AFHKIT01: mesh height is outside the engine validator's 0.5..3.0 m range");
    }
    (void)boundsMin;
    (void)boundsMax;
    asset.submeshes.reserve(asset.renderGroups.size());
    asset.materials.reserve(asset.renderGroups.size());
    std::map<int32_t, int32_t> materialByRegion;
    for (KitRenderGroup& group : asset.renderGroups) {
        const auto found = materialByRegion.find(group.region);
        if (found == materialByRegion.end()) {
            const MaterialDef& definition = materialForRegion(group.region);
            af_material material{};
            std::snprintf(material.name, sizeof(material.name), "cc0_human_kit_%s", definition.name.c_str());
            material.base_color_factor[0] = definition.baseColor.x;
            material.base_color_factor[1] = definition.baseColor.y;
            material.base_color_factor[2] = definition.baseColor.z;
            material.base_color_factor[3] = 1.0f;
            material.metallic = definition.metallic;
            material.roughness = definition.roughness;
            material.ior = definition.ior;
            material.sheen = definition.sheen;
            material.sheen_tint = definition.sheenTint;
            material.subsurface = definition.subsurface;
            material.anisotropic = definition.anisotropic;
            group.materialIndex = static_cast<int32_t>(asset.materials.size());
            materialByRegion.emplace(group.region, group.materialIndex);
            asset.materials.push_back(material);
        } else {
            group.materialIndex = found->second;
        }

        Vec3 groupMin(1e30f, 1e30f, 1e30f), groupMax(-1e30f, -1e30f, -1e30f);
        for (uint32_t i = group.vertexOffset; i < group.vertexOffset + group.vertexCount; ++i) {
            groupMin = groupMin.minv(asset.mesh.positions[i]);
            groupMax = groupMax.maxv(asset.mesh.positions[i]);
        }
        af_submesh sm{};
        sm.region = group.region;
        sm.vertex_offset = static_cast<int32_t>(group.vertexOffset);
        sm.vertex_count = static_cast<int32_t>(group.vertexCount);
        sm.index_offset = static_cast<int32_t>(group.indexOffset);
        sm.index_count = static_cast<int32_t>(group.indexCount);
        sm.material_index = group.materialIndex;
        sm.bounds_min[0] = groupMin.x; sm.bounds_min[1] = groupMin.y; sm.bounds_min[2] = groupMin.z;
        sm.bounds_max[0] = groupMax.x; sm.bounds_max[1] = groupMax.y; sm.bounds_max[2] = groupMax.z;
        asset.submeshes.push_back(sm);
    }

    std::set<std::string> morphKeys;
    asset.morphTargets.reserve(morphCount);
    for (uint32_t mi = 0; mi < morphCount; ++mi) {
        const json::Json& morphMeta = meta["morphs"].at(mi);
        const json::Json& category = morphMeta["category"];
        const json::Json& name = morphMeta["name"];
        size_t expectedNnz = 0;
        if (!category.isString() || !name.isString() || name.asString().empty() || name.asString().size() > 256 ||
            !readObjectIndex(morphMeta, "nnz", &expectedNnz)) {
            return fail(error, "AFHKIT01: malformed morph metadata");
        }
        if (category.asString() != "arkit" && category.asString() != "body") {
            return fail(error, "AFHKIT01: unsupported morph category");
        }
        const std::string morphKey = category.asString() + ":" + name.asString();
        if (!morphKeys.insert(morphKey).second) return fail(error, "AFHKIT01: duplicate morph name/category");
        if (expectedNnz > kMaxMorphDeltasPerTarget) return fail(error, "AFHKIT01: morph nnz exceeds safety limit");
        if (cursor > size || size - cursor < 4u) return fail(error, "AFHKIT01: truncated morph delta count");
        const uint32_t deltaCount = readU32(bytes + cursor);
        cursor += 4u;
        if (deltaCount != expectedNnz || deltaCount > kMaxMorphDeltasPerTarget) {
            return fail(error, "AFHKIT01: morph delta count disagrees with metadata or safety limit");
        }
        if (!checkedBytes(cursor, deltaCount, 8u, size, &end)) return fail(error, "AFHKIT01: truncated sparse morph deltas");
        KitMorphTarget target;
        target.category = category.asString();
        target.name = name.asString();
        std::map<uint32_t, Vec3> expanded;
        for (uint32_t di = 0; di < deltaCount; ++di) {
            const uint8_t* delta = bytes + cursor + static_cast<size_t>(di) * 8u;
            const uint16_t baseId = readU16(delta);
            if (baseId >= baseCount) return fail(error, "AFHKIT01: morph base vertex id outside base vertex table");
            const Vec3 d(static_cast<float>(readI16(delta + 2u)) * quantScale,
                         static_cast<float>(readI16(delta + 4u)) * quantScale,
                         static_cast<float>(readI16(delta + 6u)) * quantScale);
            if (!d.isFinite()) return fail(error, "AFHKIT01: non-finite decoded morph delta");
            for (uint32_t renderId : baseToRender[baseId]) expanded[renderId] += d;
        }
        cursor = end;
        target.deltas.reserve(expanded.size());
        for (const auto& entry : expanded) {
            if (!entry.second.isFinite()) return fail(error, "AFHKIT01: accumulated morph delta is non-finite");
            target.deltas.push_back({entry.first, entry.second});
        }
        asset.morphTargets.push_back(std::move(target));
    }
    if (cursor != size) return fail(error, "AFHKIT01: trailing bytes after morph table");

    *out = std::move(asset);
    if (error) error->clear();
    return true;
}

} // namespace

bool loadAfHumanKit(const uint8_t* bytes, size_t size, HumanKitAsset* out, std::string* error) {
    if (!out) return fail(error, "AFHKIT01: null output asset");
    try {
        HumanKitAsset parsed;
        if (!parseBundle(bytes, size, &parsed, error)) return false;
        *out = std::move(parsed);
        return true;
    } catch (const std::bad_alloc&) {
        return fail(error, "AFHKIT01: out of memory while decoding bundle");
    } catch (const std::exception& ex) {
        return fail(error, std::string("AFHKIT01: ") + ex.what());
    } catch (...) {
        return fail(error, "AFHKIT01: unknown decoder failure");
    }
}

} // namespace af

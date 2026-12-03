/*
 * AFHKIT01 native runtime acceptance probe.
 *
 * Usage: af_kit_runtime_test <af_human_kit.bin> <exported.glb>
 * This is an integration probe over the real local bundle; it exercises both the internal bounded
 * decoder and the public C ABI without requiring Android/JNI/GLES.
 */
#include "af_kit_loader.h"
#include "afcore.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

bool fail(const std::string& why) {
    std::fprintf(stderr, "[FAIL] %s\n", why.c_str());
    return false;
}

bool validateEngine(af_engine* engine, const char* phase, bool print = true) {
    char report[512] = {};
    const int32_t rc = af_engine_validate_deformed_mesh(engine, report, sizeof(report));
    if (rc != AF_OK) {
        std::fprintf(stderr, "[FAIL] %s: af_engine_validate_deformed_mesh returned %d: %s\n", phase, rc, report);
        return false;
    }
    if (print) std::printf("[PASS] %s: %s\n", phase, report);
    return true;
}

bool finiteAndSkinned(const af_vertex* vertices, int count, int joints, const char* phase,
                      std::vector<uint16_t>* baselineJoints = nullptr,
                      std::vector<float>* baselineWeights = nullptr) {
    if (!vertices || count <= 0 || joints <= 0) return fail(std::string(phase) + ": missing vertices or joints");
    if (baselineJoints) baselineJoints->clear();
    if (baselineWeights) baselineWeights->clear();
    for (int i = 0; i < count; ++i) {
        const af_vertex& v = vertices[i];
        for (int axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(v.pos[axis]) || !std::isfinite(v.normal[axis])) {
                return fail(std::string(phase) + ": non-finite position/normal at vertex " + std::to_string(i));
            }
        }
        for (int axis = 0; axis < 4; ++axis) {
            if (!std::isfinite(v.tangent[axis])) return fail(std::string(phase) + ": non-finite tangent");
        }
        const float nLen = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        const float tLen = std::sqrt(v.tangent[0] * v.tangent[0] + v.tangent[1] * v.tangent[1] + v.tangent[2] * v.tangent[2]);
        const float orthogonal = v.normal[0] * v.tangent[0] + v.normal[1] * v.tangent[1] + v.normal[2] * v.tangent[2];
        if (std::fabs(nLen - 1.0f) > 2e-3f || std::fabs(tLen - 1.0f) > 2e-3f ||
            std::fabs(orthogonal) > 2e-3f || std::fabs(std::fabs(v.tangent[3]) - 1.0f) > 2e-3f) {
            return fail(std::string(phase) + ": invalid unit normal/tangent at vertex " + std::to_string(i));
        }
        float sum = 0.0f;
        int active = 0;
        for (int k = 0; k < 4; ++k) {
            if (v.joints[k] >= joints || !std::isfinite(v.weights[k]) || v.weights[k] < 0.0f) {
                return fail(std::string(phase) + ": invalid skin influence at vertex " + std::to_string(i));
            }
            sum += v.weights[k];
            if (v.weights[k] > 1e-6f) ++active;
            if (baselineJoints) baselineJoints->push_back(v.joints[k]);
            if (baselineWeights) baselineWeights->push_back(v.weights[k]);
        }
        if (active > 4 || std::fabs(sum - 1.0f) > 5e-3f) {
            return fail(std::string(phase) + ": influence count/weight sum invalid at vertex " + std::to_string(i));
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    static_assert(sizeof(af_vertex) == 88, "the engine vertex ABI must remain exactly 88 bytes");
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <af_human_kit.bin> <exported.glb>\n", argv[0]);
        return 2;
    }
    std::ifstream input(argv[1], std::ios::binary);
    if (!input) return fail(std::string("cannot open kit bundle: ") + argv[1]) ? 0 : 1;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (bytes.empty()) return fail("kit bundle is empty") ? 0 : 1;

    af::HumanKitAsset decoded;
    std::string decodeError;
    if (!af::loadAfHumanKit(bytes.data(), bytes.size(), &decoded, &decodeError)) {
        return fail(std::string("loader rejected bundle: ") + decodeError) ? 0 : 1;
    }
    if (decoded.mesh.vertexCount() != 14770 || decoded.indices.size() != 81612 ||
        decoded.triangleCount != 27204 || decoded.baseVertexCount != 19158 ||
        decoded.rig.jointCount() != 55 || decoded.morphTargets.size() != 100 ||
        decoded.renderGroups.size() != 2 || decoded.submeshes.size() != 2 || decoded.materials.size() != 2) {
        return fail("decoded geometry/skeleton/material/morph counts do not match AFHKIT01 header and metadata") ? 0 : 1;
    }
    const af::KitRenderGroup& bodyGroup = decoded.renderGroups[0];
    const af::KitRenderGroup& tongueGroup = decoded.renderGroups[1];
    if (bodyGroup.name != "body" || bodyGroup.vertexOffset != 0 || bodyGroup.vertexCount != 14517 ||
        bodyGroup.indexOffset != 0 || bodyGroup.indexCount != 80268 || bodyGroup.region != af::REGION_SKIN ||
        tongueGroup.name != "helper-tongue" || tongueGroup.vertexOffset != 14517 || tongueGroup.vertexCount != 253 ||
        tongueGroup.indexOffset != 80268 || tongueGroup.indexCount != 1344 || tongueGroup.region != af::REGION_TONGUE) {
        return fail("body/tongue render-group ranges or material regions are invalid") ? 0 : 1;
    }
    if (!(decoded.mesh.volume() > 1e-9f)) return fail("oriented mesh signed volume is not outward/positive") ? 0 : 1;
    af::Mesh sourceTopology;
    sourceTopology.positions.assign(decoded.baseVertexCount, af::Vec3(0, 0, 0));
    std::vector<uint8_t> positionPresent(decoded.baseVertexCount, 0);
    sourceTopology.indices.resize(bodyGroup.indexCount);
    for (size_t i = 0; i < decoded.baseVertexForRender.size(); ++i) {
        const uint32_t base = decoded.baseVertexForRender[i];
        if (!positionPresent[base]) {
            sourceTopology.positions[base] = decoded.mesh.positions[i];
            positionPresent[base] = 1;
        }
    }
    for (size_t i = 0; i < bodyGroup.indexCount; ++i) {
        sourceTopology.indices[i] = decoded.baseVertexForRender[decoded.indices[i]];
    }
    const af::Mesh::ManifoldReport topologyReport = sourceTopology.audit();
    if (!topologyReport.watertight()) return fail("body base-domain topology is not closed/manifold") ? 0 : 1;
    af::Mesh tongueTopology;
    tongueTopology.positions = sourceTopology.positions;
    tongueTopology.indices.resize(tongueGroup.indexCount);
    for (size_t i = 0; i < tongueGroup.indexCount; ++i) {
        const uint32_t renderId = decoded.indices[tongueGroup.indexOffset + i];
        tongueTopology.indices[i] = decoded.baseVertexForRender[renderId];
    }
    const af::Mesh::ManifoldReport tongueReport = tongueTopology.audit();
    if (!tongueReport.watertight() || !(tongueTopology.volume() > 1e-9f)) {
        return fail("helper-tongue base-domain topology is not closed/outward") ? 0 : 1;
    }
    std::printf("[PASS] body topology: closed manifold; combined signed volume %.6f m^3\n", decoded.mesh.volume());
    std::printf("[PASS] helper tongue topology: closed manifold, signed volume %.8f m^3\n", tongueTopology.volume());
    std::printf("[PASS] bundle counts: base=%u render=%zu triangles=%u indices=%zu joints=%d morphs=%zu\n",
                decoded.baseVertexCount, decoded.mesh.vertexCount(), decoded.triangleCount,
                decoded.indices.size(), decoded.rig.jointCount(), decoded.morphTargets.size());

    af_spec spec;
    af_spec_init(&spec);
    af_engine* engine = nullptr;
    if (af_engine_create(&spec, nullptr, &engine) != AF_OK || !engine) return fail("af_engine_create failed") ? 0 : 1;
    const int32_t loadRc = af_engine_load_afhuman_kit_from_memory(engine, bytes.data(), bytes.size());
    if (loadRc != AF_OK) {
        const std::string error = af_engine_last_error(engine);
        af_engine_destroy(engine);
        return fail(std::string("engine kit load failed (") + std::to_string(loadRc) + "): " + error) ? 0 : 1;
    }
    if (af_engine_apply_clip(engine, AF_CLIP_REST, 0.0f) != AF_OK) {
        const std::string error = af_engine_last_error(engine);
        af_engine_destroy(engine);
        return fail(std::string("engine kit rest clip initialization failed: ") + error) ? 0 : 1;
    }
    const int vertexCount = af_engine_vertex_count(engine);
    const int jointCount = af_engine_joint_count(engine);
    if (vertexCount != 14770 || af_engine_index_count(engine) != 81612 || jointCount != 55 ||
        af_engine_submesh_count(engine) != 2 || af_engine_material_count(engine) != 2) {
        af_engine_destroy(engine);
        return fail("engine public counts disagree with the AFHKIT01 header") ? 0 : 1;
    }
    const af_submesh* publicSubmeshes = af_engine_submeshes(engine);
    const af_material* publicMaterials = af_engine_materials(engine);
    if (!publicSubmeshes || !publicMaterials || publicSubmeshes[0].region != af::REGION_SKIN ||
        publicSubmeshes[0].material_index != 0 || publicSubmeshes[1].region != af::REGION_TONGUE ||
        publicSubmeshes[1].material_index != 1 || publicSubmeshes[1].index_offset != 80268 ||
        publicSubmeshes[1].index_count != 1344 || std::strcmp(publicMaterials[0].name, "cc0_human_kit_skin") != 0 ||
        std::strcmp(publicMaterials[1].name, "cc0_human_kit_tongue") != 0) {
        af_engine_destroy(engine);
        return fail("public engine material/submesh ranges do not separate the helper tongue") ? 0 : 1;
    }
    const af_vertex* rest = af_engine_vertices_rest(engine);
    const af_vertex* current = af_engine_vertices(engine);
    std::vector<uint16_t> baselineJoints;
    std::vector<float> baselineWeights;
    if (!finiteAndSkinned(rest, vertexCount, jointCount, "bind rest attributes", &baselineJoints, &baselineWeights) ||
        !finiteAndSkinned(current, vertexCount, jointCount, "bind current attributes")) {
        af_engine_destroy(engine);
        return 1;
    }
    for (int i = 0; i < vertexCount; ++i) {
        for (int axis = 0; axis < 3; ++axis) {
            if (std::fabs(current[i].pos[axis] - rest[i].pos[axis]) > 2e-4f) {
                af_engine_destroy(engine);
                return fail("bind pose does not reproduce the rest mesh at vertex " + std::to_string(i)) ? 0 : 1;
            }
        }
    }
    if (!validateEngine(engine, "bind-pose validation")) { af_engine_destroy(engine); return 1; }

    char faceNames[52][64] = {};
    int jawOpenChannel = -1;
    if (af_engine_blendshape_names(faceNames, 52) == 52) {
        for (int channel = 0; channel < 52; ++channel) {
            if (std::strcmp(faceNames[channel], "jawOpen") == 0) jawOpenChannel = channel;
        }
    }
    // Snapshot by value: `current` aliases the live buffer and cannot detect in-place mutation.
    const std::vector<af_vertex> beforeProbe(current, current + vertexCount);
    af_morph_response jawResponse{};
    const int32_t morphProbeRc = jawOpenChannel >= 0
        ? af_engine_measure_face_morph_response(engine, jawOpenChannel, &jawResponse)
        : AF_ERR_UNSUPPORTED;
    if (morphProbeRc != AF_OK || jawResponse.vertices_tested != vertexCount ||
        jawResponse.vertices_affected <= 0 || !(jawResponse.max_displacement > 1.0e-8f) ||
        !(jawResponse.rms_displacement > 0.0f)) {
        af_engine_destroy(engine);
        return fail("non-mutating jawOpen probe did not measure a real AFHKIT01 vertex response") ? 0 : 1;
    }
    if (std::memcmp(af_engine_vertices(engine), beforeProbe.data(),
                    beforeProbe.size() * sizeof(af_vertex)) != 0) {
        af_engine_destroy(engine);
        return fail("non-mutating jawOpen probe changed the live vertex buffer") ? 0 : 1;
    }
    std::printf("[PASS] measured AFHKIT01 jawOpen response: %d/%d vertices affected, max %.6f, RMS %.6f model units\n",
                jawResponse.vertices_affected, jawResponse.vertices_tested,
                jawResponse.max_displacement, jawResponse.rms_displacement);

    float morphWeights[100] = {};
    size_t effectiveArkitMorphs = 0;
    bool tongueOutVerified = false;
    for (int morph = 0; morph < 100; ++morph) {
        std::memset(morphWeights, 0, sizeof(morphWeights));
        morphWeights[morph] = 1.0f;
        const int32_t rc = af_engine_apply_blendshapes(engine, morphWeights, 100);
        if (rc != AF_OK) {
            const std::string error = af_engine_last_error(engine);
            af_engine_destroy(engine);
            return fail("weight-1 morph " + std::to_string(morph) + " returned " + std::to_string(rc) + ": " + error) ? 0 : 1;
        }
        const af_vertex* posed = af_engine_vertices(engine);
        std::vector<uint16_t> jointsAfter;
        std::vector<float> weightsAfter;
        if (!finiteAndSkinned(posed, vertexCount, jointCount, ("morph " + std::to_string(morph)).c_str(),
                              &jointsAfter, &weightsAfter)) {
            af_engine_destroy(engine);
            return 1;
        }
        if (jointsAfter != baselineJoints || weightsAfter.size() != baselineWeights.size()) {
            af_engine_destroy(engine);
            return fail("morph application changed the skin rows at target " + std::to_string(morph)) ? 0 : 1;
        }
        for (size_t i = 0; i < weightsAfter.size(); ++i) {
            if (std::fabs(weightsAfter[i] - baselineWeights[i]) > 1e-6f) {
                af_engine_destroy(engine);
                return fail("morph application changed skin weights at target " + std::to_string(morph)) ? 0 : 1;
            }
        }
        float maxMorphMove = 0.0f;
        for (int i = 0; i < vertexCount; ++i) {
            const float dx = posed[i].pos[0] - rest[i].pos[0];
            const float dy = posed[i].pos[1] - rest[i].pos[1];
            const float dz = posed[i].pos[2] - rest[i].pos[2];
            maxMorphMove = std::max(maxMorphMove, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
        const af::KitMorphTarget& target = decoded.morphTargets[static_cast<size_t>(morph)];
        if (!target.deltas.empty() && !(maxMorphMove > 1e-9f)) {
            af_engine_destroy(engine);
            return fail("non-empty morph did not move any render vertex at target " + std::to_string(morph)) ? 0 : 1;
        }
        if (target.category == "arkit") {
            if (target.deltas.empty()) {
                af_engine_destroy(engine);
                return fail("ARKit target has no render-domain deltas: " + target.name) ? 0 : 1;
            }
            ++effectiveArkitMorphs;
            char faceNames[52][64] = {};
            if (af_engine_blendshape_names(faceNames, 52) != 52) {
                af_engine_destroy(engine);
                return fail("the public engine did not expose all 52 named face channels") ? 0 : 1;
            }
            int channel = -1;
            for (int candidate = 0; candidate < 52; ++candidate) {
                if (target.name == faceNames[candidate]) {
                    channel = candidate;
                    break;
                }
            }
            if (channel < 0) {
                af_engine_destroy(engine);
                return fail("ARKit target does not match a public face channel: " + target.name) ? 0 : 1;
            }
            std::vector<float> expectedPositions(static_cast<size_t>(vertexCount) * 3u);
            for (int i = 0; i < vertexCount; ++i) {
                for (int axis = 0; axis < 3; ++axis) {
                    expectedPositions[static_cast<size_t>(i) * 3u + static_cast<size_t>(axis)] = posed[i].pos[axis];
                }
            }
            float faceChannelWeights[52] = {};
            faceChannelWeights[channel] = 1.0f;
            const int32_t faceRc = af_engine_apply_blendshapes(engine, faceChannelWeights, 52);
            if (faceRc != AF_OK) {
                const std::string error = af_engine_last_error(engine);
                af_engine_destroy(engine);
                return fail("named face channel " + target.name + " returned " + std::to_string(faceRc) + ": " + error) ? 0 : 1;
            }
            const af_vertex* facePosed = af_engine_vertices(engine);
            for (int i = 0; i < vertexCount; ++i) {
                for (int axis = 0; axis < 3; ++axis) {
                    const float expected = expectedPositions[static_cast<size_t>(i) * 3u + static_cast<size_t>(axis)];
                    if (std::fabs(facePosed[i].pos[axis] - expected) > 1e-6f) {
                        af_engine_destroy(engine);
                        return fail("public face channel " + target.name + " did not select its matching source morph") ? 0 : 1;
                    }
                }
            }
        }
        if (target.category == "arkit" && target.name == "tongueOut") {
            tongueOutVerified = true;
            for (const af::KitMorphDelta& delta : target.deltas) {
                if (delta.vertex < tongueGroup.vertexOffset ||
                    delta.vertex >= tongueGroup.vertexOffset + tongueGroup.vertexCount) {
                    af_engine_destroy(engine);
                    return fail("arkit:tongueOut contains deltas outside the rendered tongue component") ? 0 : 1;
                }
            }
            float maxTongueMove = 0.0f;
            for (uint32_t i = tongueGroup.vertexOffset; i < tongueGroup.vertexOffset + tongueGroup.vertexCount; ++i) {
                const float dx = posed[i].pos[0] - rest[i].pos[0];
                const float dy = posed[i].pos[1] - rest[i].pos[1];
                const float dz = posed[i].pos[2] - rest[i].pos[2];
                maxTongueMove = std::max(maxTongueMove, std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            if (maxTongueMove < 0.01f) {
                af_engine_destroy(engine);
                return fail("arkit:tongueOut did not visibly displace its tongue surface by at least 1 cm") ? 0 : 1;
            }
            std::printf("[PASS] arkit:tongueOut deformed the rendered tongue by %.4f m at weight 1\n", maxTongueMove);
        }
        if (!validateEngine(engine, ("morph " + std::to_string(morph) + " validation").c_str(), false)) {
            af_engine_destroy(engine);
            return 1;
        }
    }
    size_t effectiveMorphs = 0;
    for (const af::KitMorphTarget& target : decoded.morphTargets) if (!target.deltas.empty()) ++effectiveMorphs;
    if (effectiveArkitMorphs != 52 || !tongueOutVerified) {
        af_engine_destroy(engine);
        return fail("the complete 52-target ARKit set, including rendered tongueOut, was not verified") ? 0 : 1;
    }
    std::printf("[PASS] all 100 morphs independently applied at weight 1; %zu targets have render-domain deltas, including all 52 ARKit channels, finite positions, unchanged valid skin\n",
                effectiveMorphs);

    std::memset(morphWeights, 0, sizeof(morphWeights));
    if (af_engine_apply_blendshapes(engine, morphWeights, 100) != AF_OK) {
        af_engine_destroy(engine);
        return fail("could not clear kit morphs before elbow pose") ? 0 : 1;
    }
    int elbow = -1;
    for (int j = 0; j < jointCount; ++j) {
        af_joint_info info{};
        if (af_engine_joint_info(engine, j, &info) == AF_OK && std::strcmp(info.name, "lowerarm_l") == 0) elbow = j;
    }
    if (elbow < 0) { af_engine_destroy(engine); return fail("kit rig is missing lowerarm_l") ? 0 : 1; }
    std::vector<float> quats(static_cast<size_t>(jointCount) * 4u, 0.0f);
    for (int j = 0; j < jointCount; ++j) quats[static_cast<size_t>(j) * 4u + 3u] = 1.0f;
    const float halfSqrt = std::sqrt(0.5f);
    quats[static_cast<size_t>(elbow) * 4u + 2u] = halfSqrt;
    quats[static_cast<size_t>(elbow) * 4u + 3u] = halfSqrt;
    const af_pose elbowPose{quats.data(), jointCount};
    if (af_engine_apply_pose(engine, &elbowPose) != AF_OK) {
        af_engine_destroy(engine);
        return fail("90-degree lowerarm_l pose failed") ? 0 : 1;
    }
    current = af_engine_vertices(engine);
    float maxMove = 0.0f;
    for (int i = 0; i < vertexCount; ++i) {
        const float dx = current[i].pos[0] - rest[i].pos[0];
        const float dy = current[i].pos[1] - rest[i].pos[1];
        const float dz = current[i].pos[2] - rest[i].pos[2];
        maxMove = std::max(maxMove, std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    if (!(maxMove > 1e-3f)) { af_engine_destroy(engine); return fail("90-degree elbow pose did not deform the mesh") ? 0 : 1; }
    if (!finiteAndSkinned(current, vertexCount, jointCount, "90-degree elbow attributes") ||
        !validateEngine(engine, "90-degree elbow validation")) { af_engine_destroy(engine); return 1; }
    std::printf("[PASS] lowerarm_l 90-degree pose displaced the mesh by %.6f m\n", maxMove);

    const int32_t exportRc = af_engine_export_glb(engine, argv[2]);
    if (exportRc != AF_OK) {
        const std::string error = af_engine_last_error(engine);
        af_engine_destroy(engine);
        return fail(std::string("kit GLB export failed (") + std::to_string(exportRc) + "): " + error) ? 0 : 1;
    }
    af_engine_destroy(engine);
    std::printf("[PASS] exported AFHKIT01 GLB: %s\n", argv[2]);
    return 0;
}

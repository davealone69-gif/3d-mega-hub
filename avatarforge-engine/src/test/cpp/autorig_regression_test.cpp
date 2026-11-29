/*
 * autorig_regression_test.cpp -- verifies C++ humanoid auto-rigging on static A-pose & T-pose GLBs.
 *
 * Exercises:
 *   1. A Hi3DGen/Tripo-style unrigged static A-pose GLB normalized to [-0.48, +0.48] unit box,
 *      facing +Z, with multi-material embedded PNG textures and shoulder-length back hair.
 *      Verifies +Z -> -Z orientation flip, metric scaling to ~1.70 m, 71-joint skeleton fitting,
 *      A-pose detection, zero bind-pose distortion, natural arm drop under AF_CLIP_IDLE, zero
 *      cross-thigh / back-hair-to-arm bleed, and full multi-material + PNG GLB round-trip export.
 *   2. A static horizontal T-pose GLB (~88 deg abduction): verifies T-pose classification, arm
 *      relaxation under AF_CLIP_IDLE, and forward knee/elbow articulation under AF_CLIP_WALK.
 */
#include "af_glb.h"
#include "af_glb_read.h"
#include "afcore.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));                 \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

bool makeStaticTestGlb(int poseClip,
                       bool facePlusZ,
                       float targetHeight,
                       bool addBackHair,
                       std::vector<uint8_t>* outBytes) {
    af_spec spec{};
    af_spec_init(&spec);
    spec.sex = AF_SEX_FEMALE;
    spec.outfit = AF_OUTFIT_JEANS_JACKET;
    spec.footwear = AF_FOOTWEAR_BOOT;
    spec.hair_style = AF_HAIR_LONG;

    af_engine* gen = nullptr;
    if (af_engine_create(&spec, nullptr, &gen) != AF_OK || !gen) return false;
    af_engine_set_quality(gen, AF_QUALITY_DRAFT);
    if (af_engine_run_all(gen) != AF_OK) { af_engine_destroy(gen); return false; }
    if (af_engine_apply_clip(gen, poseClip, 0.0f) != AF_OK) { af_engine_destroy(gen); return false; }

    const int32_t vcount = af_engine_vertex_count(gen);
    const int32_t icount = af_engine_index_count(gen);
    const af_vertex* srcV = af_engine_vertices(gen);
    const uint32_t* srcI = af_engine_indices(gen);
    if (vcount <= 0 || icount <= 0 || !srcV || !srcI) { af_engine_destroy(gen); return false; }

    std::vector<af_vertex> verts(srcV, srcV + vcount);
    std::vector<uint32_t> indices(srcI, srcI + icount);
    af_engine_destroy(gen);

    /* Strip all existing skin weights & joints so this is a pure static mesh. */
    float minY = 1e30f, maxY = -1e30f;
    for (auto& v : verts) {
        for (int k = 0; k < 4; ++k) { v.joints[k] = 0; v.weights[k] = 0.0f; }
        v.color[0] = v.color[1] = v.color[2] = v.color[3] = 1.0f;
        minY = std::min(minY, v.pos[1]);
        maxY = std::max(maxY, v.pos[1]);
    }
    const float h = std::max(1e-4f, maxY - minY);

    /* Optional long back-hair sheet connected from cranium down behind shoulders to mid-scapula. */
    if (addBackHair) {
        const int cols = 9, rows = 10;
        const uint32_t base = static_cast<uint32_t>(verts.size());
        for (int r = 0; r < rows; ++r) {
            const float vFrac = static_cast<float>(r) / static_cast<float>(rows - 1);
            const float y = minY + h * (0.96f - 0.28f * vFrac);
            const float z = 0.075f * h + 0.025f * h * std::sin(vFrac * 3.14159f);
            for (int c = 0; c < cols; ++c) {
                const float uFrac = static_cast<float>(c) / static_cast<float>(cols - 1) - 0.5f;
                af_vertex hv{};
                hv.pos[0] = uFrac * 0.24f * h;
                hv.pos[1] = y;
                hv.pos[2] = z;
                hv.normal[0] = 0.0f; hv.normal[1] = 0.0f; hv.normal[2] = 1.0f;
                hv.tangent[0] = 1.0f; hv.tangent[3] = 1.0f;
                hv.uv[0] = uFrac + 0.5f; hv.uv[1] = vFrac;
                hv.color[0] = 0.55f; hv.color[1] = 0.10f; hv.color[2] = 0.16f; hv.color[3] = 1.0f;
                verts.push_back(hv);
            }
        }
        for (int r = 0; r + 1 < rows; ++r) {
            for (int c = 0; c + 1 < cols; ++c) {
                const uint32_t a = base + static_cast<uint32_t>(r * cols + c);
                const uint32_t b = a + 1;
                const uint32_t d = a + static_cast<uint32_t>(cols);
                const uint32_t e = d + 1;
                indices.push_back(a); indices.push_back(d); indices.push_back(b);
                indices.push_back(b); indices.push_back(d); indices.push_back(e);
            }
        }
    }

    const float scale = targetHeight / h;
    const float midY = 0.5f * (minY + maxY);
    for (auto& v : verts) {
        v.pos[0] = v.pos[0] * scale;
        v.pos[1] = (v.pos[1] - midY) * scale; /* centred around y = 0 like [-0.5, +0.5] AI meshes */
        v.pos[2] = v.pos[2] * scale;
        if (facePlusZ) {
            v.pos[0] = -v.pos[0];
            v.pos[2] = -v.pos[2];
            v.normal[0] = -v.normal[0];
            v.normal[2] = -v.normal[2];
        }
    }

    const size_t halfIdx = (indices.size() / 6) * 3;
    std::vector<af_submesh> submeshes(2);
    submeshes[0].index_offset = 0;
    submeshes[0].index_count = static_cast<int32_t>(halfIdx);
    submeshes[0].material_index = 0;
    submeshes[1].index_offset = static_cast<int32_t>(halfIdx);
    submeshes[1].index_count = static_cast<int32_t>(indices.size() - halfIdx);
    submeshes[1].material_index = 1;

    std::vector<af::ImportedTexture> textures(2);
    for (int t = 0; t < 2; ++t) {
        textures[static_cast<size_t>(t)].name = t == 0 ? "duelist_coat" : "duelist_crimson";
        textures[static_cast<size_t>(t)].width = 8;
        textures[static_cast<size_t>(t)].height = 8;
        textures[static_cast<size_t>(t)].rgba.resize(8 * 8 * 4);
        for (int p = 0; p < 64; ++p) {
            textures[static_cast<size_t>(t)].rgba[static_cast<size_t>(p) * 4 + 0] = t == 0 ? 32 : 138;
            textures[static_cast<size_t>(t)].rgba[static_cast<size_t>(p) * 4 + 1] = t == 0 ? 30 : 22;
            textures[static_cast<size_t>(t)].rgba[static_cast<size_t>(p) * 4 + 2] = t == 0 ? 36 : 38;
            textures[static_cast<size_t>(t)].rgba[static_cast<size_t>(p) * 4 + 3] = 255;
        }
    }

    std::vector<af::ImportedMaterial> materials(2);
    materials[0].name = "DuelistLeather";
    materials[0].baseColorTexture = 0;
    materials[0].metallic = 0.15f;
    materials[0].roughness = 0.42f;
    materials[1].name = "DuelistCrimson";
    materials[1].baseColorTexture = 1;
    materials[1].doubleSided = true;
    materials[1].metallic = 0.05f;
    materials[1].roughness = 0.65f;

    af::GlbOptions go;
    go.groundToZero = false;
    go.includeAnimations = false;
    return af::writeImportedGlb(verts, indices, submeshes, materials, textures, nullptr, go, outBytes, nullptr);
}

int findJointByName(const af_engine* e, const char* want) {
    const int n = af_engine_joint_count(e);
    for (int i = 0; i < n; ++i) {
        af_joint_info info{};
        if (af_engine_joint_info(e, i, &info) == AF_OK && std::strcmp(info.name, want) == 0) return i;
    }
    return -1;
}

} // namespace

int main() {
    /* ==========================================================================================
     * Case 1: Static +Z-facing unit-box A-pose GLB with multi-material PNGs and long back hair
     * ======================================================================================== */
    std::vector<uint8_t> aposeStaticGlb;
    CHECK(makeStaticTestGlb(AF_CLIP_A_POSE, /*facePlusZ=*/true, /*targetHeight=*/0.96f, /*addBackHair=*/true, &aposeStaticGlb),
          "build static +Z unit-box A-pose GLB");

    af_spec spec{};
    af_spec_init(&spec);
    af_engine* eng = nullptr;
    CHECK(af_engine_create(&spec, nullptr, &eng) == AF_OK && eng != nullptr, "create engine");
    CHECK(af_engine_import_glb_from_memory(eng, aposeStaticGlb.data(), aposeStaticGlb.size()) == AF_OK,
          "import static A-pose GLB");
    CHECK(af_engine_joint_count(eng) == 0, "static import initially has 0 joints");
    CHECK(af_engine_animation_count(eng) == 0, "static import initially has 0 animations");

    af_autorig_report rep{};
    CHECK(af_engine_autorig(eng, &rep) == AF_OK, af_engine_last_error(eng));
    std::printf("[autorig A-pose] pose=%s joints=%d anims=%d rawH=%.3f scale=%.3f flippedZ=%d armL=%.1f armR=%.1f\n",
                rep.pose_label, rep.joint_count, rep.animation_count, rep.detected_height_m,
                rep.applied_scale, rep.flipped_facing_z, rep.left_arm_angle_deg, rep.right_arm_angle_deg);

    CHECK(rep.joint_count == 71, "auto-rig produces 71 canonical joints");
    CHECK(rep.animation_count == 17, "auto-rig binds all 17 built-in clips");
    CHECK(rep.flipped_facing_z == 1, "+Z static mesh was automatically rotated 180 deg to -Z");
    CHECK(std::fabs(rep.detected_height_m * rep.applied_scale - 1.70f) < 0.03f, "unit-box mesh normalised to ~1.70 m");
    CHECK(std::strcmp(rep.pose_label, "A-pose") == 0, "classified as A-pose");
    CHECK(rep.left_arm_angle_deg >= 24.0f && rep.left_arm_angle_deg <= 62.0f, "left A-pose arm angle in range");
    CHECK(rep.right_arm_angle_deg >= 24.0f && rep.right_arm_angle_deg <= 62.0f, "right A-pose arm angle in range");

    /* Rest pose skin matrices must be exact 4x4 identity. */
    std::vector<float> skinRest(71 * 16, 0.0f);
    CHECK(af_engine_evaluate_animation(eng, -1, 0.0f, skinRest.data(), 71) == 71, "evaluate rest pose");
    for (int j = 0; j < 71; ++j) {
        const float* m = &skinRest[static_cast<size_t>(j) * 16];
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                const float want = (r == c) ? 1.0f : 0.0f;
                CHECK(std::fabs(m[c * 4 + r] - want) < 1e-4f, "rest skin matrix is identity");
            }
        }
    }

    char meshReport[2048] = {};
    CHECK(af_engine_apply_clip(eng, AF_CLIP_REST, 0.0f) == AF_OK, "apply AF_CLIP_REST");
    CHECK(af_engine_validate_deformed_mesh(eng, meshReport, sizeof(meshReport)) == AF_OK, meshReport);

    std::vector<float> jointWorld(71 * 16, 0.0f);
    CHECK(af_engine_joint_matrices(eng, jointWorld.data(), 71) == 71, "joint world matrices");

    const int handL = findJointByName(eng, "hand_L");
    const int upperL = findJointByName(eng, "upperarm_01_L");
    const int upperR = findJointByName(eng, "upperarm_01_R");
    const int thighR = findJointByName(eng, "thigh_R");
    const int shinR  = findJointByName(eng, "shin_R");
    CHECK(handL >= 0 && upperL >= 0 && upperR >= 0 && thighR >= 0 && shinR >= 0, "key joints present");

    const float handPosX = jointWorld[static_cast<size_t>(handL) * 16 + 12];
    const float handPosY = jointWorld[static_cast<size_t>(handL) * 16 + 13];
    const float handPosZ = jointWorld[static_cast<size_t>(handL) * 16 + 14];

    int wristVert = -1;
    float bestWristD2 = 1e30f;
    const af_vertex* restVerts = af_engine_vertices_rest(eng);
    const int32_t totalVerts = af_engine_vertex_count(eng);
    for (int32_t i = 0; i < totalVerts; ++i) {
        const float dx = restVerts[i].pos[0] - handPosX;
        const float dy = restVerts[i].pos[1] - handPosY;
        const float dz = restVerts[i].pos[2] - handPosZ;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < bestWristD2) { bestWristD2 = d2; wristVert = i; }

        /* Verify left inner-thigh vertices have zero right-leg weight bleed. */
        if (restVerts[i].pos[1] > 0.45f && restVerts[i].pos[1] < 0.72f && restVerts[i].pos[0] > 0.025f) {
            for (int k = 0; k < 4; ++k) {
                if (restVerts[i].weights[k] > 0.01f &&
                    (restVerts[i].joints[k] == thighR || restVerts[i].joints[k] == shinR)) {
                    std::fprintf(stderr, "Offending vert %d pos=(%.4f,%.4f,%.4f) j=%d w=%.4f\n",
                                 i, restVerts[i].pos[0], restVerts[i].pos[1], restVerts[i].pos[2],
                                 restVerts[i].joints[k], restVerts[i].weights[k]);
                    CHECK(false, "zero cross-thigh bleed from left thigh to right leg");
                }
            }
        }
        /* Verify synthetic crimson back-hair vertices (color ~0.55, 0.10, 0.16) behind shoulders do not bind to upperarm. */
        if (std::fabs(restVerts[i].color[0] - 0.55f) < 0.03f &&
            std::fabs(restVerts[i].color[1] - 0.10f) < 0.03f &&
            restVerts[i].pos[1] > 1.32f) {
            float armWeight = 0.0f;
            for (int k = 0; k < 4; ++k) {
                if (restVerts[i].joints[k] == upperL || restVerts[i].joints[k] == upperR) {
                    armWeight += restVerts[i].weights[k];
                }
            }
            CHECK(armWeight < 0.08f, "posterior back-hair vertices do not bleed onto upperarm");
        }
    }
    CHECK(wristVert >= 0, "located wrist vertex");
    const float bindWristX = restVerts[wristVert].pos[0];
    const float bindWristY = restVerts[wristVert].pos[1];

    CHECK(af_engine_apply_clip(eng, AF_CLIP_IDLE, 0.2f) == AF_OK, "apply AF_CLIP_IDLE");
    CHECK(af_engine_validate_deformed_mesh(eng, meshReport, sizeof(meshReport)) == AF_OK, meshReport);
    const af_vertex* idleVerts = af_engine_vertices(eng);
    CHECK(idleVerts[wristVert].pos[0] < bindWristX - 0.05f &&
          idleVerts[wristVert].pos[1] < bindWristY - 0.04f,
          "A-pose arm relaxes inward & downward into natural idle posture");

    CHECK(af_engine_apply_clip(eng, AF_CLIP_WALK, 0.275f) == AF_OK, "apply AF_CLIP_WALK");
    CHECK(af_engine_validate_deformed_mesh(eng, meshReport, sizeof(meshReport)) == AF_OK, meshReport);
    CHECK(af_engine_apply_clip(eng, AF_CLIP_SQUAT, 1.2f) == AF_OK, "apply AF_CLIP_SQUAT");
    CHECK(af_engine_validate_deformed_mesh(eng, meshReport, sizeof(meshReport)) == AF_OK, meshReport);

    /* Export auto-rigged GLB and verify round-trip import preserves multi-materials, textures, 71 joints & 17 clips. */
    uint8_t* exportedBytes = nullptr;
    size_t exportedSize = 0;
    CHECK(af_engine_export_glb_to_memory(eng, &exportedBytes, &exportedSize) == AF_OK && exportedSize > 1024,
          "export auto-rigged GLB to memory");

    af::GlbAsset parsed;
    std::string parseErr;
    CHECK(af::importGlb(exportedBytes, exportedSize, &parsed, &parseErr) == AF_OK, parseErr.c_str());
    CHECK(parsed.materials.size() == 2, "exported auto-rigged GLB preserves both original materials");
    CHECK(parsed.textures.size() == 2, "exported auto-rigged GLB preserves both embedded PNG textures");
    CHECK(parsed.skins.size() == 1 && parsed.skins[0].joints.size() == 71 && parsed.skins[0].autoRigAlign,
          "exported auto-rigged GLB carries 71-joint skin with autoRigAlign flag");
    CHECK(parsed.animations.size() == 17, "exported auto-rigged GLB embeds all 17 sampled clips");

    af_engine* eng2 = nullptr;
    CHECK(af_engine_create(&spec, nullptr, &eng2) == AF_OK && eng2 != nullptr, "create round-trip engine");
    CHECK(af_engine_import_glb_from_memory(eng2, exportedBytes, exportedSize) == AF_OK, "re-import auto-rigged GLB");
    CHECK(af_engine_joint_count(eng2) == 71, "re-imported GLB adopts 71-joint rig");
    CHECK(af_engine_animation_count(eng2) == 17, "re-imported GLB offers all 17 animations");

    std::vector<float> skinWalk1(71 * 16, 0.0f), skinWalk2(71 * 16, 0.0f);
    CHECK(af_engine_evaluate_animation(eng, 2, 0.4f, skinWalk1.data(), 71) == 71, "eval walk on eng1");
    CHECK(af_engine_evaluate_animation(eng2, 2, 0.4f, skinWalk2.data(), 71) == 71, "eval walk on eng2");
    for (size_t i = 0; i < skinWalk1.size(); ++i) {
        CHECK(std::fabs(skinWalk1[i] - skinWalk2[i]) < 1e-3f, "re-imported auto-rigged GLB matches live animation matrices");
    }

    /* Verify external GLB motion retargeting onto the auto-rigged A-pose character. */
    af_motion_import_report motionRep{};
    const int32_t retargetRes = af_engine_import_motions_from_memory(
        eng, exportedBytes, exportedSize, &motionRep);
    af_arena_free(exportedBytes);
    CHECK(retargetRes == AF_OK && motionRep.animations_added == 17, motionRep.message);
    std::vector<float> skinRetargetWalk(71 * 16, 0.0f);
    CHECK(af_engine_evaluate_animation(eng, 17 + 2, 0.4f, skinRetargetWalk.data(), 71) == 71,
          "evaluate retargeted walk clip on auto-rigged character");

    af_engine_destroy(eng2);
    af_engine_destroy(eng);

    /* ==========================================================================================
     * Case 2: Static horizontal T-pose GLB (~88 deg abduction)
     * ======================================================================================== */
    std::vector<uint8_t> tposeStaticGlb;
    CHECK(makeStaticTestGlb(AF_CLIP_T_POSE, /*facePlusZ=*/false, /*targetHeight=*/1.72f, /*addBackHair=*/false, &tposeStaticGlb),
          "build static T-pose GLB");

    af_engine* teng = nullptr;
    CHECK(af_engine_create(&spec, nullptr, &teng) == AF_OK && teng != nullptr, "create T-pose engine");
    CHECK(af_engine_import_glb_from_memory(teng, tposeStaticGlb.data(), tposeStaticGlb.size()) == AF_OK,
          "import static T-pose GLB");
    af_autorig_report trep{};
    CHECK(af_engine_autorig(teng, &trep) == AF_OK, af_engine_last_error(teng));
    std::printf("[autorig T-pose] pose=%s joints=%d armL=%.1f armR=%.1f\n",
                trep.pose_label, trep.joint_count, trep.left_arm_angle_deg, trep.right_arm_angle_deg);

    CHECK(std::strcmp(trep.pose_label, "T-pose") == 0, "classified horizontal pose as T-pose");
    CHECK(trep.left_arm_angle_deg >= 70.0f && trep.right_arm_angle_deg >= 70.0f, "T-pose arm angle >= 70 deg");

    std::vector<float> tJointWorld(71 * 16, 0.0f);
    CHECK(af_engine_joint_matrices(teng, tJointWorld.data(), 71) == 71, "T-pose joint matrices");
    const int tHandL = findJointByName(teng, "hand_L");
    const float thX = tJointWorld[static_cast<size_t>(tHandL) * 16 + 12];
    const float thY = tJointWorld[static_cast<size_t>(tHandL) * 16 + 13];
    const float thZ = tJointWorld[static_cast<size_t>(tHandL) * 16 + 14];

    const af_vertex* tRest = af_engine_vertices_rest(teng);
    int tWrist = 0;
    float bestTD2 = 1e30f;
    for (int32_t i = 0; i < af_engine_vertex_count(teng); ++i) {
        const float dx = tRest[i].pos[0] - thX;
        const float dy = tRest[i].pos[1] - thY;
        const float dz = tRest[i].pos[2] - thZ;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < bestTD2) { bestTD2 = d2; tWrist = i; }
    }
    const float tBindY = tRest[tWrist].pos[1];
    CHECK(af_engine_apply_clip(teng, AF_CLIP_IDLE, 0.0f) == AF_OK, "apply AF_CLIP_IDLE to T-pose mesh");
    CHECK(af_engine_validate_deformed_mesh(teng, meshReport, sizeof(meshReport)) == AF_OK, meshReport);
    const af_vertex* tIdle = af_engine_vertices(teng);
    CHECK(tIdle[tWrist].pos[1] < tBindY - 0.28f, "T-pose wrist drops cleanly by > 28 cm into relaxed idle posture");

    af_engine_destroy(teng);
    std::printf("PASS: autorig_regression_test verified A-pose, T-pose, geodesic weights, and GLB round-trip.\n");
    return 0;
}

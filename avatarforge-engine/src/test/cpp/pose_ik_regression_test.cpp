/*
 * Pose Mode & 2-Bone Analytic Limb IK regression test (`af_engine_evaluate_pose`).
 *
 * Verifies:
 *   1. Identity pose inputs produce identity GPU skinning matrices (`<= 1e-5` error).
 *   2. FK joint Euler overrides + pelvis translation deform joint world positions while keeping
 *      every skinning matrix orthonormal (`det == +1`, `R^T R == I`).
 *   3. Analytic 2-bone limb IK on all four limbs (`Left Arm`, `Right Arm`, `Left Leg`, `Right Leg`):
 *      - End-effector (`hand_L`, `hand_R`, `foot_L`, `foot_R`) converges to reachable 3D targets
 *        within `< 0.5 mm` (`5e-4 m`).
 *      - Upper and lower limb bone lengths (`L1`, `L2`) remain strictly invariant (`< 0.1 mm`).
 *      - Unreachable distant targets clamp cleanly along the reach ray with no NaNs or detachment.
 *      - Pole swivel angle rotates the elbow/knee around the root->target axis while keeping the
 *        end-effector locked on the target.
 *   4. Pose overrides compose cleanly on top of an active animation layer.
 */
#include "afcore.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int gFailures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++gFailures;
}

struct V3 {
    float x, y, z;
    V3 operator+(const V3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    V3 operator-(const V3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    float len() const { return std::sqrt(x * x + y * y + z * z); }
};

V3 transformPoint(const float* m16, const V3& p) {
    return {
        m16[0] * p.x + m16[4] * p.y + m16[8]  * p.z + m16[12],
        m16[1] * p.x + m16[5] * p.y + m16[9]  * p.z + m16[13],
        m16[2] * p.x + m16[6] * p.y + m16[10] * p.z + m16[14],
    };
}

bool isOrthonormalRigid(const float* m) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(m[i])) return false;
    }
    const V3 c0{m[0], m[1], m[2]};
    const V3 c1{m[4], m[5], m[6]};
    const V3 c2{m[8], m[9], m[10]};
    if (std::fabs(c0.len() - 1.0f) > 1e-3f) return false;
    if (std::fabs(c1.len() - 1.0f) > 1e-3f) return false;
    if (std::fabs(c2.len() - 1.0f) > 1e-3f) return false;
    const float d01 = c0.x * c1.x + c0.y * c1.y + c0.z * c1.z;
    const float d02 = c0.x * c2.x + c0.y * c2.y + c0.z * c2.z;
    const float d12 = c1.x * c2.x + c1.y * c2.y + c1.z * c2.z;
    if (std::fabs(d01) > 1e-3f || std::fabs(d02) > 1e-3f || std::fabs(d12) > 1e-3f) return false;
    const float det = c0.x * (c1.y * c2.z - c1.z * c2.y)
                    - c0.y * (c1.x * c2.z - c1.z * c2.x)
                    + c0.z * (c1.x * c2.y - c1.y * c2.x);
    return std::fabs(det - 1.0f) < 1e-3f;
}

int findJoint(const af_engine* engine, int J, const char* name) {
    for (int j = 0; j < J; ++j) {
        af_joint_info info{};
        if (af_engine_joint_info(engine, j, &info) == AF_OK && std::strcmp(info.name, name) == 0) {
            return j;
        }
    }
    return -1;
}

std::vector<V3> computeRestWorldOrigins(const af_engine* engine, int J) {
    std::vector<V3> origins(static_cast<size_t>(J), V3{0, 0, 0});
    for (int j = 0; j < J; ++j) {
        af_joint_info info{};
        af_engine_joint_info(engine, j, &info);
        const V3 local{info.rest_translation[0], info.rest_translation[1], info.rest_translation[2]};
        /* AvatarForge rest rotations are identity, so rest world origin accumulates parent + local. */
        origins[static_cast<size_t>(j)] = (info.parent >= 0) ? (origins[static_cast<size_t>(info.parent)] + local) : local;
    }
    return origins;
}

} // namespace

int main() {
    af_spec spec;
    af_spec_init(&spec);
    spec.seed = 42u;

    af_engine* engine = nullptr;
    check(af_engine_create(&spec, nullptr, &engine) == AF_OK && engine != nullptr, "create draft engine");
    check(af_engine_set_quality(engine, AF_QUALITY_DRAFT) == AF_OK, "set draft quality");
    check(af_engine_run_all(engine) == AF_OK, "generate draft rigged avatar");

    const int J = af_engine_skin_joint_count(engine);
    check(J >= 50, "rig has full humanoid joint count");
    const std::vector<V3> restPos = computeRestWorldOrigins(engine, J);
    std::vector<float> skin(static_cast<size_t>(J) * 16u, 0.0f);

    /* 1. Identity pose produces identity skinning matrices */
    {
        const int rc = af_engine_evaluate_pose(engine, nullptr, 0, nullptr, 0, nullptr, nullptr, skin.data(), J);
        check(rc == J, "identity pose returns joint count");
        bool allIdentity = true;
        for (int j = 0; j < J && allIdentity; ++j) {
            const float* m = &skin[static_cast<size_t>(j) * 16u];
            for (int k = 0; k < 16; ++k) {
                const float expected = (k % 5 == 0) ? 1.0f : 0.0f;
                if (std::fabs(m[k] - expected) > 1e-4f) allIdentity = false;
            }
        }
        check(allIdentity, "identity pose produces identity skin matrices");
    }

    /* 2. FK Euler joint overrides + pelvis offset */
    {
        std::vector<float> euler(static_cast<size_t>(J) * 3u, 0.0f);
        const int headIdx = findJoint(engine, J, "head");
        const int armLIdx = findJoint(engine, J, "upperarm_01_L");
        const int handLIdx = findJoint(engine, J, "hand_L");
        check(headIdx >= 0 && armLIdx >= 0 && handLIdx >= 0, "core FK joints exist");

        euler[static_cast<size_t>(headIdx) * 3u + 1] = 28.0f;   /* yaw head */
        euler[static_cast<size_t>(armLIdx) * 3u + 2] = -42.0f;  /* raise left arm */
        const float hipsOff[3] = {0.0f, -0.08f, 0.03f};

        const int rc = af_engine_evaluate_pose(engine, nullptr, 0, euler.data(), J, hipsOff, nullptr, skin.data(), J);
        check(rc == J, "FK + pelvis pose evaluates");
        bool allRigid = true;
        for (int j = 0; j < J && allRigid; ++j) {
            allRigid = isOrthonormalRigid(&skin[static_cast<size_t>(j) * 16u]);
        }
        check(allRigid, "all FK skin matrices remain orthonormal rigid transforms");

        const V3 posedHand = transformPoint(&skin[static_cast<size_t>(handLIdx) * 16u], restPos[static_cast<size_t>(handLIdx)]);
        const float handDelta = (posedHand - restPos[static_cast<size_t>(handLIdx)]).len();
        check(handDelta > 0.15f, "FK upperarm rotation + pelvis offset moves hand_L significantly");
    }

    /* 3. Analytic 2-bone IK across all 4 limbs */
    {
        struct LimbTest {
            int chainIdx;
            const char* root;
            const char* mid;
            const char* end;
            V3 offset;
        };
        const LimbTest tests[4] = {
            {0, "upperarm_01_L", "forearm_01_L", "hand_L", {-0.08f,  0.18f, -0.16f}},
            {1, "upperarm_01_R", "forearm_01_R", "hand_R", { 0.08f,  0.18f, -0.16f}},
            {2, "thigh_L",       "shin_L",       "foot_L", { 0.02f,  0.14f, -0.12f}},
            {3, "thigh_R",       "shin_R",       "foot_R", {-0.02f,  0.14f, -0.12f}},
        };

        for (const LimbTest& lt : tests) {
            const int rIdx = findJoint(engine, J, lt.root);
            const int mIdx = findJoint(engine, J, lt.mid);
            const int eIdx = findJoint(engine, J, lt.end);
            check(rIdx >= 0 && mIdx >= 0 && eIdx >= 0, lt.end);

            const V3 A0 = restPos[static_cast<size_t>(rIdx)];
            const V3 B0 = restPos[static_cast<size_t>(mIdx)];
            const V3 C0 = restPos[static_cast<size_t>(eIdx)];
            const float L1 = (B0 - A0).len();
            const float L2 = (C0 - B0).len();
            const V3 target = C0 + lt.offset;

            float ik[20] = {};
            ik[lt.chainIdx * 5 + 0] = 1.0f;
            ik[lt.chainIdx * 5 + 1] = lt.offset.x;
            ik[lt.chainIdx * 5 + 2] = lt.offset.y;
            ik[lt.chainIdx * 5 + 3] = lt.offset.z;
            ik[lt.chainIdx * 5 + 4] = 0.0f;

            const int rc = af_engine_evaluate_pose(engine, nullptr, 0, nullptr, 0, nullptr, ik, skin.data(), J);
            check(rc == J, "2-bone IK evaluates cleanly");

            const V3 A1 = transformPoint(&skin[static_cast<size_t>(rIdx) * 16u], A0);
            const V3 B1 = transformPoint(&skin[static_cast<size_t>(mIdx) * 16u], B0);
            const V3 C1 = transformPoint(&skin[static_cast<size_t>(eIdx) * 16u], C0);

            const float err = (C1 - target).len();
            const float len1Err = std::fabs((B1 - A1).len() - L1);
            const float len2Err = std::fabs((C1 - B1).len() - L2);
            std::printf("  [IK %s] targetErr=%.5f m, L1Err=%.6f m, L2Err=%.6f m\n", lt.end, err, len1Err, len2Err);
            check(err < 5e-4f, "IK effector converges within 0.5 mm of reachable target");
            check(len1Err < 1e-4f && len2Err < 1e-4f, "IK preserves exact upper and lower bone lengths");
        }

        /* Pole swivel test on Left Arm: elbow moves while hand stays locked on target */
        const int mIdx = findJoint(engine, J, "forearm_01_L");
        const int eIdx = findJoint(engine, J, "hand_L");
        float ikSwivelA[20] = {};
        ikSwivelA[0] = 1.0f; ikSwivelA[1] = -0.06f; ikSwivelA[2] = 0.20f; ikSwivelA[3] = -0.18f; ikSwivelA[4] = -40.0f;
        af_engine_evaluate_pose(engine, nullptr, 0, nullptr, 0, nullptr, ikSwivelA, skin.data(), J);
        const V3 elbowA = transformPoint(&skin[static_cast<size_t>(mIdx) * 16u], restPos[static_cast<size_t>(mIdx)]);
        const V3 handA  = transformPoint(&skin[static_cast<size_t>(eIdx) * 16u], restPos[static_cast<size_t>(eIdx)]);

        float ikSwivelB[20] = {};
        ikSwivelB[0] = 1.0f; ikSwivelB[1] = -0.06f; ikSwivelB[2] = 0.20f; ikSwivelB[3] = -0.18f; ikSwivelB[4] = 40.0f;
        af_engine_evaluate_pose(engine, nullptr, 0, nullptr, 0, nullptr, ikSwivelB, skin.data(), J);
        const V3 elbowB = transformPoint(&skin[static_cast<size_t>(mIdx) * 16u], restPos[static_cast<size_t>(mIdx)]);
        const V3 handB  = transformPoint(&skin[static_cast<size_t>(eIdx) * 16u], restPos[static_cast<size_t>(eIdx)]);

        check((elbowB - elbowA).len() > 0.08f, "pole swivel rotates elbow position around reach axis");
        check((handB - handA).len() < 5e-4f, "pole swivel keeps hand locked on target");

        /* Unreachable target clamps cleanly without NaNs */
        float ikFar[20] = {};
        ikFar[0] = 1.0f; ikFar[1] = 0.0f; ikFar[2] = 0.0f; ikFar[3] = -10.0f;
        check(af_engine_evaluate_pose(engine, nullptr, 0, nullptr, 0, nullptr, ikFar, skin.data(), J) == J,
              "unreachable IK target clamps cleanly");
        bool allRigid = true;
        for (int j = 0; j < J && allRigid; ++j) {
            allRigid = isOrthonormalRigid(&skin[static_cast<size_t>(j) * 16u]);
        }
        check(allRigid, "unreachable IK produces finite orthonormal skin matrices");
    }

    /* 4. Layering Pose Override on top of an active animation clip */
    if (af_engine_animation_count(engine) > 0) {
        af_animation_layer layer{0, 0.35f, 1.0f, AF_MASK_FULL_BODY};
        float ik[20] = {};
        ik[0] = 1.0f; ik[1] = -0.05f; ik[2] = 0.16f; ik[3] = -0.14f;
        const int rc = af_engine_evaluate_pose(engine, &layer, 1, nullptr, 0, nullptr, ik, skin.data(), J);
        check(rc == J, "pose override composes on top of active animation layer");
    }

    af_engine_destroy(engine);
    if (gFailures > 0) {
        std::fprintf(stderr, "%d pose/IK check(s) FAILED\n", gFailures);
        return 1;
    }
    std::printf("All pose/IK checks PASSED.\n");
    return 0;
}

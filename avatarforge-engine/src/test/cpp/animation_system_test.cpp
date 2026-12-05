/*
 * The animation system of the engine, checked on real data: a generated avatar, the file the app
 * would write for it, and two rigged GLB files from outside the engine.
 *
 *   usage: af_animation_system_test <directory with humanoid_motion_pack.glb and rigged_test_figure.glb>
 *
 * The avatar goes the way it goes in the app: generated, exported, and imported into a second
 * engine, which is the one the renderer shows. Everything below runs on that second engine unless
 * it says otherwise.
 *
 *   SKELETON AND CLIPS   every animation gives rigid, finite matrices; looping ones end where
 *                        they start; a squat keeps the feet on the floor; a walk alternates feet.
 *   SKIN WEIGHTS         no vertex is pulled by an arm and a leg; a shin vertex follows the leg.
 *   BLENDING AND LAYERS  weight 0 and 1 give the single clips; a crossfade lies between; a masked
 *                        layer moves the joints it covers and leaves the others to the base clip.
 *   RETARGETING          humanoid_motion_pack.glb (Mixamo names, T pose, centimetres, bone-aligned
 *                        joints, turned 25 degrees: tools/glb_figures/make_humanoid_pack.py) drives
 *                        the avatar: arms overhead, the LEFT knee lifted, a quarter turn to the
 *                        left, a hop of the right height, a stride whose travel is taken out.
 *                        rigged_test_figure.glb (seven joints) is refused with the reason.
 *   FACE                 the face rig survives the file; its packed form (what the vertex shader
 *                        evaluates) equals the engine's own morph offsets; jawOpen parts the lips;
 *                        channels add up; a file from elsewhere has no face rig. The GLSL of the
 *                        two vertex shaders, run here as C++ on the block the renderer uploads,
 *                        gives those offsets too.
 *   PLAYBACK             the player the renderer runs (af_anim_player.h): play, pause and resume,
 *                        speed, looping and its counter, a clip that ends, seeking, a crossfade
 *                        and one that is interrupted, an overlay and a one-shot gesture - and the
 *                        layers it hands to the engine give the poses they should.
 */
#include "afcore.h"
#include "af_anim_player.h"
#include "af_glsl_face_generated.h"   /* afFaceDelta() of the vertex shaders, as C++ (see CMakeLists) */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int gFailures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++gFailures;
}
void check(bool ok, const std::string& what) { check(ok, what.c_str()); }

void onLog(void*, int, const char*) {}

struct V3 {
    float x = 0, y = 0, z = 0;
    V3() = default;
    V3(float a, float b, float c) : x(a), y(b), z(c) {}
};
V3 operator-(const V3& a, const V3& b) { return V3(a.x - b.x, a.y - b.y, a.z - b.z); }
V3 operator+(const V3& a, const V3& b) { return V3(a.x + b.x, a.y + b.y, a.z + b.z); }
float length(const V3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

V3 transform(const float* m, const V3& p) {
    return V3(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
              m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]);
}

V3 rotateByQuat(const float* q, const V3& v) {
    /* v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v) */
    const V3 u(q[0], q[1], q[2]);
    const V3 c1(u.y * v.z - u.z * v.y + q[3] * v.x, u.z * v.x - u.x * v.z + q[3] * v.y, u.x * v.y - u.y * v.x + q[3] * v.z);
    const V3 c2(u.y * c1.z - u.z * c1.y, u.z * c1.x - u.x * c1.z, u.x * c1.y - u.y * c1.x);
    return V3(v.x + 2.0f * c2.x, v.y + 2.0f * c2.y, v.z + 2.0f * c2.z);
}

void multiplyQuat(const float* a, const float* b, float* out) {
    out[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    out[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    out[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    out[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}

/* A general 4x4 inverse (column-major), for "this joint relative to its parent". */
bool invert(const float* m, float* out) {
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (std::fabs(det) < 1e-12f) return false;
    for (int i = 0; i < 16; ++i) out[i] = inv[i] / det;
    return true;
}

void multiply(const float* a, const float* b, float* out) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            out[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
        }
    }
}

float maxDifference(const float* a, const float* b, int count) {
    float worst = 0.0f;
    for (int i = 0; i < count; ++i) worst = std::max(worst, std::fabs(a[i] - b[i]));
    return worst;
}

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/* The model one engine holds, with what a test needs to ask about its joints. */
struct Model {
    af_engine* engine = nullptr;
    int joints = 0;
    std::vector<af_joint_info> info;
    std::vector<V3> rest;                 /* where each joint is in the bind pose */

    void read(af_engine* e) {
        engine = e;
        joints = af_engine_joint_count(e);
        info.assign(static_cast<size_t>(std::max(joints, 0)), af_joint_info{});
        rest.assign(info.size(), V3());
        std::vector<float> worldRot(info.size() * 4, 0.0f);
        for (int j = 0; j < joints; ++j) {
            af_engine_joint_info(e, j, &info[static_cast<size_t>(j)]);
            const af_joint_info& ji = info[static_cast<size_t>(j)];
            const V3 t(ji.rest_translation[0], ji.rest_translation[1], ji.rest_translation[2]);
            float* q = &worldRot[static_cast<size_t>(j) * 4];
            if (ji.parent < 0) {
                rest[static_cast<size_t>(j)] = t;
                std::memcpy(q, ji.rest_rotation, 4 * sizeof(float));
            } else {
                const float* pq = &worldRot[static_cast<size_t>(ji.parent) * 4];
                rest[static_cast<size_t>(j)] = rest[static_cast<size_t>(ji.parent)] + rotateByQuat(pq, t);
                multiplyQuat(pq, ji.rest_rotation, q);
            }
        }
    }
    int joint(const char* name) const {
        for (int j = 0; j < joints; ++j) if (std::strcmp(info[static_cast<size_t>(j)].name, name) == 0) return j;
        return -1;
    }
    int animation(const char* name) const {
        const int n = af_engine_animation_count(engine);
        for (int a = 0; a < n; ++a) {
            char buffer[64] = {0};
            af_engine_animation_name(engine, a, buffer, sizeof(buffer));
            if (std::strcmp(buffer, name) == 0) return a;
        }
        return -1;
    }
    std::vector<float> pose(int animation, float t) const {
        std::vector<float> m(static_cast<size_t>(joints) * 16, 0.0f);
        af_engine_evaluate_animation(engine, animation, t, m.data(), joints);
        return m;
    }
    std::vector<float> layers(const std::vector<af_animation_layer>& l) const {
        std::vector<float> m(static_cast<size_t>(joints) * 16, 0.0f);
        af_engine_evaluate_layers(engine, l.data(), static_cast<int32_t>(l.size()), m.data(), joints);
        return m;
    }
    /* Where a joint is under a pose: its skin matrix moves its bind position. */
    V3 at(const std::vector<float>& m, int j) const { return transform(&m[static_cast<size_t>(j) * 16], rest[static_cast<size_t>(j)]); }
    V3 at(const std::vector<float>& m, const char* name) const { return at(m, joint(name)); }
    /* The joint's own motion, with its parent's taken out. */
    void relative(const std::vector<float>& m, int j, float* out) const {
        const int parent = info[static_cast<size_t>(j)].parent;
        if (parent < 0) { std::memcpy(out, &m[static_cast<size_t>(j) * 16], 16 * sizeof(float)); return; }
        float inv[16];
        if (!invert(&m[static_cast<size_t>(parent) * 16], inv)) { std::memset(out, 0, 16 * sizeof(float)); return; }
        multiply(inv, &m[static_cast<size_t>(j) * 16], out);
    }
};

bool rigid(const std::vector<float>& m, int joints) {
    for (int j = 0; j < joints; ++j) {
        const float* a = &m[static_cast<size_t>(j) * 16];
        for (int k = 0; k < 16; ++k) if (!std::isfinite(a[k])) return false;
        const float det = a[0] * (a[5] * a[10] - a[9] * a[6]) - a[4] * (a[1] * a[10] - a[9] * a[2]) + a[8] * (a[1] * a[6] - a[5] * a[2]);
        if (std::fabs(det - 1.0f) > 2e-3f) return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s <directory with humanoid_motion_pack.glb and rigged_test_figure.glb>\n", argv[0]);
        return 2;
    }
    const std::string assets = argv[1];
    const std::vector<uint8_t> pack = readFile(assets + "/humanoid_motion_pack.glb");
    const std::vector<uint8_t> sevenJoints = readFile(assets + "/rigged_test_figure.glb");
    check(pack.size() > 1000 && sevenJoints.size() > 1000, "both test files are there");
    if (pack.empty() || sevenJoints.empty()) return 1;

    af_spec spec;
    af_spec_init(&spec);
    spec.sex = AF_SEX_FEMALE;
    spec.build = AF_BUILD_ATHLETIC;
    spec.hair_style = AF_HAIR_MEDIUM;
    spec.outfit = AF_OUTFIT_TSHIRT;
    spec.seed = 4242;
    spec.height_m = 1.70f;
    af_callbacks cb{};
    cb.on_log = onLog;

    af_engine* gen = nullptr;
    check(af_engine_create(&spec, &cb, &gen) == AF_OK && gen, "create the generating engine");
    af_engine_set_quality(gen, AF_QUALITY_DRAFT);
    check(af_engine_run_all(gen) == AF_OK, "generate an avatar (draft)");
    uint8_t* bytes = nullptr;
    size_t size = 0;
    check(af_engine_export_glb_to_memory(gen, &bytes, &size) == AF_OK && bytes && size > 1000, "export it");
    af_engine* shown = nullptr;
    check(af_engine_create(&spec, &cb, &shown) == AF_OK && shown, "create the engine the renderer would hold");
    check(af_engine_import_glb_from_memory(shown, bytes, size) == AF_OK, "import the exported file");

    Model m;
    m.read(shown);
    const int J = m.joints;
    const int builtIn = af_engine_animation_count(shown);
    std::printf("INFO joints=%d vertices=%d built-in animations=%d\n", J, af_engine_vertex_count(shown), builtIn);
    check(J > 50 && builtIn == AF_CLIP_COUNT - 1, "the imported avatar has its skeleton and every built-in clip");

    /* ================================================================ skeleton and clips ==== */
    {
        bool allRigid = true, loopsClose = true, infoSane = true;
        float worstLoop = 0.0f;
        for (int a = 0; a < builtIn; ++a) {
            af_animation_info info{};
            if (af_engine_animation_info(shown, a, &info) != AF_OK || info.duration <= 0.0f || info.frames < 2 || info.source != 0 ||
                info.name[0] == 0 || std::fabs(info.duration - af_engine_animation_duration(shown, a)) > 1e-6f) infoSane = false;
            for (int k = 0; k <= 4; ++k) {
                if (!rigid(m.pose(a, info.duration * static_cast<float>(k) / 4.0f), J)) allRigid = false;
            }
            if (info.looping) {
                const std::vector<float> first = m.pose(a, 0.0f), last = m.pose(a, info.duration);
                for (int j = 0; j < J; ++j) worstLoop = std::max(worstLoop, length(m.at(first, j) - m.at(last, j)));
            }
        }
        if (worstLoop > 0.002f) loopsClose = false;
        std::printf("INFO looping clips: the last pose is within %.2f mm of the first\n", worstLoop * 1000.0f);
        check(infoSane, "every built-in animation reports a name, a duration and its frames");
        check(allRigid, "every built-in animation gives finite, rigid joint matrices at five times");
        check(loopsClose, "every clip marked as looping ends where it starts (2 mm)");
        for (const char* name : {"idle", "walk", "run", "jump", "dance", "wave", "hold_hat"}) {
            check(m.animation(name) >= 0, std::string("built-in clip '") + name + "' is offered");
        }
        af_animation_info idle{}, jump{};
        af_engine_animation_info(shown, m.animation("idle"), &idle);
        af_engine_animation_info(shown, m.animation("jump"), &jump);
        check(idle.looping == 1 && jump.looping == 0 && jump.moves_root == 1, "idle loops; jump does not, and moves the root");

        /* Squat: the hips come down by more than a third of a metre and the feet stay put. */
        const int squat = m.animation("squat");
        const float squatMid = af_engine_animation_duration(shown, squat) * 0.5f;
        const std::vector<float> rest = m.pose(-1, 0.0f), bottom = m.pose(squat, squatMid);
        const float hipsDrop = m.at(rest, "hips").y - m.at(bottom, "hips").y;
        const float footL = std::fabs(m.at(bottom, "foot_L").y - m.at(rest, "foot_L").y);
        const float footR = std::fabs(m.at(bottom, "foot_R").y - m.at(rest, "foot_R").y);
        std::printf("INFO squat: hips drop %.3f m, ankles move %.1f mm and %.1f mm vertically\n", hipsDrop, footL * 1000.0f, footR * 1000.0f);
        check(hipsDrop > 0.33f, "squat lowers the hips by more than a third of a metre");
        check(footL < 0.03f && footR < 0.03f, "squat keeps both ankles within 3 cm of where they stand");

        /* Walk: half a cycle apart, the other foot is in front. The figure faces -Z. */
        const int walk = m.animation("walk");
        const float period = af_engine_animation_duration(shown, walk);
        float bestLead = 0.0f, bestTime = 0.0f;
        for (int k = 0; k < 20; ++k) {
            const float t = period * static_cast<float>(k) / 20.0f;
            const std::vector<float> p = m.pose(walk, t);
            const float lead = m.at(p, "foot_R").z - m.at(p, "foot_L").z;      /* > 0: the _L foot is in front */
            if (lead > bestLead) { bestLead = lead; bestTime = t; }
        }
        const std::vector<float> opposite = m.pose(walk, std::fmod(bestTime + period * 0.5f, period));
        const float otherLead = m.at(opposite, "foot_L").z - m.at(opposite, "foot_R").z;
        std::printf("INFO walk: one foot leads by %.3f m, half a cycle later the other by %.3f m\n", bestLead, otherLead);
        check(bestLead > 0.25f && otherLead > 0.25f && std::fabs(bestLead - otherLead) < 0.05f, "walk puts each foot in front in turn, by the same stride");
        std::vector<float> scratch(static_cast<size_t>(J) * 16, 0.0f);
        check(af_engine_evaluate_animation(shown, builtIn, 0.0f, scratch.data(), J) < 0 && af_engine_evaluate_animation(shown, 0, 0.0f, nullptr, J) < 0 &&
              af_engine_evaluate_animation(shown, 0, 0.0f, scratch.data(), J - 1) < 0, "an animation index past the end, a null output and a short output are refused");
    }

    /* ================================================================ skin weights ========== */
    {
        /* Which joints belong to an arm and which to a leg, by name. */
        std::vector<char> arm(static_cast<size_t>(J), 0), leg(static_cast<size_t>(J), 0);
        for (int j = 0; j < J; ++j) {
            const std::string name = m.info[static_cast<size_t>(j)].name;
            auto has = [&](const char* part) { return name.find(part) != std::string::npos; };
            if (has("upperarm") || has("forearm") || has("hand") || has("thumb") || has("index") || has("middle") || has("ring") || has("pinky")) arm[static_cast<size_t>(j)] = 1;
            if (has("thigh") || has("shin") || has("foot") || has("toe")) leg[static_cast<size_t>(j)] = 1;
        }
        const af_vertex* v = af_engine_vertices_rest(shown) ? af_engine_vertices_rest(shown) : af_engine_vertices(shown);
        const int V = af_engine_vertex_count(shown);
        int both = 0, unweighted = 0, shinVertices = 0, shinFollowsLeg = 0;
        const V3 knee = m.rest[static_cast<size_t>(m.joint("shin_L"))], ankle = m.rest[static_cast<size_t>(m.joint("foot_L"))];
        for (int i = 0; i < V && v; ++i) {
            float armWeight = 0.0f, legWeight = 0.0f, total = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const int j = v[i].joints[k];
                if (j >= J) continue;
                total += v[i].weights[k];
                if (arm[static_cast<size_t>(j)]) armWeight += v[i].weights[k];
                if (leg[static_cast<size_t>(j)]) legWeight += v[i].weights[k];
            }
            if (total < 0.99f) ++unweighted;
            if (armWeight > 0.02f && legWeight > 0.02f) ++both;
            /* A vertex in the middle third of the _L shin, near its axis. */
            const float along = (v[i].pos[1] - ankle.y) / (knee.y - ankle.y);
            if (along > 0.35f && along < 0.65f && std::fabs(v[i].pos[0] - knee.x) < 0.07f && std::fabs(v[i].pos[2] - knee.z) < 0.09f) {
                ++shinVertices;
                if (legWeight > 0.98f) ++shinFollowsLeg;
            }
        }
        std::printf("INFO weights: %d vertices, %d with arm and leg weight, %d mid-shin vertices of which %d follow only the leg\n", V, both, shinVertices, shinFollowsLeg);
        check(v != nullptr && unweighted == 0, "every vertex has weights that add up to one");
        check(both == 0, "no vertex is pulled by an arm joint and a leg joint");
        check(shinVertices > 20 && shinFollowsLeg == shinVertices, "the vertices of the mid shin follow only leg joints");
    }

    /* ================================================================ blending and layers === */
    {
        const int walk = m.animation("walk"), run = m.animation("run"), wave = m.animation("wave");
        const std::vector<float> walkPose = m.pose(walk, 0.3f), runPose = m.pose(run, 0.2f), wavePose = m.pose(wave, 1.0f);
        const int n = J * 16;
        check(maxDifference(m.layers({{walk, 0.3f, 1.0f, AF_MASK_FULL_BODY}}).data(), walkPose.data(), n) < 1e-5f, "one layer at weight 1 is the clip itself");
        check(maxDifference(m.layers({{walk, 0.3f, 1.0f, AF_MASK_FULL_BODY}, {run, 0.2f, 0.0f, AF_MASK_FULL_BODY}}).data(), walkPose.data(), n) < 1e-5f,
              "a second layer at weight 0 changes nothing");
        check(maxDifference(m.layers({{walk, 0.3f, 1.0f, AF_MASK_FULL_BODY}, {run, 0.2f, 1.0f, AF_MASK_FULL_BODY}}).data(), runPose.data(), n) < 1e-5f,
              "a second layer at weight 1 replaces the first");
        const std::vector<float> half = m.layers({{walk, 0.3f, 1.0f, AF_MASK_FULL_BODY}, {run, 0.2f, 0.5f, AF_MASK_FULL_BODY}});
        check(rigid(half, J), "a crossfade at one half gives rigid matrices");
        {
            /* Between the two: each joint's own turn is half-way, so it is as far from one clip as from the other. */
            bool between = true;
            float worst = 0.0f;
            for (int j = 0; j < J; ++j) {
                float a[16], b[16], h[16];
                m.relative(walkPose, j, a); m.relative(runPose, j, b); m.relative(half, j, h);
                const float span = maxDifference(a, b, 16), toA = maxDifference(h, a, 16), toB = maxDifference(h, b, 16);
                if (span < 0.02f) continue;
                worst = std::max(worst, std::max(toA, toB) / span);
                if (toA > span * 0.85f || toB > span * 0.85f) between = false;
            }
            std::printf("INFO crossfade at 0.5: no joint is further than %.0f %% of the way from either clip\n", worst * 100.0f);
            check(between, "a crossfade at one half lies between the two clips, joint by joint");
        }
        /* A wave over a walk: the upper body waves, the rest walks. */
        const std::vector<float> mixed = m.layers({{walk, 0.3f, 1.0f, AF_MASK_FULL_BODY}, {wave, 1.0f, 1.0f, AF_MASK_UPPER_BODY}});
        float worstCovered = 0.0f, worstOther = 0.0f;
        int covered = 0;
        for (int j = 0; j < J; ++j) {
            float a[16], b[16];
            m.relative(mixed, j, a);
            if (af_engine_joint_mask_weight(shown, AF_MASK_UPPER_BODY, j) > 0.5f) {
                m.relative(wavePose, j, b);
                worstCovered = std::max(worstCovered, maxDifference(a, b, 16));
                ++covered;
            } else {
                m.relative(walkPose, j, b);
                worstOther = std::max(worstOther, maxDifference(a, b, 16));
            }
        }
        std::printf("INFO wave over walk: %d of %d joints covered; covered differ from the wave by %.2g, the others from the walk by %.2g\n",
                    covered, J, worstCovered, worstOther);
        check(covered > 10 && covered < J - 10, "the upper-body mask covers part of the skeleton");
        check(worstCovered < 2e-4f, "joints under the mask move as the layered clip says");
        check(worstOther < 2e-4f, "joints outside the mask move as the base clip says");
        check(length(m.at(mixed, "foot_L") - m.at(walkPose, "foot_L")) < 1e-4f && length(m.at(mixed, "foot_R") - m.at(walkPose, "foot_R")) < 1e-4f,
              "the feet are where the walk alone puts them");

        /* The masks themselves. */
        bool partition = true, armsSplit = true, headInUpper = true;
        for (int j = 0; j < J; ++j) {
            const float up = af_engine_joint_mask_weight(shown, AF_MASK_UPPER_BODY, j), low = af_engine_joint_mask_weight(shown, AF_MASK_LOWER_BODY, j);
            const float l = af_engine_joint_mask_weight(shown, AF_MASK_LEFT_ARM, j), r = af_engine_joint_mask_weight(shown, AF_MASK_RIGHT_ARM, j);
            const float arms = af_engine_joint_mask_weight(shown, AF_MASK_ARMS, j), head = af_engine_joint_mask_weight(shown, AF_MASK_HEAD, j);
            if (up + low != 1.0f || af_engine_joint_mask_weight(shown, AF_MASK_FULL_BODY, j) != 1.0f) partition = false;
            if (l + r > 1.0f || arms != std::max(l, r) || (arms > 0.5f && up < 0.5f)) armsSplit = false;
            if (head > 0.5f && up < 0.5f) headInUpper = false;
        }
        check(partition, "upper and lower body together are the whole skeleton, with no joint in both");
        check(armsSplit, "the two arm masks do not overlap, add up to the arms mask and lie in the upper body");
        check(headInUpper && af_engine_joint_mask_weight(shown, AF_MASK_HEAD, m.joint("head")) == 1.0f, "the head mask holds the head and lies in the upper body");
        check(af_engine_joint_mask_weight(shown, AF_MASK_LOWER_BODY, m.joint("hips")) == 1.0f && af_engine_joint_mask_weight(shown, AF_MASK_LOWER_BODY, m.joint("thigh_L")) == 1.0f &&
              af_engine_joint_mask_weight(shown, AF_MASK_LEFT_ARM, m.joint("upperarm_01_L")) == 1.0f && af_engine_joint_mask_weight(shown, AF_MASK_RIGHT_ARM, m.joint("hand_R")) == 1.0f,
              "hips and thigh are lower body; the _L upper arm and the _R hand are in their arm masks");
        std::vector<float> scratch(static_cast<size_t>(n), 0.0f);
        const af_animation_layer bad[1] = {{9999, 0.0f, 1.0f, AF_MASK_FULL_BODY}};
        check(af_engine_evaluate_layers(shown, nullptr, 1, scratch.data(), J) < 0 && af_engine_evaluate_layers(shown, bad, 1, scratch.data(), J) < 0 &&
              af_engine_evaluate_layers(nullptr, bad, 1, scratch.data(), J) < 0, "bad arguments to the layer evaluation are refused");
    }

    /* ================================================================ retargeting =========== */
    {
        /* Refusals first: nothing may change. */
        af_motion_import_report refused{};
        const int32_t rcSeven = af_engine_import_motions_from_memory(shown, sevenJoints.data(), sevenJoints.size(), &refused);
        std::printf("INFO seven-joint figure: rc=%d \"%s\"\n", rcSeven, refused.message);
        check(rcSeven == AF_ERR_UNSUPPORTED && refused.compatible == 0 && refused.animations_added == 0, "a seven-joint figure is refused as not a humanoid this rig can follow");
        check(std::strstr(refused.message, "missing") != nullptr && std::strstr(refused.message, "forearm") != nullptr, "the refusal names what is missing");
        check(af_engine_animation_count(shown) == builtIn, "a refused file adds nothing");
        af_motion_import_report broken{};
        std::vector<uint8_t> cut(pack.begin(), pack.begin() + static_cast<std::ptrdiff_t>(pack.size() / 3));
        check(af_engine_import_motions_from_memory(shown, cut.data(), cut.size(), &broken) < 0 && broken.message[0] != 0 && af_engine_animation_count(shown) == builtIn,
              "a truncated file is refused with a message and adds nothing");
        check(af_engine_import_motions_from_memory(shown, nullptr, 0, &broken) == AF_ERR_INVALID_ARG, "no data is refused");

        af_motion_import_report report{};
        const int32_t rc = af_engine_import_motions_from_memory(shown, pack.data(), pack.size(), &report);
        std::printf("INFO pack: rc=%d \"%s\"\n", rc, report.message);
        check(rc == AF_OK && report.compatible == 1, "the humanoid pack is accepted");
        check(report.source_joints == 27 && report.recognised_joints == 24, "24 of its 27 joints are recognised (the three end joints are not)");
        check(report.mapped_joints == 24, "24 joints of the avatar follow the file");
        check(report.animations_in_file == 5 && report.animations_added == 5 && af_engine_animation_count(shown) == builtIn + 5, "all five animations are added after the built-in ones");

        const int armsUp = m.animation("Arms Up"), kneeLift = m.animation("Knee Lift"), turnLeft = m.animation("Turn Left");
        const int hop = m.animation("Hop"), stride = m.animation("Stride Ahead");
        check(armsUp >= 0 && kneeLift >= 0 && turnLeft >= 0 && hop >= 0 && stride >= 0, "they keep the names the file gives them");
        if (armsUp < 0 || kneeLift < 0 || turnLeft < 0 || hop < 0 || stride < 0) return 1;
        bool allRigid = true;
        for (int a = builtIn; a < builtIn + 5; ++a) {
            af_animation_info info{};
            af_engine_animation_info(shown, a, &info);
            if (info.source != 1) allRigid = false;
            for (int k = 0; k <= 4; ++k) if (!rigid(m.pose(a, info.duration * static_cast<float>(k) / 4.0f), J)) allRigid = false;
        }
        check(allRigid, "every retargeted animation is marked as coming from a file and gives rigid matrices");

        const std::vector<float> rest = m.pose(-1, 0.0f);
        /* Arms Up: the file's rest is a T pose, the avatar's has the arms down. */
        {
            const std::vector<float> t0 = m.pose(armsUp, 0.0f), t1 = m.pose(armsUp, 1.0f);
            const float shoulderY = m.at(t0, "upperarm_01_L").y;
            const V3 l0 = m.at(t0, "hand_L"), r0 = m.at(t0, "hand_R"), l1 = m.at(t1, "hand_L"), r1 = m.at(t1, "hand_R");
            const float headY = m.at(t1, "head").y;
            std::printf("INFO Arms Up: at 0 s the hands are at x=%.2f and x=%.2f, %.0f mm and %.0f mm from shoulder height; at 1 s they are %.2f m and %.2f m above the head joint\n",
                        l0.x, r0.x, std::fabs(l0.y - shoulderY) * 1000.0f, std::fabs(r0.y - shoulderY) * 1000.0f, l1.y - headY, r1.y - headY);
            check(std::fabs(l0.y - shoulderY) < 0.06f && std::fabs(r0.y - shoulderY) < 0.06f && l0.x > 0.5f && r0.x < -0.5f,
                  "at its start the avatar stands in the file's T pose: hands at shoulder height, out to the sides");
            check(l1.y > headY + 0.2f && r1.y > headY + 0.2f, "at its peak both hands are well above the head");
            check(std::fabs(l1.x - m.at(t1, "upperarm_01_L").x) < 0.08f && std::fabs(r1.x - m.at(t1, "upperarm_01_R").x) < 0.08f, "and straight above the shoulders");
            check(length(m.at(t1, "foot_L") - m.at(rest, "foot_L")) < 0.01f, "while the feet stay where they stand");
        }
        /* Knee Lift: the file's LEFT leg. This avatar faces -Z, so its own left is -X. */
        {
            const std::vector<float> p = m.pose(kneeLift, 1.0f);
            const bool lIsOwnLeft = m.rest[static_cast<size_t>(m.joint("thigh_L"))].x < 0.0f;
            const char* own = lIsOwnLeft ? "_L" : "_R";
            const char* other = lIsOwnLeft ? "_R" : "_L";
            const V3 hip = m.at(p, (std::string("thigh") + own).c_str()), knee = m.at(p, (std::string("shin") + own).c_str()), ankle = m.at(p, (std::string("foot") + own).c_str());
            const V3 otherKnee = m.at(p, (std::string("shin") + other).c_str()), otherKneeRest = m.at(rest, (std::string("shin") + other).c_str());
            std::printf("INFO Knee Lift: the knee on the figure's left is %.0f mm from hip height and %.2f m in front of the hip; the ankle hangs %.2f m below it; the other knee moved %.1f mm\n",
                        std::fabs(knee.y - hip.y) * 1000.0f, hip.z - knee.z, knee.y - ankle.y, length(otherKnee - otherKneeRest) * 1000.0f);
            check(knee.x < 0.0f, "the leg that lifts is on the figure's own left");
            check(std::fabs(knee.y - hip.y) < 0.06f && hip.z - knee.z > 0.25f, "its knee comes up to hip height, in front of the hip");
            check(knee.y - ankle.y > 0.25f && std::fabs(ankle.z - knee.z) < 0.08f, "its shin hangs straight down from the knee");
            check(length(otherKnee - otherKneeRest) < 0.01f, "the other leg stays where it is");
        }
        /* Turn Left: a quarter turn. Facing -Z, turning left ends facing -X. */
        {
            af_animation_info info{};
            af_engine_animation_info(shown, turnLeft, &info);
            const std::vector<float> p = m.pose(turnLeft, info.duration);
            const V3 before = m.at(rest, "toe_L") - m.at(rest, "foot_L"), after = m.at(p, "toe_L") - m.at(p, "foot_L");
            const float beforeLen = std::sqrt(before.x * before.x + before.z * before.z), afterLen = std::sqrt(after.x * after.x + after.z * after.z);
            std::printf("INFO Turn Left: the toes point along (%.2f, %.2f) at rest and (%.2f, %.2f) at the end (x, z)\n",
                        before.x / beforeLen, before.z / beforeLen, after.x / afterLen, after.z / afterLen);
            check(before.z / beforeLen < -0.9f, "at rest the toes point along -Z, the way the avatar faces");
            check(after.x / afterLen < -0.97f, "after the turn they point along -X: a quarter turn to the figure's own left");
            check(info.looping == 0, "a clip that ends turned is not marked as looping");
        }
        /* Hop: 20 cm for the file's 84 cm legs, scaled to this avatar's legs. */
        {
            const char* side = "_L";
            const float leg = length(m.rest[static_cast<size_t>(m.joint((std::string("shin") + side).c_str()))] - m.rest[static_cast<size_t>(m.joint((std::string("thigh") + side).c_str()))]) +
                              length(m.rest[static_cast<size_t>(m.joint((std::string("foot") + side).c_str()))] - m.rest[static_cast<size_t>(m.joint((std::string("shin") + side).c_str()))]);
            const float expected = 0.20f * leg / 0.84f;
            const std::vector<float> p = m.pose(hop, 0.5f);
            const float rise = m.at(p, "hips").y - m.at(rest, "hips").y, footRise = m.at(p, "foot_L").y - m.at(rest, "foot_L").y;
            af_animation_info info{};
            af_engine_animation_info(shown, hop, &info);
            std::printf("INFO Hop: the avatar's leg is %.3f m, so 20 cm becomes %.3f m; the hips rise %.3f m and the ankle %.3f m\n", leg, expected, rise, footRise);
            check(std::fabs(rise - expected) < 0.015f && std::fabs(footRise - expected) < 0.015f, "the whole figure rises by the file's hop, scaled by the leg length");
            check(info.moves_root == 1 && info.looping == 1 && info.travels == 0, "the hop is reported as moving the root, looping, and not travelling");
            check(length(m.at(m.pose(hop, 0.0f), "hips") - m.at(rest, "hips")) < 0.005f, "and starts on the ground");
        }
        /* Stride Ahead: the hips walk a metre away in the file; here the figure stays on its spot. */
        {
            af_animation_info info{};
            af_engine_animation_info(shown, stride, &info);
            const std::vector<float> first = m.pose(stride, 0.0f), last = m.pose(stride, info.duration), quarter = m.pose(stride, 0.25f);
            const V3 travel = m.at(last, "hips") - m.at(first, "hips");
            const float apart = std::fabs(m.at(quarter, "foot_L").z - m.at(quarter, "foot_R").z);
            std::printf("INFO Stride Ahead: the hips end %.1f mm from where they start; at 0.25 s the ankles are %.2f m apart front to back\n", length(travel) * 1000.0f, apart);
            check(info.travels == 1, "a clip that walks away is reported as travelling");
            check(length(travel) < 0.02f, "its travel is taken out: the hips end where they start");
            check(apart > 0.3f, "while the legs still swing");
            check(std::strstr(report.message, "on the spot") != nullptr, "the report says a travelling animation plays on the spot");
        }
        /* A second import of the same file: the names are told apart. */
        {
            af_motion_import_report again{};
            check(af_engine_import_motions_from_memory(shown, pack.data(), pack.size(), &again) == AF_OK && af_engine_animation_count(shown) == builtIn + 10,
                  "the same file can be added a second time");
            check(m.animation("Arms Up 2") >= 0 && m.animation("Hop 2") >= 0, "and its animations are numbered so that no two share a name");
        }
        /* A retargeted clip under a built-in one: layers do not care where a clip came from. */
        {
            const int walk = m.animation("walk");
            const std::vector<float> mixed = m.layers({{walk, 0.3f, 1.0f, AF_MASK_FULL_BODY}, {armsUp, 1.0f, 1.0f, AF_MASK_ARMS}});
            const std::vector<float> walkPose = m.pose(walk, 0.3f);
            check(m.at(mixed, "hand_L").y > m.at(mixed, "head").y + 0.15f && length(m.at(mixed, "foot_L") - m.at(walkPose, "foot_L")) < 1e-4f,
                  "a retargeted clip layers over a built-in one: arms overhead while the legs walk");
        }
        /* The generating engine takes motions too, and a new import forgets them. */
        {
            af_motion_import_report onGen{};
            check(af_engine_import_motions_from_memory(gen, pack.data(), pack.size(), &onGen) == AF_OK && af_engine_animation_count(gen) == builtIn + 5,
                  "the engine that generated the avatar accepts the pack as well");
            check(af_engine_import_glb_from_memory(shown, bytes, size) == AF_OK && af_engine_animation_count(shown) == builtIn,
                  "importing a model again starts without the added motions");
            m.read(shown);
        }
        /* A model that is not this engine's: it has no skeleton the engine can move. */
        {
            af_engine* foreign = nullptr;
            af_engine_create(&spec, &cb, &foreign);
            af_motion_import_report r{};
            const bool imported = af_engine_import_glb_from_memory(foreign, pack.data(), pack.size()) == AF_OK;
            const int32_t rcForeign = af_engine_import_motions_from_memory(foreign, pack.data(), pack.size(), &r);
            std::printf("INFO motions onto a model from elsewhere: rc=%d \"%s\"\n", rcForeign, r.message);
            check(imported && rcForeign == AF_ERR_NOT_READY && r.message[0] != 0, "a model from elsewhere cannot take motions, and the report says why");
            check(af_engine_face_kernel_count(foreign) == 0, "a model from elsewhere has no face rig");
            float kernels[16 * 4], box[8];
            float weights[52];
            for (float& w : weights) w = 1.0f;
            check(af_engine_pack_face(foreign, weights, 52, kernels, 4, box) == 0, "so there is nothing to upload for its face");
            af_engine_destroy(foreign);
        }
    }

    /* ================================================================ face ================== */
    {
        char names[64][64];
        const int channels = af_engine_blendshape_names(names, 64);
        auto channel = [&](const char* name) {
            for (int c = 0; c < channels; ++c) if (std::strcmp(names[c], name) == 0) return c;
            return -1;
        };
        const int jawOpen = channel("jawOpen"), smileL = channel("mouthSmileLeft"), blinkL = channel("eyeBlinkLeft");
        check(channels == 52 && jawOpen >= 0 && smileL >= 0 && blinkL >= 0, "the engine names 52 face channels");
        const int kernelsGen = af_engine_face_kernel_count(gen), kernelsShown = af_engine_face_kernel_count(shown);
        std::printf("INFO face rig: %d kernels in the generating engine, %d after the file\n", kernelsGen, kernelsShown);
        check(kernelsGen > 52 && kernelsShown == kernelsGen, "the face rig survives export and import, kernel for kernel");

        const int V = af_engine_vertex_count(gen);
        std::vector<af_vertex> restVerts(af_engine_vertices_rest(gen), af_engine_vertices_rest(gen) + V);
        /* kMax is the size of the renderer's uniform block (GlRenderer::kMaxFaceKernels and the
           shader's uFaceKernels[4 * 64]). */
        constexpr int kMax = 64;
        std::vector<float> packed(static_cast<size_t>(kMax) * 16, 0.0f);
        float box[8] = {0};
        check(glsl_face::kKernelVectors == 4 * kMax && sizeof(glsl_face::AfFaceBlock) == (12 + 16 * static_cast<size_t>(kMax)) * sizeof(float),
              "the shader's face block holds 64 kernels and is laid out as the floats the renderer uploads");
        /* The shader's afFaceDelta() on the very block the renderer would upload. */
        std::vector<float> block(12 + 16 * static_cast<size_t>(kMax), 0.0f);
        auto shader_delta = [&](const float* weightsIn, const float* p, float* out) {
            (void)weightsIn;
            const glsl_face::vec3 d = glsl_face::afFaceDelta(glsl_face::vec3(p[0], p[1], p[2]));
            out[0] = d.x; out[1] = d.y; out[2] = d.z;
        };
        auto load_shader_block = [&](const float* weightsIn) {
            const int n = af_engine_pack_face_block(gen, weightsIn, channels, block.data(), kMax);
            std::memcpy(static_cast<void*>(&glsl_face::afFace), block.data(), block.size() * sizeof(float));
            return n;
        };
        float worstShader = 0.0f;
        int blockCountMismatch = 0;

        /* The packed form against the engine's own morph offsets, every channel, every vertex. */
        float worst = 0.0f, largest = 0.0f;
        int movedChannels = 0, tooMany = 0;
        std::vector<float> weights(static_cast<size_t>(channels), 0.0f);
        for (int c = 0; c < channels; ++c) {
            std::fill(weights.begin(), weights.end(), 0.0f);
            weights[static_cast<size_t>(c)] = 1.0f;
            const int count = af_engine_pack_face(gen, weights.data(), channels, packed.data(), kMax, box);
            if (count >= kMax) ++tooMany;
            if (load_shader_block(weights.data()) != count) ++blockCountMismatch;
            if (af_engine_apply_blendshapes(gen, weights.data(), channels) != AF_OK) { ++gFailures; break; }
            const af_vertex* posed = af_engine_vertices(gen);
            float channelLargest = 0.0f;
            for (int i = 0; i < V; ++i) {
                float d[3] = {0, 0, 0}, g[3] = {0, 0, 0};
                af_face_evaluate_packed(packed.data(), count, box, restVerts[static_cast<size_t>(i)].pos, d);
                shader_delta(weights.data(), restVerts[static_cast<size_t>(i)].pos, g);
                for (int k = 0; k < 3; ++k) {
                    const float engineDelta = posed[i].pos[k] - restVerts[static_cast<size_t>(i)].pos[k];
                    worst = std::max(worst, std::fabs(engineDelta - d[k]));
                    worstShader = std::max(worstShader, std::fabs(engineDelta - g[k]));
                    channelLargest = std::max(channelLargest, std::fabs(d[k]));
                }
            }
            if (channelLargest > 0.0005f) ++movedChannels;
            largest = std::max(largest, channelLargest);
        }
        std::fill(weights.begin(), weights.end(), 0.0f);
        af_engine_apply_blendshapes(gen, weights.data(), channels);
        std::printf("INFO face: %d of %d channels move a vertex by more than 0.5 mm; the largest offset is %.1f mm; packed form and engine differ by at most %.4f mm\n",
                    movedChannels, channels, largest * 1000.0f, worst * 1000.0f);
        check(tooMany == 0, "no single channel needs more kernels than the renderer uploads");
        check(worst < 2e-6f, "the packed form gives the engine's own offsets for every channel and vertex (2 micrometres)");
        std::printf("INFO shader: afFaceDelta() of forward.vert and shadow.vert, run as C++ on the renderer's block, differs from the engine's offsets by at most %.4f mm\n",
                    worstShader * 1000.0f);
        check(blockCountMismatch == 0, "the uniform block reports the same number of kernels as the packed form");
        check(worstShader < 2e-6f, "the vertex shaders' face function gives the engine's own offsets for every channel and vertex (2 micrometres)");
        check(movedChannels >= 48, "at least 48 of the 52 channels visibly move the face");

        /* jawOpen: the lower lip leaves the upper lip. */
        {
            std::fill(weights.begin(), weights.end(), 0.0f);
            weights[static_cast<size_t>(jawOpen)] = 1.0f;
            const int count = af_engine_pack_face(gen, weights.data(), channels, packed.data(), kMax, box);
            float cutY = 0.0f, centreX = 0.0f;
            bool jawKernel = false;
            for (int k = 0; k < count; ++k) {
                if ((static_cast<int>(packed[static_cast<size_t>(k) * 16 + 7] + 0.5f) & 2) == 0) continue;
                jawKernel = true;
                centreX = packed[static_cast<size_t>(k) * 16 + 0];
                cutY = packed[static_cast<size_t>(k) * 16 + 11];
            }
            float upperMoves = 0.0f, lowerDrop = 0.0f;
            int upper = 0, lower = 0;
            for (int i = 0; i < V; ++i) {
                const float* p = restVerts[static_cast<size_t>(i)].pos;
                if (std::fabs(p[0] - centreX) > 0.006f) continue;
                if (!(p[0] > box[0] && p[0] < box[4] && p[1] > box[1] && p[1] < box[5] && p[2] > box[2] && p[2] < box[6])) continue;
                float d[3] = {0, 0, 0};
                af_face_evaluate_packed(packed.data(), count, box, p, d);
                if (p[1] > cutY && p[1] < cutY + 0.006f) { ++upper; upperMoves = std::max(upperMoves, length(V3(d[0], d[1], d[2]))); }
                if (p[1] < cutY - 0.002f && p[1] > cutY - 0.008f) { ++lower; lowerDrop = std::max(lowerDrop, -d[1]); }
            }
            std::printf("INFO jawOpen: lip line at y=%.4f; %d vertices just above it move at most %.2f mm, %d just below it drop by up to %.1f mm\n",
                        cutY, upper, upperMoves * 1000.0f, lower, lowerDrop * 1000.0f);
            check(jawKernel, "jawOpen is driven by a jaw kernel");
            check(upper > 0 && lower > 0 && upperMoves < 0.0005f, "jawOpen leaves the upper lip where it is");
            check(lowerDrop > 0.010f, "jawOpen drops the lower lip by more than 10 mm: the mouth opens");
        }
        /* tongueOut: protrudes interior tongue forward cleanly without pulling outer lips or cheeks. */
        {
            const int tongueOut = channel("tongueOut");
            check(tongueOut >= 0, "tongueOut channel exists");
            std::fill(weights.begin(), weights.end(), 0.0f);
            weights[static_cast<size_t>(tongueOut)] = 1.0f;
            const int count = af_engine_pack_face(gen, weights.data(), channels, packed.data(), kMax, box);
            check(count == 1, "tongueOut packs a single interior ellipsoid kernel");
            const int flags = static_cast<int>(packed[7] + 0.5f);
            check((flags & 4) == 0, "tongueOut does not use an oversized rigid AF_FACE_KERNEL_BOX");
            /* At the interior tongue centre the kernel pushes forward (-Z) by > 12 mm. */
            const float tongueCentre[3] = {packed[0], packed[1], packed[2]};
            float td[3] = {0, 0, 0};
            af_face_evaluate_packed(packed.data(), count, box, tongueCentre, td);
            check(td[2] < -0.012f, "tongueOut protrudes the tongue centre forward by > 12 mm");
            /* Outer vermilion lip & lateral cheek points stay completely untouched (0.0 mm). */
            float outerLipMax = 0.0f;
            for (int i = 0; i < V; ++i) {
                const float* p = restVerts[static_cast<size_t>(i)].pos;
                if (std::fabs(p[0]) > 0.032f && std::fabs(p[1] - packed[1]) < 0.025f) {
                    float d[3] = {0, 0, 0};
                    af_face_evaluate_packed(packed.data(), count, box, p, d);
                    outerLipMax = std::max(outerLipMax, length(V3(d[0], d[1], d[2])));
                }
            }
            check(outerLipMax < 1e-5f, "tongueOut leaves cheek & outer mouth-corner skin untouched");
        }
        /* Several channels at once add up. */
        {
            std::fill(weights.begin(), weights.end(), 0.0f);
            weights[static_cast<size_t>(jawOpen)] = 0.6f;
            weights[static_cast<size_t>(smileL)] = 1.0f;
            weights[static_cast<size_t>(blinkL)] = 0.8f;
            const int count = af_engine_pack_face(gen, weights.data(), channels, packed.data(), kMax, box);
            std::vector<float> one(static_cast<size_t>(kMax) * 16, 0.0f);
            float worstSum = 0.0f;
            const int picks[3] = {jawOpen, smileL, blinkL};
            for (int i = 0; i < V; i += 3) {
                float together[3] = {0, 0, 0}, sum[3] = {0, 0, 0};
                af_face_evaluate_packed(packed.data(), count, box, restVerts[static_cast<size_t>(i)].pos, together);
                for (int c : picks) {
                    std::vector<float> single(static_cast<size_t>(channels), 0.0f);
                    single[static_cast<size_t>(c)] = weights[static_cast<size_t>(c)];
                    float oneBox[8];
                    const int n = af_engine_pack_face(gen, single.data(), channels, one.data(), kMax, oneBox);
                    float d[3] = {0, 0, 0};
                    af_face_evaluate_packed(one.data(), n, oneBox, restVerts[static_cast<size_t>(i)].pos, d);
                    for (int k = 0; k < 3; ++k) sum[k] += d[k];
                }
                for (int k = 0; k < 3; ++k) worstSum = std::max(worstSum, std::fabs(together[k] - sum[k]));
            }
            check(count >= 3 && worstSum < 2e-6f, "three channels at once give the sum of the three alone");
            /* Every channel at once: all the kernels fit in the renderer's block, and the shader
               still agrees with the engine. */
            for (float& w : weights) w = 1.0f;
            const int all = af_engine_pack_face(gen, weights.data(), channels, packed.data(), kMax, box);
            check(all == kernelsGen && all <= kMax, "with every channel on, every kernel fits in the renderer's block");
            float worstAll = 0.0f;
            if (load_shader_block(weights.data()) == all && af_engine_apply_blendshapes(gen, weights.data(), channels) == AF_OK) {
                const af_vertex* posed = af_engine_vertices(gen);
                for (int i = 0; i < V; ++i) {
                    float g[3] = {0, 0, 0};
                    shader_delta(weights.data(), restVerts[static_cast<size_t>(i)].pos, g);
                    for (int k = 0; k < 3; ++k) worstAll = std::max(worstAll, std::fabs(posed[i].pos[k] - restVerts[static_cast<size_t>(i)].pos[k] - g[k]));
                }
            } else {
                worstAll = 1.0f;
            }
            std::printf("INFO shader, all 52 channels at once (%d kernels): differs from the engine by at most %.4f mm\n", all, worstAll * 1000.0f);
            check(worstAll < 2e-5f, "with every channel on, the shader's function still gives the engine's offsets (20 micrometres)");
            std::fill(weights.begin(), weights.end(), 0.0f);
            af_engine_apply_blendshapes(gen, weights.data(), channels);
            check(load_shader_block(weights.data()) == 0 && glsl_face::afFaceDelta(glsl_face::vec3(restVerts[0].pos[0], restVerts[0].pos[1], restVerts[0].pos[2])).x == 0.0f,
                  "at rest the block holds no kernels and the shader moves nothing");
            /* A block smaller than the rig is filled with the strongest kernels and says how many. */
            for (float& w : weights) w = 1.0f;
            check(af_engine_pack_face(gen, weights.data(), channels, packed.data(), 8, box) == 8, "a smaller block is filled and the count says so");
            std::fill(weights.begin(), weights.end(), 0.0f);
        }
        /* The file: the rig moved with the model when the exporter stood it on the floor. */
        {
            std::fill(weights.begin(), weights.end(), 0.0f);
            weights[static_cast<size_t>(jawOpen)] = 1.0f;
            weights[static_cast<size_t>(smileL)] = 0.5f;
            std::vector<float> packedShown(static_cast<size_t>(kMax) * 16, 0.0f);
            float boxShown[8] = {0};
            const int countGen = af_engine_pack_face(gen, weights.data(), channels, packed.data(), kMax, box);
            const int countShown = af_engine_pack_face(shown, weights.data(), channels, packedShown.data(), kMax, boxShown);
            const float lift = boxShown[1] - box[1];
            float worstFile = 0.0f;
            for (int i = 0; i < V; i += 2) {
                const float* p = restVerts[static_cast<size_t>(i)].pos;
                const float moved[3] = {p[0], p[1] + lift, p[2]};
                float a[3] = {0, 0, 0}, b[3] = {0, 0, 0};
                af_face_evaluate_packed(packed.data(), countGen, box, p, a);
                af_face_evaluate_packed(packedShown.data(), countShown, boxShown, moved, b);
                for (int k = 0; k < 3; ++k) worstFile = std::max(worstFile, std::fabs(a[k] - b[k]));
            }
            std::printf("INFO face rig in the file: moved %.4f m with the model; offsets differ from the generating engine's by at most %.4f mm\n", lift, worstFile * 1000.0f);
            check(countShown == countGen && countGen > 0 && worstFile < 5e-6f, "the face rig read back from the file gives the same offsets (5 micrometres)");
        }
        check(af_engine_pack_face(nullptr, weights.data(), channels, packed.data(), kMax, box) == 0 && af_engine_face_kernel_count(nullptr) == 0,
              "a null engine has no face rig");
    }

    /* ================================================================ playback ============== */
    {
        using af::AnimationPlayer;
        const int walk = m.animation("walk"), run = m.animation("run"), jump = m.animation("jump"), wave = m.animation("wave"), idle = m.animation("idle");
        const float walkLen = af_engine_animation_duration(shown, walk), runLen = af_engine_animation_duration(shown, run);
        const float jumpLen = af_engine_animation_duration(shown, jump), waveLen = af_engine_animation_duration(shown, wave);
        const float idleLen = af_engine_animation_duration(shown, idle);
        af_animation_layer layers[AnimationPlayer::kMaxLayers];
        const float frame = 1.0f / 60.0f;
        auto run_for = [&](AnimationPlayer& p, float seconds) {
            int n = 0;
            for (int i = 0, steps = static_cast<int>(std::lround(seconds / frame)); i < steps; ++i) n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
            return n;
        };
        auto near = [](float a, float b, float tolerance) { return std::fabs(a - b) <= tolerance; };

        AnimationPlayer p;
        check(p.advance(frame, layers, AnimationPlayer::kMaxLayers) == 0 && !p.active() && p.state().animation == -1, "a new player is at rest and asks for no layers");

        /* play, time, pause and resume */
        p.play(walk, walkLen, 1.0f, true);
        int n = run_for(p, 0.5f);
        check(n == 1 && layers[0].animation == walk && layers[0].weight == 1.0f && layers[0].mask == AF_MASK_FULL_BODY && near(layers[0].time_seconds, 0.5f, 1e-3f),
              "play: one full-body layer at weight 1, half a second in after half a second");
        p.setPlayback(1.0f, true, true);
        run_for(p, 1.0f);
        check(p.state().paused && near(p.state().time, 0.5f, 1e-3f), "pause: a second later the clock has not moved");
        p.setPlayback(1.0f, true, false);
        run_for(p, 0.25f);
        check(!p.state().paused && near(p.state().time, 0.75f, 1e-3f), "resume: it carries on from where it stopped");

        /* speed */
        p.play(walk, walkLen, 2.0f, true);
        run_for(p, 0.25f);
        check(near(p.state().time, 0.5f, 1e-3f) && p.state().speed == 2.0f, "speed 2: a quarter of a second moves the clip half a second");
        p.setPlayback(0.5f, true, false);
        run_for(p, 0.5f);
        check(near(p.state().time, 0.75f, 1e-3f), "speed 0.5: half a second moves it a quarter");
        p.setPlayback(99.0f, true, false);
        check(p.state().speed == 4.0f, "a speed out of range is clamped to 4");

        /* looping and its counter */
        p.play(walk, walkLen, 1.0f, true);
        run_for(p, walkLen * 2.5f);
        check(p.state().loops == 2 && near(p.state().time, walkLen * 0.5f, 0.02f) && !p.state().finished, "loop: after two and a half cycles it has wrapped twice and is half-way");
        /* a clip that ends */
        p.play(jump, jumpLen, 1.0f, false);
        run_for(p, jumpLen + 0.5f);
        check(p.state().finished && near(p.state().time, jumpLen, 1e-4f) && p.state().loops == 0, "no loop: the clip stops on its last pose and reports finished");
        p.setPlayback(1.0f, true, false);
        run_for(p, 0.1f);
        check(!p.state().finished && p.state().time < jumpLen, "turning looping on sets a finished clip going again");

        /* seek */
        p.play(walk, walkLen, 1.0f, true);
        p.seek(0.4f);
        p.setPlayback(1.0f, true, true);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && near(layers[0].time_seconds, 0.4f, 1e-6f), "seek while paused: the layer is at the time asked for");
        p.seek(99.0f);
        check(near(p.state().time, walkLen, 1e-6f), "a seek past the end stops at the end");

        /* crossfade */
        p.play(walk, walkLen, 1.0f, true);
        run_for(p, 0.3f);
        p.crossFade(run, runLen, 0.4f, 1.0f, true);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 2 && layers[0].animation == walk && layers[0].weight == 1.0f && layers[1].animation == run && layers[1].weight > 0.0f && layers[1].weight < 0.02f,
              "crossfade: the old clip stays underneath at full weight and the new one starts near zero");
        check(p.state().animation == run && p.state().fading && p.state().fadingFrom == walk, "the state names the new clip, and the old one as fading out");
        run_for(p, 0.2f - frame);
        n = p.advance(0.0f, layers, AnimationPlayer::kMaxLayers);
        check(n == 2 && near(layers[1].weight, 0.5f, 0.03f) && near(p.state().fadeProgress, 0.5f, 0.03f), "half-way through the fade the new clip weighs one half");
        {
            /* The layers it hands over really are a pose between the two clips. */
            std::vector<af_animation_layer> v(layers, layers + n);
            const std::vector<float> blended = m.layers(v), a = m.pose(walk, layers[0].time_seconds), b = m.pose(run, layers[1].time_seconds);
            const float toA = length(m.at(blended, "hand_L") - m.at(a, "hand_L")), toB = length(m.at(blended, "hand_L") - m.at(b, "hand_L"));
            const float span = length(m.at(a, "hand_L") - m.at(b, "hand_L"));
            std::printf("INFO crossfade half-way: the hand is %.3f m from the walk and %.3f m from the run, which are %.3f m apart\n", toA, toB, span);
            check(rigid(blended, J) && toA < span && toB < span && toA > 0.1f * span && toB > 0.1f * span, "and the engine turns those layers into a pose between walk and run");
        }
        const int before = p.state().transitions;
        run_for(p, 0.25f);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && layers[0].animation == run && layers[0].weight == 1.0f && !p.state().fading && p.state().transitions == before + 1,
              "when the fade is over only the new clip is left, and one transition is counted");
        check(layers[0].time_seconds > 0.0f && layers[0].time_seconds < runLen, "the new clip has been running during the fade");

        /* a crossfade interrupted by another */
        p.play(walk, walkLen, 1.0f, true);
        p.crossFade(run, runLen, 0.4f, 1.0f, true);
        run_for(p, 0.2f);
        p.crossFade(idle, idleLen, 0.4f, 1.0f, true);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 3 && layers[0].animation == walk && layers[1].animation == run && layers[2].animation == idle && layers[1].weight > 0.4f && layers[2].weight < 0.02f,
              "a second crossfade during the first keeps all three clips, so nothing jumps");
        run_for(p, 0.5f);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && layers[0].animation == idle, "and ends with the last one alone");
        for (int i = 0; i < 8; ++i) { p.crossFade(i % 2 ? walk : run, i % 2 ? walkLen : runLen, 5.0f, 1.0f, true); p.advance(frame, layers, AnimationPlayer::kMaxLayers); }
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n <= AnimationPlayer::kMaxStack, "eight fades started at once never ask for more layers than the stack holds");

        /* to the rest pose and from it */
        p.play(walk, walkLen, 1.0f, true);
        p.crossFade(-1, 0.0f, 0.3f, 1.0f, true);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 2 && layers[1].animation == -1 && layers[1].weight < 0.02f, "a crossfade to the rest pose blends the rest pose in");
        run_for(p, 0.4f);
        check(p.advance(frame, layers, AnimationPlayer::kMaxLayers) == 0 && !p.active() && p.state().animation == -1, "and ends at rest with no layers at all");
        p.crossFade(walk, walkLen, 0.3f, 1.0f, true);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && layers[0].animation == walk && layers[0].weight < 0.02f, "a crossfade from rest fades the clip in over the rest pose");
        run_for(p, 0.4f);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && layers[0].weight == 1.0f, "until it plays alone at full weight");
        p.play(walk, walkLen, 1.0f, true);
        p.crossFade(run, runLen, 0.4f, 1.0f, true);
        run_for(p, 0.1f);
        p.seek(0.2f);
        n = p.advance(0.0f, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && layers[0].animation == run && near(layers[0].time_seconds, 0.2f, 1e-6f), "seeking during a crossfade finishes it: the scrubbed pose is the clip alone");

        /* overlay */
        p.play(walk, walkLen, 1.0f, true);
        p.setOverlay(wave, waveLen, AF_MASK_UPPER_BODY, 0.8f, 1.0f, true, 0.2f);
        run_for(p, 0.5f);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 2 && layers[1].animation == wave && layers[1].mask == AF_MASK_UPPER_BODY && near(layers[1].weight, 0.8f, 1e-4f) && p.state().overlayAnimation == wave,
              "overlay: a second layer on the upper body, faded in to the weight asked for");
        {
            std::vector<af_animation_layer> v(layers, layers + n);
            const std::vector<float> mixed = m.layers(v), base = m.pose(walk, layers[0].time_seconds);
            check(length(m.at(mixed, "foot_L") - m.at(base, "foot_L")) < 1e-4f && length(m.at(mixed, "hand_R") - m.at(base, "hand_R")) > 0.05f,
                  "the engine walks the legs and moves a hand away from where the walk has it");
        }
        p.setOverlay(-1, 0.0f, 0, 0.0f, 1.0f, true, 0.2f);
        run_for(p, 0.1f);
        n = p.advance(0.0f, layers, AnimationPlayer::kMaxLayers);
        check(n == 2 && layers[1].weight > 0.1f && layers[1].weight < 0.7f, "removing the overlay fades it out");
        run_for(p, 0.2f);
        check(p.advance(frame, layers, AnimationPlayer::kMaxLayers) == 1 && p.state().overlayAnimation == -1, "until only the base clip is left");
        /* a one-shot gesture */
        p.setOverlay(wave, waveLen, AF_MASK_UPPER_BODY, 1.0f, 1.0f, false, 0.2f);
        run_for(p, waveLen - 0.1f);
        check(p.state().overlayAnimation == wave, "a gesture that does not loop plays to its end");
        run_for(p, 0.5f);
        check(p.state().overlayAnimation == -1 && p.advance(frame, layers, AnimationPlayer::kMaxLayers) == 1, "and then leaves by itself");
        /* an overlay on a figure at rest */
        p.reset();
        p.setOverlay(wave, waveLen, AF_MASK_ARMS, 1.0f, 1.0f, true, 0.0f);
        n = p.advance(frame, layers, AnimationPlayer::kMaxLayers);
        check(n == 1 && layers[0].animation == wave && layers[0].mask == AF_MASK_ARMS && layers[0].weight == 1.0f && p.active(), "an overlay on a figure at rest is the only layer");
        p.play(walk, walkLen, 1.0f, true);
        p.crossFade(run, runLen, 0.1f, 1.0f, true);
        run_for(p, 0.3f);
        const int counted = p.state().transitions;
        p.setOverlay(wave, waveLen, AF_MASK_ARMS, 1.0f, 1.0f, true, 0.0f);
        p.stop();
        check(counted > 0 && !p.active() && p.state().transitions == counted && p.state().overlayAnimation == -1 && p.advance(frame, layers, AnimationPlayer::kMaxLayers) == 0,
              "stop returns to rest at once, overlay included, and keeps the transition count");
        p.reset();
        check(!p.active() && p.state().transitions == 0 && p.advance(frame, layers, AnimationPlayer::kMaxLayers) == 0, "reset returns to rest and clears the counters");
        /* nonsense in */
        p.play(walk, std::nanf(""), std::nanf(""), true);
        p.advance(std::nanf(""), layers, AnimationPlayer::kMaxLayers);
        p.seek(std::nanf(""));
        check(p.state().time == 0.0f && p.state().speed == 1.0f && p.advance(-1.0f, nullptr, 0) == 0, "not-a-number durations, speeds, steps and seeks leave the player at a defined state");
    }

    /* ================================================================ multi-figure showcase + custom export roundtrip === */
    {
        /* Build a synthetic 15-skin / 66-joint Mixamo showcase GLB matching the exact layout of
           Sketchfab multi-figure animation showcases (14 animated copies in 2 spatial rows + 1
           static T-pose copy placed first in skins[0], trailing _<id> / .003 suffixes on joint
           names including fingers, frame 0 = bind T-pose, and distinct repeating periods packed
           into a single 9.33 s @ 30 fps animation track). */
        struct JointSpec { const char* base; int parent; float tx, ty, tz; };
        static const JointSpec kMixamo66[66] = {
            {"mixamorig:Hips", -1, 0.0f, 0.95f, 0.0f},
            {"mixamorig:Spine", 0, 0.0f, 0.10f, 0.0f},
            {"mixamorig:Spine1", 1, 0.0f, 0.12f, 0.0f},
            {"mixamorig:Spine2", 2, 0.0f, 0.12f, 0.0f},
            {"mixamorig:Neck", 3, 0.0f, 0.13f, 0.0f},
            {"mixamorig:Head", 4, 0.0f, 0.09f, 0.0f},
            {"mixamorig:LeftEye", 5, 0.03f, 0.04f, 0.08f},
            {"mixamorig:RightEye", 5, -0.03f, 0.04f, 0.08f},
            {"mixamorig:LeftShoulder", 3, 0.06f, 0.10f, 0.0f},
            {"mixamorig:LeftArm", 8, 0.11f, 0.0f, 0.0f},
            {"mixamorig:LeftForeArm", 9, 0.26f, 0.0f, 0.0f},
            {"mixamorig:LeftHand", 10, 0.24f, 0.0f, 0.0f},
            {"mixamorig:LeftHandThumb1", 11, 0.02f, -0.01f, 0.03f},
            {"mixamorig:LeftHandThumb2", 12, 0.03f, 0.0f, 0.02f},
            {"mixamorig:LeftHandThumb3", 13, 0.025f, 0.0f, 0.015f},
            {"mixamorig:LeftHandThumb4", 14, 0.02f, 0.0f, 0.01f},
            {"mixamorig:LeftHandIndex1", 11, 0.08f, 0.0f, 0.025f},
            {"mixamorig:LeftHandIndex2", 16, 0.035f, 0.0f, 0.0f},
            {"mixamorig:LeftHandIndex3", 17, 0.025f, 0.0f, 0.0f},
            {"mixamorig:LeftHandIndex4", 18, 0.02f, 0.0f, 0.0f},
            {"mixamorig:LeftHandMiddle1", 11, 0.085f, 0.0f, 0.008f},
            {"mixamorig:LeftHandMiddle2", 20, 0.04f, 0.0f, 0.0f},
            {"mixamorig:LeftHandMiddle3", 21, 0.028f, 0.0f, 0.0f},
            {"mixamorig:LeftHandMiddle4", 22, 0.02f, 0.0f, 0.0f},
            {"mixamorig:LeftHandRing1", 11, 0.08f, 0.0f, -0.01f},
            {"mixamorig:LeftHandRing2", 24, 0.035f, 0.0f, 0.0f},
            {"mixamorig:LeftHandRing3", 25, 0.025f, 0.0f, 0.0f},
            {"mixamorig:LeftHandRing4", 26, 0.02f, 0.0f, 0.0f},
            {"mixamorig:LeftHandPinky1", 11, 0.075f, 0.0f, -0.025f},
            {"mixamorig:LeftHandPinky2", 28, 0.03f, 0.0f, 0.0f},
            {"mixamorig:LeftHandPinky3", 29, 0.02f, 0.0f, 0.0f},
            {"mixamorig:LeftHandPinky4", 30, 0.015f, 0.0f, 0.0f},
            {"mixamorig:RightShoulder", 3, -0.06f, 0.10f, 0.0f},
            {"mixamorig:RightArm", 32, -0.11f, 0.0f, 0.0f},
            {"mixamorig:RightForeArm", 33, -0.26f, 0.0f, 0.0f},
            {"mixamorig:RightHand", 34, -0.24f, 0.0f, 0.0f},
            {"mixamorig:RightHandThumb1", 35, -0.02f, -0.01f, 0.03f},
            {"mixamorig:RightHandThumb2", 36, -0.03f, 0.0f, 0.02f},
            {"mixamorig:RightHandThumb3", 37, -0.025f, 0.0f, 0.015f},
            {"mixamorig:RightHandThumb4", 38, -0.02f, 0.0f, 0.01f},
            {"mixamorig:RightHandIndex1", 35, -0.08f, 0.0f, 0.025f},
            {"mixamorig:RightHandIndex2", 40, -0.035f, 0.0f, 0.0f},
            {"mixamorig:RightHandIndex3", 41, -0.025f, 0.0f, 0.0f},
            {"mixamorig:RightHandIndex4", 42, -0.02f, 0.0f, 0.0f},
            {"mixamorig:RightHandMiddle1", 35, -0.085f, 0.0f, 0.008f},
            {"mixamorig:RightHandMiddle2", 44, -0.04f, 0.0f, 0.0f},
            {"mixamorig:RightHandMiddle3", 45, -0.028f, 0.0f, 0.0f},
            {"mixamorig:RightHandMiddle4", 46, -0.02f, 0.0f, 0.0f},
            {"mixamorig:RightHandRing1", 35, -0.08f, 0.0f, -0.01f},
            {"mixamorig:RightHandRing2", 48, -0.035f, 0.0f, 0.0f},
            {"mixamorig:RightHandRing3", 49, -0.025f, 0.0f, 0.0f},
            {"mixamorig:RightHandRing4", 50, -0.02f, 0.0f, 0.0f},
            {"mixamorig:RightHandPinky1", 35, -0.075f, 0.0f, -0.025f},
            {"mixamorig:RightHandPinky2", 52, -0.03f, 0.0f, 0.0f},
            {"mixamorig:RightHandPinky3", 53, -0.02f, 0.0f, 0.0f},
            {"mixamorig:RightHandPinky4", 54, -0.015f, 0.0f, 0.0f},
            {"mixamorig:LeftUpLeg", 0, 0.09f, -0.05f, 0.0f},
            {"mixamorig:LeftLeg", 56, 0.0f, -0.43f, 0.0f},
            {"mixamorig:LeftFoot", 57, 0.0f, -0.41f, 0.0f},
            {"mixamorig:LeftToeBase", 58, 0.0f, -0.06f, 0.12f},
            {"mixamorig:LeftToe_End", 59, 0.0f, 0.0f, 0.05f},
            {"mixamorig:RightUpLeg", 0, -0.09f, -0.05f, 0.0f},
            {"mixamorig:RightLeg", 61, 0.0f, -0.43f, 0.0f},
            {"mixamorig:RightFoot", 62, 0.0f, -0.41f, 0.0f},
            {"mixamorig:RightToeBase", 63, 0.0f, -0.06f, 0.12f},
            {"mixamorig:RightToe_End", 64, 0.0f, 0.0f, 0.05f}
        };

        /* 15 copies: skins[0] is the static T-pose copy; skins[1..14] are placed in scrambled skin
           order across front row (z=+1.2, 8 copies) and back row (z=-1.2, 6 copies) so spatial row
           sorting must order them front-to-back (+Z first), left-to-right (+X ascending). */
        struct CopySpec { float x, z; int rowOrder; int periodFrames; };
        static const CopySpec kCopies[15] = {
            { 4.0f, -1.2f, -1,   0}, /* skins[0]: static T-pose copy */
            { 1.5f,  1.2f,  5,  72}, /* 06 -> 05 Dance 1 (2.40s = 72f), wait: rowOrder 0..13 */
            {-3.5f,  1.2f,  0,  33}, /* 01 Jumping jacks (1.10s = 33f) */
            { 2.5f, -1.2f, 13, 279}, /* 14 Idle arms crossed */
            {-1.5f,  1.2f,  2,  57}, /* 03 Squats arms up (1.90s = 57f) */
            {-2.5f, -1.2f,  8, 243}, /* 09 Dance 3 wide stance */
            {-2.5f,  1.2f,  1, 256}, /* 02 Arms up flex */
            { 3.5f,  1.2f,  7, 220}, /* 08 Dance 2 arm raised */
            {-0.5f,  1.2f,  3, 277}, /* 04 Sit-ups */
            {-1.5f, -1.2f,  9,  69}, /* 10 Dance 4 spins (2.30s = 69f) */
            { 0.5f,  1.2f,  4,  72}, /* 05 Dance 1 (2.40s = 72f) */
            { 1.5f, -1.2f, 12, 164}, /* 13 Arms out stepping */
            { 2.5f,  1.2f,  6,  36}, /* 07 Walk in place (1.20s = 36f) */
            {-0.5f, -1.2f, 10,  78}, /* 11 Strut in place (2.60s = 78f) */
            { 0.5f, -1.2f, 11, 279}  /* 12 Idle looking around */
        };
        /* Fix x coordinates of front row (rowOrder 0..7) so they are strictly ascending! */
        const float frontX[8] = {-3.5f, -2.5f, -1.5f, -0.5f, 0.5f, 1.5f, 2.5f, 3.5f};
        const float backX[6]  = {-2.5f, -1.5f, -0.5f, 0.5f, 1.5f, 2.5f};

        std::vector<uint8_t> bin;
        auto appendBin = [&](const void* data, size_t nBytes) -> size_t {
            while (bin.size() & 3u) bin.push_back(0);
            const size_t off = bin.size();
            const uint8_t* p = static_cast<const uint8_t*>(data);
            bin.insert(bin.end(), p, p + nBytes);
            while (bin.size() & 3u) bin.push_back(0);
            return off;
        };

        /* Minimal 3-vertex triangle mesh so the GLB is also valid geometry if inspected. */
        const float triPos[9] = {0.0f, 0.0f, 0.0f, 0.1f, 0.0f, 0.0f, 0.0f, 0.1f, 0.0f};
        const uint16_t triJoints[12] = {0,0,0,0, 0,0,0,0, 0,0,0,0};
        const float triWeights[12] = {1,0,0,0, 1,0,0,0, 1,0,0,0};
        const uint16_t triIdx[3] = {0, 1, 2};
        const size_t posOff = appendBin(triPos, sizeof(triPos));
        const size_t jntOff = appendBin(triJoints, sizeof(triJoints));
        const size_t wgtOff = appendBin(triWeights, sizeof(triWeights));
        const size_t idxOff = appendBin(triIdx, sizeof(triIdx));

        const int kFrames = 280; /* frames 1..280 @ 30 Hz = 0.0333..9.3333 s, matching Sketchfab showcases */
        std::vector<float> times(static_cast<size_t>(kFrames));
        for (int f = 0; f < kFrames; ++f) times[static_cast<size_t>(f)] = static_cast<float>(f + 1) / 30.0f;
        const size_t timeOff = appendBin(times.data(), times.size() * sizeof(float));

        struct ViewRec { size_t off, len; };
        struct AccRec { int view; int comp; const char* type; size_t count; bool bounds; float mn, mx; };
        std::vector<ViewRec> views = {
            {posOff, sizeof(triPos)},
            {jntOff, sizeof(triJoints)},
            {wgtOff, sizeof(triWeights)},
            {idxOff, sizeof(triIdx)},
            {timeOff, times.size() * sizeof(float)}
        };
        std::vector<AccRec> accs = {
            {0, 5126, "VEC3", 3, true, 0.0f, 0.1f},
            {1, 5123, "VEC4", 3, false, 0.0f, 0.0f},
            {2, 5126, "VEC4", 3, false, 0.0f, 0.0f},
            {3, 5123, "SCALAR", 3, false, 0.0f, 0.0f},
            {4, 5126, "SCALAR", static_cast<size_t>(kFrames), true, times.front(), times.back()}
        };
        const int accTime = 4;

        struct ChanRec { int node; const char* path; int sampler; };
        struct SampRec { int inAcc; int outAcc; };
        std::vector<ChanRec> channels;
        std::vector<SampRec> samplers;

        auto axisQuat = [](float ax, float ay, float az, float rad, float* q) {
            const float s = std::sin(rad * 0.5f);
            q[0] = ax * s; q[1] = ay * s; q[2] = az * s; q[3] = std::cos(rad * 0.5f);
        };

        for (int c = 0; c < 15; ++c) {
            if (kCopies[c].rowOrder < 0) continue; /* skins[0] is the static T-pose copy */
            const int ro = kCopies[c].rowOrder;
            const int period = kCopies[c].periodFrames;
            const float cx = (ro < 8) ? frontX[ro] : backX[ro - 8];
            const float cz = (ro < 8) ? 1.2f : -1.2f;
            const int baseNode = c * 67; /* 66 joints + 1 mesh node per copy */

            /* Hips translation: periodic bounce/squat starting at t = 1/30 s */
            std::vector<float> hipTr(static_cast<size_t>(kFrames) * 3);
            for (int f = 0; f < kFrames; ++f) {
                const float phase = 2.0f * 3.14159265f * static_cast<float>(f % period) / static_cast<float>(period);
                float dy = 0.0f;
                if (ro == 0) dy = 0.10f * (0.5f - 0.5f * std::cos(phase));      /* Jumping jacks hop */
                else if (ro == 2) dy = -0.20f * (0.5f - 0.5f * std::cos(phase)); /* Squats drop */
                else dy = 0.02f * std::sin(phase);
                hipTr[static_cast<size_t>(f) * 3 + 0] = cx;
                hipTr[static_cast<size_t>(f) * 3 + 1] = 0.95f + dy;
                hipTr[static_cast<size_t>(f) * 3 + 2] = cz;
            }
            views.push_back({appendBin(hipTr.data(), hipTr.size() * sizeof(float)), hipTr.size() * sizeof(float)});
            accs.push_back({static_cast<int>(views.size() - 1), 5126, "VEC3", static_cast<size_t>(kFrames), false, 0, 0});
            samplers.push_back({accTime, static_cast<int>(accs.size() - 1)});
            channels.push_back({baseNode + 0, "translation", static_cast<int>(samplers.size() - 1)});

            /* Animate LeftArm (9), RightArm (33), LeftUpLeg (56), and LeftHandThumb1..3 (12,13,14) */
            const int animJoints[6] = {9, 33, 56, 12, 13, 14};
            for (int aj = 0; aj < 6; ++aj) {
                const int jIdx = animJoints[aj];
                std::vector<float> qv(static_cast<size_t>(kFrames) * 4, 0.0f);
                for (int f = 0; f < kFrames; ++f) {
                    const float phase = 2.0f * 3.14159265f * static_cast<float>(f % period) / static_cast<float>(period);
                    const float wave = 0.5f - 0.5f * std::cos(phase);
                    float rad = (0.25f + 0.05f * static_cast<float>(ro)) * wave;
                    if (jIdx == 9) axisQuat(0.0f, 0.0f, 1.0f,  1.10f * wave + 0.03f * static_cast<float>(ro), &qv[static_cast<size_t>(f) * 4]);
                    else if (jIdx == 33) axisQuat(0.0f, 0.0f, 1.0f, -1.10f * wave - 0.03f * static_cast<float>(ro), &qv[static_cast<size_t>(f) * 4]);
                    else if (jIdx == 56) axisQuat(-1.0f, 0.0f, 0.0f, (ro == 2 ? 0.85f : 0.30f) * wave, &qv[static_cast<size_t>(f) * 4]);
                    else axisQuat(0.0f, 1.0f, 0.0f, rad * static_cast<float>(aj - 2), &qv[static_cast<size_t>(f) * 4]);
                }
                views.push_back({appendBin(qv.data(), qv.size() * sizeof(float)), qv.size() * sizeof(float)});
                accs.push_back({static_cast<int>(views.size() - 1), 5126, "VEC4", static_cast<size_t>(kFrames), false, 0, 0});
                samplers.push_back({accTime, static_cast<int>(accs.size() - 1)});
                channels.push_back({baseNode + jIdx, "rotation", static_cast<int>(samplers.size() - 1)});
            }
        }

        std::string js;
        js.reserve(1u << 17);
        js += "{\"asset\":{\"version\":\"2.0\",\"generator\":\"ShowcaseTest\"},\"scene\":0,\"scenes\":[{\"nodes\":[";
        for (int c = 0; c < 15; ++c) {
            if (c) js += ',';
            js += std::to_string(c * 67) + "," + std::to_string(c * 67 + 66);
        }
        js += "]}],\"nodes\":[";
        for (int c = 0; c < 15; ++c) {
            const int ro = kCopies[c].rowOrder;
            const float cx = (ro < 0) ? kCopies[c].x : ((ro < 8) ? frontX[ro] : backX[ro - 8]);
            const float cz = (ro < 0) ? kCopies[c].z : ((ro < 8) ? 1.2f : -1.2f);
            const int baseNode = c * 67;
            for (int j = 0; j < 66; ++j) {
                if (c > 0 || j > 0) js += ',';
                /* Mix _<id> and .00N suffixes on joint names, including Spine1/2 and Thumb1/2/3! */
                char suffix[16];
                if (c % 2 == 0) std::snprintf(suffix, sizeof(suffix), "_%d", 10 + c * 3 + (j % 5));
                else std::snprintf(suffix, sizeof(suffix), ".%03d", c);
                js += "{\"name\":\"";
                js += kMixamo66[j].base;
                js += suffix;
                js += "\",\"translation\":[";
                char tbuf[96];
                const float tx = (j == 0) ? cx : kMixamo66[j].tx;
                const float ty = kMixamo66[j].ty;
                const float tz = (j == 0) ? cz : kMixamo66[j].tz;
                std::snprintf(tbuf, sizeof(tbuf), "%.5f,%.5f,%.5f]", tx, ty, tz);
                js += tbuf;
                std::vector<int> kids;
                for (int k = 0; k < 66; ++k) if (kMixamo66[k].parent == j) kids.push_back(baseNode + k);
                if (!kids.empty()) {
                    js += ",\"children\":[";
                    for (size_t k = 0; k < kids.size(); ++k) {
                        if (k) js += ',';
                        js += std::to_string(kids[k]);
                    }
                    js += ']';
                }
                js += '}';
            }
            js += ",{\"name\":\"BodyMesh_" + std::to_string(c) + "\",\"mesh\":0,\"skin\":" + std::to_string(c) + "}";
        }
        js += "],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,\"WEIGHTS_0\":2},\"indices\":3}]}],\"skins\":[";
        for (int c = 0; c < 15; ++c) {
            if (c) js += ',';
            js += "{\"joints\":[";
            for (int j = 0; j < 66; ++j) {
                if (j) js += ',';
                js += std::to_string(c * 67 + j);
            }
            js += "]}";
        }
        js += "],\"animations\":[{\"name\":\"Animation\",\"channels\":[";
        for (size_t i = 0; i < channels.size(); ++i) {
            if (i) js += ',';
            js += "{\"sampler\":" + std::to_string(channels[i].sampler) +
                  ",\"target\":{\"node\":" + std::to_string(channels[i].node) +
                  ",\"path\":\"" + channels[i].path + "\"}}";
        }
        js += "],\"samplers\":[";
        for (size_t i = 0; i < samplers.size(); ++i) {
            if (i) js += ',';
            js += "{\"input\":" + std::to_string(samplers[i].inAcc) +
                  ",\"output\":" + std::to_string(samplers[i].outAcc) + ",\"interpolation\":\"LINEAR\"}";
        }
        js += "]}],\"accessors\":[";
        for (size_t i = 0; i < accs.size(); ++i) {
            if (i) js += ',';
            char abuf[256];
            if (accs[i].bounds) {
                if (std::strcmp(accs[i].type, "VEC3") == 0) {
                    std::snprintf(abuf, sizeof(abuf),
                                  "{\"bufferView\":%d,\"componentType\":%d,\"count\":%zu,\"type\":\"VEC3\",\"min\":[%.4f,%.4f,%.4f],\"max\":[%.4f,%.4f,%.4f]}",
                                  accs[i].view, accs[i].comp, accs[i].count,
                                  accs[i].mn, accs[i].mn, accs[i].mn, accs[i].mx, accs[i].mx, accs[i].mx);
                } else {
                    std::snprintf(abuf, sizeof(abuf),
                                  "{\"bufferView\":%d,\"componentType\":%d,\"count\":%zu,\"type\":\"%s\",\"min\":[%.5f],\"max\":[%.5f]}",
                                  accs[i].view, accs[i].comp, accs[i].count, accs[i].type, accs[i].mn, accs[i].mx);
                }
            } else {
                std::snprintf(abuf, sizeof(abuf),
                              "{\"bufferView\":%d,\"componentType\":%d,\"count\":%zu,\"type\":\"%s\"}",
                              accs[i].view, accs[i].comp, accs[i].count, accs[i].type);
            }
            js += abuf;
        }
        js += "],\"bufferViews\":[";
        for (size_t i = 0; i < views.size(); ++i) {
            if (i) js += ',';
            js += "{\"buffer\":0,\"byteOffset\":" + std::to_string(views[i].off) +
                  ",\"byteLength\":" + std::to_string(views[i].len) + "}";
        }
        js += "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]}";
        while (js.size() & 3u) js.push_back(' ');

        std::vector<uint8_t> showcaseGlb(12 + 8 + js.size() + 8 + bin.size());
        const uint32_t magic = 0x46546C67u, ver = 2u;
        const uint32_t totalLen = static_cast<uint32_t>(showcaseGlb.size());
        const uint32_t jsLen = static_cast<uint32_t>(js.size()), jsType = 0x4E4F534Au;
        const uint32_t binLen = static_cast<uint32_t>(bin.size()), binType = 0x004E4942u;
        std::memcpy(showcaseGlb.data() + 0, &magic, 4);
        std::memcpy(showcaseGlb.data() + 4, &ver, 4);
        std::memcpy(showcaseGlb.data() + 8, &totalLen, 4);
        std::memcpy(showcaseGlb.data() + 12, &jsLen, 4);
        std::memcpy(showcaseGlb.data() + 16, &jsType, 4);
        std::memcpy(showcaseGlb.data() + 20, js.data(), js.size());
        std::memcpy(showcaseGlb.data() + 20 + js.size(), &binLen, 4);
        std::memcpy(showcaseGlb.data() + 24 + js.size(), &binType, 4);
        std::memcpy(showcaseGlb.data() + 28 + js.size(), bin.data(), bin.size());

        af_engine* scEngine = nullptr;
        check(af_engine_create(&spec, &cb, &scEngine) == AF_OK && scEngine != nullptr, "showcase: create fresh avatar engine");
        check(af_engine_import_glb_from_memory(scEngine, bytes, size) == AF_OK, "showcase: import baseline avatar");
        af_motion_import_report scReport{};
        const int32_t scRc = af_engine_import_motions_from_memory(scEngine, showcaseGlb.data(), showcaseGlb.size(), &scReport);
        std::printf("INFO showcase: rc=%d added=%d source_joints=%d mapped=%d msg=\"%s\"\n",
                    scRc, scReport.animations_added, scReport.source_joints, scReport.mapped_joints, scReport.message);
        check(scRc == AF_OK && scReport.compatible == 1, "showcase: 15-skin Mixamo showcase GLB is accepted");
        check(scReport.source_joints == 66 && scReport.mapped_joints >= 50,
              "showcase: 66 Mixamo joints with _id/.00N suffixes map cleanly including fingers");
        check(scReport.animations_added == 14 && af_engine_animation_count(scEngine) == builtIn + 14,
              "showcase: all 14 animated figures become 14 separate clips while the static T-pose copy is skipped");

        Model scm;
        scm.read(scEngine);
        const int jj = scm.animation("Jumping jacks");
        const int flex = scm.animation("Arms up flex");
        const int sq = scm.animation("Squats arms up");
        const int situps = scm.animation("Sit-ups");
        const int spins = scm.animation("Dance 4 spins");
        const int crossed = scm.animation("Idle arms crossed");
        check(jj == builtIn && flex == builtIn + 1 && sq == builtIn + 2 && situps == builtIn + 3 &&
              spins == builtIn + 9 && crossed == builtIn + 13,
              "showcase: 14 clips are ordered front-row (+Z) left-to-right then back-row (-Z) left-to-right");

        const float jjDur = af_engine_animation_duration(scEngine, jj);
        const float sqDur = af_engine_animation_duration(scEngine, sq);
        const float situpsDur = af_engine_animation_duration(scEngine, situps);
        std::printf("INFO showcase durations: Jumping jacks=%.2fs, Squats=%.2fs, Sit-ups=%.2fs\n", jjDur, sqDur, situpsDur);
        check(jjDur > 0.95f && jjDur < 1.25f && sqDur > 1.75f && sqDur < 2.05f && situpsDur > 8.5f,
              "showcase: repeating loop periods (1.10s, 1.90s) are trimmed while full-track clips keep their full length");

        /* Check finger phalanx classification wasn't clobbered by _<id> / .00N suffixes: thumb_03 moves on the mapped left thumb. */
        const std::vector<float> jjRest = scm.pose(-1, 0.0f);
        const std::vector<float> jjPeak = scm.pose(jj, jjDur * 0.5f);
        const float t3MoveL = length(scm.at(jjPeak, "thumb_03_L") - scm.at(jjPeak, "hand_L") -
                                     (scm.at(jjRest, "thumb_03_L") - scm.at(jjRest, "hand_L")));
        const float t3MoveR = length(scm.at(jjPeak, "thumb_03_R") - scm.at(jjPeak, "hand_R") -
                                     (scm.at(jjRest, "thumb_03_R") - scm.at(jjRest, "hand_R")));
        check(std::max(t3MoveL, t3MoveR) > 0.004f, "showcase: finger phalanx rotations survive trailing node copy suffixes");

        /* Export the avatar WITH the 14 retargeted clips and re-import into a fresh engine!
           Note scEngine is an imported GLB (exercising writeImportedGlb); also test a generated
           avatar below (exercising writeGlb). */
        uint8_t* expBytes = nullptr;
        size_t expSize = 0;
        check(af_engine_export_glb_to_memory(scEngine, &expBytes, &expSize) == AF_OK && expBytes != nullptr && expSize > 1000,
              "showcase: export imported avatar carrying built-in + 14 retargeted showcase clips");
        af_engine* reimp = nullptr;
        check(af_engine_create(&spec, &cb, &reimp) == AF_OK && reimp != nullptr, "showcase: create re-import engine");
        check(af_engine_import_glb_from_memory(reimp, expBytes, expSize) == AF_OK, "showcase: re-import exported GLB");
        check(af_engine_animation_count(reimp) == builtIn + 14,
              "showcase: re-imported GLB preserves all built-in + 14 custom retargeted clips");
        Model rem;
        rem.read(reimp);
        const int reJj = rem.animation("Jumping jacks");
        const int reSq = rem.animation("Squats arms up");
        check(reJj >= 0 && reSq >= 0, "showcase: custom clip names survive GLB export and re-import");
        if (reJj >= 0 && reSq >= 0) {
            const std::vector<float> preP = scm.pose(jj, jjDur * 0.5f);
            const std::vector<float> postP = rem.pose(reJj, jjDur * 0.5f);
            const float hipDiff = length(rem.at(postP, "hips") - scm.at(preP, "hips"));
            const float handDiff = length(rem.at(postP, "hand_L") - scm.at(preP, "hand_L"));
            std::printf("INFO showcase roundtrip (writeImportedGlb): hips diff=%.2f mm, hand_L diff=%.2f mm\n",
                        hipDiff * 1000.0f, handDiff * 1000.0f);
            check(hipDiff < 0.01f && handDiff < 0.015f,
                  "showcase: exported translation channels preserve restTranslation + hip offset cleanly");
        }
        af_arena_free(expBytes);
        af_engine_destroy(reimp);
        af_engine_destroy(scEngine);

        /* Also verify writeGlb (procedural avatar -> import showcase -> export -> re-import). */
        af_motion_import_report genSc{};
        check(af_engine_import_motions_from_memory(gen, showcaseGlb.data(), showcaseGlb.size(), &genSc) == AF_OK &&
              genSc.animations_added == 14, "showcase: procedural avatar engine accepts 14 showcase clips");
        uint8_t* genExp = nullptr;
        size_t genExpSize = 0;
        check(af_engine_export_glb_to_memory(gen, &genExp, &genExpSize) == AF_OK && genExp != nullptr,
              "showcase: procedural writeGlb exports built-in + custom retargeted clips");
        af_engine* genReimp = nullptr;
        check(af_engine_create(&spec, &cb, &genReimp) == AF_OK && genReimp != nullptr &&
              af_engine_import_glb_from_memory(genReimp, genExp, genExpSize) == AF_OK,
              "showcase: procedural writeGlb re-imports cleanly");
        check(af_engine_animation_count(genReimp) == af_engine_animation_count(gen),
              "showcase: procedural writeGlb preserves exact custom animation count");
        af_arena_free(genExp);
        af_engine_destroy(genReimp);
    }

    af_arena_free(bytes);
    af_engine_destroy(shown);
    af_engine_destroy(gen);
    std::printf("%s (%d failure%s)\n", gFailures == 0 ? "ALL PASS" : "FAILED", gFailures, gFailures == 1 ? "" : "s");
    return gFailures == 0 ? 0 : 1;
}

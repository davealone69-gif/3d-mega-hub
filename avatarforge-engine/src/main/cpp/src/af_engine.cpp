/*
 * af_engine.cpp -- implementation of the public C ABI declared in afcore.h.
 *
 * This is the only translation unit that touches the pubic ABI, and it is deliberately thin: it
 * owns the handle, the stage machine, the dirty mask, the conversion between kernel types and
 * plain-C structs, and nothing else. All geometry, rigging, texturing and export work happens in
 * the kernel files (af_body, af_rig, af_uv, af_texture, af_glb) so that the host test harness can
 * exercise every stage without an Android device in the loop.
 *
 * Ownership rules implemented here, because they are what a caller in Kotlin or Rust relies on:
 *   - every pointer handed out (vertices, indices, submeshes, materials, textures, joints) points
 *     into storage owned by the engine handle and stays valid until the next mutation call on that
 *     handle, or af_engine_destroy();
 *   - no exception ever crosses the ABI: every entry point catches, converts to an af_result and
 *     records a message the caller can read through af_engine_last_error();
 *   - the handle is thread-affine: one thread at a time. Heavy work fans out onto the engine's own
 *     thread pool *inside* a call.
 */
#include "../include/afcore.h"

#include "af_anatomy.h"
#include "af_autorig.h"
#include "af_body.h"
#include "af_field.h"
#include "af_glb.h"
#include "af_glb_read.h"
#include "af_image.h"
#include "af_kit_loader.h"
#include "af_png.h"
#include "af_prompt.h"
#include "af_retarget.h"
#include "af_rig.h"
#include "af_texture.h"
#include "af_threads.h"
#include "af_uv.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <vector>

using namespace af;

namespace {

/* ---------------------------------------------------------------------------------------------
 * Dirty mask: which outputs are up to date. A stage clears the bits its inputs invalidate.
 * ------------------------------------------------------------------------------------------- */
enum : uint32_t {
    DIRTY_METRICS     = 1u << 0,
    DIRTY_GEOMETRY    = 1u << 1,
    DIRTY_UV          = 1u << 2,
    DIRTY_TEXTURES    = 1u << 3,
    DIRTY_RIG         = 1u << 4,
    DIRTY_BLENDSHAPES = 1u << 5,
    DIRTY_ANIMATION   = 1u << 6,
    DIRTY_ALL         = 0x7Fu,
};

const char* regionLabel(int region) {
    static const char* const kNames[REGION_COUNT] = {
        "skin", "eye_left", "eye_right", "teeth", "tongue", "lips", "hair", "lash",
        "nail", "cloth_upper", "cloth_lower", "shoe", "gear", "cornea_left", "cornea_right",
        "hair_cards"
    };
    return (region >= 0 && region < REGION_COUNT) ? kNames[region] : "skin";
}

/* Resolve ABI-1 legacy values before any stage can observe the spec. Height stays in metres here;
   centimetre inputs are converted by their parser/UI boundary, never guessed from magnitude. */
void resolveSpecDefaults(af_spec* spec) {
    if (!spec) return;
    if (!std::isfinite(spec->height_m) || spec->height_m <= 0.0f) {
        spec->height_m = AF_DEFAULT_HEIGHT_M;
    }
    spec->height_m = std::max(1.30f, std::min(2.25f, spec->height_m));
}

bool hasMinorPromptMarker(const af_spec& spec) {
    static const char* const kMarkers[] = {
        "boy", "child", "girl", "kid", "minor", "schoolboy", "schoolgirl", "teen",
        "teenage", "underage"
    };
    const size_t length = strnlen(spec.prompt, sizeof(spec.prompt));
    std::string token;
    token.reserve(16);
    for (size_t i = 0; i <= length; ++i) {
        const unsigned char c = (i < length) ? static_cast<unsigned char>(spec.prompt[i]) : 0;
        if (std::isalnum(c)) {
            token.push_back(static_cast<char>(std::tolower(c)));
            continue;
        }
        if (!token.empty()) {
            for (const char* marker : kMarkers) {
                if (token == marker) return true;
            }
            token.clear();
        }
    }
    return false;
}

/* Outfit NONE is the real unclothed body surface. It is therefore adult-only even before detailed
   sexual anatomy exists. Keeping this rule at the C ABI means JNI, Rust and direct native callers
   cannot bypass the UI. */
const char* adultSafetyError(const af_spec& spec) {
    if (spec.outfit != AF_OUTFIT_NONE) return nullptr;
    if (hasMinorPromptMarker(spec)) {
        return "nude/anatomical generation rejects minor or teen prompt terms";
    }
    if (!std::isfinite(spec.age_years) || spec.age_years < 18.0f) {
        return "nude/anatomical generation requires age_years >= 18";
    }
    return nullptr;
}

} // namespace

/* The handle itself. Opaque to C, a normal C++ object here. */
struct af_engine {
    af_spec spec{};
    af_callbacks cb{};
    af_stage stage = AF_STAGE_IDLE;

    /* analysis */
    af_image_analysis analyses[4]{};
    int32_t analysisCount = 0;
    float analysisConfidence = 0.0f;
    int32_t promptMatched = 0;

    /* kernel state */
    BodyMetrics metrics{};
    std::unique_ptr<BodyField> field;
    Mesh mesh;                 /* current (possibly posed) geometry */
    Mesh restMesh;             /* bind-pose geometry                */
    UVLayout layout;
    TextureSet textures;
    Rig rig;

    /* ABI-facing buffers */
    std::vector<af_vertex> verts;
    std::vector<af_vertex> vertsRest;
    std::vector<uint32_t> indices;
    std::vector<af_submesh> submeshes;
    std::vector<af_material> materials;
    af_texture texViews[AF_TEX_COUNT]{};
    bool texValid[AF_TEX_COUNT] = {false, false, false, false, false};
    std::vector<af_joint_info> joints;
    std::vector<float> jointMatrices;
    std::vector<float> poseQuats;          /* current local rotations */
    std::vector<float> blendWeights;
    std::vector<KitMorphTarget> kitMorphTargets; /* sparse non-native AFHKIT01 body + face morphs */
    std::vector<float> kitMorphWeights;          /* follows the bundle's 100-target table order */
    std::vector<int32_t> kitFaceMorphIndices;   /* ARKit channel -> bundle target index */
    std::vector<uint32_t> kitBaseVertexForRender;
    uint32_t kitBaseVertexCount = 0;
    bool humanKitLoaded = false;
    std::vector<std::vector<float>> clipCache;   /* per clip: frames * joints * 4 */
    std::vector<std::vector<float>> clipOffsetCache;   /* per clip: frames * joints * 3, or empty */
    std::vector<int> clipFrameCount;
    std::vector<float> poseOffsets;        /* current local translation offsets, joints * 3 */
    /* The animations a caller can play on the model the engine holds: every clip of the library
       for a generated avatar; for an imported one, the file's own animations that the restored
       rig can play. */
    struct Animation {
        std::string name;
        float duration = 0.0f;
        bool looping = true;
        int32_t clip = 0;        /* af_clip id of a built-in clip; -1 for one that came from a file */
        int32_t cache = -1;      /* index into clipCache / clipOffsetCache / clipFrameCount */
        int32_t source = 0;      /* 0 built into the engine, 1 retargeted from an imported file */
        bool travels = false;    /* the source moved away; the clip plays on the spot */
    };
    std::vector<Animation> animations;
    /* Which joints each af_joint_mask covers: bit m of jointMasks[j] is set when joint j is in mask m. */
    std::vector<uint8_t> jointMasks;
    bool importedRig = false;              /* the rig was restored from a file, not built here */
    std::vector<ImportedMaterial> importedMaterials;
    std::vector<ImportedTexture> importedTextures;
    std::vector<Vec3> deformed;
    std::vector<uint8_t> glbBytes;

    uint64_t budgetBytes = 1536ull * 1024ull * 1024ull;
    int32_t quality = AF_QUALITY_FULL;
    uint64_t peakFieldBytes = 0;
    uint32_t dirty = DIRTY_ALL;
    bool geometryReady = false;
    std::string lastError;
    af_stats stats{};
    double tFit = 0, tGeometry = 0, tUv = 0, tTex = 0, tRig = 0, tExport = 0;

    void log(int severity, const std::string& msg) {
        if (cb.on_log) cb.on_log(cb.user, severity, msg.c_str());
    }
    void progress(int stageId, float f, const std::string& msg) {
        if (cb.on_progress) cb.on_progress(cb.user, stageId, f, msg.c_str());
    }
    bool cancelled() const { return cb.should_cancel && cb.should_cancel(cb.user) != 0; }
};

namespace {

/* Every entry point funnels through these two so that no exception can escape. */
int32_t guard(af_engine* e, const char* what, const std::function<int32_t()>& body) {
    if (!e) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (e->cancelled()) return static_cast<int32_t>(AF_ERR_CANCELLED);
    try {
        const int32_t rc = body();
        /* Error text describes the most recent call, not an old failure that a later successful
           operation recovered from. Positive values are successful record/match counts. */
        if (rc >= 0) e->lastError.clear();
        return rc;
    } catch (const std::bad_alloc&) {
        e->lastError = std::string(what) + ": out of memory";
        return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    } catch (const std::exception& ex) {
        e->lastError = std::string(what) + ": " + ex.what();
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    } catch (...) {
        e->lastError = std::string(what) + ": unknown failure";
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    }
}

float nowMs() {
    return static_cast<float>(std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

/* Estimated peak bytes for the geometry stage: one float per lattice sample plus the mesh. */
uint64_t estimateFieldBytes(const BodyField& field, const BodyBuildOptions& opt) {
    Vec3 lo, hi;
    field.boundsBody(&lo, &hi);
    Vec3 hlo, hhi;
    field.boundsHead(&hlo, &hhi);
    lo = lo.minv(hlo);
    hi = hi.maxv(hhi);
    for (int side = -1; side <= 1; side += 2) {
        Vec3 tlo, thi;
        field.boundsHand(side, &tlo, &thi);
        lo = lo.minv(tlo);
        hi = hi.maxv(thi);
        field.boundsFoot(side, &tlo, &thi);
        lo = lo.minv(tlo);
        hi = hi.maxv(thi);
    }
    if (field.hasApparel()) {
        Vec3 alo, ahi;
        field.boundsApparel(&alo, &ahi);
        lo = lo.minv(alo);
        hi = hi.maxv(ahi);
    }
    const double pad = 2.0 * opt.bodyCell;
    const double nx = std::ceil((hi.x - lo.x + 2.0 * pad) / opt.bodyCell) + 2.0;
    const double ny = std::ceil((hi.y - lo.y + 2.0 * pad) / opt.bodyCell) + 2.0;
    const double nz = std::ceil((hi.z - lo.z + 2.0 * pad) / opt.bodyCell) + 2.0;
    const double samples = nx * ny * nz;
    /* grid values (4 B/sample) + the extraction's cell list + the output mesh (upper bound). */
    return static_cast<uint64_t>(samples * 4.0 * 2.2);
}

int32_t ensureBudget(af_engine* e, uint64_t extraBytes, const char* what) {
    const uint64_t used = e->peakFieldBytes + extraBytes;
    if (used > e->budgetBytes) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%s would need %llu MB, budget is %llu MB",
                      what,
                      static_cast<unsigned long long>(used / (1024 * 1024)),
                      static_cast<unsigned long long>(e->budgetBytes / (1024 * 1024)));
        e->lastError = buf;
        return static_cast<int32_t>(AF_ERR_BUDGET_EXCEEDED);
    }
    return static_cast<int32_t>(AF_OK);
}

/* Rebuilds the ABI vertex/index buffers from the kernel mesh + skin weights. */
void rebuildVertexBuffers(af_engine* e, bool bindPose) {
    const Mesh& m = bindPose ? e->restMesh : e->mesh;
    const size_t n = m.vertexCount();
    std::vector<af_vertex>& out = bindPose ? e->vertsRest : e->verts;
    out.assign(n, af_vertex{});
    const int jointCount = e->rig.jointCount();
    const bool haveWeights = e->rig.weights().size() == n;
    for (size_t i = 0; i < n; ++i) {
        af_vertex& v = out[i];
        const Vec3& p = m.positions[i];
        v.pos[0] = p.x; v.pos[1] = p.y; v.pos[2] = p.z;
        const Vec3 nrm = (i < m.normals.size()) ? m.normals[i] : Vec3(0, 1, 0);
        v.normal[0] = nrm.x; v.normal[1] = nrm.y; v.normal[2] = nrm.z;
        if (i < m.tangents.size()) {
            v.tangent[0] = m.tangents[i].x; v.tangent[1] = m.tangents[i].y;
            v.tangent[2] = m.tangents[i].z; v.tangent[3] = m.tangents[i].w;
        } else {
            v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
        }
        if (m.uvs.size() >= (i + 1) * 2) {
            v.uv[0] = m.uvs[i * 2]; v.uv[1] = m.uvs[i * 2 + 1];
        }
        /* Colour multiplier: white. All colour lives in the baked base colour map, so the vertex
           colour is a neutral multiplier - which is also what lets the renderer tint a material at
           runtime (team colours, character customisation) without re-baking. */
        v.color[0] = v.color[1] = v.color[2] = v.color[3] = 1.0f;
        if (haveWeights && jointCount > 0) {
            const SkinWeights& sw = e->rig.weights()[i];
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += sw.weights[k];
            for (int k = 0; k < 4; ++k) {
                const int j = (sw.joints[k] < jointCount) ? static_cast<int>(sw.joints[k]) : 0;
                v.joints[k] = static_cast<uint16_t>(j);
                v.weights[k] = (sum > 1e-6f) ? (sw.weights[k] / sum) : (k == 0 ? 1.0f : 0.0f);
            }
        } else {
            v.weights[0] = 1.0f;
        }
    }
    if (bindPose) {
        e->indices = m.indices;
    }
}

void rebuildSubmeshesAndMaterials(af_engine* e) {
    e->materials.clear();
    e->submeshes.clear();
    const Mesh& m = e->mesh;
    if (m.triangleCount() == 0) return;

    /* Materials: one per distinct material NAME, in first-seen region order. */
    std::vector<int> regionOfMaterial;
    for (int r = 0; r < REGION_COUNT; ++r) {
        const std::string name = materialForRegion(r).name;
        int found = -1;
        for (size_t i = 0; i < e->materials.size(); ++i) {
            if (name == e->materials[i].name) { found = static_cast<int>(i); break; }
        }
        if (found < 0) {
            const MaterialDef& md = materialForRegion(r);
            af_material am{};
            std::snprintf(am.name, sizeof(am.name), "%s", md.name.c_str());
            /* The base colour factor is white for textured regions: every colour, including the
               colours chosen in the prompt, is baked into the base colour map once. Corneas are
               untextured refractive domes with 4% base alpha + Fresnel clearcoat. */
            const bool isCornea = (r == REGION_CORNEA_L || r == REGION_CORNEA_R);
            am.base_color_factor[0] = 1.0f;
            am.base_color_factor[1] = 1.0f;
            am.base_color_factor[2] = 1.0f;
            am.base_color_factor[3] = isCornea ? 0.04f : 1.0f;
            /* PBR factor overrides follow the documented convention: a negative spec value means "keep
               the material default". gear_metalness targets gear/shoes; cloth_roughness AND the new
               cloth_metalness target the garment regions. */
            if (e->spec.gear_metalness >= 0.0f && (r == REGION_GEAR || r == REGION_SHOE)) {
                am.metallic = e->spec.gear_metalness;
            } else if (e->spec.cloth_metalness >= 0.0f &&
                       (r == REGION_CLOTH_UPPER || r == REGION_CLOTH_LOWER)) {
                am.metallic = e->spec.cloth_metalness;
            } else {
                am.metallic = md.metallic;
            }
            am.roughness = (e->spec.cloth_roughness >= 0.0f && (r == REGION_CLOTH_UPPER || r == REGION_CLOTH_LOWER))
                               ? e->spec.cloth_roughness : md.roughness;
            am.ior = md.ior;
            am.sheen = md.sheen;
            am.sheen_tint = md.sheenTint;
            am.subsurface = md.subsurface;
            am.anisotropic = md.anisotropic;
            am.has_base_color_tex = isCornea ? 0 : 1;
            am.has_normal_tex = isCornea ? 0 : 1;
            am.has_mr_tex = isCornea ? 0 : 1;
            am.has_ao_tex = isCornea ? 0 : 1;
            e->materials.push_back(am);
            regionOfMaterial.push_back(r);
        }
    }

    /* Submeshes: contiguous index ranges per material, sharing the whole vertex buffer (the
       renderer binds one VBO and draws each range; a per-submesh vertex copy would duplicate
       14 MB of vertex data for nothing). */
    std::vector<std::vector<uint32_t>> groupIndices(e->materials.size());
    for (size_t t = 0; t < m.triangleCount(); ++t) {
        const int32_t r = m.regions.empty() ? 0 : m.regions[m.indices[t * 3]];
        const std::string name = materialForRegion((r >= 0 && r < REGION_COUNT) ? r : 0).name;
        int mat = 0;
        for (size_t i = 0; i < e->materials.size(); ++i) {
            if (name == e->materials[i].name) { mat = static_cast<int>(i); break; }
        }
        std::vector<uint32_t>& g = groupIndices[static_cast<size_t>(mat)];
        g.push_back(m.indices[t * 3]);
        g.push_back(m.indices[t * 3 + 1]);
        g.push_back(m.indices[t * 3 + 2]);
    }
    uint32_t indexOffset = 0;
    for (size_t i = 0; i < e->materials.size(); ++i) {
        if (groupIndices[i].empty()) continue;
        af_submesh sm{};
        sm.region = regionOfMaterial[i];
        sm.vertex_offset = 0;
        sm.vertex_count = static_cast<int32_t>(m.vertexCount());
        sm.index_offset = static_cast<int32_t>(indexOffset);
        sm.index_count = static_cast<int32_t>(groupIndices[i].size());
        sm.material_index = static_cast<int32_t>(i);
        Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
        for (uint32_t idx : groupIndices[i]) {
            const Vec3& p = m.positions[idx];
            mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y); mn.z = std::min(mn.z, p.z);
            mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y); mx.z = std::max(mx.z, p.z);
        }
        sm.bounds_min[0] = mn.x; sm.bounds_min[1] = mn.y; sm.bounds_min[2] = mn.z;
        sm.bounds_max[0] = mx.x; sm.bounds_max[1] = mx.y; sm.bounds_max[2] = mx.z;
        e->submeshes.push_back(sm);
        indexOffset += static_cast<uint32_t>(groupIndices[i].size());
    }
    /* The shared index buffer must be grouped the same way, or the ranges above point at the
       wrong triangles. */
    e->indices.clear();
    e->indices.reserve(m.indices.size());
    for (size_t i = 0; i < e->materials.size(); ++i) {
        e->indices.insert(e->indices.end(), groupIndices[i].begin(), groupIndices[i].end());
    }
}

/*
 * Which joints belong to which part of the body, for layered playback. Decided by the rig's own
 * names and hierarchy: the upper body is the first spine joint and everything that hangs from it;
 * an arm is a clavicle and everything below it; the head is the neck and everything above it.
 */
void rebuildJointMasks(af_engine* e) {
    const std::vector<Joint>& joints = e->rig.joints();
    const size_t J = joints.size();
    e->jointMasks.assign(J, static_cast<uint8_t>(1u << AF_MASK_FULL_BODY));
    auto markSubtree = [&](const char* rootName, int mask) {
        const int root = e->rig.jointIndex(rootName);
        if (root < 0) return;
        for (size_t j = 0; j < J; ++j) {
            for (int a = static_cast<int>(j); a >= 0; a = joints[static_cast<size_t>(a)].parent) {
                if (a == root) { e->jointMasks[j] |= static_cast<uint8_t>(1u << mask); break; }
            }
        }
    };
    markSubtree("spine_01", AF_MASK_UPPER_BODY);
    markSubtree("clavicle_L", AF_MASK_LEFT_ARM);
    markSubtree("clavicle_R", AF_MASK_RIGHT_ARM);
    markSubtree("clavicle_L", AF_MASK_ARMS);
    markSubtree("clavicle_R", AF_MASK_ARMS);
    markSubtree("neck_01", AF_MASK_HEAD);
    for (size_t j = 0; j < J; ++j) {
        if (!(e->jointMasks[j] & (1u << AF_MASK_UPPER_BODY))) e->jointMasks[j] |= static_cast<uint8_t>(1u << AF_MASK_LOWER_BODY);
    }
}

void rebuildJointInfo(af_engine* e) {
    const std::vector<Joint>& src = e->rig.joints();
    e->joints.assign(src.size(), af_joint_info{});
    for (size_t i = 0; i < src.size(); ++i) {
        const Joint& j = src[i];
        std::snprintf(e->joints[i].name, sizeof(e->joints[i].name), "%s", j.name.c_str());
        e->joints[i].parent = j.parent;
        e->joints[i].flags = j.flags;
        e->joints[i].rest_translation[0] = j.restTranslation.x;
        e->joints[i].rest_translation[1] = j.restTranslation.y;
        e->joints[i].rest_translation[2] = j.restTranslation.z;
        e->joints[i].rest_rotation[0] = j.restRotation.x;
        e->joints[i].rest_rotation[1] = j.restRotation.y;
        e->joints[i].rest_rotation[2] = j.restRotation.z;
        e->joints[i].rest_rotation[3] = j.restRotation.w;
    }
}

void refreshTextures(af_engine* e) {
    const std::vector<uint8_t>* maps[AF_TEX_COUNT] = {
        &e->textures.baseColor, &e->textures.normal, &e->textures.metallicRoughness,
        &e->textures.occlusion, &e->textures.subsurface
    };
    const int channels[AF_TEX_COUNT] = {4, 4, 4, 1, 4};
    for (int i = 0; i < AF_TEX_COUNT; ++i) {
        af_texture& t = e->texViews[i];
        t.width = e->textures.width;
        t.height = e->textures.height;
        t.channels = channels[i];
        t.mip_levels = 1;      /* the renderer generates mips on the GPU */
        t.byte_size = static_cast<uint64_t>(maps[i]->size());
        t.data = maps[i]->empty() ? nullptr : maps[i]->data();
        e->texValid[i] = !maps[i]->empty();
    }
}

void updateStats(af_engine* e) {
    af_stats& s = e->stats;
    s.vertex_count = static_cast<int32_t>(e->verts.size());
    s.index_count = static_cast<int32_t>(e->indices.size());
    s.triangle_count = static_cast<int32_t>(e->indices.size() / 3);
    s.submesh_count = static_cast<int32_t>(e->submeshes.size());
    s.joint_count = e->rig.jointCount();
    s.blendshape_count = e->stats.blendshape_count;
    s.geometry_bytes = static_cast<uint64_t>(e->verts.size()) * sizeof(af_vertex) +
                       static_cast<uint64_t>(e->indices.size()) * sizeof(uint32_t);
    s.texture_bytes = e->textures.width > 0 ? textureSetBytes(e->textures) : 0;
    s.peak_field_bytes = e->peakFieldBytes;
    s.fit_anatomy_ms = static_cast<float>(e->tFit);
    s.field_ms = static_cast<float>(e->tGeometry);
    s.isosurface_ms = 0.0f;      /* folded into field_ms: one unified pass, reported honestly */
    s.garment_ms = 0.0f;
    s.hair_ms = 0.0f;
    s.uv_ms = static_cast<float>(e->tUv);
    s.texture_ms = static_cast<float>(e->tTex);
    s.rig_ms = static_cast<float>(e->tRig);
    s.export_ms = static_cast<float>(e->tExport);
}

} // namespace

/* ==============================================================================================
 * Lifetime
 * ============================================================================================ */
extern "C" {

int32_t af_engine_abi_version(void) { return AF_ABI_VERSION; }

int32_t af_engine_create(const af_spec* spec, const af_callbacks* callbacks, af_engine** out_engine) {
    if (!out_engine) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    *out_engine = nullptr;
    af_engine* e = new (std::nothrow) af_engine();
    if (!e) return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    af_spec_init(&e->spec);
    if (spec) {
        /* Copy field by field: a caller built against ABI 1 may pass a smaller struct, and
           struct_size says how much of it is real. */
        const size_t n = static_cast<size_t>(spec->struct_size > 0)
                             ? std::min(sizeof(af_spec), static_cast<size_t>(spec->struct_size))
                             : sizeof(af_spec);
        std::memcpy(&e->spec, spec, n);
        e->spec.struct_size = static_cast<int32_t>(sizeof(af_spec));
    }
    resolveSpecDefaults(&e->spec);
    if (adultSafetyError(e->spec)) {
        delete e;
        return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    }
    if (callbacks) e->cb = *callbacks;
    e->blendWeights.assign(kBlendshapeCount, 0.0f);
    e->stats.blendshape_count = 0;
    *out_engine = e;
    return static_cast<int32_t>(AF_OK);
}

void af_engine_clear_callbacks(af_engine* engine) {
    if (engine) engine->cb = af_callbacks{};
}

void af_engine_destroy(af_engine* engine) {
    delete engine;
}

int32_t af_engine_reset(af_engine* engine, const af_spec* spec) {
    return guard(engine, "reset", [&]() {
        af_spec fresh;
        af_spec_init(&fresh);
        if (spec) {
            const size_t n = static_cast<size_t>(spec->struct_size > 0)
                                 ? std::min(sizeof(af_spec), static_cast<size_t>(spec->struct_size))
                                 : sizeof(af_spec);
            std::memcpy(&fresh, spec, n);
            fresh.struct_size = static_cast<int32_t>(sizeof(af_spec));
        }
        resolveSpecDefaults(&fresh);
        if (const char* safety = adultSafetyError(fresh)) {
            engine->lastError = std::string("reset: ") + safety;
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        engine->spec = fresh;
        engine->field.reset();
        engine->mesh = Mesh();
        engine->restMesh = Mesh();
        engine->layout = UVLayout();
        engine->textures = TextureSet();
        engine->rig = Rig();
        engine->verts.clear();
        engine->vertsRest.clear();
        engine->indices.clear();
        engine->submeshes.clear();
        engine->materials.clear();
        engine->joints.clear();
        engine->jointMatrices.clear();
        engine->poseQuats.clear();
        engine->kitMorphTargets.clear();
        engine->kitMorphWeights.clear();
        engine->kitFaceMorphIndices.clear();
        engine->kitBaseVertexForRender.clear();
        engine->kitBaseVertexCount = 0;
        engine->humanKitLoaded = false;
        engine->clipCache.clear();
        engine->clipFrameCount.clear();
        engine->deformed.clear();
        engine->glbBytes.clear();
        engine->geometryReady = false;
        engine->analysisCount = 0;
        engine->promptMatched = 0;
        engine->dirty = DIRTY_ALL;
        engine->stage = AF_STAGE_IDLE;
        engine->peakFieldBytes = 0;
        for (int i = 0; i < AF_TEX_COUNT; ++i) {
            engine->texValid[i] = false;
            engine->texViews[i] = af_texture{};
        }
        std::fill(engine->blendWeights.begin(), engine->blendWeights.end(), 0.0f);
        engine->stats = af_stats{};
        engine->log(AF_LOG_INFO, "engine reset");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_set_memory_budget(af_engine* engine, uint64_t bytes) {
    if (!engine) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (bytes < 64ull * 1024ull * 1024ull) return static_cast<int32_t>(AF_ERR_INVALID_ARG);   /* below the floor */
    engine->budgetBytes = bytes;
    return static_cast<int32_t>(AF_OK);
}

int32_t af_engine_set_quality(af_engine* engine, int32_t quality) {
    if (!engine) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (quality != AF_QUALITY_DRAFT && quality != AF_QUALITY_FULL) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (engine->quality != quality) {
        engine->quality = quality;
        engine->dirty = DIRTY_ALL;
        engine->geometryReady = false;
    }
    return static_cast<int32_t>(AF_OK);
}

int32_t af_engine_set_gpu_hint(af_engine* engine, const char* hint) {
    if (!engine || !hint) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    std::snprintf(engine->stats.gpu_hint, sizeof(engine->stats.gpu_hint), "%s", hint);
    return static_cast<int32_t>(AF_OK);
}

/* ==============================================================================================
 * Inputs
 * ============================================================================================ */
int32_t af_engine_analyze_prompt(af_engine* engine, const char* prompt, af_spec* out_spec) {
    return guard(engine, "analyze_prompt", [&]() {
        if (!prompt) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        engine->stage = AF_STAGE_ANALYZE_INPUTS;
        engine->progress(AF_STAGE_ANALYZE_INPUTS, 0.0f, "reading prompt");
        const af_spec previous = engine->spec;
        PromptParse parse;
        const int matched = parsePrompt(prompt, &engine->spec, &parse);
        if (const char* safety = adultSafetyError(engine->spec)) {
            engine->spec = previous;
            engine->lastError = std::string("analyze_prompt: ") + safety;
            if (out_spec) *out_spec = previous;
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        engine->promptMatched = matched;
        for (int i = 0; i < parse.tokenCount; ++i) {
            engine->log(AF_LOG_INFO, std::string("understood \"") + parse.tokens[i].text +
                                         "\" -> " + parse.tokens[i].field);
        }
        if (matched == 0) {
            engine->log(AF_LOG_WARN, "prompt recognised no attributes; using the default spec");
        } else {
            /* Any spec change invalidates everything downstream of the anatomy. */
            engine->dirty |= DIRTY_ALL;
            engine->geometryReady = false;
        }
        if (out_spec) *out_spec = engine->spec;
        engine->progress(AF_STAGE_ANALYZE_INPUTS, 1.0f, "prompt interpreted");
        return static_cast<int32_t>(matched);
    });
}

int32_t af_engine_analyze_images(af_engine* engine, const af_image* images, int32_t image_count,
                                 af_image_analysis* out_analyses, int32_t max_analyses) {
    return guard(engine, "analyze_images", [&]() {
        if (!images || image_count <= 0) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        engine->stage = AF_STAGE_ANALYZE_INPUTS;
        engine->analysisCount = 0;
        int32_t produced = 0;
        for (int32_t i = 0; i < image_count && i < 4; ++i) {
            if (engine->cancelled()) return static_cast<int32_t>(AF_ERR_CANCELLED);
            engine->progress(AF_STAGE_ANALYZE_INPUTS, static_cast<float>(i) / image_count,
                             "analysing reference image");
            af_image_analysis a{};
            if (!analyseImage(images[i], &a)) {
                engine->log(AF_LOG_WARN, "reference image could not be analysed (empty or unreadable)");
                continue;
            }
            engine->analyses[engine->analysisCount++] = a;
            if (out_analyses && produced < max_analyses) out_analyses[produced] = a;
            ++produced;
        }
        if (engine->analysisCount == 0) return static_cast<int32_t>(AF_ERR_INVALID_ARG);

        /* Identity reference is the first image unless one is explicitly marked. Clothing wins if
           present, because that is the image the user pointed at for the outfit. */
        const af_image_analysis* identity = &engine->analyses[0];
        const af_image_analysis* clothing = nullptr;
        for (int32_t i = 0; i < image_count && i < 4; ++i) {
            if (images[i].role == AF_IMAGE_CLOTHING) clothing = &engine->analyses[std::min<int32_t>(i, engine->analysisCount - 1)];
            if (images[i].role == AF_IMAGE_IDENTITY) identity = &engine->analyses[std::min<int32_t>(i, engine->analysisCount - 1)];
        }
        float confidence = 0.0f;
        specFromAnalysis(*identity, clothing, &engine->spec, &confidence);
        engine->analysisConfidence = confidence;
        engine->dirty |= DIRTY_ALL;
        engine->geometryReady = false;
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "identity: full body %s, coverage %.2f, melanin %.2f, confidence %.2f",
                      identity->is_full_body ? "yes" : "no", identity->subject_coverage,
                      engine->spec.skin_melanin, confidence);
        engine->log(AF_LOG_INFO, buf);
        engine->progress(AF_STAGE_ANALYZE_INPUTS, 1.0f, "reference images analysed");
        return produced;
    });
}

/* ==============================================================================================
 * Stages
 * ============================================================================================ */
int32_t af_engine_fit_anatomy(af_engine* engine) {
    return guard(engine, "fit_anatomy", [&]() {
        if (const char* safety = adultSafetyError(engine->spec)) {
            engine->lastError = std::string("fit_anatomy: ") + safety;
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        engine->stage = AF_STAGE_FIT_ANATOMY;
        engine->progress(AF_STAGE_FIT_ANATOMY, 0.0f, "solving anthropometry");
        const float t0 = nowMs();
        engine->metrics = Anatomy::solve(engine->spec);
        /* Publish the exact resolved stature back into the canonical spec used by texture/export.
           This keeps metadata, renderer bounds and anatomy on one non-zero value. */
        engine->spec.height_m = engine->metrics.height;
        engine->field.reset(new BodyField(engine->metrics));
        ApparelOptions ap;
        ap.outfit = engine->spec.outfit;
        ap.footwear = engine->spec.footwear;
        ap.hair = engine->spec.hair_style;
        /* Parse optional deterministic mix-and-match layers from [afx:...] prompt tag
           (hs=hosiery, hg=3D headgear/horns/ears/helmets, tl=tail/wings). */
        {
            const std::string pr(engine->spec.prompt);
            const size_t open = pr.find("[afx:");
            if (open != std::string::npos) {
                const size_t close = pr.find(']', open);
                if (close != std::string::npos && close > open + 5) {
                    const std::string body = pr.substr(open + 5, close - (open + 5));
                    size_t pos = 0;
                    while (pos < body.size()) {
                        const size_t next = body.find(':', pos);
                        const std::string tok = body.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
                        if (tok.size() == 3 && tok[2] >= '0' && tok[2] <= '9') {
                            const int val = tok[2] - '0';
                            if (tok.compare(0, 2, "hs") == 0) ap.hosiery = std::min(val, 6);
                            else if (tok.compare(0, 2, "hg") == 0) ap.headgear = std::min(val, 8);
                            else if (tok.compare(0, 2, "tl") == 0) ap.tailWings = std::min(val, 3);
                        }
                        if (next == std::string::npos) break;
                        pos = next + 1;
                    }
                }
            }
        }
        ap.adultNudeAnatomy = (engine->spec.outfit == AF_OUTFIT_NONE &&
                               std::isfinite(engine->spec.age_years) &&
                               engine->spec.age_years >= 18.0f);
        /* The lattice the caller will extract on; see BodyBuildOptions::bodyCell. */
        BodyBuildOptions opt;
        ap.latticeCell = (engine->quality == AF_QUALITY_DRAFT) ? 0.016f : opt.bodyCell;
        engine->field->setApparel(ap);
        engine->tFit = nowMs() - t0;
        engine->dirty = DIRTY_ALL & ~DIRTY_METRICS;
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "stature %.3f m, crown %.3f m, chin %.3f m, shoulder %.3f m, hip %.3f m",
                      engine->metrics.height, engine->metrics.y.crownY, engine->metrics.y.chinY,
                      engine->metrics.y.shoulderY, engine->metrics.y.hipY);
        engine->log(AF_LOG_INFO, buf);
        engine->progress(AF_STAGE_FIT_ANATOMY, 1.0f, "anatomy solved");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_build_geometry(af_engine* engine) {
    return guard(engine, "build_geometry", [&]() {
        if (!engine->field) return static_cast<int32_t>(AF_ERR_NOT_READY);
        engine->stage = AF_STAGE_GEOMETRY;
        BodyBuildOptions opt;
        if (engine->quality == AF_QUALITY_DRAFT) {
            opt.bodyCell = 0.016f;
            opt.detailRounds = 1;
            opt.refineBody = false;
        }
        opt.threads = defaultThreadCount();
        opt.cancelled = [engine]() { return engine->cancelled(); };
        opt.progress = [engine](int stage, float f) {
            engine->progress(AF_STAGE_GEOMETRY, f, stage == 0 ? "sampling the signed distance field"
                                                : stage == 1 ? "extracting the isosurface"
                                                             : "refining and repairing topology");
        };
        const uint64_t need = estimateFieldBytes(*engine->field, opt);
        const int32_t budget = ensureBudget(engine, need, "geometry");
        if (budget != AF_OK) return budget;

        const float t0 = nowMs();
        BodyBuildReport rep;
        Mesh built;
        if (!buildBodyMesh(*engine->field, opt, &built, &rep)) {
            engine->lastError = "geometry stage failed";
            return static_cast<int32_t>(AF_ERR_INTERNAL);
        }
        engine->peakFieldBytes = need;
        engine->mesh = std::move(built);
        engine->restMesh = engine->mesh;
        engine->kitMorphTargets.clear();
        engine->kitMorphWeights.clear();
        engine->kitFaceMorphIndices.clear();
        engine->kitBaseVertexForRender.clear();
        engine->kitBaseVertexCount = 0;
        engine->humanKitLoaded = false;
        engine->importedRig = false;
        engine->importedMaterials.clear();
        engine->importedTextures.clear();
        engine->tGeometry = nowMs() - t0;
        engine->geometryReady = true;
        engine->dirty = DIRTY_ALL & ~(DIRTY_METRICS | DIRTY_GEOMETRY);
        char buf[200];
        std::snprintf(buf, sizeof(buf),
                      "%zu triangles, %zu vertices, open edges %zu, non-manifold %zu, %s, %.0f ms",
                      engine->mesh.triangleCount(), engine->mesh.vertexCount(),
                      rep.openEdgesAfterRepair, rep.nonManifoldEdges,
                      rep.quality == TopologyQuality::WATERTIGHT ? "watertight"
                          : (rep.quality == TopologyQuality::REPAIRED ? "repaired" : "degraded"),
                      rep.millis);
        engine->log(rep.quality == TopologyQuality::DEGRADED ? AF_LOG_WARN : AF_LOG_INFO, buf);
        engine->progress(AF_STAGE_GEOMETRY, 1.0f, "geometry complete");

        /* The ABI's buffers are refreshed only when everything downstream exists, so a caller
           cannot observe a half-built mesh. */
        rebuildVertexBuffers(engine, false);
        rebuildVertexBuffers(engine, true);
        /* Statistics are part of the contract too: a caller driving the stages by hand sees
           vertex_count/joint_count/peak_field_bytes after each one, not only after export. (They
           used to stay zero until the export stage, which made a staged build look like it had
           produced nothing.) */
        updateStats(engine);
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_unwrap_uv(af_engine* engine) {
    return guard(engine, "unwrap_uv", [&]() {
        if (!engine->geometryReady) return static_cast<int32_t>(AF_ERR_NOT_READY);
        engine->stage = AF_STAGE_UV_UNWRAP;
        engine->progress(AF_STAGE_UV_UNWRAP, 0.2f, "charting and packing the atlas");
        const float t0 = nowMs();
        UVLayout layout;
        if (!unwrapAtlas(&engine->mesh, 2048, 2048, &layout)) {
            engine->lastError = "UV unwrap failed";
            return static_cast<int32_t>(AF_ERR_INTERNAL);
        }
        engine->layout = layout;
        engine->restMesh = engine->mesh;      /* keep the bind pose in sync with the split mesh */
        engine->tUv = nowMs() - t0;
        engine->dirty = DIRTY_ALL & ~(DIRTY_METRICS | DIRTY_GEOMETRY | DIRTY_UV);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%zu charts, coverage %.2f, %.0f texels/m, %.0f ms",
                      layout.charts.size(), layout.coverage, layout.texelsPerMeter, engine->tUv);
        engine->log(AF_LOG_INFO, buf);
        rebuildVertexBuffers(engine, false);
        rebuildVertexBuffers(engine, true);
        engine->progress(AF_STAGE_UV_UNWRAP, 1.0f, "atlas ready");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_bake_textures(af_engine* engine) {
    return guard(engine, "bake_textures", [&]() {
        if (!engine->geometryReady || engine->layout.charts.empty()) return static_cast<int32_t>(AF_ERR_NOT_READY);
        engine->stage = AF_STAGE_BAKE_TEXTURES;
        engine->progress(AF_STAGE_BAKE_TEXTURES, 0.1f, "baking PBR maps");
        BakeOptions bo;
        bo.width = 2048;
        bo.height = 2048;
        const uint64_t need = static_cast<uint64_t>(bo.width) * bo.height * 17ull;
        const int32_t budget = ensureBudget(engine, need, "texture bake");
        if (budget != AF_OK) return budget;
        const float t0 = nowMs();
        TextureSet ts;
        bo.field = engine->field.get();
        if (!bakeTextures(engine->mesh, engine->layout, engine->metrics, engine->spec, bo, &ts)) {
            engine->lastError = "texture bake failed";
            return static_cast<int32_t>(AF_ERR_INTERNAL);
        }
        engine->textures = std::move(ts);
        engine->tTex = nowMs() - t0;
        engine->dirty &= ~DIRTY_TEXTURES;
        refreshTextures(engine);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%dx%d, %.1f MB, %.0f ms", engine->textures.width,
                      engine->textures.height, textureSetBytes(engine->textures) / 1048576.0, engine->tTex);
        engine->log(AF_LOG_INFO, buf);
        engine->progress(AF_STAGE_BAKE_TEXTURES, 1.0f, "textures baked");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_rig(af_engine* engine) {
    return guard(engine, "rig", [&]() {
        if (!engine->geometryReady) return static_cast<int32_t>(AF_ERR_NOT_READY);
        engine->stage = AF_STAGE_RIG;
        engine->progress(AF_STAGE_RIG, 0.2f, "building the skeleton");
        const float t0 = nowMs();
        Rig rig;
        if (!rig.build(*engine->field, engine->mesh)) {
            engine->lastError = "rig build failed";
            return static_cast<int32_t>(AF_ERR_INTERNAL);
        }
        engine->rig = std::move(rig);
        engine->tRig = nowMs() - t0;
        engine->poseQuats.assign(static_cast<size_t>(engine->rig.jointCount()) * 4, 0.0f);
        for (int j = 0; j < engine->rig.jointCount(); ++j) {
            engine->poseQuats[static_cast<size_t>(j) * 4 + 3] = 1.0f;   /* identity */
        }
        engine->jointMatrices.assign(static_cast<size_t>(engine->rig.jointCount()) * 16, 0.0f);
        /* Publish the bind-pose matrices immediately: a caller that reads joint matrices before
           posing must see the rest pose, not zeros. */
        {
            std::vector<Quat> identity(static_cast<size_t>(engine->rig.jointCount()));
            const std::vector<Mat4> world = engine->rig.computeWorld(identity);
            for (size_t j = 0; j < world.size() && j * 16 + 16 <= engine->jointMatrices.size(); ++j) {
                std::memcpy(&engine->jointMatrices[j * 16], world[j].m, 16 * sizeof(float));
            }
        }
        engine->dirty &= ~DIRTY_RIG;
        rebuildJointInfo(engine);
        rebuildVertexBuffers(engine, false);
        rebuildVertexBuffers(engine, true);
        rebuildSubmeshesAndMaterials(engine);
        char buf[160];
        std::snprintf(buf, sizeof(buf), "%d joints, %zu weighted vertices, %.0f ms",
                      engine->rig.jointCount(), engine->rig.weights().size(), engine->tRig);
        engine->log(AF_LOG_INFO, buf);
        engine->progress(AF_STAGE_RIG, 1.0f, "skeleton and skin weights ready");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_bake_blendshapes(af_engine* engine) {
    return guard(engine, "bake_blendshapes", [&]() {
        if (engine->rig.jointCount() == 0) return static_cast<int32_t>(AF_ERR_NOT_READY);
        engine->stage = AF_STAGE_BLENDSHAPES;
        engine->progress(AF_STAGE_BLENDSHAPES, 0.2f, "computing facial targets");
        int produced = 0;
        for (int c = 0; c < kBlendshapeCount; ++c) {
            if (engine->cancelled()) return static_cast<int32_t>(AF_ERR_CANCELLED);
            const std::vector<Vec3>& deltas = engine->rig.blendshapeDeltas(c);
            if (deltas.size() == engine->mesh.vertexCount()) ++produced;
            if (c % 8 == 0) {
                engine->progress(AF_STAGE_BLENDSHAPES, 0.2f + 0.7f * static_cast<float>(c) / kBlendshapeCount,
                                 "computing facial targets");
            }
        }
        engine->stats.blendshape_count = produced;
        engine->dirty &= ~DIRTY_BLENDSHAPES;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%d ARKit-compatible blendshape targets", produced);
        engine->log(produced == kBlendshapeCount ? AF_LOG_INFO : AF_LOG_WARN, buf);
        engine->progress(AF_STAGE_BLENDSHAPES, 1.0f, "facial rig ready");
        return static_cast<int32_t>((produced == kBlendshapeCount) ? AF_OK : AF_ERR_INTERNAL);
    });
}

int32_t af_engine_bake_animation(af_engine* engine) {
    return guard(engine, "bake_animation", [&]() {
        if (engine->rig.jointCount() == 0) return static_cast<int32_t>(AF_ERR_NOT_READY);
        engine->stage = AF_STAGE_ANIMATION;
        const std::vector<Clip>& clips = builtinClips();
        if (clips.empty()) return static_cast<int32_t>(AF_ERR_INTERNAL);
        const int jointCount = engine->rig.jointCount();
        const float hz = 30.0f;
        const float motionScale = engine->rig.motionScale();
        const bool useAutoRigAlign = engine->rig.autoRigAlign();
        const std::vector<Quat> align = useAutoRigAlign ? computeAutoRigCanonicalAlignment(engine->rig)
                                                        : std::vector<Quat>{};
        engine->clipCache.assign(clips.size(), {});
        engine->clipOffsetCache.assign(clips.size(), {});
        engine->clipFrameCount.assign(clips.size(), 0);
        engine->poseOffsets.assign(static_cast<size_t>(jointCount) * 3, 0.0f);
        int boundTotal = 0;
        for (size_t ci = 0; ci < clips.size(); ++ci) {
            const Clip& clip = clips[ci];
            const int frames = std::max(2, static_cast<int>(std::ceil(clip.duration * hz)) + 1);
            std::vector<float>& cache = engine->clipCache[ci];
            cache.assign(static_cast<size_t>(frames) * jointCount * 4, 0.0f);
            /* Bind the clip's tracks once, by name, then evaluate. The bind table is also what the
               ABI's sample/apply calls use, so playback never re-resolves a joint. */
            std::vector<std::pair<int, const Track*>> bound;
            for (const Track& tr : clip.tracks) {
                const int j = engine->rig.jointIndex(tr.jointName.c_str());
                if (j >= 0) bound.emplace_back(j, &tr);
            }
            boundTotal += static_cast<int>(bound.size());
            if (useAutoRigAlign) {
                std::vector<Quat> locals;
                std::vector<Vec3> trans;
                for (int f = 0; f < frames; ++f) {
                    const float t = clip.duration * static_cast<float>(f) / static_cast<float>(frames - 1);
                    evaluateClipOnRig(engine->rig, clip, t, align, &locals, &trans);
                    for (int j = 0; j < jointCount; ++j) {
                        Quat q = locals[static_cast<size_t>(j)];
                        if (f > 0) {
                            const float* prev = &cache[(static_cast<size_t>(f - 1) * jointCount + j) * 4];
                            if (prev[0] * q.x + prev[1] * q.y + prev[2] * q.z + prev[3] * q.w < 0.0f) {
                                q = q * -1.0f;
                            }
                        }
                        float* dst = &cache[(static_cast<size_t>(f) * jointCount + j) * 4];
                        dst[0] = q.x; dst[1] = q.y; dst[2] = q.z; dst[3] = q.w;
                        const Vec3& tv = trans[static_cast<size_t>(j)];
                        if (std::fabs(tv.x) > 1e-6f || std::fabs(tv.y) > 1e-6f || std::fabs(tv.z) > 1e-6f) {
                            std::vector<float>& off = engine->clipOffsetCache[ci];
                            if (off.empty()) off.assign(static_cast<size_t>(frames) * jointCount * 3, 0.0f);
                            float* o = &off[(static_cast<size_t>(f) * jointCount + j) * 3];
                            o[0] = tv.x; o[1] = tv.y; o[2] = tv.z;
                        }
                    }
                }
            } else {
                for (int f = 0; f < frames; ++f) {
                    const float t = clip.duration * static_cast<float>(f) / static_cast<float>(frames - 1);
                    for (int j = 0; j < jointCount; ++j) {
                        cache[(static_cast<size_t>(f) * jointCount + j) * 4 + 3] = 1.0f;   /* identity */
                    }
                    for (const auto& bt : bound) {
                        const Quat q = bt.second->sample(t);
                        float* dst = &cache[(static_cast<size_t>(f) * jointCount + bt.first) * 4];
                        dst[0] = q.x; dst[1] = q.y; dst[2] = q.z; dst[3] = q.w;
                        /* A track may also move its joint (the jump lifts the root). The exporter has
                           always written that as a translation channel; the engine's own playback
                           ignored it, so the same clip jumped in a glTF viewer and stood still here. */
                        const Vec3 tv = bt.second->sampleTranslation(t) * motionScale;
                        if (std::fabs(tv.x) > 1e-6f || std::fabs(tv.y) > 1e-6f || std::fabs(tv.z) > 1e-6f) {
                            std::vector<float>& off = engine->clipOffsetCache[ci];
                            if (off.empty()) off.assign(static_cast<size_t>(frames) * jointCount * 3, 0.0f);
                            float* o = &off[(static_cast<size_t>(f) * jointCount + bt.first) * 3];
                            o[0] = tv.x; o[1] = tv.y; o[2] = tv.z;
                        }
                    }
                }
            }
            engine->clipFrameCount[ci] = frames;
            engine->progress(AF_STAGE_ANIMATION, static_cast<float>(ci + 1) / clips.size(),
                             "sampling the clip library");
        }
        engine->dirty &= ~DIRTY_ANIMATION;
        /* What can be played: every clip of the library, in library order. An import narrows
           this to the animations its file actually carries (see importIntoEngine). */
        engine->animations.clear();
        for (int id = 0; id < AF_CLIP_COUNT; ++id) {
            const int idx = clipIndexForId(id);
            if (idx < 0 || static_cast<size_t>(idx) >= clips.size()) continue;
            af_engine::Animation a;
            a.name = clips[static_cast<size_t>(idx)].name;
            a.duration = clips[static_cast<size_t>(idx)].duration;
            a.looping = clips[static_cast<size_t>(idx)].looping;
            a.clip = id;
            a.cache = idx;
            engine->animations.push_back(a);
        }
        rebuildJointMasks(engine);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%zu clips baked at %.0f Hz (%d bound tracks)",
                      clips.size(), hz, boundTotal);
        engine->log(AF_LOG_INFO, buf);
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_run_all(af_engine* engine) {
    return guard(engine, "run_all", [&]() {
        const uint32_t todo = engine->dirty;
        if (todo & DIRTY_METRICS) {
            const int32_t rc = af_engine_fit_anatomy(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->dirty & DIRTY_GEOMETRY) {
            const int32_t rc = af_engine_build_geometry(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->dirty & DIRTY_UV) {
            const int32_t rc = af_engine_unwrap_uv(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->dirty & DIRTY_TEXTURES) {
            const int32_t rc = af_engine_bake_textures(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->dirty & DIRTY_RIG) {
            const int32_t rc = af_engine_rig(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->dirty & DIRTY_BLENDSHAPES) {
            const int32_t rc = af_engine_bake_blendshapes(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->dirty & DIRTY_ANIMATION) {
            const int32_t rc = af_engine_bake_animation(engine);
            if (rc != AF_OK) return rc;
        }
        if (engine->cancelled()) return static_cast<int32_t>(AF_ERR_CANCELLED);
        engine->stage = AF_STAGE_DONE;
        updateStats(engine);
        engine->progress(AF_STAGE_DONE, 1.0f, "avatar ready");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_dirty_mask(af_engine* engine) {
    if (!engine) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    return static_cast<int32_t>(engine->dirty);
}

/* ==============================================================================================
 * Posing and animation
 * ============================================================================================ */
namespace {

/* Refresh each material submesh's bounds from its actual indexed vertices after CPU skinning.
   Submeshes share the complete vertex buffer, so bounds must follow their index ranges. */
void refreshSubmeshBounds(af_engine* e) {
    if (!e) return;
    const size_t indexCount = e->indices.size();
    const size_t vertexCount = e->verts.size();
    for (af_submesh& sm : e->submeshes) {
        const auto clearBounds = [&sm]() {
            sm.bounds_min[0] = sm.bounds_min[1] = sm.bounds_min[2] = 0.0f;
            sm.bounds_max[0] = sm.bounds_max[1] = sm.bounds_max[2] = 0.0f;
        };
        if (sm.index_offset < 0 || sm.index_count <= 0 ||
            static_cast<size_t>(sm.index_offset) > indexCount ||
            static_cast<size_t>(sm.index_count) > indexCount - static_cast<size_t>(sm.index_offset)) {
            clearBounds();
            continue;
        }

        Vec3 mn(1.0e30f, 1.0e30f, 1.0e30f);
        Vec3 mx(-1.0e30f, -1.0e30f, -1.0e30f);
        bool found = false;
        const size_t begin = static_cast<size_t>(sm.index_offset);
        const size_t end = begin + static_cast<size_t>(sm.index_count);
        for (size_t i = begin; i < end; ++i) {
            const uint32_t vertexIndex = e->indices[i];
            if (vertexIndex >= vertexCount) continue;
            const af_vertex& v = e->verts[vertexIndex];
            const Vec3 position(v.pos[0], v.pos[1], v.pos[2]);
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) continue;
            mn.x = std::min(mn.x, position.x);
            mn.y = std::min(mn.y, position.y);
            mn.z = std::min(mn.z, position.z);
            mx.x = std::max(mx.x, position.x);
            mx.y = std::max(mx.y, position.y);
            mx.z = std::max(mx.z, position.z);
            found = true;
        }
        if (!found) {
            clearBounds();
            continue;
        }
        sm.bounds_min[0] = mn.x; sm.bounds_min[1] = mn.y; sm.bounds_min[2] = mn.z;
        sm.bounds_max[0] = mx.x; sm.bounds_max[1] = mx.y; sm.bounds_max[2] = mx.z;
    }
}

/* Applies the current pose + blendshape weights and refreshes the renderable vertex buffer. */
int32_t applyCurrentPose(af_engine* e) {
    if (e->rig.jointCount() == 0) return static_cast<int32_t>(AF_ERR_NOT_READY);
    const int J = e->rig.jointCount();
    std::vector<Quat> locals(static_cast<size_t>(J));
    for (int j = 0; j < J; ++j) {
        locals[static_cast<size_t>(j)] = Quat(e->poseQuats[static_cast<size_t>(j) * 4 + 0],
                                              e->poseQuats[static_cast<size_t>(j) * 4 + 1],
                                              e->poseQuats[static_cast<size_t>(j) * 4 + 2],
                                              e->poseQuats[static_cast<size_t>(j) * 4 + 3]).normalized();
    }
    std::vector<Vec3> offsets(static_cast<size_t>(J), Vec3(0, 0, 0));
    if (e->poseOffsets.size() == static_cast<size_t>(J) * 3) {
        for (int j = 0; j < J; ++j) {
            offsets[static_cast<size_t>(j)] = Vec3(e->poseOffsets[static_cast<size_t>(j) * 3 + 0],
                                                   e->poseOffsets[static_cast<size_t>(j) * 3 + 1],
                                                   e->poseOffsets[static_cast<size_t>(j) * 3 + 2]);
        }
    }
    const std::vector<Mat4> world = e->rig.computeWorld(locals, offsets);
    if (e->jointMatrices.size() != static_cast<size_t>(J) * 16) e->jointMatrices.assign(static_cast<size_t>(J) * 16, 0.0f);
    for (int j = 0; j < J; ++j) {
        std::memcpy(&e->jointMatrices[static_cast<size_t>(j) * 16], world[static_cast<size_t>(j)].m,
                    16 * sizeof(float));
    }
    if (e->restMesh.vertexCount() == 0) {
        /*
         * A rig restored from a file has no Mesh behind it, only the vertex buffers. Blend those
         * directly: positions and normals from the bind-pose copy, with the four joints and weights
         * each vertex carries. This is the same arithmetic the renderer's vertex shader does; it
         * exists so that the CPU call is a real deformation on an imported avatar too and not a
         * silent no-op.
         */
        const std::vector<Mat4>& ib = e->rig.inverseBind();
        std::vector<Mat4> skin(static_cast<size_t>(J));
        for (int j = 0; j < J; ++j) skin[static_cast<size_t>(j)] = world[static_cast<size_t>(j)] * ib[static_cast<size_t>(j)];
        const size_t n = std::min(e->verts.size(), e->vertsRest.size());
        for (size_t i = 0; i < n; ++i) {
            const af_vertex& r = e->vertsRest[i];
            const Vec3 p(r.pos[0], r.pos[1], r.pos[2]);
            const Vec3 nrm(r.normal[0], r.normal[1], r.normal[2]);
            Vec3 accP(0, 0, 0), accN(0, 0, 0);
            float total = 0.0f;
            for (int k = 0; k < 4; ++k) {
                const float w = r.weights[k];
                if (w <= 0.0f || r.joints[k] >= J) continue;
                const Mat4& m = skin[r.joints[k]];
                accP += m.transformPoint(p) * w;
                accN += m.transformDirection(nrm) * w;
                total += w;
            }
            af_vertex& v = e->verts[i];
            if (total > 1e-6f) {
                const Vec3 q = accP / total;
                const Vec3 nn = accN.normalizedOr(nrm);
                v.pos[0] = q.x; v.pos[1] = q.y; v.pos[2] = q.z;
                v.normal[0] = nn.x; v.normal[1] = nn.y; v.normal[2] = nn.z;
            } else {
                v = r;
            }
        }
        refreshSubmeshBounds(e);
        updateStats(e);
        return static_cast<int32_t>(AF_OK);
    }
    e->deformed.assign(e->restMesh.vertexCount(), Vec3(0, 0, 0));
    /*
     * Evaluate from the immutable BIND POSE, never from the currently displayed geometry: `mesh`
     * holds the last posed result, so using it here would compound the previous pose. AFHKIT01's
     * non-native morphs are added to bind positions before LBS, as required by the glTF deformation
     * order used by the bundle's exported sparse targets. Generated rigs retain their established
     * Rig::deform path.
     */
    if (e->humanKitLoaded) {
        if (e->kitMorphTargets.size() != e->kitMorphWeights.size()) return static_cast<int32_t>(AF_ERR_INTERNAL);
        Mesh morphedRest;
        morphedRest.positions = e->restMesh.positions;
        for (size_t targetIndex = 0; targetIndex < e->kitMorphTargets.size(); ++targetIndex) {
            const float weight = e->kitMorphWeights[targetIndex];
            if (!std::isfinite(weight) || std::fabs(weight) < 1e-8f) continue;
            for (const KitMorphDelta& delta : e->kitMorphTargets[targetIndex].deltas) {
                if (delta.vertex >= morphedRest.positions.size() || !delta.delta.isFinite()) return static_cast<int32_t>(AF_ERR_INTERNAL);
                morphedRest.positions[delta.vertex] += delta.delta * weight;
            }
        }
        e->rig.skin(morphedRest, world, &e->deformed);
    } else {
        e->rig.deform(e->restMesh, world, e->blendWeights, &e->deformed);
    }
    for (size_t i = 0; i < e->deformed.size(); ++i) {
        e->mesh.positions[i] = e->deformed[i];
        if (i < e->verts.size()) {
            e->verts[i].pos[0] = e->deformed[i].x;
            e->verts[i].pos[1] = e->deformed[i].y;
            e->verts[i].pos[2] = e->deformed[i].z;
        }
    }
    /* Refresh shading vectors from the deformed surface. AFHKIT01 render records duplicate base
       vertices at UV seams, so accumulate by the preserved base_vid domain before normalising. */
    if (e->humanKitLoaded) {
        if (e->kitBaseVertexForRender.size() != e->mesh.vertexCount() || e->kitBaseVertexCount == 0) {
            return static_cast<int32_t>(AF_ERR_INTERNAL);
        }
        std::vector<Vec3> accumulated(e->kitBaseVertexCount, Vec3(0, 0, 0));
        for (size_t t = 0; t + 2 < e->mesh.indices.size(); t += 3) {
            const uint32_t i0 = e->mesh.indices[t], i1 = e->mesh.indices[t + 1], i2 = e->mesh.indices[t + 2];
            if (i0 >= e->mesh.vertexCount() || i1 >= e->mesh.vertexCount() || i2 >= e->mesh.vertexCount()) {
                return static_cast<int32_t>(AF_ERR_INTERNAL);
            }
            const Vec3 fn = (e->mesh.positions[i1] - e->mesh.positions[i0]).cross(
                            e->mesh.positions[i2] - e->mesh.positions[i0]);
            if (!fn.isFinite() || fn.lengthSq() < 1e-24f) continue;
            const uint32_t b0 = e->kitBaseVertexForRender[i0];
            const uint32_t b1 = e->kitBaseVertexForRender[i1];
            const uint32_t b2 = e->kitBaseVertexForRender[i2];
            if (b0 >= accumulated.size() || b1 >= accumulated.size() || b2 >= accumulated.size()) {
                return static_cast<int32_t>(AF_ERR_INTERNAL);
            }
            accumulated[b0] += fn;
            accumulated[b1] += fn;
            accumulated[b2] += fn;
        }
        for (size_t i = 0; i < e->mesh.vertexCount(); ++i) {
            const uint32_t base = e->kitBaseVertexForRender[i];
            if (base >= accumulated.size()) return static_cast<int32_t>(AF_ERR_INTERNAL);
            e->mesh.normals[i] = accumulated[base].normalizedOr(e->restMesh.normals[i]);
        }
        e->mesh.computeTangents();
        for (size_t i = 0; i < e->mesh.normals.size() && i < e->verts.size(); ++i) {
            const Vec3 n = e->mesh.normals[i];
            const Vec4 t = e->mesh.tangents[i];
            e->verts[i].normal[0] = n.x; e->verts[i].normal[1] = n.y; e->verts[i].normal[2] = n.z;
            e->verts[i].tangent[0] = t.x; e->verts[i].tangent[1] = t.y;
            e->verts[i].tangent[2] = t.z; e->verts[i].tangent[3] = t.w;
        }
    } else {
        const std::vector<Vec3> posedNormals = e->mesh.areaWeightedNormals();
        if (posedNormals.size() == e->mesh.vertexCount()) e->mesh.normals = posedNormals;
        for (size_t i = 0; i < e->mesh.normals.size() && i < e->verts.size(); ++i) {
            e->verts[i].normal[0] = e->mesh.normals[i].x;
            e->verts[i].normal[1] = e->mesh.normals[i].y;
            e->verts[i].normal[2] = e->mesh.normals[i].z;
        }
    }
    refreshSubmeshBounds(e);
    updateStats(e);
    return static_cast<int32_t>(AF_OK);
}

int32_t sampleCacheInto(const af_engine* e, int idx, float duration, bool looping, float t, float* quats,
                        int32_t jointCount, float* offsets);

int32_t sampleClipInto(const af_engine* e, int32_t clip, float t, float* quats, int32_t jointCount,
                       float* offsets = nullptr) {
    if (jointCount != e->rig.jointCount()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (offsets) std::memset(offsets, 0, static_cast<size_t>(jointCount) * 3 * sizeof(float));
    /*
     * AF_CLIP_REST is the bind pose, and the bind pose is the rig's own rest pose - there are no
     * keys to interpolate, which is exactly why the clip library deliberately has no "rest" entry
     * (the harness asserts that library size == AF_CLIP_COUNT - 1). Applying it therefore means
     * writing identity rotations, not failing.
     */
    if (clip == AF_CLIP_REST) {
        for (int j = 0; j < jointCount; ++j) {
            quats[static_cast<size_t>(j) * 4 + 0] = 0.0f;
            quats[static_cast<size_t>(j) * 4 + 1] = 0.0f;
            quats[static_cast<size_t>(j) * 4 + 2] = 0.0f;
            quats[static_cast<size_t>(j) * 4 + 3] = 1.0f;
        }
        return static_cast<int32_t>(AF_OK);
    }
    const int idx = clipIndexForId(clip);
    const std::vector<Clip>& clips = builtinClips();
    if (idx < 0 || static_cast<size_t>(idx) >= clips.size()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    return sampleCacheInto(e, idx, clips[static_cast<size_t>(idx)].duration, clips[static_cast<size_t>(idx)].looping,
                           t, quats, jointCount, offsets);
}

/* One stored clip (built in or retargeted from a file) at one time: a rotation and an offset per
   joint, interpolated between the two stored poses either side of `t`. */
int32_t sampleCacheInto(const af_engine* e, int idx, float duration, bool looping, float t, float* quats,
                        int32_t jointCount, float* offsets) {
    if (jointCount != e->rig.jointCount()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (idx < 0 || static_cast<size_t>(idx) >= e->clipCache.size() ||
        static_cast<size_t>(idx) >= e->clipFrameCount.size()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const std::vector<float>& cache = e->clipCache[static_cast<size_t>(idx)];
    const int frames = e->clipFrameCount[static_cast<size_t>(idx)];
    if (frames < 2 || !(duration > 0.0f) ||
        cache.size() != static_cast<size_t>(frames) * static_cast<size_t>(jointCount) * 4) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    float phase = t;
    if (looping) {
        phase = std::fmod(t, duration);
        if (phase < 0.0f) phase += duration;
    } else {
        phase = std::max(0.0f, std::min(duration, t));
    }
    const float fpos = phase / duration * static_cast<float>(frames - 1);
    const int f0 = std::max(0, std::min(frames - 1, static_cast<int>(fpos)));
    const int f1 = std::min(frames - 1, f0 + 1);
    const float frac = fpos - static_cast<float>(f0);
    for (int j = 0; j < jointCount; ++j) {
        const float* a = &cache[(static_cast<size_t>(f0) * jointCount + j) * 4];
        const float* b = &cache[(static_cast<size_t>(f1) * jointCount + j) * 4];
        Quat qa(a[0], a[1], a[2], a[3]);
        Quat qb(b[0], b[1], b[2], b[3]);
        /* Shortest-path: without this fix a quaternion pair on opposite hemispheres spins the
           joint the long way round mid-interpolation. */
        if (qa.dot(qb) < 0.0f) qb = qb * -1.0f;
        const Quat q = Quat(qa.x + (qb.x - qa.x) * frac, qa.y + (qb.y - qa.y) * frac,
                            qa.z + (qb.z - qa.z) * frac, qa.w + (qb.w - qa.w) * frac).normalized();
        quats[static_cast<size_t>(j) * 4 + 0] = q.x;
        quats[static_cast<size_t>(j) * 4 + 1] = q.y;
        quats[static_cast<size_t>(j) * 4 + 2] = q.z;
        quats[static_cast<size_t>(j) * 4 + 3] = q.w;
    }
    if (offsets && static_cast<size_t>(idx) < e->clipOffsetCache.size()) {
        const std::vector<float>& off = e->clipOffsetCache[static_cast<size_t>(idx)];
        if (off.size() == static_cast<size_t>(frames) * static_cast<size_t>(jointCount) * 3) {
            for (int j = 0; j < jointCount; ++j) {
                const float* a = &off[(static_cast<size_t>(f0) * jointCount + j) * 3];
                const float* b = &off[(static_cast<size_t>(f1) * jointCount + j) * 3];
                for (int k = 0; k < 3; ++k) offsets[static_cast<size_t>(j) * 3 + k] = a[k] + (b[k] - a[k]) * frac;
            }
        }
    }
    return static_cast<int32_t>(AF_OK);
}

/* An animation of the model (index as in af_engine_animation_name) at one time; -1 is the rest
   pose. The caller owns looping and seeking: here the time only has to be inside the clip. */
int32_t sampleAnimationInto(const af_engine* e, int32_t animation, float t, float* quats, int32_t jointCount,
                            float* offsets) {
    if (animation < 0) return sampleClipInto(e, AF_CLIP_REST, 0.0f, quats, jointCount, offsets);
    if (static_cast<size_t>(animation) >= e->animations.size()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const af_engine::Animation& a = e->animations[static_cast<size_t>(animation)];
    t = std::max(0.0f, std::min(a.duration, std::isfinite(t) ? t : 0.0f));
    /* The sampler wraps looping clips, which would turn t == duration into t == 0. Keep the last
       frame addressable: a seek to the end must show the end. */
    if (a.looping && t >= a.duration) t = a.duration * (1.0f - 1e-6f);
    if (offsets) std::memset(offsets, 0, static_cast<size_t>(jointCount) * 3 * sizeof(float));
    return sampleCacheInto(e, a.cache, a.duration, a.looping, t, quats, jointCount, offsets);
}

} // namespace

/* ==============================================================================================
 * Playback data for a renderer that skins on the GPU
 * ============================================================================================ */
int32_t af_engine_skin_joint_count(const af_engine* engine) {
    return engine ? engine->rig.jointCount() : 0;
}

int32_t af_engine_animation_count(const af_engine* engine) {
    if (!engine || engine->rig.jointCount() == 0 || engine->clipCache.empty()) return 0;
    return static_cast<int32_t>(engine->animations.size());
}

int32_t af_engine_animation_name(const af_engine* engine, int32_t animation, char* out_name, int32_t max_bytes) {
    if (!engine || animation < 0 || animation >= af_engine_animation_count(engine)) return 0;
    const std::string& name = engine->animations[static_cast<size_t>(animation)].name;
    const int len = static_cast<int>(name.size());
    if (!out_name) return len;
    if (max_bytes <= len) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    std::memcpy(out_name, name.c_str(), static_cast<size_t>(len) + 1);
    return len;
}

float af_engine_animation_duration(const af_engine* engine, int32_t animation) {
    if (!engine || animation < 0 || animation >= af_engine_animation_count(engine)) return 0.0f;
    return engine->animations[static_cast<size_t>(animation)].duration;
}

int32_t af_engine_evaluate_animation(const af_engine* engine, int32_t animation, float time_seconds,
                                     float* out_skin_matrices4x4, int32_t max_joints) {
    if (!engine || !out_skin_matrices4x4) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const int J = engine->rig.jointCount();
    if (J == 0) return 0;
    if (max_joints < J) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (engine->rig.inverseBind().size() != static_cast<size_t>(J)) return static_cast<int32_t>(AF_ERR_NOT_READY);
    try {
        /* Per-thread scratch, so that a call made every frame does not allocate. */
        thread_local std::vector<float> quats, offsets;
        thread_local std::vector<Quat> locals;
        thread_local std::vector<Vec3> translations;
        quats.assign(static_cast<size_t>(J) * 4, 0.0f);
        offsets.assign(static_cast<size_t>(J) * 3, 0.0f);
        if (animation >= af_engine_animation_count(engine)) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        const int32_t rc = sampleAnimationInto(engine, animation, time_seconds, quats.data(), J, offsets.data());
        if (rc != AF_OK) return rc;
        locals.resize(static_cast<size_t>(J));
        translations.resize(static_cast<size_t>(J));
        for (int j = 0; j < J; ++j) {
            locals[static_cast<size_t>(j)] = Quat(quats[static_cast<size_t>(j) * 4 + 0], quats[static_cast<size_t>(j) * 4 + 1],
                                                  quats[static_cast<size_t>(j) * 4 + 2], quats[static_cast<size_t>(j) * 4 + 3]).normalized();
            translations[static_cast<size_t>(j)] = Vec3(offsets[static_cast<size_t>(j) * 3 + 0], offsets[static_cast<size_t>(j) * 3 + 1],
                                                        offsets[static_cast<size_t>(j) * 3 + 2]);
        }
        const std::vector<Mat4> world = engine->rig.computeWorld(locals, translations);
        const std::vector<Mat4>& ib = engine->rig.inverseBind();
        for (int j = 0; j < J; ++j) {
            const Mat4 skin = world[static_cast<size_t>(j)] * ib[static_cast<size_t>(j)];
            std::memcpy(out_skin_matrices4x4 + static_cast<size_t>(j) * 16, skin.m, 16 * sizeof(float));
        }
        return J;
    } catch (const std::bad_alloc&) {
        return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    } catch (...) {
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    }
}

int32_t af_engine_animation_info(const af_engine* engine, int32_t animation, af_animation_info* out) {
    if (!engine || !out || animation < 0 || animation >= af_engine_animation_count(engine)) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const af_engine::Animation& a = engine->animations[static_cast<size_t>(animation)];
    std::memset(out, 0, sizeof(*out));
    std::snprintf(out->name, sizeof(out->name), "%s", a.name.c_str());
    out->duration = a.duration;
    out->looping = a.looping ? 1 : 0;
    out->source = a.source;
    out->travels = a.travels ? 1 : 0;
    if (a.cache >= 0 && static_cast<size_t>(a.cache) < engine->clipFrameCount.size()) {
        out->frames = engine->clipFrameCount[static_cast<size_t>(a.cache)];
        out->moves_root = (static_cast<size_t>(a.cache) < engine->clipOffsetCache.size() &&
                           !engine->clipOffsetCache[static_cast<size_t>(a.cache)].empty()) ? 1 : 0;
    }
    return static_cast<int32_t>(AF_OK);
}

float af_engine_joint_mask_weight(const af_engine* engine, int32_t mask, int32_t joint) {
    if (!engine || mask < 0 || mask >= AF_MASK_COUNT || joint < 0 ||
        static_cast<size_t>(joint) >= engine->jointMasks.size()) return 0.0f;
    return (engine->jointMasks[static_cast<size_t>(joint)] & (1u << mask)) ? 1.0f : 0.0f;
}

int32_t af_engine_evaluate_layers(const af_engine* engine, const af_animation_layer* layers, int32_t layer_count,
                                  float* out_skin_matrices4x4, int32_t max_joints) {
    if (!engine || !out_skin_matrices4x4 || layer_count < 0 || (layer_count > 0 && !layers)) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const int J = engine->rig.jointCount();
    if (J == 0) return 0;
    if (max_joints < J) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (engine->rig.inverseBind().size() != static_cast<size_t>(J)) return static_cast<int32_t>(AF_ERR_NOT_READY);
    try {
        /* Per-thread scratch, so that a call made every frame does not allocate. */
        thread_local std::vector<float> quats, offsets, layerQuats, layerOffsets;
        thread_local std::vector<Quat> locals;
        thread_local std::vector<Vec3> translations;
        const size_t n = static_cast<size_t>(J);
        /* The pose starts as the rest pose; every layer is then blended over what is there. */
        quats.assign(n * 4, 0.0f);
        for (size_t j = 0; j < n; ++j) quats[j * 4 + 3] = 1.0f;
        offsets.assign(n * 3, 0.0f);
        layerQuats.resize(n * 4);
        layerOffsets.resize(n * 3);
        const bool masksReady = engine->jointMasks.size() == n;
        for (int32_t li = 0; li < layer_count; ++li) {
            const af_animation_layer& layer = layers[li];
            const float weight = std::isfinite(layer.weight) ? std::max(0.0f, std::min(1.0f, layer.weight)) : 0.0f;
            if (weight <= 0.0f) continue;
            if (layer.animation >= af_engine_animation_count(engine)) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
            const int32_t mask = (layer.mask >= 0 && layer.mask < AF_MASK_COUNT) ? layer.mask : AF_MASK_FULL_BODY;
            const int32_t rc = sampleAnimationInto(engine, layer.animation, layer.time_seconds, layerQuats.data(), J, layerOffsets.data());
            if (rc != AF_OK) return rc;
            for (size_t j = 0; j < n; ++j) {
                if (mask != AF_MASK_FULL_BODY && !(masksReady && (engine->jointMasks[j] & (1u << mask)))) continue;
                float* q = &quats[j * 4];
                const float* lq = &layerQuats[j * 4];
                /* Shortest way round, then a normalised blend: for the small angles between two
                   poses of one joint this is indistinguishable from a slerp and has no branches. */
                const float sign = (q[0] * lq[0] + q[1] * lq[1] + q[2] * lq[2] + q[3] * lq[3]) < 0.0f ? -1.0f : 1.0f;
                float b[4];
                float len2 = 0.0f;
                for (int k = 0; k < 4; ++k) { b[k] = q[k] + (lq[k] * sign - q[k]) * weight; len2 += b[k] * b[k]; }
                if (len2 > 1e-12f) {
                    const float inv = 1.0f / std::sqrt(len2);
                    for (int k = 0; k < 4; ++k) q[k] = b[k] * inv;
                } else {
                    for (int k = 0; k < 4; ++k) q[k] = lq[k];
                }
                float* o = &offsets[j * 3];
                const float* lo = &layerOffsets[j * 3];
                for (int k = 0; k < 3; ++k) o[k] += (lo[k] - o[k]) * weight;
            }
        }
        locals.resize(n);
        translations.resize(n);
        for (size_t j = 0; j < n; ++j) {
            locals[j] = Quat(quats[j * 4 + 0], quats[j * 4 + 1], quats[j * 4 + 2], quats[j * 4 + 3]).normalized();
            translations[j] = Vec3(offsets[j * 3 + 0], offsets[j * 3 + 1], offsets[j * 3 + 2]);
        }
        const std::vector<Mat4> world = engine->rig.computeWorld(locals, translations);
        const std::vector<Mat4>& ib = engine->rig.inverseBind();
        for (size_t j = 0; j < n; ++j) {
            const Mat4 skin = world[j] * ib[j];
            std::memcpy(out_skin_matrices4x4 + j * 16, skin.m, 16 * sizeof(float));
        }
        return J;
    } catch (const std::bad_alloc&) {
        return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    } catch (...) {
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    }
}

int32_t af_engine_evaluate_pose(const af_engine* engine,
                                const af_animation_layer* layers, int32_t layer_count,
                                const float* joint_euler_deg, int32_t euler_joint_count,
                                const float* hips_offset_xyz,
                                const float* ik_chains20,
                                float* out_skin_matrices4x4, int32_t max_joints) {
    if (!engine || !out_skin_matrices4x4 || layer_count < 0 || (layer_count > 0 && !layers)) {
        return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    }
    if (euler_joint_count < 0 || (euler_joint_count > 0 && !joint_euler_deg)) {
        return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    }
    const int J = engine->rig.jointCount();
    if (J == 0) return 0;
    if (max_joints < J) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (engine->rig.inverseBind().size() != static_cast<size_t>(J)) {
        return static_cast<int32_t>(AF_ERR_NOT_READY);
    }

    try {
        thread_local std::vector<float> quats, offsets, layerQuats, layerOffsets;
        thread_local std::vector<Quat> locals, worldRots;
        thread_local std::vector<Vec3> translations;

        const size_t n = static_cast<size_t>(J);
        const std::vector<Joint>& joints = engine->rig.joints();
        quats.resize(n * 4);
        for (size_t j = 0; j < n; ++j) {
            const Quat& rr = joints[j].restRotation;
            quats[j * 4 + 0] = rr.x;
            quats[j * 4 + 1] = rr.y;
            quats[j * 4 + 2] = rr.z;
            quats[j * 4 + 3] = rr.w;
        }
        offsets.assign(n * 3, 0.0f);

        if (layer_count > 0) {
            layerQuats.resize(n * 4);
            layerOffsets.resize(n * 3);
            const bool masksReady = engine->jointMasks.size() == n;
            for (int32_t li = 0; li < layer_count; ++li) {
                const af_animation_layer& layer = layers[li];
                const float weight = std::isfinite(layer.weight) ? std::max(0.0f, std::min(1.0f, layer.weight)) : 0.0f;
                if (weight <= 0.0f) continue;
                if (layer.animation >= af_engine_animation_count(engine)) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
                const int32_t mask = (layer.mask >= 0 && layer.mask < AF_MASK_COUNT) ? layer.mask : AF_MASK_FULL_BODY;
                const int32_t rc = sampleAnimationInto(engine, layer.animation, layer.time_seconds, layerQuats.data(), J, layerOffsets.data());
                if (rc != AF_OK) return rc;
                for (size_t j = 0; j < n; ++j) {
                    if (mask != AF_MASK_FULL_BODY && !(masksReady && (engine->jointMasks[j] & (1u << mask)))) continue;
                    float* q = &quats[j * 4];
                    const float* lq = &layerQuats[j * 4];
                    const float sgn = (q[0] * lq[0] + q[1] * lq[1] + q[2] * lq[2] + q[3] * lq[3]) < 0.0f ? -1.0f : 1.0f;
                    float b[4];
                    float len2 = 0.0f;
                    for (int k = 0; k < 4; ++k) { b[k] = q[k] + (lq[k] * sgn - q[k]) * weight; len2 += b[k] * b[k]; }
                    if (len2 > 1e-12f) {
                        const float inv = 1.0f / std::sqrt(len2);
                        for (int k = 0; k < 4; ++k) q[k] = b[k] * inv;
                    } else {
                        for (int k = 0; k < 4; ++k) q[k] = lq[k];
                    }
                    float* o = &offsets[j * 3];
                    const float* lo = &layerOffsets[j * 3];
                    for (int k = 0; k < 3; ++k) o[k] += (lo[k] - o[k]) * weight;
                }
            }
        }

        locals.resize(n);
        translations.resize(n);
        for (size_t j = 0; j < n; ++j) {
            locals[j] = Quat(quats[j * 4 + 0], quats[j * 4 + 1], quats[j * 4 + 2], quats[j * 4 + 3]).normalized();
            translations[j] = Vec3(offsets[j * 3 + 0], offsets[j * 3 + 1], offsets[j * 3 + 2]);
        }

        /* 1. Per-joint FK Euler overrides (degrees -> local post-rotation) */
        const int fkCount = std::min(J, euler_joint_count);
        for (int j = 0; j < fkCount; ++j) {
            const float rx = joint_euler_deg[j * 3 + 0];
            const float ry = joint_euler_deg[j * 3 + 1];
            const float rz = joint_euler_deg[j * 3 + 2];
            if (!std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(rz)) continue;
            if (std::fabs(rx) < 1e-4f && std::fabs(ry) < 1e-4f && std::fabs(rz) < 1e-4f) continue;
            const Quat dq = Quat::fromEulerXYZ(Vec3(radians(rx), radians(ry), radians(rz)));
            locals[static_cast<size_t>(j)] = (locals[static_cast<size_t>(j)] * dq).normalized();
        }

        /* Share 45% of wrist Y-axis pronation/supination onto forearm_twist to avoid candy-wrapper collapse. */
        if (fkCount > 0) {
            const char* sides[2] = {"_L", "_R"};
            for (int s = 0; s < 2; ++s) {
                const int handIdx = engine->rig.jointIndex((std::string("hand") + sides[s]).c_str());
                const int twistIdx = engine->rig.jointIndex((std::string("forearm_twist") + sides[s]).c_str());
                if (handIdx >= 0 && handIdx < fkCount && twistIdx >= 0) {
                    const float ry = joint_euler_deg[handIdx * 3 + 1];
                    if (std::isfinite(ry) && std::fabs(ry) > 1e-3f) {
                        const Quat twistQ = Quat::fromAxisAngle(Vec3(0, 1, 0), radians(ry * 0.45f));
                        locals[static_cast<size_t>(twistIdx)] = (locals[static_cast<size_t>(twistIdx)] * twistQ).normalized();
                    }
                }
            }
        }

        /* 2. Optional pelvis/hips translation offset (crouch, jump, shift weight) */
        if (hips_offset_xyz) {
            int hipsIdx = engine->rig.jointIndex("hips");
            if (hipsIdx < 0) hipsIdx = 0;
            const float hx = std::isfinite(hips_offset_xyz[0]) ? clampf(hips_offset_xyz[0], -1.5f, 1.5f) : 0.0f;
            const float hy = std::isfinite(hips_offset_xyz[1]) ? clampf(hips_offset_xyz[1], -1.2f, 1.5f) : 0.0f;
            const float hz = std::isfinite(hips_offset_xyz[2]) ? clampf(hips_offset_xyz[2], -1.5f, 1.5f) : 0.0f;
            translations[static_cast<size_t>(hipsIdx)] += Vec3(hx, hy, hz);
        }

        std::vector<Mat4> world = engine->rig.computeWorld(locals, translations);

        /* 3. Analytic 2-bone limb IK (Law of Cosines + anatomical elbow/knee pole + swivel) */
        if (ik_chains20) {
            struct ChainSpec {
                const char* rootName;
                const char* midName;
                const char* endName;
                Vec3 defaultPole;
            };
            static const ChainSpec kSpecs[4] = {
                {"upperarm_01_L", "forearm_01_L", "hand_L", Vec3( 0.40f, -0.20f,  0.90f)},
                {"upperarm_01_R", "forearm_01_R", "hand_R", Vec3(-0.40f, -0.20f,  0.90f)},
                {"thigh_L",       "shin_L",       "foot_L", Vec3( 0.05f,  0.10f, -0.99f)},
                {"thigh_R",       "shin_R",       "foot_R", Vec3(-0.05f,  0.10f, -0.99f)},
            };

            auto refreshWorldRots = [&]() {
                worldRots.resize(n);
                for (size_t j = 0; j < n; ++j) {
                    const int p = joints[j].parent;
                    worldRots[j] = (p >= 0) ? (worldRots[static_cast<size_t>(p)] * locals[j]).normalized() : locals[j];
                }
            };

            auto matPos = [](const Mat4& m) -> Vec3 { return Vec3(m.m[12], m.m[13], m.m[14]); };

            for (int ci = 0; ci < 4; ++ci) {
                const float* cp = &ik_chains20[ci * 5];
                const float w = std::isfinite(cp[0]) ? clampf(cp[0], 0.0f, 1.0f) : 0.0f;
                if (w <= 0.0005f) continue;

                const int rootIdx = engine->rig.jointIndex(kSpecs[ci].rootName);
                const int midIdx  = engine->rig.jointIndex(kSpecs[ci].midName);
                const int endIdx  = engine->rig.jointIndex(kSpecs[ci].endName);
                if (rootIdx < 0 || midIdx < 0 || endIdx < 0) continue;

                const float dx = std::isfinite(cp[1]) ? clampf(cp[1], -1.5f, 1.5f) : 0.0f;
                const float dy = std::isfinite(cp[2]) ? clampf(cp[2], -1.5f, 1.5f) : 0.0f;
                const float dz = std::isfinite(cp[3]) ? clampf(cp[3], -1.5f, 1.5f) : 0.0f;
                const float swivelRad = std::isfinite(cp[4]) ? radians(cp[4]) : 0.0f;

                const Vec3 A = matPos(world[static_cast<size_t>(rootIdx)]);
                const Vec3 B = matPos(world[static_cast<size_t>(midIdx)]);
                const Vec3 C = matPos(world[static_cast<size_t>(endIdx)]);
                const float L1 = (B - A).length();
                const float L2 = (C - B).length();
                if (L1 < 1e-4f || L2 < 1e-4f) continue;

                const Vec3 target = C + Vec3(dx, dy, dz) * w;
                const Vec3 AT = target - A;
                const float rawDist = AT.length();
                const float minReach = std::fabs(L1 - L2) + 1e-4f;
                const float maxReach = (L1 + L2) * 0.9992f;
                const float d = clampf(rawDist, minReach, maxReach);
                const Vec3 dirAT = (rawDist > 1e-5f) ? (AT / rawDist) : (C - A).normalizedOr(Vec3(0, -1, 0));

                Vec3 pole = kSpecs[ci].defaultPole.normalized();
                Vec3 bendNormal = pole - dirAT * pole.dot(dirAT);
                if (bendNormal.lengthSq() < 1e-6f) {
                    bendNormal = Vec3(0, 0, 1) - dirAT * dirAT.z;
                    if (bendNormal.lengthSq() < 1e-6f) bendNormal = Vec3(1, 0, 0) - dirAT * dirAT.x;
                }
                bendNormal = bendNormal.normalizedOr(Vec3(0, 0, 1));
                if (std::fabs(swivelRad) > 1e-5f) {
                    bendNormal = Quat::fromAxisAngle(dirAT, swivelRad).rotate(bendNormal).normalizedOr(bendNormal);
                }

                const float cosAlpha = clampf((L1 * L1 + d * d - L2 * L2) / (2.0f * L1 * d), -1.0f, 1.0f);
                const float sinAlpha = std::sqrt(std::max(0.0f, 1.0f - cosAlpha * cosAlpha));
                const Vec3 BNew = A + dirAT * (L1 * cosAlpha) + bendNormal * (L1 * sinAlpha);
                const Vec3 CNew = A + dirAT * d;

                refreshWorldRots();
                const Quat qSwingRoot = Quat::fromTo((B - A).normalized(), (BNew - A).normalized());
                const int rootParent = joints[static_cast<size_t>(rootIdx)].parent;
                const Quat rRootParent = (rootParent >= 0) ? worldRots[static_cast<size_t>(rootParent)] : Quat::identity();
                const Quat rRootNewWorld = (qSwingRoot * worldRots[static_cast<size_t>(rootIdx)]).normalized();
                const Quat rootSolvedLocal = (rRootParent.conjugate() * rRootNewWorld).normalized();
                locals[static_cast<size_t>(rootIdx)] = Quat::slerp(locals[static_cast<size_t>(rootIdx)], rootSolvedLocal, w);

                world = engine->rig.computeWorld(locals, translations);
                refreshWorldRots();

                const Vec3 BAfter = matPos(world[static_cast<size_t>(midIdx)]);
                const Vec3 CAfter = matPos(world[static_cast<size_t>(endIdx)]);
                const Quat qSwingMid = Quat::fromTo((CAfter - BAfter).normalized(), (CNew - BAfter).normalized());
                const int midParent = joints[static_cast<size_t>(midIdx)].parent;
                const Quat rMidParent = (midParent >= 0) ? worldRots[static_cast<size_t>(midParent)] : Quat::identity();
                const Quat rMidNewWorld = (qSwingMid * worldRots[static_cast<size_t>(midIdx)]).normalized();
                const Quat midSolvedLocal = (rMidParent.conjugate() * rMidNewWorld).normalized();
                locals[static_cast<size_t>(midIdx)] = Quat::slerp(locals[static_cast<size_t>(midIdx)], midSolvedLocal, w);

                world = engine->rig.computeWorld(locals, translations);
            }
        }

        const std::vector<Mat4>& ib = engine->rig.inverseBind();
        for (size_t j = 0; j < n; ++j) {
            const Mat4 skin = world[j] * ib[j];
            std::memcpy(out_skin_matrices4x4 + j * 16, skin.m, 16 * sizeof(float));
        }
        return J;
    } catch (const std::bad_alloc&) {
        return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    } catch (...) {
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    }
}

/* ==============================================================================================
 * Motion from another skeleton
 * ============================================================================================ */
int32_t af_engine_import_motions_from_memory(af_engine* engine, const uint8_t* bytes, size_t size,
                                             af_motion_import_report* out_report) {
    af_motion_import_report scratch;
    af_motion_import_report& report = out_report ? *out_report : scratch;
    std::memset(&report, 0, sizeof(report));
    auto say = [&](const std::string& text) { std::snprintf(report.message, sizeof(report.message), "%s", text.c_str()); };
    if (!engine || !bytes || size == 0) {
        say("No file data.");
        return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    }
    return guard(engine, "import_motions", [&]() {
        if (engine->rig.jointCount() == 0 || engine->clipCache.empty()) {
            say("This model has no skeleton the engine can move, so it cannot take motions from a file.");
            return static_cast<int32_t>(AF_ERR_NOT_READY);
        }
        GlbAsset asset;
        std::string error;
        const int rc = importGlbSkeleton(bytes, size, &asset, &error);
        if (rc != AF_OK) {
            say("The file could not be read: " + error);
            engine->lastError = "import_motions: " + error;
            return static_cast<int32_t>(rc);
        }
        std::vector<RetargetedClip> clips;
        RetargetReport rr;
        const bool ok = retargetAnimations(asset, engine->rig, 30.0f, &clips, &rr);
        report.source_joints = rr.sourceJoints;
        report.recognised_joints = rr.recognisedJoints;
        report.mapped_joints = rr.mappedJoints;
        report.animations_in_file = rr.animationsInFile;
        report.compatible = rr.compatible ? 1 : 0;
        if (!ok) {
            say(rr.message);
            engine->log(AF_LOG_WARN, "import_motions: " + rr.message);
            return static_cast<int32_t>(AF_ERR_UNSUPPORTED);
        }
        const size_t J = static_cast<size_t>(engine->rig.jointCount());
        int added = 0;
        for (RetargetedClip& clip : clips) {
            if (clip.frames < 2 || clip.quats.size() != static_cast<size_t>(clip.frames) * J * 4) continue;
            if (engine->animations.size() >= 512) break;
            /* A name the user can tell apart: the file's own, tidied, and numbered when taken. */
            std::string name;
            for (char c : clip.name) {
                if (static_cast<unsigned char>(c) < 0x20 || c == '|') continue;
                name.push_back(c);
            }
            while (!name.empty() && name.back() == ' ') name.pop_back();
            while (!name.empty() && name.front() == ' ') name.erase(name.begin());
            if (name.empty()) name = "motion " + std::to_string(added + 1);
            if (name.size() > 48) name.resize(48);
            auto taken = [&](const std::string& candidate) {
                for (const af_engine::Animation& a : engine->animations) if (a.name == candidate) return true;
                return false;
            };
            if (taken(name)) {
                int k = 2;
                while (taken(name + " " + std::to_string(k)) && k < 1000) ++k;
                name += " " + std::to_string(k);
            }
            af_engine::Animation a;
            a.name = name;
            a.duration = clip.duration;
            a.looping = clip.looping;
            a.clip = -1;
            a.source = 1;
            a.travels = clip.travels;
            a.cache = static_cast<int32_t>(engine->clipCache.size());
            engine->clipCache.push_back(std::move(clip.quats));
            engine->clipOffsetCache.resize(engine->clipCache.size());
            engine->clipOffsetCache.back() = std::move(clip.offsets);
            engine->clipFrameCount.resize(engine->clipCache.size(), 0);
            engine->clipFrameCount.back() = clip.frames;
            engine->animations.push_back(std::move(a));
            ++added;
        }
        report.animations_added = added;
        say(rr.message);
        engine->log(AF_LOG_INFO, "import_motions: " + rr.message);
        return static_cast<int32_t>(added > 0 ? AF_OK : AF_ERR_UNSUPPORTED);
    });
}

int32_t af_engine_import_motions(af_engine* engine, const char* absolute_path, af_motion_import_report* out_report) {
    if (out_report) std::memset(out_report, 0, sizeof(*out_report));
    if (!engine || !absolute_path) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    std::vector<uint8_t> bytes;
    try {
        std::ifstream in(absolute_path, std::ios::binary | std::ios::ate);
        if (!in) {
            if (out_report) std::snprintf(out_report->message, sizeof(out_report->message), "The file could not be opened.");
            return static_cast<int32_t>(AF_ERR_IO);
        }
        const std::streamoff length = in.tellg();
        if (length <= 0 || length > static_cast<std::streamoff>(512) * 1024 * 1024) {
            if (out_report) std::snprintf(out_report->message, sizeof(out_report->message), "The file is empty or larger than 512 MB.");
            return static_cast<int32_t>(AF_ERR_IO);
        }
        bytes.resize(static_cast<size_t>(length));
        in.seekg(0);
        in.read(reinterpret_cast<char*>(bytes.data()), length);
        if (!in) {
            if (out_report) std::snprintf(out_report->message, sizeof(out_report->message), "The file could not be read to its end.");
            return static_cast<int32_t>(AF_ERR_IO);
        }
    } catch (const std::bad_alloc&) {
        if (out_report) std::snprintf(out_report->message, sizeof(out_report->message), "Not enough memory to read the file.");
        return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    }
    return af_engine_import_motions_from_memory(engine, bytes.data(), bytes.size(), out_report);
}

/* ==============================================================================================
 * Face animation without per-vertex storage
 * ============================================================================================ */
int32_t af_engine_face_kernel_count(const af_engine* engine) {
    return engine ? static_cast<int32_t>(engine->rig.faceRig().kernels.size()) : 0;
}

int32_t af_engine_pack_face(const af_engine* engine, const float* weights, int32_t count,
                            float* out_kernels, int32_t max_kernels, float* out_box) {
    if (!engine || !weights || !out_kernels || !out_box || count <= 0 || max_kernels <= 0) return 0;
    return engine->rig.faceRig().packActive(weights, count, out_kernels, max_kernels, out_box);
}

int32_t af_engine_pack_face_block(const af_engine* engine, const float* weights, int32_t count,
                                  float* out_block, int32_t max_kernels) {
    if (!out_block || max_kernels <= 0) return 0;
    std::memset(out_block, 0, (12 + 16 * static_cast<size_t>(max_kernels)) * sizeof(float));
    if (!engine || !weights || count <= 0) return 0;
    const int kernels = engine->rig.faceRig().packActive(weights, count, out_block + 12, max_kernels, out_block);
    out_block[8] = static_cast<float>(kernels);
    return kernels;
}

void af_face_evaluate_packed(const float* kernels, int32_t kernel_count, const float* box,
                             const float* position3, float* out_delta3) {
    if (!out_delta3) return;
    out_delta3[0] = out_delta3[1] = out_delta3[2] = 0.0f;
    if (!kernels || !box || !position3 || kernel_count <= 0) return;
    const Vec3 d = FaceRig::evaluatePacked(kernels, kernel_count, box, Vec3(position3[0], position3[1], position3[2]));
    out_delta3[0] = d.x; out_delta3[1] = d.y; out_delta3[2] = d.z;
}

int32_t af_engine_apply_pose(af_engine* engine, const af_pose* pose) {
    return guard(engine, "apply_pose", [&]() {
        if (!pose || !pose->quats) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        if (pose->joint_count != engine->rig.jointCount()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        for (int j = 0; j < pose->joint_count; ++j) {
            for (int k = 0; k < 4; ++k) {
                engine->poseQuats[static_cast<size_t>(j) * 4 + k] = pose->quats[static_cast<size_t>(j) * 4 + k];
            }
        }
        /* af_pose carries rotations only: an explicit pose has no root motion. */
        engine->poseOffsets.assign(static_cast<size_t>(pose->joint_count) * 3, 0.0f);
        return applyCurrentPose(engine);
    });
}

float af_engine_clip_duration(const af_engine* engine, int32_t clip) {
    if (!engine) return 0.0f;
    if (clip == AF_CLIP_REST) return 0.0f;   /* the bind pose has no timeline */
    const int idx = clipIndexForId(clip);
    if (idx < 0) return 0.0f;
    const std::vector<Clip>& clips = builtinClips();
    if (static_cast<size_t>(idx) >= clips.size()) return 0.0f;
    return clips[static_cast<size_t>(idx)].duration;
}

int32_t af_engine_clip_name(int32_t clip, char* out_name, int32_t max_bytes) {
    if (clip == AF_CLIP_REST) {
        if (!out_name || max_bytes < 5) return out_name ? static_cast<int32_t>(AF_ERR_INVALID_ARG) : 0;
        std::snprintf(out_name, static_cast<size_t>(max_bytes), "rest");
        return 4;
    }
    const char* name = clipNameForId(clip);
    if (!name) return 0;
    const int len = static_cast<int>(std::strlen(name));
    if (!out_name) return len;
    if (max_bytes <= len) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    std::memcpy(out_name, name, static_cast<size_t>(len) + 1);
    return len;
}

int32_t af_engine_sample_clip(af_engine* engine, int32_t clip, float time_seconds, af_pose* out_pose) {
    return guard(engine, "sample_clip", [&]() {
        if (!out_pose || !out_pose->quats) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        /* af_pose carries a const pointer because it is an INPUT type for apply_pose; sampling
           writes through it. The buffer belongs to the caller either way. */
        float* dst = const_cast<float*>(out_pose->quats);
        return sampleClipInto(engine, clip, time_seconds, dst, out_pose->joint_count);
    });
}

int32_t af_engine_apply_clip(af_engine* engine, int32_t clip, float time_seconds) {
    return guard(engine, "apply_clip", [&]() {
        const int J = engine->rig.jointCount();
        if (J == 0) return static_cast<int32_t>(AF_ERR_NOT_READY);
        if (engine->poseQuats.size() != static_cast<size_t>(J) * 4) engine->poseQuats.assign(static_cast<size_t>(J) * 4, 0.0f);
        engine->poseOffsets.assign(static_cast<size_t>(J) * 3, 0.0f);
        const int32_t rc = sampleClipInto(engine, clip, time_seconds, engine->poseQuats.data(), J,
                                          engine->poseOffsets.data());
        if (rc != AF_OK) return rc;
        return applyCurrentPose(engine);
    });
}

int32_t af_engine_apply_blendshapes(af_engine* engine, const float* weights, int32_t count) {
    return guard(engine, "apply_blendshapes", [&]() {
        if (!weights || count < 0) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        if (engine->humanKitLoaded) {
            if (static_cast<size_t>(count) > engine->kitMorphTargets.size() ||
                engine->kitMorphWeights.size() != engine->kitMorphTargets.size()) {
                return static_cast<int32_t>(AF_ERR_INVALID_ARG);
            }
            for (int i = 0; i < count; ++i) {
                if (!std::isfinite(weights[i])) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
            }
            std::fill(engine->kitMorphWeights.begin(), engine->kitMorphWeights.end(), 0.0f);
            if (count <= kBlendshapeCount) {
                if (engine->kitFaceMorphIndices.size() != static_cast<size_t>(kBlendshapeCount)) {
                    return static_cast<int32_t>(AF_ERR_NOT_READY);
                }
                for (int channel = 0; channel < count; ++channel) {
                    const int32_t target = engine->kitFaceMorphIndices[static_cast<size_t>(channel)];
                    if (target < 0 || static_cast<size_t>(target) >= engine->kitMorphWeights.size()) {
                        return static_cast<int32_t>(AF_ERR_INTERNAL);
                    }
                    engine->kitMorphWeights[static_cast<size_t>(target)] =
                        std::max(0.0f, std::min(1.0f, weights[channel]));
                }
            } else {
                /* Full-table probes and offline clients can address all 100 source targets in
                   their bundle order; the renderer's 52-channel FaceRig uses the name map above. */
                for (int i = 0; i < count; ++i) {
                    engine->kitMorphWeights[static_cast<size_t>(i)] =
                        std::max(0.0f, std::min(1.0f, weights[i]));
                }
            }
        } else {
            const int n = std::min(count, kBlendshapeCount);
            std::fill(engine->blendWeights.begin(), engine->blendWeights.end(), 0.0f);
            for (int i = 0; i < n; ++i) {
                engine->blendWeights[static_cast<size_t>(i)] = std::max(0.0f, std::min(1.0f, weights[i]));
            }
        }
        /* Re-evaluate with the current pose so the deformation the caller sees includes both. */
        if (engine->rig.jointCount() > 0) return applyCurrentPose(engine);
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_blendshape_names(char names_out[][64], int32_t max_names) {
    if (!names_out || max_names <= 0) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const int n = std::min(max_names, kBlendshapeCount);
    for (int i = 0; i < n; ++i) {
        std::snprintf(names_out[i], 64, "%s", kBlendshapeNames[i]);
    }
    return n;
}

/* ==============================================================================================
 * Accessors
 * ============================================================================================ */
int32_t af_engine_vertex_count(const af_engine* engine) {
    return engine ? static_cast<int32_t>(engine->verts.size()) : 0;
}
int32_t af_engine_index_count(const af_engine* engine) {
    return engine ? static_cast<int32_t>(engine->indices.size()) : 0;
}
const af_vertex* af_engine_vertices(const af_engine* engine) {
    return (engine && !engine->verts.empty()) ? engine->verts.data() : nullptr;
}
const af_vertex* af_engine_vertices_rest(const af_engine* engine) {
    return (engine && !engine->vertsRest.empty()) ? engine->vertsRest.data() : nullptr;
}
const uint32_t* af_engine_indices(const af_engine* engine) {
    return (engine && !engine->indices.empty()) ? engine->indices.data() : nullptr;
}
int32_t af_engine_submesh_count(const af_engine* engine) {
    return engine ? static_cast<int32_t>(engine->submeshes.size()) : 0;
}
const af_submesh* af_engine_submeshes(const af_engine* engine) {
    return (engine && !engine->submeshes.empty()) ? engine->submeshes.data() : nullptr;
}
int32_t af_engine_material_count(const af_engine* engine) {
    return engine ? static_cast<int32_t>(engine->materials.size()) : 0;
}
const af_material* af_engine_materials(const af_engine* engine) {
    return (engine && !engine->materials.empty()) ? engine->materials.data() : nullptr;
}
int32_t af_engine_joint_count(const af_engine* engine) {
    return engine ? engine->rig.jointCount() : 0;
}
int32_t af_engine_joint_info(const af_engine* engine, int32_t joint, af_joint_info* out) {
    if (!engine || !out) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (joint < 0 || static_cast<size_t>(joint) >= engine->joints.size()) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    *out = engine->joints[static_cast<size_t>(joint)];
    return static_cast<int32_t>(AF_OK);
}
int32_t af_engine_joint_matrices(const af_engine* engine, float* out_matrices4x4, int32_t max_joints) {
    if (!engine || !out_matrices4x4) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const int J = engine->rig.jointCount();
    if (max_joints < J) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const int n = std::min(J, static_cast<int>(engine->jointMatrices.size() / 16));
    std::memcpy(out_matrices4x4, engine->jointMatrices.data(), static_cast<size_t>(n) * 16 * sizeof(float));
    return n;
}
int32_t af_engine_texture(const af_engine* engine, int32_t slot, af_texture* out) {
    if (!engine || !out) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (slot < 0 || slot >= AF_TEX_COUNT) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    if (!engine->texValid[slot]) return static_cast<int32_t>(AF_ERR_NOT_READY);
    *out = engine->texViews[slot];
    return static_cast<int32_t>(AF_OK);
}
int32_t af_engine_stats(const af_engine* engine, af_stats* out) {
    if (!engine || !out) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    *out = engine->stats;
    return static_cast<int32_t>(AF_OK);
}

/* ==============================================================================================
 * Export
 * ============================================================================================ */
namespace {

int32_t exportToVector(af_engine* e, std::vector<uint8_t>* out) {
    if (!e->geometryReady) return static_cast<int32_t>(AF_ERR_NOT_READY);
    GlbOptions go;
    go.embedTextures = (e->textures.width > 0) || !e->importedTextures.empty();
    go.includeMorphTargets = e->rig.jointCount() > 0;
    go.includeAnimations = !e->clipCache.empty();
    go.groundToZero = true;
    std::vector<ExportedExtraClip> extraClips;
    std::vector<ExportedMorphTarget> kitMorphTargets;
    if (e->humanKitLoaded) {
        kitMorphTargets.reserve(e->kitMorphTargets.size());
        for (const KitMorphTarget& source : e->kitMorphTargets) {
            ExportedMorphTarget target;
            target.name = source.category + ":" + source.name;
            target.deltas.reserve(source.deltas.size());
            for (const KitMorphDelta& delta : source.deltas) {
                target.deltas.push_back({delta.vertex, delta.delta});
            }
            kitMorphTargets.push_back(std::move(target));
        }
        go.customMorphTargets = &kitMorphTargets;
    }
    const size_t exportJointCount = static_cast<size_t>(e->rig.jointCount());
    if (go.includeAnimations && exportJointCount > 0) {
        for (const af_engine::Animation& a : e->animations) {
            if (a.source == 0 || a.cache < 0 || static_cast<size_t>(a.cache) >= e->clipCache.size()) continue;
            const size_t ci = static_cast<size_t>(a.cache);
            const int frames = (ci < e->clipFrameCount.size()) ? e->clipFrameCount[ci] : 0;
            if (frames < 2 || e->clipCache[ci].size() != static_cast<size_t>(frames) * exportJointCount * 4) continue;
            ExportedExtraClip ec;
            ec.name = a.name;
            ec.duration = a.duration;
            ec.looping = a.looping;
            ec.frames = frames;
            ec.quats = e->clipCache[ci].data();
            if (ci < e->clipOffsetCache.size() &&
                e->clipOffsetCache[ci].size() == static_cast<size_t>(frames) * exportJointCount * 3) {
                ec.offsets = e->clipOffsetCache[ci].data();
            }
            extraClips.push_back(std::move(ec));
        }
        if (!extraClips.empty()) {
            go.extraClips = &extraClips;
        }
    }
    GlbResult res;
    if (e->restMesh.positions.empty() && !e->vertsRest.empty()) {
        if (!writeImportedGlb(e->vertsRest, e->indices, e->submeshes,
                              e->importedMaterials, e->importedTextures,
                              e->rig.jointCount() > 0 ? &e->rig : nullptr,
                              go, out, &res)) {
            e->lastError = "imported GLB export failed";
            return static_cast<int32_t>(AF_ERR_INTERNAL);
        }
        e->tExport = res.millis;
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "exported imported GLB %.2f MB (json %.0f KB, bin %.2f MB), %d primitives, "
                      "%d materials, %d images, %d joints, %d animations",
                      res.byteSize / 1048576.0, res.jsonBytes / 1024.0, res.binBytes / 1048576.0,
                      res.primitives, res.materials, res.images, res.joints, res.animations);
        e->log(AF_LOG_INFO, buf);
        updateStats(e);
        return static_cast<int32_t>(AF_OK);
    }
    /* Export the BIND pose: the current mesh may be posed, and a glTF skin is defined against the
       bind pose plus joint rotations. Sending a posed mesh with a rest skeleton would double the
       deformation. */
    if (!writeGlb(e->restMesh, &e->layout, e->rig.jointCount() > 0 ? &e->rig : nullptr,
                  e->textures.width > 0 ? &e->textures : nullptr, e->metrics, e->spec, go, out, &res)) {
        e->lastError = "GLB export failed";
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    }
    e->tExport = res.millis;
    /* Sized from the format string rather than guessed: the composed message is up to ~330 bytes
       with large counts, and a 200-byte buffer truncated it in the middle of a sentence (which the
       compiler had been reporting as -Wformat-truncation all along). A truncated log line is not
       a crash, but it is a lie about the export in the exact place a user would look for one. */
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "GLB %.2f MB (json %.0f KB, bin %.2f MB), %d primitives, %d materials, %d images, "
                  "%d animations, %d morph targets (%d with no motion on this build, written as empty "
                  "targets so the channel order stays canonical)",
                  res.byteSize / 1048576.0, res.jsonBytes / 1024.0, res.binBytes / 1048576.0,
                  res.primitives, res.materials, res.images, res.animations, res.morphTargets,
                  res.emptyMorphs);
    e->log(AF_LOG_INFO, buf);
    updateStats(e);
    return static_cast<int32_t>(AF_OK);
}

} // namespace

int32_t af_engine_export_glb(af_engine* engine, const char* absolute_path) {
    return guard(engine, "export_glb", [&]() {
        if (!absolute_path) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        engine->stage = AF_STAGE_EXPORT;
        engine->progress(AF_STAGE_EXPORT, 0.1f, "writing GLB");
        std::vector<uint8_t> bytes;
        const int32_t rc = exportToVector(engine, &bytes);
        if (rc != AF_OK) return rc;
        std::ofstream f(absolute_path, std::ios::binary | std::ios::trunc);
        if (!f) {
            engine->lastError = std::string("cannot open ") + absolute_path + " for writing";
            return static_cast<int32_t>(AF_ERR_IO);
        }
        f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        f.close();
        if (!f) {
            engine->lastError = std::string("short write to ") + absolute_path;
            return static_cast<int32_t>(AF_ERR_IO);
        }
        engine->progress(AF_STAGE_EXPORT, 1.0f, "GLB written");
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_export_glb_to_memory(af_engine* engine, uint8_t** out_bytes, size_t* out_size) {
    return guard(engine, "export_glb_to_memory", [&]() {
        if (!out_bytes || !out_size) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        *out_bytes = nullptr;
        *out_size = 0;
        std::vector<uint8_t> bytes;
        const int32_t rc = exportToVector(engine, &bytes);
        if (rc != AF_OK) return rc;
        uint8_t* block = static_cast<uint8_t*>(std::malloc(bytes.size()));
        if (!block) return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
        std::memcpy(block, bytes.data(), bytes.size());
        *out_bytes = block;
        *out_size = bytes.size();
        return static_cast<int32_t>(AF_OK);
    });
}


/* ==============================================================================================
 * Import
 * ----------------------------------------------------------------------------------------------
 *  Builds beside the live state and swaps at the end, so a rejected file cannot leave the engine
 *  half-replaced. See the header for what is applied and what is deliberately not.
 * ============================================================================================ */
namespace {

/* Region for an imported submesh: the exporter names materials after AvatarForge's canonical
   regions, so an engine-made file round-trips its regions exactly. Foreign materials return -1
   (AF_KIND_GENERIC) so standard glTF 2.0 assets use standard PBR without skin subsurface scatter. */
int32_t regionForMaterialName(const char* name) {
    if (!name || !*name) return -1;
    for (int r = 0; r < REGION_COUNT; ++r) {
        if (std::strcmp(name, materialForRegion(r).name.c_str()) == 0) return r;
    }
    return -1;
}

void applyNodeWorldToVertex(const Mat4& world, af_vertex* v) {
    if (!v) return;
    const Vec3 p = world.transformPoint(Vec3(v->pos[0], v->pos[1], v->pos[2]));
    v->pos[0] = p.x;
    v->pos[1] = p.y;
    v->pos[2] = p.z;

    /* Normal matrix = cofactor (adjugate^T) of upper-left 3x3 so non-uniform scale stays orthogonal. */
    const float a00 = world.m[0], a01 = world.m[4], a02 = world.m[8];
    const float a10 = world.m[1], a11 = world.m[5], a12 = world.m[9];
    const float a20 = world.m[2], a21 = world.m[6], a22 = world.m[10];
    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = a12 * a20 - a10 * a22;
    const float c02 = a10 * a21 - a11 * a20;
    const float c10 = a02 * a21 - a01 * a22;
    const float c11 = a00 * a22 - a02 * a20;
    const float c12 = a01 * a20 - a00 * a21;
    const float c20 = a01 * a12 - a02 * a11;
    const float c21 = a02 * a10 - a00 * a12;
    const float c22 = a00 * a11 - a01 * a10;

    const float nx = c00 * v->normal[0] + c01 * v->normal[1] + c02 * v->normal[2];
    const float ny = c10 * v->normal[0] + c11 * v->normal[1] + c12 * v->normal[2];
    const float nz = c20 * v->normal[0] + c21 * v->normal[1] + c22 * v->normal[2];
    const float nLenSq = nx * nx + ny * ny + nz * nz;
    if (std::isfinite(nLenSq) && nLenSq >= 1e-12f) {
        const float inv = 1.0f / std::sqrt(nLenSq);
        v->normal[0] = nx * inv;
        v->normal[1] = ny * inv;
        v->normal[2] = nz * inv;
    }

    const Vec3 t = world.transformDirection(Vec3(v->tangent[0], v->tangent[1], v->tangent[2]));
    const float tLenSq = t.x * t.x + t.y * t.y + t.z * t.z;
    if (std::isfinite(tLenSq) && tLenSq >= 1e-12f) {
        const float inv = 1.0f / std::sqrt(tLenSq);
        v->tangent[0] = t.x * inv;
        v->tangent[1] = t.y * inv;
        v->tangent[2] = t.z * inv;
    }
}

/* Rotation of a matrix whose upper 3x3 is a rotation times a (possibly non-unit) scale. */
Quat rotationOf(const Mat4& m, Vec3* outScale) {
    Vec3 c0(m.m[0], m.m[1], m.m[2]), c1(m.m[4], m.m[5], m.m[6]), c2(m.m[8], m.m[9], m.m[10]);
    const Vec3 scale(c0.length(), c1.length(), c2.length());
    if (outScale) *outScale = scale;
    if (scale.x < 1e-12f || scale.y < 1e-12f || scale.z < 1e-12f) return Quat::identity();
    c0 = c0 / scale.x; c1 = c1 / scale.y; c2 = c2 / scale.z;
    const float r00 = c0.x, r10 = c0.y, r20 = c0.z, r01 = c1.x, r11 = c1.y, r21 = c1.z, r02 = c2.x, r12 = c2.y, r22 = c2.z;
    const float trace = r00 + r11 + r22;
    Quat q;
    if (trace > 0.0f) {
        const float k = std::sqrt(trace + 1.0f) * 2.0f;
        q = Quat((r21 - r12) / k, (r02 - r20) / k, (r10 - r01) / k, 0.25f * k);
    } else if (r00 > r11 && r00 > r22) {
        const float k = std::sqrt(1.0f + r00 - r11 - r22) * 2.0f;
        q = Quat(0.25f * k, (r01 + r10) / k, (r02 + r20) / k, (r21 - r12) / k);
    } else if (r11 > r22) {
        const float k = std::sqrt(1.0f + r11 - r00 - r22) * 2.0f;
        q = Quat((r01 + r10) / k, 0.25f * k, (r12 + r21) / k, (r02 - r20) / k);
    } else {
        const float k = std::sqrt(1.0f + r22 - r00 - r11) * 2.0f;
        q = Quat((r02 + r20) / k, (r12 + r21) / k, 0.25f * k, (r10 - r01) / k);
    }
    return q.normalized();
}

/*
 * Adopts the skeleton of an imported file when it is this engine's own rig.
 *
 * A GLB written by AvatarForge carries everything a pose needs: the joints with their rest
 * transforms, the inverse bind matrices, and four joints and weights on every vertex. The import
 * used to discard all of it ("the engine poses with its own rig") while every avatar the app shows
 * IS an import, so nothing the app displayed could ever move. Here the rig is rebuilt from the
 * file, and the engine's existing clip library is bound to it by joint name, exactly as it is bound
 * to a freshly generated rig.
 *
 * A file whose skeleton is not this rig (other joint names, joints out of hierarchy order, or a
 * scaled skeleton) is left as it was: a static mesh, with the reason logged.
 */
bool adoptImportedRig(af_engine* e, const GlbAsset& asset) {
    if (asset.skins.empty()) return false;
    const ImportedSkin& skin = asset.skins.front();
    const size_t J = skin.joints.size();
    if (J == 0 || J > 512 || skin.inverseBindMatrices.size() != J) return false;

    std::vector<int> jointOfNode(asset.nodes.size(), -1);
    for (size_t k = 0; k < J; ++k) {
        const int node = skin.joints[k];
        if (node < 0 || static_cast<size_t>(node) >= asset.nodes.size()) return false;
        jointOfNode[static_cast<size_t>(node)] = static_cast<int>(k);
    }
    std::vector<Joint> joints(J);
    for (size_t k = 0; k < J; ++k) {
        const ImportedNode& node = asset.nodes[static_cast<size_t>(skin.joints[k])];
        Joint& j = joints[k];
        j.name = node.name;
        j.parent = (node.parent >= 0) ? jointOfNode[static_cast<size_t>(node.parent)] : -1;
        if (j.parent >= static_cast<int>(k)) {
            e->log(AF_LOG_WARN, "import: the skeleton lists a joint before its parent; it is not applied");
            return false;
        }
        Vec3 scale(1, 1, 1);
        j.restRotation = rotationOf(node.local, &scale);
        if (std::fabs(scale.x - 1.0f) > 1e-3f || std::fabs(scale.y - 1.0f) > 1e-3f || std::fabs(scale.z - 1.0f) > 1e-3f) {
            e->log(AF_LOG_WARN, "import: the skeleton has scaled joints; it is not applied");
            return false;
        }
        j.restTranslation = Vec3(node.local.m[12], node.local.m[13], node.local.m[14]);
        j.restScale = Vec3(1, 1, 1);
    }
    /* Skin weights, from the vertices. */
    std::vector<SkinWeights> weights(e->vertsRest.size());
    for (size_t i = 0; i < e->vertsRest.size(); ++i) {
        const af_vertex& v = e->vertsRest[i];
        for (int k = 0; k < 4; ++k) {
            weights[i].joints[static_cast<size_t>(k)] = (v.joints[k] < J) ? v.joints[k] : 0;
            weights[i].weights[static_cast<size_t>(k)] = (v.joints[k] < J) ? v.weights[k] : 0.0f;
        }
    }
    Rig rig;
    if (!rig.restore(std::move(joints), skin.inverseBindMatrices, std::move(weights))) return false;
    rig.setAutoRigAlign(skin.autoRigAlign);

    /* Is it this engine's rig? The clip library is bound by joint name, and EVERY joint the
       library moves has to be present. One shared name is not enough: a foreign skeleton that
       happens to call two of its joints "root" and "head" would otherwise be adopted, and the
       library's clip of the same name would be offered in place of the file's own motion, posing
       a skeleton it was never authored for. */
    int bound = 0, wanted = 0;
    for (const Clip& clip : builtinClips()) {
        for (const Track& tr : clip.tracks) {
            ++wanted;
            if (rig.jointIndex(tr.jointName.c_str()) >= 0) ++bound;
        }
    }
    if (bound == 0) {
        e->log(AF_LOG_WARN, "import: the file's skeleton is not an AvatarForge rig (no joint of the clip "
                            "library is present); the model is shown static");
        return false;
    }
    if (bound != wanted) {
        char why[200];
        std::snprintf(why, sizeof(why), "import: the file's skeleton shares only some joint names with the "
                      "AvatarForge rig (%d of %d clip tracks would bind); the model is shown static", bound, wanted);
        e->log(AF_LOG_WARN, why);
        return false;
    }

    /* The face rig, when the file is from a version of this engine that writes it. */
    if (!asset.faceRig.empty()) {
        FaceRig face;
        if (face.unpack(asset.faceRig.data(), asset.faceRig.size())) {
            rig.setFaceRig(std::move(face));
        } else {
            e->log(AF_LOG_WARN, "import: the file's face rig is malformed; the face will not be animated");
        }
    }
    e->rig = std::move(rig);
    e->importedRig = true;
    const int n = e->rig.jointCount();
    e->poseQuats.assign(static_cast<size_t>(n) * 4, 0.0f);
    for (int j = 0; j < n; ++j) e->poseQuats[static_cast<size_t>(j) * 4 + 3] = 1.0f;
    e->poseOffsets.assign(static_cast<size_t>(n) * 3, 0.0f);
    e->jointMatrices.assign(static_cast<size_t>(n) * 16, 0.0f);
    {
        std::vector<Quat> rest(static_cast<size_t>(n));
        for (int j = 0; j < n; ++j) rest[static_cast<size_t>(j)] = e->rig.joints()[static_cast<size_t>(j)].restRotation;
        const std::vector<Mat4> world = e->rig.computeWorld(rest);
        for (int j = 0; j < n; ++j) std::memcpy(&e->jointMatrices[static_cast<size_t>(j) * 16], world[static_cast<size_t>(j)].m, 16 * sizeof(float));
    }
    rebuildJointInfo(e);

    if (af_engine_bake_animation(e) != AF_OK) {
        e->log(AF_LOG_WARN, "import: the clip library could not be bound to the file's skeleton");
        e->animations.clear();
        return true;   /* rigged, but nothing to play */
    }
    /* Offer what the FILE carries: its animations, matched to library clips by name, plus any
       custom retargeted animations baked directly onto this AvatarForge skeleton. */
    std::vector<af_engine::Animation> offered;
    int unknown = 0;
    const std::vector<Joint>& adoptedJoints = e->rig.joints();
    for (const ImportedAnimation& a : asset.animations) {
        bool found = false;
        for (const af_engine::Animation& lib : e->animations) {
            if (lib.name == a.name) { offered.push_back(lib); found = true; break; }
        }
        if (found) continue;

        /* Sample custom channels targeting joints of this adopted skeleton. */
        float dur = a.duration;
        bool anyBound = false;
        for (const ImportedAnimationChannel& ch : a.channels) {
            if (ch.node < 0 || static_cast<size_t>(ch.node) >= jointOfNode.size()) continue;
            if (jointOfNode[static_cast<size_t>(ch.node)] < 0) continue;
            if ((ch.path == 0 || ch.path == 1) && !ch.times.empty() && ch.values.size() == ch.times.size()) {
                anyBound = true;
                dur = std::max(dur, ch.times.back());
            }
        }
        if (!anyBound || dur <= 1e-4f || offered.size() >= 512) {
            ++unknown;
            continue;
        }
        const float hz = 30.0f;
        const int frames = std::max(2, std::min(7200, static_cast<int>(std::ceil(dur * hz)) + 1));
        std::vector<float> quats(static_cast<size_t>(frames) * static_cast<size_t>(n) * 4, 0.0f);
        std::vector<float> offsets(static_cast<size_t>(frames) * static_cast<size_t>(n) * 3, 0.0f);
        for (int f = 0; f < frames; ++f) {
            for (int jn = 0; jn < n; ++jn) {
                const Quat& rq = adoptedJoints[static_cast<size_t>(jn)].restRotation;
                float* dst = &quats[(static_cast<size_t>(f) * static_cast<size_t>(n) + static_cast<size_t>(jn)) * 4];
                dst[0] = rq.x; dst[1] = rq.y; dst[2] = rq.z; dst[3] = rq.w;
            }
        }
        bool anyOffset = false;
        float maxHoriz = 0.0f;
        for (const ImportedAnimationChannel& ch : a.channels) {
            if (ch.node < 0 || static_cast<size_t>(ch.node) >= jointOfNode.size()) continue;
            const int jn = jointOfNode[static_cast<size_t>(ch.node)];
            if (jn < 0 || ch.times.empty() || ch.values.size() != ch.times.size()) continue;
            for (int f = 0; f < frames; ++f) {
                const float t = dur * static_cast<float>(f) / static_cast<float>(frames - 1);
                size_t hi = 0;
                while (hi < ch.times.size() && ch.times[hi] < t) ++hi;
                if (ch.path == 1) {
                    Quat q = Quat::identity();
                    if (hi == 0) {
                        const Vec4& v = ch.values.front();
                        q = Quat(v.x, v.y, v.z, v.w).normalized();
                    } else if (hi >= ch.times.size()) {
                        const Vec4& v = ch.values.back();
                        q = Quat(v.x, v.y, v.z, v.w).normalized();
                    } else {
                        const size_t lo = hi - 1;
                        const float span = ch.times[hi] - ch.times[lo];
                        const float u = (ch.interpolation == 1 || span <= 1e-7f) ? 0.0f : (t - ch.times[lo]) / span;
                        const Vec4& v0 = ch.values[lo];
                        const Vec4& v1 = ch.values[hi];
                        q = Quat::slerp(Quat(v0.x, v0.y, v0.z, v0.w).normalized(),
                                        Quat(v1.x, v1.y, v1.z, v1.w).normalized(), u);
                    }
                    float* dst = &quats[(static_cast<size_t>(f) * static_cast<size_t>(n) + static_cast<size_t>(jn)) * 4];
                    dst[0] = q.x; dst[1] = q.y; dst[2] = q.z; dst[3] = q.w;
                } else if (ch.path == 0) {
                    Vec3 tv(0.0f, 0.0f, 0.0f);
                    if (hi == 0) {
                        const Vec4& v = ch.values.front();
                        tv = Vec3(v.x, v.y, v.z);
                    } else if (hi >= ch.times.size()) {
                        const Vec4& v = ch.values.back();
                        tv = Vec3(v.x, v.y, v.z);
                    } else {
                        const size_t lo = hi - 1;
                        const float span = ch.times[hi] - ch.times[lo];
                        const float u = (ch.interpolation == 1 || span <= 1e-7f) ? 0.0f : (t - ch.times[lo]) / span;
                        const Vec4& v0 = ch.values[lo];
                        const Vec4& v1 = ch.values[hi];
                        tv = Vec3(v0.x + (v1.x - v0.x) * u,
                                  v0.y + (v1.y - v0.y) * u,
                                  v0.z + (v1.z - v0.z) * u);
                    }
                    const Vec3 delta = tv - adoptedJoints[static_cast<size_t>(jn)].restTranslation;
                    if (std::fabs(delta.x) > 1e-5f || std::fabs(delta.y) > 1e-5f || std::fabs(delta.z) > 1e-5f) {
                        anyOffset = true;
                        maxHoriz = std::max(maxHoriz, std::sqrt(delta.x * delta.x + delta.z * delta.z));
                    }
                    float* dst = &offsets[(static_cast<size_t>(f) * static_cast<size_t>(n) + static_cast<size_t>(jn)) * 3];
                    dst[0] = delta.x; dst[1] = delta.y; dst[2] = delta.z;
                }
            }
        }
        /* Check loop seamlessness between first and last sampled frame. */
        float seamDiff = 0.0f;
        for (int jn = 0; jn < n; ++jn) {
            const float* q0 = &quats[static_cast<size_t>(jn) * 4];
            const float* q1 = &quats[(static_cast<size_t>(frames - 1) * static_cast<size_t>(n) + static_cast<size_t>(jn)) * 4];
            const float d = std::fabs(q0[0] * q1[0] + q0[1] * q1[1] + q0[2] * q1[2] + q0[3] * q1[3]);
            seamDiff = std::max(seamDiff, 1.0f - std::min(1.0f, d));
        }
        af_engine::Animation custom;
        custom.name = a.name.empty() ? ("motion " + std::to_string(offered.size() + 1)) : a.name;
        custom.duration = dur;
        custom.looping = (seamDiff < 0.015f);
        custom.clip = -1;
        custom.source = 1;
        custom.travels = (maxHoriz > 0.35f);
        custom.cache = static_cast<int32_t>(e->clipCache.size());
        e->clipCache.push_back(std::move(quats));
        e->clipOffsetCache.resize(e->clipCache.size());
        if (anyOffset) e->clipOffsetCache.back() = std::move(offsets);
        e->clipFrameCount.resize(e->clipCache.size(), 0);
        e->clipFrameCount.back() = frames;
        offered.push_back(std::move(custom));
    }
    e->animations.swap(offered);
    char msg[200];
    std::snprintf(msg, sizeof(msg), "import: skeleton adopted - %d joints, %zu animation(s) playable, %d in the file not playable",
                  n, e->animations.size(), unknown);
    e->log(unknown > 0 ? AF_LOG_WARN : AF_LOG_INFO, msg);
    return true;
}

int32_t importIntoEngine(af_engine* e, const uint8_t* bytes, size_t size) {
    if (!bytes || size == 0) {
        e->lastError = "import: no data";
        return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    }
    GlbAsset asset;
    std::string error;
    const int rc = importGlb(bytes, size, &asset, &error);
    if (rc != AF_OK) {
        e->lastError = std::string("import: ") + (error.empty() ? "unsupported file" : error);
        return static_cast<int32_t>(rc);
    }
    if (asset.pools.empty() || asset.primitives.empty()) {
        e->lastError = "import: the file contains no drawable geometry";
        return static_cast<int32_t>(AF_ERR_UNSUPPORTED);
    }

    /* Bake static scene-graph node.world transforms into unskinned vertex pools.
       Skinned meshes apply joint world transforms dynamically during CPU skinning. */
    if (asset.skins.empty() && !asset.nodes.empty()) {
        std::vector<Mat4> poolWorld(asset.pools.size(), Mat4::identity());
        std::vector<bool> poolAssigned(asset.pools.size(), false);
        for (const auto& prim : asset.primitives) {
            if (prim.pool < 0 || static_cast<size_t>(prim.pool) >= asset.pools.size()) continue;
            if (prim.node < 0 || static_cast<size_t>(prim.node) >= asset.nodes.size()) continue;
            if (!poolAssigned[static_cast<size_t>(prim.pool)]) {
                poolWorld[static_cast<size_t>(prim.pool)] = asset.nodes[static_cast<size_t>(prim.node)].world;
                poolAssigned[static_cast<size_t>(prim.pool)] = true;
            }
        }
        for (size_t p = 0; p < asset.pools.size(); ++p) {
            if (!poolAssigned[p]) continue;
            const Mat4& w = poolWorld[p];
            bool isIdentity = true;
            const Mat4 id = Mat4::identity();
            for (int k = 0; k < 16; ++k) {
                if (std::fabs(w.m[k] - id.m[k]) > 1e-6f) { isIdentity = false; break; }
            }
            if (!isIdentity) {
                for (auto& vx : asset.pools[p]) applyNodeWorldToVertex(w, &vx);
            }
        }
    }

    /* ---- vertices: the pools concatenated, one VBO the way the generated path uses one ---- */
    std::vector<af_vertex> verts;
    std::vector<uint32_t> poolBase(asset.pools.size(), 0);
    size_t total = 0;
    for (size_t i = 0; i < asset.pools.size(); ++i) {
        poolBase[i] = static_cast<uint32_t>(total);
        total += asset.pools[i].size();
    }
    verts.reserve(total);
    for (const auto& pool : asset.pools) {
        verts.insert(verts.end(), pool.begin(), pool.end());
    }

    /* ---- indices, offset into the shared buffer, grouped per primitive ---- */
    std::vector<uint32_t> indices;
    struct Range {
        int32_t region;
        int32_t material;
        int32_t vertexOffset;
        int32_t vertexCount;
        size_t indexBegin;
        size_t indexCount;
    };
    std::vector<Range> ranges;
    ranges.reserve(asset.primitives.size());
    for (const auto& prim : asset.primitives) {
        if (prim.pool < 0 || static_cast<size_t>(prim.pool) >= asset.pools.size()) {
            e->lastError = "import: primitive references a missing vertex pool";
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        Range r{};
        r.material = prim.material;
        r.region = -1;
        if (prim.material >= 0 && static_cast<size_t>(prim.material) < asset.materials.size()) {
            const ImportedMaterial& srcMat = asset.materials[static_cast<size_t>(prim.material)];
            r.region = regionForMaterialName(srcMat.name.c_str());
            if (r.region < 0 && srcMat.doubleSided) {
                r.region = -2; /* foreign double-sided glTF primitive */
            }
        }
        r.vertexOffset = static_cast<int32_t>(poolBase[static_cast<size_t>(prim.pool)]);
        r.vertexCount = static_cast<int32_t>(asset.pools[static_cast<size_t>(prim.pool)].size());
        r.indexBegin = indices.size();
        r.indexCount = prim.indices.size();
        const uint32_t base = poolBase[static_cast<size_t>(prim.pool)];
        for (uint32_t idx : prim.indices) {
            indices.push_back(base + idx);
        }
        if (!prim.indices.empty()) ranges.push_back(r);
    }
    if (indices.empty()) {
        e->lastError = "import: the file contains no triangles";
        return static_cast<int32_t>(AF_ERR_UNSUPPORTED);
    }

    auto texHasPixels = [&](int idx) -> bool {
        if (idx < 0 || static_cast<size_t>(idx) >= asset.textures.size()) return false;
        const ImportedTexture& t = asset.textures[static_cast<size_t>(idx)];
        return !t.rgba.empty() && t.width > 0 && t.height > 0;
    };
    int selectedBaseTex = -1;
    int selectedNormalTex = -1;
    int selectedMrTex = -1;
    int selectedAoTex = -1;
    for (const auto& m : asset.materials) {
        if (selectedBaseTex < 0 && texHasPixels(m.baseColorTexture)) selectedBaseTex = m.baseColorTexture;
        if (selectedNormalTex < 0 && texHasPixels(m.normalTexture)) selectedNormalTex = m.normalTexture;
        if (selectedMrTex < 0 && texHasPixels(m.metallicRoughnessTexture)) selectedMrTex = m.metallicRoughnessTexture;
        if (selectedAoTex < 0 && texHasPixels(m.occlusionTexture)) selectedAoTex = m.occlusionTexture;
    }
    if (selectedBaseTex < 0 && texHasPixels(0)) selectedBaseTex = 0;

    /* ---- materials ---- */
    std::vector<af_material> materials;
    for (const auto& m : asset.materials) {
        af_material am{};
        std::snprintf(am.name, sizeof(am.name), "%s", m.name.c_str());
        for (int c = 0; c < 4; ++c) am.base_color_factor[c] = m.baseColor[c];
        /* glTF 2.0 §3.9.2: alphaMode OPAQUE renders fully opaque and ignores stored alpha. */
        if (m.alphaMode == "OPAQUE") am.base_color_factor[3] = 1.0f;
        am.metallic = m.metallic;
        am.roughness = m.roughness;
        am.ior = 1.4f;
        am.has_base_color_tex = (m.baseColorTexture >= 0 && m.baseColorTexture == selectedBaseTex) ? 1 : 0;
        am.has_normal_tex = (m.normalTexture >= 0 && m.normalTexture == selectedNormalTex) ? 1 : 0;
        am.has_mr_tex = (m.metallicRoughnessTexture >= 0 && m.metallicRoughnessTexture == selectedMrTex) ? 1 : 0;
        am.has_ao_tex = (m.occlusionTexture >= 0 && m.occlusionTexture == selectedAoTex) ? 1 : 0;
        if (m.metallicRoughnessTexture >= 0 && !am.has_mr_tex) {
            am.metallic = 0.0f;
            am.roughness = std::min(1.0f, std::max(0.2f, m.roughness * 0.6f));
        }
        materials.push_back(am);
    }
    if (materials.empty()) {
        af_material am{};
        std::snprintf(am.name, sizeof(am.name), "default");
        am.base_color_factor[0] = am.base_color_factor[1] = am.base_color_factor[2] = 0.8f;
        am.base_color_factor[3] = 1.0f;
        am.metallic = 0.0f;
        am.roughness = 0.5f;
        am.ior = 1.4f;
        materials.push_back(am);
    }

    /* ---- submeshes ---- */
    std::vector<af_submesh> submeshes;
    for (const Range& r : ranges) {
        af_submesh sm{};
        sm.region = r.region;
        sm.vertex_offset = r.vertexOffset;
        sm.vertex_count = r.vertexCount;
        sm.index_offset = static_cast<int32_t>(r.indexBegin);
        sm.index_count = static_cast<int32_t>(r.indexCount);
        sm.material_index = (r.material >= 0 && static_cast<size_t>(r.material) < materials.size())
                                ? r.material
                                : 0;
        /* Bounds from the vertices this submesh actually draws. */
        Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
        for (size_t k = r.indexBegin; k < r.indexBegin + r.indexCount; ++k) {
            const af_vertex& v = verts[indices[k]];
            const float px = v.pos[0], py = v.pos[1], pz = v.pos[2];
            mn.x = px < mn.x ? px : mn.x;
            mn.y = py < mn.y ? py : mn.y;
            mn.z = pz < mn.z ? pz : mn.z;
            mx.x = px > mx.x ? px : mx.x;
            mx.y = py > mx.y ? py : mx.y;
            mx.z = pz > mx.z ? pz : mx.z;
        }
        if (mn.x > mx.x) { mn = Vec3(0.0f, 0.0f, 0.0f); mx = mn; }
        sm.bounds_min[0] = mn.x; sm.bounds_min[1] = mn.y; sm.bounds_min[2] = mn.z;
        sm.bounds_max[0] = mx.x; sm.bounds_max[1] = mx.y; sm.bounds_max[2] = mx.z;
        submeshes.push_back(sm);
    }

    /* ---- swap in ---- */
    e->verts.swap(verts);
    e->vertsRest = e->verts;      /* imported geometry is already in its bind pose */
    e->indices.swap(indices);
    e->submeshes.swap(submeshes);
    e->materials.swap(materials);
    e->importedMaterials = asset.materials;
    e->importedTextures = asset.textures;

    /* The generated state that no longer describes this geometry. Cleared rather than left stale:
       a rig built for a different mesh would skin the new one with nonsense weights. */
    e->mesh = Mesh();
    e->restMesh = Mesh();
    e->layout = UVLayout();
    e->rig = Rig();
    e->joints.clear();
    e->jointMatrices.clear();
    e->poseQuats.clear();
    e->blendWeights.clear();
    e->kitMorphTargets.clear();
    e->kitMorphWeights.clear();
    e->kitFaceMorphIndices.clear();
    e->kitBaseVertexForRender.clear();
    e->kitBaseVertexCount = 0;
    e->humanKitLoaded = false;
    e->clipCache.clear();
    e->clipOffsetCache.clear();
    e->clipFrameCount.clear();
    e->poseOffsets.clear();
    e->animations.clear();
    e->jointMasks.clear();
    e->importedRig = false;
    e->deformed.clear();
    e->field.reset();
    e->metrics = BodyMetrics();
    e->geometryReady = true;
    e->stage = AF_STAGE_DONE;
    e->dirty = 0;
    e->peakFieldBytes = 0;
    e->tFit = e->tGeometry = e->tUv = e->tTex = e->tRig = 0.0;

    /* Clear previous texture slots before installing the imported asset's decoded PBR maps. */
    e->textures = TextureSet{};
    for (int slot = 0; slot < AF_TEX_COUNT; ++slot) {
        e->texViews[slot] = af_texture{};
        e->texValid[slot] = false;
    }

    auto dilateGutterRgba = [](std::vector<uint8_t>* rgba, const std::vector<uint8_t>& seedMask,
                               int w, int h, int passes) {
        if (!rgba || w <= 0 || h <= 0 || seedMask.size() != static_cast<size_t>(w) * static_cast<size_t>(h)) return;
        std::vector<uint8_t> mask = seedMask;
        std::vector<uint8_t> nextRgba = *rgba;
        std::vector<uint8_t> nextMask = mask;
        static const int dx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
        static const int dy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
        for (int pass = 0; pass < passes; ++pass) {
            bool changed = false;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
                    if (mask[idx]) continue;
                    int sr = 0, sg = 0, sb = 0, cnt = 0;
                    for (int k = 0; k < 8; ++k) {
                        const int nx = x + dx[k], ny = y + dy[k];
                        if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                        const size_t nidx = static_cast<size_t>(ny) * static_cast<size_t>(w) + static_cast<size_t>(nx);
                        if (!mask[nidx]) continue;
                        sr += (*rgba)[nidx * 4u + 0u];
                        sg += (*rgba)[nidx * 4u + 1u];
                        sb += (*rgba)[nidx * 4u + 2u];
                        ++cnt;
                    }
                    if (cnt > 0) {
                        nextRgba[idx * 4u + 0u] = static_cast<uint8_t>((sr + cnt / 2) / cnt);
                        nextRgba[idx * 4u + 1u] = static_cast<uint8_t>((sg + cnt / 2) / cnt);
                        nextRgba[idx * 4u + 2u] = static_cast<uint8_t>((sb + cnt / 2) / cnt);
                        nextMask[idx] = 1u;
                        changed = true;
                    }
                }
            }
            if (!changed) break;
            rgba->swap(nextRgba);
            mask.swap(nextMask);
            nextRgba = *rgba;
            nextMask = mask;
        }
    };

    std::vector<uint8_t> opaqueChartMask;
    int chartMaskW = 0, chartMaskH = 0;

    auto installRgbaSlot = [&](int slot, int texIndex, std::vector<uint8_t>* storage, bool forceOpaqueAlpha) {
        if (texIndex < 0 || static_cast<size_t>(texIndex) >= asset.textures.size()) return;
        const ImportedTexture& src = asset.textures[static_cast<size_t>(texIndex)];
        if (src.rgba.empty() || src.width <= 0 || src.height <= 0) return;
        *storage = src.rgba;
        if (forceOpaqueAlpha) {
            const size_t pxCount = static_cast<size_t>(src.width) * static_cast<size_t>(src.height);
            size_t validCount = 0;
            std::vector<uint8_t> mask(pxCount, 0u);
            for (size_t i = 0; i < pxCount; ++i) {
                if ((*storage)[i * 4u + 3u] > 16u) {
                    mask[i] = 1u;
                    ++validCount;
                }
            }
            if (validCount > 0 && validCount < pxCount) {
                dilateGutterRgba(storage, mask, src.width, src.height, 8);
                opaqueChartMask = std::move(mask);
                chartMaskW = src.width;
                chartMaskH = src.height;
            }
            for (size_t p = 3; p < storage->size(); p += 4) (*storage)[p] = 255u;
        } else if (slot == AF_TEX_METALLIC_ROUGHNESS && !opaqueChartMask.empty() &&
                   src.width == chartMaskW && src.height == chartMaskH) {
            dilateGutterRgba(storage, opaqueChartMask, src.width, src.height, 8);
        }
        if (e->textures.width <= 0) {
            e->textures.width = src.width;
            e->textures.height = src.height;
        }
        af_texture view{};
        view.width = src.width;
        view.height = src.height;
        view.channels = 4;
        view.mip_levels = 1;
        view.byte_size = storage->size();
        view.data = storage->data();
        e->texViews[slot] = view;
        e->texValid[slot] = true;
    };

    bool baseColorAllOpaque = true;
    for (const auto& m : asset.materials) {
        if (m.baseColorTexture == selectedBaseTex && m.alphaMode != "OPAQUE") {
            baseColorAllOpaque = false;
            break;
        }
    }
    installRgbaSlot(AF_TEX_BASE_COLOR, selectedBaseTex, &e->textures.baseColor, baseColorAllOpaque);
    installRgbaSlot(AF_TEX_NORMAL, selectedNormalTex, &e->textures.normal, false);
    installRgbaSlot(AF_TEX_METALLIC_ROUGHNESS, selectedMrTex, &e->textures.metallicRoughness, false);

    if (selectedAoTex >= 0 && static_cast<size_t>(selectedAoTex) < asset.textures.size()) {
        const ImportedTexture& src = asset.textures[static_cast<size_t>(selectedAoTex)];
        if (!src.rgba.empty() && src.width > 0 && src.height > 0) {
            const size_t pixels = static_cast<size_t>(src.width) * static_cast<size_t>(src.height);
            e->textures.occlusion.resize(pixels);
            for (size_t p = 0; p < pixels; ++p) e->textures.occlusion[p] = src.rgba[p * 4u];
            if (e->textures.width <= 0) {
                e->textures.width = src.width;
                e->textures.height = src.height;
            }
            af_texture view{};
            view.width = src.width;
            view.height = src.height;
            view.channels = 1;
            view.mip_levels = 1;
            view.byte_size = e->textures.occlusion.size();
            view.data = e->textures.occlusion.data();
            e->texViews[AF_TEX_OCCLUSION] = view;
            e->texValid[AF_TEX_OCCLUSION] = true;
        }
    }

    /* The skeleton: adopted when it is this engine's rig, and said out loud when it is not. */
    const bool rigged = adoptImportedRig(e, asset);
    if (!rigged && !asset.skins.empty() && !asset.nodes.empty()) {
        /* Foreign skinned GLBs whose skeleton is not driven render in bind pose; bake any
           non-identity mesh-node world transform so scaled/rotated assets stand upright. */
        std::vector<Mat4> poolWorld(asset.pools.size(), Mat4::identity());
        std::vector<bool> poolAssigned(asset.pools.size(), false);
        for (const auto& prim : asset.primitives) {
            if (prim.pool < 0 || static_cast<size_t>(prim.pool) >= asset.pools.size()) continue;
            if (prim.node < 0 || static_cast<size_t>(prim.node) >= asset.nodes.size()) continue;
            if (!poolAssigned[static_cast<size_t>(prim.pool)]) {
                poolWorld[static_cast<size_t>(prim.pool)] = asset.nodes[static_cast<size_t>(prim.node)].world;
                poolAssigned[static_cast<size_t>(prim.pool)] = true;
            }
        }
        bool anyTransformed = false;
        const Mat4 id = Mat4::identity();
        for (size_t p = 0; p < asset.pools.size(); ++p) {
            if (!poolAssigned[p]) continue;
            const Mat4& w = poolWorld[p];
            bool isIdentity = true;
            for (int k = 0; k < 16; ++k) {
                if (std::fabs(w.m[k] - id.m[k]) > 1e-6f) { isIdentity = false; break; }
            }
            if (!isIdentity) {
                const size_t base = poolBase[p];
                const size_t cnt = asset.pools[p].size();
                for (size_t vi = 0; vi < cnt && base + vi < e->verts.size(); ++vi) {
                    applyNodeWorldToVertex(w, &e->verts[base + vi]);
                }
                anyTransformed = true;
            }
        }
        if (anyTransformed) {
            e->vertsRest = e->verts;
            for (auto& sm : e->submeshes) {
                Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
                const size_t ib = static_cast<size_t>(std::max(0, sm.index_offset));
                const size_t ic = static_cast<size_t>(std::max(0, sm.index_count));
                for (size_t k = ib; k < ib + ic && k < e->indices.size(); ++k) {
                    const af_vertex& v = e->verts[e->indices[k]];
                    mn.x = std::min(mn.x, v.pos[0]); mn.y = std::min(mn.y, v.pos[1]); mn.z = std::min(mn.z, v.pos[2]);
                    mx.x = std::max(mx.x, v.pos[0]); mx.y = std::max(mx.y, v.pos[1]); mx.z = std::max(mx.z, v.pos[2]);
                }
                if (mn.x > mx.x) { mn = Vec3(0.0f, 0.0f, 0.0f); mx = mn; }
                sm.bounds_min[0] = mn.x; sm.bounds_min[1] = mn.y; sm.bounds_min[2] = mn.z;
                sm.bounds_max[0] = mx.x; sm.bounds_max[1] = mx.y; sm.bounds_max[2] = mx.z;
            }
        }
    }
    e->stage = AF_STAGE_DONE;
    e->dirty = 0;
    if (!rigged) {
        if (!asset.skins.empty()) {
            e->log(AF_LOG_WARN, "import: file contains a skeleton that this engine cannot pose; the model is static");
        }
        if (!asset.animations.empty()) {
            e->log(AF_LOG_WARN, "import: file contains animation clips that are not applied (no usable skeleton)");
        }
    }
    if (!asset.warnings.empty()) {
        e->log(AF_LOG_WARN, std::string("import: ") + asset.warnings.front().what + " - " +
                                asset.warnings.front().detail);
    }
    {
        char msg[256];
        std::snprintf(msg, sizeof(msg),
                      "imported %zu vertices, %zu triangles, %zu submeshes, %zu materials",
                      e->verts.size(), e->indices.size() / 3, e->submeshes.size(), e->materials.size());
        e->log(AF_LOG_INFO, msg);
    }
    updateStats(e);
    return static_cast<int32_t>(AF_OK);
}

} // namespace

int32_t af_engine_import_glb_from_memory(af_engine* engine, const uint8_t* bytes, size_t size) {
    return guard(engine, "import_glb_from_memory", [&]() {
        return importIntoEngine(engine, bytes, size);
    });
}

int32_t af_engine_load_afhuman_kit_from_memory(af_engine* engine, const uint8_t* bytes, size_t size) {
    return guard(engine, "load_afhuman_kit_from_memory", [&]() {
        if (!bytes || size == 0) {
            engine->lastError = "AFHKIT01: null or empty bundle";
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        HumanKitAsset decoded;
        std::string decodeError;
        if (!loadAfHumanKit(bytes, size, &decoded, &decodeError)) {
            engine->lastError = decodeError.empty() ? "AFHKIT01: bundle decode failed" : decodeError;
            return decodeError.find("out of memory") != std::string::npos
                ? static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY)
                : static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }

        /* Prepare every allocating copy before replacing the live engine state. */
        Mesh bindMesh = std::move(decoded.mesh);
        Mesh posedMesh = bindMesh;
        std::vector<af_vertex> restVertices = std::move(decoded.vertices);
        std::vector<af_vertex> posedVertices = restVertices;
        std::vector<uint32_t> kitIndices = std::move(decoded.indices);
        std::vector<af_submesh> kitSubmeshes = std::move(decoded.submeshes);
        std::vector<af_material> kitMaterials = std::move(decoded.materials);
        std::vector<KitMorphTarget> kitMorphs = std::move(decoded.morphTargets);
        std::vector<float> kitWeights(kitMorphs.size(), 0.0f);
        std::vector<float> nativeWeights(kBlendshapeCount, 0.0f);
        std::vector<int32_t> kitFaceIndices(static_cast<size_t>(kBlendshapeCount), -1);
        for (size_t targetIndex = 0; targetIndex < kitMorphs.size(); ++targetIndex) {
            if (kitMorphs[targetIndex].category != "arkit") continue;
            int channel = -1;
            for (int candidate = 0; candidate < kBlendshapeCount; ++candidate) {
                if (kitMorphs[targetIndex].name == kBlendshapeNames[candidate]) {
                    channel = candidate;
                    break;
                }
            }
            if (channel < 0 || kitFaceIndices[static_cast<size_t>(channel)] >= 0) {
                engine->lastError = "AFHKIT01: ARKit morph names do not uniquely match the engine's 52 face channels";
                return static_cast<int32_t>(AF_ERR_INVALID_ARG);
            }
            kitFaceIndices[static_cast<size_t>(channel)] = static_cast<int32_t>(targetIndex);
        }
        if (std::find(kitFaceIndices.begin(), kitFaceIndices.end(), -1) != kitFaceIndices.end()) {
            engine->lastError = "AFHKIT01: one or more engine face channels are missing from the ARKit morph table";
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        std::vector<uint32_t> baseMap = std::move(decoded.baseVertexForRender);
        std::vector<float> poseQuats(static_cast<size_t>(decoded.rig.jointCount()) * 4u, 0.0f);
        std::vector<float> poseOffsets(static_cast<size_t>(decoded.rig.jointCount()) * 3u, 0.0f);
        for (size_t j = 0; j < static_cast<size_t>(decoded.rig.jointCount()); ++j) {
            poseQuats[j * 4u + 3u] = 1.0f;
        }

        engine->field.reset();
        engine->mesh = std::move(posedMesh);
        engine->restMesh = std::move(bindMesh);
        engine->layout = UVLayout();
        engine->textures = TextureSet();
        engine->rig = std::move(decoded.rig);
        engine->verts = std::move(posedVertices);
        engine->vertsRest = std::move(restVertices);
        engine->indices = std::move(kitIndices);
        engine->submeshes = std::move(kitSubmeshes);
        engine->materials = std::move(kitMaterials);
        engine->importedMaterials.clear();
        engine->importedTextures.clear();
        engine->kitMorphTargets = std::move(kitMorphs);
        engine->kitMorphWeights = std::move(kitWeights);
        engine->kitFaceMorphIndices = std::move(kitFaceIndices);
        engine->kitBaseVertexForRender = std::move(baseMap);
        engine->kitBaseVertexCount = decoded.baseVertexCount;
        engine->humanKitLoaded = true;
        engine->poseQuats = std::move(poseQuats);
        engine->poseOffsets = std::move(poseOffsets);
        engine->blendWeights = std::move(nativeWeights);
        engine->clipCache.clear();
        engine->clipOffsetCache.clear();
        engine->clipFrameCount.clear();
        engine->animations.clear();
        engine->deformed.clear();
        engine->glbBytes.clear();
        engine->metrics = BodyMetrics();
        engine->peakFieldBytes = 0;
        engine->tFit = engine->tGeometry = engine->tUv = engine->tTex = engine->tRig = engine->tExport = 0.0;
        engine->geometryReady = true;
        engine->importedRig = true;
        engine->stats.blendshape_count = static_cast<int32_t>(engine->kitMorphTargets.size());
        for (int slot = 0; slot < AF_TEX_COUNT; ++slot) {
            engine->texViews[slot] = af_texture{};
            engine->texValid[slot] = false;
        }
        rebuildJointInfo(engine);
        rebuildJointMasks(engine);
        engine->stage = AF_STAGE_DONE;
        engine->dirty = 0;
        const int32_t poseRc = applyCurrentPose(engine);
        if (poseRc != AF_OK) {
            engine->lastError = "AFHKIT01: could not establish the bind pose";
            return poseRc;
        }
        updateStats(engine);
        char message[192];
        std::snprintf(message, sizeof(message),
                      "loaded AFHKIT01: %zu render vertices, %zu triangles, %d joints, %zu morph targets",
                      engine->verts.size(), engine->indices.size() / 3u, engine->rig.jointCount(),
                      engine->kitMorphTargets.size());
        engine->log(AF_LOG_INFO, message);
        return static_cast<int32_t>(AF_OK);
    });
}

int32_t af_engine_import_glb(af_engine* engine, const char* absolute_path) {
    return guard(engine, "import_glb", [&]() {
        if (!absolute_path || !*absolute_path) {
            engine->lastError = "import: no path";
            return static_cast<int32_t>(AF_ERR_INVALID_ARG);
        }
        std::FILE* f = std::fopen(absolute_path, "rb");
        if (!f) {
            engine->lastError = std::string("import: cannot open ") + absolute_path;
            return static_cast<int32_t>(AF_ERR_IO);
        }
        std::fseek(f, 0, SEEK_END);
        const long len = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (len <= 0) {
            std::fclose(f);
            engine->lastError = "import: empty file";
            return static_cast<int32_t>(AF_ERR_IO);
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(len));
        const size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
        std::fclose(f);
        if (got != bytes.size()) {
            engine->lastError = "import: short read";
            return static_cast<int32_t>(AF_ERR_IO);
        }
        return importIntoEngine(engine, bytes.data(), bytes.size());
    });
}

int32_t af_engine_autorig(af_engine* engine, af_autorig_report* out_report) {
    return guard(engine, "autorig", [&]() {
        if (!engine->geometryReady || engine->vertsRest.empty() || engine->indices.size() < 36) {
            engine->lastError = "autorig: no imported or generated mesh is loaded";
            return static_cast<int32_t>(AF_ERR_NOT_READY);
        }
        engine->stage = AF_STAGE_RIG;
        engine->progress(AF_STAGE_RIG, 0.1f, "detecting humanoid landmarks & fitting 71-joint skeleton");
        const float t0 = nowMs();

        std::vector<af_vertex> newRest = engine->vertsRest;
        std::vector<af_submesh> newSubmeshes = engine->submeshes;
        Rig newRig;
        af_autorig_report rep{};
        std::string err;
        if (!autoRigHumanoid(&newRest, engine->indices, &newSubmeshes, &newRig, &rep, &err)) {
            engine->lastError = err.empty() ? "autorig: skeleton fitting failed" : err;
            return static_cast<int32_t>(AF_ERR_UNSUPPORTED);
        }

        engine->vertsRest.swap(newRest);
        engine->verts = engine->vertsRest;
        engine->submeshes.swap(newSubmeshes);
        /* Clear procedural restMesh so CPU skinning and GLB export use the imported vertex/material path. */
        if (!engine->restMesh.positions.empty()) {
            engine->mesh = Mesh();
            engine->restMesh = Mesh();
        }
        engine->rig = std::move(newRig);
        engine->importedRig = true;

        const int n = engine->rig.jointCount();
        engine->poseQuats.assign(static_cast<size_t>(n) * 4, 0.0f);
        for (int j = 0; j < n; ++j) engine->poseQuats[static_cast<size_t>(j) * 4 + 3] = 1.0f;
        engine->poseOffsets.assign(static_cast<size_t>(n) * 3, 0.0f);
        engine->jointMatrices.assign(static_cast<size_t>(n) * 16, 0.0f);
        {
            std::vector<Quat> rest(static_cast<size_t>(n), Quat::identity());
            const std::vector<Mat4> world = engine->rig.computeWorld(rest);
            for (int j = 0; j < n; ++j) {
                std::memcpy(&engine->jointMatrices[static_cast<size_t>(j) * 16],
                            world[static_cast<size_t>(j)].m, 16 * sizeof(float));
            }
        }
        rebuildJointInfo(engine);
        engine->tRig = nowMs() - t0;

        const int32_t animRc = af_engine_bake_animation(engine);
        if (animRc != AF_OK) return animRc;

        rep.animation_count = static_cast<int32_t>(engine->animations.size());
        if (out_report) *out_report = rep;

        engine->stage = AF_STAGE_DONE;
        engine->dirty = 0;
        updateStats(engine);
        char msg[256];
        std::snprintf(msg, sizeof(msg),
                      "auto-rigged %s mesh: %d joints, %d animations, arm angles L=%.1f R=%.1f deg, scale %.3fx (%.0f ms)",
                      rep.pose_label, rep.joint_count, rep.animation_count,
                      rep.left_arm_angle_deg, rep.right_arm_angle_deg, rep.applied_scale, engine->tRig);
        engine->log(AF_LOG_INFO, msg);
        engine->progress(AF_STAGE_DONE, 1.0f, "humanoid auto-rig complete");
        return static_cast<int32_t>(AF_OK);
    });
}

void af_arena_free(void* ptr) {
    std::free(ptr);
}

/* ==============================================================================================
 * Diagnostics
 * ============================================================================================ */
const char* af_engine_last_error(const af_engine* engine) {
    if (!engine) return "null engine";
    return engine->lastError.empty() ? "" : engine->lastError.c_str();
}

const char* af_engine_version(void) { return AF_ENGINE_VERSION; }

const char* af_engine_region_name(int32_t region) { return regionLabel(region); }

int32_t af_engine_measure_face_morph_response(const af_engine* engine, int32_t channel,
                                               af_morph_response* out_response) {
    if (!engine || !out_response || channel < 0 || channel >= kBlendshapeCount) {
        return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    }
    std::memset(out_response, 0, sizeof(*out_response));
    const std::vector<af_vertex>& vertices = engine->vertsRest.empty() ? engine->verts : engine->vertsRest;
    if (vertices.empty() || vertices.size() > static_cast<size_t>(INT32_MAX)) {
        return static_cast<int32_t>(AF_ERR_NOT_READY);
    }

    try {
        std::vector<Vec3> displacements(vertices.size(), Vec3(0.0f, 0.0f, 0.0f));
        if (engine->humanKitLoaded) {
            if (engine->kitFaceMorphIndices.size() != static_cast<size_t>(kBlendshapeCount)) {
                return static_cast<int32_t>(AF_ERR_UNSUPPORTED);
            }
            const int32_t targetIndex = engine->kitFaceMorphIndices[static_cast<size_t>(channel)];
            if (targetIndex < 0 || static_cast<size_t>(targetIndex) >= engine->kitMorphTargets.size()) {
                return static_cast<int32_t>(AF_ERR_UNSUPPORTED);
            }
            for (const KitMorphDelta& delta : engine->kitMorphTargets[static_cast<size_t>(targetIndex)].deltas) {
                if (delta.vertex >= displacements.size() || !delta.delta.isFinite()) {
                    return static_cast<int32_t>(AF_ERR_INTERNAL);
                }
                displacements[delta.vertex] += delta.delta;
            }
        } else {
            const FaceRig& faceRig = engine->rig.faceRig();
            if (faceRig.kernels.empty()) return static_cast<int32_t>(AF_ERR_UNSUPPORTED);

            float weights[kBlendshapeCount] = {};
            weights[channel] = 1.0f;
            constexpr int32_t kMaxPackedKernels = 256; /* same active-kernel bound as FaceRig::packActive */
            float packedKernels[static_cast<size_t>(kMaxPackedKernels) * 16u] = {};
            float faceBox[8] = {};
            const int32_t kernelCount = faceRig.packActive(
                weights, kBlendshapeCount, packedKernels, kMaxPackedKernels, faceBox);
            if (kernelCount < 0 || kernelCount > kMaxPackedKernels) {
                return static_cast<int32_t>(AF_ERR_INTERNAL);
            }
            /* A valid rig with no kernel for this channel is an observed zero response. */
            if (kernelCount > 0) {
                for (size_t i = 0; i < vertices.size(); ++i) {
                    const af_vertex& vertex = vertices[i];
                    displacements[i] = FaceRig::evaluatePacked(
                        packedKernels, kernelCount, faceBox, Vec3(vertex.pos[0], vertex.pos[1], vertex.pos[2]));
                }
            }
        }

        double squaredDisplacementSum = 0.0;
        for (const Vec3& displacement : displacements) {
            if (!displacement.isFinite()) return static_cast<int32_t>(AF_ERR_INTERNAL);
            const double dx = displacement.x;
            const double dy = displacement.y;
            const double dz = displacement.z;
            const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!std::isfinite(distance)) return static_cast<int32_t>(AF_ERR_INTERNAL);
            if (distance > 1.0e-8) ++out_response->vertices_affected;
            out_response->max_displacement = std::max(out_response->max_displacement,
                                                       static_cast<float>(distance));
            squaredDisplacementSum += distance * distance;
        }
        out_response->vertices_tested = static_cast<int32_t>(vertices.size());
        out_response->rms_displacement = static_cast<float>(
            std::sqrt(squaredDisplacementSum / static_cast<double>(vertices.size())));
        return static_cast<int32_t>(AF_OK);
    } catch (const std::bad_alloc&) {
        std::memset(out_response, 0, sizeof(*out_response));
        return static_cast<int32_t>(AF_ERR_OUT_OF_MEMORY);
    } catch (...) {
        std::memset(out_response, 0, sizeof(*out_response));
        return static_cast<int32_t>(AF_ERR_INTERNAL);
    }
}

int32_t af_engine_validate_deformed_mesh(const af_engine* engine, char* out_report, int32_t capacity) {
    if (!engine) return static_cast<int32_t>(AF_ERR_INVALID_ARG);
    const af_vertex* vertices = af_engine_vertices(engine);
    const int32_t vertexCount = af_engine_vertex_count(engine);
    const int32_t jointCount = af_engine_joint_count(engine);
    const int32_t triangleCount = af_engine_index_count(engine) / 3;
    float boundsMin[3] = {INFINITY, INFINITY, INFINITY};
    float boundsMax[3] = {-INFINITY, -INFINITY, -INFINITY};
    int32_t firstBad = -1;
    int32_t firstBadSubmesh = -1;
    const char* reason = "";
    float badPos[3] = {0, 0, 0};
    float badWeights[4] = {0, 0, 0, 0};
    uint16_t badJoints[4] = {0, 0, 0, 0};

    if (!vertices || vertexCount <= 0 || jointCount <= 0) {
        reason = "missing_geometry_or_skeleton";
    } else {
        for (int32_t i = 0; i < vertexCount; ++i) {
            const af_vertex& v = vertices[i];
            const float sum = v.weights[0] + v.weights[1] + v.weights[2] + v.weights[3];
            const bool posFinite = std::isfinite(v.pos[0]) && std::isfinite(v.pos[1]) && std::isfinite(v.pos[2]);
            bool weightsValid = std::isfinite(sum) && sum >= 0.99f;
            bool jointsValid = true;
            for (int k = 0; k < 4; ++k) {
                weightsValid = weightsValid && std::isfinite(v.weights[k]) && v.weights[k] >= 0.0f;
                jointsValid = jointsValid && static_cast<int32_t>(v.joints[k]) < jointCount;
            }
            if (!posFinite || !weightsValid || !jointsValid) {
                if (firstBad < 0) {
                    firstBad = i;
                    reason = !posFinite ? "non_finite_position" : (!weightsValid ? "invalid_skin_weights" : "joint_index_out_of_range");
                    for (int k = 0; k < 3; ++k) badPos[k] = v.pos[k];
                    for (int k = 0; k < 4; ++k) { badWeights[k] = v.weights[k]; badJoints[k] = v.joints[k]; }
                }
            }
            if (posFinite) {
                for (int k = 0; k < 3; ++k) {
                    boundsMin[k] = std::min(boundsMin[k], v.pos[k]);
                    boundsMax[k] = std::max(boundsMax[k], v.pos[k]);
                }
            }
        }
    }

    if (firstBad < 0 && reason[0] == '\0') {
        const size_t indexCount = engine->indices.size();
        const size_t indexedVertexCount = engine->verts.size();
        bool anyIndexedSubmesh = false;
        for (size_t submeshIndex = 0; submeshIndex < engine->submeshes.size(); ++submeshIndex) {
            const af_submesh& sm = engine->submeshes[submeshIndex];
            if (sm.index_offset < 0 || sm.index_count < 0 ||
                static_cast<size_t>(sm.index_offset) > indexCount ||
                static_cast<size_t>(sm.index_count) > indexCount - static_cast<size_t>(sm.index_offset)) {
                firstBadSubmesh = static_cast<int32_t>(submeshIndex);
                reason = "invalid_submesh_index_range";
                break;
            }
            if (sm.index_count == 0) continue;
            anyIndexedSubmesh = true;
            if ((sm.index_count % 3) != 0) {
                firstBadSubmesh = static_cast<int32_t>(submeshIndex);
                reason = "submesh_index_count_not_triangles";
                break;
            }
            const int64_t vertexEnd = static_cast<int64_t>(sm.vertex_offset) +
                                      static_cast<int64_t>(sm.vertex_count);
            if (sm.vertex_offset < 0 || sm.vertex_count <= 0 ||
                vertexEnd > static_cast<int64_t>(indexedVertexCount)) {
                firstBadSubmesh = static_cast<int32_t>(submeshIndex);
                reason = "invalid_submesh_vertex_range";
                break;
            }

            float subMin[3] = {INFINITY, INFINITY, INFINITY};
            float subMax[3] = {-INFINITY, -INFINITY, -INFINITY};
            const size_t begin = static_cast<size_t>(sm.index_offset);
            const size_t end = begin + static_cast<size_t>(sm.index_count);
            for (size_t offset = begin; offset < end; ++offset) {
                const uint32_t vertexIndex = engine->indices[offset];
                if (vertexIndex >= indexedVertexCount ||
                    vertexIndex < static_cast<uint32_t>(sm.vertex_offset) ||
                    static_cast<int64_t>(vertexIndex) >= vertexEnd) {
                    firstBadSubmesh = static_cast<int32_t>(submeshIndex);
                    reason = "submesh_index_outside_vertex_range";
                    break;
                }
                const af_vertex& vertex = vertices[vertexIndex];
                for (int axis = 0; axis < 3; ++axis) {
                    subMin[axis] = std::min(subMin[axis], vertex.pos[axis]);
                    subMax[axis] = std::max(subMax[axis], vertex.pos[axis]);
                }
            }
            if (firstBadSubmesh >= 0) break;

            constexpr float kBoundsTolerance = 1.0e-4f;
            for (int axis = 0; axis < 3; ++axis) {
                if (!std::isfinite(sm.bounds_min[axis]) || !std::isfinite(sm.bounds_max[axis]) ||
                    sm.bounds_min[axis] > sm.bounds_max[axis] ||
                    sm.bounds_min[axis] > subMin[axis] + kBoundsTolerance ||
                    sm.bounds_max[axis] < subMax[axis] - kBoundsTolerance) {
                    firstBadSubmesh = static_cast<int32_t>(submeshIndex);
                    reason = "submesh_bounds_do_not_contain_deformed_vertices";
                    break;
                }
            }
            if (firstBadSubmesh >= 0) break;
        }
        if (!anyIndexedSubmesh && firstBadSubmesh < 0) {
            firstBadSubmesh = 0;
            reason = "no_indexed_submeshes";
        }
    }

    const float height = std::isfinite(boundsMin[1]) && std::isfinite(boundsMax[1])
        ? boundsMax[1] - boundsMin[1] : 0.0f;
    const bool boundsValid = std::isfinite(height) && height >= 0.5f && height <= 3.0f;
    if (firstBad < 0 && !boundsValid) reason = "height_out_of_range";
    const bool valid = vertexCount > 0 && jointCount > 0 && firstBad < 0 && firstBadSubmesh < 0 && boundsValid;
    if (out_report && capacity > 0) {
        std::snprintf(out_report, static_cast<size_t>(capacity),
            "valid=%d reason=%s vertex=%d submesh=%d vertices=%d triangles=%d joints=%d height_m=%.6f bounds_min=(%.6f,%.6f,%.6f) bounds_max=(%.6f,%.6f,%.6f) POS=(%.6f,%.6f,%.6f) WEIGHTS=(%.6f,%.6f,%.6f,%.6f) JOINTS=(%u,%u,%u,%u)",
            valid ? 1 : 0, reason, firstBad, firstBadSubmesh, vertexCount, triangleCount, jointCount, height,
            boundsMin[0], boundsMin[1], boundsMin[2], boundsMax[0], boundsMax[1], boundsMax[2],
            badPos[0], badPos[1], badPos[2], badWeights[0], badWeights[1], badWeights[2], badWeights[3],
            static_cast<unsigned>(badJoints[0]), static_cast<unsigned>(badJoints[1]),
            static_cast<unsigned>(badJoints[2]), static_cast<unsigned>(badJoints[3]));
    }
    return valid ? static_cast<int32_t>(AF_OK) : static_cast<int32_t>(AF_ERR_INTERNAL);
}

} /* extern "C" */


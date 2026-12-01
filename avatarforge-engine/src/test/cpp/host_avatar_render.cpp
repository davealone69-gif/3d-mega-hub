/*
 * host_avatar_render - look at what the engine holds, without a phone.
 *
 * Loads a GLB through the engine's own importer (the same af_engine_import_glb the Android app
 * calls), prints what the engine kept of it, and draws the engine's buffers with a small software
 * rasteriser. It exists because "the file exported and the importer returned OK" says nothing
 * about what an avatar looks like, and the only other way to find out was to install an APK.
 *
 * This is NOT the app's renderer: no shadows, no image-based lighting, no tone mapping. It shows
 * geometry, material regions and the baked base-colour texture - enough to see a torn eyelid or a
 * shirt baked as skin. Evidence from it must be labelled "host software render".
 *
 *   af_host_render --glb avatar.glb --report [--joints]
 *   af_host_render --glb avatar.glb --out sheet.png --height 900 \
 *        --tile 0,0.90,1.90 --tile 90,0.90,1.90 --tile 180,0.90,1.90 --tile 0,1.60,0.34
 *   af_host_render --glb avatar.glb --clip 3 --time 0.4 --out walk.png --tile 35,0.90,1.90
 *   af_host_render --generate --hair 5 --outfit 3 --footwear 2 --out preset.png --tile 0,0.90,1.90
 *        (generates with the given presets - numbers as in afcore.h - and draws the result
 *         straight from the generator's buffers; add --draft for the coarse test quality)
 *
 *   --tile yaw,centreY,extent[,centreX[,centreZ]]   one view; repeat for a sheet (joined left to right)
 *   --mode lit|clay|region|normal                   default lit
 *   --aspect w/h of each tile (default 0.5)   --height pixels (default 800)   --pitch degrees
 *   --clip N --time seconds                         pose with a library clip before drawing
 *                                                   (needs a rig: generated avatars, or AvatarForge GLBs)
 */
#include "afcore.h"
#include "af_png.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct V3 { float x, y, z; };
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline V3 norm(V3 a) { const float l = std::sqrt(dot(a, a)); return l > 1e-20f ? a * (1.0f / l) : V3{0, 1, 0}; }

struct Tile { float yaw = 0, cy = 0.9f, extent = 1.9f, cx = 0, cz = 0; };

const float kRegionColour[16][3] = {
    {0.96f, 0.80f, 0.72f}, {0.30f, 0.62f, 0.95f}, {0.20f, 0.85f, 0.55f}, {0.92f, 0.36f, 0.42f},
    {0.98f, 0.96f, 0.90f}, {0.85f, 0.45f, 0.50f}, {0.42f, 0.28f, 0.16f}, {0.18f, 0.14f, 0.12f},
    {0.95f, 0.88f, 0.84f}, {0.72f, 0.72f, 0.74f}, {0.30f, 0.38f, 0.66f}, {0.50f, 0.40f, 0.30f},
    {0.80f, 0.74f, 0.42f}, {0.60f, 0.30f, 0.70f}, {0.35f, 0.70f, 0.70f}, {0.9f, 0.9f, 0.2f}};

inline float toLinear(float c) { return std::pow(std::max(c, 0.0f), 2.2f); }
inline float toSrgb(float c) { return std::pow(std::min(std::max(c, 0.0f), 1.0f), 1.0f / 2.2f); }
inline float clamp01(float v) { return std::min(std::max(v, 0.0f), 1.0f); }
inline float smoothstep01(float e0, float e1, float x) {
    const float t = clamp01((x - e0) / std::max(e1 - e0, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}
inline float acesChannel(float x) {
    x = std::max(0.0f, x);
    return clamp01((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f));
}

struct PbrMaps {
    const af_texture* base = nullptr;
    const af_texture* normal = nullptr;
    const af_texture* mr = nullptr;
    const af_texture* ao = nullptr;
    const af_texture* sss = nullptr;
};

inline void sampleBilinear(const af_texture* tex, float u, float v, bool srgbDecode, float out[4]) {
    if (!tex || !tex->data || tex->width <= 0 || tex->height <= 0 || tex->channels <= 0) return;
    const float fu = clamp01(u) * static_cast<float>(tex->width) - 0.5f;
    const float fv = clamp01(v) * static_cast<float>(tex->height) - 0.5f;
    const int x0 = std::min(std::max(static_cast<int>(std::floor(fu)), 0), tex->width - 1);
    const int y0 = std::min(std::max(static_cast<int>(std::floor(fv)), 0), tex->height - 1);
    const int x1 = std::min(x0 + 1, tex->width - 1);
    const int y1 = std::min(y0 + 1, tex->height - 1);
    const float fx = clamp01(fu - static_cast<float>(x0));
    const float fy = clamp01(fv - static_cast<float>(y0));
    const int ch = tex->channels;
    for (int c = 0; c < std::min(4, ch); ++c) {
        const auto rd = [&](int xx, int yy) {
            const float raw = static_cast<float>(tex->data[(static_cast<size_t>(yy) * tex->width + xx) * ch + c]) / 255.0f;
            return (srgbDecode && c < 3) ? toLinear(raw) : raw;
        };
        out[c] = (rd(x0, y0) * (1.0f - fx) + rd(x1, y0) * fx) * (1.0f - fy) +
                 (rd(x0, y1) * (1.0f - fx) + rd(x1, y1) * fx) * fy;
    }
}

inline float lerp1(float a, float b, float t) { return a + (b - a) * t; }

/* Procedural studio softbox environment reflection for metals, glossy leather, satin, and eyes. */
inline V3 evalStudioEnv(V3 R, V3 right, V3 up, V3 back, float rough) {
    const float upAmt = clamp01(R.y * 0.5f + 0.5f);
    V3 env = V3{0.035f, 0.040f, 0.055f} * (1.0f - upAmt) + V3{0.19f, 0.22f, 0.29f} * upAmt;
    const V3 softboxA = norm(right * -0.42f + up * 0.62f + back * 0.66f);
    const V3 softboxB = norm(right *  0.75f + up * 0.25f + back * 0.60f);
    const V3 rimStrip = norm(right *  0.28f + up * 0.48f + back * -0.83f);
    const float sharpness = lerp1(28.0f, 2.2f, clamp01(rough));
    const float gain = lerp1(1.15f, 0.28f, clamp01(rough));
    env = env + V3{1.15f, 1.08f, 1.02f} * (std::pow(std::max(0.0f, dot(R, softboxA)), sharpness) * gain);
    env = env + V3{0.55f, 0.64f, 0.80f} * (std::pow(std::max(0.0f, dot(R, softboxB)), sharpness * 0.7f) * gain * 0.65f);
    env = env + V3{0.75f, 0.82f, 0.98f} * (std::pow(std::max(0.0f, dot(R, rimStrip)), sharpness * 0.8f) * gain * 0.55f);
    return env;
}

inline V3 evalCookTorrance(V3 N, V3 V, V3 L, V3 lightCol, V3 baseCol, float metallic, float rough) {
    const float NdotL = std::max(0.0f, dot(N, L));
    const float NdotV = std::max(1e-4f, dot(N, V));
    if (NdotL <= 0.0f) return V3{0, 0, 0};
    const V3 H = norm(V + L);
    const float NdotH = std::max(0.0f, dot(N, H));
    const float VdotH = std::max(0.0f, dot(V, H));
    const float a = std::max(0.045f, rough * rough);
    const float a2 = a * a;
    const float denom = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
    const float D = a2 / std::max(1e-6f, 3.14159265f * denom * denom);
    const float k = (rough + 1.0f) * (rough + 1.0f) * 0.125f;
    const float G = (NdotV / (NdotV * (1.0f - k) + k)) * (NdotL / (NdotL * (1.0f - k) + k));
    const V3 F0 = V3{0.04f, 0.04f, 0.04f} * (1.0f - metallic) + baseCol * metallic;
    const float fPow = std::pow(1.0f - VdotH, 5.0f);
    const V3 F{F0.x + (1.0f - F0.x) * fPow, F0.y + (1.0f - F0.y) * fPow, F0.z + (1.0f - F0.z) * fPow};
    const V3 spec = F * (D * G / std::max(1e-4f, 4.0f * NdotV * NdotL));
    const V3 kD{(1.0f - F.x) * (1.0f - metallic), (1.0f - F.y) * (1.0f - metallic), (1.0f - F.z) * (1.0f - metallic)};
    const V3 diff{kD.x * baseCol.x / 3.14159265f, kD.y * baseCol.y / 3.14159265f, kD.z * baseCol.z / 3.14159265f};
    return V3{(diff.x + spec.x) * lightCol.x * NdotL,
              (diff.y + spec.y) * lightCol.y * NdotL,
              (diff.z + spec.z) * lightCol.z * NdotL};
}

void renderTile(const af_vertex* verts, const uint32_t* idx, const af_submesh* subs, int subCount,
                const af_material* mats, int matCount, const PbrMaps& maps, const Tile& t,
                const std::string& mode, float pitchDeg, int w, int h, int ss, std::vector<float>* rgbOut) {
    ss = std::max(1, std::min(4, ss));
    const int W = w * ss, H = h * ss;
    std::vector<float> depth(static_cast<size_t>(W) * H, 1e30f);
    std::vector<float> col(static_cast<size_t>(W) * H * 3);
    /* Subtle radial studio portrait backdrop so dark hair, goth leather, and obsidian armor pop cleanly! */
    for (int py = 0; py < H; ++py) {
        const float ny = (static_cast<float>(py) / static_cast<float>(std::max(1, H - 1))) * 2.0f - 1.0f;
        for (int px = 0; px < W; ++px) {
            const float nx = (static_cast<float>(px) / static_cast<float>(std::max(1, W - 1))) * 2.0f - 1.0f;
            const float r2 = nx * nx * 0.85f + (ny + 0.10f) * (ny + 0.10f) * 0.70f;
            const float glow = std::exp(-r2 * 1.25f);
            const size_t o = (static_cast<size_t>(py) * W + px) * 3;
            col[o + 0] = 0.006f + 0.020f * glow;
            col[o + 1] = 0.009f + 0.025f * glow;
            col[o + 2] = 0.017f + 0.038f * glow;
        }
    }

    /* Camera: yaw 0 looks at the avatar's front (the avatar faces -Z), turning to its left as yaw grows. */
    const float yaw = t.yaw * 3.14159265f / 180.0f, pitch = pitchDeg * 3.14159265f / 180.0f;
    const float fov = 20.0f * 3.14159265f / 180.0f;
    const float dist = (t.extent * 0.5f) / std::tan(fov * 0.5f);
    const V3 centre{t.cx, t.cy, t.cz};
    const V3 back = norm(V3{-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)});
    const V3 eye = centre + back * dist;
    const V3 fwd = back * -1.0f;
    const V3 right = norm(cross(fwd, V3{0, 1, 0}));
    const V3 up = cross(right, fwd);
    const float focal = (static_cast<float>(H) * 0.5f) / std::tan(fov * 0.5f);

    /* 3-point cinema portrait lighting rig: warm key, cool fill, crisp studio rim kicker. */
    const V3 keyDir  = norm(right * -0.44f + up * 0.52f + back * 0.73f);
    const V3 fillDir = norm(right *  0.78f + up * 0.14f + back * 0.61f);
    const V3 rimDir  = norm(right *  0.34f + up * 0.42f + back * -0.84f);
    const V3 keyCol  = V3{2.45f, 2.34f, 2.24f};
    const V3 fillCol = V3{0.68f, 0.76f, 0.92f};
    const V3 rimCol  = V3{1.15f, 1.24f, 1.48f};

    /* Pass 0: opaque surfaces + solid hair-card cores.
       Pass 1: wispy hair-card fringes (soft alpha) + corneal tear-film catchlights. */
    const int passCount = (mode == "lit") ? 2 : 1;
    for (int pass = 0; pass < passCount; ++pass) {
    const bool transparentPass = (pass == 1);
    for (int s = 0; s < subCount; ++s) {
        const af_submesh& sm = subs[s];
        const af_material* m = (sm.material_index >= 0 && sm.material_index < matCount) ? &mats[sm.material_index] : nullptr;
        const float factorAlpha = m ? m->base_color_factor[3] : 1.0f;
        const bool isCornea = (sm.region == 13 || sm.region == 14 || factorAlpha < 0.99f);
        const bool isHairCard = (sm.region == 15);
        if (mode == "lit") {
            if (!transparentPass && isCornea) continue;
            if (transparentPass && !isCornea && !isHairCard) continue;
        }
        const bool hasBaseTex = mode == "lit" && m && m->has_base_color_tex && maps.base && maps.base->data && maps.base->width > 0;
        const bool hasNormTex = mode == "lit" && m && m->has_normal_tex && maps.normal && maps.normal->data && maps.normal->width > 0;
        const bool hasMrTex   = mode == "lit" && m && m->has_mr_tex && maps.mr && maps.mr->data && maps.mr->width > 0;
        const bool hasAoTex   = mode == "lit" && m && m->has_ao_tex && maps.ao && maps.ao->data && maps.ao->width > 0;
        const bool hasSssTex  = mode == "lit" && maps.sss && maps.sss->data && maps.sss->width > 0;

        for (int i = sm.index_offset; i + 2 < sm.index_offset + sm.index_count; i += 3) {
            const af_vertex* v[3] = {&verts[idx[i]], &verts[idx[i + 1]], &verts[idx[i + 2]]};
            float sx[3], sy[3], iz[3];
            bool behind = false;
            for (int k = 0; k < 3; ++k) {
                const V3 p = V3{v[k]->pos[0], v[k]->pos[1], v[k]->pos[2]} - eye;
                const float z = dot(p, fwd);
                if (z < 0.05f) { behind = true; break; }
                sx[k] = static_cast<float>(W) * 0.5f + dot(p, right) / z * focal;
                sy[k] = static_cast<float>(H) * 0.5f - dot(p, up) / z * focal;
                iz[k] = 1.0f / z;
            }
            if (behind) continue;
            const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
            if (std::fabs(area) < 1e-9f) continue;
            const int x0 = std::max(0, static_cast<int>(std::floor(std::min({sx[0], sx[1], sx[2]}))));
            const int x1 = std::min(W - 1, static_cast<int>(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(std::min({sy[0], sy[1], sy[2]}))));
            const int y1 = std::min(H - 1, static_cast<int>(std::ceil(std::max({sy[0], sy[1], sy[2]}))));
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                    const float b0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
                    const float b1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
                    const float b2 = 1.0f - b0 - b1;
                    if (b0 < 0.0f || b1 < 0.0f || b2 < 0.0f) continue;
                    const float invz = b0 * iz[0] + b1 * iz[1] + b2 * iz[2];
                    const float z = 1.0f / invz;
                    const size_t o = static_cast<size_t>(y) * W + x;
                    if (z >= depth[o]) continue;

                    const float w0 = b0 * iz[0] * z, w1 = b1 * iz[1] * z, w2 = b2 * iz[2] * z;
                    const V3 worldPos{
                        v[0]->pos[0] * w0 + v[1]->pos[0] * w1 + v[2]->pos[0] * w2,
                        v[0]->pos[1] * w0 + v[1]->pos[1] * w1 + v[2]->pos[1] * w2,
                        v[0]->pos[2] * w0 + v[1]->pos[2] * w1 + v[2]->pos[2] * w2
                    };
                    const V3 viewDir = norm(eye - worldPos);
                    V3 n = norm(V3{v[0]->normal[0] * w0 + v[1]->normal[0] * w1 + v[2]->normal[0] * w2,
                                   v[0]->normal[1] * w0 + v[1]->normal[1] * w1 + v[2]->normal[1] * w2,
                                   v[0]->normal[2] * w0 + v[1]->normal[2] * w1 + v[2]->normal[2] * w2});
                    float flipSign = 1.0f;
                    if (dot(n, viewDir) < 0.0f) { n = n * -1.0f; flipSign = -1.0f; }

                    if (mode == "region") {
                        depth[o] = z;
                        const int r = (sm.region >= 0 && sm.region < 16) ? sm.region : 15;
                        const float lgt = 0.30f + 0.70f * std::max(0.0f, dot(n, keyDir));
                        for (int c = 0; c < 3; ++c) col[o * 3 + c] = toLinear(kRegionColour[r][c]) * lgt;
                        continue;
                    }
                    if (mode == "normal") {
                        depth[o] = z;
                        col[o * 3 + 0] = n.x * 0.5f + 0.5f;
                        col[o * 3 + 1] = n.y * 0.5f + 0.5f;
                        col[o * 3 + 2] = n.z * 0.5f + 0.5f;
                        continue;
                    }
                    if (mode == "clay") {
                        depth[o] = z;
                        const float hemi = 0.24f + 0.10f * (n.y * 0.5f + 0.5f);
                        const float lgt = hemi + 0.78f * std::max(0.0f, dot(n, keyDir)) + 0.22f * std::max(0.0f, dot(n, fillDir));
                        col[o * 3 + 0] = 0.62f * lgt; col[o * 3 + 1] = 0.62f * lgt; col[o * 3 + 2] = 0.62f * lgt;
                        continue;
                    }

                    /* Full 5-map PBR Studio Portrait Shading (mode == "lit"). */
                    const float u = v[0]->uv[0] * w0 + v[1]->uv[0] * w1 + v[2]->uv[0] * w2;
                    const float tv = v[0]->uv[1] * w0 + v[1]->uv[1] * w1 + v[2]->uv[1] * w2;
                    V3 baseCol{m ? m->base_color_factor[0] : 0.62f,
                               m ? m->base_color_factor[1] : 0.62f,
                               m ? m->base_color_factor[2] : 0.62f};
                    float texAlpha = 1.0f;
                    if (hasBaseTex) {
                        float bc[4] = {1, 1, 1, 1};
                        sampleBilinear(maps.base, u, tv, true, bc);
                        baseCol.x *= bc[0]; baseCol.y *= bc[1]; baseCol.z *= bc[2];
                        texAlpha = bc[3];
                    }

                    if (isHairCard) {
                        if (!transparentPass && texAlpha < 0.52f) continue;
                        if (transparentPass && (texAlpha >= 0.52f || texAlpha < 0.08f)) continue;
                    }

                    if (hasNormTex && !isCornea) {
                        float nm[4] = {0.5f, 0.5f, 1.0f, 1.0f};
                        sampleBilinear(maps.normal, u, tv, false, nm);
                        V3 T = V3{v[0]->tangent[0] * w0 + v[1]->tangent[0] * w1 + v[2]->tangent[0] * w2,
                                  v[0]->tangent[1] * w0 + v[1]->tangent[1] * w1 + v[2]->tangent[1] * w2,
                                  v[0]->tangent[2] * w0 + v[1]->tangent[2] * w1 + v[2]->tangent[2] * w2};
                        T = T - n * dot(n, T);
                        if (dot(T, T) > 1e-8f) {
                            T = norm(T);
                            const float tw = (v[0]->tangent[3] * w0 + v[1]->tangent[3] * w1 + v[2]->tangent[3] * w2) >= 0.0f ? 1.0f : -1.0f;
                            const V3 B = cross(n, T) * (tw * flipSign);
                            const float nx = (nm[0] * 2.0f - 1.0f) * 0.92f;
                            const float ny = (nm[1] * 2.0f - 1.0f) * 0.92f;
                            const float nz = std::max(0.15f, nm[2] * 2.0f - 1.0f);
                            n = norm(T * nx + B * ny + n * nz);
                        }
                    }

                    float rough = m ? m->roughness : 0.50f;
                    float metallic = m ? m->metallic : 0.0f;
                    if (hasMrTex) {
                        float mr[4] = {1.0f, rough, metallic, 1.0f};
                        sampleBilinear(maps.mr, u, tv, false, mr);
                        rough = clamp01(mr[1]);
                        metallic = clamp01(mr[2]);
                    }
                    float occ = 1.0f;
                    if (hasAoTex) {
                        float ao[4] = {1, 1, 1, 1};
                        sampleBilinear(maps.ao, u, tv, false, ao);
                        occ = clamp01(ao[0]);
                    }
                    float scatter = 0.0f;
                    if (hasSssTex) {
                        float ssTex[4] = {0, 0, 0, 1};
                        sampleBilinear(maps.sss, u, tv, false, ssTex);
                        scatter = clamp01(ssTex[1]);
                    }

                    if (isCornea && transparentPass) {
                        /* Corneal tear-film pass: dual softbox specular catchlights + Schlick Fresnel. */
                        const V3 halfKey = norm(keyDir + viewDir);
                        const V3 halfFill = norm(fillDir + viewDir);
                        const float specKey = std::pow(std::max(0.0f, dot(n, halfKey)), 240.0f) * 1.65f;
                        const float specFill = std::pow(std::max(0.0f, dot(n, halfFill)), 140.0f) * 0.38f;
                        const float ndv = std::max(0.0f, dot(n, viewDir));
                        const float fresnel = 0.02f + 0.18f * std::pow(1.0f - ndv, 5.0f);
                        const float alpha = std::min(1.0f, factorAlpha + fresnel);
                        for (int c = 0; c < 3; ++c) {
                            const float baseC = (c == 0) ? baseCol.x : ((c == 1) ? baseCol.y : baseCol.z);
                            col[o * 3 + c] = col[o * 3 + c] * (1.0f - alpha) + baseC * alpha + specKey + specFill;
                        }
                        continue;
                    }

                    /* Evaluate Cook-Torrance GGX for Key, Fill, and Rim studio lights! */
                    V3 lit = evalCookTorrance(n, viewDir, keyDir,  keyCol,  baseCol, metallic, rough) +
                             evalCookTorrance(n, viewDir, fillDir, fillCol * (0.55f + 0.45f * occ), baseCol, metallic, rough) +
                             evalCookTorrance(n, viewDir, rimDir,  rimCol  * (0.45f + 0.55f * occ), baseCol, metallic, rough);

                    /* Subsurface dermal wrap scattering across the key/fill light terminators! */
                    if (scatter > 0.02f && metallic < 0.2f) {
                        const float ndl = dot(n, keyDir);
                        const float wrap = smoothstep01(-0.55f, 0.35f, ndl) * (1.0f - smoothstep01(0.05f, 0.65f, ndl));
                        const float backTrans = std::pow(clamp01(dot(viewDir * -1.0f, rimDir) * 0.5f + 0.5f), 3.0f) * 0.35f;
                        const V3 sssTint{baseCol.x * 1.32f + 0.045f, baseCol.y * 0.72f + 0.010f, baseCol.z * 0.58f + 0.008f};
                        const float sssAmt = scatter * (0.52f * wrap + 0.25f * backTrans) * (0.50f + 0.50f * occ);
                        lit = lit + V3{sssTint.x * keyCol.x * 0.42f * sssAmt,
                                       sssTint.y * keyCol.y * 0.42f * sssAmt,
                                       sssTint.z * keyCol.z * 0.42f * sssAmt};
                    }

                    /* Anisotropic Marschner-inspired dual-highlight hair sheen along hair cards & scalp hair! */
                    if (sm.region == 6 || isHairCard) {
                        const V3 Hk = norm(keyDir + viewDir);
                        const float sinTH = std::sqrt(std::max(0.0f, 1.0f - Hk.y * Hk.y));
                        const float hairSheen = std::pow(sinTH, 26.0f) * std::max(0.0f, dot(n, keyDir)) * 0.22f;
                        lit = lit + (baseCol * 0.55f + V3{0.18f, 0.17f, 0.16f}) * hairSheen;
                    }

                    /* Studio dome IBL ambient + specular reflection (essential for steel/chrome/leather/eyes!). */
                    const float hemiUp = clamp01(n.y * 0.5f + 0.5f);
                    const V3 ambIrr = (V3{0.10f, 0.11f, 0.14f} * (1.0f - hemiUp) + V3{0.24f, 0.26f, 0.31f} * hemiUp) * occ;
                    const float ndv = std::max(0.0f, dot(n, viewDir));
                    const V3 F0 = V3{0.04f, 0.04f, 0.04f} * (1.0f - metallic) + baseCol * metallic;
                    const float fEnv = std::pow(1.0f - ndv, 5.0f);
                    const float oneMinusRough = std::max(1.0f - rough, 0.04f);
                    const V3 Fenv{
                        F0.x + (std::max(oneMinusRough, F0.x) - F0.x) * fEnv,
                        F0.y + (std::max(oneMinusRough, F0.y) - F0.y) * fEnv,
                        F0.z + (std::max(oneMinusRough, F0.z) - F0.z) * fEnv
                    };
                    const V3 R = norm(n * (2.0f * dot(n, viewDir)) - viewDir);
                    const V3 envRefl = evalStudioEnv(R, right, up, back, rough) * (0.35f + 0.65f * occ);
                    lit.x += baseCol.x * (1.0f - metallic) * (1.0f - Fenv.x) * ambIrr.x + envRefl.x * Fenv.x;
                    lit.y += baseCol.y * (1.0f - metallic) * (1.0f - Fenv.y) * ambIrr.y + envRefl.y * Fenv.y;
                    lit.z += baseCol.z * (1.0f - metallic) * (1.0f - Fenv.z) * ambIrr.z + envRefl.z * Fenv.z;

                    /* Self-illuminated cybernetic & molten-magma nodes! */
                    if ((sm.region == 9 || sm.region == 1) && rough < 0.13f && metallic < 0.20f && occ > 0.92f) {
                        lit = lit + baseCol * 1.45f;
                    }

                    if (isHairCard && transparentPass) {
                        const float aBlend = clamp01((texAlpha - 0.08f) / 0.44f);
                        col[o * 3 + 0] = col[o * 3 + 0] * (1.0f - aBlend) + lit.x * aBlend;
                        col[o * 3 + 1] = col[o * 3 + 1] * (1.0f - aBlend) + lit.y * aBlend;
                        col[o * 3 + 2] = col[o * 3 + 2] * (1.0f - aBlend) + lit.z * aBlend;
                    } else {
                        depth[o] = z;
                        col[o * 3 + 0] = lit.x;
                        col[o * 3 + 1] = lit.y;
                        col[o * 3 + 2] = lit.z;
                    }
                }
            }
        }
    }
    }
    const bool useAces = (mode == "lit");
    rgbOut->assign(static_cast<size_t>(w) * h * 3, 0.0f);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) for (int c = 0; c < 3; ++c) {
        float sum = 0.0f;
        for (int dy = 0; dy < ss; ++dy) for (int dx = 0; dx < ss; ++dx) {
            sum += col[(static_cast<size_t>(y * ss + dy) * W + (x * ss + dx)) * 3 + c];
        }
        float lin = sum / static_cast<float>(ss * ss);
        if (useAces) lin = acesChannel(lin * 1.04f);
        (*rgbOut)[(static_cast<size_t>(y) * w + x) * 3 + c] = toSrgb(lin);
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string glb, out, mode = "lit";
    std::vector<Tile> tiles;
    int height = 800, clip = -1, ss = 2;
    float aspect = 0.5f, pitch = 4.0f, clipTime = 0.0f;
    bool report = false, joints = false, generate = false, draft = false;
    std::string blend;   /* "jawOpen=1,mouthSmileLeft=0.6": ARKit channels, generated avatars only */
    std::string face;    /* the same channels through the face rig, as the renderer applies them */
    std::string motions; /* a rigged GLB whose animations are retargeted onto the avatar */
    std::string anim, overlay, fade, genPrompt;   /* animations by name or index, through af_engine_evaluate_layers */
    float animTime = 0.0f, overlayTime = 0.0f, overlayWeight = 1.0f, fadeTime = 0.0f, fadeWeight = 0.5f;
    int overlayMask = AF_MASK_UPPER_BODY;
    int genSex = AF_SEX_FEMALE, genBuild = AF_BUILD_ATHLETIC, genHair = AF_HAIR_MEDIUM, genOutfit = AF_OUTFIT_TSHIRT, genFootwear = AF_FOOTWEAR_NONE;
    float genBust = -1.0f, genGlute = 0.0f, genMuscle = -1.0f, genFat = -1.0f, genMelanin = -1.0f, genStature = 1.75f, genAge = -1.0f;
    float genFace[8] = {0, 0, 0, 0, 0, 0, 0, 0}, genHairTone[3] = {0, 0, 0}, genEyeTone[3] = {0, 0, 0}, genClothTone[3] = {0, 0, 0};
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--glb") glb = next(); else if (a == "--out") out = next(); else if (a == "--mode") mode = next();
        else if (a == "--height") height = std::atoi(next().c_str()); else if (a == "--aspect") aspect = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--pitch") pitch = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--ss") ss = std::atoi(next().c_str());
        else if (a == "--clip") clip = std::atoi(next().c_str()); else if (a == "--time") clipTime = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--report") report = true; else if (a == "--joints") joints = true;
        else if (a == "--blend") blend = next();
        else if (a == "--face") face = next();
        else if (a == "--motions") motions = next();
        else if (a == "--anim") anim = next();
        else if (a == "--atime") animTime = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--overlay") { const std::string v = next(); char nm[96] = {0}; std::sscanf(v.c_str(), "%95[^,],%d,%f,%f", nm, &overlayMask, &overlayWeight, &overlayTime); overlay = nm; }
        else if (a == "--fade") { const std::string v = next(); char nm[96] = {0}; std::sscanf(v.c_str(), "%95[^,],%f,%f", nm, &fadeTime, &fadeWeight); fade = nm; }
        else if (a == "--generate") generate = true; else if (a == "--draft") draft = true;
        else if (a == "--sex") genSex = std::atoi(next().c_str()); else if (a == "--build") genBuild = std::atoi(next().c_str());
        else if (a == "--hair") genHair = std::atoi(next().c_str()); else if (a == "--outfit") genOutfit = std::atoi(next().c_str());
        else if (a == "--footwear") genFootwear = std::atoi(next().c_str());
        /* The rest of the spec, so that every option of the creator can be drawn here. */
        else if (a == "--bust") genBust = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--glute") genGlute = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--muscle") genMuscle = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--fat") genFat = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--melanin") genMelanin = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--stature") genStature = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--age") genAge = static_cast<float>(std::atof(next().c_str()));
        else if (a == "--face") { const std::string v = next(); std::sscanf(v.c_str(), "%f,%f,%f,%f,%f,%f,%f,%f", &genFace[0], &genFace[1], &genFace[2], &genFace[3], &genFace[4], &genFace[5], &genFace[6], &genFace[7]); }
        else if (a == "--hairtone") { const std::string v = next(); std::sscanf(v.c_str(), "%f,%f,%f", &genHairTone[0], &genHairTone[1], &genHairTone[2]); }
        else if (a == "--eyetone") { const std::string v = next(); std::sscanf(v.c_str(), "%f,%f,%f", &genEyeTone[0], &genEyeTone[1], &genEyeTone[2]); }
        else if (a == "--clothtone") { const std::string v = next(); std::sscanf(v.c_str(), "%f,%f,%f", &genClothTone[0], &genClothTone[1], &genClothTone[2]); }
        else if (a == "--prompt") genPrompt = next();
        else if (a == "--tile") {
            Tile t; const std::string s = next();
            std::sscanf(s.c_str(), "%f,%f,%f,%f,%f", &t.yaw, &t.cy, &t.extent, &t.cx, &t.cz);
            tiles.push_back(t);
        }
    }
    if (glb.empty() && !generate) {
        std::fprintf(stderr, "usage: af_host_render (--glb file.glb | --generate [--sex N --build N --hair N --outfit N --footwear N --draft\n"
                             "                         --bust F --glute F --muscle F --fat F --melanin F --stature M --age Y\n"
                             "                         --face a,b,c,d,e,f,g,h --hairtone r,g,b --eyetone r,g,b --clothtone r,g,b])\n"
                             "                      [--report] [--joints] [--out sheet.png --tile yaw,cy,extent ...]\n");
        return 2;
    }

    af_spec spec; af_spec_init(&spec);
    if (generate) {
        spec.sex = genSex; spec.build = genBuild; spec.hair_style = genHair; spec.outfit = genOutfit; spec.footwear = genFootwear;
        spec.height_m = genStature;
        if (genBust >= 0.0f) spec.bust = genBust;
        spec.glute = genGlute;
        if (genMuscle >= 0.0f) spec.muscle = genMuscle;
        if (genFat >= 0.0f) spec.body_fat = genFat;
        if (genMelanin >= 0.0f) spec.skin_melanin = genMelanin;
        if (genAge > 0.0f) spec.age_years = genAge;
        for (int c = 0; c < 8; ++c) spec.face[c] = genFace[c];
        for (int c = 0; c < 3; ++c) { spec.hair_tone[c] = genHairTone[c]; spec.eye_tone[c] = genEyeTone[c]; spec.cloth_tone[c] = genClothTone[c]; }
        if (!genPrompt.empty()) std::snprintf(spec.prompt, sizeof(spec.prompt), "%s", genPrompt.c_str());
    }
    af_engine* e = nullptr;
    if (af_engine_create(&spec, nullptr, &e) != AF_OK || !e) { std::fprintf(stderr, "engine create failed\n"); return 1; }
    int rc = AF_OK;
    if (generate) {
        /* Straight from the generator's buffers: no export, no import. */
        if (draft) af_engine_set_quality(e, AF_QUALITY_DRAFT);
        rc = af_engine_run_all(e);
    } else {
        rc = af_engine_import_glb(e, glb.c_str());
    }
    const char* err = af_engine_last_error(e);
    if (rc != AF_OK) { std::printf("%s FAILED rc=%d: %s\n", generate ? "GENERATE" : "IMPORT", rc, err ? err : ""); af_engine_destroy(e); return 1; }
    if (clip >= 0) {
        const int crc = af_engine_apply_clip(e, clip, clipTime);
        char name[64] = {0}; af_engine_clip_name(clip, name, sizeof(name));
        std::printf("apply_clip %d (%s) t=%.3f -> rc=%d%s\n", clip, name, clipTime, crc, crc == AF_OK ? "" : " (no usable rig: drawn in the stored pose)");
    }
    if (!blend.empty()) {
        char names[52][64];
        const int n = af_engine_blendshape_names(names, 52);
        std::vector<float> weights(52, 0.0f);
        size_t at = 0;
        while (at < blend.size()) {
            size_t comma = blend.find(',', at); if (comma == std::string::npos) comma = blend.size();
            const std::string item = blend.substr(at, comma - at);
            const size_t eq = item.find('=');
            const std::string key = item.substr(0, eq);
            const float w = eq == std::string::npos ? 1.0f : static_cast<float>(std::atof(item.c_str() + eq + 1));
            bool found = false;
            for (int c = 0; c < n && c < 52; ++c) if (key == names[c]) { weights[static_cast<size_t>(c)] = w; found = true; }
            if (!found) std::printf("blend: no channel named '%s'\n", key.c_str());
            at = comma + 1;
        }
        const int brc = af_engine_apply_blendshapes(e, weights.data(), 52);
        std::printf("apply_blendshapes \"%s\" -> rc=%d\n", blend.c_str(), brc);
    }
    if (!motions.empty()) {
        af_motion_import_report mr{};
        const int mrc = af_engine_import_motions(e, motions.c_str(), &mr);
        std::printf("import_motions rc=%d compatible=%d file_joints=%d recognised=%d mapped=%d animations_in_file=%d added=%d\n  %s\n",
                    mrc, mr.compatible, mr.source_joints, mr.recognised_joints, mr.mapped_joints, mr.animations_in_file,
                    mr.animations_added, mr.message);
    }
    const int vcount = af_engine_vertex_count(e), icount = af_engine_index_count(e);
    const af_vertex* verts = af_engine_vertices(e);
    /* The pose the app's renderer would show: the face rig moves the bind-pose vertex, then the
       skin matrices of af_engine_evaluate_layers blend it - the same data, applied on the CPU. */
    std::vector<af_vertex> posed;
    auto animationByName = [&](const std::string& key) {
        if (key.empty()) return -2;
        char* end = nullptr;
        const long asNumber = std::strtol(key.c_str(), &end, 10);
        if (end && *end == '\0') return static_cast<int>(asNumber);
        for (int a = 0; a < af_engine_animation_count(e); ++a) {
            char name[96] = {0};
            af_engine_animation_name(e, a, name, sizeof(name));
            if (key == name) return a;
        }
        std::printf("no animation named '%s'\n", key.c_str());
        return -2;
    };
    const int animIndex = animationByName(anim), overlayIndex = animationByName(overlay), fadeIndex = animationByName(fade);
    if (!face.empty() || animIndex >= -1 || overlayIndex >= 0) {
        const af_vertex* rest = af_engine_vertices_rest(e);
        if (rest && vcount > 0) {
            posed.assign(rest, rest + vcount);
            if (!face.empty()) {
                char names[52][64];
                const int n = af_engine_blendshape_names(names, 52);
                std::vector<float> weights(52, 0.0f);
                size_t at = 0;
                while (at < face.size()) {
                    size_t comma = face.find(',', at); if (comma == std::string::npos) comma = face.size();
                    const std::string item = face.substr(at, comma - at);
                    const size_t eq = item.find('=');
                    const std::string key = item.substr(0, eq);
                    const float w = eq == std::string::npos ? 1.0f : static_cast<float>(std::atof(item.c_str() + eq + 1));
                    bool found = false;
                    for (int c = 0; c < n && c < 52; ++c) if (key == names[c]) { weights[static_cast<size_t>(c)] = w; found = true; }
                    if (!found) std::printf("face: no channel named '%s'\n", key.c_str());
                    at = comma + 1;
                }
                float kernels[24 * 16], box[8];
                const int k = af_engine_pack_face(e, weights.data(), 52, kernels, 24, box);
                std::printf("face \"%s\": %d kernel(s) active, the model's face rig has %d\n", face.c_str(), k, af_engine_face_kernel_count(e));
                for (af_vertex& v : posed) {
                    float d[3];
                    af_face_evaluate_packed(kernels, k, box, v.pos, d);
                    v.pos[0] += d[0]; v.pos[1] += d[1]; v.pos[2] += d[2];
                }
            }
            const int J = af_engine_skin_joint_count(e);
            if ((animIndex >= -1 || overlayIndex >= 0) && J > 0) {
                std::vector<float> skin(static_cast<size_t>(J) * 16);
                af_animation_layer layers[3];
                int lc = 0;
                if (animIndex >= 0) layers[lc++] = af_animation_layer{animIndex, animTime, 1.0f, AF_MASK_FULL_BODY};
                if (fadeIndex >= 0) layers[lc++] = af_animation_layer{fadeIndex, fadeTime, fadeWeight, AF_MASK_FULL_BODY};
                if (overlayIndex >= 0) layers[lc++] = af_animation_layer{overlayIndex, overlayTime, overlayWeight, overlayMask};
                const int written = af_engine_evaluate_layers(e, layers, lc, skin.data(), J);
                std::printf("evaluate_layers: %d layer(s) -> %d joints (anim=%d t=%.3f, fade=%d, overlay=%d mask=%d w=%.2f)\n",
                            lc, written, animIndex, animTime, fadeIndex, overlayIndex, overlayMask, overlayWeight);
                if (written == J) {
                    for (af_vertex& v : posed) {
                        float p[3] = {0, 0, 0}, nr[3] = {0, 0, 0}, total = 0.0f;
                        for (int k = 0; k < 4; ++k) {
                            const float w = v.weights[k];
                            if (w <= 0.0f || v.joints[k] >= J) continue;
                            const float* m = &skin[static_cast<size_t>(v.joints[k]) * 16];
                            p[0] += w * (m[0] * v.pos[0] + m[4] * v.pos[1] + m[8] * v.pos[2] + m[12]);
                            p[1] += w * (m[1] * v.pos[0] + m[5] * v.pos[1] + m[9] * v.pos[2] + m[13]);
                            p[2] += w * (m[2] * v.pos[0] + m[6] * v.pos[1] + m[10] * v.pos[2] + m[14]);
                            nr[0] += w * (m[0] * v.normal[0] + m[4] * v.normal[1] + m[8] * v.normal[2]);
                            nr[1] += w * (m[1] * v.normal[0] + m[5] * v.normal[1] + m[9] * v.normal[2]);
                            nr[2] += w * (m[2] * v.normal[0] + m[6] * v.normal[1] + m[10] * v.normal[2]);
                            total += w;
                        }
                        if (total > 1e-6f) {
                            for (int c = 0; c < 3; ++c) { v.pos[c] = p[c] / total; v.normal[c] = nr[c]; }
                        }
                    }
                }
            }
            verts = posed.data();
        }
    }
    const uint32_t* idx = af_engine_indices(e);
    const int subCount = af_engine_submesh_count(e), matCount = af_engine_material_count(e);
    const af_submesh* subs = af_engine_submeshes(e);
    const af_material* mats = af_engine_materials(e);
    af_texture base{}, normTex{}, mrTex{}, aoTex{}, sssTex{};
    const bool hasBase = af_engine_texture(e, AF_TEX_BASE_COLOR, &base) == AF_OK && base.data;
    const bool hasNorm = af_engine_texture(e, AF_TEX_NORMAL, &normTex) == AF_OK && normTex.data;
    const bool hasMr   = af_engine_texture(e, AF_TEX_METALLIC_ROUGHNESS, &mrTex) == AF_OK && mrTex.data;
    const bool hasAo   = af_engine_texture(e, AF_TEX_OCCLUSION, &aoTex) == AF_OK && aoTex.data;
    const bool hasSss  = af_engine_texture(e, AF_TEX_SUBSURFACE, &sssTex) == AF_OK && sssTex.data;
    const PbrMaps pbrMaps{
        hasBase ? &base : nullptr,
        hasNorm ? &normTex : nullptr,
        hasMr   ? &mrTex : nullptr,
        hasAo   ? &aoTex : nullptr,
        hasSss  ? &sssTex : nullptr
    };

    if (report) {
        float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        int weighted = 0;
        for (int i = 0; i < vcount; ++i) {
            for (int c = 0; c < 3; ++c) { mn[c] = std::min(mn[c], verts[i].pos[c]); mx[c] = std::max(mx[c], verts[i].pos[c]); }
            if (verts[i].weights[0] + verts[i].weights[1] + verts[i].weights[2] + verts[i].weights[3] > 0.5f) ++weighted;
        }
        std::printf("%s: OK  last_error/warning: \"%s\"\n", generate ? "generate" : "import", err ? err : "");
        std::printf("vertices=%d triangles=%d submeshes=%d materials=%d\n", vcount, icount / 3, subCount, matCount);
        std::printf("bounds min=(%.3f,%.3f,%.3f) max=(%.3f,%.3f,%.3f)\n", mn[0], mn[1], mn[2], mx[0], mx[1], mx[2]);
        std::printf("engine joints=%d  skin joints=%d  animations=%d  vertices with skin weights=%d\n",
                    af_engine_joint_count(e), af_engine_skin_joint_count(e), af_engine_animation_count(e), weighted);
        for (int a = 0; a < af_engine_animation_count(e); ++a) {
            af_animation_info info{};
            af_engine_animation_info(e, a, &info);
            std::printf("  animation %2d  %-22s %6.3f s  %s%s%s%s\n", a, info.name, info.duration,
                        info.source ? "from a file" : "built in", info.looping ? ", loops" : "",
                        info.moves_root ? ", moves the root" : "", info.travels ? ", travel taken out" : "");
        }
        std::printf("base-colour texture: %s", hasBase ? "" : "none\n");
        if (hasBase) std::printf("%dx%d, %d channels\n", base.width, base.height, base.channels);
        for (int s = 0; s < subCount; ++s) {
            const af_material* m = (subs[s].material_index >= 0 && subs[s].material_index < matCount) ? &mats[subs[s].material_index] : nullptr;
            std::printf("  submesh %d region=%-12s triangles=%-8d material=%-14s factor=(%.2f,%.2f,%.2f) baseTex=%d\n", s,
                        /* A foreign material has region -1 (generic PBR) or -2 (generic, drawn on
                           both sides). af_engine_region_name answers "skin" for any value outside
                           its table, which read as if the model were shaded as skin. */
                        subs[s].region == -1 ? "generic" : subs[s].region == -2 ? "generic 2-sided"
                            : af_engine_region_name(subs[s].region),
                        subs[s].index_count / 3, m ? m->name : "-",
                        m ? m->base_color_factor[0] : 0.f, m ? m->base_color_factor[1] : 0.f, m ? m->base_color_factor[2] : 0.f,
                        m ? m->has_base_color_tex : 0);
        }
    }
    if (joints) {
        /* The skeleton the engine holds, in its own order: index, name, parent index. */
        for (int j = 0; j < af_engine_joint_count(e); ++j) {
            af_joint_info info{};
            if (af_engine_joint_info(e, j, &info) == AF_OK) std::printf("joint %2d %-22s parent=%d flags=%d\n", j, info.name, info.parent, info.flags);
        }
    }
    if (!out.empty()) {
        if (tiles.empty()) tiles.push_back(Tile{});
        const int tw = std::max(16, static_cast<int>(static_cast<float>(height) * aspect)), gap = 4;
        const int W = static_cast<int>(tiles.size()) * tw + (static_cast<int>(tiles.size()) - 1) * gap;
        std::vector<uint8_t> img(static_cast<size_t>(W) * height * 3, 255);
        for (size_t t = 0; t < tiles.size(); ++t) {
            std::vector<float> rgb;
            renderTile(verts, idx, subs, subCount, mats, matCount, pbrMaps, tiles[t], mode, pitch, tw, height, ss, &rgb);
            for (int y = 0; y < height; ++y) for (int x = 0; x < tw; ++x) for (int c = 0; c < 3; ++c) {
                img[(static_cast<size_t>(y) * W + (t * (tw + gap) + x)) * 3 + c] =
                    static_cast<uint8_t>(rgb[(static_cast<size_t>(y) * tw + x) * 3 + c] * 255.0f + 0.5f);
            }
        }
        std::vector<uint8_t> png;
        if (!af::encodePng(img.data(), W, height, 3, &png)) { std::fprintf(stderr, "png encode failed: %s\n", af::encodePngLastError()); return 1; }
        FILE* f = std::fopen(out.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
        std::fwrite(png.data(), 1, png.size(), f); std::fclose(f);
        std::printf("wrote %s (%dx%d, mode %s)\n", out.c_str(), W, height, mode.c_str());
    }
    af_engine_destroy(e);
    return 0;
}

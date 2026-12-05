/*
 * af_texture.cpp -- the material function and the atlas rasteriser that bakes it.
 */
#include "af_texture.h"
#include "af_threads.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace af {

const uint8_t kUnbakedRGBA[4] = {255, 0, 255, 255};

/* ==============================================================================================
 * Material table
 * ============================================================================================== */
const MaterialDef& materialForRegion(int region) {
    /* Values are physical: roughness is measured BRDF roughness, ior is the index of refraction,
       metallic is 0 for every biological tissue (only metal armour goes above 0).

       baseColor is the DEFAULT colour of the region and is applied exactly once, in the texture
       bake. The material's base colour factor is white when textured (corneas stay untextured
       BLEND domes). REGION_HAIR stays matte (>= 0.50) so the underlying scalp cap never glares
       beneath the glossy anisotropic REGION_HAIR_CARD ribbons. */
    static const MaterialDef kMaterials[REGION_COUNT] = {
        /* SKIN            */ {"skin",        {0.80f, 0.62f, 0.55f}, 0.00f, 0.52f, 1.40f, 0.10f, 0.50f, 1.00f, 0.00f, 0.020f},
        /* EYE_L           */ {"eye_left",    {0.94f, 0.94f, 0.93f}, 0.00f, 0.14f, 1.38f, 0.00f, 0.50f, 0.35f, 0.00f, 0.006f},
        /* EYE_R           */ {"eye_right",   {0.94f, 0.94f, 0.93f}, 0.00f, 0.14f, 1.38f, 0.00f, 0.50f, 0.35f, 0.00f, 0.006f},
        /* TEETH           */ {"teeth",       {0.92f, 0.90f, 0.86f}, 0.00f, 0.25f, 1.55f, 0.00f, 0.50f, 0.60f, 0.00f, 0.010f},
        /* TONGUE          */ {"tongue",      {0.72f, 0.30f, 0.30f}, 0.00f, 0.45f, 1.36f, 0.05f, 0.50f, 1.00f, 0.00f, 0.012f},
        /* LIPS            */ {"lips",        {0.62f, 0.24f, 0.24f}, 0.00f, 0.36f, 1.38f, 0.15f, 0.50f, 1.00f, 0.00f, 0.010f},
        /* HAIR            */ {"hair",        {0.050f, 0.034f, 0.024f}, 0.00f, 0.58f, 1.55f, 0.45f, 0.62f, 0.00f, 0.42f, 0.004f},
        /* LASH            */ {"lash",        {0.022f, 0.016f, 0.013f}, 0.00f, 0.28f, 1.55f, 0.40f, 0.40f, 0.00f, 0.70f, 0.003f},
        /* NAIL            */ {"nail",        {0.78f, 0.62f, 0.58f}, 0.00f, 0.22f, 1.50f, 0.25f, 0.60f, 0.70f, 0.10f, 0.008f},
        /* CLOTH_UPPER     */ {"cloth_upper", {0.090f, 0.116f, 0.176f}, 0.00f, 0.78f, 1.45f, 0.45f, 0.55f, 0.00f, 0.30f, 0.010f},
        /* CLOTH_LOWER     */ {"cloth_lower", {0.040f, 0.060f, 0.120f}, 0.00f, 0.82f, 1.45f, 0.40f, 0.50f, 0.00f, 0.25f, 0.012f},
        /* SHOE            */ {"shoe",        {0.030f, 0.030f, 0.034f}, 0.00f, 0.55f, 1.50f, 0.20f, 0.50f, 0.00f, 0.20f, 0.008f},
        /* GEAR            */ {"gear",        {0.62f, 0.60f, 0.55f}, 0.85f, 0.35f, 2.20f, 0.05f, 0.50f, 0.00f, 0.15f, 0.014f},
        /* CORNEA_L        */ {"cornea_left", {1.00f, 1.00f, 1.00f}, 0.00f, 0.032f, 1.376f, 0.00f, 0.50f, 0.00f, 0.00f, 0.002f},
        /* CORNEA_R        */ {"cornea_right",{1.00f, 1.00f, 1.00f}, 0.00f, 0.032f, 1.376f, 0.00f, 0.50f, 0.00f, 0.00f, 0.002f},
        /* HAIR_CARD       */ {"hair_cards",  {0.09f, 0.06f, 0.05f}, 0.00f, 0.36f,  1.55f,  0.50f, 0.65f, 0.00f, 0.78f, 0.003f},
    };
    if (region < 0 || region >= REGION_COUNT) return kMaterials[0];
    return kMaterials[region];
}

Vec3 hairBaseColorForSpec(const af_spec& spec) {
    const float* tone = spec.hair_tone;
    if (tone[0] > 0.0f || tone[1] > 0.0f || tone[2] > 0.0f) {
        return Vec3(clampf(tone[0], 0.0f, 1.0f),
                    clampf(tone[1], 0.0f, 1.0f),
                    clampf(tone[2], 0.0f, 1.0f));
    }
    return materialForRegion(REGION_HAIR).baseColor;
}

float hairRootTipTint(const BodyMetrics& metrics, float worldY) {
    const float headHeight = maxf(metrics.y.crownY - metrics.y.chinY, 0.05f);
    const float rootToTip = saturate((metrics.y.crownY - worldY) /
                                     maxf(headHeight * 2.6f, 0.05f));
    return lerpf(0.78f, 1.06f, rootToTip);
}

uint64_t textureSetBytes(const TextureSet& set) {
    return static_cast<uint64_t>(set.baseColor.size()) + set.normal.size() + set.metallicRoughness.size() +
           set.occlusion.size() + set.subsurface.size();
}

/* ==============================================================================================
 * Helpers
 * ============================================================================================== */
namespace {

/* Deterministic value noise over 3D positions (the same Noise class the field uses, so the
   texture and the geometry agree on micro-detail phase). */
float fbm(const Noise& n, const Vec3& p, int octaves, float lacunarity = 2.07f, float gain = 0.5f) {
    float sum = 0.0f, amp = 1.0f, norm = 0.0f, freq = 1.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += n.value(p * freq) * amp;
        norm += amp;
        amp *= gain;
        freq *= lacunarity;
    }
    return norm > 0.0f ? sum / norm : 0.0f;
}

/** Cellular-ish pore noise: distance to the nearest jittered lattice point. */
float poreNoise(const Noise& n, const Vec3& p, float cell) {
    const Vec3 q = p / cell;
    const int ix = static_cast<int>(std::floor(q.x)), iy = static_cast<int>(std::floor(q.y)), iz = static_cast<int>(std::floor(q.z));
    float best = 1e9f;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int gx = ix + dx, gy = iy + dy, gz = iz + dz;
                /* Three decorrelated hashes from the seeded noise, so the pore lattice is
                   stable for a given avatar seed but different between seeds. */
                const Vec3 jitter(n.hash3f(gx, gy, gz),
                                  n.hash3f(gx + 7919, gy - 104729, gz + 15485863),
                                  n.hash3f(gx - 32452843, gy + 49979687, gz - 67867967));
                const Vec3 c(static_cast<float>(gx) + jitter.x, static_cast<float>(gy) + jitter.y,
                             static_cast<float>(gz) + jitter.z);
                best = std::min(best, static_cast<float>((q - c).lengthSq()));
            }
        }
    }
    return std::sqrt(std::max(0.0f, best));
}

/** Smooth ellipsoidal mask in body space, used for blush / tanning / wear. */
float mask3(const Vec3& p, const Vec3& c, const Vec3& r) {
    const float dx = (p.x - c.x) / r.x, dy = (p.y - c.y) / r.y, dz = (p.z - c.z) / r.z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (d >= 1.0f) return 0.0f;
    const float t = 1.0f - d;
    return t * t * (3.0f - 2.0f * t);
}

/** The body's medial axis, used as a thickness proxy for subsurface scattering. */
struct MedialAxis {
    std::vector<std::pair<Vec3, Vec3>> segments;
    void add(const Vec3& a, const Vec3& b) { segments.emplace_back(a, b); }
    float distance(const Vec3& p) const {
        float best = 1e9f;
        for (const auto& s : segments) {
            const Vec3 ab = s.second - s.first;
            const float den = ab.lengthSq();
            const float t = den < 1e-9f ? 0.0f : clampf((p - s.first).dot(ab) / den, 0.0f, 1.0f);
            best = std::min(best, static_cast<float>((p - (s.first + ab * t)).length()));
        }
        return best == 1e9f ? 0.25f : best;
    }
};

MedialAxis buildMedialAxis(const BodyMetrics& m, const Chain chains[2]) {
    MedialAxis ax;
    const float cx = 0.0f;
    ax.add(Vec3(cx, m.y.crotchY, m.hip.centreZ), Vec3(cx, m.y.waistY, m.waist.centreZ));
    ax.add(Vec3(cx, m.y.waistY, m.waist.centreZ), Vec3(cx, m.y.neckBaseY, m.neck.centreZ));
    ax.add(Vec3(cx, m.y.neckBaseY, m.neck.centreZ), Vec3(cx, m.y.crownY, 0.0f));
    for (int s = 0; s < 2; ++s) {
        const Chain& c = chains[s];
        ax.add(c.shoulder, c.elbow);
        ax.add(c.elbow, c.wrist);
        for (int f = 0; f < 5; ++f) {
            ax.add(c.wrist, c.fingerJoints[f][0]);
            ax.add(c.fingerJoints[f][0], c.fingerJoints[f][2]);
        }
        ax.add(c.hipJoint, c.knee);
        ax.add(c.knee, c.ankle);
        ax.add(c.ankle, c.ball);
    }
    return ax;
}

/** Surface description handed to the material function. */
struct SurfaceSample {
    Vec3  position{0, 0, 0};
    Vec3  normal{0, 1, 0};
    Vec3  tangent{1, 0, 0};
    Vec3  bitangent{0, 0, 1};
    float curvature = 1.0f;
    float thickness = 0.3f;
    int   region = REGION_SKIN;
};

struct SurfaceOut {
    Vec3  albedo{0.8f, 0.8f, 0.8f};
    float roughness = 0.5f;
    float metallic = 0.0f;
    float occlusion = 1.0f;
    float thickness = 0.3f;
    float scatterRadius = 0.3f;
    float tint = 0.0f;
    float anisotropyHint = 0.0f;     /* >0 = strand/fibre material (hair, brushed metal) */
    Vec3  reliefGradient{0, 0, 0};   /* d(height)/d(surface) from the detail field */
};

/* ------------------------------------------------------------------ per-region materials ---- */

/** Optional studio cosmetic & cybernetic overlays encoded in `[afx:...]` inside `spec.prompt`.
    All fields default to 0 so un-tagged specs produce bit-identical textures. */
struct CosmeticFx {
    int cyber = 0;       /* 0..8 subdermal chrome seam grooves + neon temple circuit nodes */
    int scars = 0;       /* 0..6 pale dermal brow/cheek/chin/nose scar lines               */
    int makeup = 0;      /* 0..6 smoky liner, metallic accent eyeshadow & lip stain        */
    int facePaint = 0;   /* 0..6 cyber/tactical cheek & nose-bridge warpaint stripes       */
    int tattoo = 0;      /* 0..7 neck/collarbone/arm/dragon-back/skull-back/doll-stitches  */
    int pierce = 0;      /* 0..4 metallic ear helix/lobe cuffs & brow/nostril studs        */
    int skinDetail = 0;  /* 0=default, 1=freckles, 2=dewy glass, 3=synth porcelain         */
    int facialHair = 0;  /* 0=none, 1=light stubble, 2=heavy stubble, 3=goatee, 4=beard    */
    int brows = 0;       /* 0=natural, 1=sharp, 2=cyber slit, 3=bold                       */
    int hosiery = 0;     /* 0=auto, 1=fine net, 2=wide rebel net, 3=garter net, 4=bodystocking, 5=sheer lace, 6=striped */
    int headgear = 0;    /* 0=none, 1=horns, 2=roman, 3=knight, 4=bunny, 5=nurse, 6=crown, 7=visor, 8=elf ears, 9=royal ram horns */
    int tailWings = 0;   /* 0=none, 1=devil tail, 2=bunny tail, 3=demon wings, 4=wings+tail, 5=feathered angel/valkyrie wings */
    int hairDipMode = 0; /* 0=none, 1=tip dip-dye, 2=Harley split blue-left / dip-right    */
    bool hasHosieryTint = false;
    Vec3 hosieryTint{0.011f, 0.010f, 0.015f};
    Vec3 hairDip{0.82f, 0.024f, 0.14f};
    Vec3 accent{0.34f, 0.08f, 0.78f}; /* linear-sRGB neon accent (#9D4EDD default)         */

    bool anyActive() const {
        return (cyber | scars | makeup | facePaint | tattoo | pierce | skinDetail | facialHair | brows | hosiery) != 0;
    }
};

inline int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return 0;
}

inline bool parseHexRgbLinear(const char* p, Vec3* out) {
    for (int i = 0; i < 6; ++i) {
        const char c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    const int r8 = (hexNibble(p[0]) << 4) | hexNibble(p[1]);
    const int g8 = (hexNibble(p[2]) << 4) | hexNibble(p[3]);
    const int b8 = (hexNibble(p[4]) << 4) | hexNibble(p[5]);
    auto srgbToLin = [](int v) {
        return std::pow(clampf(static_cast<float>(v) / 255.0f, 0.0f, 1.0f), 2.2f);
    };
    *out = Vec3(srgbToLin(r8), srgbToLin(g8), srgbToLin(b8));
    return true;
}

inline CosmeticFx parseCosmeticFx(const char* prompt) {
    CosmeticFx fx{};
    if (!prompt) return fx;
    const char* tag = std::strstr(prompt, "[afx:");
    if (!tag) return fx;
    const char* p = tag + 5;
    while (*p && *p != ']') {
        if (*p == ':' || *p == ' ') { ++p; continue; }
        if (p[0] && p[1]) {
            const char k0 = p[0], k1 = p[1];
            p += 2;
            if (k0 == 'a' && k1 == 'c') {
                if (parseHexRgbLinear(p, &fx.accent)) p += 6;
                continue;
            }
            if (k0 == 'h' && k1 == 'c') {
                if (parseHexRgbLinear(p, &fx.hosieryTint)) { fx.hasHosieryTint = true; p += 6; }
                continue;
            }
            if (k0 == 'h' && k1 == 'd') {
                if (parseHexRgbLinear(p, &fx.hairDip)) p += 6;
                continue;
            }
            int val = 0;
            while (*p >= '0' && *p <= '9') {
                val = val * 10 + (*p - '0');
                ++p;
            }
            if      (k0 == 'c' && k1 == 'y') fx.cyber = mini(8, val);
            else if (k0 == 's' && k1 == 'c') fx.scars = mini(6, val);
            else if (k0 == 'm' && k1 == 'k') fx.makeup = mini(6, val);
            else if (k0 == 'f' && k1 == 'p') fx.facePaint = mini(7, val);
            else if (k0 == 't' && k1 == 't') fx.tattoo = mini(7, val);
            else if (k0 == 'p' && k1 == 'r') fx.pierce = mini(4, val);
            else if (k0 == 's' && k1 == 'd') fx.skinDetail = mini(3, val);
            else if (k0 == 'f' && k1 == 'h') fx.facialHair = mini(4, val);
            else if (k0 == 'b' && k1 == 'w') fx.brows = mini(3, val);
            else if (k0 == 'h' && k1 == 's') fx.hosiery = mini(6, val);
            else if (k0 == 'h' && k1 == 'g') fx.headgear = mini(9, val);
            else if (k0 == 't' && k1 == 'l') fx.tailWings = mini(5, val);
            else if (k0 == 'h' && k1 == 'm') fx.hairDipMode = mini(2, val);
        } else {
            break;
        }
    }
    return fx;
}

/** Distance from 3D point `p` to finite segment `a..b`. */
inline float segDist3(const Vec3& p, const Vec3& a, const Vec3& b) {
    const Vec3 ab = b - a;
    const float den = ab.lengthSq();
    const float t = den < 1e-10f ? 0.0f : clampf((p - a).dot(ab) / den, 0.0f, 1.0f);
    return (p - (a + ab * t)).length();
}

struct MaterialContext {
    const BodyMetrics* m = nullptr;
    const af_spec* spec = nullptr;
    Noise noise;
    MedialAxis axis;
    Chain chains[2];              /* [0] = +X (model's left), [1] = -X                  */
    Vec3 skinAlbedo{0.8f, 0.6f, 0.52f};
    Vec3 undertone{1.0f, 0.62f, 0.52f};
    Vec3 eyeCentre[2];
    float eyeRadius = 0.008f;
    float ageFactor = 0.0f;
    Vec3 tone[REGION_COUNT];      /* colour baked for each region: the spec's, or the default */
    bool clothGiven = false;      /* the spec names a garment colour                         */
    bool gearGiven = false;       /* the spec names an equipment colour                      */
    const BodyField* field = nullptr;   /* the dressed field: parts of garments (may be null) */
    int outfit = 0;
    int footwear = 0;             /* BodyField::footwearKind()                               */
    CosmeticFx fx{};
};

/** Physically-based 3D woven hosiery & fishnet shader (usable on BOTH bare `REGION_SKIN`
    mix-and-match layers AND `REGION_CLOTH_LOWER` / `REGION_CLOTH_UPPER` stocking sub-parts):
    - style 1 / 3: Fine 13.5 mm twisted nylon diamond fishnet with raised knot cross-overs,
      cylindrical yarn highlights, and dark contact AO shadow on the skin beneath each thread!
    - style 2 / 4: Bold 24.5 mm rebel punk crisscross diamond net with thick 2.6 mm braided cords!
    - style 5: Sheer 15-denier silk nylon with view-angle Fresnel sheen!
    - style 6: Gothic 28 mm alternating matte-velvet & sheer/accent horizontal stripes! */
inline float sqf(float x) { return x * x; }

inline void applyWovenHosiery3D(int style, const Vec3& p, const Vec3& normal,
                                const Vec3& baseSkin, const Vec3& netCol,
                                Vec3* ioAlbedo, float* ioRough, float* ioMetal,
                                float* ioScatter, float* ioOcc, Vec3* ioRelief) {
    if (style == 5) {
        const float sheenView = saturate(std::fabs(normal.z));
        *ioAlbedo = ioAlbedo->lerp(netCol, lerpf(0.82f, 0.54f, sheenView));
        *ioRough = 0.23f;
        *ioScatter *= 0.45f;
        return;
    }
    if (style == 6) {
        const float wave = std::sin(p.y * (6.2831853f / 0.028f));
        const float stripe = smoothstepf(-0.18f, 0.18f, wave);
        const Vec3 altCol = baseSkin.lerp(netCol * 2.2f + Vec3(0.03f, 0.01f, 0.02f), 0.72f);
        *ioAlbedo = altCol.lerp(netCol, stripe);
        *ioRough = lerpf(0.28f, 0.44f, stripe);
        *ioScatter *= 0.15f;
        ioRelief->y += std::cos(p.y * (6.2831853f / 0.028f)) * 0.18f;
        return;
    }
    const bool wideRebel = (style == 2 || style == 4);
    const float pitch = wideRebel ? 0.0245f : 0.0135f;
    const float rCore = wideRebel ? 0.068f : 0.062f;
    const float rEdge = wideRebel ? 0.165f : 0.160f;
    const float coordA = (p.x + p.z * 0.76f + p.y * 0.96f) / pitch;
    const float coordB = (p.x + p.z * 0.76f - p.y * 0.96f) / pitch;
    const float fracA = coordA - std::floor(coordA + 0.5f);
    const float fracB = coordB - std::floor(coordB + 0.5f);
    const float distA = std::fabs(fracA);
    const float distB = std::fabs(fracB);
    const float tA = 1.0f - smoothstepf(rCore, rEdge, distA);
    const float tB = 1.0f - smoothstepf(rCore, rEdge, distB);
    const float thread = maxf(tA, tB);
    const float knot = tA * tB; /* raised 3D twisted knot where diagonal yarns cross! */
    /* Contact AO shadow cast by the raised yarn onto the open diamond skin cell! */
    const float shadowHalo = maxf(1.0f - smoothstepf(rEdge * 0.85f, rEdge * 2.05f, distA),
                                  1.0f - smoothstepf(rEdge * 0.85f, rEdge * 2.05f, distB)) * (1.0f - thread);
    const float veil = wideRebel ? 0.03f : 0.10f;
    Vec3 shadedSkin = (*ioAlbedo) * (1.0f - 0.24f * shadowHalo);
    /* Subtle cylindrical specular ridge down the crest of each twisted nylon cord + knot bump */
    const Vec3 yarnLit = netCol * (0.86f + 0.34f * thread + 0.28f * knot) + Vec3(0.018f, 0.018f, 0.024f) * knot;
    *ioAlbedo = shadedSkin.lerp(yarnLit, clampf(veil + (0.98f - veil) * thread, 0.0f, 0.99f));
    *ioRough = lerpf(*ioRough, wideRebel ? 0.24f : 0.20f, thread);
    *ioMetal = maxf(*ioMetal, 0.06f * knot);
    *ioScatter *= (1.0f - 0.88f * thread);
    *ioOcc *= (1.0f - 0.22f * shadowHalo);
    if (distA < rEdge * 1.15f) ioRelief->x += (fracA / rEdge) * (wideRebel ? 0.95f : 0.78f);
    if (distB < rEdge * 1.15f) ioRelief->y += (fracB / rEdge) * (wideRebel ? 0.95f : 0.78f);
}

void evaluateSkin(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const BodyMetrics& m = *ctx.m;
    const Noise& n = ctx.noise;
    const Vec3 p = s.position;

    /* Base pigmentation: melanin from the spec, modulated by undertone and by a large-scale
       variation that follows the body's vascular map. */
    Vec3 albedo = ctx.skinAlbedo;
    const float macro = fbm(n, p * 6.0f, 3) * 0.06f;
    albedo = albedo * (1.0f + macro);
    const float headH = maxf(m.y.crownY - m.y.chinY, 0.16f);
    const float noseY = m.y.eyeY - headH * 0.075f;
    const float faceFrontZ = -m.head.rz * 0.96f;

    /* Portrait tri-zone facial colour grading (MetaHuman / classical portrait anatomy):
       - Upper third (forehead/temples): warmer golden-ochre (thinner subcutaneous fat over bone)
       - Middle third (cheeks/nose/ears): richer rosy hemoglobin blush
       - Lower third (jaw/chin/under-eye): subtly cooler olive-blue undertone */
    const float foreheadZone = mask3(p, Vec3(0.0f, m.y.eyeY + headH * 0.19f, faceFrontZ * 0.84f),
                                     Vec3(m.head.rx * 0.92f, headH * 0.16f, m.head.rz * 0.65f));
    const float jawCoolZone = mask3(p, Vec3(0.0f, m.y.chinY + headH * 0.11f, faceFrontZ * 0.78f),
                                    Vec3(m.jaw.rx * 1.15f, headH * 0.13f, m.head.rz * 0.72f));
    albedo = albedo.lerp(albedo * Vec3(1.045f, 1.015f, 0.945f), foreheadZone * 0.42f);
    albedo = albedo.lerp(albedo * Vec3(0.955f, 0.975f, 1.025f), jawCoolZone * 0.30f);

    /* Erythema: cheeks, nose, ears, elbows, knees, knuckles, and the palms/soles slightly
       deeper. All are anatomical, positioned from the solved landmarks. */
    float blush = 0.0f;
    blush += mask3(p, Vec3(m.faceWidth * 0.32f, m.mouthY + headH * 0.075f, -m.head.rz * 0.82f),
                   Vec3(m.faceWidth * 0.24f, m.head.rz * 0.36f, m.head.rz * 0.42f)) * 0.9f;   /* left cheek */
    blush += mask3(p, Vec3(-m.faceWidth * 0.32f, m.mouthY + headH * 0.075f, -m.head.rz * 0.82f),
                   Vec3(m.faceWidth * 0.24f, m.head.rz * 0.36f, m.head.rz * 0.42f)) * 0.9f;   /* right cheek */
    blush += mask3(p, Vec3(0, m.mouthY + headH * 0.115f, -m.head.rz * 1.00f),
                   Vec3(m.faceWidth * 0.16f, m.head.rz * 0.30f, m.head.rz * 0.40f)) * 0.85f;  /* nose */
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        /* Ears: thin vascular cartilage glows warmly. */
        blush += mask3(p, Vec3(sx * m.head.rx * 1.02f, m.y.eyeY - headH * 0.055f, -m.head.rz * 0.10f),
                       Vec3(m.head.rx * 0.24f, m.earLength * 0.60f, m.head.rz * 0.34f)) * 0.72f;
    }
    for (int s2 = 0; s2 < 2; ++s2) {
        const Chain& c = ctx.chains[s2];
        blush += mask3(p, (c.hipJoint + c.knee) * 0.5f + Vec3(c.knee.x - c.hipJoint.x, 0, c.knee.z - c.hipJoint.z) * 0.18f,
                       Vec3(0.055f, 0.045f, 0.055f)) * 0.5f;                                     /* knees */
        blush += mask3(p, c.elbow, Vec3(0.035f, 0.035f, 0.035f)) * 0.55f;                     /* elbows */
        blush += mask3(p, c.ball, Vec3(0.06f, 0.03f, 0.10f)) * 0.35f;                         /* balls of feet */
    }
    blush += mask3(p, Vec3(0, m.y.crownY - headH * 0.10f, m.head.centreZ * 0.5f),
                   Vec3(m.head.rx * 1.05f, m.head.rz * 0.35f, m.head.rz * 0.95f)) * 0.30f;       /* scalp */
    blush = saturate(blush);
    const float blushNoise = 0.75f + 0.5f * fbm(n, p * 22.0f, 3);
    /* The flush is blood seen through the skin, and melanin hides it: the same amount of red that
       warms a pale cheek was added to a dark one unchanged, and stood on it as two red patches. */
    const float erythema = blush * 0.22f * blushNoise * lerpf(1.0f, 0.25f, saturate(ctx.spec->skin_melanin));
    albedo.x = saturate(albedo.x + erythema * 0.55f);
    albedo.y = saturate(albedo.y - erythema * 0.06f);
    albedo.z = saturate(albedo.z - erythema * 0.10f);

    /* Clean orbital shading: soft upper-lid warmth, crisp supraorbital palpebral fold line, and
       fine upper lashline definition — WITHOUT painting dark tired bags below the lower eyelid! */
    float orbitalShade = 0.0f;
    float palpebralFold = 0.0f;
    float lashLine = 0.0f;
    const bool feminineSkin = (m.sex == AF_SEX_FEMALE);
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        const Vec3 ec = ctx.eyeCentre[side];
        const float er = maxf(ctx.eyeRadius, 0.009f);
        orbitalShade += mask3(p, ec + Vec3(0.0f, er * 0.46f, -er * 0.62f), Vec3(er * 1.48f, er * 0.62f, er * 0.95f)) * 0.48f;
        /* Supraorbital palpebral crease above the upper eyelid. */
        const float latX = (p.x - ec.x) * sx;
        const float halfW = er * (feminineSkin ? 1.22f : 1.16f);
        const float u = clampf(latX / halfW, -1.05f, 1.08f);
        if (std::fabs(u) < 1.04f && p.z < ec.z - er * 0.45f) {
            const float foldY = ec.y + er * (feminineSkin ? 0.60f : 0.52f) * (1.0f - 0.50f * u * u) + 0.06f * er * u;
            palpebralFold = maxf(palpebralFold, std::exp(-std::pow((p.y - foldY) / (er * 0.065f), 2.0f)) * (1.0f - 0.45f * u * u));
            const float rimY = ec.y - er * 0.07f + er * (feminineSkin ? 0.47f : 0.42f) * (1.0f - u * u) + 0.06f * er * u;
            lashLine = maxf(lashLine, std::exp(-std::pow((p.y - rimY) / (er * 0.055f), 2.0f)) * saturate(1.0f - u * u * 0.85f));
        }
    }
    orbitalShade = saturate(orbitalShade);
    albedo = albedo.lerp(albedo * Vec3(0.86f, 0.78f, 0.79f), orbitalShade * (feminineSkin ? 0.32f : 0.22f));
    albedo = albedo * (1.0f - 0.28f * saturate(palpebralFold));
    albedo = albedo.lerp(Vec3(0.035f, 0.026f, 0.028f), saturate(lashLine) * (feminineSkin ? 0.62f : 0.34f));

    /* Subtle facial freckles only across nose/cheeks; keep arms and torso clean and blemish-free. */
    const float freckleField = fbm(n, p * 90.0f + Vec3(3.1f, 7.7f, 1.3f), 2);
    const float faceSunMask = mask3(p, Vec3(0.0f, m.y.eyeY - headH * 0.07f, -m.head.rz * 0.88f),
                                    Vec3(m.faceWidth * 0.50f, headH * 0.12f, m.head.rz * 0.45f));
    const float freckle = saturate((freckleField - 0.66f) * 5.0f) * faceSunMask * (0.18f + 0.30f * ctx.spec->skin_melanin);
    albedo = albedo.lerp(albedo * Vec3(0.68f, 0.52f, 0.44f), saturate(freckle * 0.45f));

    /* Age: gradual desaturation, more visible veins and creases over time. */
    const float age = ctx.ageFactor;
    albedo = albedo.lerp(Vec3(dot(albedo, Vec3(0.333f, 0.333f, 0.333f)) * 1.02f), age * 0.18f);

    /* Capillary detail in thin skin (temples, hands, lower legs) - fine darker lines. */
    const float veins = saturate((fbm(n, p * 42.0f + Vec3(11.0f, 0.0f, 5.0f), 3, 2.3f, 0.55f) - 0.55f) * 5.0f);
    const float thinSkin = saturate(mask3(p, Vec3(0, m.y.crownY - headH * 0.20f, -m.head.rz * 0.4f),
                                          Vec3(m.head.rx * 1.1f, m.head.rz * 0.5f, m.head.rz * 0.9f)) + blush * 0.4f);
    const Vec3 veinTint(0.72f, 0.66f, 0.74f);
    albedo = albedo.lerp(albedo * veinTint * 1.05f, veins * thinSkin * 0.18f);

    /* Anatomical sebum / oiliness roughness map:
       Real human skin is NOT uniform clay — the T-zone (nose bridge/tip, central forehead,
       inner cheeks, eyelids, upper-lip cupid's bow, chin apex) carries a glossy lipid sheen
       (roughness ~0.28-0.36), while outer cheeks, jaw, neck, and limbs remain satin-matte (~0.50-0.58). */
    float sebum = 0.0f;
    sebum += mask3(p, Vec3(0.0f, noseY + headH * 0.02f, faceFrontZ * 1.14f),
                   Vec3(m.head.rx * 0.28f, headH * 0.13f, m.head.rz * 0.48f)) * 1.00f;          /* nose bridge & tip */
    sebum += mask3(p, Vec3(0.0f, m.y.eyeY + headH * 0.16f, faceFrontZ * 0.92f),
                   Vec3(m.head.rx * 0.52f, headH * 0.12f, m.head.rz * 0.42f)) * 0.78f;          /* central forehead */
    sebum += mask3(p, Vec3(0.0f, m.y.chinY + headH * 0.06f, faceFrontZ * 0.94f),
                   Vec3(m.head.rx * 0.28f, headH * 0.07f, m.head.rz * 0.36f)) * 0.65f;          /* chin highlight */
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        /* Zygomatic cheekbone highlights & eyelids carry crisp portrait specular. */
        sebum += mask3(p, Vec3(sx * m.faceWidth * 0.34f, m.y.eyeY - headH * 0.07f, faceFrontZ * 0.80f),
                       Vec3(m.faceWidth * 0.20f, headH * 0.08f, m.head.rz * 0.38f)) * 0.72f;
        sebum += mask3(p, ctx.eyeCentre[side] + Vec3(0.0f, ctx.eyeRadius * 0.55f, -ctx.eyeRadius * 0.65f),
                       Vec3(ctx.eyeRadius * 1.30f, ctx.eyeRadius * 0.62f, ctx.eyeRadius * 0.85f)) * 0.68f;
    }
    sebum = saturate(sebum);
    const float microRoughVar = (fbm(n, p * 85.0f, 2) - 0.5f) * 0.055f;
    const float baseSkinRough = saturate(0.56f - 0.08f * ctx.spec->body_fat + 0.08f * age - 0.05f * s.curvature);

    out->albedo = albedo;
    out->roughness = clampf(lerpf(baseSkinRough, 0.27f + 0.05f * age, sebum * 0.88f) + microRoughVar, 0.22f, 0.74f);
    out->metallic = 0.0f;
    out->thickness = s.thickness;
    /* Thin facial structures (ears, nasal alae, eyelids) scatter light richly under backlighting. */
    float thinBoost = 0.0f;
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        thinBoost += mask3(p, Vec3(sx * m.head.rx * 1.04f, m.y.eyeY - headH * 0.055f, -m.head.rz * 0.10f),
                           Vec3(m.head.rx * 0.24f, m.earLength * 0.62f, m.head.rz * 0.34f)) * 0.65f;
    }
    thinBoost += mask3(p, Vec3(0.0f, noseY, faceFrontZ * 1.18f),
                       Vec3(m.head.rx * 0.24f, headH * 0.07f, m.head.rz * 0.32f)) * 0.45f;
    /* Thin anatomical structures (ears, nasal alae, eyelids, fingers) transmit and scatter light
       most strongly, while all living dermis scatters far more than cloth or hair. */
    const float thinAnatomy = 1.0f - saturate(s.thickness * 6.5f);
    out->scatterRadius = saturate(0.11f + 0.12f * thinAnatomy + thinBoost * 0.10f);
    out->tint = ctx.spec->skin_melanin;

    /* Anatomical contact & cavity ambient occlusion:
       Curvature plus key facial/body cavities (orbits, nostrils, alar crease, under-chin neck,
       ear concha, lip corners, clavicles, armpits, waist, bust) give sculptural 3D depth. */
    out->occlusion = saturate(0.58f + 0.52f * s.curvature);
    /* Orbital & lashline cavity AO. */
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        const Vec3 ec = ctx.eyeCentre[side];
        const float er = maxf(ctx.eyeRadius, 0.009f);
        out->occlusion *= 1.0f - 0.34f * mask3(p, ec + Vec3(0.0f, er * 0.25f, -er * 0.35f),
                                               Vec3(er * 1.55f, er * 1.15f, er * 1.10f));
        /* Nostril / alar groove cavity AO. */
        out->occlusion *= 1.0f - 0.36f * mask3(p, Vec3(sx * m.head.rx * 0.11f, noseY - headH * 0.022f, faceFrontZ * 1.02f),
                                               Vec3(m.head.rx * 0.12f, headH * 0.042f, m.head.rz * 0.22f));
        /* Ear concha & behind-ear shadow AO. */
        out->occlusion *= 1.0f - 0.30f * mask3(p, Vec3(sx * m.head.rx * 1.02f, m.y.eyeY - headH * 0.055f, -m.head.rz * 0.05f),
                                               Vec3(m.head.rx * 0.14f, m.earLength * 0.42f, m.head.rz * 0.24f));
        /* Armpit contact AO. */
        out->occlusion *= 1.0f - 0.28f * mask3(p, Vec3(sx * m.chest.rx * 0.92f, m.y.armpitY, m.chest.centreZ),
                                               Vec3(0.065f, 0.075f, 0.085f));
    }
    /* Submental under-chin / neck junction AO + labiomental under-lip groove AO. */
    out->occlusion *= 1.0f - 0.26f * mask3(p, Vec3(0.0f, m.y.chinY - headH * 0.03f, -m.head.rz * 0.38f),
                                           Vec3(m.jaw.rx * 0.92f, headH * 0.11f, m.head.rz * 0.62f));
    out->occlusion *= 1.0f - 0.20f * mask3(p, Vec3(0.0f, m.mouthY - headH * 0.042f, faceFrontZ * 0.94f),
                                           Vec3(m.mouthWidth * 0.55f, headH * 0.032f, m.head.rz * 0.22f));
    out->occlusion *= 1.0f - 0.18f * saturate(mask3(p, Vec3(0, m.y.waistY - 0.10f, 0), Vec3(0.22f, 0.06f, 0.16f)));
    out->occlusion *= 1.0f - 0.20f * saturate(mask3(p, Vec3(m.bustSep * 0.5f, m.y.bustY - 0.02f, -m.chest.rz * 0.8f),
                                                    Vec3(0.10f, 0.09f, 0.10f)));
    /* Soft scalp-root transition shadow along the upper forehead/temples when hair is present,
       preventing an abrupt high-contrast paste line at the hairline. */
    if (ctx.spec->hair_style > 0) {
        const float hairlineY = m.y.eyeY + headH * 0.305f;
        const float hairShadow = mask3(p, Vec3(0.0f, hairlineY, -m.head.rz * 0.72f),
                                       Vec3(m.head.rx * 0.96f, headH * 0.065f, m.head.rz * 0.52f));
        out->albedo = out->albedo.lerp(out->albedo * 0.76f + ctx.tone[REGION_HAIR] * 0.14f, hairShadow * 0.42f);
        out->occlusion *= 1.0f - 0.16f * hairShadow;
    }
    out->occlusion = clampf(out->occlusion, 0.24f, 1.0f);

    /* Micro-relief gradient: pores + fine creases. 0.4 mm pores on the face, coarser elsewhere. */
    if (s.region == REGION_SKIN) {
        const float distToHead = (p - Vec3(0, m.y.chinY + (m.y.crownY - m.y.chinY) * 0.45f, 0)).length();
        const bool face = distToHead < (m.y.crownY - m.y.chinY) * 0.95f && p.z < -m.head.rz * 0.35f;
        /* Keep pores resolvable after atlas filtering and mobile mip selection. Sub-texel
           relief at the previous 0.55 mm / 0.22 mm settings became high-frequency normal-map
           sparkle at full-body viewing distance instead of skin texture. */
        const float poreCell = face ? 0.0014f : 0.0024f;
        const float poreDepth = face ? 0.000045f : 0.000022f;
        const float pores = poreNoise(n, p, poreCell);
        const float crease = fbm(n, p * 130.0f, 3);
        /* Joint creases: grooves perpendicular to the limb axis near elbows/knees. */
        float creaseAmp = 0.0f;
        for (int s2 = 0; s2 < 2; ++s2) {
            const Chain& c = ctx.chains[s2];
            creaseAmp += mask3(p, c.elbow, Vec3(0.045f, 0.045f, 0.045f)) * 0.6f;
            creaseAmp += mask3(p, c.knee, Vec3(0.055f, 0.055f, 0.055f)) * 0.5f;
            creaseAmp += mask3(p, c.wrist, Vec3(0.035f, 0.035f, 0.035f)) * 0.55f;
            creaseAmp += mask3(p, c.ball, Vec3(0.05f, 0.03f, 0.09f)) * 0.4f;
        }
        creaseAmp += mask3(p, Vec3(0, m.mouthY + (m.y.crownY - m.y.chinY) * 0.055f, -m.head.rz * 0.95f),
                           Vec3(m.faceWidth * 0.55f, m.head.rz * 0.13f, m.head.rz * 0.5f)) * 0.35f;  /* nasolabial */
        creaseAmp += (age * 0.7f) * mask3(p, Vec3(0, m.y.crownY - (m.y.crownY - m.y.chinY) * 0.13f, -m.head.rz * 0.85f),
                                          Vec3(m.head.rx * 1.0f, m.head.rz * 0.25f, m.head.rz * 0.6f));  /* forehead lines */
        const float height = -poreDepth * (1.0f - saturate(pores * 2.2f)) - creaseAmp * (0.00035f + age * 0.0005f) *
                                                                              (0.4f + 0.6f * saturate(crease));
        /* Analytic gradient of the relief times the surface frame, so the normal map is
           metric-correct regardless of texel density. */
        const float eps = 0.0006f;
        auto h = [&](const Vec3& q) {
            const float po = poreNoise(n, q, poreCell);
            const float cr = fbm(n, q * 130.0f, 3);
            return -poreDepth * (1.0f - saturate(po * 2.2f)) -
                   creaseAmp * (0.00035f + age * 0.0005f) * (0.4f + 0.6f * saturate(cr));
        };
        const float h0 = h(p);
        (void)height;
        const float hu = h(p + s.tangent * eps);
        const float hv = h(p + s.bitangent * eps);
        out->reliefGradient = Vec3((hu - h0) / eps, (hv - h0) / eps, 0.0f);

        /* ---- Studio Body Anatomical Shading, Cavity AO & Lipid Sheen (/avatar/guides/body) ---- */
        {
            const float H = m.height;
            const float scale = H / 1.70f;
            const bool female = (m.sex == AF_SEX_FEMALE);
            const float mel = ctx.spec ? saturate(ctx.spec->skin_melanin) : 0.30f;
            const float mus = saturate(m.muscle);
            const float lean = saturate(1.08f - m.bodyFat * 2.0f);

            /* A) Body-wide satin lipid sheen on clavicles, deltoids, cleavage/pecs, abs, glutes, quads & shins
                  so skin reads with lifelike Daz/Iray studio highlights rather than flat matte clay. */
            if (p.y < m.y.chinY - 0.01f * H) {
                float bodySheen = 0.0f;
                /* Clavicle & shoulder acromion highlight */
                const float clavY = lerpf(m.y.shoulderY, m.y.neckBaseY, 0.28f);
                bodySheen = maxf(bodySheen, 0.55f * std::exp(-std::pow((p.y - clavY) / (0.024f * scale), 2.0f)) *
                                            saturate(-p.z * 14.0f));
                /* Deltoid lateral crown */
                for (int side = 0; side < 2; ++side) {
                    const Vec3 sh = ctx.chains[side].shoulder;
                    bodySheen = maxf(bodySheen, 0.50f * mask3(p, sh + Vec3(0.0f, -0.02f, -0.01f),
                                                              Vec3(m.deltoidR * 1.15f, m.deltoidR * 1.25f, m.deltoidR * 1.15f)));
                }
                /* Upper breast / pectoral slope & anterior abdominal ridge */
                if (p.z < 0.0f && p.y > m.y.hipY && p.y < m.y.armpitY) {
                    bodySheen = maxf(bodySheen, 0.42f * saturate(-s.normal.z));
                }
                /* Glute crowns & anterior thigh / shin highlights */
                if (p.z > 0.0f && p.y > m.y.crotchY - 0.04f * H && p.y < m.y.hipY + 0.04f * H) {
                    bodySheen = maxf(bodySheen, 0.48f * saturate(s.normal.z));
                }
                if (p.y > m.y.ankleY && p.y < m.y.crotchY && p.z < 0.0f) {
                    const float limbCenter = std::exp(-std::pow((std::fabs(p.x) - m.legSeparation) / (0.048f * scale), 2.0f));
                    bodySheen = maxf(bodySheen, 0.44f * limbCenter * saturate(-s.normal.z));
                }
                out->roughness = clampf(out->roughness - 0.17f * bodySheen, 0.22f, 0.78f);
            }

            /* B) Supraclavicular & jugular notch hollow AO, spine median furrow, sacral dimples & gluteal fold AO. */
            const float clavY = lerpf(m.y.shoulderY, m.y.neckBaseY, 0.28f);
            if (p.z < 0.0f && std::fabs(p.y - clavY) < 0.032f * scale) {
                const float notchMask = mask3(p, Vec3(0.0f, clavY - 0.003f, -m.neck.rz * 0.95f),
                                              Vec3(0.016f * scale, 0.014f * scale, 0.040f * scale));
                out->occlusion *= 1.0f - 0.22f * notchMask;
            }
            /* Medial breast cleavage sulcus & inframammary crease AO on exposed feminine skin. */
            if (female && m.bust > 0.05f && p.z < 0.01f &&
                p.y > m.y.underbustY - 0.06f * H && p.y < m.y.bustY + 0.05f * H) {
                const float b = saturate(m.bust);
                const float cleavMask = std::exp(-std::pow(p.x / (0.015f * scale), 2.0f)) *
                                        std::exp(-std::pow((p.y - (m.y.bustY + 0.004f * H)) / (0.042f * scale), 2.0f));
                out->occlusion *= 1.0f - (0.10f + 0.18f * b) * cleavMask;
                const float cx = m.chest.rx * (0.43f + 0.09f * b);
                const float r = m.chest.rx * (0.36f + 0.20f * b);
                const float ry = r * lerpf(0.86f, 1.04f, b);
                const float cy = m.y.bustY + 0.004f * H - 0.026f * H * b * b;
                const float imfMask = mask3(Vec3(std::fabs(p.x), p.y, p.z),
                                            Vec3(cx * 0.96f, cy - ry * 0.88f, -m.underbust.rz * 0.92f),
                                            Vec3(r * 0.82f, 0.018f * scale, 0.050f * scale));
                out->occlusion *= 1.0f - (0.12f + 0.20f * b) * imfMask;
            }
            /* Umbilicus (navel) cavity AO, warm dermal shadow & linea alba / oblique subtle relief on exposed stomach. */
            const float navelY = lerpf(m.y.hipY, m.y.waistY, 0.62f);
            if (p.z < 0.0f && std::fabs(p.x) < 0.026f && std::fabs(p.y - navelY) < 0.030f) {
                const float navMask = mask3(p, Vec3(0.0f, navelY, -m.waist.rz * 0.94f),
                                            Vec3(0.0092f * scale, 0.0132f * scale, 0.048f * scale));
                out->occlusion *= 1.0f - 0.44f * navMask;
                out->albedo = out->albedo.lerp(out->albedo * Vec3(0.66f, 0.54f, 0.52f), navMask * 0.48f);
            }
            if (p.z < 0.0f && p.y > m.y.hipY && p.y < m.y.underbustY) {
                const float lineaMask = std::exp(-std::pow(p.x / (0.0085f * scale), 2.0f)) *
                                        smoothstepf(navelY + 0.008f, navelY + 0.030f, p.y) *
                                        (1.0f - smoothstepf(m.y.underbustY - 0.030f, m.y.underbustY, p.y));
                out->occlusion *= 1.0f - (0.06f + 0.10f * lean * mus) * lineaMask;
                /* Subtle rectus abdominis tendinous intersections on athletic/muscular builds. */
                if (mus > 0.52f && lean > 0.35f && std::fabs(p.x) < 0.062f * scale) {
                    const float tend = std::pow(0.5f + 0.5f * std::sin((p.y - navelY) * (6.2831853f / (0.048f * scale))), 4.0f);
                    const float latEdge = std::exp(-std::pow((std::fabs(p.x) - 0.046f * scale) / (0.009f * scale), 2.0f));
                    const float abDef = (mus - 0.48f) * lean;
                    out->occlusion *= 1.0f - 0.14f * abDef * (tend * 0.65f + latEdge * 0.85f);
                }
            }
            /* Posterior spine furrow, lumbar sacral Venus dimples & subgluteal fold AO. */
            if (p.z > 0.0f && p.y > m.y.hipY && p.y < m.y.neckBaseY) {
                const float spineMask = std::exp(-std::pow(p.x / (0.011f * scale), 2.0f));
                out->occlusion *= 1.0f - 0.12f * spineMask;
                const float dimpY = lerpf(m.y.hipY, m.y.waistY, 0.44f);
                const float dimpMask = mask3(Vec3(std::fabs(p.x), p.y, p.z),
                                             Vec3(0.034f * scale, dimpY, m.waist.rz * 0.92f),
                                             Vec3(0.012f * scale, 0.013f * scale, 0.045f * scale));
                out->occlusion *= 1.0f - 0.22f * dimpMask;
            }
            if (p.z > 0.0f && std::fabs(p.y - (m.y.crotchY - 0.016f * H)) < 0.024f * scale) {
                const float gluteFold = std::exp(-std::pow((p.y - (m.y.crotchY - 0.016f * H)) / (0.011f * scale), 2.0f)) *
                                        smoothstepf(0.015f, 0.045f, std::fabs(p.x));
                out->occlusion *= 1.0f - 0.24f * gluteFold;
            }

            /* C) Garter suspender straps + silver clips crossing the bare upper thigh on CORSET(11) & LACE_LINGERIE(15)! */
            if (female && (ctx.outfit == AF_OUTFIT_CORSET || ctx.outfit == AF_OUTFIT_LACE_LINGERIE)) {
                const float stockingTop = m.y.kneeY + m.thighLen * ((ctx.outfit == AF_OUTFIT_LACE_LINGERIE) ? 0.36f : 0.34f);
                const float upperLim = m.y.crotchY + 0.01f * H;
                if (p.y > stockingTop - 0.008f && p.y < upperLim) {
                    const float strapX = m.legSeparation * 1.02f;
                    const float dxStrap = std::fabs(std::fabs(p.x) - strapX);
                    if (dxStrap < 0.0080f * scale && std::fabs(p.z) > 0.025f) {
                        if (p.y < stockingTop + 0.016f && dxStrap < 0.0068f * scale) {
                            /* Gleaming silver garter clip! */
                            out->albedo = Vec3(0.66f, 0.68f, 0.73f);
                            out->roughness = 0.18f;
                            out->metallic = 0.84f;
                            out->scatterRadius = 0.0f;
                        } else {
                            /* Sleek black satin elastic garter suspender strap! */
                            out->albedo = Vec3(0.016f, 0.014f, 0.020f);
                            out->roughness = 0.28f;
                            out->scatterRadius = 0.0f;
                            out->occlusion *= 0.85f;
                        }
                    }
                }
            }

            /* D) Male bare-chested swimwear (AF_OUTFIT_SWIMWEAR) pectoral nipple/areola pigmentation. */
            if (!female && ctx.outfit == AF_OUTFIT_SWIMWEAR && p.z < 0.01f &&
                p.y > m.y.underbustY - 0.04f * H && p.y < m.y.armpitY) {
                const float nipX = m.chest.rx * 0.50f;
                const float nipY = m.y.bustY - 0.006f * H;
                const float areolaR = 0.0110f * scale;
                const float radial = std::sqrt((std::fabs(p.x) - nipX) * (std::fabs(p.x) - nipX) + (p.y - nipY) * (p.y - nipY));
                if (radial < areolaR * 1.30f) {
                    const float areolaMask = 1.0f - smoothstepf(areolaR * 0.65f, areolaR * 1.12f, radial);
                    const Vec3 fairRose = out->albedo * Vec3(0.72f, 0.46f, 0.44f) + Vec3(0.036f, 0.008f, 0.010f);
                    const Vec3 deepUmber = out->albedo * Vec3(0.50f, 0.40f, 0.36f);
                    const Vec3 areolaCol = fairRose.lerp(deepUmber, smoothstepf(0.12f, 0.78f, mel));
                    out->albedo = out->albedo.lerp(areolaCol, areolaMask * 0.82f);
                    out->roughness = clampf(lerpf(out->roughness, 0.44f, areolaMask * 0.60f), 0.22f, 0.74f);
                }
            }
        }

        /* ---- Unclothed Adult Anatomical Shading (AF_OUTFIT_NONE, age >= 18) ---- */
        if (ctx.outfit == AF_OUTFIT_NONE && ctx.spec && ctx.spec->age_years >= 18.0f) {
            const float H = m.height;
            const float scale = H / 1.70f;
            const bool female = (m.sex == AF_SEX_FEMALE);
            const float mel = saturate(ctx.spec->skin_melanin);

            /* 1) Areola & nipple melanin-calibrated pigmentation, Montgomery micro-relief & inframammary AO. */
            if (p.z < 0.02f && p.y > m.y.underbustY - 0.08f * H && p.y < m.y.armpitY + 0.02f * H) {
                float nipX = 0.0f;
                float nipY = 0.0f;
                float areolaR = 0.0115f * scale;
                if (female && m.bust > 0.02f) {
                    const float b = saturate(m.bust);
                    const float r = m.chest.rx * (0.36f + 0.20f * b);
                    const float ry = r * lerpf(0.86f, 1.04f, b);
                    const float cx = m.chest.rx * (0.43f + 0.09f * b);
                    const float cy = m.y.bustY + 0.004f * H - 0.026f * H * b * b;
                    nipX = cx * 1.03f;
                    nipY = cy - ry * (0.03f + 0.05f * b);
                    areolaR = (0.0165f + 0.0055f * b) * scale;

                    /* Inframammary fold & medial cleavage contact AO. */
                    const float imfMask = mask3(
                        Vec3(std::fabs(p.x), p.y, p.z),
                        Vec3(cx * 0.96f, cy - ry * 0.88f, -m.underbust.rz * 0.92f),
                        Vec3(r * 0.85f, 0.020f * scale, 0.055f * scale));
                    out->occlusion *= 1.0f - (0.14f + 0.22f * b) * imfMask;
                } else {
                    nipX = m.chest.rx * 0.50f;
                    nipY = m.y.bustY - 0.006f * H;
                    areolaR = 0.0110f * scale;
                }

                const float dx = std::fabs(p.x) - nipX;
                const float dy = p.y - nipY;
                const float radial = std::sqrt(dx * dx + dy * dy);
                if (radial < areolaR * 1.35f) {
                    const float areolaMask = 1.0f - smoothstepf(areolaR * 0.68f, areolaR * 1.12f, radial);
                    const float nipR = (female ? 0.0066f : 0.0056f) * scale;
                    const float nipMask = 1.0f - smoothstepf(nipR * 0.60f, nipR * 1.15f, radial);
                    const Vec3 fairRose = out->albedo * Vec3(0.74f, 0.45f, 0.43f) + Vec3(0.048f, 0.010f, 0.012f);
                    const Vec3 deepUmber = out->albedo * Vec3(0.50f, 0.40f, 0.36f);
                    const Vec3 areolaCol = fairRose.lerp(deepUmber, smoothstepf(0.12f, 0.78f, mel));
                    const Vec3 papillaCol = areolaCol * Vec3(0.84f, 0.76f, 0.76f);

                    out->albedo = out->albedo.lerp(areolaCol, areolaMask * 0.86f);
                    out->albedo = out->albedo.lerp(papillaCol, nipMask * 0.72f);
                    out->roughness = clampf(lerpf(out->roughness, 0.43f, areolaMask * 0.65f), 0.20f, 0.74f);
                    /* Subtle crease shadow around the base of the papilla. */
                    const float ringMask = std::exp(-std::pow((radial - nipR * 1.05f) / maxf(nipR * 0.40f, 1e-4f), 2.0f));
                    out->occlusion *= 1.0f - 0.22f * ringMask * areolaMask;

                    /* Fine Montgomery-tubercle micro-relief inside the areola. */
                    auto montH = [&](const Vec3& q) {
                        return 0.00018f * areolaMask * (1.0f - nipMask * 0.6f) * saturate(fbm(n, q * 340.0f, 2));
                    };
                    const float mh0 = montH(p);
                    const float mhu = montH(p + s.tangent * eps);
                    const float mhv = montH(p + s.bitangent * eps);
                    out->reliefGradient = out->reliefGradient + Vec3((mhu - mh0) / eps, (mhv - mh0) / eps, 0.0f);
                }
            }

            /* 2) Umbilicus (navel) cavity AO & warm dermal shadow. */
            const float navelY = lerpf(m.y.hipY, m.y.waistY, 0.62f);
            if (p.z < 0.0f && std::fabs(p.x) < 0.025f && std::fabs(p.y - navelY) < 0.028f) {
                const float navMask = mask3(p, Vec3(0.0f, navelY, -m.waist.rz * 0.94f),
                                            Vec3(0.0095f * scale, 0.0130f * scale, 0.045f * scale));
                out->occlusion *= 1.0f - 0.42f * navMask;
                out->albedo = out->albedo.lerp(out->albedo * Vec3(0.68f, 0.56f, 0.54f), navMask * 0.45f);
            }

            /* 3) Inguinal crease & pelvic anatomical cavity shading. */
            if (p.y > m.y.crotchY - 0.035f * H && p.y < m.y.hipY + 0.02f * H && std::fabs(p.x) < 0.11f) {
                if (female && p.z < 0.05f) {
                    const float cleftMask = mask3(p, Vec3(0.0f, m.y.crotchY - 0.002f * H, -m.hip.rz * 0.62f),
                                                  Vec3(0.0060f * scale, 0.016f * scale, 0.045f * scale));
                    out->occlusion *= 1.0f - 0.30f * cleftMask;
                    out->albedo = out->albedo.lerp(out->albedo * Vec3(0.76f, 0.62f, 0.60f), cleftMask * 0.36f);
                    /* Subtle diagonal inguinal V-line AO framing the mons triangle. */
                    const float vY = m.y.crotchY - 0.002f * H + std::fabs(p.x) * 1.15f;
                    const float ingMask = std::exp(-std::pow((p.y - vY) / maxf(0.012f * scale, 1e-4f), 2.0f)) *
                                          smoothstepf(0.008f * scale, 0.025f * scale, std::fabs(p.x)) *
                                          (1.0f - smoothstepf(0.055f * scale, 0.085f * scale, std::fabs(p.x))) *
                                          (1.0f - smoothstepf(-m.hip.rz * 0.35f, 0.0f, p.z));
                    out->occlusion *= 1.0f - 0.16f * ingMask;
                } else if (!female && p.z < 0.05f) {
                    const float groinCrease = mask3(
                        Vec3(std::fabs(p.x), p.y, p.z),
                        Vec3(0.024f * scale, m.y.crotchY + 0.002f * H, -m.hip.rz * 0.70f),
                        Vec3(0.016f * scale, 0.028f * scale, 0.050f * scale));
                    out->occlusion *= 1.0f - 0.32f * groinCrease;
                }
            }
            out->occlusion = clampf(out->occlusion, 0.20f, 1.0f);
        }

        /* ---- Optional Studio Cosmetics, Scars, Makeup, Cyberware, Tattoos & Piercings ---- */
        if (ctx.fx.anyActive()) {
            const CosmeticFx& fx = ctx.fx;
            /* 1) Skin Details: 1=Freckles boost, 2=Dewy glass sheen, 3=Synth porcelain */
            if (fx.skinDetail == 1) {
                const float fField = fbm(n, p * 105.0f + Vec3(5.3f, 2.1f, 8.9f), 2);
                const float fSpots = saturate((fField - 0.56f) * 6.5f) * faceSunMask;
                out->albedo = out->albedo.lerp(out->albedo * Vec3(0.56f, 0.39f, 0.31f), fSpots * 0.72f);
            } else if (fx.skinDetail == 2) {
                out->roughness = clampf(out->roughness * 0.76f, 0.16f, 0.62f);
            } else if (fx.skinDetail == 3) {
                out->albedo = out->albedo.lerp(Vec3(0.76f, 0.75f, 0.80f), 0.16f);
                out->roughness = clampf(out->roughness * 0.84f, 0.20f, 0.50f);
            }

            /* 2) Makeup: smoky eyeliner, metallic accent eyeshadow & sculpted cheek highlight */
            if (fx.makeup > 0) {
                const float mkInt = clampf(static_cast<float>(fx.makeup) / 4.0f, 0.35f, 1.0f);
                for (int side = 0; side < 2; ++side) {
                    const float sx = (side == 0) ? 1.0f : -1.0f;
                    const Vec3 ec = ctx.eyeCentre[side];
                    const float er = maxf(ctx.eyeRadius, 0.009f);
                    /* Smoky winged liner hugging palpebral rim & outer corner */
                    const float liner = mask3(p, ec + Vec3(sx * er * 0.32f, er * 0.18f, -er * 0.78f),
                                              Vec3(er * 1.48f, er * 0.56f, er * 0.85f));
                    out->albedo = out->albedo.lerp(Vec3(0.018f, 0.014f, 0.024f), saturate(liner * 0.88f * mkInt));
                    if (fx.makeup >= 2) {
                        /* Metallic neon-violet / accent upper eyelid shadow */
                        const float lid = mask3(p, ec + Vec3(sx * er * 0.18f, er * 0.68f, -er * 0.72f),
                                                Vec3(er * 1.55f, er * 0.72f, er * 0.90f));
                        out->albedo = out->albedo.lerp(fx.accent * 0.85f, saturate(lid * 0.68f * mkInt));
                        out->roughness = lerpf(out->roughness, 0.22f, saturate(lid * 0.60f * mkInt));
                        out->metallic = maxf(out->metallic, saturate(lid * 0.32f * mkInt));
                    }
                }
            }

            /* 3) Scars: surface-projected diagonal brow / cheek / chin / nose dermal scar lines */
            if (fx.scars > 0 && p.z < m.head.centreZ - m.head.rz * 0.18f) {
                float scarMask = 0.0f;
                auto seg2 = [](float px, float py, float ax, float ay, float bx, float by) {
                    const float dx = bx - ax, dy = by - ay;
                    const float den = dx * dx + dy * dy;
                    const float t = den < 1e-10f ? 0.0f : clampf(((px - ax) * dx + (py - ay) * dy) / den, 0.0f, 1.0f);
                    const float rx = px - (ax + dx * t), ry = py - (ay + dy * t);
                    return std::sqrt(rx * rx + ry * ry);
                };
                /* Left eyebrow slash */
                const Vec3 le = ctx.eyeCentre[1];
                scarMask = maxf(scarMask, 1.0f - smoothstepf(0.0010f, 0.0024f,
                    seg2(p.x, p.y, le.x - 0.011f, le.y + 0.025f, le.x - 0.005f, le.y - 0.010f)));
                if (fx.scars >= 2) {
                    /* Cheekbone diagonal dueling scar */
                    const Vec3 re = ctx.eyeCentre[0];
                    scarMask = maxf(scarMask, 1.0f - smoothstepf(0.0010f, 0.0025f,
                        seg2(p.x, p.y, re.x + 0.008f, re.y - 0.016f, re.x + 0.030f, re.y - 0.044f)));
                }
                if (fx.scars >= 3) {
                    scarMask = maxf(scarMask, 1.0f - smoothstepf(0.0009f, 0.0022f,
                        seg2(p.x, p.y, -0.010f, m.mouthY - 0.009f, -0.017f, m.y.chinY + 0.012f)));
                }
                if (fx.scars >= 4) {
                    scarMask = maxf(scarMask, 1.0f - smoothstepf(0.0010f, 0.0024f,
                        seg2(p.x, p.y, -0.016f, noseY + headH * 0.034f, 0.016f, noseY + headH * 0.024f)));
                }
                if (scarMask > 0.01f) {
                    const Vec3 scarCol = out->albedo.lerp(Vec3(0.86f, 0.64f, 0.62f), 0.45f);
                    out->albedo = out->albedo.lerp(scarCol, scarMask * 0.85f);
                    out->roughness = lerpf(out->roughness, 0.30f, scarMask * 0.80f);
                    out->reliefGradient += Vec3(scarMask * 0.35f, -scarMask * 0.25f, 0.0f);
                }
            }

            /* 4) Face Paint: tactical/cyber stripes (1..6) OR Gothic Vampire Blood Tears (7)! */
            if (fx.facePaint == 7 && face) {
                /* Deep smoky crimson-charcoal orbital shadow ringing both eyes. */
                float eyeRing = 0.0f;
                for (int s = 0; s < 2; ++s) {
                    const Vec3 ec = ctx.eyeCentre[s];
                    const float dx = (p.x - ec.x) / (m.eyeRadius * 2.15f);
                    const float dy = (p.y - (ec.y - m.eyeRadius * 0.12f)) / (m.eyeRadius * 1.45f);
                    const float r2 = dx * dx + dy * dy;
                    eyeRing = maxf(eyeRing, 1.0f - smoothstepf(0.42f, 1.15f, r2));
                }
                const Vec3 smokyRim(0.055f, 0.008f, 0.012f);
                out->albedo = out->albedo.lerp(smokyRim, eyeRing * 0.72f);

                /* Multi-rivulet glossy crimson blood tears streaming down from the lower eyelids
                   across both cheeks and from the outer mouth corners toward the chin! */
                float tearMask = 0.0f;
                for (int s = 0; s < 2; ++s) {
                    const float sx = (s == 0) ? 1.0f : -1.0f;
                    const Vec3 ec = ctx.eyeCentre[s];
                    if (p.y < ec.y - m.eyeRadius * 0.35f && p.y > m.y.chinY + headH * 0.06f) {
                        const float dropFrac = saturate((ec.y - p.y) / (headH * 0.34f));
                        const float wobble = (fbm(n, Vec3(p.x * 85.0f, p.y * 55.0f, p.z * 60.0f), 2) - 0.5f) * 0.0038f;
                        static const float kStreamOff[4] = {-0.62f, -0.15f, 0.32f, 0.78f};
                        static const float kStreamLen[4] = {0.72f, 0.98f, 0.88f, 0.62f};
                        for (int k = 0; k < 4; ++k) {
                            const float trackX = ec.x + sx * (m.eyeRadius * kStreamOff[k] + dropFrac * 0.004f) + wobble;
                            const float width = lerpf(0.0022f, 0.0010f, dropFrac);
                            const float rib = 1.0f - smoothstepf(width * 0.45f, width * 1.35f, std::fabs(p.x - trackX));
                            const float lenFade = 1.0f - smoothstepf(kStreamLen[k] * 0.75f, kStreamLen[k], dropFrac);
                            tearMask = maxf(tearMask, rib * lenFade);
                        }
                    }
                    /* Mouth-corner blood trails down to the jawline. */
                    if (p.y < m.mouthY + 0.003f && p.y > m.y.chinY + headH * 0.02f) {
                        const float mDrop = saturate((m.mouthY - p.y) / (headH * 0.16f));
                        const float mWobble = (fbm(n, Vec3(p.x * 110.0f, p.y * 70.0f, 1.3f), 2) - 0.5f) * 0.0024f;
                        const float cornerX = sx * m.mouthWidth * 0.40f + mWobble;
                        const float mRib = 1.0f - smoothstepf(0.0012f, 0.0030f, std::fabs(p.x - cornerX));
                        const float mLen = 1.0f - smoothstepf(0.70f, 1.0f, mDrop);
                        tearMask = maxf(tearMask, mRib * mLen * 0.92f);
                    }
                }
                const float frontFace = smoothstepf(0.15f, 0.48f, -s.normal.z);
                const float blood = saturate(tearMask * frontFace);
                const Vec3 bloodCol = Vec3(0.24f, 0.008f, 0.012f).lerp(Vec3(0.08f, 0.004f, 0.006f), fbm(n, p * 180.0f, 2));
                out->albedo = out->albedo.lerp(bloodCol, blood * 0.92f);
                out->roughness = lerpf(out->roughness, 0.11f, blood * 0.90f);
                out->reliefGradient += Vec3(0.0f, -blood * 0.22f, 0.0f);
            } else if (fx.facePaint > 0 && face) {
                const float stripeY = m.y.eyeY - headH * 0.115f;
                const float band1 = 1.0f - smoothstepf(0.0035f, 0.0065f, std::fabs(p.y - stripeY - std::fabs(p.x) * 0.18f));
                const float band2 = (fx.facePaint >= 2)
                    ? (1.0f - smoothstepf(0.0022f, 0.0045f, std::fabs(p.y - (stripeY - 0.011f) - std::fabs(p.x) * 0.18f)))
                    : 0.0f;
                const float cheekZone = smoothstepf(0.008f, 0.022f, std::fabs(p.x)) * (1.0f - smoothstepf(m.faceWidth * 0.42f, m.faceWidth * 0.52f, std::fabs(p.x)));
                const float paintMask = saturate((band1 + band2) * cheekZone);
                const Vec3 paintCol = (fx.facePaint >= 3) ? fx.accent : Vec3(0.025f, 0.022f, 0.032f);
                out->albedo = out->albedo.lerp(paintCol, paintMask * 0.88f);
                out->roughness = lerpf(out->roughness, 0.42f, paintMask * 0.70f);
            }

            /* 5) Cyberware: subdermal titanium seams + neon temple/neck/clavicle/arm circuitry! */
            if (fx.cyber > 0) {
                auto seg2 = [](float px, float py, float ax, float ay, float bx, float by) {
                    const float dx = bx - ax, dy = by - ay;
                    const float den = dx * dx + dy * dy;
                    const float t = den < 1e-10f ? 0.0f : clampf(((px - ax) * dx + (py - ay) * dy) / den, 0.0f, 1.0f);
                    const float rx = px - (ax + dx * t), ry = py - (ay + dy * t);
                    return std::sqrt(rx * rx + ry * ry);
                };
                float seam = 0.0f;
                float glow = 0.0f;
                const float ax = std::fabs(p.x);
                if (distToHead < headH * 1.05f && p.z < m.head.centreZ + m.head.rz * 0.12f) {
                    const bool allowedSide = (fx.cyber >= 2) || (p.x < -0.005f); /* level 1 = shaved -X side */
                    if (allowedSide && ax > m.faceWidth * 0.24f) {
                        const float yEye = m.y.eyeY;
                        const float zFront = m.head.centreZ - m.head.rz * 0.76f;
                        const float zMid   = m.head.centreZ - m.head.rz * 0.34f;
                        const float zTemple = m.head.centreZ - m.head.rz * 0.10f;
                        seam = maxf(seam, 1.0f - smoothstepf(0.0009f, 0.0020f,
                            seg2(p.z, p.y, zTemple, yEye + headH * 0.17f, zMid, yEye + headH * 0.03f)));
                        seam = maxf(seam, 1.0f - smoothstepf(0.0009f, 0.0020f,
                            seg2(p.z, p.y, zMid, yEye + headH * 0.03f, zFront, yEye - headH * 0.10f)));
                        if (fx.cyber >= 2) {
                            seam = maxf(seam, 1.0f - smoothstepf(0.0009f, 0.0020f,
                                seg2(p.z, p.y, zFront, yEye - headH * 0.10f, zMid, m.y.chinY + headH * 0.06f)));
                        }
                        const float ringR = std::sqrt(std::pow(p.z - (zTemple - 0.012f), 2.0f) +
                                                      std::pow(p.y - (yEye + headH * 0.13f), 2.0f));
                        glow = maxf(glow, 1.0f - smoothstepf(0.0010f, 0.0024f, std::fabs(ringR - 0.009f)));
                        glow = maxf(glow, 1.0f - smoothstepf(0.0012f, 0.0028f, ringR));
                        glow = maxf(glow, 1.0f - smoothstepf(0.0009f, 0.0022f,
                            seg2(p.z, p.y, zTemple - 0.012f, yEye + headH * 0.13f, zMid, yEye + headH * 0.06f)));
                    }
                }
                /* Full-body cybernetic circuitry & subdermal chrome plating seams (fx.cyber >= 3,
                   matching /avatar/female/17.jpg & /avatar/cyborgs/3.jpg!). */
                if (fx.cyber >= 3 && p.y < m.y.chinY && p.y > m.y.kneeY - 0.10f) {
                    /* Neck-to-clavicle-to-sternum glowing circuit traces */
                    if (p.z < 0.02f && p.y > m.y.waistY) {
                        glow = maxf(glow, 1.0f - smoothstepf(0.0016f, 0.0038f,
                            seg2(ax, p.y, m.neck.rx * 0.55f, m.y.chinY - 0.01f, m.chest.rx * 0.65f, m.y.neckBaseY - 0.02f)));
                        glow = maxf(glow, 1.0f - smoothstepf(0.0016f, 0.0038f,
                            seg2(ax, p.y, m.chest.rx * 0.65f, m.y.neckBaseY - 0.02f, 0.024f, m.y.bustY)));
                        seam = maxf(seam, 1.0f - smoothstepf(0.0014f, 0.0032f,
                            std::fabs(p.y - m.y.neckBaseY + 0.015f)));
                    }
                    /* Subdermal arm & shoulder circuit traces */
                    for (int s2 = 0; s2 < 2; ++s2) {
                        const Chain& c = ctx.chains[s2];
                        const float armDist = segDist3(p, c.shoulder, c.wrist);
                        if (armDist < 0.075f) {
                            const float ring = std::fabs(std::fmod(p.y + 100.0f, 0.11f) - 0.055f);
                            seam = maxf(seam, 1.0f - smoothstepf(0.0014f, 0.0032f, ring));
                            const float vein = std::fabs(p.z - c.elbow.z + 0.012f * std::sin(p.y * 42.0f));
                            glow = maxf(glow, (1.0f - smoothstepf(0.0015f, 0.0036f, vein)) * 0.85f);
                        }
                    }
                }
                if (seam > 0.01f) {
                    out->albedo = out->albedo.lerp(Vec3(0.05f, 0.06f, 0.09f), seam * 0.92f);
                    out->metallic = maxf(out->metallic, seam * 0.85f);
                    out->roughness = lerpf(out->roughness, 0.16f, seam * 0.85f);
                    out->occlusion *= 1.0f - 0.38f * seam;
                    out->reliefGradient += Vec3(-seam * 0.45f, seam * 0.30f, 0.0f);
                }
                if (glow > 0.01f) {
                    const Vec3 neonCore = (fx.accent * 2.4f + Vec3(0.22f, 0.18f, 0.32f)).minv(Vec3(1.0f, 1.0f, 1.0f));
                    out->albedo = out->albedo.lerp(neonCore, saturate(glow));
                    out->roughness = lerpf(out->roughness, 0.08f, saturate(glow));
                    out->occlusion = lerpf(out->occlusion, 1.0f, saturate(glow));
                }
            }

            /* 6) Tattoos: collarbone, sleeve mandala, Gothic filigree, Dragon back, Skull back & Doll stitches! */
            if (fx.tattoo > 0) {
                const float ax = std::fabs(p.x);
                const float geoA = std::sin(p.y * 155.0f + ax * 120.0f);
                const float geoB = std::cos(p.z * 140.0f - p.y * 95.0f);
                const float sleevePattern = saturate((geoA * geoB - 0.24f) * 6.0f);
                float ink = 0.0f;

                if (fx.tattoo <= 4 && p.y < m.y.chinY + 0.008f && p.y > m.y.hipY - 0.06f) {
                    /* Collarbone / lateral neck botanical ink (levels 1..4) */
                    const float neckZone = mask3(p, Vec3(-m.neck.rx * 0.85f, m.y.neckBaseY + 0.035f, m.neck.centreZ),
                                                 Vec3(0.055f, 0.055f, 0.055f));
                    ink = maxf(ink, sleevePattern * neckZone);

                    /* Sleeve mandala & sacred-geometry bands (levels 2 & 4) */
                    if (fx.tattoo == 2 || fx.tattoo == 4) {
                        for (int s2 = 0; s2 < 2; ++s2) {
                            const Chain& c = ctx.chains[s2];
                            const float armZone = 1.0f - smoothstepf(0.045f, 0.075f, segDist3(p, c.shoulder, c.wrist));
                            ink = maxf(ink, sleevePattern * armZone);
                        }
                    }
                }

                /* Ornate Gothic Cathedral Spine, Scapula & Sternum Filigree (levels 3 & 4, matching /avatar/female/6.jpg!) */
                if ((fx.tattoo == 3 || fx.tattoo == 4) && p.y < m.y.chinY + 0.008f && p.y > m.y.hipY - 0.06f) {
                    if (p.z > 0.01f && p.y > m.y.waistY - 0.02f && p.y < m.y.neckBaseY + 0.01f) {
                        const float backMidY = lerpf(m.y.waistY, m.y.neckBaseY, 0.58f);
                        const float dy = p.y - backMidY;
                        const float wingEnv = m.chest.rx * 0.84f * std::exp(-std::pow(dy / 0.14f, 2.0f))
                                            + 0.018f * std::exp(-std::pow(dy / 0.24f, 2.0f));
                        if (ax < wingEnv) {
                            const float r = std::sqrt(ax * ax + dy * dy * 0.65f);
                            const float theta = std::atan2(dy, ax + 1e-4f);
                            const float rose = std::sin(r * 195.0f) * std::cos(theta * 8.0f + r * 45.0f);
                            const float lace = std::sin(ax * 240.0f - std::fabs(dy) * 160.0f);
                            const float spineLine = 1.0f - smoothstepf(0.0025f, 0.0055f, ax);
                            const float backFiligree = saturate(maxf(spineLine * 0.9f, (rose * 0.65f + lace * 0.45f - 0.10f) * 5.0f));
                            const float borderFade = 1.0f - smoothstepf(wingEnv * 0.72f, wingEnv, ax);
                            ink = maxf(ink, backFiligree * borderFade);
                        }
                    }
                    /* Underbust / sternum chandelier filigree */
                    if (p.z < -0.02f && p.y > m.y.waistY + 0.02f && p.y < m.y.bustY + 0.02f) {
                        const float stY = m.y.underbustY - 0.015f;
                        const float dy = p.y - stY;
                        const float stWidth = 0.075f * std::exp(-std::pow(dy / 0.055f, 2.0f));
                        if (ax < stWidth) {
                            const float chandelier = saturate((std::sin(ax * 260.0f) * std::cos(dy * 220.0f) - 0.18f) * 5.5f);
                            const float centerDrop = (1.0f - smoothstepf(0.0020f, 0.0045f, ax)) *
                                                     (1.0f - smoothstepf(0.045f, 0.065f, std::fabs(dy)));
                            ink = maxf(ink, maxf(chandelier, centerDrop) * (1.0f - smoothstepf(stWidth * 0.7f, stWidth, ax)));
                        }
                    }
                } else if (fx.tattoo == 5) {
                    /* Style 5: Full Eastern Dragon Back Piece (spanning nape -> shoulder blades -> lumbar/hip!) */
                    if (p.z > 0.01f && p.y > m.y.hipY - 0.03f && p.y < m.y.neckBaseY + 0.02f) {
                        const float spanH = maxf(0.20f, m.y.neckBaseY - m.y.hipY);
                        const float ty = saturate((p.y - m.y.hipY) / spanH);
                        /* Sinuous S-curve dragon body coiling down the spine! */
                        const float coilX = 0.058f * std::sin(ty * 9.8f + 0.45f) * std::sin(ty * 3.14159f);
                        const float bodyR = lerpf(0.014f, 0.030f, std::sin(ty * 3.14159f));
                        const float dSpine = std::fabs(p.x - coilX);
                        if (dSpine < bodyR * 1.45f) {
                            const float scales = 0.5f + 0.5f * std::sin((p.x - coilX) * 420.0f) * std::cos(p.y * 380.0f);
                            const float outline = std::exp(-sqf((dSpine - bodyR * 0.85f) / 0.0038f));
                            const float dorsalFin = (std::fmod(p.y + 100.0f, 0.018f) < 0.005f) ? std::exp(-sqf((dSpine - bodyR * 1.15f) / 0.004f)) : 0.0f;
                            const float fill = (dSpine < bodyR * 0.85f) ? saturate((scales - 0.25f) * 2.2f) * 0.82f : 0.0f;
                            ink = maxf(ink, maxf(maxf(outline, dorsalFin), fill));
                        }
                        /* Sweeping dragon claws & wind-cloud whorls across the shoulder blades & ribs! */
                        if (ax < 0.145f) {
                            const float cloud = std::sin(p.x * 95.0f + std::sin(p.y * 65.0f) * 1.8f) * std::cos(p.y * 82.0f);
                            const float cloudMask = saturate((cloud - 0.52f) * 4.5f) *
                                                    (1.0f - smoothstepf(0.09f, 0.145f, ax)) * std::sin(ty * 3.14159f);
                            ink = maxf(ink, cloudMask * 0.85f);
                        }
                    }
                } else if (fx.tattoo == 6) {
                    /* Style 6: Gothic Anatomical Skull Back Emblem + Full Botanical Rose Arm Sleeves! */
                    if (p.z > 0.015f && p.y > m.y.waistY && p.y < m.y.neckBaseY) {
                        const float cy = lerpf(m.y.waistY, m.y.neckBaseY, 0.62f);
                        const float dx = ax, dy = p.y - cy;
                        /* Cranium dome + cheekbones + jaw */
                        const float cranium = sqf(dx / 0.068f) + sqf((dy - 0.022f) / 0.072f);
                        const float jaw = sqf(dx / 0.042f) + sqf((dy + 0.055f) / 0.038f);
                        const float skullShape = minf(cranium, jaw);
                        if (skullShape < 1.15f) {
                            /* Dark hollow eye sockets & nasal piriform cavity! */
                            const float eyeHole = sqf((dx - 0.026f) / 0.018f) + sqf((dy - 0.008f) / 0.016f);
                            const float noseHole = sqf(dx / 0.011f) + sqf((dy + 0.020f) / 0.015f);
                            const float teeth = (std::fabs(dy + 0.056f) < 0.010f && dx < 0.030f)
                                ? saturate(std::sin(p.x * 620.0f) * 2.0f) : 0.0f;
                            const float rim = std::exp(-sqf((skullShape - 0.92f) / 0.12f));
                            float sInk = maxf(rim * 0.95f, (eyeHole < 1.0f || noseHole < 1.0f) ? 0.95f : 0.28f * fbm(n, p * 90.0f, 2));
                            sInk = maxf(sInk, teeth * 0.85f);
                            ink = maxf(ink, sInk);
                        } else if (skullShape < 2.4f) {
                            /* Radiating gothic rose & thorn filigree halo around the skull! */
                            const float rose = std::sin(dx * 210.0f) * std::cos(dy * 210.0f);
                            ink = maxf(ink, saturate((rose - 0.28f) * 4.2f) * (1.0f - smoothstepf(1.2f, 2.4f, skullShape)));
                        }
                    }
                    /* Full-arm dark botanical rose sleeves on both arms! */
                    for (int side = 0; side < 2; ++side) {
                        const Chain& c = ctx.chains[side];
                        const Vec3 axisArm = (c.wrist - c.shoulder).normalizedOr(Vec3(0.0f, -1.0f, 0.0f));
                        const float along = (p - c.shoulder).dot(axisArm);
                        const float reach = (c.wrist - c.shoulder).length();
                        const float dArm = segDist3(p, c.shoulder, c.wrist);
                        if (along > 0.01f && along < reach * 0.92f && dArm < m.upperArmR * 1.45f) {
                            const float around = std::atan2(p.z - c.shoulder.z, p.x - c.shoulder.x);
                            const float petals = std::sin(around * 6.0f + std::sin(along * 48.0f) * 1.6f) * std::cos(along * 135.0f);
                            const float vine = std::fabs(std::sin(around * 3.0f + along * 52.0f));
                            const float cuffFade = smoothstepf(0.01f, 0.04f, along) * (1.0f - smoothstepf(reach * 0.84f, reach * 0.92f, along));
                            ink = maxf(ink, saturate(maxf((petals - 0.12f) * 3.4f, (0.16f - vine) * 6.0f)) * cuffFade);
                        }
                    }
                } else if (fx.tattoo == 7) {
                    /* Style 7: Stitched Gothic Porcelain Doll Body Seams (cross-hatched sutures on cheek, neck, arms & thighs!) */
                    float seamDist = 1.0f;
                    /* Neck choker suture */
                    if (p.y > m.y.neckBaseY && p.y < m.y.chinY) {
                        seamDist = minf(seamDist, std::fabs(p.y - lerpf(m.y.neckBaseY, m.y.chinY, 0.42f)));
                    }
                    /* Left cheek & mouth corner smile stitch */
                    if (face && p.x < -0.012f) {
                        seamDist = minf(seamDist, std::fabs((p.y - m.mouthY) - (-p.x - m.mouthWidth * 0.45f) * 0.52f));
                    }
                    /* Asymmetric elbow/forearm & mid-thigh patchwork doll sutures */
                    seamDist = minf(seamDist, std::fabs(p.y - (m.y.kneeY + m.thighLen * 0.52f)));
                    seamDist = minf(seamDist, std::fabs(p.y - (m.y.kneeY - m.shankLen * 0.24f)));
                    for (int side = 0; side < 2; ++side) {
                        const Chain& c = ctx.chains[side];
                        const Vec3 axisArm = (c.wrist - c.shoulder).normalizedOr(Vec3(0.0f, -1.0f, 0.0f));
                        const float along = (p - c.shoulder).dot(axisArm);
                        if (segDist3(p, c.shoulder, c.wrist) < m.upperArmR * 1.4f) {
                            seamDist = minf(seamDist, std::fabs(along - m.upperArmLen * 0.58f));
                            seamDist = minf(seamDist, std::fabs(along - (m.upperArmLen + m.forearmLen * 0.46f)));
                        }
                    }
                    if (seamDist < 0.0085f) {
                        const float mainCut = 1.0f - smoothstepf(0.0009f, 0.0022f, seamDist);
                        const float tickPhase = std::fabs(std::sin((p.x + p.y + p.z) * (3.14159f / 0.011f)));
                        const float crossTick = (1.0f - smoothstepf(0.0f, 0.16f, tickPhase)) *
                                                (1.0f - smoothstepf(0.0055f, 0.0082f, seamDist));
                        ink = maxf(ink, maxf(mainCut * 0.92f, crossTick * 0.88f));
                        out->occlusion *= (1.0f - 0.30f * mainCut);
                        out->reliefGradient.y += (seamDist < 0.003f ? -0.45f : 0.0f);
                    }
                }
                if (ink > 0.01f) {
                    const Vec3 inkCol = (fx.tattoo == 7) ? Vec3(0.018f, 0.012f, 0.016f) : Vec3(0.020f, 0.026f, 0.036f);
                    out->albedo = out->albedo.lerp(inkCol, saturate(ink) * 0.86f);
                }
            }

            /* 6b) Standalone Mix-and-Match Hosiery / Fishnets Layer (`fx.hosiery = 1..6`)!
               Applies seamlessly over exposed legs/hips/torso/arms on ANY outfit (including 18+ Nude)! */
            const float H = m.height;
            const float scale = H / 1.72f;
            if (fx.hosiery > 0 && !face && p.y < m.y.neckBaseY - 0.008f * H) {
                const Vec3 netCol = fx.hasHosieryTint ? fx.hosieryTint : Vec3(0.011f, 0.010f, 0.015f);
                const float ankleFadeY = m.y.ankleY + 0.012f;
                if (fx.hosiery == 4) {
                    /* Style 4: Full-Body Rebel Fishnet Bodystocking (neck-to-ankle + arms-to-wrist, leaving hands & feet bare!) */
                    bool onHand = false;
                    bool onWristBand = false;
                    for (int side = 0; side < 2; ++side) {
                        const Chain& c = ctx.chains[side];
                        const Vec3 axisArm = (c.wrist - c.shoulder).normalizedOr(Vec3(0.0f, -1.0f, 0.0f));
                        const float along = (p - c.shoulder).dot(axisArm);
                        const float reach = (c.wrist - c.shoulder).length();
                        if (segDist3(p, c.shoulder, c.wrist) < m.upperArmR * 1.6f) {
                            if (along > reach - 0.010f) onHand = true;
                            else if (along > reach - 0.026f) onWristBand = true;
                        }
                    }
                    if (!onHand && p.y > ankleFadeY) {
                        const bool neckBand = (p.y > m.y.neckBaseY - 0.024f * H);
                        const bool ankleBand = (p.y < ankleFadeY + 0.018f);
                        if (neckBand || ankleBand || onWristBand) {
                            out->albedo = netCol;
                            out->roughness = 0.24f;
                            out->scatterRadius = 0.0f;
                        } else {
                            applyWovenHosiery3D(4, p, s.normal, ctx.skinAlbedo, netCol,
                                                &out->albedo, &out->roughness, &out->metallic,
                                                &out->scatterRadius, &out->occlusion, &out->reliefGradient);
                        }
                    }
                } else if (fx.hosiery == 3) {
                    /* Style 3: Thigh-High Garter Fishnets (high-waist satin belt + silver clips + scalloped lace welt + diamond net!) */
                    const float beltY = m.y.hipY + 0.024f * H;
                    const float stockingTop = m.y.kneeY + m.thighLen * 0.38f;
                    if (std::fabs(p.y - beltY) < 0.016f * scale) {
                        out->albedo = netCol;
                        out->roughness = 0.22f;
                        out->scatterRadius = 0.0f;
                    } else if (p.y > stockingTop && p.y < beltY) {
                        const float strapX = m.legSeparation * 1.02f;
                        const float dxStrap = std::fabs(std::fabs(p.x) - strapX);
                        if (dxStrap < 0.0085f * scale && std::fabs(p.z) > 0.020f) {
                            if (p.y < stockingTop + 0.018f && dxStrap < 0.0070f * scale) {
                                out->albedo = Vec3(0.72f, 0.74f, 0.79f);
                                out->roughness = 0.16f;
                                out->metallic = 0.88f;
                                out->scatterRadius = 0.0f;
                            } else {
                                out->albedo = netCol;
                                out->roughness = 0.24f;
                                out->scatterRadius = 0.0f;
                            }
                        }
                    } else if (p.y <= stockingTop && p.y > ankleFadeY * 0.35f) {
                        if (p.y > stockingTop - 0.036f) {
                            /* Scalloped floral Chantilly lace stay-up welt! */
                            const float scroll = 0.5f + 0.5f * std::sin((p.x + p.z) * 165.0f) * std::cos(p.y * 165.0f);
                            out->albedo = out->albedo.lerp(netCol, clampf(0.68f + 0.30f * scroll, 0.65f, 0.98f));
                            out->roughness = 0.36f;
                            out->scatterRadius *= 0.20f;
                        } else {
                            applyWovenHosiery3D(1, p, s.normal, ctx.skinAlbedo, netCol,
                                                &out->albedo, &out->roughness, &out->metallic,
                                                &out->scatterRadius, &out->occlusion, &out->reliefGradient);
                        }
                    }
                } else if (fx.hosiery == 5 || fx.hosiery == 6) {
                    /* Style 5 (Sheer Lace-Top) & Style 6 (Striped Goth) thigh-high stockings! */
                    const float stockingTop = m.y.kneeY + m.thighLen * 0.38f;
                    if (p.y <= stockingTop && p.y > ankleFadeY * 0.35f) {
                        if (p.y > stockingTop - 0.034f) {
                            const float scroll = 0.5f + 0.5f * std::sin((p.x + p.z) * 165.0f) * std::cos(p.y * 165.0f);
                            out->albedo = out->albedo.lerp(netCol, (fx.hosiery == 5) ? clampf(0.66f + 0.32f * scroll, 0.64f, 0.98f) : 0.96f);
                            out->roughness = 0.34f;
                            out->scatterRadius *= 0.18f;
                        } else {
                            applyWovenHosiery3D(fx.hosiery, p, s.normal, ctx.skinAlbedo, netCol,
                                                &out->albedo, &out->roughness, &out->metallic,
                                                &out->scatterRadius, &out->occlusion, &out->reliefGradient);
                        }
                    }
                } else {
                    /* Style 1 (Fine Diamond Fishnet Tights) & Style 2 (Wide Rebel Net Tights): waist-to-toe pantyhose! */
                    const float waistBandY = m.y.waistY - 0.010f * H;
                    if (p.y <= waistBandY && p.y > ankleFadeY * 0.35f) {
                        if (p.y > waistBandY - 0.022f) {
                            out->albedo = netCol;
                            out->roughness = 0.26f;
                            out->scatterRadius = 0.0f;
                        } else {
                            applyWovenHosiery3D(fx.hosiery, p, s.normal, ctx.skinAlbedo, netCol,
                                                &out->albedo, &out->roughness, &out->metallic,
                                                &out->scatterRadius, &out->occlusion, &out->reliefGradient);
                        }
                    }
                }
            }

            /* 7) Piercings: 3D-shaded metallic silver ear lobe/helix studs & nostril stud */
            if (fx.pierce > 0) {
                float stud = 0.0f;
                for (int side = 0; side < 2; ++side) {
                    const float sx = (side == 0) ? 1.0f : -1.0f;
                    const Vec3 lobe(sx * m.head.rx * 1.03f, m.y.eyeY - headH * 0.145f, -m.head.rz * 0.08f);
                    const Vec3 helix(sx * m.head.rx * 1.05f, m.y.eyeY + headH * 0.015f, -m.head.rz * 0.04f);
                    stud = maxf(stud, 1.0f - smoothstepf(0.0024f, 0.0042f, (p - lobe).length()));
                    if (fx.pierce >= 2) {
                        stud = maxf(stud, 1.0f - smoothstepf(0.0022f, 0.0038f, (p - helix).length()));
                    }
                }
                if (fx.pierce >= 3) {
                    const Vec3 nostril(-m.head.rx * 0.115f, noseY - headH * 0.005f, faceFrontZ * 1.08f);
                    stud = maxf(stud, 1.0f - smoothstepf(0.0016f, 0.0028f, (p - nostril).length()));
                }
                if (stud > 0.01f) {
                    out->albedo = out->albedo.lerp(Vec3(0.78f, 0.80f, 0.84f), stud);
                    out->metallic = maxf(out->metallic, stud * 0.92f);
                    out->roughness = lerpf(out->roughness, 0.14f, stud);
                }
            }

            /* 8) Facial Hair: follicle stipple & beard shadow across jaw, chin & philtrum */
            if (fx.facialHair > 0 && face) {
                const float beardZone = mask3(p, Vec3(0.0f, m.y.chinY + headH * 0.08f, faceFrontZ * 0.72f),
                                              Vec3(m.jaw.rx * (fx.facialHair == 3 ? 0.52f : 1.08f), headH * 0.16f, m.head.rz * 0.72f));
                const float lipClear = 1.0f - mask3(p, Vec3(0.0f, m.mouthY, faceFrontZ * 1.02f),
                                                    Vec3(m.mouthWidth * 0.56f, m.lipWidth * 0.48f, 0.03f));
                const float follicles = saturate((fbm(n, p * 460.0f, 2) - 0.38f) * 3.8f);
                const float density = clampf(static_cast<float>(fx.facialHair) * 0.26f, 0.22f, 0.88f);
                const float bMask = saturate(beardZone * lipClear * (0.45f + 0.55f * follicles) * density);
                out->albedo = out->albedo.lerp(ctx.tone[REGION_HAIR] * 0.65f, bMask);
                out->roughness = lerpf(out->roughness, 0.68f, bMask);
            }
        }
    }
}

void evaluateEye(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const int which = (s.region == REGION_EYE_L) ? 0 : 1;
    const Vec3 centre = ctx.eyeCentre[which];
    const float r = ctx.eyeRadius;
    /* Iris geometry is defined in 3D about the optical axis (-Z), so the pattern is correct
       whatever the UV layout does. */
    const Vec3 axis = Vec3((which == 0 ? 1.0f : -1.0f) * std::tan(radians(1.2f)), 0.0f, -1.0f).normalized();
    const Vec3 rel = s.position - centre;
    const float along = rel.dot(axis);
    const Vec3 radialVec = rel - axis * along;
    const float radial = radialVec.length();
    /* Anatomical iris radius (~0.56 * eyeRadius) fills the palpebral fissure naturally so no
       startled white sclera gap shows above/below the iris, while keeping bright sclera corners. */
    const float rIrisBase = (ctx.m && ctx.m->irisRadius > 1e-4f) ? ctx.m->irisRadius : (r * 0.52f);
    const float rIris = rIrisBase * 1.09f;
    const float rPupil = rIris * 0.34f;

    Vec3 albedo;
    float roughness;
    if (along < -r * 0.15f) {
        albedo = Vec3(0.02f, 0.02f, 0.02f);       /* posterior hemisphere inside the orbit */
        roughness = 0.5f;
    } else if (radial < rPupil) {
        albedo = Vec3(0.006f, 0.006f, 0.007f);    /* deep velvet pupil */
        roughness = 0.06f;
    } else if (radial < rIris) {
        /* Photorealistic multi-layer iris stroma in calibrated LINEAR sRGB (avoiding washed-out
           chalk-grey irises): rich ocean-teal / emerald-hazel on fair melanin transitioning to
           warm amber-chestnut and deep espresso brown on medium/deep melanin! */
        const float angle = std::atan2(radialVec.y, radialVec.x);
        const float t = (radial - rPupil) / std::max(1e-6f, rIris - rPupil);
        const float huePick = saturate(ctx.noise.hash3f(101, 0, 7));
        const float eumelanin = saturate(ctx.spec->skin_melanin);
        const Vec3 fairBlueHazel = Vec3(0.052f, 0.105f, 0.165f).lerp(Vec3(0.115f, 0.095f, 0.048f), huePick);
        Vec3 base = fairBlueHazel.lerp(Vec3(0.062f, 0.028f, 0.012f), saturate(eumelanin * 1.35f));
        /* Caller-chosen iris colour (af_spec.eye_tone) overrides melanin-derived base hue. */
        {
            const float* e = ctx.spec->eye_tone;
            if (e[0] > 0.0f || e[1] > 0.0f || e[2] > 0.0f) {
                base = Vec3(clampf(e[0], 0.0f, 1.0f), clampf(e[1], 0.0f, 1.0f), clampf(e[2], 0.0f, 1.0f));
            }
        }
        const float angWarp = (fbm(ctx.noise, Vec3(std::cos(angle) * 6.0f, std::sin(angle) * 6.0f, t * 5.0f), 2) - 0.5f) * 0.14f;
        const float aW = angle + angWarp;
        const float primarySpokes = 0.5f + 0.5f * std::sin(aW * 54.0f + fbm(ctx.noise, Vec3(std::cos(aW), std::sin(aW), t * 2.5f) * 18.0f, 2) * 3.2f);
        const float fineFibres = fbm(ctx.noise, Vec3(std::cos(aW), std::sin(aW), t * 4.5f) * 44.0f, 3, 2.4f, 0.55f);
        const float stroma = 0.55f * fineFibres + 0.45f * primarySpokes;
        const float cryptNoise = fbm(ctx.noise, Vec3(std::cos(angle) * 14.0f, std::sin(angle) * 14.0f, t * 14.0f), 3);
        const float crypts = saturate((0.36f - cryptNoise) * 4.2f) * (1.0f - std::fabs(t - 0.44f) * 1.8f);
        const float furrows = (0.5f + 0.5f * std::sin(t * 28.0f + angWarp * 6.0f)) * smoothstepf(0.45f, 0.85f, t);
        const float limbal = smoothstepf(0.64f, 0.98f, t);
        const float collarette = std::exp(-std::pow((t - 0.32f) / 0.15f, 2.0f));
        const float maxCh = maxf(base.x, maxf(base.y, base.z));
        const float minCh = minf(base.x, minf(base.y, base.z));
        const float fantasyChroma = smoothstepf(0.22f, 0.45f, maxCh - minCh);
        const Vec3 amberHalo = Vec3(0.22f, 0.13f, 0.045f).lerp(Vec3(0.12f, 0.060f, 0.020f), eumelanin);
        const Vec3 vividHalo = Vec3(minf(1.0f, base.x * 1.65f + 0.06f),
                                    minf(1.0f, base.y * 1.65f + 0.04f),
                                    minf(1.0f, base.z * 1.65f + 0.04f));
        const Vec3 collaretteHue = amberHalo.lerp(vividHalo, fantasyChroma);

        albedo = base * (0.68f + 0.72f * stroma);
        albedo = albedo.lerp(collaretteHue * (0.85f + 0.35f * primarySpokes), collarette * lerpf(0.40f, 0.58f, fantasyChroma));
        albedo = albedo * (1.0f - 0.40f * saturate(crypts)) * (1.0f - 0.12f * furrows);
        albedo = albedo.lerp(base * Vec3(0.16f, 0.16f, 0.18f), limbal * 0.92f);
        albedo = albedo.lerp(Vec3(0.008f, 0.008f, 0.010f), saturate((rPupil * 1.18f - radial) / (rPupil * 0.32f)));
        /* Subtle upper-eyelid shadow across the top of the iris for a relaxed, focused gaze
           (eased on high-chroma glowing fantasy irises so crimson/arcane eyes stay radiant). */
        albedo = albedo * (1.0f - lerpf(0.35f, 0.12f, fantasyChroma) * smoothstepf(r * 0.10f, r * 0.46f, radialVec.y));
        roughness = 0.18f;
        const float fibreGrad = std::cos(aW * 54.0f) * (1.0f - limbal) * 0.18f;
        out->reliefGradient = Vec3(fibreGrad * -std::sin(angle), fibreGrad * std::cos(angle), 0.0f);
    } else {
        /* Sclera: warm ivory white with soft limbal transition, subtle pink inner-canthus
           conjunctival warmth, and superior upper-eyelid lash-line shadow. */
        const float t = saturate((radial - rIris) / maxf(r * 0.55f, 1e-4f));
        const float limbusBlend = saturate((radial - rIris) / maxf(r * 0.055f, 1e-4f));
        const Vec3 limbusTint = Vec3(0.38f, 0.40f, 0.45f);
        const Vec3 scleraBase = Vec3(0.84f, 0.81f, 0.79f) * (1.0f - 0.12f * t);
        albedo = limbusTint.lerp(scleraBase, limbusBlend);
        const float cornerPink = smoothstepf(0.35f, 0.95f, t) * (1.0f - saturate(std::fabs(radialVec.y) / maxf(r * 0.55f, 1e-4f)));
        albedo = albedo.lerp(Vec3(0.78f, 0.54f, 0.52f), cornerPink * 0.35f);
        const float veins = saturate((fbm(ctx.noise, rel * 280.0f, 3, 2.4f, 0.55f) - 0.53f) * 6.8f);
        const float veinDensity = saturate((t - 0.16f) * 1.35f);
        albedo = albedo.lerp(Vec3(0.68f, 0.22f, 0.22f), veins * veinDensity * 0.42f);
        albedo = albedo * (1.0f - 0.28f * smoothstepf(r * 0.22f, r * 0.58f, radialVec.y));
        roughness = 0.12f;
    }
    /* Upper-eyelid ambient occlusion shadow across the superior globe so eyes sit naturally inside the lids. */
    const float lidShadow = smoothstepf(r * 0.18f, r * 0.74f, radialVec.y);
    out->albedo = albedo;
    out->roughness = roughness;
    out->metallic = 0.0f;
    out->thickness = 0.15f;
    out->scatterRadius = 0.05f;
    out->tint = 0.0f;
    out->occlusion = clampf(1.0f - 0.36f * lidShadow, 0.58f, 1.0f);
}

void evaluateCornea(const MaterialContext& /*ctx*/, const SurfaceSample& /*s*/, SurfaceOut* out) {
    /* Outer wet corneal dome: optically clear, mirror-smooth tear film. Opacity and Fresnel
       catchlights are driven by the material's alphaMode/clearcoat and AF_KIND_CORNEA shader. */
    out->albedo = Vec3(1.0f, 1.0f, 1.0f);
    out->roughness = 0.032f;
    out->metallic = 0.0f;
    out->thickness = 0.05f;
    out->scatterRadius = 0.0f;
    out->tint = 0.0f;
    out->occlusion = 1.0f;
    out->reliefGradient = Vec3(0.0f, 0.0f, 0.0f);
}

void evaluateTeeth(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    /* Teeth are modelled as a solid block in this rig; the tooth-by-tooth variation is baked in
       so the surface reads as individual teeth under lighting. */
    const float x = (s.position.x + ctx.m->mouthWidth * 0.5f) / std::max(1e-5f, ctx.m->mouthWidth);
    const int index = static_cast<int>(std::floor(x * 16.0f));
    const float toothVar = (static_cast<float>((index * 2654435761u) % 100u) / 100.0f - 0.5f) * 0.10f;
    const float gum = saturate((s.position.y - ctx.m->mouthY) / 0.012f);   /* upper gum line */
    Vec3 albedo = Vec3(0.93f, 0.91f, 0.87f) * (1.0f + toothVar);
    albedo = albedo.lerp(Vec3(0.62f, 0.30f, 0.30f), saturate(1.0f - gum) * 0.75f);
    const float stains = saturate((fbm(ctx.noise, s.position * 400.0f, 2) - 0.55f) * 6.0f);
    albedo = albedo.lerp(Vec3(0.78f, 0.70f, 0.52f), stains * 0.22f);
    out->albedo = albedo;
    out->roughness = 0.22f;
    out->thickness = 0.02f;
    out->scatterRadius = 0.012f;
    out->occlusion = saturate(0.6f + 0.5f * s.curvature);
}

void evaluateTongue(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const float papillae = saturate((fbm(ctx.noise, s.position * 300.0f, 3, 2.2f, 0.6f) - 0.45f) * 3.0f);
    out->albedo = Vec3(0.66f, 0.26f, 0.26f) * (0.85f + 0.3f * papillae);
    out->roughness = 0.42f - 0.10f * papillae;
    out->thickness = 0.02f;
    out->scatterRadius = 0.02f;
    out->occlusion = saturate(0.65f + 0.4f * s.curvature);
}

void evaluateLips(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const BodyMetrics& m = *ctx.m;
    const float full = 1.0f + 0.40f * m.face[AF_FACE_LIP_FULLNESS];
    const float halfH = m.lipWidth * (m.sex == AF_SEX_FEMALE ? 0.165f : 0.136f) * full;
    /* Follow the gentle smile/arch curve of the mouth corners so the stomion parting line
       tracks the sculpted lip cleft all the way to the oral commissures. */
    const float cornerNorm = clampf(std::fabs(s.position.x) / maxf(m.lipWidth * 0.54f, 1e-4f), 0.0f, 1.2f);
    const float cornerFade = saturate(1.0f - cornerNorm);
    const float t = (s.position.y - m.mouthY) + 0.0012f * cornerNorm * cornerNorm;
    const float lipT = saturate(1.0f - std::fabs(t) / std::max(1e-5f, halfH));
    /* Calibrated LINEAR-sRGB lip pigments (avoiding chalky pastel gamma values):
       rich natural rose-berry on feminine faces, warm muted rose-terracotta on masculine,
       with natural upper-lip downward-plane shading (~15% deeper than the fuller lower lip). */
    const float mel = saturate(ctx.spec->skin_melanin);
    const Vec3 femFair(0.320f, 0.074f, 0.088f);
    const Vec3 femDeep(0.115f, 0.036f, 0.042f);
    const Vec3 maleFair(0.245f, 0.092f, 0.090f);
    const Vec3 maleDeep(0.095f, 0.038f, 0.038f);
    Vec3 lipTarget = (m.sex == AF_SEX_FEMALE)
        ? femFair.lerp(femDeep, smoothstepf(0.05f, 0.88f, mel))
        : maleFair.lerp(maleDeep, smoothstepf(0.05f, 0.88f, mel));
    const float upperShade = smoothstepf(-0.0010f, 0.0022f, t);
    lipTarget = lipTarget * lerpf(1.06f, 0.85f, upperShade);

    const float borderBlend = smoothstepf(0.0f, 0.46f, lipT) * smoothstepf(0.0f, 0.24f, cornerFade);
    Vec3 albedo = ctx.skinAlbedo.lerp(lipTarget, borderBlend * (m.sex == AF_SEX_FEMALE ? 0.84f : 0.62f));
    /* Vertical lip micro-creases baked into BOTH albedo and tangent-space normal map. */
    const float xPhase = s.position.x * 520.0f + fbm(ctx.noise, s.position * 140.0f, 2) * 3.5f;
    const float creaseWave = std::sin(xPhase);
    const float lines = saturate((0.5f - 0.5f * creaseWave) * (0.45f + 0.55f * lipT));
    albedo = albedo * (1.0f - 0.08f * lines * cornerFade);
    /* Crisp closed-mouth stomion parting shadow + subtle oral commissure corner tuck! */
    const float stomionSigma = maxf(halfH * 0.13f, 0.00055f);
    const float partingLine = std::exp(-std::pow(t / stomionSigma, 2.0f));
    albedo = albedo * (1.0f - 0.48f * partingLine * (0.35f + 0.65f * cornerFade));
    if (ctx.fx.facePaint == 7) {
        /* Vampire Blood-Tears mode: deep glossy oxblood-burgundy gothic velvet lips! */
        const Vec3 oxblood(0.075f, 0.008f, 0.014f);
        albedo = albedo.lerp(oxblood, borderBlend * 0.92f);
    } else if (ctx.fx.makeup >= 2) {
        const float lipTintAmt = clampf(static_cast<float>(ctx.fx.makeup - 1) * 0.22f, 0.20f, 0.78f);
        const Vec3 cyberLip = ctx.fx.accent * 0.62f + Vec3(0.14f, 0.02f, 0.08f);
        albedo = albedo.lerp(cyberLip, lipTintAmt * borderBlend);
    }
    out->albedo = albedo;
    /* Moist glossy lower-lip pillow (0.14) transitioning to satin outer vermilion (0.34). */
    const float lowerGloss = (1.0f - upperShade) * (1.0f - cornerNorm * 0.7f);
    out->roughness = clampf(0.34f - 0.16f * lipT * cornerFade - 0.05f * saturate(lowerGloss) + 0.035f * lines, 0.13f, 0.44f);
    out->thickness = 0.010f;
    out->scatterRadius = 0.016f;
    out->tint = 0.45f;
    out->occlusion = clampf(saturate(0.58f + 0.48f * s.curvature) * (1.0f - 0.48f * partingLine), 0.24f, 1.0f);
    /* Analytic tangent-space normal ridge for vertical lip lines + sharp V-groove at stomion! */
    const float creaseSlope = std::cos(xPhase) * 0.24f * lipT * cornerFade;
    const float stomionSlope = -(t / stomionSigma) * partingLine * 0.65f;
    out->reliefGradient = Vec3(creaseSlope, stomionSlope, 0.0f);
}

void evaluateNail(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    /* Glossy obsidian-black gothic nails for Vampire Blood Tears & dark-fantasy outfits! */
    if (ctx.fx.facePaint == 7 || ctx.outfit == AF_OUTFIT_DARK_VALKYRIE ||
        ctx.outfit == AF_OUTFIT_DEVIL_SUCCUBUS || ctx.outfit == AF_OUTFIT_GOTHIC_DOLL) {
        out->albedo = Vec3(0.012f, 0.010f, 0.016f);
        out->roughness = 0.09f;
        out->metallic = 0.14f;
        out->thickness = 0.003f;
        out->scatterRadius = 0.0f;
        out->occlusion = saturate(0.68f + 0.32f * s.curvature);
        return;
    }
    /* Translucent keratin plate over a vascular nail bed: harmonises naturally with skinAlbedo
       across all melanin tones rather than glowing chalk-white on medium/deep skin. */
    const Vec3 nailBed = ctx.skinAlbedo * Vec3(1.16f, 1.04f, 1.06f) + Vec3(0.055f, 0.036f, 0.034f);
    const Vec3 clampedBed(clampf(nailBed.x, 0.08f, 0.72f),
                          clampf(nailBed.y, 0.05f, 0.56f),
                          clampf(nailBed.z, 0.04f, 0.52f));
    out->albedo = clampedBed * (0.94f + 0.06f * saturate(s.curvature));
    out->roughness = 0.18f;
    out->thickness = 0.004f;
    out->scatterRadius = 0.006f;
    out->occlusion = saturate(0.74f + 0.30f * s.curvature);
}

void evaluateCloth(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out, bool upper,
                   const MaterialDef& mat) {
    /* Diagonal 2x2 twill weave (denim/cotton feel) plus procedural Chantilly floral lace,
       woven diamond fishnet, pinstripe, quilting, carbon-hex, and twin-needle seam relief! */
    const float yarn = 0.0062f;
    const Vec3 q = s.position / yarn;
    const float diagPhase = (q.x + q.y * 0.85f + q.z) * 6.2831853f;
    const float crossPhase = (q.x - q.z) * 6.2831853f;
    const float twill = 0.62f * (std::sin(diagPhase) * 0.5f + 0.5f) +
                        0.38f * (std::sin(crossPhase) * 0.5f + 0.5f);
    const float fuzz = fbm(ctx.noise, s.position * 220.0f, 2, 2.1f, 0.5f);
    Vec3 tone = ctx.tone[upper ? REGION_CLOTH_UPPER : REGION_CLOTH_LOWER];
    float weave = 1.0f;          /* how much of the weave shows: none on a button/leather */
    float roughness = mat.roughness;
    float metallic = 0.0f;
    float extraSlopeU = 0.0f, extraSlopeV = 0.0f;
    float skinSubsurface = 0.0f; /* > 0 where sheer lace/fishnet reveals living skin beneath! */
    const int o = ctx.outfit;

    /* Helper 1: Luxury smoky-black floral Chantilly lace over warm living skinAlbedo!
       Uses anti-aliased 4.2 cm botanical damask scrolls over smoky sheer black tulle so it
       never aliases into a coarse tan checkerboard on a 2048 full-body UV atlas. */
    const auto evalChantillyLace = [&](const Vec3& laceThreadCol, float tulleVeil) {
        const float u = (s.position.x + s.position.z * 0.65f) * 148.0f;
        const float v = s.position.y * 148.0f;
        const float scroll = 0.5f + 0.5f * (0.62f * std::sin(u) * std::cos(v) +
                                            0.38f * std::cos(u * 1.62f + v * 1.08f));
        const float petal = smoothstepf(0.46f, 0.72f, scroll);
        const float laceAlpha = clampf(tulleVeil + (0.96f - tulleVeil) * petal, 0.56f, 0.98f);
        tone = ctx.skinAlbedo.lerp(laceThreadCol, laceAlpha);
        roughness = lerpf(0.32f, 0.46f, petal);
        weave = 0.06f;
        skinSubsurface = (1.0f - laceAlpha) * 0.90f;
        extraSlopeU += std::cos(u) * std::cos(v) * 0.14f;
        extraSlopeV += -std::sin(u) * std::sin(v) * 0.14f;
    };

    /* Helper 2: Upgraded 3D woven diamond fishnet / custom hosiery over warm living skinAlbedo! */
    const auto evalDiamondFishnet = [&](const Vec3& defaultNetCol, int defaultStyle) {
        const int hStyle = (ctx.fx.hosiery > 0) ? ctx.fx.hosiery : defaultStyle;
        const Vec3 netCol = ctx.fx.hasHosieryTint ? ctx.fx.hosieryTint : defaultNetCol;
        Vec3 hAlb = ctx.skinAlbedo;
        float hRough = 0.36f, hMet = 0.0f, hScat = 0.88f, hOcc = 1.0f;
        Vec3 hRel(0, 0, 0);
        applyWovenHosiery3D(hStyle, s.position, s.normal, ctx.skinAlbedo, netCol,
                            &hAlb, &hRough, &hMet, &hScat, &hOcc, &hRel);
        tone = hAlb;
        roughness = hRough;
        metallic = maxf(metallic, hMet);
        weave = 0.03f;
        skinSubsurface = hScat;
        extraSlopeU += hRel.x;
        extraSlopeV += hRel.y;
    };

    /* Fabric-specific base sheen: smooth satin/elastane/leather/latex skip the heavy denim twill ridges! */
    bool wovenTwillFabric = true;
    if (o == AF_OUTFIT_DRESS || o == AF_OUTFIT_SILK_GODDESS) { roughness = 0.24f; weave = 0.06f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_CORSET || o == AF_OUTFIT_DEVIL_SUCCUBUS || o == AF_OUTFIT_GOTHIC_DOLL ||
             o == AF_OUTFIT_DARK_VALKYRIE) {
        roughness = upper ? 0.24f : 0.28f; weave = 0.08f; wovenTwillFabric = false;
    }
    else if (o == AF_OUTFIT_BIKER_GOTH || o == AF_OUTFIT_FISHNET_GOTH || o == AF_OUTFIT_BODY_HARNESS) {
        roughness = 0.24f; weave = 0.05f; wovenTwillFabric = false;
    }
    else if (o == AF_OUTFIT_HARLEY_JESTER) { roughness = 0.16f; weave = 0.04f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_BUNNY_CLUB) { roughness = 0.16f; weave = 0.04f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_LATEX_NURSE) { roughness = 0.11f; weave = 0.0f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_LACE_LINGERIE) { roughness = 0.28f; weave = 0.06f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_CYBORG) { roughness = 0.28f; weave = 0.16f; metallic = 0.22f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_SWIMWEAR) { roughness = 0.28f; weave = 0.06f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_ATHLETIC) { roughness = 0.36f; weave = 0.12f; wovenTwillFabric = false; }
    else if (o == AF_OUTFIT_SUIT) { roughness = 0.44f; weave = 0.35f; }

    const int part = ctx.field ? ctx.field->apparelPart(s.position, upper ? REGION_CLOTH_UPPER : REGION_CLOTH_LOWER)
                               : PART_BASE;
    if (part != PART_BASE) {
        switch (part) {
            case PART_SHIRT:
                if ((o == AF_OUTFIT_CORSET || o == AF_OUTFIT_LACE_LINGERIE || o == AF_OUTFIT_BUNNY_CLUB) && !upper) {
                    const float stockingTop = ctx.m->y.kneeY + ctx.m->thighLen * ((o == AF_OUTFIT_LACE_LINGERIE) ? 0.36f : 0.34f);
                    if (o == AF_OUTFIT_LACE_LINGERIE && s.position.y > stockingTop + 0.02f) {
                        evalChantillyLace(ctx.clothGiven ? tone * 0.55f : Vec3(0.010f, 0.008f, 0.014f), 0.66f);
                    } else if (ctx.fx.hosiery > 0) {
                        evalDiamondFishnet(Vec3(0.012f, 0.011f, 0.016f), ctx.fx.hosiery);
                    } else {
                        /* Sheer 15-denier black nylon stocking with anisotropic sheen over skinAlbedo! */
                        const float sheenView = saturate(std::fabs(s.normal.z));
                        tone = ctx.skinAlbedo.lerp(Vec3(0.014f, 0.013f, 0.018f), lerpf(0.80f, 0.54f, sheenView));
                        roughness = 0.24f; weave = 0.04f; skinSubsurface = 0.42f;
                    }
                } else if (o == AF_OUTFIT_LACE_LINGERIE && upper) {
                    evalChantillyLace(ctx.clothGiven ? tone * 0.55f : Vec3(0.010f, 0.008f, 0.014f), 0.64f);
                } else if (o == AF_OUTFIT_FISHNET_GOTH) {
                    evalDiamondFishnet(Vec3(0.011f, 0.010f, 0.015f), 2); /* Bold wide rebel diamond net! */
                } else if ((o == AF_OUTFIT_BIKER_GOTH || o == AF_OUTFIT_HARLEY_JESTER || o == AF_OUTFIT_DEVIL_SUCCUBUS) && !upper) {
                    evalDiamondFishnet(Vec3(0.011f, 0.010f, 0.015f), 1); /* Crisp fine diamond fishnets! */
                } else if (o == AF_OUTFIT_GOTHIC_DOLL && !upper) {
                    evalDiamondFishnet(Vec3(0.012f, 0.010f, 0.018f), 6); /* Striped Victorian goth stockings! */
                } else if (o == AF_OUTFIT_LATEX_NURSE && !upper) {
                    if (ctx.fx.hosiery > 0) {
                        evalDiamondFishnet(Vec3(0.78f, 0.78f, 0.80f), ctx.fx.hosiery);
                    } else {
                        const float sheenView = saturate(std::fabs(s.normal.z));
                        tone = ctx.skinAlbedo.lerp(Vec3(0.82f, 0.82f, 0.84f), lerpf(0.84f, 0.62f, sheenView));
                        roughness = 0.18f; weave = 0.02f; skinSubsurface = 0.30f;
                    }
                } else if (o == AF_OUTFIT_LATEX_NURSE && upper) {
                    tone = Vec3(0.88f, 0.88f, 0.90f); roughness = 0.14f; weave = 0.0f; /* white cross on hip badge */
                } else if (o == AF_OUTFIT_BIKER_GOTH && upper) {
                    /* Ribbed crimson-black inner crop bustier! */
                    const float rib = 0.5f + 0.5f * std::sin(s.position.x * 420.0f);
                    tone = Vec3(0.26f, 0.018f, 0.036f) * (0.86f + 0.24f * rib);
                    roughness = 0.38f; extraSlopeU += std::cos(s.position.x * 420.0f) * 0.22f;
                } else if (o == AF_OUTFIT_COAT) {
                    /* Fine ribbed charcoal merino turtleneck! */
                    const float rib = 0.5f + 0.5f * std::sin(s.position.x * 380.0f);
                    tone = Vec3(0.026f, 0.025f, 0.028f) * (0.88f + 0.22f * rib);
                    roughness = 0.64f; extraSlopeU += std::cos(s.position.x * 380.0f) * 0.20f;
                } else {
                    /* Crisp pleated white dress shirt / ribbed cotton crop tee! */
                    const float pleat = (o == AF_OUTFIT_SUIT) ? (0.94f + 0.06f * std::sin(s.position.x * 360.0f)) : 1.0f;
                    tone = Vec3(0.84f, 0.84f, 0.82f) * pleat;
                    roughness = 0.52f;
                }
                break;
            case PART_TIE: {
                /* Diagonal silk Jacquard rep-stripe tie! */
                const float stripe = 0.5f + 0.5f * std::sin((s.position.x + s.position.y) * 340.0f);
                tone = Vec3(0.30f, 0.016f, 0.028f).lerp(Vec3(0.08f, 0.015f, 0.035f), smoothstepf(0.55f, 0.75f, stripe));
                roughness = 0.26f; weave = 0.30f;
                break;
            }
            case PART_BUTTON:
                tone = (o == AF_OUTFIT_JEANS_JACKET) ? Vec3(0.56f, 0.28f, 0.09f) : Vec3(0.022f, 0.020f, 0.022f);
                weave = 0.0f; roughness = 0.24f; metallic = (o == AF_OUTFIT_JEANS_JACKET) ? 0.68f : 0.12f;
                break;
            case PART_LACE:
                tone = Vec3(0.84f, 0.83f, 0.81f); roughness = (o == AF_OUTFIT_GOTHIC_DOLL) ? 0.58f : 0.78f; weave = 0.5f;
                break;
            case PART_TRIM:
                if (o == AF_OUTFIT_JEANS_JACKET || o == AF_OUTFIT_TSHIRT) {
                    tone = (o == AF_OUTFIT_JEANS_JACKET || !upper) ? Vec3(0.58f, 0.34f, 0.11f) : tone * 0.55f;
                    roughness = 0.48f;
                } else if (o == AF_OUTFIT_SPACESUIT) {
                    /* Accordion pressure-joint ribs! */
                    const float acc = 0.5f + 0.5f * std::sin(s.position.y * 440.0f);
                    tone = Vec3(0.18f, 0.19f, 0.22f) * (0.80f + 0.35f * acc);
                    roughness = 0.52f; extraSlopeV += std::cos(s.position.y * 440.0f) * 0.45f;
                } else if (o == AF_OUTFIT_CORSET || o == AF_OUTFIT_LACE_LINGERIE || o == AF_OUTFIT_DRESS ||
                           o == AF_OUTFIT_DEVIL_SUCCUBUS || o == AF_OUTFIT_GOTHIC_DOLL) {
                    /* Scalloped smoky-black floral Chantilly lace trim! */
                    const Vec3 laceCol = (o == AF_OUTFIT_DRESS && !ctx.clothGiven)
                        ? Vec3(0.06f, 0.008f, 0.014f)
                        : Vec3(0.009f, 0.008f, 0.013f);
                    evalChantillyLace(laceCol, 0.72f);
                } else if (o == AF_OUTFIT_ATHLETIC) {
                    /* Micro-perforated breathable honeycomb mesh! */
                    const float perf = 0.5f + 0.5f * std::sin(s.position.x * 520.0f) * std::sin(s.position.y * 520.0f);
                    tone = ctx.skinAlbedo.lerp(tone * 0.55f, clampf(0.52f + 0.44f * perf, 0.45f, 0.96f));
                    roughness = 0.46f;
                } else if (o == AF_OUTFIT_CYBORG) {
                    tone = Vec3(0.09f, 0.10f, 0.13f); roughness = 0.20f; metallic = 0.62f;
                } else {
                    tone = tone * 0.38f;
                }
                break;
            case PART_ACCENT:
                if (o == AF_OUTFIT_SPACESUIT) tone = Vec3(0.55f, 0.030f, 0.026f);
                else if (o == AF_OUTFIT_HARLEY_JESTER) {
                    /* Signature harlequin vivid crimson patent leather half & diamond appliques! */
                    tone = ctx.clothGiven ? (tone * 1.45f + Vec3(0.32f, 0.01f, 0.02f)) : Vec3(0.46f, 0.016f, 0.028f);
                    roughness = 0.15f; weave = 0.02f;
                } else if (o == AF_OUTFIT_DEVIL_SUCCUBUS) {
                    /* Blood-crimson silk damask succubus corset & tiered miniskirt! */
                    const float damask = std::sin(s.position.x * 230.0f) * std::cos(s.position.y * 210.0f);
                    tone = (ctx.clothGiven ? tone : Vec3(0.38f, 0.014f, 0.026f)) * (0.86f + 0.28f * saturate(damask + 0.5f));
                    roughness = 0.22f; weave = 0.06f;
                } else if (o == AF_OUTFIT_GOTHIC_DOLL) {
                    /* Charcoal-slate Victorian patchwork apron panel! */
                    tone = Vec3(0.085f, 0.078f, 0.098f); roughness = 0.46f; weave = 0.28f;
                } else if (o == AF_OUTFIT_BUNNY_CLUB) {
                    /* Sleek satin princess-seam piping on the velvet bunny bodice! */
                    tone = tone * 1.35f + Vec3(0.012f, 0.010f, 0.018f); roughness = 0.10f; weave = 0.0f;
                } else if (o == AF_OUTFIT_LATEX_NURSE) {
                    /* Mirror-gloss crimson latex piping, stay-up welt & medical cross emblem! */
                    tone = Vec3(0.52f, 0.016f, 0.026f); roughness = 0.10f; weave = 0.0f;
                } else if (o == AF_OUTFIT_TSHIRT && !upper) { tone = Vec3(0.032f, 0.020f, 0.014f); roughness = 0.28f; weave = 0.0f; }
                else if (o == AF_OUTFIT_JEANS_JACKET && !upper) { tone = Vec3(0.045f, 0.024f, 0.014f); roughness = 0.28f; weave = 0.0f; }
                else if ((o == AF_OUTFIT_SUIT || o == AF_OUTFIT_COAT) && !upper) { tone = Vec3(0.018f, 0.016f, 0.018f); roughness = 0.22f; weave = 0.0f; }
                else if (o == AF_OUTFIT_SUIT && upper) { tone = tone * 0.72f; roughness = 0.20f; weave = 0.15f; }
                else if (o == AF_OUTFIT_CORSET) {
                    /* Rich crimson velvet damask brocade corset panel! */
                    const float damask = std::sin(s.position.x * 230.0f) * std::cos(s.position.y * 210.0f) +
                                         0.45f * std::sin((s.position.x + s.position.y) * 320.0f);
                    tone = (ctx.clothGiven ? tone * 1.18f : Vec3(0.34f, 0.018f, 0.042f)) * (0.82f + 0.34f * saturate(damask + 0.5f));
                    roughness = 0.26f; extraSlopeU += std::cos(s.position.x * 230.0f) * 0.18f;
                } else if (o == AF_OUTFIT_LACE_LINGERIE) {
                    /* Crimson-noir satin sweetheart bust cups & gusset! */
                    tone = ctx.clothGiven ? tone * 1.12f : Vec3(0.28f, 0.016f, 0.038f);
                    roughness = 0.22f; weave = 0.18f;
                } else if (o == AF_OUTFIT_CYBORG) {
                    tone = (ctx.fx.accent * 2.4f + Vec3(0.14f, 0.20f, 0.34f)).minv(Vec3(0.98f, 0.98f, 1.0f));
                    roughness = 0.10f; weave = 0.0f;
                } else if (o == AF_OUTFIT_DRESS) {
                    /* Beaded ruby satin waist sash! */
                    const float bead = 0.5f + 0.5f * std::sin(s.position.x * 480.0f) * std::sin(s.position.y * 480.0f);
                    tone = (tone * 0.72f + Vec3(0.06f, 0.03f, 0.04f)).lerp(Vec3(0.65f, 0.58f, 0.62f), smoothstepf(0.80f, 0.96f, bead) * 0.45f);
                    roughness = 0.20f;
                } else if (o == AF_OUTFIT_ATHLETIC) {
                    tone = ctx.clothGiven ? tone * 0.60f : Vec3(0.18f, 0.06f, 0.32f);
                    roughness = 0.30f;
                } else if (o == AF_OUTFIT_SWIMWEAR) {
                    tone = ctx.clothGiven ? tone * 0.78f : Vec3(0.028f, 0.026f, 0.036f);
                    roughness = 0.24f;
                } else if (o == AF_OUTFIT_BIKER_GOTH || o == AF_OUTFIT_FISHNET_GOTH) {
                    tone = Vec3(0.014f, 0.014f, 0.018f); roughness = 0.20f; weave = 0.10f;
                } else {
                    tone = tone * 0.72f;
                }
                break;
            case PART_METAL:
                if (o == AF_OUTFIT_SILK_GODDESS || o == AF_OUTFIT_ROMAN_CENTURION || o == AF_OUTFIT_BUNNY_CLUB) {
                    tone = Vec3(0.76f, 0.56f, 0.18f); /* 24k gold goddess body-chains, Roman sleeve trim & bunny hip buttons! */
                } else if (o == AF_OUTFIT_JEANS_JACKET) {
                    tone = Vec3(0.62f, 0.36f, 0.14f);
                } else {
                    tone = Vec3(0.70f, 0.72f, 0.77f);
                }
                weave = 0.0f; roughness = 0.15f; metallic = 0.88f;
                break;
            default: break;
        }
    }

    /* Outfit-specific base fabric micro-patterns (pinstripe, denim fades, quilting, silk drape, carbon-hex)! */
    if (part == PART_BASE) {
        if (o == AF_OUTFIT_HARLEY_JESTER) {
            /* Jet-black high-gloss patent leather half (paired against PART_ACCENT crimson half)! */
            tone = Vec3(0.014f, 0.014f, 0.019f);
            roughness = 0.15f;
        } else if (o == AF_OUTFIT_DEVIL_SUCCUBUS) {
            /* Obsidian velvet boning channels on the crimson corset! */
            tone = Vec3(0.014f, 0.010f, 0.018f);
            roughness = 0.38f;
        } else if (o == AF_OUTFIT_SILK_GODDESS) {
            /* Translucent gossamer silk pareo with soft vertical gathered folds & living skin warmth beneath! */
            const float gather = 0.5f + 0.5f * std::sin((s.position.x * 165.0f) + std::sin(s.position.y * 28.0f) * 1.4f);
            const float sheenView = saturate(std::fabs(s.normal.z));
            const Vec3 silkCol = tone * (0.88f + 0.22f * gather);
            tone = ctx.skinAlbedo.lerp(silkCol, lerpf(0.88f, 0.68f, sheenView));
            roughness = 0.20f;
            skinSubsurface = 0.38f;
            extraSlopeU += std::cos(s.position.x * 165.0f) * 0.18f;
        } else if (o == AF_OUTFIT_TRENCH_ARMOR) {
            /* Heavy quilted WWI/dieselpunk ballistic gambeson field wool! */
            const float qY = std::fabs(std::sin(s.position.y * 120.0f));
            tone = tone * (0.82f + 0.26f * smoothstepf(0.0f, 0.28f, qY));
            roughness = 0.68f;
            extraSlopeV += (1.0f - smoothstepf(0.0f, 0.24f, qY)) * 0.32f;
        } else if (o == AF_OUTFIT_SUIT) {
            const float pin = std::exp(-std::pow(std::sin(s.position.x * (3.14159f / 0.014f)), 2.0f) * 38.0f);
            tone = tone.lerp(Vec3(0.16f, 0.18f, 0.24f), pin * 0.32f);
            if (!upper && s.position.z < 0.0f) {
                const float crease = std::exp(-std::pow((std::fabs(s.position.x) - ctx.m->legSeparation) / 0.0045f, 2.0f));
                extraSlopeU += ((std::fabs(s.position.x) > ctx.m->legSeparation) ? 1.0f : -1.0f) * crease * 0.32f;
            }
        } else if ((o == AF_OUTFIT_TSHIRT || o == AF_OUTFIT_JEANS_JACKET) && !upper) {
            const float kneeFade = std::exp(-std::pow((s.position.y - (ctx.m->y.kneeY + 0.08f)) / 0.16f, 2.0f)) *
                                   saturate(-s.normal.z);
            const float whisker = (s.position.y > ctx.m->y.crotchY - 0.04f && s.position.y < ctx.m->y.hipY + 0.03f && s.position.z < 0.0f)
                ? saturate(std::sin((s.position.y - std::fabs(s.position.x) * 0.28f) * 260.0f)) * 0.18f
                : 0.0f;
            tone = tone * (1.0f + 0.42f * kneeFade + whisker);
        } else if (o == AF_OUTFIT_ARMOR_PLATE || o == AF_OUTFIT_HELLKNIGHT) {
            const float qA = std::fabs(std::sin((s.position.x + s.position.y + s.position.z) * 95.0f));
            const float qB = std::fabs(std::sin((s.position.x - s.position.y + s.position.z) * 95.0f));
            const float quilt = minf(qA, qB);
            tone = tone * (0.76f + 0.34f * smoothstepf(0.0f, 0.35f, quilt));
            extraSlopeU += (1.0f - smoothstepf(0.0f, 0.25f, qA)) * 0.35f;
            extraSlopeV += (1.0f - smoothstepf(0.0f, 0.25f, qB)) * 0.35f;
        } else if (o == AF_OUTFIT_CYBORG) {
            const float hx = std::sin(s.position.x * 340.0f) * std::sin(s.position.y * 340.0f + s.position.z * 220.0f);
            tone = tone * (0.82f + 0.36f * saturate(hx + 0.5f));
            extraSlopeU += std::cos(s.position.x * 340.0f) * 0.26f;
        } else if (o == AF_OUTFIT_SPACESUIT) {
            const float rx = std::fabs(std::sin(s.position.x * 160.0f));
            const float ry = std::fabs(std::sin(s.position.y * 160.0f));
            tone = tone * (0.93f + 0.09f * smoothstepf(0.0f, 0.22f, minf(rx, ry)));
        }
    }

    Vec3 albedo = tone * (1.0f + weave * (0.08f * twill - 0.04f)) * (1.0f + weave * (0.04f * fuzz - 0.02f));
    if ((o == AF_OUTFIT_BIKER_GOTH || o == AF_OUTFIT_FISHNET_GOTH) && part != PART_SHIRT && part != PART_METAL) {
        const float grain = 1.0f - saturate(poreNoise(ctx.noise, s.position, 0.0018f) * 2.8f);
        albedo *= 0.93f + 0.12f * grain;
        extraSlopeU += (grain - 0.5f) * 0.08f;
    }
    albedo *= 1.0f + 0.020f * fbm(ctx.noise, s.position * 8.0f, 3);
    out->albedo = albedo;
    out->roughness = clampf(roughness - 0.035f * twill * weave + 0.02f * fuzz * weave, 0.10f, 0.96f);
    out->metallic = metallic;
    out->thickness = (skinSubsurface > 0.0f) ? lerpf(0.008f, 0.018f, skinSubsurface) : 0.008f;
    out->scatterRadius = (skinSubsurface > 0.0f) ? lerpf(0.004f, 0.020f, skinSubsurface) : 0.004f;
    out->tint = (skinSubsurface > 0.0f) ? 0.35f * skinSubsurface : 0.0f;
    out->occlusion = saturate(0.52f + 0.58f * s.curvature);
    const float amp = (wovenTwillFabric ? 0.00024f : 0.00005f) * weave;
    const float stitchAmt = wovenTwillFabric ? weave : 0.0f;
    const float stitchPitch = 0.018f;
    const float stitchX = std::sin(s.position.x * (6.2831853f / stitchPitch));
    const float stitchY = std::sin(s.position.y * (6.2831853f / stitchPitch));
    const float stitchSlopeX = std::cos(s.position.x * (6.2831853f / stitchPitch)) *
                               saturate(1.0f - std::fabs(stitchX) * 2.2f) * 0.14f * stitchAmt;
    const float stitchSlopeY = std::cos(s.position.y * (6.2831853f / stitchPitch)) *
                               saturate(1.0f - std::fabs(stitchY) * 2.2f) * 0.11f * stitchAmt;
    out->reliefGradient = Vec3(std::cos(diagPhase) * amp * 6.2831853f / yarn + stitchSlopeX + extraSlopeU,
                               std::cos(crossPhase) * amp * 6.2831853f / yarn * 0.72f + stitchSlopeY + extraSlopeV, 0.0f);
}

/* Worked steel: sleek brushed & polished knightly plate, with subtle forge patina. */
void evaluateSteel(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out, bool joint) {
    const float hammer = fbm(ctx.noise, s.position * 28.0f, 3, 2.0f, 0.5f);
    const float brush = fbm(ctx.noise, Vec3(s.position.x * 320.0f, s.position.y * 22.0f, s.position.z * 320.0f), 2);
    const float edgeWear = 1.0f - s.curvature;
    Vec3 albedo = (ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.38f, 0.40f, 0.45f)) * (0.94f + 0.10f * hammer);
    albedo = albedo.lerp(Vec3(0.62f, 0.64f, 0.68f), (brush - 0.5f) * 0.18f);
    out->albedo = joint ? Vec3(0.032f, 0.032f, 0.038f) : albedo;
    out->roughness = joint ? 0.68f : clampf(0.22f + 0.08f * saturate(hammer) + 0.10f * edgeWear, 0.16f, 0.42f);
    out->metallic = joint ? 0.22f : 0.82f;
    out->thickness = 0.004f;
    out->scatterRadius = 0.0f;
    out->occlusion = saturate(0.52f + 0.52f * s.curvature);
    out->reliefGradient = joint ? Vec3(0, 0, 0) : Vec3((brush - 0.5f) * 0.14f, hammer * 0.08f, 0.0f);
}

void evaluateShoe(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const int kind = ctx.footwear;
    const int part = ctx.field ? ctx.field->apparelPart(s.position, REGION_SHOE)
                               : (s.position.y < 0.02f ? PART_OUTSOLE : PART_BASE);
    out->metallic = 0.0f;
    out->thickness = 0.006f;
    out->scatterRadius = 0.0f;
    out->occlusion = saturate(0.45f + 0.6f * s.curvature);
    out->reliefGradient = Vec3(0, 0, 0);
    if (part == PART_METAL) {
        out->albedo = (kind == 3) ? Vec3(0.70f, 0.52f, 0.18f) : Vec3(0.68f, 0.70f, 0.75f);
        out->roughness = 0.18f;
        out->metallic = 0.85f;
        return;
    }
    if (part == PART_OUTSOLE) {
        if (kind == 4) {
            /* Signature crimson lacquered Louboutin stiletto sole! */
            out->albedo = Vec3(0.42f, 0.015f, 0.025f);
            out->roughness = 0.16f;
            return;
        }
        const float tread = fbm(ctx.noise, s.position * 90.0f, 3, 2.2f, 0.55f);
        out->albedo = Vec3(0.028f, 0.028f, 0.032f) * (0.85f + 0.3f * saturate(tread));
        out->roughness = 0.80f;
        return;
    }
    if (part == PART_STEEL) {
        evaluateSteel(ctx, s, out, false);
        return;
    }
    if (kind == 3 && part == PART_TRIM) {
        evaluateSteel(ctx, s, out, true);
        return;
    }

    /* What each kind of shoe is made of, when the spec does not name a colour. */
    Vec3 base = ctx.tone[REGION_SHOE] * 3.4f;
    float rough = 0.45f;
    bool leather = true;
    switch (kind) {
        case 1: base = Vec3(0.036f, 0.050f, 0.098f); rough = 0.68f; leather = false; break;
        case 2:
            if (ctx.outfit == AF_OUTFIT_SPACESUIT) {
                base = Vec3(0.46f, 0.48f, 0.54f); rough = 0.28f;
            } else if (ctx.outfit == AF_OUTFIT_SUIT || ctx.outfit == AF_OUTFIT_COAT) {
                base = Vec3(0.014f, 0.014f, 0.018f); rough = 0.20f;
            } else if (ctx.outfit == AF_OUTFIT_HARLEY_JESTER) {
                /* Asymmetric Harley Quinn jester boots: crimson left (-X), obsidian right (+X)! */
                base = (s.position.x < 0.0f) ? Vec3(0.42f, 0.015f, 0.026f) : Vec3(0.015f, 0.015f, 0.020f);
                rough = 0.18f;
            } else if (ctx.outfit == AF_OUTFIT_BIKER_GOTH || ctx.outfit == AF_OUTFIT_CYBORG ||
                       ctx.outfit == AF_OUTFIT_CORSET || ctx.outfit == AF_OUTFIT_HELLKNIGHT ||
                       ctx.outfit == AF_OUTFIT_LACE_LINGERIE || ctx.outfit == AF_OUTFIT_FISHNET_GOTH ||
                       ctx.outfit == AF_OUTFIT_DEVIL_SUCCUBUS || ctx.outfit == AF_OUTFIT_GOTHIC_DOLL ||
                       ctx.outfit == AF_OUTFIT_BODY_HARNESS || ctx.outfit == AF_OUTFIT_DARK_VALKYRIE) {
                base = Vec3(0.016f, 0.016f, 0.022f); rough = 0.22f;
            } else if (ctx.outfit == AF_OUTFIT_TRENCH_ARMOR) {
                base = Vec3(0.038f, 0.026f, 0.018f); rough = 0.44f;
            } else {
                base = Vec3(0.068f, 0.034f, 0.016f); rough = 0.40f;
            }
            break;
        case 4:
            if (ctx.outfit == AF_OUTFIT_LATEX_NURSE) {
                base = Vec3(0.84f, 0.84f, 0.86f); rough = 0.10f; /* mirror-gloss white nurse stilettos! */
            } else if (ctx.outfit == AF_OUTFIT_SILK_GODDESS) {
                base = Vec3(0.72f, 0.54f, 0.20f); rough = 0.18f; /* gilded gold goddess heels! */
            } else {
                base = Vec3(0.012f, 0.012f, 0.015f); rough = 0.12f;
            }
            break;
        case 5: base = Vec3(0.68f, 0.68f, 0.66f); rough = 0.66f; leather = false; break;
        default: break;
    }
    if (ctx.gearGiven) base = ctx.tone[REGION_SHOE];
    switch (part) {
        case PART_SOLE:
            out->albedo = (kind == 5) ? Vec3(0.20f, 0.21f, 0.22f) : Vec3(0.82f, 0.82f, 0.79f);
            out->roughness = 0.56f;
            return;
        case PART_TOECAP: out->albedo = Vec3(0.82f, 0.82f, 0.79f); out->roughness = 0.48f; return;
        case PART_LACE:   out->albedo = Vec3(0.86f, 0.86f, 0.84f); out->roughness = 0.82f; return;
        case PART_ACCENT:
            base = (kind == 4) ? Vec3(0.018f, 0.016f, 0.022f) : (base * 1.85f + Vec3(0.02f, 0.02f, 0.02f));
            break;
        case PART_TRIM:   base = (kind == 5) ? Vec3(0.24f, 0.25f, 0.27f) : base * 0.42f; break;
        default: break;
    }
    if (leather) {
        const float grain = 0.5f + 0.5f * fbm(ctx.noise, s.position * 200.0f, 3, 2.2f, 0.5f);
        const float creases = saturate((fbm(ctx.noise, s.position * 42.0f, 3, 2.2f, 0.55f) - 0.50f) * 3.0f);
        out->albedo = base * (0.93f + 0.14f * grain) * (1.0f - 0.18f * creases);
        out->roughness = saturate(rough + 0.14f * creases - 0.04f * grain);
        out->reliefGradient = Vec3((grain - 0.5f) * 0.18f, creases * 0.24f, 0.0f);
    } else {
        const float weave = fbm(ctx.noise, s.position * 240.0f, 2, 2.1f, 0.5f);
        out->albedo = base * (0.94f + 0.10f * weave);
        out->roughness = rough;
    }
}

void evaluateGear(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const int part = ctx.field ? ctx.field->apparelPart(s.position, REGION_GEAR) : PART_BASE;
    const bool aboveShoulders = ctx.m && (s.position.y > ctx.m->y.chinY + 0.015f);
    const bool behindPelvis = ctx.m && (s.position.z > ctx.m->hip.centreZ + ctx.m->hip.rz * 0.55f);

    /* --- 1. Standalone 3D Headgear / Horns / Ears / Tails / Demon & Feathered Wings --- */
    if (ctx.fx.headgear == 9 && aboveShoulders && part == PART_METAL) {
        /* Burnished dark-gold ornamental spiral bands wrapping Royal Ram Horns! */
        const float sheen = fbm(ctx.noise, s.position * 140.0f, 2);
        out->albedo = Vec3(0.76f, 0.56f, 0.22f) * (0.90f + 0.18f * sheen);
        out->roughness = 0.18f;
        out->metallic = 0.90f;
        out->occlusion = saturate(0.58f + 0.42f * s.curvature);
        return;
    }
    if (part == PART_SHIRT && (ctx.fx.headgear == 1 || ctx.fx.headgear == 9 || ctx.fx.tailWings == 1 || ctx.fx.tailWings == 4)) {
        /* Curved Demon / Royal Ram Horns (above crown/temples) & Spade-Tipped Devil Tail:
           ridged dark obsidian keratin warming to smouldering crimson/amber toward the tip! */
        const float ring = 0.5f + 0.5f * std::sin((s.position.y + s.position.z) * 260.0f);
        const float tipGrad = aboveShoulders
            ? ((ctx.fx.headgear == 9)
                ? smoothstepf(ctx.m->head.rx * 1.15f, ctx.m->head.rx * 1.85f, std::fabs(s.position.x))
                : smoothstepf(ctx.m->y.crownY - 0.02f, ctx.m->y.crownY + 0.12f, s.position.y))
            : smoothstepf(0.06f, 0.30f, s.position.z - ctx.m->hip.centreZ);
        const Vec3 tipTint = (ctx.fx.headgear == 9)
            ? Vec3(0.32f, 0.08f, 0.18f).lerp(ctx.fx.accent * 0.55f, 0.45f)
            : Vec3(0.44f, 0.020f, 0.028f);
        out->albedo = Vec3(0.020f, 0.014f, 0.018f).lerp(tipTint, tipGrad * 0.85f) *
                      (0.84f + 0.28f * ring);
        out->roughness = lerpf(0.32f, 0.18f, tipGrad);
        out->metallic = 0.08f;
        out->occlusion = saturate(0.55f + 0.45f * s.curvature);
        out->reliefGradient = Vec3(0.0f, std::cos((s.position.y + s.position.z) * 260.0f) * 0.35f, 0.0f);
        return;
    }
    if (ctx.fx.tailWings == 2 && behindPelvis && part == PART_LACE) {
        /* Fluffy snow-white velvet bunny cottontail! */
        const float fluff = fbm(ctx.noise, s.position * 260.0f, 3);
        out->albedo = Vec3(0.88f, 0.87f, 0.89f) * (0.88f + 0.20f * fluff);
        out->roughness = 0.86f;
        out->metallic = 0.0f;
        out->occlusion = saturate(0.58f + 0.42f * fluff);
        out->reliefGradient = Vec3((fluff - 0.5f) * 1.4f, (fluff - 0.5f) * 1.4f, 0.0f);
        return;
    }
    if ((ctx.fx.tailWings == 3 || ctx.fx.tailWings == 4) &&
        (part == PART_TRIM || part == PART_ACCENT) &&
        s.position.z > ctx.m->chest.centreZ + 0.04f &&
        s.position.y > ctx.m->y.hipY - 0.08f && std::fabs(s.position.x) > 0.03f) {
        /* Sculpted Bat / Succubus Demon Wings: dark obsidian chitin struts + crimson-veined
           translucent bat membrane with organic vascular veins and edge darkening! */
        const float vein = saturate(fbm(ctx.noise, s.position * 52.0f, 3) * 1.35f);
        const float microFold = fbm(ctx.noise, s.position * 140.0f, 2) - 0.5f;
        const float spanFrac = saturate((std::fabs(s.position.x) - 0.06f) / 0.32f);
        if (part == PART_TRIM) {
            out->albedo = Vec3(0.018f, 0.014f, 0.022f).lerp(Vec3(0.08f, 0.016f, 0.022f), spanFrac * 0.35f);
            out->roughness = 0.26f; out->metallic = 0.14f;
            out->reliefGradient = Vec3(microFold * 0.45f, microFold * 0.35f, 0.0f);
        } else {
            const Vec3 coreCrimson = Vec3(0.38f, 0.016f, 0.028f);
            const Vec3 darkEdge = Vec3(0.024f, 0.010f, 0.016f);
            out->albedo = darkEdge.lerp(coreCrimson, saturate(vein * 0.80f * (1.05f - 0.42f * spanFrac)));
            out->roughness = lerpf(0.32f, 0.46f, spanFrac); out->metallic = 0.0f;
            out->thickness = 0.010f; out->scatterRadius = 0.018f;
            out->reliefGradient = Vec3(microFold * 0.70f, (vein - 0.5f) * 0.65f, 0.0f);
        }
        out->occlusion = saturate(0.52f + 0.48f * s.curvature);
        return;
    }
    if (ctx.fx.tailWings == 5 &&
        (part == PART_TRIM || part == PART_LACE) &&
        s.position.z > ctx.m->chest.centreZ + 0.04f &&
        s.position.y > ctx.m->y.hipY - 0.14f && std::fabs(s.position.x) > 0.03f) {
        /* Sculpted Feathered Angel / Valkyrie Wings: iridescent raven-obsidian plumage on
           dark-fantasy outfits, or luminous pearlescent ivory-gold angel plumage otherwise! */
        const bool darkPlumage = (ctx.outfit == AF_OUTFIT_DARK_VALKYRIE ||
                                  ctx.outfit == AF_OUTFIT_HELLKNIGHT ||
                                  ctx.outfit == AF_OUTFIT_DEVIL_SUCCUBUS ||
                                  ctx.outfit == AF_OUTFIT_GOTHIC_DOLL ||
                                  ctx.outfit == AF_OUTFIT_FISHNET_GOTH ||
                                  ctx.outfit == AF_OUTFIT_BIKER_GOTH ||
                                  ctx.outfit == AF_OUTFIT_BODY_HARNESS ||
                                  ctx.outfit == AF_OUTFIT_CORSET);
        const float barb = 0.5f + 0.5f * std::sin((std::fabs(s.position.x) * 320.0f) - (s.position.y * 210.0f));
        const float plumeVar = fbm(ctx.noise, s.position * 48.0f, 3);
        const float spanFrac = saturate((std::fabs(s.position.x) - 0.05f) / 0.38f);
        if (darkPlumage) {
            const Vec3 baseRaven = Vec3(0.018f, 0.016f, 0.026f);
            const Vec3 sheenTint = Vec3(0.11f, 0.045f, 0.16f).lerp(ctx.fx.accent * 0.32f, 0.45f);
            out->albedo = baseRaven.lerp(sheenTint, saturate((part == PART_TRIM ? 0.55f : 0.28f) * barb + 0.25f * spanFrac));
            out->roughness = (part == PART_TRIM) ? 0.28f : 0.44f;
            out->metallic = (part == PART_TRIM) ? 0.22f : 0.08f;
        } else {
            const Vec3 ivory = Vec3(0.92f, 0.90f, 0.87f);
            const Vec3 warmGold = Vec3(0.88f, 0.74f, 0.48f);
            out->albedo = ivory.lerp(warmGold, (part == PART_TRIM ? 0.36f : 0.12f) * (0.6f + 0.4f * plumeVar)) *
                          (0.90f + 0.14f * barb);
            out->roughness = (part == PART_TRIM) ? 0.34f : 0.52f;
            out->metallic = (part == PART_TRIM) ? 0.12f : 0.0f;
            out->thickness = 0.012f;
            out->scatterRadius = 0.014f;
        }
        out->occlusion = saturate(0.56f + 0.44f * s.curvature);
        out->reliefGradient = Vec3(std::cos((std::fabs(s.position.x) * 320.0f) - (s.position.y * 210.0f)) * 0.55f,
                                   (plumeVar - 0.5f) * 0.40f, 0.0f);
        return;
    }
    if (aboveShoulders && ctx.fx.headgear >= 2) {
        if (ctx.fx.headgear == 2) {
            /* Imperial Roman Galea Helmet + Crimson Horsehair Crista Crest! */
            if (part == PART_ACCENT) {
                const float hair = 0.5f + 0.5f * std::sin((s.position.z * 320.0f) + s.position.y * 80.0f);
                out->albedo = Vec3(0.46f, 0.018f, 0.022f) * (0.78f + 0.38f * hair);
                out->roughness = 0.62f; out->metallic = 0.0f;
                out->reliefGradient = Vec3(0.0f, std::cos(s.position.z * 320.0f) * 0.45f, 0.0f);
                return;
            }
            if (part == PART_METAL) {
                out->albedo = Vec3(0.76f, 0.54f, 0.18f);
                out->roughness = 0.18f; out->metallic = 0.88f;
                return;
            }
            evaluateSteel(ctx, s, out, false);
            return;
        }
        if (ctx.fx.headgear == 3) {
            /* Gothic Visored Knight Great-Helm! */
            if (part == PART_PANEL) { out->albedo = Vec3(0.008f, 0.008f, 0.010f); out->roughness = 0.85f; out->metallic = 0.0f; return; }
            if (part == PART_METAL) { out->albedo = Vec3(0.72f, 0.52f, 0.18f); out->roughness = 0.20f; out->metallic = 0.86f; return; }
            evaluateSteel(ctx, s, out, false);
            return;
        }
        if (ctx.fx.headgear == 4) {
            /* Plush Velvet Club Bunny Ears with Pale-Blush Pink Satin Inner Ear! */
            if (part == PART_TOECAP) {
                out->albedo = Vec3(0.68f, 0.32f, 0.38f);
                out->roughness = 0.24f; out->metallic = 0.0f;
            } else {
                out->albedo = Vec3(0.014f, 0.012f, 0.020f);
                out->roughness = 0.22f; out->metallic = 0.0f;
            }
            out->occlusion = saturate(0.58f + 0.42f * s.curvature);
            return;
        }
        if (ctx.fx.headgear == 5) {
            /* Gloss White Latex Nurse Cap with Vivid Crimson Medical Cross! */
            out->albedo = (part == PART_ACCENT) ? Vec3(0.54f, 0.016f, 0.026f) : Vec3(0.86f, 0.86f, 0.88f);
            out->roughness = 0.12f; out->metallic = 0.0f;
            out->occlusion = saturate(0.60f + 0.40f * s.curvature);
            return;
        }
        if (ctx.fx.headgear == 6) {
            /* Gothic Spiked Rose Crown / Tiara: crimson velvet roses + blackened silver spikes! */
            if (part == PART_ACCENT) {
                const float petal = 0.5f + 0.5f * std::sin(s.position.x * 420.0f) * std::cos(s.position.y * 420.0f);
                out->albedo = Vec3(0.38f, 0.012f, 0.028f) * (0.78f + 0.38f * petal);
                out->roughness = 0.34f; out->metallic = 0.0f;
            } else {
                out->albedo = Vec3(0.28f, 0.30f, 0.35f);
                out->roughness = 0.16f; out->metallic = 0.90f;
            }
            out->occlusion = saturate(0.55f + 0.45f * s.curvature);
            return;
        }
        if (ctx.fx.headgear == 7) {
            /* Cyberpunk Neon Tactical Visor! */
            if (part == PART_BUTTON) {
                out->albedo = (ctx.fx.accent * 2.8f + Vec3(0.18f, 0.45f, 0.72f)).minv(Vec3(1.0f, 1.0f, 1.0f));
                out->roughness = 0.05f; out->metallic = 0.0f; out->occlusion = 1.0f;
            } else {
                out->albedo = Vec3(0.18f, 0.20f, 0.25f);
                out->roughness = 0.20f; out->metallic = 0.84f;
            }
            return;
        }
    }

    /* --- 2. New Outfit-Specific Gear Materials (17, 18, 19, 20, 22, 24, 26) --- */
    if (ctx.outfit == AF_OUTFIT_ROMAN_CENTURION) {
        const float hammer = fbm(ctx.noise, s.position * 36.0f, 3);
        if (part == PART_STEEL) { evaluateSteel(ctx, s, out, false); return; }
        if (part == PART_ACCENT) {
            /* Espresso oiled leather pteruges straps & cingulum belt! */
            const float grain = fbm(ctx.noise, s.position * 180.0f, 2);
            out->albedo = Vec3(0.085f, 0.032f, 0.016f) * (0.90f + 0.20f * grain);
            out->roughness = 0.42f; out->metallic = 0.0f;
            out->occlusion = saturate(0.55f + 0.45f * s.curvature);
            return;
        }
        /* Burnished Imperial gold-bronze lorica musculata cuirass, medallions, bracers & greaves! */
        const Vec3 bronze = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.68f, 0.46f, 0.15f);
        out->albedo = bronze * (0.90f + 0.20f * hammer);
        out->roughness = 0.21f; out->metallic = 0.88f;
        out->occlusion = saturate(0.54f + 0.46f * s.curvature);
        out->reliefGradient = Vec3((hammer - 0.5f) * 0.22f, 0.0f, 0.0f);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_VIKING_FUR) {
        if (part == PART_PANEL) {
            /* Lush frost-tipped Nordic timber-wolf fur mantle & waist pelt! */
            const float strand = fbm(ctx.noise, Vec3(s.position.x * 260.0f, s.position.y * 85.0f, s.position.z * 260.0f), 3);
            const float guardHair = smoothstepf(0.42f, 0.86f, strand);
            out->albedo = Vec3(0.038f, 0.032f, 0.028f).lerp(Vec3(0.34f, 0.31f, 0.27f), guardHair);
            out->roughness = 0.84f; out->metallic = 0.0f;
            out->occlusion = saturate(0.44f + 0.56f * strand);
            out->reliefGradient = Vec3((strand - 0.5f) * 2.4f, (guardHair - 0.5f) * 1.5f, 0.0f);
            return;
        }
        if (part == PART_METAL) {
            /* Antique Nordic knotwork bronze boss & studs! */
            out->albedo = Vec3(0.58f, 0.42f, 0.16f);
            out->roughness = 0.26f; out->metallic = 0.82f;
            return;
        }
        const float grain = fbm(ctx.noise, s.position * 170.0f, 3);
        const Vec3 leather = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.115f, 0.056f, 0.026f);
        out->albedo = leather * (0.88f + 0.24f * grain);
        out->roughness = 0.44f; out->metallic = 0.0f;
        out->occlusion = saturate(0.52f + 0.48f * s.curvature);
        out->reliefGradient = Vec3((grain - 0.5f) * 0.28f, 0.0f, 0.0f);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_TRENCH_ARMOR) {
        /* Heavy WWI / Dieselpunk rolled-iron Sappenpanzer ballistic plate! */
        if (part == PART_ACCENT) {
            out->albedo = Vec3(0.095f, 0.048f, 0.022f);
            out->roughness = 0.46f; out->metallic = 0.0f;
            return;
        }
        if (part == PART_TRIM) { evaluateSteel(ctx, s, out, true); return; }
        if (part == PART_METAL) {
            out->albedo = Vec3(0.46f, 0.47f, 0.50f);
            out->roughness = 0.24f; out->metallic = 0.88f;
            return;
        }
        const float hammer = fbm(ctx.noise, s.position * 42.0f, 3);
        const Vec3 gunmetal = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.14f, 0.15f, 0.16f);
        out->albedo = gunmetal * (0.88f + 0.24f * hammer);
        out->roughness = 0.34f; out->metallic = 0.80f;
        out->occlusion = saturate(0.50f + 0.50f * s.curvature);
        out->reliefGradient = Vec3((hammer - 0.5f) * 0.45f, 0.0f, 0.0f);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_BUNNY_CLUB) {
        /* Crisp snow-white French tuxedo wing collar & wrist cuffs + jet-black satin bow-tie + gold cufflinks! */
        if (part == PART_SOLE) { out->albedo = Vec3(0.88f, 0.88f, 0.89f); out->roughness = 0.34f; out->metallic = 0.0f; return; }
        if (part == PART_METAL) { out->albedo = Vec3(0.76f, 0.56f, 0.18f); out->roughness = 0.14f; out->metallic = 0.90f; return; }
        out->albedo = Vec3(0.014f, 0.012f, 0.018f); out->roughness = 0.18f; out->metallic = 0.0f;
        return;
    }
    if (ctx.outfit == AF_OUTFIT_HARLEY_JESTER || ctx.outfit == AF_OUTFIT_DEVIL_SUCCUBUS || ctx.outfit == AF_OUTFIT_BODY_HARNESS) {
        if (part == PART_BUTTON) {
            /* Crimson ruby cabochon at succubus throat choker! */
            out->albedo = Vec3(0.62f, 0.015f, 0.032f); out->roughness = 0.06f; out->metallic = 0.10f; return;
        }
        if (part == PART_METAL) {
            /* Mirror-polished silver O-rings, pyramid studs & buckles! */
            out->albedo = (ctx.outfit == AF_OUTFIT_HARLEY_JESTER && s.position.y > ctx.m->y.shoulderY)
                ? Vec3(0.76f, 0.58f, 0.18f) : Vec3(0.74f, 0.76f, 0.81f);
            out->roughness = 0.14f; out->metallic = 0.90f;
            return;
        }
        if (part == PART_ACCENT) {
            out->albedo = Vec3(0.46f, 0.016f, 0.028f); out->roughness = 0.18f; out->metallic = 0.0f;
            return;
        }
        const float grain = fbm(ctx.noise, s.position * 190.0f, 2);
        out->albedo = (ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.016f, 0.015f, 0.022f)) * (0.92f + 0.16f * grain);
        out->roughness = 0.24f; out->metallic = 0.0f;
        out->occlusion = saturate(0.55f + 0.45f * s.curvature);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_GOTHIC_DOLL) {
        /* Victorian gothic choker: faceted Blood-Ruby teardrop pendant, antique silver filigree & dark velvet! */
        if (part == PART_BUTTON) {
            const float facet = 0.85f + 0.25f * std::fabs(std::sin((s.position.x * 420.0f) + (s.position.y * 360.0f)));
            out->albedo = (Vec3(0.68f, 0.012f, 0.024f) * facet).minv(Vec3(0.95f, 0.04f, 0.06f));
            out->roughness = 0.05f;
            out->metallic = 0.12f;
            out->occlusion = saturate(0.75f + 0.25f * s.curvature);
            return;
        }
        if (part == PART_METAL) {
            out->albedo = Vec3(0.74f, 0.75f, 0.80f);
            out->roughness = 0.16f;
            out->metallic = 0.90f;
            out->occlusion = saturate(0.65f + 0.35f * s.curvature);
            return;
        }
        const float nap = fbm(ctx.noise, s.position * 220.0f, 2);
        out->albedo = Vec3(0.018f, 0.010f, 0.022f) * (0.88f + 0.24f * nap);
        out->roughness = 0.56f;
        out->metallic = 0.0f;
        out->occlusion = saturate(0.55f + 0.45f * s.curvature);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_DARK_VALKYRIE) {
        /* Hammered blackened gothic obsidian-steel plate with Blood-Ruby pendant & ornate crimson-silver filigree! */
        const float hammer = fbm(ctx.noise, s.position * 30.0f, 3, 2.0f, 0.5f);
        const float filigree = 0.5f + 0.5f * std::sin((s.position.x + s.position.y) * 240.0f);
        if (part == PART_BUTTON) {
            out->albedo = Vec3(0.68f, 0.012f, 0.024f);
            out->roughness = 0.05f;
            out->metallic = 0.12f;
            out->occlusion = saturate(0.75f + 0.25f * s.curvature);
            return;
        }
        if (part == PART_TRIM) {
            out->albedo = Vec3(0.56f, 0.045f, 0.068f).lerp(Vec3(0.74f, 0.72f, 0.78f), filigree * 0.55f);
            out->roughness = 0.16f;
            out->metallic = 0.90f;
            out->occlusion = saturate(0.65f + 0.35f * s.curvature);
            return;
        }
        const Vec3 plateBase = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.032f, 0.030f, 0.042f);
        out->albedo = plateBase * (0.86f + 0.28f * hammer);
        out->roughness = lerpf(0.18f, 0.28f, hammer);
        out->metallic = 0.88f;
        out->occlusion = saturate(0.56f + 0.44f * s.curvature);
        out->reliefGradient = Vec3((hammer - 0.5f) * 0.45f, (filigree - 0.5f) * 0.25f, 0.0f);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_HELLKNIGHT) {
        /* Sleek blackened forged obsidian-iron plate with incandescent molten-magma rune fissures (/avatar/armor)! */
        const float hammer = fbm(ctx.noise, s.position * 26.0f, 3, 2.0f, 0.5f);
        const float brush = fbm(ctx.noise, Vec3(s.position.x * 320.0f, s.position.y * 18.0f, s.position.z * 320.0f), 2);
        Vec3 base = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.036f, 0.035f, 0.046f);
        if (part == PART_BUTTON) {
            /* Incandescent molten orange-gold magma core & rune veins! */
            const float pulse = 0.88f + 0.24f * saturate(fbm(ctx.noise, s.position * 140.0f, 2));
            out->albedo = (Vec3(0.98f, 0.34f, 0.040f) * pulse).minv(Vec3(1.0f, 0.65f, 0.12f));
            out->roughness = 0.08f;
            out->metallic = 0.0f;
            out->occlusion = 1.0f;
            return;
        }
        if (part == PART_TRIM) {
            out->albedo = Vec3(0.38f, 0.026f, 0.020f) * (0.92f + 0.16f * hammer);
            out->roughness = 0.20f;
            out->metallic = 0.78f;
            out->occlusion = saturate(0.55f + 0.45f * s.curvature);
            out->reliefGradient = Vec3((brush - 0.5f) * 0.14f, hammer * 0.08f, 0.0f);
            return;
        }
        base = base * (0.92f + 0.16f * hammer);
        base = base.lerp(Vec3(0.14f, 0.15f, 0.18f), (brush - 0.5f) * 0.20f);
        out->albedo = base;
        out->roughness = clampf(0.22f + 0.08f * saturate(hammer), 0.16f, 0.36f);
        out->metallic = 0.84f;
        out->thickness = 0.004f;
        out->scatterRadius = 0.0f;
        out->occlusion = saturate(0.52f + 0.50f * s.curvature);
        out->reliefGradient = Vec3((brush - 0.5f) * 0.14f, hammer * 0.08f, 0.0f);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_CYBORG) {
        /* Brushed satin titanium-chrome synth chassis + glowing violet/cyan arc-reactor nodes (/avatar/cyborgs)! */
        const float brush = fbm(ctx.noise, Vec3(s.position.x * 320.0f, s.position.y * 24.0f, s.position.z * 320.0f), 2);
        Vec3 base = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.36f, 0.38f, 0.44f);
        float rough = 0.22f, metal = 0.80f;
        const Vec3 glowCol = (ctx.fx.accent * 2.6f + Vec3(0.22f, 0.38f, 0.62f)).minv(Vec3(1.0f, 1.0f, 1.0f));
        switch (part) {
            case PART_BUTTON:
                out->albedo = glowCol;
                out->roughness = 0.06f; out->metallic = 0.0f; out->occlusion = 1.0f;
                return;
            case PART_ACCENT:
                out->albedo = glowCol * 0.88f;
                out->roughness = 0.12f; out->metallic = 0.15f; out->occlusion = 0.95f;
                return;
            case PART_METAL:  base = Vec3(0.66f, 0.68f, 0.74f); rough = 0.16f; metal = 0.88f; break;
            case PART_PANEL:  base = Vec3(0.030f, 0.034f, 0.044f); rough = 0.30f; metal = 0.28f; break;
            case PART_TRIM:   base = Vec3(0.070f, 0.076f, 0.094f); rough = 0.40f; metal = 0.48f; break;
            default: break;
        }
        out->albedo = base * (0.92f + 0.16f * brush);
        out->roughness = rough;
        out->metallic = metal;
        out->thickness = 0.005f;
        out->scatterRadius = 0.0f;
        out->occlusion = saturate(0.52f + 0.52f * s.curvature);
        out->reliefGradient = Vec3((brush - 0.5f) * 0.8f, 0.0f, 0.0f);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_ARMOR_PLATE && part == PART_METAL) {
        const float polish = fbm(ctx.noise, s.position * 90.0f, 2);
        out->albedo = Vec3(0.72f, 0.52f, 0.18f) * (0.90f + 0.20f * polish);
        out->roughness = 0.20f;
        out->metallic = 0.86f;
        out->thickness = 0.004f;
        out->scatterRadius = 0.0f;
        out->occlusion = saturate(0.55f + 0.45f * s.curvature);
        return;
    }
    if (part == PART_STEEL || ((ctx.outfit == AF_OUTFIT_ARMOR_PLATE || !ctx.field) && part == PART_BASE)) {
        evaluateSteel(ctx, s, out, false);
        return;
    }
    if (part == PART_TRIM && (ctx.outfit == AF_OUTFIT_ARMOR_PLATE || ctx.footwear == 3)) {
        evaluateSteel(ctx, s, out, true);
        return;
    }
    if (ctx.outfit == AF_OUTFIT_ARMOR_LEATHER) {
        if (part == PART_PANEL) {
            /* Directional dark-grey/espresso wolf-fur shoulder mantle! */
            const float strand = fbm(ctx.noise, Vec3(s.position.x * 280.0f, s.position.y * 90.0f, s.position.z * 280.0f), 3);
            const float tip = smoothstepf(0.45f, 0.85f, strand);
            out->albedo = Vec3(0.032f, 0.026f, 0.022f).lerp(Vec3(0.16f, 0.14f, 0.12f), tip);
            out->roughness = 0.84f;
            out->metallic = 0.0f;
            out->occlusion = saturate(0.42f + 0.58f * strand);
            out->reliefGradient = Vec3((strand - 0.5f) * 2.2f, (tip - 0.5f) * 1.4f, 0.0f);
            return;
        }
        if (part == PART_BUTTON) {
            out->albedo = Vec3(0.025f, 0.42f, 0.14f);
            out->roughness = 0.08f;
            out->metallic = 0.10f;
            out->occlusion = 0.95f;
            return;
        }
        if (part == PART_LACE) {
            out->albedo = Vec3(0.28f, 0.18f, 0.09f);
            out->roughness = 0.72f;
            out->metallic = 0.0f;
            out->occlusion = 0.75f;
            return;
        }
        Vec3 base = ctx.gearGiven ? ctx.tone[REGION_GEAR] : Vec3(0.145f, 0.072f, 0.030f);
        float rough = 0.48f, metal = 0.0f;
        switch (part) {
            case PART_TRIM:   base = base * 0.22f; rough = 0.76f; break;
            case PART_ACCENT: base = base * 0.52f; rough = 0.40f; break;
            case PART_METAL:  base = Vec3(0.60f, 0.44f, 0.16f); rough = 0.26f; metal = 0.78f; break;
            default: break;
        }
        const float grain = 0.5f + 0.5f * fbm(ctx.noise, s.position * 180.0f, 3, 2.2f, 0.5f);
        const float creases = saturate((fbm(ctx.noise, s.position * 42.0f, 3, 2.2f, 0.55f) - 0.48f) * 3.2f);
        const float leatherLook = (part == PART_METAL) ? 0.0f : 1.0f;
        out->albedo = base * (1.0f + leatherLook * (0.14f * grain - 0.07f)) * (1.0f - leatherLook * 0.18f * creases);
        out->roughness = saturate(rough + leatherLook * (0.14f * creases - 0.05f * grain));
        out->metallic = metal;
        out->thickness = 0.006f;
        out->scatterRadius = 0.0f;
        out->occlusion = saturate(0.5f + 0.55f * s.curvature);
        out->reliefGradient = Vec3((grain - 0.5f) * 0.22f, creases * 0.28f, 0.0f) * leatherLook;
        return;
    }
    if (ctx.outfit == AF_OUTFIT_SPACESUIT) {
        Vec3 base(0.72f, 0.72f, 0.71f);
        float rough = 0.46f, metal = 0.0f;
        switch (part) {
            case PART_METAL:  base = Vec3(0.58f, 0.60f, 0.65f); rough = 0.24f; metal = 0.76f; break;
            case PART_PANEL:  base = Vec3(0.024f, 0.028f, 0.038f); rough = 0.26f; break;
            case PART_ACCENT: base = Vec3(0.55f, 0.032f, 0.028f); rough = 0.36f; break;
            case PART_BUTTON: base = Vec3(0.08f, 0.72f, 0.88f); rough = 0.08f; break;
            case PART_TRIM:   base = Vec3(0.16f, 0.17f, 0.20f); rough = 0.64f; break;
            default: break;
        }
        out->albedo = base * (0.97f + 0.06f * fbm(ctx.noise, s.position * 30.0f, 2));
        out->roughness = rough;
        out->metallic = metal;
        out->thickness = 0.006f;
        out->scatterRadius = 0.0f;
        out->occlusion = saturate(0.5f + 0.55f * s.curvature);
        out->reliefGradient = Vec3(0, 0, 0);
        return;
    }
    /* Cast steel: work-hardened plates with a hammered surface and wear along the edges where
       curvature is high. */
    const float hammer = fbm(ctx.noise, s.position * 55.0f, 4, 2.1f, 0.5f);
    const float scratches = saturate((fbm(ctx.noise, Vec3(s.position.x * 350.0f, s.position.y * 12.0f, s.position.z * 350.0f), 2) - 0.5f) * 6.0f);
    const float edgeWear = 1.0f - s.curvature;
    Vec3 albedo = Vec3(0.60f, 0.58f, 0.54f) * (0.86f + 0.22f * hammer);
    albedo = albedo.lerp(Vec3(0.78f, 0.76f, 0.72f), scratches * 0.35f);
    out->albedo = albedo;
    out->roughness = saturate(0.30f + 0.30f * saturate(hammer) + 0.25f * edgeWear - 0.10f * scratches);
    out->metallic = 1.0f;
    out->thickness = 0.004f;
    out->scatterRadius = 0.0f;
    out->occlusion = saturate(0.5f + 0.55f * s.curvature);
    out->reliefGradient = Vec3(hammer * 1.5f, hammer * -1.1f, 0.0f);
}

void evaluateSurface(const MaterialContext& ctx, const SurfaceSample& s, SurfaceOut* out) {
    const MaterialDef& mat = materialForRegion(s.region);
    out->albedo = mat.baseColor;
    out->roughness = mat.roughness;
    out->metallic = mat.metallic;
    out->occlusion = 1.0f;
    out->thickness = 0.02f;
    out->scatterRadius = mat.subsurface * 0.02f;
    out->tint = 0.0f;
    out->reliefGradient = Vec3(0, 0, 0);

    switch (s.region) {
        case REGION_EYE_L: case REGION_EYE_R:       evaluateEye(ctx, s, out); break;
        case REGION_CORNEA_L: case REGION_CORNEA_R: evaluateCornea(ctx, s, out); break;
        case REGION_TEETH:                          evaluateTeeth(ctx, s, out); break;
        case REGION_TONGUE:                   evaluateTongue(ctx, s, out); break;
        case REGION_LIPS:                     evaluateLips(ctx, s, out); break;
        case REGION_NAIL:                     evaluateNail(ctx, s, out); break;
        case REGION_CLOTH_UPPER:              evaluateCloth(ctx, s, out, true, mat); break;
        case REGION_CLOTH_LOWER:              evaluateCloth(ctx, s, out, false, mat); break;
        case REGION_SHOE:                     evaluateShoe(ctx, s, out); break;
        case REGION_GEAR:                     evaluateGear(ctx, s, out); break;
        case REGION_HAIR: case REGION_LASH: {
            /* Strand colour with a slow variation along the fall of the hair, so a head of hair
               is not one flat value. */
            const float strand = fbm(ctx.noise, Vec3(s.position.x * 140.0f, s.position.y * 9.0f, s.position.z * 140.0f), 2);
            out->albedo = ctx.tone[s.region] * (0.80f + 0.40f * strand);
            /* Root to tip (integration f6882b1): darker at the root, a little lighter at the
               ends. The chosen colour itself is in ctx.tone, so it reaches the GLB in this map. */
            if (s.region == REGION_HAIR) out->albedo = out->albedo * hairRootTipTint(*ctx.m, s.position.y);
            out->roughness = mat.roughness;
            out->anisotropyHint = 1.0f;
            if (s.region == REGION_HAIR && ctx.spec->hair_style == AF_HAIR_BUZZ) {
                /* A buzz cut is stubble: the scalp shows between the hairs. Baked as solid hair
                   colour it was the short style again. */
                const float stubble = fbm(ctx.noise, s.position * 420.0f, 2, 2.1f, 0.5f);
                const float cover = saturate(0.80f + 0.22f * (stubble - 0.5f) * 2.0f);
                out->albedo = ctx.skinAlbedo.lerp(ctx.tone[REGION_HAIR], cover);
                out->roughness = 0.60f;
                out->anisotropyHint = 0.0f;
            } else if (s.region == REGION_HAIR && ctx.spec->hair_style == AF_HAIR_AFRO) {
                /* Tight curls: no direction, strong small-scale light and shade. */
                const float curl = fbm(ctx.noise, s.position * 210.0f, 3, 2.2f, 0.55f);
                const float clump = fbm(ctx.noise, s.position * 38.0f, 2, 2.0f, 0.5f);
                out->albedo = ctx.tone[REGION_HAIR] * (0.62f + 0.50f * curl) * (0.86f + 0.26f * clump);
                out->roughness = 0.70f;
                out->anisotropyHint = 0.0f;
                out->reliefGradient = Vec3((curl - 0.5f) * 5.0f, (clump - 0.5f) * 4.0f, 0.0f);
            } else if (s.region == REGION_HAIR && ctx.spec->hair_style == AF_HAIR_CURLY) {
                /* Loose curls: larger than the afro's, with deeper shade between the locks. */
                const float curl = fbm(ctx.noise, s.position * 120.0f, 3, 2.1f, 0.55f);
                const float lock = fbm(ctx.noise, s.position * 30.0f, 2, 2.0f, 0.5f);
                out->albedo = ctx.tone[REGION_HAIR] * (0.66f + 0.46f * curl) * (0.78f + 0.40f * lock)
                              * hairRootTipTint(*ctx.m, s.position.y);
                out->roughness = 0.62f;
                out->anisotropyHint = 0.2f;
                out->reliefGradient = Vec3((curl - 0.5f) * 4.0f, (lock - 0.5f) * 4.0f, 0.0f);
            } else if (s.region == REGION_HAIR && ctx.spec->hair_style == AF_HAIR_BOX_BRAIDS) {
                /*
                 * Braids: each rope is crossed by its plait every 13 mm, drawn as a light band
                 * and a dark one. Neighbouring ropes are half a step apart (the phase follows the
                 * position round the head in steps), so the bands do not line up into hoops.
                 * Above the ears the hair is parted flat to the scalp and is not banded.
                 */
                const float headH = ctx.m->y.crownY - ctx.m->y.chinY;
                const float round = std::atan2(s.position.x, s.position.z - ctx.m->head.centreZ);
                const float rope = std::floor(round * 9.0f);
                const float phase = (static_cast<int>(rope) & 1) ? 3.14159265f : 0.0f;
                const float band = 0.5f + 0.5f * std::sin(s.position.y * (6.28318530f / 0.013f) + phase);
                const float below = smoothstepf(0.0f, headH * 0.20f, ctx.m->y.crownY - headH * 0.25f - s.position.y);
                out->albedo = out->albedo * lerpf(1.0f, 0.62f + 0.62f * band, below);
                out->roughness = 0.66f;
                out->anisotropyHint = 0.3f;
            }
            /* Two-Tone Ombre Dip-Dye (`hm1`) & Harley Split Blue-Left / Dip-Right (`hm2`) on 3D scalp/pigtail hair! */
            if (s.region == REGION_HAIR && ctx.fx.hairDipMode > 0) {
                const float headH = ctx.m->y.crownY - ctx.m->y.chinY;
                const float yFade = smoothstepf(ctx.m->y.crownY - headH * 0.32f, ctx.m->y.crownY - headH * 0.85f,
                                                ctx.m->y.crownY - (ctx.m->y.crownY - s.position.y));
                /* Note: lower s.position.y or wider |x| on pigtails increases dip-dye blend! */
                const float dropT = smoothstepf(ctx.m->y.crownY - headH * 0.34f, ctx.m->y.chinY - headH * 0.12f,
                                                (ctx.m->y.crownY * 2.0f) - s.position.y - ctx.m->y.crownY);
                const float tailOut = smoothstepf(ctx.m->head.rx * 0.92f, ctx.m->head.rx * 1.48f, std::fabs(s.position.x));
                const float dipAmt = saturate(maxf(1.0f - smoothstepf(ctx.m->y.chinY - 0.04f, ctx.m->y.crownY - headH * 0.36f, s.position.y),
                                                   tailOut * 0.88f));
                (void)yFade; (void)dropT;
                const Vec3 dipTarget = (ctx.fx.hairDipMode == 2 && s.position.x < 0.0f)
                    ? Vec3(0.024f, 0.18f, 0.82f) /* Harley left electric-blue dip! */
                    : ctx.fx.hairDip;            /* Harley right hot-crimson-pink or custom ombre dip! */
                out->albedo = out->albedo.lerp(dipTarget * (0.76f + 0.44f * strand), dipAmt * 0.90f);
            }
            break;
        }
        default:                              evaluateSkin(ctx, s, out); break;
    }
}

} // namespace

/* ==============================================================================================
 * Bake
 * ============================================================================================== */
namespace {
struct RasterTarget {
    int w = 0, h = 0;
    std::vector<uint8_t> filled;
};
} // namespace

bool bakeTextures(const Mesh& mesh, const UVLayout& layout, const BodyMetrics& metrics,
                  const af_spec& spec, const BakeOptions& options, TextureSet* out) {
    if (!out || mesh.uvs.size() < mesh.vertexCount() * 2 || mesh.indices.size() < 3) return false;
    const int w = std::max(64, options.width);
    const int h = std::max(64, options.height);

    out->width = w;
    out->height = h;
    out->baseColor.assign(static_cast<size_t>(w) * h * 4, 0);
    out->normal.assign(static_cast<size_t>(w) * h * 4, 0);
    out->metallicRoughness.assign(static_cast<size_t>(w) * h * 4, 0);
    out->occlusion.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    out->subsurface.assign(static_cast<size_t>(w) * h * 4, 0);
    std::vector<uint8_t> filled(static_cast<size_t>(w) * h, 0);

    MaterialContext ctx;
    ctx.m = &metrics;
    ctx.spec = &spec;
    ctx.noise = Noise(static_cast<uint32_t>(spec.seed) * 2654435761u + 101u);
    ctx.undertone = Vec3(1.0f, 0.72f - 0.25f * spec.skin_melanin, 0.60f - 0.30f * spec.skin_melanin);
    /* The skin's own pigment model, times the skin material's tint. The tint used to be applied
       by the material's base colour factor; it is part of the baked colour now. */
    ctx.skinAlbedo = skinAlbedoFromMelanin(spec.skin_melanin, ctx.undertone) * materialForRegion(REGION_SKIN).baseColor;
    for (int r = 0; r < REGION_COUNT; ++r) ctx.tone[r] = materialForRegion(r).baseColor;
    ctx.field = options.field;
    ctx.outfit = spec.outfit;
    ctx.footwear = options.field ? options.field->footwearKind() : spec.footwear;
    {
        const auto given = [](const float* t) { return t[0] > 0.0f || t[1] > 0.0f || t[2] > 0.0f; };
        ctx.clothGiven = given(spec.cloth_tone);
        ctx.gearGiven = given(spec.gear_tone);
        if (given(spec.cloth_tone)) {
            const Vec3 c(spec.cloth_tone[0], spec.cloth_tone[1], spec.cloth_tone[2]);
            ctx.tone[REGION_CLOTH_UPPER] = c;
            /* The spec carries one garment colour. It dresses the upper garment; the lower one
               takes it only where the outfit is a single piece or a matching set. Jeans stay denim. */
            const int o = spec.outfit;
            if (o == AF_OUTFIT_DRESS || o == AF_OUTFIT_SUIT || o == AF_OUTFIT_SPACESUIT || o == AF_OUTFIT_ATHLETIC ||
                o == AF_OUTFIT_SWIMWEAR || o == AF_OUTFIT_CORSET || o == AF_OUTFIT_BIKER_GOTH ||
                o == AF_OUTFIT_HELLKNIGHT || o == AF_OUTFIT_CYBORG ||
                o == AF_OUTFIT_LACE_LINGERIE || o == AF_OUTFIT_FISHNET_GOTH ||
                o == AF_OUTFIT_HARLEY_JESTER || o == AF_OUTFIT_DEVIL_SUCCUBUS ||
                o == AF_OUTFIT_ROMAN_CENTURION || o == AF_OUTFIT_VIKING_FUR ||
                o == AF_OUTFIT_GOTHIC_DOLL || o == AF_OUTFIT_BUNNY_CLUB ||
                o == AF_OUTFIT_LATEX_NURSE || o == AF_OUTFIT_TRENCH_ARMOR ||
                o == AF_OUTFIT_SILK_GODDESS || o == AF_OUTFIT_BODY_HARNESS ||
                o == AF_OUTFIT_DARK_VALKYRIE) {
                ctx.tone[REGION_CLOTH_LOWER] = c;
            }
        }
        if (!ctx.clothGiven) {
            /*
             * No colour named: each outfit in its own curated studio palette.
             */
            Vec3& up = ctx.tone[REGION_CLOTH_UPPER];
            Vec3& lo = ctx.tone[REGION_CLOTH_LOWER];
            switch (spec.outfit) {
                case AF_OUTFIT_TSHIRT:        up = Vec3(0.026f, 0.028f, 0.035f); lo = Vec3(0.028f, 0.048f, 0.110f); break; /* obsidian tee, indigo jeans */
                case AF_OUTFIT_DRESS:         up = Vec3(0.320f, 0.020f, 0.048f); lo = up; break;                           /* crimson silk gown          */
                case AF_OUTFIT_SUIT:          up = Vec3(0.018f, 0.022f, 0.036f); lo = up; break;                           /* midnight navy suit         */
                case AF_OUTFIT_JEANS_JACKET:  up = Vec3(0.085f, 0.170f, 0.330f); lo = Vec3(0.028f, 0.048f, 0.105f); break; /* trucker denim, indigo      */
                case AF_OUTFIT_ARMOR_PLATE:   up = Vec3(0.030f, 0.030f, 0.034f); lo = up; break;                           /* arming gambeson            */
                case AF_OUTFIT_ARMOR_LEATHER: up = Vec3(0.140f, 0.150f, 0.082f); lo = Vec3(0.055f, 0.036f, 0.022f); break; /* ranger olive & umber       */
                case AF_OUTFIT_SPACESUIT:     up = Vec3(0.760f, 0.760f, 0.740f); lo = up; break;                           /* orbital composite white    */
                case AF_OUTFIT_ATHLETIC:      up = Vec3(0.032f, 0.030f, 0.048f); lo = up; break;                           /* sleek obsidian elastane    */
                case AF_OUTFIT_COAT:          up = Vec3(0.330f, 0.205f, 0.090f); lo = Vec3(0.026f, 0.026f, 0.030f); break; /* camel coat, charcoal pants */
                case AF_OUTFIT_SWIMWEAR:      up = Vec3(0.018f, 0.018f, 0.024f); lo = up; break;                           /* jet black swimwear         */
                case AF_OUTFIT_CORSET:        up = Vec3(0.018f, 0.014f, 0.022f); lo = Vec3(0.016f, 0.014f, 0.020f); break; /* gothic black satin & crimson brocade */
                case AF_OUTFIT_BIKER_GOTH:    up = Vec3(0.020f, 0.020f, 0.025f); lo = Vec3(0.018f, 0.018f, 0.023f); break; /* obsidian moto leather      */
                case AF_OUTFIT_HELLKNIGHT:    up = Vec3(0.110f, 0.016f, 0.022f); lo = Vec3(0.024f, 0.020f, 0.024f); break; /* dark blood-crimson gambeson */
                case AF_OUTFIT_CYBORG:        up = Vec3(0.028f, 0.032f, 0.044f); lo = up; break;                           /* carbon-weave synth suit    */
                case AF_OUTFIT_LACE_LINGERIE: up = Vec3(0.018f, 0.012f, 0.020f); lo = up; break;                           /* sheer Chantilly lace & crimson satin */
                case AF_OUTFIT_FISHNET_GOTH:  up = Vec3(0.016f, 0.016f, 0.022f); lo = up; break;                           /* patent leather & diamond fishnet */
                case AF_OUTFIT_HARLEY_JESTER: up = Vec3(0.015f, 0.015f, 0.020f); lo = up; break;                           /* crimson/black split harlequin leather */
                case AF_OUTFIT_DEVIL_SUCCUBUS:up = Vec3(0.380f, 0.014f, 0.028f); lo = Vec3(0.016f, 0.012f, 0.020f); break; /* blood-crimson & obsidian succubus */
                case AF_OUTFIT_ROMAN_CENTURION:up= Vec3(0.360f, 0.020f, 0.022f); lo = up; break;                           /* Imperial crimson tunica    */
                case AF_OUTFIT_VIKING_FUR:    up = Vec3(0.045f, 0.036f, 0.028f); lo = Vec3(0.034f, 0.028f, 0.022f); break; /* Nordic wolf-pelt & umber   */
                case AF_OUTFIT_GOTHIC_DOLL:   up = Vec3(0.036f, 0.016f, 0.048f); lo = Vec3(0.018f, 0.014f, 0.022f); break; /* Victorian dark-plum & lace */
                case AF_OUTFIT_BUNNY_CLUB:    up = Vec3(0.014f, 0.012f, 0.020f); lo = up; break;                           /* velvet club bunny bodysuit */
                case AF_OUTFIT_LATEX_NURSE:   up = Vec3(0.840f, 0.840f, 0.860f); lo = up; break;                           /* mirror-gloss white & red   */
                case AF_OUTFIT_TRENCH_ARMOR:  up = Vec3(0.072f, 0.080f, 0.056f); lo = Vec3(0.055f, 0.060f, 0.044f); break; /* ballistic olive field wool */
                case AF_OUTFIT_SILK_GODDESS:  up = Vec3(0.680f, 0.560f, 0.480f); lo = up; break;                           /* pearl-champagne silk pareo */
                case AF_OUTFIT_BODY_HARNESS:  up = Vec3(0.016f, 0.015f, 0.020f); lo = up; break;                           /* obsidian leather harness   */
                case AF_OUTFIT_DARK_VALKYRIE: up = Vec3(0.220f, 0.012f, 0.024f); lo = Vec3(0.015f, 0.013f, 0.019f); break; /* crimson velvet corset & obsidian plate */
                default: break;
            }
        } else if (spec.outfit == AF_OUTFIT_COAT) {
            ctx.tone[REGION_CLOTH_LOWER] = Vec3(0.026f, 0.026f, 0.030f);
        }
        if (given(spec.gear_tone)) {
            const Vec3 g(spec.gear_tone[0], spec.gear_tone[1], spec.gear_tone[2]);
            ctx.tone[REGION_GEAR] = g;
            ctx.tone[REGION_SHOE] = g;
        }
        if (given(spec.hair_tone)) {
            ctx.tone[REGION_HAIR] = Vec3(spec.hair_tone[0], spec.hair_tone[1], spec.hair_tone[2]);
        } else {
            /* "0 => derived from skin_melanin" (afcore.h): rich warm golden-chestnut to espresso-raven
               (calibrated R > G > B eumelanin/phaeomelanin ratio so hair never looks olive-khaki!). */
            const float t = saturate(0.28f + spec.skin_melanin * 1.25f);
            ctx.tone[REGION_HAIR] = Vec3(0.25f, 0.132f, 0.064f).lerp(Vec3(0.018f, 0.012f, 0.009f), t);
        }
        /* Keep brows & lashes naturally dark charcoal-espresso even when hair is brightly dyed. */
        ctx.tone[REGION_LASH] = Vec3(0.024f, 0.018f, 0.016f).lerp(ctx.tone[REGION_HAIR] * 0.38f, 0.25f);
        ctx.tone[REGION_HAIR_CARD] = ctx.tone[REGION_HAIR];
    }
    ctx.ageFactor = saturate((spec.age_years - 18.0f) / 60.0f);
    ctx.fx = parseCosmeticFx(spec.prompt);
    ctx.eyeRadius = metrics.eyeRadius;
    /* Chains and true eye centres from the same BodyField that constructed the geometry,
       refined to the exact post-dropToFloor vertex bounds of each analytic eyeball shell. */
    {
        const BodyField fieldForChains(metrics);
        ctx.chains[0] = fieldForChains.chain(1);
        ctx.chains[1] = fieldForChains.chain(-1);
        ctx.eyeCentre[0] = fieldForChains.eyeCentre(1);
        ctx.eyeCentre[1] = fieldForChains.eyeCentre(-1);
    }
    for (int which = 0; which < 2; ++which) {
        const int targetRegion = (which == 0) ? REGION_EYE_L : REGION_EYE_R;
        Vec3 mn(1e30f, 1e30f, 1e30f), mx(-1e30f, -1e30f, -1e30f);
        bool found = false;
        for (size_t vi = 0; vi < mesh.positions.size() && vi < mesh.regions.size(); ++vi) {
            if (mesh.regions[vi] != targetRegion) continue;
            mn = mn.minv(mesh.positions[vi]);
            mx = mx.maxv(mesh.positions[vi]);
            found = true;
        }
        if (found) {
            ctx.eyeCentre[which] = Vec3((mn.x + mx.x) * 0.5f,
                                        (mn.y + mx.y) * 0.5f,
                                        mx.z - metrics.eyeRadius);
        }
    }
    ctx.axis = buildMedialAxis(metrics, ctx.chains);

    /* Rasterise every triangle of every chart. Parallel over charts, then a serial dilation. */
    const int threads = options.threads > 0 ? options.threads : defaultThreadCount();
    const int chartCount = static_cast<int>(layout.charts.size());
    const size_t faceCount = mesh.triangleCount();

    parallelFor(chartCount, threads, [&](int c0, int c1) {
        for (int ci = c0; ci < c1; ++ci) {
            const UVChart& chart = layout.charts[static_cast<size_t>(ci)];
            if (chart.material == REGION_HAIR_CARD) {
                /* Bake the 4-variant multi-strand hair card sheet directly in UV space over the
                   chart's placed rectangle so every lock gets crisp per-fibre normal ridges,
                   root-to-tip melanin gradient, and feathered wispy tip alpha without overlap races. */
                const float gutterUV = static_cast<float>(std::max(2, layout.gutterTexels)) / static_cast<float>(w);
                const float innerU0 = chart.rectMin.x + gutterUV;
                const float innerV0 = chart.rectMin.y + gutterUV;
                const float innerU1 = maxf(innerU0 + 1e-4f, chart.rectMax.x - gutterUV);
                const float innerV1 = maxf(innerV0 + 1e-4f, chart.rectMax.y - gutterUV);
                const int x0 = maxi(0, static_cast<int>(std::floor(chart.rectMin.x * static_cast<float>(w))));
                const int x1 = mini(w - 1, static_cast<int>(std::ceil(chart.rectMax.x * static_cast<float>(w))));
                const int y0 = maxi(0, static_cast<int>(std::floor(chart.rectMin.y * static_cast<float>(h))));
                const int y1 = mini(h - 1, static_cast<int>(std::ceil(chart.rectMax.y * static_cast<float>(h))));
                const MaterialDef& hmat = materialForRegion(REGION_HAIR_CARD);

                for (int py = y0; py <= y1; ++py) {
                    const float sv = (static_cast<float>(py) + 0.5f) / static_cast<float>(h);
                    const float cardV = clampf((sv - innerV0) / (innerV1 - innerV0), 0.0f, 1.0f);
                    for (int px = x0; px <= x1; ++px) {
                        const float su = (static_cast<float>(px) + 0.5f) / static_cast<float>(w);
                        const float cardU = clampf((su - innerU0) / (innerU1 - innerU0), 0.0f, 1.0f);

                        /* 5 distinct strand-card strips across cardU in [0, 1]:
                           0..2 = lush scalp locks, 3 = wispy baby hairs, 4 = dark espresso brow/lash fibres. */
                        const float scaledU = cardU * 5.0f;
                        const int variant = mini(4, maxi(0, static_cast<int>(std::floor(scaledU))));
                        const float stripU = clampf(scaledU - static_cast<float>(variant), 0.0f, 1.0f);
                        const float vPhase = static_cast<float>(variant) * 1.73205f;

                        /* Gentle wavy strand flow along cardV (root 0 -> tip 1). */
                        const float wave = 0.022f * std::sin(cardV * 6.2831853f * (1.2f + 0.25f * static_cast<float>(variant)) + vPhase);
                        const float uFlow = clampf(stripU + wave, 0.0f, 1.0f);

                        /* Fine layered micro-strand fibres + clump bundles across stripU. */
                        const float strandFreq = 38.0f + 5.0f * static_cast<float>(variant);
                        const float clumpFreq = 9.0f + 1.5f * static_cast<float>(variant);
                        const float strandPhase = uFlow * strandFreq * 6.2831853f + vPhase * 2.1f;
                        const float clumpPhase = uFlow * clumpFreq * 6.2831853f + vPhase;
                        const float microStrand = 0.5f + 0.5f * std::sin(strandPhase);
                        const float clumpStrand = 0.5f + 0.5f * std::sin(clumpPhase);
                        const float fineDetail = 0.5f + 0.5f * std::sin(strandPhase * 2.13f + cardV * 4.2f);
                        const float fibreHeight = 0.55f * microStrand + 0.30f * clumpStrand + 0.15f * fineDetail;

                        /* Analytic dHeight/du for cylindrical strand normal ridges running along cardV. */
                        const float dhDu = (0.55f * std::cos(strandPhase) * 1.35f +
                                            0.30f * std::cos(clumpPhase) * 0.75f);
                        const float dhDv = 0.06f * std::cos(cardV * 12.0f + clumpPhase);
                        const Vec3 nts = options.bakeMicroRelief
                            ? Vec3(-dhDu * 0.55f, -dhDv, 1.0f).normalizedOr(Vec3(0, 0, 1))
                            : Vec3(0, 0, 1);

                        /* Root-to-tip melanin brightness + natural per-strand highlight/lowlight breakup.
                           Variant 4 uses ctx.tone[REGION_LASH] so brows & eyelashes stay dark mascara/espresso
                           even when scalp hair is platinum, silver, or neon! */
                        const float rootToTip = lerpf(0.70f, 1.12f, smoothstepf(0.05f, 0.88f, cardV));
                        const float strandTintVar = 0.5f + 0.5f * std::sin(uFlow * (17.0f + 3.0f * static_cast<float>(variant)) * 6.2831853f + vPhase * 3.7f);
                        const float strandValue = clampf(rootToTip * (0.72f + 0.42f * fibreHeight) * (0.90f + 0.22f * strandTintVar), 0.30f, 1.18f);
                        Vec3 hairTint = (variant == 4) ? ctx.tone[REGION_LASH] : ctx.tone[REGION_HAIR_CARD];
                        if (variant != 4 && ctx.fx.hairDipMode > 0) {
                            /* Ombre dip-dye (`hm1`) or Harley Split Blue-Left (variant 1) / Crimson-Right (variant 2) (`hm2`)! */
                            if (ctx.fx.hairDipMode == 1) {
                                const float dipBlend = smoothstepf(0.28f, 0.78f, cardV);
                                hairTint = hairTint.lerp(ctx.fx.hairDip, dipBlend * 0.92f);
                            } else if (ctx.fx.hairDipMode == 2 && (variant == 1 || variant == 2)) {
                                const float dipBlend = smoothstepf(0.04f, 0.36f, cardV);
                                const Vec3 splitCol = (variant == 1) ? Vec3(0.024f, 0.18f, 0.82f) : ctx.fx.hairDip;
                                hairTint = hairTint.lerp(splitCol, dipBlend * 0.95f);
                            }
                        }
                        const Vec3 albedoLinear(hairTint.x * strandValue * (1.0f + 0.04f * strandTintVar),
                                                hairTint.y * strandValue * (0.985f + 0.02f * strandTintVar),
                                                hairTint.z * strandValue * (0.955f - 0.02f * strandTintVar));

                        /* Feathered multi-strand alpha mask: variants 0..2 are lush layered clump
                           locks; variant 3 is a separated wispy baby-hair/flyaway strand sheet for
                           soft anterior hairlines and temple framing. */
                        const bool wispy = (variant == 3);
                        const float edgeDist = minf(stripU, 1.0f - stripU);
                        const float edgeMask = smoothstepf(wispy ? 0.05f : 0.02f, wispy ? 0.22f : 0.14f,
                                                           edgeDist + 0.06f * (fibreHeight - 0.5f));
                        const float strandTipEnd = lerpf(wispy ? 0.52f : 0.68f, 0.99f,
                                                         clampf(0.55f * clumpStrand + 0.45f * microStrand, 0.0f, 1.0f));
                        const float tipMask = 1.0f - smoothstepf(strandTipEnd - (wispy ? 0.22f : 0.14f), strandTipEnd, cardV);
                        const float rootSolid = wispy
                            ? (smoothstepf(0.0f, 0.12f, cardV) * (1.0f - smoothstepf(0.10f, 0.24f, cardV)) * 0.65f)
                            : (1.0f - smoothstepf(0.04f, 0.16f, cardV));
                        const float strandDensity = wispy
                            ? smoothstepf(0.42f, 0.74f, 0.68f * microStrand + 0.32f * clumpStrand)
                            : smoothstepf(0.14f, 0.42f, fibreHeight + 0.25f * (1.0f - cardV));
                        const float alpha = clampf(maxf(rootSolid * edgeMask, edgeMask * tipMask * strandDensity), 0.0f, 1.0f);

                        const float rough = clampf(hmat.roughness + 0.12f * (1.0f - fibreHeight) + 0.08f * cardV, 0.18f, 0.55f);
                        const float occ = clampf(lerpf(0.55f, 1.0f, smoothstepf(0.0f, 0.22f, cardV)) * (0.72f + 0.28f * fibreHeight), 0.25f, 1.0f);
                        const float thickness = clampf(lerpf(0.08f, 0.22f, cardV), 0.04f, 0.25f);

                        const size_t t = static_cast<size_t>(py) * w + px;
                        uint8_t* bc = &out->baseColor[t * 4];
                        uint8_t* nm = &out->normal[t * 4];
                        uint8_t* mr = &out->metallicRoughness[t * 4];
                        uint8_t* ss = &out->subsurface[t * 4];
                        const Vec3 srgb = linearToSrgb(vmin(vmax(albedoLinear, Vec3(0, 0, 0)), Vec3(1, 1, 1)));
                        bc[0] = static_cast<uint8_t>(saturate(srgb.x) * 255.0f + 0.5f);
                        bc[1] = static_cast<uint8_t>(saturate(srgb.y) * 255.0f + 0.5f);
                        bc[2] = static_cast<uint8_t>(saturate(srgb.z) * 255.0f + 0.5f);
                        bc[3] = static_cast<uint8_t>(saturate(alpha) * 255.0f + 0.5f);
                        nm[0] = static_cast<uint8_t>(saturate(nts.x * 0.5f + 0.5f) * 255.0f + 0.5f);
                        nm[1] = static_cast<uint8_t>(saturate(nts.y * 0.5f + 0.5f) * 255.0f + 0.5f);
                        nm[2] = static_cast<uint8_t>(saturate(nts.z * 0.5f + 0.5f) * 255.0f + 0.5f);
                        nm[3] = 255;
                        mr[0] = 255;
                        mr[1] = static_cast<uint8_t>(saturate(rough) * 255.0f + 0.5f);
                        mr[2] = 0;
                        mr[3] = 255;
                        out->occlusion[t] = static_cast<uint8_t>(saturate(occ) * 255.0f + 0.5f);
                        ss[0] = static_cast<uint8_t>(saturate(thickness * 4.0f) * 255.0f + 0.5f);
                        ss[1] = 0;
                        ss[2] = 0;
                        ss[3] = 255;
                        filled[t] = 1;
                    }
                }
                continue;
            }
            for (int32_t i = 0; i < chart.faceCount; ++i) {
                const int32_t face = layout.faces[static_cast<size_t>(chart.firstFace + i)];
                if (face < 0 || static_cast<size_t>(face) >= faceCount) continue;
                const uint32_t idx[3] = {mesh.indices[static_cast<size_t>(face) * 3],
                                         mesh.indices[static_cast<size_t>(face) * 3 + 1],
                                         mesh.indices[static_cast<size_t>(face) * 3 + 2]};
                Vec2 uv[3];
                Vec3 pos[3], nrm[3], tan[3], bit[3];
                float curv[3];
                int region[3];
                for (int k = 0; k < 3; ++k) {
                    uv[k] = Vec2(mesh.uvs[idx[k] * 2], mesh.uvs[idx[k] * 2 + 1]);
                    pos[k] = mesh.positions[idx[k]];
                    nrm[k] = idx[k] < mesh.normals.size() ? mesh.normals[idx[k]] : Vec3(0, 1, 0);
                    const Vec4 t = idx[k] < mesh.tangents.size() ? mesh.tangents[idx[k]] : Vec4(1, 0, 0, 1);
                    tan[k] = t.xyz();
                    bit[k] = nrm[k].cross(tan[k]) * t.w;
                    curv[k] = idx[k] < mesh.curvature.size() ? mesh.curvature[idx[k]] : 1.0f;
                    region[k] = idx[k] < mesh.regions.size() ? mesh.regions[idx[k]] : REGION_SKIN;
                }
                const float minU = minf(uv[0].x, minf(uv[1].x, uv[2].x));
                const float maxU = maxf(uv[0].x, maxf(uv[1].x, uv[2].x));
                const float minV = minf(uv[0].y, minf(uv[1].y, uv[2].y));
                const float maxV = maxf(uv[0].y, maxf(uv[1].y, uv[2].y));
                int x0 = maxi(0, static_cast<int>(std::floor(minU * static_cast<float>(w))));
                int x1 = mini(w - 1, static_cast<int>(std::ceil(maxU * static_cast<float>(w))));
                int y0 = maxi(0, static_cast<int>(std::floor(minV * static_cast<float>(h))));
                int y1 = mini(h - 1, static_cast<int>(std::ceil(maxV * static_cast<float>(h))));
                /* Degenerate UVs (zero area) happen on sliver triangles; skip them rather than
                   divide by zero - the dilation pass covers the texels they would have written. */
                const float d = (uv[1].x - uv[0].x) * (uv[2].y - uv[0].y) - (uv[2].x - uv[0].x) * (uv[1].y - uv[0].y);
                if (std::fabs(d) < 1e-12f) continue;
                const float invD = 1.0f / d;

                /* A triangle smaller than a texel may cover no texel centre at all. It still has to
                   own the texel its centroid falls in, or the renderer samples a neighbour's colour
                   there. `centroidOnly` makes the loop below visit exactly that texel. */
                bool anyCentre = false;
                for (int py = y0; py <= y1 && !anyCentre; ++py) {
                    for (int px = x0; px <= x1; ++px) {
                        const float su = (static_cast<float>(px) + 0.5f) / static_cast<float>(w);
                        const float sv = (static_cast<float>(py) + 0.5f) / static_cast<float>(h);
                        const float a0 = ((uv[1].x - su) * (uv[2].y - sv) - (uv[2].x - su) * (uv[1].y - sv)) * invD;
                        const float a1 = ((uv[2].x - su) * (uv[0].y - sv) - (uv[0].x - su) * (uv[2].y - sv)) * invD;
                        if (a0 >= -0.0015f && a1 >= -0.0015f && (1.0f - a0 - a1) >= -0.0015f) { anyCentre = true; break; }
                    }
                }
                const bool centroidOnly = !anyCentre;
                if (centroidOnly) {
                    const float cu = (uv[0].x + uv[1].x + uv[2].x) / 3.0f, cv = (uv[0].y + uv[1].y + uv[2].y) / 3.0f;
                    x0 = x1 = mini(w - 1, maxi(0, static_cast<int>(cu * static_cast<float>(w))));
                    y0 = y1 = mini(h - 1, maxi(0, static_cast<int>(cv * static_cast<float>(h))));
                }

                for (int py = y0; py <= y1; ++py) {
                    for (int px = x0; px <= x1; ++px) {
                        const float su = (static_cast<float>(px) + 0.5f) / static_cast<float>(w);
                        const float sv = (static_cast<float>(py) + 0.5f) / static_cast<float>(h);
                        float l0 = ((uv[1].x - su) * (uv[2].y - sv) - (uv[2].x - su) * (uv[1].y - sv)) * invD;
                        float l1 = ((uv[2].x - su) * (uv[0].y - sv) - (uv[0].x - su) * (uv[2].y - sv)) * invD;
                        float l2 = 1.0f - l0 - l1;
                        /* Half-texel tolerance keeps chart borders watertight. */
                        const float tol = -0.0015f;
                        if (centroidOnly) {
                            if (filled[static_cast<size_t>(py) * w + px]) continue;   /* a real sample is there already */
                            l0 = l1 = l2 = 1.0f / 3.0f;
                        } else if (l0 < tol || l1 < tol || l2 < tol) continue;

                        SurfaceSample s;
                        s.position = pos[0] * l0 + pos[1] * l1 + pos[2] * l2;
                        s.normal = (nrm[0] * l0 + nrm[1] * l1 + nrm[2] * l2).normalizedOr({0, 1, 0});
                        s.tangent = (tan[0] * l0 + tan[1] * l1 + tan[2] * l2).normalizedOr({1, 0, 0});
                        s.bitangent = (bit[0] * l0 + bit[1] * l1 + bit[2] * l2).normalizedOr({0, 0, 1});
                        s.curvature = l0 * curv[0] + l1 * curv[1] + l2 * curv[2];
                        /* Region: the nearest vertex's label - except on a triangle whose vertices
                           disagree. There the boundary between two materials crosses the triangle,
                           and following the vertex labels draws it as a saw-tooth one triangle
                           wide. Asking the field which shape this texel lies on puts the hem, the
                           hairline, the lip edge and the brow where they actually are. */
                        const bool mixedTri = options.field && (region[0] != region[1] || region[1] != region[2]);
                        s.region = (l0 > l1) ? ((l0 > l2) ? region[0] : region[2]) : ((l1 > l2) ? region[1] : region[2]);
                        s.thickness = ctx.axis.distance(s.position);

                        SurfaceOut so;
                        if (mixedTri && !centroidOnly) {
                            /* 4x rotated-grid sub-texel anti-aliasing strictly on boundary triangles
                               straddling garment hems, bikini straps, collars, boot tops, or lip edges:
                               eliminates binary 1-texel UV stair-stepping at near-zero bake cost! */
                            static const float kRgss[4][2] = {
                                {-0.375f, -0.125f}, { 0.125f, -0.375f},
                                {-0.125f,  0.375f}, { 0.375f,  0.125f}
                            };
                            Vec3 subPos[4];
                            int subReg[4];
                            bool allSame = true;
                            for (int q = 0; q < 4; ++q) {
                                const float qu = (static_cast<float>(px) + 0.5f + kRgss[q][0]) / static_cast<float>(w);
                                const float qv = (static_cast<float>(py) + 0.5f + kRgss[q][1]) / static_cast<float>(h);
                                const float ql0 = clampf(((uv[1].x - qu) * (uv[2].y - qv) - (uv[2].x - qu) * (uv[1].y - qv)) * invD, 0.0f, 1.0f);
                                const float ql1 = clampf(((uv[2].x - qu) * (uv[0].y - qv) - (uv[0].x - qu) * (uv[2].y - qv)) * invD, 0.0f, 1.0f);
                                const float ql2 = clampf(1.0f - ql0 - ql1, 0.0f, 1.0f);
                                subPos[q] = pos[0] * ql0 + pos[1] * ql1 + pos[2] * ql2;
                                subReg[q] = options.field->classifyRegion(subPos[q]);
                                if (q > 0 && subReg[q] != subReg[0]) allSame = false;
                            }
                            if (allSame) {
                                s.region = subReg[0];
                                evaluateSurface(ctx, s, &so);
                            } else {
                                so = SurfaceOut{};
                                so.albedo = Vec3(0, 0, 0);
                                so.roughness = 0.0f;
                                so.metallic = 0.0f;
                                so.occlusion = 0.0f;
                                so.thickness = 0.0f;
                                so.scatterRadius = 0.0f;
                                so.tint = 0.0f;
                                so.reliefGradient = Vec3(0, 0, 0);
                                for (int q = 0; q < 4; ++q) {
                                    SurfaceSample sqSample = s;
                                    sqSample.position = subPos[q];
                                    sqSample.region = subReg[q];
                                    SurfaceOut sqOut;
                                    evaluateSurface(ctx, sqSample, &sqOut);
                                    so.albedo = so.albedo + sqOut.albedo * 0.25f;
                                    so.roughness += sqOut.roughness * 0.25f;
                                    so.metallic += sqOut.metallic * 0.25f;
                                    so.occlusion += sqOut.occlusion * 0.25f;
                                    so.thickness += sqOut.thickness * 0.25f;
                                    so.scatterRadius += sqOut.scatterRadius * 0.25f;
                                    so.tint += sqOut.tint * 0.25f;
                                    so.reliefGradient = so.reliefGradient + sqOut.reliefGradient * 0.25f;
                                }
                            }
                        } else {
                            if (mixedTri) s.region = options.field->classifyRegion(s.position);
                            evaluateSurface(ctx, s, &so);
                        }

                        /* Tangent-space normal from the relief gradient: n = normalize(-dh/du, -dh/dv, 1). */
                        Vec3 nts(0, 0, 1);
                        if (options.bakeMicroRelief) {
                            nts = Vec3(-so.reliefGradient.x, -so.reliefGradient.y, 1.0f).normalizedOr({0, 0, 1});
                        }
                        const size_t t = (static_cast<size_t>(py) * w + px);
                        uint8_t* bc = &out->baseColor[t * 4];
                        uint8_t* nm = &out->normal[t * 4];
                        uint8_t* mr = &out->metallicRoughness[t * 4];
                        uint8_t* ss = &out->subsurface[t * 4];
                        /* Albedo is stored in sRGB (the renderer linearises on sample) while the
                           physical parameters stay linear - the same convention glTF uses. */
                        const Vec3 albedoClamped(vmin(vmax(so.albedo, Vec3(0, 0, 0)), Vec3(1, 1, 1)));
                        const Vec3 srgb = linearToSrgb(albedoClamped);
                        bc[0] = static_cast<uint8_t>(saturate(srgb.x) * 255.0f + 0.5f);
                        bc[1] = static_cast<uint8_t>(saturate(srgb.y) * 255.0f + 0.5f);
                        bc[2] = static_cast<uint8_t>(saturate(srgb.z) * 255.0f + 0.5f);
                        bc[3] = 255;
                        nm[0] = static_cast<uint8_t>(saturate(nts.x * 0.5f + 0.5f) * 255.0f + 0.5f);
                        nm[1] = static_cast<uint8_t>(saturate(nts.y * 0.5f + 0.5f) * 255.0f + 0.5f);
                        nm[2] = static_cast<uint8_t>(saturate(nts.z * 0.5f + 0.5f) * 255.0f + 0.5f);
                        nm[3] = 255;
                        mr[0] = 255;
                        mr[1] = static_cast<uint8_t>(saturate(so.roughness) * 255.0f + 0.5f);
                        mr[2] = static_cast<uint8_t>(saturate(so.metallic) * 255.0f + 0.5f);
                        mr[3] = 255;
                        out->occlusion[t] = static_cast<uint8_t>(saturate(so.occlusion) * 255.0f + 0.5f);
                        ss[0] = static_cast<uint8_t>(saturate(so.thickness * 4.0f) * 255.0f + 0.5f);
                        ss[1] = static_cast<uint8_t>(saturate(so.scatterRadius * 4.0f) * 255.0f + 0.5f);
                        ss[2] = static_cast<uint8_t>(saturate(so.tint) * 255.0f + 0.5f);
                        ss[3] = 255;
                        filled[t] = 1;
                    }
                }
            }
        }
    });

    /* Dilation: grow every filled texel outwards so mip-mapping and bilinear filtering at chart
       borders never sample un-baked (magenta) texels. */
    for (int pass = 0; pass < options.dilationPasses; ++pass) {
        std::vector<uint8_t> next = filled;
        const size_t span = static_cast<size_t>(w) * h;
        for (int py = 0; py < h; ++py) {
            for (int px = 0; px < w; ++px) {
                const size_t t = static_cast<size_t>(py) * w + px;
                if (filled[t]) continue;
                /* 8-neighbour majority */
                int sum[4] = {0, 0, 0, 0};
                int occ[4] = {0, 0, 0, 0};
                int count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        const int nx = px + dx, ny = py + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        const size_t nt = static_cast<size_t>(ny) * w + nx;
                        if (!filled[nt]) continue;
                        ++count;
                        for (int ch2 = 0; ch2 < 4; ++ch2) { sum[ch2] += out->baseColor[nt * 4 + ch2]; }
                        for (int ch2 = 0; ch2 < 4; ++ch2) { occ[ch2] += out->occlusion[nt]; }
                    }
                }
                if (count == 0) continue;
                for (int ch2 = 0; ch2 < 4; ++ch2) out->baseColor[t * 4 + ch2] = static_cast<uint8_t>(sum[ch2] / count);
                out->occlusion[t] = static_cast<uint8_t>(occ[0] / count);
                /* Neighbour-average for the remaining maps as well. */
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = px + dx, ny = py + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        const size_t nt = static_cast<size_t>(ny) * w + nx;
                        if (!filled[nt]) continue;
                        for (int ch2 = 0; ch2 < 4; ++ch2) {
                            out->normal[t * 4 + ch2] = out->normal[nt * 4 + ch2];
                            out->metallicRoughness[t * 4 + ch2] = out->metallicRoughness[nt * 4 + ch2];
                            out->subsurface[t * 4 + ch2] = out->subsurface[nt * 4 + ch2];
                        }
                        dy = 2; break;
                    }
                }
                next[t] = 1;
            }
        }
        filled.swap(next);
        /* Stop early once the gutter is filled. */
        bool anyEmptyInsideCharts = false;
        (void)anyEmptyInsideCharts;
        (void)span;
    }

    /*
     * Fill every remaining texel from the nearest baked one (breadth-first from all baked texels).
     *
     * Texels outside the charts used to be left at a neutral grey. A triangle too small to cover a
     * texel centre bakes nothing of its own, and bilinear filtering and mip-mapping read beyond a
     * chart's edge, so that grey was sampled: it is the light specks scattered over dark cloth.
     * With the whole atlas flooded from its nearest content, a stray sample returns the colour next
     * to it instead.
     */
    {
        std::vector<uint32_t> queue;
        queue.reserve(filled.size());
        for (size_t i = 0; i < filled.size(); ++i) if (filled[i]) queue.push_back(static_cast<uint32_t>(i));
        const int dx4[4] = {1, -1, 0, 0}, dy4[4] = {0, 0, 1, -1};
        for (size_t head = 0; head < queue.size(); ++head) {
            const uint32_t t = queue[head];
            const int px = static_cast<int>(t % static_cast<uint32_t>(w)), py = static_cast<int>(t / static_cast<uint32_t>(w));
            for (int k = 0; k < 4; ++k) {
                const int nx = px + dx4[k], ny = py + dy4[k];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                const size_t nt = static_cast<size_t>(ny) * w + nx;
                if (filled[nt]) continue;
                filled[nt] = 1;
                for (int c = 0; c < 4; ++c) {
                    out->baseColor[nt * 4 + c] = out->baseColor[static_cast<size_t>(t) * 4 + c];
                    out->normal[nt * 4 + c] = out->normal[static_cast<size_t>(t) * 4 + c];
                    out->metallicRoughness[nt * 4 + c] = out->metallicRoughness[static_cast<size_t>(t) * 4 + c];
                    out->subsurface[nt * 4 + c] = out->subsurface[static_cast<size_t>(t) * 4 + c];
                }
                out->occlusion[nt] = out->occlusion[t];
                queue.push_back(static_cast<uint32_t>(nt));
            }
        }
    }

    /* Only an atlas with no baked texel at all reaches this: keep it neutral rather than marked. */
    for (size_t i = 0; i < filled.size(); ++i) {
        if (filled[i]) continue;
        out->baseColor[i * 4 + 0] = 128; out->baseColor[i * 4 + 1] = 128;
        out->baseColor[i * 4 + 2] = 128; out->baseColor[i * 4 + 3] = 255;
        out->normal[i * 4 + 0] = 128; out->normal[i * 4 + 1] = 128;
        out->normal[i * 4 + 2] = 255; out->normal[i * 4 + 3] = 255;
        out->metallicRoughness[i * 4 + 0] = 255;
        out->metallicRoughness[i * 4 + 1] = 128;
        out->metallicRoughness[i * 4 + 2] = 0;
        out->metallicRoughness[i * 4 + 3] = 255;
        out->occlusion[i] = 255;
        out->subsurface[i * 4 + 0] = 0; out->subsurface[i * 4 + 1] = 0;
        out->subsurface[i * 4 + 2] = 0; out->subsurface[i * 4 + 3] = 255;
    }
    return true;
}

} // namespace af

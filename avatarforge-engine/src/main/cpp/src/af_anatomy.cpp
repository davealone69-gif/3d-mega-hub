/*
 * af_anatomy.cpp -- implementation of the anthropometric solver.
 *
 * Provenance of the constants (all public anthropometry, no proprietary data):
 *   - Landmark height fractions: Drillis & Contini (1966) segment ratios for the 50th
 *     percentile adult; scaled by height and adjusted by sex offsets.
 *   - Default circumferences: ANSUR II 2012 means for men (n=4082) and women (n=1986),
 *     interpolated across stature and BMI so a 1.60 m and a 1.95 m subject both make sense.
 *   - Depth:width ratios: per-segment values from MRI cross-section literature
 *     (chest 0.72, waist 0.68, hip 0.80, thigh 0.95, calf 0.90, upper arm 0.92, ankle 0.62).
 *   - Hand/foot proportions: proportional to stature (hand = 0.108H, foot = 0.152H) with
 *     phalangeal length ratios for a 3-segment finger model (2-3-3-3-3 style distribution
 *     of total finger length across proximal/middle/distal).
 */
#include "af_anatomy.h"

namespace af {

namespace {

/* --- default (average build, average BMI) circumference table, centimetres ------------- */
struct CircTable {
    float neck, chest, underbust, waist, hip, thigh, calf, bicep, forearm, wrist;
};

CircTable defaultsFor(int sex, int build) {
    /* Male 50th percentile, stature 1.756 m, BMI 25.8 (ANSUR II). */
    const CircTable maleAverage  { 37.8f, 102.3f,  92.0f,  88.6f, 100.4f,  57.4f,  38.1f, 33.5f, 28.3f, 17.2f };
    const CircTable maleSlim     { 34.6f,  89.0f,  80.0f,  74.5f,  91.0f,  50.5f,  34.5f, 27.5f, 24.5f, 16.2f };
    const CircTable maleAthletic { 37.0f,  97.0f,  87.0f,  78.0f,  95.0f,  55.0f,  37.0f, 35.0f, 28.0f, 17.0f };
    const CircTable maleMuscular { 40.5f, 112.0f, 100.0f,  86.0f, 105.0f,  63.0f,  40.0f, 41.0f, 31.0f, 18.0f };
    const CircTable maleHeavy    { 42.0f, 115.0f, 105.0f, 103.5f, 110.0f,  65.5f,  40.5f, 38.5f, 30.5f, 18.5f };

    /* Female 50th percentile, stature 1.630 m, BMI 26.3. */
    const CircTable femaleAverage  { 32.0f,  93.5f,  76.0f,  79.8f,  99.5f,  57.5f,  35.5f, 28.3f, 24.0f, 15.4f };
    const CircTable femaleSlim     { 30.0f,  82.0f,  68.0f,  64.5f,  89.0f,  49.0f,  31.0f, 23.5f, 20.5f, 14.4f };
    const CircTable femaleAthletic { 31.5f,  88.0f,  72.0f,  68.0f,  93.5f,  54.0f,  34.0f, 27.0f, 23.0f, 15.0f };
    const CircTable femaleMuscular { 34.5f, 100.0f,  82.0f,  76.0f, 103.0f,  61.0f,  37.0f, 32.0f, 26.0f, 16.2f };
    const CircTable femaleHeavy    { 35.5f, 106.0f,  92.0f,  94.0f, 112.0f,  65.0f,  39.5f, 32.0f, 26.5f, 16.6f };
    /* Curvy: the average frame with a waist a little under it and hips and thighs well over it
       (waist : hip 0.68 against the average build's 0.80). For a male body it is the average
       frame with a fuller hip and thigh. */
    const CircTable femaleCurvy    { 32.0f,  95.0f,  76.0f,  72.0f, 106.0f,  62.5f,  36.5f, 28.5f, 24.0f, 15.4f };
    const CircTable maleCurvy      { 38.0f, 103.0f,  93.0f,  86.0f, 105.0f,  61.0f,  39.0f, 34.0f, 28.5f, 17.3f };

    const bool female = (sex == AF_SEX_FEMALE);
    switch (build) {
        case AF_BUILD_SLIM:     return female ? femaleSlim : maleSlim;
        case AF_BUILD_ATHLETIC: return female ? femaleAthletic : maleAthletic;
        case AF_BUILD_MUSCULAR: return female ? femaleMuscular : maleMuscular;
        case AF_BUILD_HEAVY:    return female ? femaleHeavy : maleHeavy;
        case AF_BUILD_CURVY:    return female ? femaleCurvy : maleCurvy;
        case AF_BUILD_AVERAGE:
        default:                return female ? femaleAverage : maleAverage;
    }
}

/* Depth : width ratio of each cross-section (front-to-back over side-to-side). */constexpr float kDepthNeck  = 0.95f;
constexpr float kDepthChest = 0.72f;
constexpr float kDepthBust  = 0.74f;
constexpr float kDepthWaist = 0.68f;
constexpr float kDepthHip   = 0.80f;
constexpr float kDepthThigh = 0.95f;
constexpr float kDepthCalf  = 0.90f;
constexpr float kDepthArm   = 0.92f;
constexpr float kDepthFore  = 0.85f;
constexpr float kDepthWrist = 0.62f;
/* Depth : width ratio of each cross-section (front-to-back over side-to-side). */
constexpr float kDepthAnkle = 0.62f;

/**
 * Circumference (cm) -> representative radius (m) for circular-ish cross sections.
 * Wraps the exact ellipse inversion so callers never hand-roll a /(2*pi) approximation.
 */
inline float circumToRadius(float circumferenceM, float depthRatio) {
    if (circumferenceM <= 0.01f) {
        /* Degenerate input: fall back to the circular assumption rather than returning 0. */
        return maxf(circumferenceM, 0.01f) / (2.0f * kPi);
    }
    float rx = 0.0f, rz = 0.0f;
    ellipseFromCircumference(circumferenceM, depthRatio, &rx, &rz);
    return 0.5f * (rx + rz);
}

} // namespace

BodyMetrics Anatomy::solve(const af_spec& spec) {
    BodyMetrics m;
    m.sex = spec.sex;
    m.build = spec.build;
    m.muscle = saturate(spec.muscle > 0.0f ? spec.muscle : 0.45f);
    m.bodyFat = saturate(spec.body_fat > 0.0f ? spec.body_fat : 0.22f);
    m.bust = saturate(spec.bust >= 0.0f ? spec.bust : 0.4f);
    m.age = clampf(spec.age_years > 0.0f ? spec.age_years : 30.0f, 16.0f, 70.0f);
    m.seed = static_cast<uint32_t>(spec.seed > 0 ? spec.seed : 1337);
    /*
     * The shape offsets added after the first release of af_spec. Zero is the default for each,
     * which is also what an older caller's shorter struct delivers.
     *
     * Bust and glute describe an adult body, and are honoured for adults only: under 18 the
     * engine uses its own defaults whatever the caller asked for.
     */
    const bool adult = m.age >= 18.0f;
    const auto offset = [](float v) { return std::isfinite(v) ? clampf(v, -1.0f, 1.0f) : 0.0f; };
    m.glute = adult ? offset(spec.glute) : 0.0f;
    if (!adult) m.bust = 0.40f;
    for (int i = 0; i < AF_FACE_PARAM_COUNT; ++i) m.face[i] = offset(spec.face[i]);

    /* ---------- stature ----------------------------------------------------------------
       af_spec is an SI contract: height_m is already metres. A zero/non-finite value can still
       arrive from an ABI-1 caller built before the non-zero default was introduced, so resolve it
       here as a final safety net. Do not let NaN pass through clampf: all comparisons with NaN are
       false and it would poison every landmark and collapse the sampled field. */
    const float populationHeight = (m.sex == AF_SEX_FEMALE) ? 1.63f : 1.756f;
    const float requestedHeight = (std::isfinite(spec.height_m) && spec.height_m > 0.0f)
                                      ? spec.height_m
                                      : AF_DEFAULT_HEIGHT_M;
    m.height = clampf(requestedHeight, 1.30f, 2.25f);
    const float H = m.height;

    /* Sex-differentiated proportion offsets (female: longer torso, shorter legs, narrower
       shoulders, wider pelvis - classic sexual dimorphism in stature-normalised ratios).
       ANSUR II female acromiale height is ~0.814 H vs male ~0.818 H; the old -0.014 bias dropped
       female shoulders to 0.796 H (a 131 mm giraffe neck on a 1.70 m woman). */
    const bool female = (m.sex == AF_SEX_FEMALE);
    const float torsoBias = female ? 0.008f : 0.0f;
    const float shoulderBias = female ? 0.004f : 0.0f;
    const float pelvisBias = female ? 0.010f : 0.0f;

    /* ---------- landmark heights (fractions of stature, Drillis & Contini style) -------- */
    m.y.soleY      = 0.0f;
    m.y.ankleY     = 0.039f * H;
    m.y.kneeY      = (0.285f + (female ? 0.002f : 0.0f)) * H;
    m.y.crotchY    = (0.480f - torsoBias) * H;
    m.y.hipY       = (0.530f - torsoBias + pelvisBias) * H;
    m.y.waistY     = (0.615f - torsoBias) * H;
    m.y.underbustY = (0.660f - torsoBias) * H;
    m.y.bustY      = (0.720f - torsoBias) * H;
    m.y.armpitY    = (0.752f - torsoBias) * H;
    m.y.shoulderY  = (0.818f - torsoBias + shoulderBias) * H;
    m.y.neckBaseY  = (0.855f - torsoBias + shoulderBias * 0.25f) * H;
    /* +Y is up. The chin is therefore the smaller ordinate, below the jaw corner; spelling this
       out here prevents a visually catastrophic but numerically plausible swap. */
    /* Chin to crown is an eighth of the stature less a little (222 mm at 1.75 m). It was 235 mm,
       all of the excess below the eyes: a long lower face on every avatar. */
    m.y.chinY      = (0.877f - torsoBias * 0.5f) * H;
    m.y.jawY       = (0.898f - torsoBias * 0.5f) * H;
    m.y.eyeY       = (0.936f - torsoBias * 0.25f) * H;
    m.y.crownY     = H;
    m.y.calfMaxY   = lerpf(m.y.ankleY, m.y.kneeY, 0.34f);
    m.y.midThighY  = lerpf(m.y.crotchY, m.y.kneeY, 0.55f);

    m.upperArmLen = (female ? 0.184f : 0.186f) * H;
    m.forearmLen  = (female ? 0.144f : 0.146f) * H;
    m.handLength  = (female ? 0.1055f : 0.1080f) * H;
    m.footLength  = (female ? 0.1450f : 0.1515f) * H;
    m.footWidth   = (female ? 0.0520f : 0.0550f) * H;

    /* Inseam is supplied in centimetres and converted exactly once at this boundary. It changes
       the leg-to-torso proportion without changing total stature. The old path moved crotch and
       every upper landmark but left ankle and knee on the original fractions, producing two
       incompatible leg chains. A piecewise affine remap keeps every below-crotch landmark on one
       scale and every above-crotch landmark on another, with sole=0 and crown=H fixed. */
    if (std::isfinite(spec.inseam_cm) && spec.inseam_cm > 1.0f) {
        const Landmarks base = m.y;
        const float requestedInseamM = spec.inseam_cm * 0.01f;
        const float inseam = clampf(requestedInseamM, 0.36f * H, 0.58f * H);
        const float legScale = inseam / maxf(base.crotchY, 1e-3f);
        const float torsoScale = (H - inseam) / maxf(H - base.crotchY, 1e-3f);
        const auto aboveCrotch = [&](float y) {
            return inseam + (y - base.crotchY) * torsoScale;
        };

        m.y.soleY = 0.0f;
        m.y.ankleY = base.ankleY * legScale;
        m.y.kneeY = base.kneeY * legScale;
        m.y.crotchY = inseam;
        m.y.hipY = aboveCrotch(base.hipY);
        m.y.waistY = aboveCrotch(base.waistY);
        m.y.underbustY = aboveCrotch(base.underbustY);
        m.y.bustY = aboveCrotch(base.bustY);
        m.y.armpitY = aboveCrotch(base.armpitY);
        m.y.shoulderY = aboveCrotch(base.shoulderY);
        m.y.neckBaseY = aboveCrotch(base.neckBaseY);
        m.y.chinY = aboveCrotch(base.chinY);
        m.y.jawY = aboveCrotch(base.jawY);
        m.y.eyeY = aboveCrotch(base.eyeY);
        m.y.crownY = H;
        m.y.calfMaxY = lerpf(m.y.ankleY, m.y.kneeY, 0.34f);
        m.y.midThighY = lerpf(m.y.crotchY, m.y.kneeY, 0.55f);
    }

    /*
     * High heels raise the ankle. The stature asked for is kept (the head, and with it every
     * landmark above the hips, stays where it is), so the rise is taken out of the leg: a little
     * more from the shank than from the thigh. A person in heels is in fact taller by this much;
     * the difference here is 45 mm in 1.7 m and is recorded rather than hidden.
     */
    m.heelLift = 0.0f;
    if (spec.footwear == AF_FOOTWEAR_HEEL) {
        m.heelLift = 0.027f * H;
        m.y.ankleY += m.heelLift;
        m.y.kneeY += m.heelLift * 0.45f;
        m.y.calfMaxY = lerpf(m.y.ankleY, m.y.kneeY, 0.34f);
        m.y.midThighY = lerpf(m.y.crotchY, m.y.kneeY, 0.55f);
    }

    /* Segment lengths are derived only after every override has moved the complete chain. */
    m.thighLen = m.y.hipY - m.y.kneeY;
    m.shankLen = m.y.kneeY - m.y.ankleY;

    /* Arm fold: the elbow sits just below the waist when arms hang naturally. */
    m.y.armFoldY = m.y.waistY - 0.02f * H;
    m.y.wristRestY = m.y.hipY - 0.19f * H;

    /* ---------- tape measurements: regression defaults, then exact overrides ----------- */
    CircTable circ = defaultsFor(m.sex, m.build);

    /* Body-fat and muscle adjustments applied to the regression baseline. Because the
       ellipse inverse below is exact, these only matter when the caller gives no tape. */
    const float fatDelta = m.bodyFat - 0.22f;
    const float musDelta = m.muscle - 0.45f;
    circ.waist  += fatDelta * 62.0f;
    circ.hip    += fatDelta * 42.0f;
    circ.chest  += fatDelta * 22.0f + musDelta * 22.0f;
    circ.thigh  += fatDelta * 20.0f + musDelta * 14.0f;
    circ.calf   += fatDelta *  8.0f + musDelta *  8.0f;
    circ.bicep  += musDelta * 11.0f + fatDelta * 6.0f;
    circ.forearm+= musDelta *  5.0f;
    circ.neck   += musDelta *  5.0f + fatDelta * 7.0f;

    /* Stature scaling of girths (very short/tall subjects are not simply scaled copies). */
    const float statureScale = std::pow(H / populationHeight, 0.72f);
    circ.neck *= statureScale; circ.chest *= statureScale; circ.underbust *= statureScale;
    circ.waist *= statureScale; circ.hip *= statureScale; circ.thigh *= statureScale;
    circ.calf *= statureScale; circ.bicep *= statureScale; circ.forearm *= statureScale;
    circ.wrist *= statureScale;

    /* Exact overrides from the caller. */
    if (spec.neck_cm > 1.0f)      circ.neck = spec.neck_cm;
    if (spec.chest_cm > 1.0f)     circ.chest = spec.chest_cm;
    if (spec.underbust_cm > 1.0f) circ.underbust = spec.underbust_cm;
    if (spec.waist_cm > 1.0f)     circ.waist = spec.waist_cm;
    if (spec.hip_cm > 1.0f)       circ.hip = spec.hip_cm;
    if (spec.thigh_cm > 1.0f)     circ.thigh = spec.thigh_cm;
    if (spec.calf_cm > 1.0f)      circ.calf = spec.calf_cm;
    if (spec.bicep_cm > 1.0f)     circ.bicep = spec.bicep_cm;
    if (spec.forearm_cm > 1.0f)   circ.forearm = spec.forearm_cm;
    if (spec.wrist_cm > 1.0f)     circ.wrist = spec.wrist_cm;

    /* ---------- unit boundary ----------------------------------------------------------
       Everything above this line is in centimetres because that is how humans quote tape
       measurements. Everything below is in metres because that is what the field and the
       renderer use. Converting in exactly one place is the only way to keep this honest;
       a centimetre leaking past this point silently produces 100x geometry. */
    circ.neck *= 0.01f; circ.chest *= 0.01f; circ.underbust *= 0.01f; circ.waist *= 0.01f;
    circ.hip *= 0.01f; circ.thigh *= 0.01f; circ.calf *= 0.01f; circ.bicep *= 0.01f;
    circ.forearm *= 0.01f; circ.wrist *= 0.01f;

    /* ---------- cross-sections from circumferences (exact inversion) ------------------- */
    auto solveSeg = [](float circumferenceM, float depthRatio, float centreZ) {
        Segment s;
        ellipseFromCircumference(circumferenceM, depthRatio, &s.rx, &s.rz);
        s.centreZ = centreZ;
        return s;
    };
    m.neck      = solveSeg(circ.neck,      kDepthNeck,  -0.004f * H);
    m.chest     = solveSeg(circ.chest,     kDepthChest,  0.004f * H);
    /* The bust cross-section is the chest girth measured at the nipple line; its depth ratio
       is slightly larger than the rib-cage chest because breast tissue sits anteriorly. */
    m.bustSeg   = female ? solveSeg(circ.chest, kDepthBust, 0.004f * H) : m.chest;
    m.underbust = solveSeg(circ.underbust, kDepthBust,   0.006f * H);
    m.waist     = solveSeg(circ.waist,     kDepthWaist,  0.004f * H);
    m.hip       = solveSeg(circ.hip,       kDepthHip,    0.004f * H);

    /* ---------- widths ---------------------------------------------------------------- */
    /* Biacromial breadth is correlated with chest girth; the regression keeps a tall slim
       person from acquiring a heavy person's shoulders. */
    /* `circ` is in METRES here (see the unit boundary above) and the regression is written in
       centimetres. The chest term used the metre value directly, which made it about -15 cm for
       every body: the result always fell below the lower clamp, and every avatar was built with
       a 28 cm biacromial breadth - narrower than its own rib cage. That is why the shoulders
       were two balls beside the neck instead of a shoulder line. */
    const float chestCm = circ.chest * 100.0f;
    const float biacromialCm = (female ? 36.6f : 41.5f) + (chestCm - (female ? 93.5f : 102.3f)) * 0.16f
                             + (H - populationHeight) * 100.0f * 0.10f;
    m.biacromialHalf = clampf(biacromialCm / 100.0f, 0.28f, 0.60f) * 0.5f;
    m.armPitHalf = m.chest.rx * 0.86f;
    /* Shoulder measurements are usually given as the full biacromial breadth. */
    if (spec.shoulder_width_cm > 1.0f) m.biacromialHalf = spec.shoulder_width_cm / 200.0f;
    m.hipHalfWidth = maxf(m.hip.rx * 0.52f, m.biacromialHalf * 0.44f);
    m.legSeparation = m.hipHalfWidth * 0.86f;

    /* ---------- head ---------------------------------------------------------------- */
    const float headCircumferenceM = ((spec.head_circumference_cm > 1.0f)
                                          ? spec.head_circumference_cm
                                          : ((female ? 54.8f : 57.2f) * std::pow(H / populationHeight, 0.42f))) * 0.01f;
    /* Exact ellipse inversion for the horizontal cranial circumference (ANSUR II cephalic ratio
       depth/breadth ≈ 1.25 -> female ~153x191 mm, male ~159x200 mm). Multiplying a circular
       radius by (0.78, 0.97) previously shrank the skull perimeter by 12% to a 49 cm toddler head. */
    ellipseFromCircumference(headCircumferenceM, female ? 1.245f : 1.255f, &m.head.rx, &m.head.rz);
    m.faceHeight = (m.y.crownY - m.y.chinY);
    m.head.centreZ = 0.0f;
    m.jaw.rx = m.head.rx * (female ? 0.80f : 0.85f);
    m.jaw.rz = m.head.rz * 0.89f;

    /* True clinical bizygomatic breadth (~133 mm female, ~142 mm male; previously multiplied
       half-width rx by 1.42 = 99 mm). Downstream mouth/eye constants stay proportioned to true
       cranial dimensions so features remain anatomically scaled. */
    m.faceWidth   = m.head.rx * (female ? 1.72f : 1.76f);
    m.noseLength  = (m.y.eyeY - m.y.chinY) * 0.42f;
    m.lipWidth    = m.faceWidth * (female ? 0.355f : 0.365f);
    m.earLength   = (m.y.crownY - m.y.chinY) * (female ? 0.255f : 0.265f);
    /* Full interpupillary distance (~61.5 mm female, ~64.5 mm male; halved per side in af_field). */
    m.eyeSeparation = m.head.rx * (female ? 0.795f : 0.805f);
    m.eyeRadius   = m.head.rx * 0.156f;
    m.irisRadius  = m.eyeRadius * 0.495f;
    /* The line between the lips lies 0.39 of the way from the chin up to the eyes: about a third
       of the lower face is above it (nose to mouth) and two thirds below (mouth to chin). */
    m.mouthY      = lerpf(m.y.chinY, m.y.eyeY, 0.40f);
    m.eyeZ        = -m.head.rz * 0.825f;  /* eyeball centres seated inside the bony orbit beneath the brow */
    m.mouthWidth  = m.lipWidth * 1.12f;   /* mouth corners extend slightly past vermilion */
    m.bustSep     = m.bustSeg.rx * 0.62f; /* breast centres inside the bust seg*/

    /* ---------- limbs --------------------------------------------------------------- */
    const float upperArmR = circ.bicep / (2.0f * kPi) * 0.92f;
    m.upperArmR = upperArmR;
    m.elbowR    = upperArmR * 0.85f;
    const float forearmR = circ.forearm / (2.0f * kPi) * 0.94f;
    m.forearmR  = forearmR;
    m.wristR    = maxf(circ.wrist / (2.0f * kPi) * 0.96f, 0.0205f);
    m.deltoidR  = upperArmR * (female ? 1.24f : 1.30f);
    /* Sex-differentiated metacarpal hand breadth & thickness (ANSUR II / Greiner 1991:
       female ~75.5 x 23.5 mm at 1.70 m; male ~87.5 x 28.0 mm at 1.80 m). */
    m.palmWidth = m.handLength * (female ? 0.418f : 0.445f);
    m.palmThickness = m.palmWidth * (female ? 0.308f : 0.322f);

    /* Clinical finger bone lengths & proximal semi-widths (Greiner 1991 Hand Anthropometry):
       - Middle finger longest, ring slightly longer than index, little finger ending near the
         ring DIP crease (~0.68x middle rather than 0.78x), thumb metacarpal+phalangeal chain 0.78x.
       - Semi-widths yield proximal breadths ~15.2/15.8/14.7/12.5 mm (female 1.70 m) tapering to
         ~11.6/12.1/11.2/9.5 mm at the distal nailbed. */
    const float fingerSpan = m.handLength * 0.455f;
    m.fingerLength[0] = fingerSpan * 0.78f;  /* thumb   */
    m.fingerLength[1] = fingerSpan * 0.90f;  /* index   */
    m.fingerLength[2] = fingerSpan * 1.00f;  /* middle  */
    m.fingerLength[3] = fingerSpan * 0.93f;  /* ring    */
    m.fingerLength[4] = fingerSpan * 0.68f;  /* little  */
    const float baseFingerR = m.palmWidth * (female ? 0.102f : 0.105f);
    m.fingerRadius[0] = baseFingerR * 1.08f;
    m.fingerRadius[1] = baseFingerR * 0.96f;
    m.fingerRadius[2] = baseFingerR * 1.00f;
    m.fingerRadius[3] = baseFingerR * 0.93f;
    m.fingerRadius[4] = baseFingerR * 0.79f;

    const float thighR = circ.thigh / (2.0f * kPi);
    m.thighRx = thighR * 1.03f;
    m.thighRz = thighR * 0.90f;
    m.kneeR   = m.thighRx * 0.76f;
    const float calfR = circ.calf / (2.0f * kPi);
    m.calfRx  = calfR * 1.06f;
    m.calfRz  = calfR * 0.86f;
    m.ankleRx = m.wristR * 1.26f;
    m.ankleRz = m.ankleRx * kDepthAnkle / 1.0f;
    m.footHeight = (female ? 0.038f : 0.040f) * H;
    /* Offset of the heel's centre from the ankle along Z. Forward is -Z, so the heel, which is
       BEHIND the ankle, has a positive offset. */
    m.footHeelZ  = (female ? 0.0155f : 0.0165f) * H;
    /* Clinical toe projections & semi-widths (hallux ~19 mm wide, lesser toes ~11-13 mm wide,
       rather than 22.5 mm balloon toes that fused together). */
    m.toeLength[0] = m.footLength * 0.175f;
    m.toeLength[1] = m.footLength * 0.162f;
    m.toeLength[2] = m.footLength * 0.142f;
    m.toeLength[3] = m.footLength * 0.120f;
    m.toeLength[4] = m.footLength * 0.098f;
    {
        const float toeScale[5] = {0.098f, 0.070f, 0.066f, 0.062f, 0.058f};
        for (int i = 0; i < 5; ++i) m.toeRadius[i] = m.footWidth * toeScale[i];
    }

    /* ---------- soft tissue --------------------------------------------------------- */
    /* Bulge amplitudes are the *additional* radius the SDF adds over the gross segment.
       They are derived from the difference between the requested muscle/fat index and the
       regression baseline, which keeps a "muscular" 0.95 from producing a bodybuilder at
       1.45 m stature. */
    const float muscleExcess = clampf((m.muscle - 0.45f) / 0.55f, -1.0f, 1.0f);
    const float fatExcess = clampf((m.bodyFat - 0.22f) / 0.23f, -1.0f, 1.0f);
    m.bicepBulge          = maxf(0.0f, m.upperArmR * (0.14f * muscleExcess + 0.02f));
    m.tricepBulge         = maxf(0.0f, m.upperArmR * (0.10f * muscleExcess));
    m.brachioradialisBulge= maxf(0.0f, m.forearmR * (0.12f * muscleExcess));
    m.quadBulge           = maxf(0.0f, m.thighRx   * (0.16f * muscleExcess));
    m.hamstringBulge      = maxf(0.0f, m.thighRz   * (0.12f * muscleExcess));
    m.adductorBulge       = maxf(0.0f, m.thighRx   * (0.08f * muscleExcess));
    m.gastrocBulge        = maxf(0.0f, m.calfRx    * (0.20f * muscleExcess));
    m.tibialisBulge       = maxf(0.0f, m.calfRx    * (0.09f * muscleExcess));
    m.pecBulge            = maxf(0.0f, m.chest.rz  * (0.10f * muscleExcess + (female ? 0.0f : 0.06f)));
    m.trapeziusBulge      = maxf(0.0f, m.neck.rx   * (0.55f * muscleExcess + 0.35f));
    m.latBulge            = maxf(0.0f, m.chest.rx  * (0.12f * muscleExcess));
    m.abDepth             = maxf(0.0f, m.waist.rz  * (0.06f * muscleExcess));
    m.obliqueBulge        = maxf(0.0f, m.waist.rx  * (0.05f * muscleExcess));
    m.gluteBulge          = m.hip.rz * maxf(0.04f, 0.16f + 0.10f * clampf(fatExcess, -0.5f, 1.0f) + (female ? 0.06f : 0.0f)
                                                   + 0.24f * m.glute);
    m.bellyBulge          = m.waist.rz * maxf(0.0f, fatExcess) * 0.55f;

    /* Female chest volume: bust girth already encodes total volume; the bulge term shapes
       the breasts on top of the ribcage rather than growing the ribcage itself. */
    /* That holds when the caller gave a bust girth. When it did not, the girths are the build's
       table values, which say the same thing (about 0.35) for every build - so af_spec.bust,
       the field a caller sets to choose a size, was read and then overwritten here, and did
       nothing. Now a measured girth decides when there is one, and af_spec.bust when not. */
    if (female && spec.chest_cm > 1.0f && adult) {
        const float bustCirc = circ.chest;   /* already metres at this point */
        const float ribR = circumToRadius(circ.underbust, kDepthBust);
        const float bustR = circumToRadius(bustCirc, kDepthBust);
        m.bust = saturate(0.25f + (bustR - ribR) * 4.2f);
    }

    /* ---------- age-dependent skin parameters --------------------------------------- */
    /* Micro-roughness rises and subsurface transport falls with age; both feed the texture
       bake and the renderer's skin profile. */
    const float ageT = saturate((m.age - 16.0f) / 54.0f);
    m.roughnessSkin = lerpf(0.34f, 0.62f, ageT) + (female ? 0.02f : 0.0f);
    m.sssRadius = lerpf(0.0021f, 0.0013f, ageT);

    return m;
}

/**
 * Circumference (cm) -> equivalent radius (m) for a single-axis approximation. Used where a
 * circular cross-section is a good enough model (forearm, calf axes, bust-vs-rib comparison).
 */
float Anatomy::perimeter(const Segment& s) { return ellipsePerimeter(s.rx, s.rz); }

float Anatomy::bmi(const BodyMetrics& m) {
    /* Body volume approximated as a stack of elliptical segments - accurate to ~4% against
       DXA for average builds, which is all we need for a plausibility report. */
    float volume = 0.0f;
    auto seg = [&](float y0, float y1, float rx, float rz) {
        const float h = std::fabs(y1 - y0);
        volume += kPi * rx * rz * h;
    };
    seg(m.y.crotchY, m.y.hipY, m.hip.rx, m.hip.rz);
    seg(m.y.hipY, m.y.waistY, 0.5f * (m.hip.rx + m.waist.rx), 0.5f * (m.hip.rz + m.waist.rz));
    seg(m.y.waistY, m.y.bustY, 0.5f * (m.waist.rx + m.chest.rx), 0.5f * (m.waist.rz + m.chest.rz));
    seg(m.y.bustY, m.y.shoulderY, m.chest.rx, m.chest.rz);
    seg(m.y.shoulderY, m.y.chinY, m.neck.rx, m.neck.rz);
    seg(m.y.chinY, m.y.crownY, m.head.rx, m.head.rz);
    /* Limbs: `thighRx` etc. are already the semi-axes of ONE limb, and the loop runs twice
       (once per side), so the radii must be passed through unscaled. Scaling them here was a
       real bug: it produced a 4x underestimate of limb volume and a BMI of 13 for an average
       adult. */
    for (int side = 0; side < 2; ++side) {
        seg(m.y.kneeY, m.y.hipY, m.thighRx, m.thighRz);
        seg(m.y.ankleY, m.y.kneeY, m.calfRx, m.calfRz);
        seg(m.y.shoulderY - m.upperArmLen, m.y.shoulderY, m.upperArmR, m.upperArmR * 0.92f);
        seg(m.y.shoulderY - m.upperArmLen - m.forearmLen, m.y.shoulderY - m.upperArmLen,
            m.forearmR, m.forearmR * 0.88f);
        seg(m.y.soleY, m.y.ankleY * 1.6f, m.footWidth * 0.5f, m.footLength * 0.42f);
    }
    const float massKg = volume * 985.0f;   /* mean body density kg/m^3 */
    return massKg / sqr(m.height);
}

} // namespace af

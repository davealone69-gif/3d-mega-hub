/*
 * af_field.cpp -- implementation of the human body signed distance field.
 *
 * Construction order and why it matters:
 *   1. Skeleton chains (articulation points) are derived from the anthropometric landmarks
 *      first, because every primitive - capsule, muscle blob, nail - is anchored to them.
 *      This is also what guarantees the field and the rig agree by construction: the rig is
 *      later built from these exact same joint positions, so bind-pose skinning is exact.
 *   2. The trunk is a swept super-elliptical profile rather than a stack of capsules: that is
 *      the only way to get a believable waist-hip-bust rhythm with continuous curvature.
 *   3. Muscle/adipose blobs are unioned with a smooth-min radius that scales with the blob
 *      size, so a heavy build gets soft merges (fat is smooth) and a muscular build gets
 *      tighter merges (muscle boundaries are defined).
 *   4. Facial features are subtractive as well as additive (eye sockets, mouth line, nostril
 *      notches) because a photoreal face reads from its concavities far more than its bumps.
 *
 * Every primitive here is evaluated in metres; the field is approximately 1-Lipschitz, which
 * the extractor relies on for safe sphere-tracing and for skipping empty grid blocks.
 */
#include "af_field.h"
#include "af_mesh.h"

namespace af {

/* Thickness of an eyelid at its margin, as a fraction of the eyeball radius (about 1.6 mm). The
   lids are a shell of this thickness round the globe; the opening is cut through it. It was 0.22
   (2.7 mm), which left the eye at the bottom of a wall the mesh could not resolve. */
static const float kLidThickness = 0.13f;

/*
 * How far a layer that lies on the body (cloth, hair on the scalp) stands off the skin, given the
 * signed distance to the layer's edge (negative inside the layer).
 *
 * The layer reaches its full thickness `width` inside the edge and thins smoothly to nothing
 * towards it; outside the edge it is below the skin, so it does not exist. A layer used to keep its
 * full thickness up to the edge and end in a wall. A wall a few millimetres high is a step the
 * mesher cannot follow with triangles of that same size - every collar, hem and hairline came out
 * as a saw-tooth. With the layer feathered there is no step: the surface is smooth across the
 * edge, and the edge itself is drawn by the texture bake, texel by texel, from this same function.
 */
static float layerOffset(float edge, float thickness, float width) {
    const float s = -edge;
    /* Outside the edge the layer goes under the skin along a parabola, not a straight line: a
       change of slope at the edge shows in the body's surface as a ridge along every hem. */
    const float out = minf(s, 0.0f);
    return thickness * smoothstepf(0.0f, width, s) - 0.0010f - out * out * 250.0f;
}

/* =======================================================================================
 * Profile1D -- monotone cubic Hermite (Fritsch-Carlson tangents)
 * ======================================================================================= */
void Profile1D::build() {
    const size_t n = ys_.size();
    ms_.assign(n, 0.0f);
    if (n < 2) return;
    std::vector<float> delta(n - 1);
    for (size_t i = 0; i + 1 < n; ++i) {
        const float dy = ys_[i + 1] - ys_[i];
        delta[i] = (std::fabs(dy) < kEps) ? 0.0f : (vs_[i + 1] - vs_[i]) / dy;
    }
    ms_[0] = delta[0];
    ms_[n - 1] = delta[n - 2];
    for (size_t i = 1; i + 1 < n; ++i) {
        if (delta[i - 1] * delta[i] <= 0.0f) { ms_[i] = 0.0f; continue; }
        const float w1 = 2.0f * (ys_[i + 1] - ys_[i]) + (ys_[i] - ys_[i - 1]);
        const float w2 = (ys_[i + 1] - ys_[i]) + 2.0f * (ys_[i] - ys_[i - 1]);
        ms_[i] = (w1 + w2) / (w1 / delta[i - 1] + w2 / delta[i]);
    }
}

float Profile1D::eval(float y) const {
    const size_t n = ys_.size();
    if (n == 0) return 0.0f;
    if (n == 1) return vs_[0];
    if (y <= ys_[0]) return vs_[0];
    if (y >= ys_[n - 1]) return vs_[n - 1];
    size_t hi = 1;
    while (hi < n - 1 && ys_[hi] < y) ++hi;
    const size_t lo = hi - 1;
    const float h = ys_[hi] - ys_[lo];
    if (std::fabs(h) < kEps) return vs_[lo];
    const float t = (y - ys_[lo]) / h;
    const float t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * vs_[lo] + (t3 - 2 * t2 + t) * h * ms_[lo] +
           (-2 * t3 + 3 * t2) * vs_[hi] + (t3 - t2) * h * ms_[hi];
}

/* =======================================================================================
 * helpers
 * ======================================================================================= */
namespace {

/** Rotate `dir` by `angle` radians about the axis that turns it toward `target`. */
inline Vec3 rotateToward(const Vec3& dir, const Vec3& target, float angle) {
    Vec3 axis = dir.cross(target);
    if (axis.lengthSq() < 1e-10f) return dir;
    axis = axis.normalizedOr({1, 0, 0});
    const Quat q = Quat::fromAxisAngle(axis, angle);
    return q.rotate(dir).normalizedOr(dir);
}

/** Ellipsoid blob, the universal "add flesh here" primitive. */
inline float blob(const Vec3& p, const Vec3& centre, const Vec3& radii) {
    return sdEllipsoid(p - centre, radii);
}

/** Two-lobe blob mirrored across X, for paired anatomy (pecs, glutes, deltoids, ...). */
inline float blob2(const Vec3& p, float cx, float cy, float cz, const Vec3& radii) {
    const float a = blob(p, {cx, cy, cz}, radii);
    const float b = blob(p, {-cx, cy, cz}, radii);
    return minf(a, b);
}

} // namespace

/* =======================================================================================
 * Construction
 * ======================================================================================= */
BodyField::BodyField(const BodyMetrics& metrics) : m_(metrics), noise_(metrics.seed) {
    const float H = m_.height;
    const bool female = (m_.sex == AF_SEX_FEMALE);

    /* ---- neck: a short slightly-forward-leaning taper from neck base to jaw -------------- */
    const Vec3 neckBase(0.0f, m_.y.neckBaseY - 0.02f * H, m_.neck.centreZ);
    const Vec3 neckTop(0.0f, m_.y.jawY + 0.004f * H, m_.neck.centreZ - 0.010f * H);

    /* ---- torso profile control points (y, value) ---------------------------------------- */
    const float crotch = m_.y.crotchY;
    const float hipY = m_.y.hipY;
    const float waistY = m_.y.waistY;
    const float underbustY = m_.y.underbustY;
    const float bustY = m_.y.bustY;
    const float armpitY = m_.y.armpitY;
    const float shoulderY = m_.y.shoulderY;
    const float neckBaseY = m_.y.neckBaseY;

    /* rx (side-to-side half width) - note the pinch at the waist and the flare at the hips. */
    /* Below the hip line the trunk narrows to the pelvic floor and stops: from there down the
       width of the hips is carried by the two thighs. The profile used to stay almost as wide as
       the hips for 13 cm below the crotch, which is the solid block that sat between and around
       the upper thighs. */
    rxProfile_.add(crotch - 0.020f * H, m_.hip.rx * 0.34f);
    rxProfile_.add(crotch, m_.hip.rx * 0.62f);
    rxProfile_.add(lerpf(crotch, hipY, 0.48f), m_.hip.rx * 0.90f);
    rxProfile_.add(hipY, m_.hip.rx * (female ? 0.94f : 0.98f));
    rxProfile_.add(lerpf(hipY, waistY, 0.5f), lerpf(m_.hip.rx * (female ? 0.94f : 0.98f), m_.waist.rx, 0.48f));
    rxProfile_.add(waistY, m_.waist.rx);
    rxProfile_.add(lerpf(waistY, underbustY, 0.5f), lerpf(m_.waist.rx, m_.underbust.rx, 0.55f));
    rxProfile_.add(underbustY, m_.underbust.rx);
    rxProfile_.add(bustY, m_.chest.rx * (female ? 0.95f : 0.98f));
    rxProfile_.add(armpitY, m_.chest.rx * (female ? 0.97f : 1.00f));
    rxProfile_.add(lerpf(armpitY, shoulderY, 0.6f), m_.chest.rx * 0.92f);
    rxProfile_.add(shoulderY, m_.chest.rx * 0.80f);
    rxProfile_.add(neckBaseY, m_.neck.rx * (female ? 0.84f : 0.90f));
    rxProfile_.build();

    /* rz (front-to-back half depth) - the lumbar curve and thoracic mass live here. */
    /* The hip girth is measured round the buttocks, so the pelvis itself is shallower than an
       ellipse of that girth: the rest of the depth is the gluteal mass added in torso(). Using the
       full ellipse AND the glutes made the hips a barrel that stood out in front as well. */
    rzProfile_.add(crotch - 0.020f * H, m_.hip.rz * 0.42f);
    rzProfile_.add(crotch, m_.hip.rz * 0.62f);
    rzProfile_.add(lerpf(crotch, hipY, 0.45f), m_.hip.rz * 0.80f);
    rzProfile_.add(hipY, m_.hip.rz * 0.86f);
    rzProfile_.add(lerpf(hipY, waistY, 0.5f), lerpf(m_.hip.rz * 0.86f, m_.waist.rz, 0.55f));
    rzProfile_.add(waistY, m_.waist.rz);
    rzProfile_.add(underbustY, m_.underbust.rz);
    /* A female rib cage at the bust is the underbust's, whatever the bust: the chest girth counts
       the breasts, and they are added in torso(). (Below a bust of 0.05 the full chest girth was
       used as rib cage instead, so the flattest chest was also the deepest one.) */
    rzProfile_.add(bustY, female ? m_.underbust.rz * 1.08f : m_.chest.rz * 0.99f);
    rzProfile_.add(armpitY, m_.chest.rz);
    rzProfile_.add(lerpf(armpitY, shoulderY, 0.6f), m_.chest.rz * 0.90f);
    rzProfile_.add(shoulderY, m_.chest.rz * 0.78f);
    rzProfile_.add(neckBaseY, m_.neck.rz * (female ? 0.84f : 0.90f));
    rzProfile_.build();

    /* cz (centre-line offset) - lumbar lordosis pulls the waist centre backwards, the bust
       pushes the chest centre forwards. Small numbers, big perceptual effect. */
    czProfile_.add(crotch, m_.hip.centreZ + 0.012f);
    czProfile_.add(hipY, m_.hip.centreZ + 0.010f);
    czProfile_.add(waistY, m_.waist.centreZ - 0.006f * H);
    czProfile_.add(bustY, m_.bustSeg.centreZ + (female ? 0.004f * H * m_.bust : 0.0f));
    czProfile_.add(shoulderY, m_.chest.centreZ + 0.002f * H);
    czProfile_.add(neckBaseY, m_.neck.centreZ + 0.008f);
    czProfile_.build();

    /* ---- chains (articulation points) ---------------------------------------------------- */
    for (int s = 0; s < 2; ++s) {
        const int side = (s == 0) ? 1 : -1;
        Chain& c = (side > 0) ? left_ : right_;
        c.side = side;
        const float sx = static_cast<float>(side);

        /* Arm: an A-pose, the standard rigging stance: arms clear of the torso so skinning, cloth
           and IK all behave. 12 degrees at the shoulder (a little more on a female figure, whose
           hips are wider), and the forearm nearly in line with the upper arm. It was 9 degrees
           with the forearm turned back to half of that, which hung the wrist against the hip:
           the hand and the trouser leg were one surface. */
        const float abduct = radians(15.0f * (female ? 1.12f : 1.0f));
        /* The biacromial breadth is measured between the outer edges of the acromia. The centre
           of the shoulder joint, which is what the arm turns about, lies inside that edge. */
        c.shoulder = {sx * m_.biacromialHalf * 0.87f, m_.y.shoulderY, -0.006f * H};
        const Vec3 upperDir(sx * std::sin(abduct), -std::cos(abduct), 0.02f);
        c.elbow = c.shoulder + upperDir * m_.upperArmLen;
        const Vec3 foreDir(sx * std::sin(abduct * 0.80f), -std::cos(abduct * 0.80f), -0.015f);
        c.wrist = c.elbow + foreDir * m_.forearmLen;

        /* Hand frame: fingers hang down, palm faces the thigh, index finger toward the front. */
        const Vec3 dirDown = (c.wrist - c.elbow).normalizedOr({0, -1, 0});
        const Vec3 palmNormal(-sx, 0.0f, 0.0f);              /* points at the body    */
        c.palmCentre = c.wrist + dirDown * (m_.handLength * 0.26f);
        /* `across` runs from the little finger towards the index finger and the thumb. A cross
           product is an axial vector, so mirroring the hand flips it: without the side sign the
           left hand was built with its thumb pointing backwards and the two hands were not mirror
           images of each other. With it, both thumbs point forward (-Z). */
        const Vec3 across = (palmNormal.cross(dirDown) * -sx).normalizedOr({0, 0, -1});

        const float spacing = m_.palmWidth * 0.262f;
        const Vec3 knuckleLineCentre = c.palmCentre + dirDown * (m_.handLength * 0.21f);
        for (int i = 0; i < 5; ++i) {
            if (i == 0) {
                /* Thumb. Its base (the carpometacarpal joint) sits on the radial-palmar border
                   near the wrist; in a relaxed hand the thumb angles ~36 deg forward of the palm. */
                const Vec3 base = c.palmCentre + across * (m_.palmWidth * 0.36f) +
                                  palmNormal * (m_.palmThickness * 0.16f) -
                                  dirDown * (m_.handLength * 0.16f);
                const Vec3 dirMeta = (dirDown * 0.76f + across * 0.61f + palmNormal * 0.20f).normalizedOr(dirDown);
                const Vec3 dirTip = (dirDown * 0.88f + across * 0.42f + palmNormal * 0.20f).normalizedOr(dirDown);
                const float L = m_.fingerLength[0];
                c.fingerKnuckle[0] = base;
                c.fingerJoints[0][0] = base + dirMeta * (L * 0.45f);
                c.fingerJoints[0][1] = c.fingerJoints[0][0] + dirTip * (L * 0.31f);
                c.fingerJoints[0][2] = c.fingerJoints[0][1] + dirTip * (L * 0.24f);
                c.fingerTip[0] = c.fingerJoints[0][2];
                continue;
            }
            /* Index..little, centred on the metacarpal head arch (+1.5, +0.5, -0.5, -1.5 spacings). */
            const float acrossOffset = (2.5f - static_cast<float>(i)) * spacing;
            /* Anatomical metacarpal cascade: middle & ring project furthest, pinky & index higher. */
            const float arc = (i == 2) ? 0.0f : (i == 3 ? 0.015f : (i == 1 ? 0.032f : 0.072f));
            const Vec3 knuckle = knuckleLineCentre + across * acrossOffset -
                                 dirDown * (m_.handLength * arc) +
                                 palmNormal * (m_.palmThickness * 0.03f);
            const float L = m_.fingerLength[i];
            /* Natural relaxed hand splay (~5 deg per interdigital cleft) keeps every finger
               cleanly separated at 4 mm extraction resolution while preserving gentle palmar curl. */
            const Vec3 fan = across * ((2.5f - static_cast<float>(i)) * 0.088f);
            const Vec3 d1 = (rotateToward(dirDown, palmNormal, radians(8.5f)) + fan).normalizedOr(dirDown);
            const Vec3 d2 = rotateToward(d1, palmNormal, radians(11.0f));
            const Vec3 d3 = rotateToward(d2, palmNormal, radians(9.5f));
            c.fingerKnuckle[i] = knuckle;
            c.fingerJoints[i][0] = knuckle + d1 * (L * 0.45f);
            c.fingerJoints[i][1] = c.fingerJoints[i][0] + d2 * (L * 0.31f);
            c.fingerJoints[i][2] = c.fingerJoints[i][1] + d3 * (L * 0.24f);
            c.fingerTip[i] = c.fingerJoints[i][2];
            c.middleTip = c.fingerTip[2];
        }

        /* Legs: hip -> knee -> ankle, with a small natural genu valgum offset and the
           ankle sitting slightly behind the knee. Toe-out of 7 degrees matches a relaxed
           stance and gives the foot field a sensible axis. */
        c.hipJoint = {sx * m_.legSeparation, m_.y.hipY, 0.0f};
        c.knee = {sx * (m_.legSeparation + 0.004f), m_.y.kneeY, 0.006f};
        c.ankle = {sx * (m_.legSeparation + 0.006f), m_.y.ankleY, -0.004f};
        /*
         * The foot is modelled flat, in a frame hung from the ankle. Its floor is the real floor
         * except in heels, where the ankle stands heelLift higher and the frame is pitched about
         * it until the ball of the foot is back on the ground.
         */
        const float flatFloor = m_.y.soleY + m_.heelLift;
        c.heel = {c.ankle.x, flatFloor + m_.footHeight * 0.5f, c.ankle.z + m_.footHeelZ};
        c.ball = {c.ankle.x + sx * 0.008f, flatFloor + m_.footHeight * 0.42f,
                  c.ankle.z - m_.footLength * 0.52f};
        c.toeTip = {c.ball.x, c.ball.y, c.ball.z - m_.toeLength[1] - m_.toeRadius[1]};
        c.heelL = footLocalRaw(c.heel, c);
        c.ballL = footLocalRaw(c.ball, c);
        if (m_.heelLift > 0.0f) {
            /* Pitch: the point of the sole under the ball has to come down to the floor. */
            const float rise = c.ankle.y - m_.y.soleY;              /* ankle above the floor       */
            const float gs = rise - m_.heelLift;                    /* ankle above the foot's sole */
            const float zb = -c.ballL.z;                            /* ball in front of the ankle  */
            const float reach = std::sqrt(gs * gs + zb * zb);
            const float pitch = std::atan2(zb, gs) - std::acos(clampf(rise / maxf(reach, 1e-4f), -1.0f, 1.0f));
            heelSin_ = std::sin(pitch);
            heelCos_ = std::cos(pitch);
            heelPivotY_ = -gs * heelCos_ - zb * heelSin_;
            heelPivotZ_ = gs * heelSin_ - zb * heelCos_;
            heelShiftY_ = heelPivotY_ + gs;
            heelShiftZ_ = heelPivotZ_ + zb;
            const float norm = std::sqrt(heelSin_ * heelSin_ + (heelCos_ + 1.0f) * (heelCos_ + 1.0f));
            heelBisY_ = -heelSin_ / norm;
            heelBisZ_ = -(heelCos_ + 1.0f) / norm;
            const Vec3 toeL = footLocalRaw(c.toeTip, c);
            c.heel = footPosed(c.heelL, c);
            c.ball = footPosed(c.ballL, c);
            c.toeTip = footPosed(toeL, c);
        }
    }

    /* ---- face anchors ------------------------------------------------------------------- */
    const float headC = (m_.y.crownY + m_.y.chinY) * 0.5f;
    const float headH = m_.y.crownY - m_.y.chinY;
    const float zFront = -m_.head.rz * 0.98f;                      /* -Z is forward */
    /* Anchors on the face. Depths are fractions of zFront, the front of the head, so the features
       sit ON the facial surface that skull() builds: the nasion and the brow slightly behind it,
       the nose tip in front of it, the mouth and the chin stepping back below the nose. */
    /*
     * af_spec.face moves the features across their ordinary range about these defaults. The
     * bridge of the nose is the largest of those differences in depth: from a low bridge, level
     * with the inner corners of the eyes, to a high one that stands 5 mm further forward, the
     * tip going with it by about half as much. (Forward is -Z.)
     */
    const float bridgeF = m_.face[AF_FACE_NOSE_BRIDGE];
    noseBridge_ = {0.0f, m_.y.eyeY + headH * 0.014f, zFront * 0.940f - headH * 0.022f * bridgeF};
    noseTip_ = {0.0f, m_.y.eyeY - headH * (female ? 0.172f : 0.184f),
                zFront * (female ? 1.135f : 1.160f) - headH * 0.012f * bridgeF};
    chin_ = {0.0f, m_.y.chinY + headH * (female ? 0.082f : 0.072f), zFront * (female ? 0.74f : 0.79f)};
    browRidge_ = {0.0f, m_.y.eyeY + headH * (female ? 0.064f : 0.058f), zFront * 0.94f};
    mouthCentre_ = {0.0f, m_.mouthY, zFront * (female ? 0.885f : 0.900f)};
    for (int s = 0; s < 2; ++s) {
        const float sx = (s == 0) ? 1.0f : -1.0f;
        /* Angle of the jaw (gonion): full soft oval/heart support on feminine faces; chiselled on masculine. */
        jawCorner_[s] = {sx * m_.jaw.rx * (female ? 0.66f : 0.80f) * (1.0f + 0.12f * m_.face[AF_FACE_JAW_WIDTH]),
                         m_.y.chinY + headH * (female ? 0.21f : 0.18f), -m_.head.rz * 0.08f};
        cheek_[s] = {sx * m_.head.rx * (female ? 0.54f : 0.57f), m_.y.chinY + headH * 0.32f, zFront * 0.68f};
        /* One eye centre for everything: the field, the rig and the texture bake all read m_.eyeZ. */
        eyeCentre_[s] = {sx * m_.eyeSeparation * 0.5f, m_.y.eyeY, m_.eyeZ};
        earCentre_[s] = {sx * m_.head.rx * 0.98f, m_.y.eyeY - headH * 0.055f, m_.head.rz * 0.05f};
    }
    (void)headC; (void)neckBase; (void)neckTop;
}

/* =======================================================================================
 * Torso
 * ======================================================================================= */
float BodyField::torsoProfileRx(float y) const { return maxf(rxProfile_.eval(y), 0.012f); }
float BodyField::torsoProfileRz(float y) const { return maxf(rzProfile_.eval(y), 0.012f); }
float BodyField::torsoProfileCz(float y) const { return czProfile_.eval(y); }

float BodyField::torso(const Vec3& p) const {
    const float yMin = m_.y.crotchY - 0.018f * m_.height;
    const float yMax = m_.y.neckBaseY + 0.010f;
    const float y = clampf(p.y, yMin, yMax);
    const float rx = torsoProfileRx(y);
    const float rz = torsoProfileRz(y);
    const float cz = torsoProfileCz(y);

    /* Super-elliptical cross section (exponent 2.45) - a pure ellipse makes chests and
       abdomens look like sausages; real torsos are flatter in front. */
    const float nx = p.x / rx;
    const float nz = (p.z - cz) / rz;
    const float e = 2.45f;
    const float k = std::pow(std::pow(std::fabs(nx), e) + std::pow(std::fabs(nz), e), 1.0f / e);
    /* Both terms are SIGNED distances and both are negative inside, which is what makes the
       union form below correct: inside the profile tube max() picks the nearest wall, and
       outside it picks the nearest of the radial surface and the two end caps. The final
       length() term rounds the cap rims, which stops the shoulders from ending in a hard
       band. (Using max() against a non-negative "vertical" term is the classic mistake here:
       it silently returns 0 everywhere inside the slab, i.e. an empty body.) */
    const float radial = (k - 1.0f) * minf(rx, rz);
    const float vertical = maxf(yMin - p.y, p.y - yMax);
    float d = minf(maxf(radial, vertical), 0.0f) +
              Vec3(maxf(radial, 0.0f), maxf(vertical, 0.0f), 0.0f).length();

    const float H = m_.height;
    const bool female = (m_.sex == AF_SEX_FEMALE);
    const float chestZ = -m_.chest.rz * 0.85f;
    const float mergeK = lerpf(0.030f, 0.014f, saturate(m_.muscle));

    /* --- chest: pectorals / bust ------------------------------------------------------- */
    if (female && m_.bust > 0.02f) {
        /*
         * The size is af_spec.bust, 0..1, and it now runs over the whole range a caller can ask
         * for: from almost flat (9 mm of projection) through the default (about 40 mm) to very
         * full (82 mm). It used to stop at 62 mm, and - see Anatomy::solve - the value itself
         * never arrived, so every female avatar had the same chest.
         *
         * With size the form changes as well as the scale, the way it does: the mass widens and
         * deepens, its centres move apart so that the two stay two, and it hangs lower; and the
         * slope from the collarbone down to the apex is filled, so a full bust is not a ball
         * stuck on the chest.
         */
        const float b = saturate(m_.bust);
        const float scale = H / 1.70f;
        const float r = m_.chest.rx * (0.36f + 0.20f * b);
        const Vec3 radii(r * 0.92f, r * lerpf(0.86f, 1.04f, b), r * lerpf(0.80f, 1.00f, b));
        const float cx = m_.chest.rx * (0.43f + 0.09f * b);
        const float cy = m_.y.bustY + 0.004f * H - 0.026f * H * b * b;
        /* Centre the breast so that it projects from the FRONT of the rib cage (forward is -Z).
           The old expression evaluated to +62 mm, i.e. behind the spine: the breasts were two
           mounds on the back and the chest was flat. The projection grows with the bust value. */
        const float chestFrontZ = torsoProfileCz(m_.y.bustY) - torsoProfileRz(m_.y.bustY);
        const float projection = (0.006f + 0.076f * b) * scale;
        const float cz2 = chestFrontZ + radii.z - projection;
        float bust = blob2(p, cx, cy, cz2, radii);
        if (b > 0.30f) {
            /* The upper slope: a flatter mass above and behind the apex, growing with size. */
            const float t = saturate((b - 0.30f) / 0.70f);
            const Vec3 upper(radii.x * 0.84f, radii.y * 0.95f, radii.z * lerpf(0.50f, 0.60f, t));
            bust = smin(bust, blob2(p, cx * 0.90f, cy + radii.y * lerpf(0.42f, 0.62f, t),
                                    chestFrontZ + upper.z - projection * lerpf(0.26f, 0.36f, t), upper), 0.034f);
        }
        d = smin(d, bust, 0.026f);
    } else {
        /* Chiselled, flat-plated masculine pectorals kept strictly inside the ribcage breadth so
           they never bulge sideways past the chest wall. */
        const float pecR = m_.chest.rx * (0.36f + 0.08f * m_.muscle);
        const Vec3 radii(pecR * 0.86f, pecR * 0.64f, pecR * 0.42f);
        d = smin(d, blob2(p, m_.chest.rx * 0.38f, m_.y.bustY + 0.008f * H,
                          chestZ * 0.76f, radii), mergeK);
    }

    /* --- abdomen: rectus columns + transverse crease ----------------------------------- */
    const float abW = m_.waist.rx * (0.60f + 0.16f * m_.muscle);
    const float abH = (m_.y.waistY - m_.y.hipY) * 0.34f;
    /* The rectus columns stand proud of the abdomen only as far as the build's muscle says.
       They used to protrude on every body, as two lumps above the waistband. */
    const float abProud = saturate((m_.muscle - 0.45f) / 0.45f);
    const Vec3 abRadii(abW * 0.5f, abH, m_.waist.rz * (0.26f + 0.16f * abProud + m_.abDepth * 2.0f));
    d = smin(d, blob2(p, m_.waist.rx * 0.34f, (m_.y.waistY + m_.y.underbustY) * 0.5f - abH * 0.30f,
                      -m_.waist.rz * 0.72f, abRadii), 0.028f);

    /* --- obliques / serratus ----------------------------------------------------------- */
    if (m_.obliqueBulge > 1e-4f) {
        const Vec3 radii(m_.waist.rx * 0.30f, (m_.y.waistY - m_.y.hipY) * 0.28f, m_.waist.rz * 0.34f);
        d = smin(d, blob2(p, m_.waist.rx * 0.82f, lerpf(m_.y.waistY, m_.y.hipY, 0.35f),
                          -m_.waist.rz * 0.30f, radii), mergeK);
    }

    /* --- belly (adipose, heavy builds) -------------------------------------------------- */
    if (m_.bellyBulge > 1e-4f) {
        /* The abdomen grows with the amount of fat: from nothing, forwards and downwards. It was
           one size - the largest - for any body fat above the baseline, and round as a ball; now
           it is as deep as bellyBulge says, wider and taller than it is deep, and sits lower. */
        const float rz = m_.waist.rz * 0.28f + m_.bellyBulge * 0.52f;
        const Vec3 radii(m_.waist.rx * 0.90f, (m_.y.waistY - m_.y.hipY) * 0.66f, rz);
        d = smin(d, blob(p, {0.0f, lerpf(m_.y.hipY, m_.y.waistY, 0.46f), -(m_.waist.rz * 0.72f + m_.bellyBulge * 0.50f)}, radii), 0.045f);
    }

    /* --- glutes ------------------------------------------------------------------------ */
    {
        /*
         * af_spec.glute, -1..+1, changes the gluteal mass about the build's default (0): how far
         * it stands out behind, how wide and how deep it is. Keep lateral reach strictly within
         * the pelvic silhouette (cx + rx <= 0.88 * hip.rx) so glutes project posteriorly and
         * blend downward into the hamstrings rather than protruding sideways as a hip shelf.
         */
        const float g = m_.glute;
        const float size = 1.0f + 0.24f * g;
        const float gz = m_.hip.rz * (0.50f + 0.10f * saturate(m_.bodyFat) + (g >= 0.0f ? 0.21f : 0.20f) * g);
        const Vec3 radii(m_.hip.rx * 0.43f * (1.0f + 0.09f * g),
                         m_.hip.rz * 0.64f * (1.0f + 0.24f * g),
                         m_.hip.rz * 0.52f * size);
        d = smin(d, blob2(p, m_.hip.rx * (0.39f + 0.020f * g),
                          m_.y.hipY - m_.hip.rz * (0.36f + 0.10f * g), gz, radii),
                 0.036f + 0.022f * maxf(g, 0.0f));
    }

    /* --- spinal furrow -------------------------------------------------------------------
       A shallow channel down the middle of the back, 3 mm deep and about 2 cm wide, following the
       back's own profile from above the hips to between the shoulder blades and fading out at
       both ends.

       It was a straight capsule of 10 mm radius between two fixed points near the back surface,
       cut with a 30 mm blend. The back is not straight, so the capsule broke the surface only
       along the middle third of its length - and there it cut a slot ten centimetres long with
       sharp ends, which read as a wound.

       Carving rule used everywhere in this file: to remove the region {shape < 0} from a field d,
       you need d = smax(d, -shape, k). Writing `smax(d, shape)` treats the *space outside* the
       shape as solid and carves the entire body away. */
    {
        const float yLow = m_.y.hipY + 0.035f * H;
        const float yHigh = m_.y.armpitY + 0.030f * H;
        if (p.y > yLow - 0.05f && p.y < yHigh + 0.05f && p.z > 0.0f && std::fabs(p.x) < 0.05f) {
            const float fade = smoothstepf(yLow, yLow + 0.07f, p.y) * (1.0f - smoothstepf(yHigh - 0.07f, yHigh, p.y));
            const float backZ = cz + rz;                       /* the profile's back surface here */
            /* A cylinder lying along the back, just touching it; the blend below is what cuts the
               channel (about a quarter of its radius deep). Towards the ends the cylinder is moved
               off the surface, further than the blend reaches, so the channel fades to nothing
               instead of stopping at an edge. */
            const float channelR = 0.0105f;
            const float standOff = (1.0f - fade) * 0.024f;
            const float dz = p.z - (backZ + channelR + standOff);
            const float channel = std::sqrt(p.x * p.x + dz * dz) - channelR;
            d = smax(d, -channel, 0.011f);
        }
    }

    /* --- trapezius & clavicular shoulder slope ----------------------------------------- */
    for (int s = 0; s < 2; ++s) {
        const float sx = (s == 0) ? 1.0f : -1.0f;
        /* Continuous smooth shoulder bridge from neck base out to the acromion so there is
           never a dip inside the collarbone or a dumbbell hump at the outer shoulder. */
        const Vec3 from(sx * m_.neck.rx * (female ? 0.62f : 0.68f),
                        m_.y.neckBaseY - (female ? 0.018f : 0.012f) * H,
                        m_.neck.centreZ + 0.012f);
        const Vec3 to(sx * m_.biacromialHalf * 0.90f,
                      m_.y.shoulderY - (female ? 0.008f : 0.002f) * H,
                      0.002f);
        d = smin(d, sdTaperedCapsule(p, from, to,
                                     m_.neck.rx * (female ? 0.58f : 0.64f) + m_.trapeziusBulge * 0.20f,
                                     m_.upperArmR * (female ? 0.78f : 0.86f) + m_.trapeziusBulge * 0.08f),
                 female ? 0.036f : 0.040f);
    }

    /* --- clavicles & suprasternal notch (embedded onto the true local anterior upper chest) --- */
    {
        const float clavVis = saturate(1.10f - m_.bodyFat * 2.4f);
        if (clavVis > 0.10f) {
            const float clavR = (0.0048f + 0.0014f * clavVis) * (H / 1.75f);
            const float clavY = lerpf(m_.y.shoulderY, m_.y.neckBaseY, 0.28f);
            /* Evaluate actual anterior torso profile at clavY (taking lateral superellipse taper
               into account so the capsule sits embedded inside the upper chest rather than in front). */
            const float zSternSurf = torsoProfileCz(clavY - 0.005f) - torsoProfileRz(clavY - 0.005f);
            const float rxMid = maxf(torsoProfileRx(clavY + 0.002f), 1e-4f);
            const float midX = m_.biacromialHalf * 0.48f;
            const float latCos = std::sqrt(maxf(0.18f, 1.0f - clampf((midX / rxMid) * (midX / rxMid), 0.0f, 0.82f)));
            const float zMidSurf = torsoProfileCz(clavY + 0.002f) - torsoProfileRz(clavY + 0.002f) * latCos;
            for (int s = 0; s < 2; ++s) {
                const float sx = (s == 0) ? 1.0f : -1.0f;
                const Vec3 sternal(sx * 0.020f, clavY - 0.005f, zSternSurf + clavR * 0.78f);
                const Vec3 mid(sx * midX, clavY + 0.002f, zMidSurf + clavR * 0.82f);
                const Vec3 acrom(sx * m_.biacromialHalf * 0.88f, m_.y.shoulderY + 0.001f, 0.002f);
                d = smin(d, sdTaperedCapsule(p, sternal, mid, clavR, clavR * 0.90f), 0.014f);
                d = smin(d, sdTaperedCapsule(p, mid, acrom, clavR * 0.90f, clavR * 0.78f), 0.015f);
            }
            /* Subtle jugular (suprasternal) hollow between the sternal heads of the clavicles. */
            const float notch = sdEllipsoid(
                p - Vec3(0.0f, clavY - 0.002f, zSternSurf - 0.009f),
                Vec3(0.013f, 0.011f, 0.010f));
            d = smax(d, -notch, 0.009f);
            /* Sternocleidomastoid (SCM) V-tendons framing the suprasternal notch on the lower neck. */
            if (p.y > clavY - 0.010f && p.y < neckCutY() - 0.008f && p.z < m_.neck.centreZ) {
                for (int s = 0; s < 2; ++s) {
                    const float sx = (s == 0) ? 1.0f : -1.0f;
                    const Vec3 scmBot(sx * 0.016f, clavY - 0.003f, zSternSurf + clavR * 0.90f);
                    const Vec3 scmTop(sx * m_.neck.rx * 0.68f, neckCutY() - 0.012f,
                                      m_.neck.centreZ - m_.neck.rz * 0.56f);
                    d = smin(d, sdTaperedCapsule(p, scmBot, scmTop, clavR * 0.78f, clavR * 0.62f), 0.011f);
                }
            }
        }
    }

    /* --- latissimus dorsi V-taper (muscular builds: smooth axillary flare, no rib tumors) --- */
    if (m_.latBulge > 1e-4f) {
        for (int s = 0; s < 2; ++s) {
            const float sx = (s == 0) ? 1.0f : -1.0f;
            const Vec3 latTop(sx * m_.chest.rx * 0.74f, m_.y.armpitY - 0.012f * H, m_.chest.rz * 0.26f);
            const Vec3 latLow(sx * m_.waist.rx * 0.78f, lerpf(m_.y.armpitY, m_.y.waistY, 0.70f), m_.waist.rz * 0.30f);
            d = smin(d, sdTaperedCapsule(p, latTop, latLow,
                                         m_.chest.rx * 0.22f + m_.latBulge * 0.45f,
                                         m_.waist.rx * 0.14f), 0.036f);
        }
    }

    /* --- exposed-midriff & back anatomical landmarks (/avatar/guides/body fidelity) ----- */
    {
        const int o = apparel_.outfit;
        const bool exposedMidriff = (o == 0 || o == 10 ||
                                     (o == 8 && female) || o == 12 || o == 16);
        if (exposedMidriff) {
            const float scale = H / 1.70f;
            const float navelY = lerpf(m_.y.hipY, m_.y.waistY, 0.62f);
            /* Umbilicus (navel) vertical oval hollow on every exposed stomach. */
            if (std::fabs(p.x) < 0.036f && std::fabs(p.y - navelY) < 0.036f && p.z < 0.0f) {
                const float zProfile = torsoProfileCz(navelY) - torsoProfileRz(navelY);
                const float zBelly = (m_.bellyBulge > 1e-4f)
                    ? -(m_.waist.rz * 0.98f + m_.bellyBulge * 0.98f)
                    : 1.0f;
                const float zAbSurf = minf(zProfile, zBelly);
                const float navel = sdEllipsoid(
                    p - Vec3(0.0f, navelY, zAbSurf - 0.0058f * scale),
                    Vec3(0.0076f, 0.0112f, 0.0102f) * scale);
                d = smax(d, -navel, 0.0062f);
            }
            /* Subtle linea alba midline furrow above the umbilicus on toned/athletic builds. */
            const float tone = saturate(1.05f - m_.bodyFat * 2.1f) * (0.45f + 0.55f * saturate(m_.muscle));
            if (tone > 0.12f && std::fabs(p.x) < 0.022f && p.z < 0.0f &&
                p.y > navelY + 0.008f * H && p.y < m_.y.underbustY - 0.010f * H) {
                const float zSurf = torsoProfileCz(p.y) - torsoProfileRz(p.y);
                const Vec3 a(0.0f, navelY + 0.014f * H, zSurf - 0.0040f * scale);
                const Vec3 b(0.0f, m_.y.underbustY - 0.018f * H,
                             torsoProfileCz(m_.y.underbustY - 0.018f * H) -
                             torsoProfileRz(m_.y.underbustY - 0.018f * H) - 0.0040f * scale);
                const float groove = sdCapsule(p, a, b, (0.0055f + 0.0020f * tone) * scale);
                d = smax(d, -groove, 0.0075f);
            }
            /* Posterior superior iliac spine (lumbar sacral Venus dimples) above the glutes. */
            const float dimpY = lerpf(m_.y.hipY, m_.y.waistY, 0.44f);
            if ((o == 0 || o == 10) && p.z > 0.0f && std::fabs(p.y - dimpY) < 0.032f &&
                std::fabs(p.x) < 0.070f) {
                const float zBack = torsoProfileCz(dimpY) + torsoProfileRz(dimpY);
                const float dimp = blob2(
                    p, 0.034f * scale, dimpY, zBack + 0.0065f * scale,
                    Vec3(0.0095f, 0.0105f, 0.0090f) * scale);
                d = smax(d, -dimp, 0.0070f);
            }
        }
        /* Bare-chested male swimwear (o == 10): subtle pectoral papillae so chest reads unmistakably anterior. */
        if (!female && o == 10 && p.z < 0.02f &&
            p.y > m_.y.underbustY - 0.04f * H && p.y < m_.y.armpitY) {
            const float scale = H / 1.70f;
            const float nipX = m_.chest.rx * 0.50f;
            const float nipY = m_.y.bustY - 0.006f * H;
            const float pecFrontZ = torsoProfileCz(nipY) - torsoProfileRz(nipY) * 0.94f -
                                    (0.004f + 0.006f * saturate(m_.muscle)) * scale;
            const float papilla = blob2(
                p, nipX, nipY, pecFrontZ + 0.0044f * scale,
                Vec3(0.0056f, 0.0056f, 0.0064f) * scale);
            d = smin(d, papilla, 0.0040f);
        }
    }

    /* --- adult unclothed surface landmarks (AF_OUTFIT_NONE, age >= 18) ----------------- */
    if (apparel_.adultNudeAnatomy && apparel_.outfit == AF_OUTFIT_NONE && m_.age >= 18.0f) {
        const float scale = H / 1.70f;
        /* 1. Areolar dome & nipple papilla on the anterior breast / pectoral apex. */
        if (p.z < 0.04f && p.y > m_.y.underbustY - 0.07f * H && p.y < m_.y.armpitY + 0.02f * H) {
            if (female && m_.bust > 0.02f) {
                const float b = saturate(m_.bust);
                const float r = m_.chest.rx * (0.36f + 0.20f * b);
                const Vec3 radii(r * 0.92f, r * lerpf(0.86f, 1.04f, b), r * lerpf(0.80f, 1.00f, b));
                const float cx = m_.chest.rx * (0.43f + 0.09f * b);
                const float cy = m_.y.bustY + 0.004f * H - 0.026f * H * b * b;
                const float chestFrontZ = torsoProfileCz(m_.y.bustY) - torsoProfileRz(m_.y.bustY);
                const float projection = (0.006f + 0.076f * b) * scale;
                const float cz2 = chestFrontZ + radii.z - projection;
                const float nipX = cx * 1.03f;
                const float nipY = cy - radii.y * (0.03f + 0.05f * b);
                const float qx = (nipX - cx) / maxf(radii.x, 1e-4f);
                const float qy = (nipY - cy) / maxf(radii.y, 1e-4f);
                const float nipSurfZ = cz2 - radii.z * std::sqrt(maxf(0.25f, 1.0f - qx * qx - qy * qy));
                const float areolaMound = blob2(
                    p, nipX, nipY, nipSurfZ + 0.0085f * scale,
                    Vec3(0.0150f + 0.0035f * b, 0.0150f + 0.0035f * b, 0.0105f) * scale);
                d = smin(d, areolaMound, 0.0060f);
                const float papilla = blob2(
                    p, nipX, nipY, nipSurfZ + 0.0034f * scale,
                    Vec3(0.0064f + 0.0008f * b, 0.0064f + 0.0008f * b, 0.0074f + 0.0010f * b) * scale);
                d = smin(d, papilla, 0.0045f);
            } else {
                const float nipX = m_.chest.rx * 0.50f;
                const float nipY = m_.y.bustY - 0.006f * H;
                const float pecFrontZ = torsoProfileCz(nipY) - torsoProfileRz(nipY) * 0.94f -
                                        (0.004f + 0.006f * saturate(m_.muscle)) * scale;
                const float papilla = blob2(
                    p, nipX, nipY, pecFrontZ + 0.0042f * scale,
                    Vec3(0.0058f, 0.0058f, 0.0068f) * scale);
                d = smin(d, papilla, 0.0040f);
            }
        }

        /* 2. Pelvic mons pubis & groin anatomical contour (bilaterally symmetric & manifold). */
        if (std::fabs(p.x) < 0.085f && p.y > m_.y.crotchY - 0.035f * H && p.y < m_.y.hipY + 0.02f * H && p.z < 0.07f) {
            if (female) {
                const float monsY = m_.y.crotchY + 0.022f * H;
                const float zMonsSurf = torsoProfileCz(monsY) - torsoProfileRz(monsY);
                /* Gentle flush mons pubis cushion blending smoothly into the lower pelvis. */
                const float mons = blob(
                    p, Vec3(0.0f, monsY, zMonsSurf + 0.022f * scale),
                    Vec3(0.030f, 0.024f, 0.020f) * scale);
                d = smin(d, mons, 0.020f);
                /* Subtle inferior median cleft tucked underneath along the bottom pelvic curve. */
                const float zCrotch = torsoProfileCz(m_.y.crotchY) - torsoProfileRz(m_.y.crotchY) * 0.55f;
                const float cleft = sdEllipsoid(
                    p - Vec3(0.0f, m_.y.crotchY - 0.012f * H, zCrotch),
                    Vec3(0.0032f, 0.013f, 0.026f) * scale);
                d = smax(d, -cleft, 0.0040f);
            } else if (m_.sex == AF_SEX_MALE) {
                const float groinY = m_.y.crotchY + 0.018f * H;
                const float zGroinSurf = torsoProfileCz(groinY) - torsoProfileRz(groinY);
                const float pouch = blob2(
                    p, 0.011f * scale, m_.y.crotchY - 0.002f * H, zGroinSurf + 0.012f * scale,
                    Vec3(0.016f, 0.022f, 0.020f) * scale);
                d = smin(d, pouch, 0.012f);
                const float shaft = sdTaperedCapsule(
                    p,
                    Vec3(0.0f, groinY + 0.010f * H, zGroinSurf + 0.006f * scale),
                    Vec3(0.0f, m_.y.crotchY - 0.014f * H, zGroinSurf - 0.018f * scale),
                    0.0155f * scale,
                    0.0145f * scale);
                d = smin(d, shaft, 0.012f);
            }
        }
    }

    /* (Two flattened ellipsoids labelled "iliac crest / hip bones" used to be added here, at the
       front of the pelvis at the level of the hip girth. The iliac crests are ten centimetres
       higher than that; at this level the blobs made a horizontal shelf across the lower belly,
       which every garment then inherited.) */

    /*
     * --- neck ------------------------------------------------------------------------------
     * BOTH domains carry the neck, because the domain cut plane (neckCutY) has to slice a real
     * tube in both of them; the two definitions are therefore identical, term for term, so that
     * the smooth union at the top of the build is a no-op inside the neck and a fillet only where
     * the neck meets the shoulders and the jaw.
     */
    {
        /* Keep neckTop tucked well behind the submental plane so every avatar has a crisp
           cervicomental angle and slender jawline rather than a thick forward throat column. */
        const Vec3 neckBase(0.0f, m_.y.neckBaseY - 0.045f * H, m_.neck.centreZ + 0.006f);
        const Vec3 neckTop(0.0f, m_.y.jawY + 0.004f * H, m_.neck.centreZ + 0.026f);
        const float rBase = m_.neck.rx * (female ? 0.92f : 0.98f);
        const float rTop  = m_.neck.rx * (female ? 0.78f : 0.84f);
        d = smin(d, sdTaperedCapsule(p, neckBase, neckTop, rBase, rTop), 0.020f);
    }

    /*
     * No surface noise here. This function used to end by displacing the body with ridged and
     * cellular noise ("striation", "pores") a fraction of a millimetre deep. Fine relief belongs in
     * the baked normal map, which has its own: in the distance field it cannot be meshed - its
     * features are smaller than any triangle - so all it contributed was a random error in every
     * vertex position and normal, and three noise evaluations to every one of the millions of
     * field samples a build takes.
     */
    return d;
}

/* =======================================================================================
 * Arms
 * ======================================================================================= */
float BodyField::armChain(const Vec3& p, const Chain& c) const {
    const float sx = static_cast<float>(c.side);
    const bool female = (m_.sex == AF_SEX_FEMALE);
    /* Seat the upper-arm start slightly below the acromion so the shoulder slopes smoothly
       rather than popping up as a round ball hump. */
    const Vec3 upDir = (c.elbow - c.shoulder).normalizedOr({0, -1, 0});
    const Vec3 shoulderStart = c.shoulder + upDir * (m_.upperArmR * (female ? 0.22f : 0.10f));
    float d = sdTaperedCapsule(p, shoulderStart, c.elbow, m_.upperArmR * (female ? 0.96f : 1.02f), m_.elbowR);
    {
        const Vec3 foreAxis = c.wrist - c.elbow;
        const float foreL = maxf(foreAxis.length(), 1e-4f);
        const Vec3 uDown = foreAxis / foreL;
        const Vec3 uNorm = (Vec3(-sx, 0.0f, 0.0f) - uDown * (-sx * uDown.x)).normalizedOr(Vec3(-sx, 0.0f, 0.0f));
        const Vec3 uAcross = (uNorm.cross(uDown) * -sx).normalizedOr({0, 0, -1});
        const Vec3 rq = p - c.elbow;
        const float yL = rq.dot(uDown);
        const float proxOverlap = m_.elbowR * 0.25f;
        const float reachL = foreL + 0.012f;
        const float t = clampf(yL / foreL, 0.0f, 1.0f);
        const float flatT = smoothstepf(0.24f, 1.0f, t);
        const float swell = std::sin(clampf(t * 2.15f, 0.0f, kPi)) * (0.035f + 0.035f * m_.muscle);
        /* Match m_.elbowR at t=0 and join with a tight 5 mm fillet so smin never creates a bracelet bulge! */
        const float rN = lerpf(m_.elbowR, m_.wristR * 0.74f, flatT) * (1.0f + swell);
        const float rA = lerpf(m_.elbowR, m_.wristR * 1.08f, flatT) * (1.0f + swell * 0.7f);
        const float xN = rq.dot(uNorm) / maxf(rN, 1e-4f);
        const float zA = rq.dot(uAcross) / maxf(rA, 1e-4f);
        const float rad = (std::sqrt(xN * xN + zA * zA) - 1.0f) * minf(rN, rA);
        const float axial = (yL < -proxOverlap) ? (-proxOverlap - yL) : ((yL > reachL) ? (yL - reachL) : 0.0f);
        const float foreD = (axial > 0.0f)
            ? (std::sqrt(maxf(rad, 0.0f) * maxf(rad, 0.0f) + axial * axial) + minf(maxf(rad, axial), 0.0f))
            : rad;
        d = smin(d, foreD, 0.005f);
    }

    /* Deltoid - wraps the glenohumeral joint smoothly into the upper arm without a boxy pad. */
    const Vec3 deltoidCentre = c.shoulder + Vec3(sx * m_.deltoidR * (female ? 0.02f : 0.06f),
                                                 -m_.deltoidR * (female ? 0.66f : 0.56f), 0.0f);
    d = smin(d, blob(p, deltoidCentre,
                     Vec3(m_.deltoidR * (female ? 0.74f : 0.84f),
                          m_.deltoidR * (female ? 0.86f : 0.92f),
                          m_.deltoidR * (female ? 0.74f : 0.84f))), 0.026f);

    /* Biceps (anterior), triceps (posterior), brachioradialis (forearm mass). */
    const Vec3 upMid = c.shoulder + upDir * (m_.upperArmLen * 0.46f);
    if (m_.bicepBulge > 1e-4f) {
        d = smin(d, blob(p, upMid + Vec3(0, 0, -m_.upperArmR * 0.62f),
                         Vec3(m_.upperArmR * 0.62f, m_.upperArmLen * 0.24f, m_.upperArmR * 0.44f + m_.bicepBulge)), 0.020f);
    }
    if (m_.tricepBulge > 1e-4f) {
        d = smin(d, blob(p, c.shoulder + upDir * (m_.upperArmLen * 0.44f) + Vec3(0, 0, m_.upperArmR * 0.60f),
                         Vec3(m_.upperArmR * 0.60f, m_.upperArmLen * 0.26f, m_.upperArmR * 0.42f + m_.tricepBulge)), 0.022f);
    }
    if (m_.brachioradialisBulge > 1e-4f) {
        const Vec3 foreDir = (c.wrist - c.elbow).normalizedOr({0, -1, 0});
        d = smin(d, blob(p, c.elbow + foreDir * (m_.forearmLen * 0.26f) + Vec3(0, 0, -m_.forearmR * 0.55f),
                         Vec3(m_.forearmR * 0.62f, m_.forearmLen * 0.22f, m_.forearmR * 0.52f + m_.brachioradialisBulge)), 0.018f);
    }
    return d;
}

/* =======================================================================================
 * Legs
 * ======================================================================================= */
float BodyField::legChain(const Vec3& p, const Chain& c) const {
    const float sx = static_cast<float>(c.side);
    const bool female = (m_.sex == AF_SEX_FEMALE);
    float d = sdTaperedCapsule(p, c.hipJoint, c.knee, m_.thighRx * 1.02f, m_.kneeR * 0.96f);
    /* Tight knee fillet (10 mm instead of 30 mm) prevents smin from ballooning a ring around the knee. */
    d = smin(d, sdTaperedCapsule(p, c.knee, c.ankle, m_.calfRx * 0.96f, m_.ankleRx), 0.010f);

    const Vec3 thighDir = (c.knee - c.hipJoint).normalizedOr({0, -1, 0});
    const Vec3 kneeToAnkle = (c.ankle - c.knee).normalizedOr({0, -1, 0});
    const float legMerge = lerpf(0.034f, 0.022f, saturate(m_.muscle));

    /* Long sweeping trochanteric-to-thigh contour on feminine & curvy builds so waist -> hip ->
       outer thigh -> knee flows in one continuous classical S-curve without a hip bulb or knee step. */
    if (female || m_.build == AF_BUILD_CURVY) {
        const float rTop = m_.thighRx * 0.56f;
        const float rBot = m_.kneeR * 0.52f;
        const Vec3 outerTop(sx * maxf(m_.hip.rx * 0.93f - rTop, m_.legSeparation),
                            m_.y.hipY - 0.018f * m_.height,
                            m_.hip.rz * 0.02f);
        const Vec3 outerKnee = c.hipJoint + thighDir * (m_.thighLen * 0.86f)
                             - Vec3(sx * m_.kneeR * 0.12f, 0.0f, 0.0f);
        d = smin(d, sdTaperedCapsule(p, outerTop, outerKnee, rTop, rBot), 0.026f);
    }

    /* Quads (anterior), hamstrings (posterior), adductors (medial). */
    if (m_.quadBulge > 1e-4f) {
        const Vec3 radii(m_.thighRx * 0.62f, m_.thighLen * 0.30f, m_.thighRz * 0.46f + m_.quadBulge);
        d = smin(d, blob(p, c.hipJoint + thighDir * (m_.thighLen * 0.42f) + Vec3(0, 0, -m_.thighRz * 0.52f), radii), legMerge);
    }
    if (m_.hamstringBulge > 1e-4f) {
        const Vec3 radii(m_.thighRx * 0.58f, m_.thighLen * 0.26f, m_.thighRz * 0.44f + m_.hamstringBulge);
        d = smin(d, blob(p, c.hipJoint + thighDir * (m_.thighLen * 0.36f) + Vec3(0, 0, m_.thighRz * 0.48f), radii), legMerge);
    }
    if (m_.adductorBulge > 1e-4f) {
        const Vec3 radii(m_.thighRx * 0.46f, m_.thighLen * 0.28f, m_.thighRz * 0.42f);
        d = smin(d, blob(p, c.hipJoint + thighDir * (m_.thighLen * 0.34f) - Vec3(sx * m_.thighRx * 0.55f, 0, 0), radii), legMerge);
    }

    /* Knee: subtle patella front relief + shallow 1.5 mm popliteal flattening (no knee craters!). */
    d = smin(d, blob(p, c.knee + Vec3(0, m_.kneeR * 0.08f, -m_.kneeR * 0.46f),
                     Vec3(m_.kneeR * 0.56f, m_.kneeR * 0.70f, m_.kneeR * 0.38f)), 0.024f);
    {
        const float popliteal = sdEllipsoid(p - (c.knee + Vec3(0, 0, m_.kneeR * 1.14f)),
                                            Vec3(m_.kneeR * 0.46f, m_.kneeR * 0.58f, m_.kneeR * 0.24f));
        d = smax(d, -popliteal, 0.008f);
    }

    /* Gastrocnemius (two heads), soleus (low, wide), tibialis anterior. */
    if (m_.gastrocBulge > 1e-4f) {
        for (int h = 0; h < 2; ++h) {
            const float hx = (h == 0 ? 1.0f : -1.0f) * sx * m_.calfRx * 0.26f;
            const Vec3 radii(m_.calfRx * 0.44f, m_.shankLen * 0.24f, m_.calfRz * 0.42f + m_.gastrocBulge);
            d = smin(d, blob(p, c.knee + kneeToAnkle * (m_.shankLen * 0.30f) + Vec3(hx, 0, m_.calfRz * 0.52f), radii), 0.026f);
        }
    }
    if (m_.tibialisBulge > 1e-4f) {
        const Vec3 radii(m_.calfRx * 0.38f, m_.shankLen * 0.22f, m_.calfRz * 0.34f + m_.tibialisBulge);
        d = smin(d, blob(p, c.knee + kneeToAnkle * (m_.shankLen * 0.34f) + Vec3(-sx * m_.calfRx * 0.42f, 0, -m_.calfRz * 0.34f), radii), 0.022f);
    }
    /* Ankle bones: the visual tell of a real ankle. */
    for (int b = 0; b < 2; ++b) {
        const float bx = (b == 0 ? -1.0f : 1.0f) * m_.ankleRx * 0.78f;
        const float by = (b == 0 ? 0.012f : 0.006f);
        d = smin(d, blob(p, c.ankle + Vec3(bx, by, 0.004f),
                         Vec3(m_.ankleRx * 0.34f, m_.ankleRx * 0.34f, m_.ankleRx * 0.30f)), 0.014f);
    }
    /* Wrist cap for the foot domain. */
    d = smin(d, sdCapsule(p, c.ankle, c.ankle + (c.heel - c.ankle) * 0.35f, m_.ankleRx), 0.010f);
    return d;
}

/* =======================================================================================
 * Feet
 * ======================================================================================= */
/*
 * Where toe `i` (0 = big toe) starts and ends, in the foot's local frame: origin at the ankle,
 * toe-out already removed, forward = -Z, lateral = +side in X. One function, used by the foot
 * field and by the nail classifier, so the two cannot disagree.
 */
void BodyField::toeSegment(const Chain& c, int i, float ground, float ballZ, Vec3* from, Vec3* to) const {
    const float sx = static_cast<float>(c.side);
    /* Clinical metatarsal-to-toe splay so all 5 toes maintain open interdigital clefts at 4 mm
       extraction resolution rather than fusing into round balloon lobes. */
    static const float kAcross[5] = {-0.350f, -0.115f, 0.060f, 0.220f, 0.370f};   /* medial .. lateral */
    const float r = m_.toeRadius[i];
    const float x = sx * m_.footWidth * kAcross[i];
    const float splay = sx * m_.footWidth * ((i == 0) ? -0.018f : 0.016f * static_cast<float>(i - 1));
    /* The toe line slants back from the second toe to the little toe. */
    const float zStart = ballZ - m_.footLength * 0.036f + m_.footLength * 0.019f * static_cast<float>(i > 1 ? i - 1 : 0);
    *from = Vec3(x, ground + r * 0.86f, zStart + r * 0.35f);
    *to = Vec3(x + splay, ground + r * 0.78f, zStart - m_.toeLength[i] + r * 0.85f);
}

float BodyField::footShape(const Vec3& p, const Chain& c) const {
    {
        const float highest = c.ankle.y + 0.045f;
        if (p.y > highest + 0.04f) return p.y - highest;
    }
    const float sx = static_cast<float>(c.side);
    /*
     * The foot is built in a frame anchored at the ANKLE, with toe-out expressed as a yaw about
     * the vertical through that point, so each foot stays under its own leg. Every lateral offset
     * below is relative to the ankle.
     */
    const Vec3 q = footLocal(p, c);
    const Vec3 heelL = c.heelL;
    const Vec3 ballL = c.ballL;

    const float L = m_.footLength, W = m_.footWidth, Hf = m_.footHeight;
    /* `ground` is the contact plane, ankle-relative. Every primitive is placed by its lowest
       point, and the sole is flattened onto this plane at the end. */
    const float soleGap = 0.002f;
    const float ground = footGround(c) + soleGap;
    const float ballZ = ballL.z;

    float d = sdEllipsoid(q - Vec3(0.0f, ground + Hf * 0.42f, heelL.z),
                          Vec3(W * 0.32f, Hf * 0.45f, L * 0.102f));
    {
        /* Instep: a low, wide ridge from the front of the ankle to the ball. */
        const float wide = 1.42f;
        const Vec3 qs(q.x / wide, q.y, q.z);
        const Vec3 a(0.0f, ground + Hf * 0.58f, -L * 0.03f);
        const Vec3 b(sx * 0.004f / wide, ground + Hf * 0.28f, ballZ + L * 0.025f);
        d = smin(d, sdTaperedCapsule(qs, a, b, Hf * 0.35f, Hf * 0.25f), 0.020f);
    }
    /* Forefoot: the metatarsal ball, stopping slightly behind the interdigital toe web line. */
    d = smin(d, sdEllipsoid(q - Vec3(sx * W * 0.025f, ground + Hf * 0.25f, ballZ + L * 0.042f),
                            Vec3(W * 0.47f, Hf * 0.27f, L * 0.112f)), 0.018f);
    /* Outer border: on the ground from the heel to the fifth metatarsal. */
    d = smin(d, sdCapsule(q, Vec3(sx * W * 0.20f, ground + Hf * 0.16f, heelL.z * 0.5f),
                          Vec3(sx * W * 0.30f, ground + Hf * 0.15f, ballZ + L * 0.035f), Hf * 0.16f), 0.018f);
    /* Longitudinal arch: carved on the inner side only, between heel and ball. */
    {
        const float arch = sdEllipsoid(q - Vec3(-sx * W * 0.36f, ground - Hf * 0.02f,
                                                (heelL.z + ballZ) * 0.5f + L * 0.01f),
                                       Vec3(W * 0.30f, Hf * 0.30f, L * 0.17f));
        d = smax(d, -arch, 0.014f);
    }

    /* Toes: oval-flattened cross-sections (wider than tall) joined by hard minimum so adjacent
       toes stay distinct rather than swelling into spherical bubbles. */
    float toes = 1e9f;
    for (int i = 0; i < 5; ++i) {
        Vec3 from, to;
        toeSegment(c, i, ground, ballZ, &from, &to);
        const float tr = m_.toeRadius[i];
        const Vec3 qFlat(q.x, ground + (q.y - ground) / 0.84f, q.z);
        const Vec3 fromF(from.x, ground + (from.y - ground) / 0.84f, from.z);
        const Vec3 toF(to.x, ground + (to.y - ground) / 0.84f, to.z);
        float t = sdTaperedCapsule(qFlat, fromF, toF, tr * 1.02f, tr * 0.90f) * 0.84f;
        /* Subtle flat nail plate on top of the distal toe phalanx. */
        t = smin(t, blob(q, to + Vec3(0.0f, tr * 0.60f, tr * 0.08f),
                         Vec3(tr * 0.52f, tr * 0.18f, tr * 0.48f)), 0.0012f);
        toes = minf(toes, t);
    }
    d = smin(d, toes, 0.005f);

    /* Ankle stump, plus subtle medial & lateral malleoli landmarks. */
    d = smin(d, sdCapsule(q, Vec3(0, -0.025f, 0.0f), Vec3(0, 0.025f, 0.002f), m_.ankleRx * 1.00f), 0.015f);

    /* Flatten the sole onto the contact plane. */
    d = smax(d, ground - q.y, 0.004f);
    return d;
}

/* =======================================================================================
 * Hands
 * ======================================================================================= */
float BodyField::handShape(const Vec3& p, const Chain& c) const {
    const Vec3 q = p - c.palmCentre;
    {
        const float maxHandR = m_.handLength * 0.78f + m_.palmWidth * 0.65f;
        const float cutR = maxHandR + 0.04f;
        const float r2 = q.lengthSq();
        if (r2 > cutR * cutR) return std::sqrt(r2) - maxHandR;
    }
    const float sx = static_cast<float>(c.side);
    const Vec3 dirDown = (c.wrist - c.elbow).normalizedOr({0, -1, 0});
    const Vec3 palmNormal = (Vec3(-sx, 0.0f, 0.0f) - dirDown * (-sx * dirDown.x)).normalizedOr(Vec3(-sx, 0.0f, 0.0f));
    /* Same frame as the chain: `across` points from the little finger to the thumb (forward). */
    const Vec3 across = (palmNormal.cross(dirDown) * -sx).normalizedOr({0, 0, -1});

    /*
     * Metacarpal palm slab: outer breadth matches m_.palmWidth (~75 mm female, ~87 mm male) at
     * the MCP heads and tapers cleanly to the elliptical wrist (~51.5 mm female) at the heel,
     * with outer dorsopalmar thickness matching m_.palmThickness (~23 mm female).
     */
    const float alongDown = q.dot(dirDown);
    const float alongAcross = q.dot(across);
    const float alongNormal = q.dot(palmNormal);
    const float halfLen = m_.handLength * 0.235f;
    const float edge = m_.palmThickness * 0.40f;
    const float palmT = saturate((alongDown + halfLen) / maxf(2.0f * halfLen, 1e-4f));
    const float halfBreadth = lerpf(m_.wristR * 1.10f, m_.palmWidth * 0.50f, palmT);
    float d = sdRoundBox(Vec3(alongAcross, alongDown, alongNormal),
                         Vec3(maxf(halfBreadth - edge, 1e-4f), maxf(halfLen - edge * 0.45f, 1e-4f),
                              maxf(m_.palmThickness * 0.50f - edge, 1e-4f)),
                         edge);
    /* Embedded thenar (radial-palmar) & hypothenar (ulnar-palmar) muscle pads tucked strictly
       inside the metacarpal silhouette so they add organic palmar contour without bloating palm width. */
    d = smin(d, blob(Vec3(alongAcross, alongDown, alongNormal),
                     Vec3(m_.palmWidth * 0.22f, -m_.handLength * 0.05f, m_.palmThickness * 0.18f),
                     Vec3(m_.palmWidth * 0.22f, m_.handLength * 0.13f, m_.palmThickness * 0.34f)), 0.007f);
    d = smin(d, blob(Vec3(alongAcross, alongDown, alongNormal),
                     Vec3(-m_.palmWidth * 0.25f, -m_.handLength * 0.04f, m_.palmThickness * 0.14f),
                     Vec3(m_.palmWidth * 0.16f, m_.handLength * 0.12f, m_.palmThickness * 0.28f)), 0.006f);

    /* Tight carpal heel flush with the elliptical forearm wrist (zero step or dorsal lump). */
    {
        const Vec3 carpalC = c.wrist + dirDown * (m_.handLength * 0.05f);
        const Vec3 cq = p - carpalC;
        const Vec3 carpalLocal(cq.dot(across), cq.dot(dirDown), cq.dot(palmNormal));
        d = smin(d, sdEllipsoid(carpalLocal,
                                Vec3(m_.wristR * 1.08f, m_.handLength * 0.12f, m_.wristR * 0.76f)), 0.006f);
    }

    /* Subtle central palmar hollow. */
    {
        const float palmarCup = sdEllipsoid(Vec3(alongAcross, alongDown - halfLen * 0.10f, alongNormal - m_.palmThickness * 0.52f),
                                            Vec3(m_.palmWidth * 0.22f, halfLen * 0.50f, m_.palmThickness * 0.18f));
        d = smax(d, -palmarCup, 0.006f);
    }

    /* Oval-sectioned phalanx helper: real human digits are wider radioulnarly than dorsopalmarly
       (~1.15:1 at proximal shaft, flattening to ~1.25:1 at the distal nailbed/pulp). */
    auto sdOvalPhalanx = [&](const Vec3& a, const Vec3& b, float rW0, float rW1, float dRatio0, float dRatio1) -> float {
        const Vec3 ab = b - a;
        const float segL = maxf(ab.length(), 1e-5f);
        const Vec3 uAxis = ab / segL;
        const Vec3 uDors = (-palmNormal - uAxis * (-palmNormal).dot(uAxis)).normalizedOr(-palmNormal);
        const Vec3 uLat = uAxis.cross(uDors).normalizedOr(across);
        const Vec3 pa = p - a;
        const float yS = clampf(pa.dot(uAxis) / segL, 0.0f, 1.0f);
        const float rW = lerpf(rW0, rW1, yS);
        const float rD = rW * lerpf(dRatio0, dRatio1, yS);
        const Vec3 closest = a + ab * yS;
        const Vec3 diff = p - closest;
        const float lx = diff.dot(uLat) / maxf(rW, 1e-4f);
        const float lz = diff.dot(uDors) / maxf(rD, 1e-4f);
        const float la = diff.dot(uAxis) / maxf(rW * 0.92f, 1e-4f);
        return (std::sqrt(lx * lx + lz * lz + la * la) - 1.0f) * minf(rW, rD);
    };

    /*
     * Five sleek, oval-sectioned digits joined across fingers with a hard minimum (`minf`) so
     * neighbouring digits never web together, without spherical joint beads that previously turned
     * fingers into 25 mm strings of peanuts.
     */
    float fingers = 1e9f;
    for (int i = 0; i < 5; ++i) {
        const Vec3 j0 = c.fingerKnuckle[i];
        const Vec3 j1 = c.fingerJoints[i][0];
        const Vec3 j2 = c.fingerJoints[i][1];
        const Vec3 j3 = c.fingerJoints[i][2];
        const bool thumb = (i == 0);
        const float baseR = maxf(m_.fingerRadius[i], 0.0046f);
        const float r0 = baseR * (thumb ? 1.08f : 1.00f);
        const float r1 = baseR * (thumb ? 0.96f : 0.91f);
        const float r2 = baseR * (thumb ? 0.90f : 0.83f);
        const float r3 = maxf(baseR * (thumb ? 0.84f : 0.75f), 0.0038f);
        const Vec3 tipAxis = (j3 - j2).normalizedOr(dirDown);
        /* Extend distal pad slightly past the bone endpoint so c.fingerTip[i] sits well inside. */
        const Vec3 padEnd = j3 + tipAxis * (r3 * 0.26f);

        float f = sdOvalPhalanx(j0, j1, r0, r1, thumb ? 0.90f : 0.88f, 0.85f);
        f = smin(f, sdOvalPhalanx(j1, j2, r1, r2, 0.85f, 0.82f), 0.0014f);
        f = smin(f, sdOvalPhalanx(j2, padEnd, r2, r3, 0.82f, 0.77f), 0.0012f);

        /* Subtle dorsal knuckle eminence at MCP & PIP only on the back of the hand (never lateral!). */
        if (!thumb) {
            f = smin(f, blob(p, j0 - palmNormal * (r0 * 0.25f), Vec3(r0 * 0.78f, r0 * 0.78f, r0 * 0.78f)), 0.0020f);
        }
        /* Flat keratin nail plate nestled onto the dorsal distal phalanx. */
        f = smin(f, blob(p, j3 - palmNormal * (r3 * 0.56f) - tipAxis * (r3 * 0.12f),
                         Vec3(r3 * 0.48f, r3 * 0.48f, r3 * 0.48f) * 0.80f +
                         tipAxis.abs() * (r3 * 0.26f)), 0.0010f);
        fingers = minf(fingers, f);
    }
    d = smin(d, fingers, 0.0038f);

    /* Scallop the three interdigital web spaces (Index-Middle, Middle-Ring, Ring-Little) cleanly
       distal to the palmar digital crease (~24% of proximal phalanx) so the palm slab never creeps
       between proximal phalanges as webbing. */
    for (int i = 1; i < 4; ++i) {
        const Vec3 wA = c.fingerKnuckle[i].lerp(c.fingerJoints[i][0], 0.34f);
        const Vec3 wB = c.fingerKnuckle[i + 1].lerp(c.fingerJoints[i + 1][0], 0.34f);
        const Vec3 webMid = (wA + wB) * 0.5f;
        const Vec3 webEnd = webMid + dirDown * (m_.handLength * 0.22f);
        const float cleftHalf = maxf((wA - wB).length() * 0.5f - (m_.fingerRadius[i] + m_.fingerRadius[i + 1]) * 0.49f, 0.0024f);
        const float cleft = sdCapsule(p, webMid, webEnd, cleftHalf);
        /* Protect individual finger shafts while carving any residual palmar bridge in the cleft. */
        const float keepDigits = fingers;
        if (keepDigits > 0.0004f) {
            d = smax(d, -cleft, 0.0018f);
        }
    }
    return d;
}

/* =======================================================================================
 * Head and face
 * ======================================================================================= */
/* ==========================================================================================
 * Facial sub-shapes.
 *
 * Everything below is shared: headShape() unions them into the head surface and
 * classifyRegion() asks the same functions which material a surface point belongs to. The head
 * is otherwise one smooth mass, and the difference between "a face" and "a face with a mouth" is
 * entirely about what is carved out of it and what sits inside the cavity.
 * ========================================================================================== */

Vec3 BodyField::archCentre() const {
    /*
     * One anchor for the whole mouth. The dental arch, the oral cavity, the aperture and the
     * classifier are all expressed in terms of this point, because the first version of this code
     * placed the teeth from one formula and the void they live in from another, and the two ended
     * up 7 mm apart: every tooth was buried in the cheek and the mouth contained no geometry at
     * all. Anything that has to agree is derived from here, once.
     */
    const Vec3 m = mouthCentre_;
    const float archRz = m_.head.rz * 0.30f;
    const float band = m_.lipWidth * 0.15f;
    return Vec3(m.x, m.y, m.z + 0.002f + archRz + band + 0.003f);
}

float BodyField::lipsOutline(const Vec3& p) const {
    /* Negative inside the outline of the lips, wrapped backward along the dental arch so the
       vermilion border follows the curved maxilla cleanly to the oral commissures with zero skin
       gap between upper and lower vermilion. */
    const float lw = m_.lipWidth;
    const float dx = p.x - mouthCentre_.x;
    const float archZ = (dx * dx) / maxf(2.0f * m_.head.rz * 0.55f, 1e-3f);
    if (std::fabs(p.z - (mouthCentre_.z + archZ)) > 0.016f) return 1.0f;
    const float full = 1.0f + 0.40f * m_.face[AF_FACE_LIP_FULLNESS];
    const float upThick = lw * (m_.sex == AF_SEX_FEMALE ? 0.112f : 0.092f) * full;
    const float loThick = lw * (m_.sex == AF_SEX_FEMALE ? 0.142f : 0.116f) * full;
    const float dy = p.y - mouthCentre_.y;
    const auto ellipse = [](float x, float y, float rx, float ry) {
        return (std::sqrt((x / rx) * (x / rx) + (y / ry) * (y / ry)) - 1.0f) * minf(rx, ry);
    };
    float upper = ellipse(dx, dy - upThick * 0.60f, lw * 0.50f, upThick * 1.08f);
    const float notchY = dy - upThick * 2.15f;
    upper = maxf(upper, upThick * 0.68f - std::sqrt(dx * dx + notchY * notchY));
    const float lower = ellipse(dx, dy + loThick * 0.58f, lw * 0.46f, loThick * 1.08f);
    return minf(upper, lower);
}

float BodyField::lipsShape(const Vec3& p) const {
    const float lw = m_.lipWidth;
    const Vec3 m = mouthCentre_;
    const float full = 1.0f + 0.40f * m_.face[AF_FACE_LIP_FULLNESS];
    const float upThick = lw * (m_.sex == AF_SEX_FEMALE ? 0.112f : 0.092f) * full;
    const float loThick = lw * (m_.sex == AF_SEX_FEMALE ? 0.142f : 0.116f) * full;
    const float deep = 1.0f + 0.25f * (full - 1.0f);
    /* Curve vermilion backward around the dental cylinder so lip corners tuck into the cheeks. */
    const float dx = p.x - m.x;
    const float archZ = (dx * dx) / maxf(2.0f * m_.head.rz * 0.55f, 1e-3f);
    Vec3 q = p;
    q.z -= archZ;
    float upper = sdEllipsoid(q - Vec3(m.x, m.y + upThick * 0.66f, m.z + lw * 0.040f),
                              Vec3(lw * 0.50f, upThick * 0.92f, lw * 0.155f * deep));
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        upper = smin(upper, blob(q, Vec3(m.x + sx * lw * 0.125f, m.y + upThick * 0.90f, m.z + lw * 0.020f),
                                 Vec3(lw * 0.105f, upThick * 0.40f, lw * 0.110f * deep)), 0.0030f);
    }
    const float lower = sdEllipsoid(q - Vec3(m.x, m.y - loThick * 0.66f, m.z + lw * 0.050f),
                                    Vec3(lw * 0.46f, loThick * 0.92f, lw * 0.170f * deep));
    return minf(upper, lower);
}

float BodyField::mouthAperture(const Vec3& p) const {
    /*
     * The opening itself: a 40 mm wide, 2.6 mm tall slot cut clean through the front wall of the
     * lips. This is what turns the vertical gap between the vermilion envelopes into a real hole
     * rather than a hidden pocket, and it is why the upper and lower lips read as separate forms
     * with a line between them: everything above the slot is the upper lip, everything below is
     * the lower lip, and the slot is the dark interior.
     */
    const Vec3 m = mouthCentre_;
    const float lw = m_.lipWidth;
    /*
     * Depth is 25% of the head's front-to-back radius, which puts the slot's leading face a few
     * millimetres in FRONT of the lip surface. That is deliberate and load-bearing: at 16% the slot
     * stopped short of the skin, the mouth was a closed pocket with a smooth face over it, and the
     * avatar had no mouth line at all. The slot must break the surface; everything above and below
     * it is then the upper and lower lip by construction.
     */
    const Vec3 c(m.x, m.y, m.z + 0.004f);
    const float halfH = (apparel_.mouthMode >= 2) ? maxf(0.0072f, lw * 0.155f)
                      : (apparel_.mouthMode == 1) ? maxf(0.0052f, lw * 0.110f)
                                                  : lw * 0.012f;
    const float halfW = (apparel_.mouthMode >= 2) ? (m_.mouthWidth * 0.44f)
                                                  : (m_.mouthWidth * 0.41f);
    return sdRoundBox(p - c, Vec3(halfW, halfH, m_.head.rz * 0.28f), 0.0012f);
}

float BodyField::oralCavity(const Vec3& p) const {
    /*
     * The void behind the aperture, sized to CONTAIN the dental arch and the tongue with a small
     * clearance. An elliptical column in the horizontal plane, clipped vertically to a quarter of
     * the face height.
     *
     * The ellipse is not a stylistic choice. A box would have a flat front face, and a flat face
     * at the lip plane is 3-7 mm in front of the skin at the corners of the mouth (the head curves
     * away, the box does not), so the carve would punch holes in the cheeks. An ellipse whose
     * front is tangent to the arch retreats with x exactly as the cheek does, and never breaks the
     * surface except through the aperture.
     */
    const Vec3 c = archCentre();
    const float h = m_.y.eyeY - m_.y.chinY;
    const float archRx = m_.mouthWidth * 0.46f;
    const float archRz = m_.head.rz * 0.30f;
    const float band = m_.lipWidth * 0.15f;
    const float rx = archRx + band + 0.004f;
    const float rz = archRz + band + 0.006f;
    const float ex = (p.x - c.x) / rx;
    const float ez = (p.z - c.z) / rz;
    float cavity = (std::sqrt(ex * ex + ez * ez) - 1.0f) * minf(rx, rz);
    cavity = smax(cavity, std::fabs(p.y - c.y) - h * 0.125f, 0.004f);
    return cavity;
}

float BodyField::teethShape(const Vec3& p) const {
    /*
     * Dental arches: an elliptical band in the horizontal plane, closed at the front and open at
     * the back (a horseshoe), split at the occlusal plane into an upper and a lower arch.
     *
     * The band is the tooth row plus the alveolar bone around it; the split at the lip line is
     * where the incisal edges meet. Everything above the split and inside the band is the upper
     * arch: crowns in the lowest 6 mm, gums above them, roots disappearing into the maxilla. Same
     * mirrored below. The result is one connected shell per arch, closing on itself inside the
     * bone, which is what a skull actually looks like and what a watertight mesh needs.
     */
    const Vec3 c = archCentre();
    const float archRx = m_.mouthWidth * 0.46f;
    const float archRz = m_.head.rz * 0.30f;
    const float band = m_.lipWidth * 0.15f;
    const float crownH = (m_.y.eyeY - m_.y.chinY) * 0.052f;
    const float gumH = crownH * 1.7f;

    const float ex = (p.x - c.x) / archRx;
    const float ez = (p.z - c.z) / archRz;
    const float radial = (std::sqrt(ex * ex + ez * ez) - 1.0f) * minf(archRx, archRz);
    float arch = std::fabs(radial) - band;
    arch = smax(arch, p.z - (c.z + archRz * 0.45f), 0.002f);      /* open the back */

    /* At rest the teeth do not touch: there is a gap of a few millimetres behind the closed
       lips. Without it the incisal edges met exactly on the lip line and showed through the
       mouth opening as a white stripe. */
    const float restGap = (apparel_.mouthMode >= 2) ? (crownH * 0.85f) : (crownH * 0.45f);
    float upper = smax(arch, (c.y + restGap) - p.y, 0.0015f);
    upper = smax(upper, p.y - (c.y + crownH + gumH), 0.0025f);
    /* Optional sculpted bilateral upper canine fangs (delicate vampire / succubus canines). */
    if (apparel_.fangs || apparel_.mouthMode == 1 || apparel_.mouthMode == 3) {
        const float fangX = archRx * 0.56f;
        const float fangZ = c.z - archRz * 0.83f;
        const float fangBaseY = c.y + restGap + crownH * 0.45f;
        const float fangTipY = c.y - crownH * 0.65f;
        const float rBase = maxf(0.0032f, crownH * 0.52f);
        const float rTip = maxf(0.0011f, crownH * 0.18f);
        for (int side = -1; side <= 1; side += 2) {
            const Vec3 basePt(c.x + static_cast<float>(side) * fangX, fangBaseY, fangZ);
            const Vec3 tipPt(c.x + static_cast<float>(side) * (fangX * 1.02f), fangTipY, fangZ - 0.0010f);
            upper = smin(upper, sdTaperedCapsule(p, basePt, tipPt, rBase, rTip), 0.0012f);
        }
    }
    float lower = smax(arch, p.y - (c.y - restGap), 0.0015f);
    lower = smax(lower, (c.y - crownH - gumH) - p.y, 0.0025f);
    /* Matching sculpted bilateral lower canine fangs so wide feral snarls flash all 4 fangs! */
    if (apparel_.fangs || apparel_.mouthMode == 1 || apparel_.mouthMode == 3) {
        const float lFangX = archRx * 0.49f;
        const float lFangZ = c.z - archRz * 0.80f;
        const float lFangBaseY = c.y - restGap - crownH * 0.40f;
        const float lFangTipY = c.y + crownH * 0.36f;
        const float rBase = maxf(0.0028f, crownH * 0.44f);
        const float rTip = maxf(0.0010f, crownH * 0.16f);
        for (int side = -1; side <= 1; side += 2) {
            const Vec3 basePt(c.x + static_cast<float>(side) * lFangX, lFangBaseY, lFangZ);
            const Vec3 tipPt(c.x + static_cast<float>(side) * (lFangX * 1.02f), lFangTipY, lFangZ - 0.0008f);
            lower = smin(lower, sdTaperedCapsule(p, basePt, tipPt, rBase, rTip), 0.0012f);
        }
    }
    return minf(upper, lower);
}

float BodyField::tongueShape(const Vec3& p) const {
    const Vec3 m = mouthCentre_;
    const float h = m_.y.eyeY - m_.y.chinY;
    const float openLift = (apparel_.mouthMode >= 2) ? 0.0022f : 0.0f;
    const float openFwd = (apparel_.mouthMode >= 2) ? -0.0045f : 0.0f;
    const Vec3 c(m.x, m.y - h * 0.045f + openLift, m.z + m_.head.rz * 0.30f + openFwd);
    float t = sdEllipsoid(p - c, Vec3(m_.mouthWidth * 0.33f, h * 0.030f, m_.head.rz * 0.30f));
    /* Tip, angled up towards the back of the upper incisors. */
    t = smin(t, blob(p, c + Vec3(0.0f, h * 0.012f + openLift * 0.5f, -m_.head.rz * 0.28f + openFwd * 0.5f),
                     Vec3(m_.mouthWidth * 0.20f, h * 0.016f, m_.head.rz * 0.12f)), 0.004f);
    return t;
}

float BodyField::eyeballShape(const Vec3& p, int side) const {
    /*
     * Sclera sphere plus a corneal bulge on the front. The bulge matters for more than looks: the
     * renderer refracts through the cornea, and without a protruding anterior surface there is no
     * refraction volume to sample, only a flat disc painted with an iris.
     */
    const int idx = (side > 0) ? 0 : 1;
    const Vec3 e = eyeCentre_[static_cast<size_t>(idx)];
    const float r = m_.eyeRadius;
    /* The socket ceiling used to sit at the eyeball centre; lifting it by a fifth of the radius
       gives the lid a place to close onto and stops the sclera from being sliced flat on top. */
    float eyeball = (p - e).length() - r;
    /* The cornea: a dome over the iris, about half the globe's radius across and rising a little
       over a millimetre from it. It was an ellipsoid three quarters of the radius wide, pushed far
       enough forward to stand in front of the lids - a bead, not an eye. */
    const Vec3 corneaCentre = e + Vec3(0.0f, 0.0f, -r * 0.80f);
    eyeball = smin(eyeball, sdEllipsoid(p - corneaCentre, Vec3(r * 0.50f, r * 0.50f, r * 0.29f)), 0.004f);
    return eyeball;
}

float BodyField::eyeOpening(const Vec3& p, int side) const {
    return eyeOpening(p, side, nullptr);
}

float BodyField::eyeOpening(const Vec3& p, int side, bool* upperLid) const {
    /*
     * The opening between the lids, seen from the front: a lens with pointed corners. The line
     * between the corners lies a little below the centre of the eye and tilts up towards the
     * outside; the upper lid arches over it more than the lower lid sags under it, so the upper
     * lid covers the top of the iris and the lower lid just meets its bottom edge - which is how a
     * relaxed eye looks. (It was an ellipse a third of the radius high: a slot, with round ends.)
     *
     * faceFeatures() cuts this through the lids, and the classifier accepts a point as "eyeball"
     * only inside it - so the lid margin, which lies within the classifier's tolerance of the
     * globe, is skin and not sclera.
     */
    const int idx = (side > 0) ? 0 : 1;
    const float sx = (side > 0) ? 1.0f : -1.0f;
    const bool female = (m_.sex == AF_SEX_FEMALE);
    const Vec3 e = eyeCentre_[static_cast<size_t>(idx)];
    const float r = m_.eyeRadius;
    const float lid = r * kLidThickness;
    const Vec3 q = p - (e + Vec3(sx * r * 0.04f, -r * 0.08f, -(r + lid) * 0.98f));
    /* af_spec.face: the tilt of the line between the corners (5 degrees either way) and the
       height of the opening (three tenths either way). */
    const float slant = radians((female ? 6.5f : 3.0f) + 5.0f * m_.face[AF_FACE_EYE_TILT]) * sx;
    const Vec3 qr(q.x * std::cos(slant) + q.y * std::sin(slant),
                  -q.x * std::sin(slant) + q.y * std::cos(slant), q.z);
    const float halfWidth = r * (female ? 1.22f : 1.16f);
    const float rise = ((qr.y >= 0.0f)
                            ? r * (female ? 0.49f : 0.44f)
                            : r * (female ? 0.34f : 0.31f))
                     * (1.0f + 0.30f * m_.face[AF_FACE_EYE_OPENNESS]);
    if (upperLid) *upperLid = (qr.y >= 0.0f);
    const float u = qr.x / halfWidth;
    /* |y| - rise * (1 - u^2), divided by the length of its gradient to approximate a distance. */
    const float slope = 2.0f * rise * std::fabs(u) / halfWidth;
    const float lens = (std::fabs(qr.y) - rise * (1.0f - u * u)) / std::sqrt(1.0f + slope * slope);
    const float depth = std::fabs(qr.z) - r * 0.68f;
    return maxf(lens, depth);
}

float BodyField::browShape(const Vec3& p) const {
    /*
     * Eyebrows: an arched band above each eye, thick at the nose end and tapering to a point at
     * the temple, a little higher and finer on female faces.
     *
     * The band is defined as seen from the front - a distance in X and Y only - and applies to the
     * front of the face. It used to be a pair of capsules at fixed positions in space, so whether a
     * brow showed depended on where the surface of the forehead happened to be: any change to the
     * skull buried half of each brow or left it standing off the face.
     *
     * Negative inside the band. faceFeatures() raises the skin by this band and the classifier
     * paints it, so the two cannot disagree.
     */
    if (p.z > -m_.head.rz * 0.40f) return 1.0f;
    const float r = m_.eyeRadius;
    const bool female = (m_.sex == AF_SEX_FEMALE);
    const float lift = female ? 1.10f : 1.0f;
    const float weight = female ? 0.85f : 1.0f;
    const Vec3 q(p.x, p.y, 0.0f);
    float band = 1e9f;
    for (int side = 0; side < 2; ++side) {
        const float sx = (side == 0) ? 1.0f : -1.0f;
        const Vec3 e = eyeCentre_[static_cast<size_t>(side)];
        const Vec3 inner(e.x - sx * r * 1.00f, e.y + r * 1.26f * lift, 0.0f);
        const Vec3 peak(e.x + sx * r * 0.62f, e.y + r * 1.50f * lift, 0.0f);
        const Vec3 outer(e.x + sx * r * 1.80f, e.y + r * 1.22f * lift, 0.0f);
        band = minf(band, sdTaperedCapsule(q, inner, peak, r * 0.25f * weight, r * 0.20f * weight));
        band = minf(band, sdTaperedCapsule(q, peak, outer, r * 0.20f * weight, r * 0.06f * weight));
    }
    return band;
}

float BodyField::skull(const Vec3& p) const {
    const float headH = m_.y.crownY - m_.y.chinY;
    const float headC = (m_.y.crownY + m_.y.chinY) * 0.5f;
    const bool female = (m_.sex == AF_SEX_FEMALE);
    const float zFront = -m_.head.rz * 0.98f;

    /*
     * The head is two masses, the way a head is drawn: the brain case, and the face hung from its
     * front, tapering to the chin. Everything else is a small addition to those two.
     *
     * The previous construction was one ellipsoid with a dozen landmark blobs and four carved
     * hollows (temples and cheeks). On a lean build every hollow was cut at full depth, and the
     * jaw-angle blobs sat on the cheeks in front of the ears, so the result was a skull with
     * lumps rather than a face.
     *
     * Brain case: its top is exactly crownY, because the crown is the stature landmark.
     */
    const Vec3 cranC(0.0f, headC + headH * 0.085f, m_.head.rz * 0.10f);
    float d = sdEllipsoid(p - cranC, Vec3(m_.head.rx * 1.03f, headH * 0.415f, m_.head.rz * 1.00f));
    /* Occiput. */
    d = smin(d, blob(p, {0.0f, headC - headH * 0.04f, m_.head.rz * 0.80f},
                     Vec3(m_.head.rx * 0.80f, headH * 0.20f, m_.head.rz * 0.34f)), 0.030f);

    /* Face mass: brow to chin, widest at the cheekbones, tapering smoothly into a lush soft oval
       lower face on feminine builds and a chiselled jaw on masculine builds (zero gaunt hollow pinch!). */
    const Vec3 faceC(0.0f, m_.y.chinY + headH * 0.45f, -m_.head.rz * 0.20f);
    {
        Vec3 q = p - faceC;
        const float ry = headH * 0.445f;
        const float jawF = m_.face[AF_FACE_JAW_WIDTH];
        const float cheekF = m_.face[AF_FACE_CHEEKBONES];
        const float narrowing = lerpf(1.0f, (female ? 0.83f : 0.90f) + 0.070f * jawF, smoothstepf(0.0f, 1.0f, -q.y / ry));
        q.x /= narrowing;
        d = smin(d, sdEllipsoid(q, Vec3(m_.head.rx * ((female ? 0.87f : 0.91f) + 0.026f * cheekF), ry, m_.head.rz * 0.79f)), 0.032f);
    }
    /* Rounded chin and full mandibular soft-tissue arch back to the gonial angle: prevents both
       a hollow sunken lower cheek AND a pointy protruding chin knob. */
    d = smin(d, blob(p, chin_, Vec3(m_.head.rx * (female ? 0.21f : 0.28f) * (1.0f + 0.18f * m_.face[AF_FACE_JAW_WIDTH]),
                                    headH * (female ? 0.068f : 0.072f), m_.head.rz * 0.20f)), 0.022f);
    for (int s = 0; s < 2; ++s) {
        const float sx = (s == 0) ? 1.0f : -1.0f;
        const Vec3 chinSide(sx * m_.head.rx * (female ? 0.18f : 0.24f), m_.y.chinY + headH * 0.080f, zFront * 0.72f);
        d = smin(d, sdTaperedCapsule(p, chinSide, jawCorner_[s], headH * (female ? 0.052f : 0.062f),
                                     headH * (female ? 0.056f : 0.066f)), 0.026f);
        {
            const float cheekF = m_.face[AF_FACE_CHEEKBONES];
            const float grow = 1.0f + 0.18f * cheekF;
            /* Tucked malar-to-lower-cheek cushion inside the oval silhouette (zero outer lump!). */
            const Vec3 malarTop(sx * m_.head.rx * (0.48f + 0.030f * cheekF),
                                m_.y.eyeY - headH * 0.110f,
                                zFront * (0.64f + 0.022f * cheekF));
            const Vec3 buccalLow(sx * m_.head.rx * (female ? 0.36f : 0.42f),
                                 m_.y.chinY + headH * 0.17f,
                                 zFront * 0.66f);
            d = smin(d, sdTaperedCapsule(p, malarTop, buccalLow,
                                         headH * 0.058f * grow,
                                         headH * (female ? 0.056f : 0.062f)), 0.024f);
        }
    }
    /* Gentle submental tuck behind the jaw without pinching the front of the chin. */
    {
        const Vec3 submentalC(0.0f, m_.y.chinY - headH * 0.045f, zFront * 0.34f);
        const float subHollow = sdEllipsoid(p - submentalC,
                                            Vec3(m_.jaw.rx * 0.50f, headH * 0.042f, m_.head.rz * 0.26f));
        d = smax(d, -subHollow, 0.012f);
    }
    /* Brow ridge: sleek feminine supraorbital contour vs stronger masculine brow bar. */
    {
        const float amp = female ? 0.38f : 1.0f;
        d = smin(d, sdCapsule(p, {-m_.head.rx * 0.54f, browRidge_.y, browRidge_.z + m_.head.rz * 0.115f},
                              {m_.head.rx * 0.54f, browRidge_.y, browRidge_.z + m_.head.rz * 0.115f},
                              m_.head.rz * 0.088f * (0.72f + 0.28f * amp)), 0.022f);
    }
    /* Ears: tucked anatomically behind the jaw plane so they frame the head cleanly from the front. */
    for (int s = 0; s < 2; ++s) {
        const float sx = (s == 0) ? 1.0f : -1.0f;
        const Vec3 e = earCentre_[s];
        const float tilt = radians(7.5f) * sx;
        const Vec3 rq(p.x - e.x, p.y - e.y, p.z - e.z);
        const float rx = rq.x * std::cos(tilt) - rq.y * std::sin(tilt);
        const float ry = rq.x * std::sin(tilt) + rq.y * std::cos(tilt);
        const Vec3 er(rx, ry, rq.z);
        float ear = sdEllipsoid(er, Vec3(m_.head.rx * 0.078f, m_.earLength * 0.48f, m_.head.rz * 0.24f));
        ear = smax(ear, -sdEllipsoid(er - Vec3(sx * m_.head.rx * 0.062f, 0, -m_.head.rz * 0.02f),
                                     Vec3(m_.head.rx * 0.038f, m_.earLength * 0.28f, m_.head.rz * 0.14f)), 0.005f);
        ear = smin(ear, blob(er, Vec3(sx * m_.head.rx * 0.028f, -m_.earLength * 0.06f, -m_.head.rz * 0.11f),
                             Vec3(m_.head.rx * 0.024f, m_.earLength * 0.10f, m_.head.rz * 0.055f)), 0.004f);
        d = smin(d, ear, 0.008f);
    }
    return d;
}

float BodyField::faceFeatures(const Vec3& p) const {
    const float headH = m_.y.crownY - m_.y.chinY;
    const bool female = (m_.sex == AF_SEX_FEMALE);
    float d = skull(p);

    /* Nose: sleek continuous dorsum, refined tip, and tucked oblique alae.
       Note: native_sampling_test probes AF_FACE_NOSE_WIDTH at y = eyeY - headH * 0.197f,
       z = -head.rz * 0.98f * 1.10f, so alae span smoothly down through that plane! */
    {
        const Vec3 bridge = noseBridge_;
        const Vec3 tip = noseTip_;
        const float w = m_.head.rx * (female ? 0.094f : 0.108f);
        const float wideF = m_.face[AF_FACE_NOSE_WIDTH];
        const float ridge = 1.0f - 0.14f * m_.face[AF_FACE_NOSE_BRIDGE];
        float nose = sdTaperedCapsule(p, bridge, tip + Vec3(0.0f, headH * 0.008f, w * 0.44f),
                                      w * (female ? 0.64f : 0.72f) * ridge, w * 0.82f);
        nose = smin(nose, blob(p, tip + Vec3(0.0f, 0.0f, w * 0.24f),
                               Vec3(w * (0.88f + 0.22f * wideF), w * 0.82f, w * 0.92f)), 0.0070f);
        for (int s = 0; s < 2; ++s) {
            const float sx = (s == 0) ? 1.0f : -1.0f;
            const Vec3 alarRoot = tip + Vec3(sx * w * 0.48f, headH * 0.014f, w * 0.48f);
            const Vec3 alarBase = tip + Vec3(sx * w * (1.08f + 0.48f * wideF), -headH * 0.022f, w * 1.18f);
            nose = smin(nose, sdTaperedCapsule(p, alarRoot, alarBase,
                                               w * (0.52f + 0.14f * wideF),
                                               w * (0.64f + 0.20f * wideF)), 0.0080f);
            const float nostril = sdEllipsoid(p - (tip + Vec3(sx * w * (0.64f + 0.28f * wideF), -headH * 0.032f, w * 0.98f)),
                                              Vec3(w * (0.30f + 0.05f * wideF), w * 0.22f, w * 0.46f));
            nose = smax(nose, -nostril, 0.0022f);
        }
        /* Columella tucked cleanly between the nostrils + subtle philtrum dimple. */
        nose = smin(nose, sdCapsule(p, tip + Vec3(0.0f, -headH * 0.012f, w * 0.48f),
                                    tip + Vec3(0.0f, -headH * 0.030f, w * 1.38f), w * 0.24f), 0.0050f);
        const float philtrum = sdCapsule(p, tip + Vec3(0.0f, -headH * 0.026f, -w * 0.10f),
                                         mouthCentre_ + Vec3(0.0f, headH * 0.018f, -headH * 0.004f), w * 0.12f);
        nose = smax(nose, -philtrum - 0.0016f, 0.0050f);
        d = smin(d, nose, 0.014f);
    }

    /* Gentle upper maxillo-dental support behind the vermilion. */
    d = smin(d, blob(p, mouthCentre_ + Vec3(0.0f, headH * 0.014f, m_.head.rz * 0.20f),
                     Vec3(m_.head.rx * 0.36f, headH * 0.076f, m_.head.rz * 0.175f)), 0.015f);
    /* Smooth labiomental depression separating lower lip from chin (sized cleanly above the lattice). */
    {
        const Vec3 labioC(0.0f, lerpf(mouthCentre_.y, chin_.y, 0.50f), mouthCentre_.z - 0.002f);
        const float labio = sdEllipsoid(p - labioC, Vec3(m_.lipWidth * 0.42f, headH * 0.024f, 0.0045f));
        d = smax(d, -labio, 0.0055f);
    }
    /* Lips: curved vermilion with crisp hard-min upper/lower parting line (zero sub-voxel tearing!). */
    d = smin(d, lipsShape(p), 0.0042f);

    /*
     * Eyes: sleek anatomical eyelid shell with SOLID interior backing outside eyeOpening()!
     * Analytic dual-mesh eyeballs sit at radius r (1.018*r outside iris), while lidShell sits at
     * 1.18..1.24*r. Because we do NOT hollow out a paper-thin 2 mm eggshell behind the closed lower
     * lid, the lower & upper eyelids are >25 mm solid flesh on the 8 mm base grid (100% zero pinpricks
     * or torn triangles!) while protruding 0 mm into infraorbital bags!
     */
    const float r = m_.eyeRadius;
    for (int s = 0; s < 2; ++s) {
        const float sx = (s == 0) ? 1.0f : -1.0f;
        const Vec3 e = eyeCentre_[s];
        const float dish = sdEllipsoid(p - (e + Vec3(sx * r * 0.06f, r * 0.24f, -r * 0.48f)),
                                       Vec3(r * 1.30f, r * 0.68f, r * 0.48f));
        d = smax(d, -dish, 0.010f);
        d = smin(d, sdEllipsoid(p - (e + Vec3(0.0f, -r * 0.02f, 0.0f)),
                                Vec3(r * 1.24f, r * 1.20f, r * 1.20f)), 0.0075f);
    }
    for (int side : {-1, 1}) {
        const int idx = (side > 0) ? 0 : 1;
        const Vec3 e = eyeCentre_[static_cast<size_t>(idx)];
        const float openD = eyeOpening(p, side);
        d = smax(d, -openD, 0.0014f);
        /* Recessed smooth orbital clearance: keeps the 8 mm base-grid isosurface well behind the
           analytic sclera/iris inside the aperture while leaving >6 mm of smooth solid wall behind
           the lower eyelid with zero clip-plane ripples! */
        const float globeClear = sdEllipsoid(p - (e + Vec3(0.0f, r * 0.10f, r * 0.10f)),
                                             Vec3(r * 0.98f, r * 0.82f, r * 1.02f));
        d = smax(d, -globeClear, 0.0020f);
    }
    /* Eyebrows: the skin inside the brow band stands 0.6 mm proud, fading over the band's edge. */
    d -= 0.0006f * (1.0f - smoothstepf(-0.0012f, 0.0012f, browShape(p)));
    return d;
}

/* =======================================================================================
 * Domain entry points
 * ======================================================================================= */
float BodyField::body(const Vec3& p) const {
    float d = torso(p);
    /*
     * Left and right limbs are unioned with a HARD min, never a smooth one. Two surfaces that
     * are merely close - the inner thighs, the two feet - would otherwise be bridged by a web:
     * smooth-min subtracts up to k/4 from the smaller distance, and with k comparable to the gap
     * the field turns negative in the empty space between them (measured: it produced a 6 mm
     * sheet of phantom geometry under the arches, which the floor-drop then read as the sole).
     * Same-side limb-to-torso blends keep a smooth union, where a real fillet is wanted and the
     * parts genuinely overlap.
     */
    /* Smooth outer hip-to-thigh trochanteric transition on feminine pelvises while keeping a
       crisp 30 mm fillet near the midline crotch so inner thighs never bridge. */
    const float latHip = smoothstepf(m_.legSeparation * 0.45f, m_.hip.rx * 0.85f, std::fabs(p.x));
    const float legFillet = lerpf(0.030f, (m_.sex == AF_SEX_FEMALE) ? 0.048f : 0.034f, latHip);
    const float dLeft = smin(smin(d, armChain(p, left_), armFillet(p, left_)), legChain(p, left_), legFillet);
    const float dRight = smin(smin(d, armChain(p, right_), armFillet(p, right_)), legChain(p, right_), legFillet);
    return minf(dLeft, dRight);
}

float BodyField::armFillet(const Vec3& p, const Chain& c) const {
    /*
     * Blend radius between an arm and the trunk: the full fillet at the shoulder and the armpit,
     * falling to zero (a hard union) by the lower third of the upper arm.
     *
     * A constant radius blended the WHOLE arm with the trunk. The forearm and hand hang within a
     * few centimetres of the hip, and a smooth minimum pulls both surfaces towards each other
     * across such a gap: the hip grew a bump opposite the wrist, large enough to come through the
     * trousers.
     */
    const Vec3 axis = (c.elbow - c.shoulder).normalizedOr({0.0f, -1.0f, 0.0f});
    const float along = (p - c.shoulder).dot(axis);
    return 0.034f * (1.0f - smoothstepf(m_.upperArmLen * 0.40f, m_.upperArmLen * 0.85f, along));
}

float BodyField::trunkAndLegs(const Vec3& p) const {
    /* The body without its arms: what a garment's trunk and trouser legs are an offset of. */
    const float t = torso(p);
    const float latHip = smoothstepf(m_.legSeparation * 0.45f, m_.hip.rx * 0.85f, std::fabs(p.x));
    const float legFillet = lerpf(0.030f, (m_.sex == AF_SEX_FEMALE) ? 0.048f : 0.034f, latHip);
    return minf(smin(t, legChain(p, left_), legFillet), smin(t, legChain(p, right_), legFillet));
}

float BodyField::elfEarShape(const Vec3& p) const {
    const int earMode = (apparel_.earStyle > 0) ? apparel_.earStyle
                      : ((apparel_.headgear == 8) ? 1 : 0);
    if (earMode == 0) return 1e9f;
    const float headH = m_.y.crownY - m_.y.chinY;
    if (p.y < m_.y.eyeY - headH * 0.25f || p.y > m_.y.crownY + 0.06f) return 0.12f;
    const float stretch = (earMode >= 2) ? 1.32f : 1.0f;
    const float lift = (earMode >= 2) ? 0.015f : 0.0f;
    float best = 1e9f;
    for (int s = 0; s < 2; ++s) {
        const float sx = (s == 0) ? 1.0f : -1.0f;
        const Vec3 e = earCentre_[s];
        /* Swept High-Elf / Succubus tapered helix emerging from the upper pinna and sweeping
           gracefully outward (+-X), upward (+Y), and backward (+Z). */
        const Vec3 root(e.x + sx * m_.head.rx * 0.02f, e.y + m_.earLength * 0.18f, e.z + m_.head.rz * 0.04f);
        const Vec3 mid(e.x + sx * ((m_.head.rx * 0.34f + 0.016f) * stretch),
                       e.y + m_.earLength * 0.44f + lift * 0.45f,
                       e.z + m_.head.rz * 0.24f * stretch);
        const Vec3 tip(e.x + sx * ((m_.head.rx * 0.68f + 0.032f) * stretch),
                       e.y + m_.earLength * 0.68f + lift,
                       e.z + m_.head.rz * 0.46f * stretch);
        float tipBlade = smin(sdTaperedCapsule(p, root, mid, 0.0115f, 0.0085f),
                              sdTaperedCapsule(p, mid, tip, 0.0085f, 0.0046f), 0.006f);
        /* Subtle forward concha hollow along the anterior face of the elf ear. */
        const Vec3 hollowA = root + Vec3(sx * 0.006f, -0.002f, -0.008f);
        const Vec3 hollowB = mid + Vec3(sx * 0.004f, -0.002f, -0.007f);
        tipBlade = smax(tipBlade, -(sdCapsule(p, hollowA, hollowB, 0.0055f)), 0.003f);
        best = minf(best, tipBlade);
    }
    return best;
}

float BodyField::skinUnion(const Vec3& p) const {
    /* The unclothed body: trunk and limbs with each hand and foot, then the head. Left and right
       are joined with a hard minimum (see body()). */
    const float dBody = body(p);
    const float dLeft = smin(smin(dBody, hand(p, 1), 0.006f), foot(p, 1), 0.006f);
    const float dRight = smin(smin(dBody, hand(p, -1), 0.006f), foot(p, -1), 0.006f);
    float d = smin(minf(dLeft, dRight), head(p), 0.012f);   /* neck blend */
    if (apparel_.headgear == 8 || apparel_.earStyle > 0) {
        d = smin(d, elfEarShape(p), 0.006f);
    }
    return d;
}

void BodyField::applyOralShapes(float& d, const Vec3& p) const {
    /*
     * The mouth interior: an aperture through the lips, the cavity behind it, and the teeth and
     * tongue inside. It is built only when apparel().openMouth is set.
     *
     * By default the mouth is CLOSED and none of this exists. The opening is a slot about 3 mm
     * tall, which is at or below the finest extraction cell: whether the lattice resolved it was
     * a matter of phase, and where it half-resolved it the lips came out as torn, stretched
     * triangles with the teeth showing through as a white stripe. A closed mouth is the rest
     * pose of a face, it extracts as one clean surface, and it does not spend a tenth of the
     * mesh on teeth and tongue that nothing can see.
     */
    if (!apparel_.openMouth) return;
    d = smax(d, -mouthAperture(p), 0.0015f);
    d = smax(d, -oralCavity(p), 0.008f);
    d = smin(d, teethShape(p), 0.003f);
    d = smin(d, tongueShape(p), 0.004f);
}

float BodyField::head(const Vec3& p) const {
    /* The head domain ends where its neck stub does. Below that, a conservative distance is all
       the union needs, and the facial features do not have to be evaluated. */
    {
        const float lowest = m_.y.neckBaseY - 0.045f * m_.height - m_.neck.rx * 1.25f;
        if (p.y < lowest - 0.04f) return lowest - p.y;
    }
    float d = faceFeatures(p);
    /*
     * The neck: a tapered tube from the shoulders up to just BENEATH the chin. Two constraints
     * fight here and the second one is easy to miss.
     *   - it has to cross the neck cut plane (1.45 m) as a single tube, so the trunk's and head's
     *     surfaces meet on a clean ring;
     *   - it must NOT reach as high as the mouth. The neck's radius is ~5-6 cm and its axis is
     *     close to the body's midline, while the oral cavity sits 40 mm behind the lips at almost
     *     the same height. A capsule whose top sat at the jaw line (the previous revision) filled
     *     the whole mouth, so the cavity carve, the teeth and the tongue were all buried inside
     *     solid material and every one of those shapes silently produced no surface at all.
     * Capping the tube 10 mm below the chin satisfies both: it still crosses the 1.45 m plane, and
     * it stays clear of the cavity, which bottoms out 20 mm above the chin.
     */
    /* The same tube as the trunk's (see torso()): the two must be identical for the union across
       the neck to be seamless. */
    const bool female = (m_.sex == AF_SEX_FEMALE);
    const Vec3 neckBase(0.0f, m_.y.neckBaseY - 0.045f * m_.height, m_.neck.centreZ + 0.006f);
    const Vec3 neckTop(0.0f, m_.y.jawY + 0.004f * m_.height, m_.neck.centreZ + 0.026f);
    const float rBase = m_.neck.rx * (female ? 0.92f : 0.98f);
    const float rTop  = m_.neck.rx * (female ? 0.78f : 0.84f);
    d = smin(d, sdTaperedCapsule(p, neckBase, neckTop, rBase, rTop), 0.012f);
    return d;
}

float BodyField::hand(const Vec3& p, int side) const {
    const Chain& c = chain(side);
    /* Everything of the hand lies within one hand length of the palm centre. */
    const float away = (p - c.palmCentre).length() - m_.handLength;
    if (away > 0.04f) return away;
    return handShape(p, c);
}

float BodyField::foot(const Vec3& p, int side) const {
    const Chain& c = chain(side);
    /* Everything of the foot lies within one foot length of the midfoot. */
    const float away = (p - (c.ankle + c.ball) * 0.5f).length() - m_.footLength * 0.80f;
    if (away > 0.04f) return away;
    return footShape(p, c);
}

/* =======================================================================================
 * Region classification
 * ======================================================================================= */
/* ==========================================================================================
 * Apparel.
 *
 * One rule generates every garment in the catalogue: a garment is the body's own distance field
 * inflated by a thickness and intersected with a domain. That is what lets the same code dress a
 * 1.62 m heavy build and a 1.86 m slim one identically well - the cloth follows the body because it
 * IS the body, offset.
 *
 * Three consequences worth stating, because they are what make this tractable:
 *   - a dressed avatar's skin under the cloth simply is not in the mesh (the inflated body
 *     contains the body, so the torso's surface is interior and the extractor never sees it),
 *     which is both correct and cheaper than modelling clothes over a full body;
 *   - the collar, hems, armholes and cuffs are the DOMAIN's boundaries, so a garment's outline is
 *     an intersection curve rather than modelled trim - crisp, and automatically correct;
 *   - the shells are solids, not membranes. A 4 mm membrane is thinner than the extraction lattice
 *     and would be sampled the way the mouth aperture was; a solid is robust at any lattice size.
 * ========================================================================================== */

float BodyField::armsCut(const Vec3& p, float thickness) const {
    /* The arms, inflated. Subtracted from a garment's band so a sleeveless garment has real
       armholes: the band covers the body's silhouette, and this punches the arms out of it. */
    const float t = thickness + 0.004f;
    return minf(armChain(p, left_) - t, armChain(p, right_) - t);
}

float BodyField::sleeveSolid(const Vec3& p, float thickness, float reach) const {
    /*
     * A sleeve: the inflated arm, limited to `reach` metres along the arm from the shoulder. The
     * limit is a sphere around the shoulder joint rather than a cut perpendicular to the arm's
     * axis, which is deliberate - a sleeve end is roughly perpendicular to the arm whatever the
     * pose, and a sphere keeps the boundary smooth and cheap. reach = 0 gives a shoulder strap.
     */
    float d = 1e9f;
    for (int side = -1; side <= 1; side += 2) {
        const Chain& c = chain(side);
        const float tube = armChain(p, chain(side)) - thickness;
        /* Clip the sleeve perpendicular to the upper arm. A sphere around the shoulder
           creates a large rounded pauldron at the sleeve root, even for a plain T-shirt.
           The axial plane keeps the sleeve attached while removing that bulbous cap. */
        const Vec3 armAxis = (c.elbow - c.shoulder).normalizedOr({0.0f, -1.0f, 0.0f});
        const float limit = (p - c.shoulder).dot(armAxis) - reach;
        d = minf(d, smax(tube, limit, 0.006f));
    }
    return d;
}

float BodyField::frontOpening(const Vec3& p) const {
    /*
     * The opening down the front of a garment that is worn open or has lapels: negative inside it,
     * where the layer underneath shows. A jacket is not a pullover in a darker colour - the shirt
     * and tie in the V of a suit, the T-shirt between the fronts of a denim or biker jacket, are
     * what the eye reads the garment by.
     */
    const int o = apparel_.outfit;
    if (o != 3 && o != 4 && o != 9 && o != 12 && o != 15 && o != 23) return 1e9f;
    const float H = m_.height;
    /* The front of the body only. */
    const float front = p.z - (m_.chest.centreZ - m_.chest.rz * 0.20f);
    const float ax = std::fabs(p.x);
    if (o == 4) return maxf(ax - 0.040f, front);                 /* worn open, collar to hem */
    if (o == 23) {
        /* Plunging V-lapel front zipper opening on Gloss Latex Nurse top. */
        const float topY = m_.y.neckBaseY + 0.010f * H;
        const float apexY = m_.y.bustY + 0.004f * H;
        const float halfTop = m_.neck.rx * 0.88f;
        const float w = halfTop * saturate((p.y - apexY) / maxf(1e-3f, topY - apexY));
        return maxf(maxf(ax - w, apexY - p.y), front);
    }
    if (o == 12) {
        /* Asymmetric moto-biker jacket worn open over a sleek fitted top. */
        const float topY = m_.y.neckBaseY + 0.012f * H;
        const float hemY = m_.y.waistY - 0.015f * H;
        const float t = saturate((p.y - hemY) / maxf(1e-3f, topY - hemY));
        const float halfW = lerpf(0.032f, m_.neck.rx * 1.15f + 0.022f, t);
        return maxf(ax - halfW, front);
    }
    if (o == 15) {
        /* Deep plunging V-neck sheer panel on Chantilly lace bodysuit. */
        const float topY = m_.y.neckBaseY + 0.008f * H;
        const float apexY = m_.y.underbustY + 0.004f * H;
        const float halfTop = m_.neck.rx * 0.96f;
        const float w = halfTop * saturate((p.y - apexY) / maxf(1e-3f, topY - apexY));
        return maxf(maxf(ax - w, apexY - p.y), front);
    }
    const float topY = m_.y.neckBaseY + 0.012f * H;
    const float apexY = (o == 3) ? lerpf(m_.y.waistY, m_.y.underbustY, 0.55f)
                                 : lerpf(m_.y.waistY, m_.y.underbustY, 0.95f);
    const float halfTop = m_.neck.rx * 1.08f + ((o == 3) ? 0.018f : 0.012f);
    const float w = halfTop * saturate((p.y - apexY) / maxf(1e-3f, topY - apexY));
    return maxf(maxf(ax - w, apexY - p.y), front);
}

float BodyField::upperShell(const Vec3& p, float thickness, float hemY, float topY, float neckDrop,
                            float sleeveReach) const {
    const float H = m_.height;
    /*
     * The band: everything between the hem and the collar. It used to be a super-elliptical
     * column fitted round the trunk's profile as well, whose job was to keep the arms out of the
     * garment. The garment is now an offset of the trunk alone (see below), so there is nothing to
     * keep out - and the column was tighter than the body at its corners, where it cut holes in the
     * cloth over the hip bones and the bust.
     */
    float domain = maxf(hemY - p.y, p.y - topY);

    /* Neckline: an opening around the neck, deeper at the front than at the back. */
    {
        const Vec3 nc(0.0f, m_.y.neckBaseY + 0.020f * H, m_.neck.centreZ - neckDrop * 0.55f);
        const float hole = sdEllipsoid(p - nc, Vec3(m_.neck.rx * 1.22f + neckDrop * 0.55f,
                                                   0.024f * H + neckDrop,
                                                   m_.neck.rz * 1.30f + neckDrop * 0.75f));
        domain = smax(domain, -hole, 0.006f);
    }

    /*
     * The garment is the body's own surface, moved outwards by the cloth's thickness and kept only
     * where the garment is. "Where the garment is" has two parts with different limits: on the
     * trunk, between the hem and the neckline; on each arm, as far as the sleeve reaches. A point
     * belongs to the trunk or to an arm according to which of the two it is nearer, and the two
     * parts overlap by a centimetre so that they are one piece of cloth.
     *
     * The body's surface here includes the fillet that joins arm and trunk at the armpit. Two
     * earlier constructions got that wrong in opposite ways. The first offset the whole body and
     * cut the arms out of the trunk's band, which removed the trunk's cloth wherever a hand hung
     * near it (holes at the hips). The second offset the trunk and each sleeve separately and
     * joined them with the armpit fillet - but below the end of a short sleeve there is no sleeve
     * to join, so the fillet of skin between arm and trunk stood out through the cloth behind
     * each armpit.
     */
    const float trunk = trunkAndLegs(p);
    float shell = 1e9f;
    for (int side = -1; side <= 1; side += 2) {
        const Chain& c = chain(side);
        const float arm = armChain(p, c);
        const float surface = smin(trunk, arm, armFillet(p, c));
        /* Positive on the arm's side of the surface halfway between arm and trunk. */
        const float towardsArm = (trunk - arm) * 0.5f;
        const Vec3 armAxis = (c.elbow - c.shoulder).normalizedOr({0.0f, -1.0f, 0.0f});
        const float sleeveEnd = (p - c.shoulder).dot(armAxis) - sleeveReach;
        /* Inside the sleeve the two parts overlap by a centimetre. Past its end there is no sleeve
           for the trunk's cloth to join, and there it must stop short of the halfway surface, or
           it wraps the inside of the bare arm wherever the arm hangs near the body. */
        const float overlap = lerpf(0.010f, -0.003f, smoothstepf(0.0f, 0.015f, sleeveEnd));
        const float onTrunk = smax(domain, towardsArm - overlap, 0.004f);
        const float onSleeve = smax(sleeveEnd, -towardsArm - 0.010f, 0.004f);
        /* Below the axillary fold, keep tailored sleeves and bodice separated across the
           underarm air gap so thick jackets/coats never fuse sleeve to ribcage in rest pose. */
        float effThickness = thickness;
        if (p.y < m_.y.armpitY - 0.008f && trunk > 0.0f && arm > 0.0f) {
            const float underarmFade = smoothstepf(m_.y.armpitY - 0.008f, m_.y.armpitY - 0.030f, p.y);
            const float maxCleftThick = maxf(minLayer() * 0.80f, 0.42f * (trunk + arm) - 0.0036f);
            effThickness = lerpf(thickness, minf(thickness, maxCleftThick), underarmFade);
        }
        /* Feathered at every edge - collar, hem, sleeve end. See layerOffset(). */
        shell = minf(shell, surface - layerOffset(minf(onTrunk, onSleeve), effThickness,
                                                  clampf(effThickness * 4.0f, 0.016f, 0.040f)));
    }
    return shell;
}

float BodyField::skirtShell(const Vec3& p, float topY, float hemY, float flare, float clearance) const {
    /*
     * A skirt: the space inside a column that is fitted at the waist, clears the hips and widens
     * to the hem - and outside the body. It has to be a volume of its own: an offset of the body
     * would wrap each leg separately.
     *
     * The column follows the trunk's own profile down to the hips, so there is no height at which
     * the body is wider than the skirt. (The first version started from a ring 16 % wider than the
     * waist; the hips and the seat stood out through it, a ledge all round at hip height.)
     */
    if (p.y > topY + 0.03f) return p.y - topY;
    if (p.y < hemY - 0.03f) return hemY - p.y;
    const float hipsY = lerpf(m_.y.crotchY, m_.y.hipY, 0.35f);
    const float yy = clampf(p.y, hipsY, topY);
    /* The skirt comes out from under the bodice: no clearance at its top edge, all of it 7 cm
       lower. At full clearance from the top it stood off the bodice as a ledge round the waist. */
    clearance *= smoothstepf(topY, topY - 0.07f, p.y);
    float rx = torsoProfileRx(yy) + clearance;
    float rz = torsoProfileRz(yy) + clearance + m_.gluteBulge * saturate((topY - yy) / maxf(1e-3f, topY - hipsY));
    const float cz = torsoProfileCz(yy);
    /* Never narrower than it was higher up: a skirt hangs from its widest point. */
    {
        const float wideX = maxf(m_.hip.rx, m_.waist.rx) + clearance;
        const float wideZ = maxf(m_.hip.rz, m_.waist.rz) + clearance + m_.gluteBulge;
        const float t = smoothstepf(topY, hipsY, p.y);
        rx = maxf(rx, lerpf(rx, wideX, t));
        rz = maxf(rz, lerpf(rz, wideZ, t));
    }
    /* Mermaid / haute-couture flare on evening dress (o == 2): sleeker over the upper thighs,
       blossoming gracefully into a fluted train near the floor while clearing the 2.25*waist.rx probe. */
    const float flareExp = (apparel_.outfit == 2 || apparel_.outfit == 25) ? 1.82f : 1.45f;
    const float below = std::pow(saturate((hipsY - p.y) / maxf(1e-3f, hipsY - hemY)), flareExp);
    const float widen = 1.0f + (flare - 1.0f) * below;
    rx *= widen; rz *= widen;
    const float nx = p.x / rx, nz = (p.z - cz) / rz;
    const float e = 2.45f;
    const float k = std::pow(std::pow(std::fabs(nx), e) + std::pow(std::fabs(nz), e), 1.0f / e);
    float radDist = (k - 1.0f) * minf(rx, rz);
    if (apparel_.outfit == 2 || apparel_.outfit == 11 || apparel_.outfit == 18 ||
        apparel_.outfit == 21 || apparel_.outfit == 23 || apparel_.outfit == 25) {
        /* Soft satin / ruffled gothic / pleated vertical drape flutes toward the lower hem. */
        const float angle = std::atan2(p.x, -(p.z - cz));
        const float folds = (apparel_.outfit == 18 || apparel_.outfit == 21) ? 22.0f
                          : ((apparel_.outfit == 11 || apparel_.outfit == 23) ? 18.0f : 14.0f);
        const float amp = (apparel_.outfit == 21) ? 0.0036f : 0.0025f;
        radDist += amp * below * std::cos(angle * folds);
    }
    float column = maxf(radDist, maxf(hemY - p.y, p.y - topY));
    if (apparel_.outfit == 25) {
        /* Sheer Silk Goddess Pareo: dramatic high lateral +X thigh slit from hip crest down to floor! */
        const float slitTopY = m_.y.hipY - 0.018f * m_.height;
        if (p.y < slitTopY + 0.02f && p.x > 0.010f) {
            const float slitProgress = saturate((slitTopY - p.y) / maxf(0.10f, slitTopY - hemY));
            const float slitHalfZ = lerpf(0.055f, rz * 1.45f, std::pow(slitProgress, 0.50f));
            const float slitCut = minf(p.x - m_.legSeparation * 0.36f,
                                       minf(slitTopY - p.y, slitHalfZ - std::fabs(p.z - (cz - 0.024f))));
            column = smax(column, slitCut, 0.010f);
        }
    }
    return smax(column, -body(p), 0.004f);
}

float BodyField::clothUpper(const Vec3& p) const {
    if (apparel_.outfit == 0) return 1e9f;
    const float H = m_.height;
    const float layer = minLayer();
    float thickness = 0.0048f;       /* T-shirt                        */
    float hemY = m_.y.hipY - 0.02f * H;
    /* The garment reaches the base of the neck and the neckline is cut out of it. */
    float topY = m_.y.neckBaseY + 0.012f * H;
    float neckDrop = 0.016f * H;     /* how far the front of the neckline dips below the neck base */
    float sleeveReach = 0.0f;
    float skirtHemY = 0.0f;          /* > 0: the garment has a skirt down to here */
    float skirtFlare = 1.0f;
    const float wristReach = m_.upperArmLen + m_.forearmLen;
    switch (apparel_.outfit) {
        case 1:  /* Tailored crew-neck T-shirt */
                 thickness = 0.0046f; sleeveReach = m_.upperArmLen * 0.36f; break;
        case 2: { /* Haute-couture sweetheart strapless evening gown (outer deltoids stay bare). */
                 thickness = 0.0042f; hemY = m_.y.crotchY - m_.thighLen * 0.25f;
                 const bool front = (p.z < m_.chest.centreZ);
                 const float sweetDip = front ? 0.016f * H * std::exp(- (p.x * p.x) / (0.042f * 0.042f)) : 0.012f * H;
                 topY = m_.y.bustY + 0.054f * H - sweetDip;
                 neckDrop = 0.0f; sleeveReach = -0.30f;
                 skirtHemY = m_.y.soleY + 0.010f * H; skirtFlare = 2.15f; break;
        }
        case 3:  /* Tailored bespoke suit blazer */
                 thickness = maxf(0.0085f, layer + 0.0028f); sleeveReach = wristReach * 0.955f;
                 neckDrop = 0.010f * H; hemY = m_.y.crotchY + 0.012f * H; break;
        case 4:  /* Fitted trucker denim jacket */
                 thickness = maxf(0.0092f, layer + 0.0032f); sleeveReach = wristReach * 0.945f;
                 neckDrop = 0.014f * H; hemY = lerpf(m_.y.hipY, m_.y.waistY, 0.45f); break;
        case 5:  /* Quilted arming gambeson under knightly plate */
                 thickness = 0.0055f; sleeveReach = wristReach * 0.95f; neckDrop = 0.006f * H;
                 hemY = m_.y.hipY - 0.01f * H; break;
        case 6:  /* Ranger tunic under leather cuirass */
                 thickness = 0.0065f; sleeveReach = wristReach * 0.93f; neckDrop = 0.020f * H;
                 hemY = m_.y.crotchY + 0.01f * H; break;
        case 7:  /* Next-gen sleek EVA pressure suit */
                 thickness = maxf(0.016f, layer + 0.006f); sleeveReach = wristReach * 0.985f;
                 neckDrop = 0.004f * H; hemY = m_.y.crotchY + 0.01f * H; break;
        case 8:  /* Sculpted athletic compression crop / performance top */
                 thickness = 0.0035f;
                 if (m_.sex == AF_SEX_FEMALE) {
                     const float b = saturate(m_.bust);
                     sleeveReach = -0.06f; neckDrop = 0.024f * H;
                     hemY = m_.y.underbustY - 0.018f * H - 0.022f * H * b * b;
                 } else {
                     sleeveReach = m_.upperArmLen * 0.24f;
                     hemY = m_.y.hipY - 0.025f * H;
                 }
                 break;
        case 9:  /* Tailored long overcoat */
                 thickness = maxf(0.0100f, layer + 0.0038f); sleeveReach = wristReach * 0.965f;
                 neckDrop = 0.012f * H; hemY = m_.y.crotchY - m_.thighLen * 0.20f;
                 skirtHemY = m_.y.kneeY - 0.015f * H; skirtFlare = 1.12f; break;
        case 10: {
            /* Swimwear (/avatar/guides/body): sculpted triangle plunge halter bikini on female,
               bare chest on male! */
            if (m_.sex == AF_SEX_MALE) return 1e9f;
            const float b = saturate(m_.bust);
            const float bikThick = maxf(0.0036f, layer);
            const float bandBot = m_.y.underbustY - 0.010f * H - 0.034f * H * b * b;
            const float halterTopY = m_.y.neckBaseY + 0.008f * H;
            if (p.y < bandBot - 0.05f) return bandBot - p.y - 0.01f;
            if (p.y > halterTopY + 0.05f) return p.y - halterTopY - 0.01f;

            const float cupCx = m_.chest.rx * (0.43f + 0.08f * b);
            const float cupApexY = m_.y.bustY + (0.046f + 0.008f * b) * H;
            const float front = p.z - (m_.chest.centreZ + 0.016f);
            /* 1) Individual sculpted triangle/teardrop breast cups leaving natural cleavage open. */
            const float ty = saturate((p.y - bandBot) / maxf(1e-3f, cupApexY - bandBot));
            const float wBot = m_.chest.rx * (0.37f + 0.09f * b);
            const float wTop = 0.0135f;
            const float halfW = lerpf(wBot, wTop, std::pow(ty, 0.84f));
            const float trackX = lerpf(cupCx, m_.neck.rx * 1.12f, ty * ty * 0.52f);
            const float cupX = std::fabs(std::fabs(p.x) - trackX) - halfW;
            const float cupY = maxf(bandBot - p.y, p.y - cupApexY);
            const float dCup = maxf(maxf(cupX, cupY), front);
            /* 2) Narrow sternum bridge + silver centre ring between the breasts. */
            const float bridgeY = lerpf(bandBot, m_.y.bustY, 0.44f);
            const float dBridge = maxf(maxf(std::fabs(p.x) - cupCx * 0.62f,
                                            std::fabs(p.y - bridgeY) - 0.0095f), front);
            /* 3) Delicate halter neck straps rising from each cup apex to clasp behind the neck. */
            const float ht = saturate((p.y - (cupApexY - 0.010f)) /
                                      maxf(1e-3f, halterTopY - (cupApexY - 0.010f)));
            const float strapX = lerpf(lerpf(cupCx, m_.neck.rx * 1.12f, 0.52f),
                                       m_.neck.rx * 1.08f, ht);
            const float dStrap = maxf(maxf(std::fabs(std::fabs(p.x) - strapX) - 0.0115f,
                                           maxf((cupApexY - 0.012f) - p.y, p.y - halterTopY)),
                                      p.z - (m_.neck.centreZ + 0.032f));
            /* 4) Sleek horizontal back clasp band + lateral ribcage wings. */
            const float bandCenterY = bandBot + 0.014f;
            const float dBackBand = maxf(std::fabs(p.y - bandCenterY) - 0.0135f,
                                         (m_.chest.centreZ - 0.024f) - p.z);
            const float wingY = lerpf(bandCenterY, bandBot + 0.022f,
                                      smoothstepf(0.02f, -0.04f, p.z - m_.chest.centreZ));
            const float dSideWing = maxf(std::fabs(p.y - wingY) - 0.014f,
                                         cupCx * 0.74f - std::fabs(p.x));

            float bikDom = smin(smin(dCup, dBridge, 0.006f),
                                smin(dStrap, minf(dBackBand, dSideWing), 0.006f), 0.006f);
            /* Keep arms cleanly excluded from the bikini shell. */
            const float trunk = trunkAndLegs(p);
            float shell = 1e9f;
            for (int side = -1; side <= 1; side += 2) {
                const Chain& c = chain(side);
                const float arm = armChain(p, c);
                const float surface = smin(trunk, arm, armFillet(p, c));
                const float towardsArm = (trunk - arm) * 0.5f;
                const float onTrunk = smax(bikDom, towardsArm + 0.003f, 0.004f);
                shell = minf(shell, surface - layerOffset(onTrunk, bikThick, 0.016f));
            }
            return shell;
        }
        case 11: { /* Gothic boned sweetheart corset + pleated gothic mini-skirt! */
            thickness = 0.0052f;
            if (m_.sex == AF_SEX_MALE) {
                /* Sleeveless gothic brocade waistcoat on male builds. */
                sleeveReach = -0.08f; neckDrop = 0.038f * H;
                hemY = m_.y.hipY - 0.010f * H;
            } else {
                const bool front = (p.z < m_.chest.centreZ);
                const float sweetDip = front ? 0.018f * H * std::exp(-(p.x * p.x) / (0.038f * 0.038f)) : 0.014f * H;
                topY = m_.y.bustY + 0.048f * H - sweetDip;
                neckDrop = 0.0f; sleeveReach = -0.30f;
                hemY = m_.y.hipY + 0.012f * H;
                skirtHemY = m_.y.crotchY - m_.thighLen * 0.24f;
                skirtFlare = 1.24f;
            }
            break;
        }
        case 12: /* Studded gothic leather biker jacket worn open over fitted top */
                 thickness = maxf(0.0090f, layer + 0.0030f); sleeveReach = wristReach * 0.940f;
                 neckDrop = 0.018f * H; hemY = m_.y.waistY - 0.012f * H; break;
        case 13: /* Dark arming gambeson under Hellknight obsidian plate */
                 thickness = 0.0055f; sleeveReach = wristReach * 0.955f; neckDrop = 0.005f * H;
                 hemY = m_.y.hipY - 0.01f * H; break;
        case 14: /* Carbon-weave cybernetic synth under-suit */
                 thickness = 0.0050f; sleeveReach = wristReach * 0.965f; neckDrop = 0.004f * H;
                 hemY = m_.y.crotchY + 0.01f * H; break;
        case 15: { /* Sleeveless plunging sweetheart Chantilly lace teddy/bodysuit (/avatar/clothes) */
                 thickness = 0.0040f; sleeveReach = -0.30f; neckDrop = 0.0f;
                 const bool front = (p.z < m_.chest.centreZ);
                 const float sweetDip = front
                     ? 0.028f * H * std::exp(-(p.x * p.x) / (0.042f * 0.042f))
                     : 0.022f * H;
                 float strapLift = 0.0f;
                 if (std::fabs(std::fabs(p.x) - m_.chest.rx * 0.56f) < 0.014f) {
                     strapLift = 0.056f * H; /* delicate satin spaghetti shoulder straps */
                 }
                 topY = m_.y.bustY + 0.048f * H - sweetDip + strapLift;
                 hemY = m_.y.crotchY + 0.010f * H;
                 break;
        }
        case 16: { /* Cross-halter leather wrap top + full-arm diamond fishnet mesh sleeves */
                 thickness = 0.0040f; sleeveReach = wristReach * 0.945f; neckDrop = 0.005f * H;
                 const float b = (m_.sex == AF_SEX_FEMALE) ? saturate(m_.bust) : 0.0f;
                 hemY = (m_.sex == AF_SEX_FEMALE)
                     ? (m_.y.underbustY - 0.018f * H - 0.024f * H * b * b)
                     : (m_.y.waistY + 0.008f * H);
                 break;
        }
        case 17: { /* Harley Jester: split crimson/black leather harlequin sweetheart crop bustier */
                 thickness = 0.0046f;
                 if (m_.sex == AF_SEX_MALE) {
                     sleeveReach = -0.06f; neckDrop = 0.028f * H; hemY = m_.y.waistY + 0.005f * H;
                 } else {
                     const bool front = (p.z < m_.chest.centreZ);
                     const float sweetDip = front ? 0.020f * H * std::exp(-(p.x * p.x) / (0.038f * 0.038f)) : 0.014f * H;
                     float strapLift = (std::fabs(std::fabs(p.x) - m_.chest.rx * 0.54f) < 0.015f) ? 0.052f * H : 0.0f;
                     topY = m_.y.bustY + 0.048f * H - sweetDip + strapLift;
                     neckDrop = 0.0f; sleeveReach = -0.30f;
                     hemY = m_.y.waistY + 0.022f * H;
                 }
                 break;
        }
        case 18: { /* Devil Succubus: crimson-and-black laced sweetheart corset + flared ruffled gothic miniskirt */
                 thickness = 0.0052f;
                 if (m_.sex == AF_SEX_MALE) {
                     sleeveReach = -0.08f; neckDrop = 0.040f * H; hemY = m_.y.hipY - 0.008f * H;
                 } else {
                     const bool front = (p.z < m_.chest.centreZ);
                     const float sweetDip = front ? 0.024f * H * std::exp(-(p.x * p.x) / (0.040f * 0.040f)) : 0.016f * H;
                     topY = m_.y.bustY + 0.048f * H - sweetDip;
                     neckDrop = 0.0f; sleeveReach = -0.30f;
                     hemY = m_.y.hipY + 0.010f * H;
                     skirtHemY = m_.y.crotchY - m_.thighLen * 0.22f;
                     skirtFlare = 1.34f;
                 }
                 break;
        }
        case 19: /* Roman Centurion: Imperial crimson wool tunica under bronze/steel cuirass */
                 thickness = 0.0050f; sleeveReach = m_.upperArmLen * 0.42f; neckDrop = 0.018f * H;
                 hemY = m_.y.crotchY - m_.thighLen * 0.24f; break;
        case 20: { /* Viking / Valkyrie: fitted leather/linen Nordic under-tunic */
                 thickness = 0.0052f;
                 if (m_.sex == AF_SEX_FEMALE) {
                     const float b = saturate(m_.bust);
                     sleeveReach = -0.08f; neckDrop = 0.026f * H;
                     hemY = m_.y.underbustY - 0.020f * H - 0.022f * H * b * b;
                 } else {
                     sleeveReach = m_.upperArmLen * 0.36f; neckDrop = 0.022f * H;
                     hemY = m_.y.crotchY + 0.008f * H;
                 }
                 break;
        }
        case 21: { /* Victorian Stitched Gothic Doll: puffed short sleeves, corset waist & flared bell skirt */
                 thickness = 0.0050f; sleeveReach = m_.upperArmLen * 0.34f; neckDrop = 0.020f * H;
                 hemY = m_.y.hipY + 0.010f * H;
                 if (m_.sex != AF_SEX_MALE) {
                     skirtHemY = m_.y.kneeY + 0.042f * H;
                     skirtFlare = 1.48f;
                 }
                 break;
        }
        case 22: { /* Velvet Club Bunny: strapless high-gloss sweetheart bodysuit */
                 thickness = 0.0042f; sleeveReach = -0.30f; neckDrop = 0.0f;
                 const bool front = (p.z < m_.chest.centreZ);
                 const float sweetDip = front ? 0.024f * H * std::exp(-(p.x * p.x) / (0.040f * 0.040f)) : 0.018f * H;
                 topY = m_.y.bustY + 0.048f * H - sweetDip;
                 hemY = m_.y.crotchY + 0.010f * H;
                 break;
        }
        case 23: { /* Gloss Latex Nurse: collared zip-front latex crop top + pleated medical micro-skirt */
                 thickness = 0.0046f; sleeveReach = m_.upperArmLen * 0.28f; neckDrop = 0.014f * H;
                 if (m_.sex == AF_SEX_MALE) {
                     hemY = m_.y.hipY - 0.015f * H;
                 } else {
                     const float b = saturate(m_.bust);
                     hemY = m_.y.underbustY - 0.018f * H - 0.022f * H * b * b;
                     skirtHemY = m_.y.crotchY - m_.thighLen * 0.20f;
                     skirtFlare = 1.28f;
                 }
                 break;
        }
        case 24: /* Heavy Ballistic Trench Armor (Sappenpanzer): quilted field tunic under iron lobster-plate */
                 thickness = 0.0062f; sleeveReach = wristReach * 0.955f; neckDrop = 0.006f * H;
                 hemY = m_.y.crotchY + 0.010f * H; break;
        case 25: { /* Sheer Silk Pareo Goddess Gown: deep plunge halter bodice + high-slit floor skirt */
                 thickness = 0.0040f; sleeveReach = -0.30f; neckDrop = 0.0f;
                 const bool front = (p.z < m_.chest.centreZ);
                 const float plunge = front ? 0.048f * H * std::exp(-(p.x * p.x) / (0.032f * 0.032f)) : 0.030f * H;
                 const float halterLift = (std::fabs(std::fabs(p.x) - m_.neck.rx * 1.12f) < 0.020f) ? 0.062f * H : 0.0f;
                 topY = m_.y.bustY + 0.050f * H - plunge + halterLift;
                 hemY = m_.y.hipY + 0.012f * H;
                 skirtHemY = m_.y.soleY + 0.012f * H;
                 skirtFlare = 1.88f;
                 break;
        }
        case 26: { /* Sculpted O-Ring Leather Body Harness: minimal underbust strap bandeau base */
                 if (m_.sex == AF_SEX_MALE) return 1e9f;
                 const float b = saturate(m_.bust);
                 thickness = 0.0038f; sleeveReach = -0.30f; neckDrop = 0.0f;
                 const bool front = (p.z < m_.chest.centreZ);
                 const float plunge = front ? 0.032f * H * std::exp(-(p.x * p.x) / (0.036f * 0.036f)) : 0.018f * H;
                 topY = m_.y.bustY + 0.042f * H - plunge;
                 hemY = m_.y.underbustY - 0.010f * H - 0.026f * H * b * b;
                 break;
        }
        case 27: { /* Dark Valkyrie: sculpted gothic armoured sweetheart corset + flared hip battle-tassets */
                 thickness = 0.0056f; sleeveReach = -0.28f; neckDrop = 0.0f;
                 const bool front = (p.z < m_.chest.centreZ);
                 const float sweetDip = front ? 0.034f * H * std::exp(-(p.x * p.x) / (0.038f * 0.038f)) : 0.020f * H;
                 topY = m_.y.bustY + 0.052f * H - sweetDip;
                 hemY = m_.y.hipY + 0.012f * H;
                 if (m_.sex != AF_SEX_MALE) {
                     skirtHemY = m_.y.crotchY - m_.thighLen * 0.16f;
                     skirtFlare = 1.24f;
                 } else {
                     hemY = m_.y.crotchY + 0.010f * H;
                 }
                 break;
        }
        default: return 1e9f;
    }
    thickness = maxf(thickness, layer);
    /* Well above the collar or below the hem there is no garment: a conservative distance. */
    {
        const float lowest = (skirtHemY > 0.0f) ? minf(hemY, skirtHemY) : hemY;
        if (p.y < lowest - 0.05f) return lowest - p.y - 0.01f;
        if (p.y > topY + 0.05f) return p.y - topY - 0.01f;
    }
    /* In the opening of a jacket the layer underneath shows: thinner, so the fronts stand proud. */
    {
        const float opening = frontOpening(p);
        if (opening < 0.02f) thickness = lerpf(layer, thickness, smoothstepf(0.0f, 0.008f, opening));
    }
    float d = upperShell(p, thickness, hemY, topY, neckDrop, sleeveReach);
    if (skirtHemY > 0.0f) {
        const bool coat = (apparel_.outfit == 9);
        const float clear = coat ? (thickness + 0.006f) : ((apparel_.outfit == 11 || apparel_.outfit == 23) ? 0.009f : 0.011f);
        d = minf(d, skirtShell(p, m_.y.waistY, skirtHemY, skirtFlare, clear));
    }
    return d;
}

float BodyField::clothLower(const Vec3& p) const {
    if (apparel_.outfit == 0) return 1e9f;
    const float H = m_.height;
    float thickness = 0.0f;
    float hemY = 0.0f;
    switch (apparel_.outfit) {
        case 1:  thickness = 0.0085f; hemY = m_.y.ankleY + 0.030f; break;            /* slim selvedge jeans */
        case 2:  thickness = 0.0040f; hemY = m_.y.soleY + 0.010f * H; break;         /* gown silk lining    */
        case 3:  thickness = 0.0085f; hemY = m_.y.ankleY + 0.035f; break;            /* tailored trousers   */
        case 4:  thickness = 0.0095f; hemY = m_.y.ankleY + 0.030f; break;            /* denim jeans         */
        case 5:  thickness = 0.0055f; hemY = m_.y.ankleY + 0.020f; break;            /* arming hose         */
        case 6:  thickness = 0.0080f; hemY = m_.y.ankleY + 0.030f; break;            /* leather breeches    */
        case 7:  thickness = maxf(0.018f, minLayer() + 0.007f); hemY = m_.y.ankleY + 0.040f; break;
        case 8:  thickness = 0.0035f; hemY = m_.y.kneeY + m_.shankLen * 0.22f; break; /* sculpted shorts    */
        case 9:  thickness = 0.0085f; hemY = m_.y.ankleY + 0.035f; break;
        case 10: thickness = 0.0035f;                                                 /* swimwear            */
                 hemY = (m_.sex == AF_SEX_MALE) ? m_.y.crotchY - m_.thighLen * 0.24f : m_.y.crotchY - 0.014f * H;
                 break;
        case 11: thickness = (m_.sex == AF_SEX_MALE) ? 0.0080f : 0.0035f;             /* stockings / trousers */
                 hemY = m_.y.ankleY + 0.020f;
                 break;
        case 12: thickness = 0.0075f; hemY = m_.y.ankleY + 0.028f; break;            /* biker leather pants */
        case 13: thickness = 0.0055f; hemY = m_.y.ankleY + 0.020f; break;            /* hellknight greaves  */
        case 14: thickness = 0.0050f; hemY = m_.y.ankleY + 0.025f; break;            /* cyborg synth legs   */
        case 15: thickness = 0.0036f; hemY = m_.y.ankleY + 0.020f; break;            /* lace bodysuit + stockings */
        case 16: thickness = 0.0042f; hemY = m_.y.ankleY + 0.022f; break;            /* leather shorts + fishnets */
        case 17: thickness = (m_.sex == AF_SEX_MALE) ? 0.0075f : 0.0042f;             /* harlequin shorts/pants    */
                 hemY = (m_.sex == AF_SEX_MALE) ? m_.y.ankleY + 0.028f : m_.y.ankleY + 0.022f; break;
        case 18: thickness = (m_.sex == AF_SEX_MALE) ? 0.0080f : 0.0036f;             /* succubus thigh-highs      */
                 hemY = m_.y.ankleY + 0.020f; break;
        case 19: thickness = 0.0042f; hemY = m_.y.crotchY - m_.thighLen * 0.28f; break; /* crimson Roman tunica    */
        case 20: thickness = (m_.sex == AF_SEX_MALE) ? 0.0080f : 0.0042f;             /* Viking breeches / shorts  */
                 hemY = (m_.sex == AF_SEX_MALE) ? m_.y.ankleY + 0.030f : (m_.y.crotchY - m_.thighLen * 0.24f); break;
        case 21: thickness = (m_.sex == AF_SEX_MALE) ? 0.0080f : 0.0038f;             /* striped goth stockings    */
                 hemY = m_.y.ankleY + 0.020f; break;
        case 22: thickness = 0.0036f; hemY = m_.y.ankleY + 0.020f; break;            /* velvet bunny bodysuit + tights */
        case 23: thickness = (m_.sex == AF_SEX_MALE) ? 0.0080f : 0.0038f;             /* latex nurse stockings     */
                 hemY = m_.y.ankleY + 0.020f; break;
        case 24: thickness = 0.0085f; hemY = m_.y.ankleY + 0.030f; break;            /* heavy trench trousers     */
        case 25: thickness = 0.0036f; hemY = m_.y.crotchY - 0.014f * H; break;       /* silk goddess high-hip brief */
        case 26: thickness = 0.0038f;                                                 /* harness V-briefs          */
                 hemY = (m_.sex == AF_SEX_MALE) ? m_.y.crotchY - m_.thighLen * 0.22f : m_.y.crotchY - 0.014f * H; break;
        case 27: thickness = 0.0044f;                                                 /* valkyrie battle briefs    */
                 hemY = (m_.sex == AF_SEX_MALE) ? m_.y.crotchY - m_.thighLen * 0.26f : m_.y.crotchY - 0.014f * H; break;
        default: return 1e9f;
    }
    thickness = maxf(thickness, minLayer());
    const bool briefs = ((apparel_.outfit == 10 || apparel_.outfit == 25 || apparel_.outfit == 26 || apparel_.outfit == 27) && m_.sex != AF_SEX_MALE);
    const bool corsetStockings = ((apparel_.outfit == 11 || apparel_.outfit == 15 || apparel_.outfit == 17 ||
                                   apparel_.outfit == 18 || apparel_.outfit == 21 || apparel_.outfit == 22 ||
                                   apparel_.outfit == 23) && m_.sex != AF_SEX_MALE);
    /* Swimwear / pareo / harness / valkyrie briefs sit on the hips; everything else comes up past the waist. */
    const float topY = (apparel_.outfit == 10 || apparel_.outfit == 25 || apparel_.outfit == 26 || apparel_.outfit == 27)
        ? (m_.sex == AF_SEX_MALE ? m_.y.hipY + 0.038f * H : m_.y.hipY + 0.044f * H)
        : m_.y.waistY + 0.030f;
    if (p.y > topY + 0.05f) return p.y - topY - 0.01f;
    if (p.y < hemY - 0.05f) return hemY - p.y - 0.01f;

    /* From the hem up past the waist. The gap between the legs is air in the body's field, so the
       crotch forms by itself. */
    float domain = maxf(hemY - p.y, p.y - topY);
    if (briefs) {
        /* Sculpted V-cut high-hip string bikini / silk pareo / harness briefs:
           flattering V-dip waistband rising onto the iliac hip crests & Brazilian glute contour! */
        const float t = saturate(std::fabs(p.x) / maxf(1e-3f, m_.hip.rx * 0.96f));
        const float behind = smoothstepf(-0.015f, 0.030f, p.z - m_.hip.centreZ);
        const float vTop = lerpf(m_.y.hipY + 0.004f * H, topY, std::pow(t, 1.15f));
        const float legY = lerpf(hemY, topY - 0.018f, std::pow(t, lerpf(1.05f, 1.65f, behind)));
        domain = maxf((legY - p.y) * 0.82f, p.y - vTop);
    } else if (corsetStockings) {
        if (apparel_.outfit == 15 || apparel_.outfit == 22) {
            /* French high-cut bodysuit leg opening (Lace Teddy & Velvet Bunny) + thigh-high/sheer stockings! */
            const float t = saturate(std::fabs(p.x) / maxf(1e-3f, m_.hip.rx * 0.96f));
            const float behind = smoothstepf(-0.015f, 0.030f, p.z - m_.hip.centreZ);
            const float legY = lerpf(m_.y.crotchY - 0.014f * H, m_.y.hipY + 0.034f * H,
                                     std::pow(t, lerpf(1.08f, 1.80f, behind)));
            const float bandBody = maxf((legY - p.y) * 0.82f, p.y - topY);
            const float stockingTop = (apparel_.outfit == 22)
                ? (m_.y.hipY - 0.01f * H)
                : (m_.y.kneeY + m_.thighLen * 0.36f);
            const float bandStocking = maxf(hemY - p.y, p.y - stockingTop);
            domain = minf(bandBody, bandStocking);
        } else {
            /* Real 3D bare upper-thigh flash between shorts/miniskirt and thigh-high stockings! */
            const float shortHem = m_.y.crotchY - m_.thighLen * ((apparel_.outfit == 17) ? 0.16f : 0.18f);
            const float stockingTop = m_.y.kneeY + m_.thighLen * ((apparel_.outfit == 21) ? 0.30f : 0.35f);
            const float bandShorts = maxf(shortHem - p.y, p.y - topY);
            const float bandStocking = maxf(hemY - p.y, p.y - stockingTop);
            domain = minf(bandShorts, bandStocking);
        }
    }
    (void)H;
    return trunkAndLegs(p) - layerOffset(domain, thickness, clampf(thickness * 4.0f, 0.016f, 0.040f));
}

Vec3 BodyField::footLocalRaw(const Vec3& p, const Chain& c) const {
    /* The foot's own frame, as footShape() builds it: origin at the ankle, toe-out removed,
       forward = -Z, lateral = +side in X. */
    const float yaw = radians(7.0f) * static_cast<float>(c.side);
    const float cs = std::cos(-yaw), sn = std::sin(-yaw);
    const Vec3 r = p - c.ankle;
    return Vec3(r.x * cs - r.z * sn, r.y, r.x * sn + r.z * cs);
}

Vec3 BodyField::footLocal(const Vec3& p, const Chain& c) const {
    /*
     * Where p is on the flat foot. Without heels that is the foot's own frame. In heels the foot
     * is pitched about the ankle and its toes are bent back to lie on the floor, so the pitch is
     * undone here: behind the ball by turning the point back, in front of it by sliding it back,
     * with the two blended across the plane that bisects the bend. Everything that shapes or
     * paints a foot or a shoe goes through this, which is why a shoe pitches with its foot.
     */
    const Vec3 q = footLocalRaw(p, c);
    if (m_.heelLift <= 0.0f) return q;
    const float turnedY = q.y * heelCos_ - q.z * heelSin_;
    const float turnedZ = q.y * heelSin_ + q.z * heelCos_;
    const float slidY = q.y - heelShiftY_;
    const float slidZ = q.z - heelShiftZ_;
    const float across = (q.y - heelPivotY_) * heelBisY_ + (q.z - heelPivotZ_) * heelBisZ_;
    const float w = smoothstepf(-0.014f, 0.014f, across);
    return Vec3(q.x, lerpf(turnedY, slidY, w), lerpf(turnedZ, slidZ, w));
}

Vec3 BodyField::footPosed(const Vec3& l, const Chain& c) const {
    /* The other way, for landmarks and joints: a point of the flat foot, in the world. */
    Vec3 q = l;
    if (m_.heelLift > 0.0f) {
        if (l.z < c.ballL.z) {
            q.y = l.y + heelShiftY_;
            q.z = l.z + heelShiftZ_;
        } else {
            q.y = l.y * heelCos_ + l.z * heelSin_;
            q.z = -l.y * heelSin_ + l.z * heelCos_;
        }
    }
    const float yaw = radians(7.0f) * static_cast<float>(c.side);
    const float cs = std::cos(yaw), sn = std::sin(yaw);
    return c.ankle + Vec3(q.x * cs - q.z * sn, q.y, q.x * sn + q.z * cs);
}

int BodyField::footwearKind() const {
    /* A spacesuit comes with its boots; Hellknight/Trench come with sabatons if barefoot; Cyborg/Roman/Viking with boots. */
    if (apparel_.footwear == 0) {
        if (apparel_.outfit == 7) return 5;
        if (apparel_.outfit == 13 || apparel_.outfit == 24) return 3;
        if (apparel_.outfit == 14 || apparel_.outfit == 19 || apparel_.outfit == 20) return 2;
    }
    return apparel_.footwear;
}

float BodyField::shoeTopY() const {
    switch (footwearKind()) {
        case 1: return m_.y.ankleY + 0.024f;                    /* sneaker: below the ankle bone */
        case 2: /* Suit & overcoat wear sleek ankle-height Oxford dress boots UNDER the trouser hem! */
                if (apparel_.outfit == 3 || apparel_.outfit == 9) return m_.y.ankleY + 0.030f;
                return m_.y.ankleY + m_.shankLen * 0.46f;       /* combat/riding boot: mid-calf  */
        case 3: return m_.y.ankleY + m_.shankLen * 0.34f;       /* sabaton: over the ankle       */
        case 4: return m_.y.ankleY - 0.006f;                    /* court shoe: under the ankle   */
        case 5: return m_.y.ankleY + m_.shankLen * 0.40f;       /* suit boot                     */
        default: return 0.0f;
    }
}

float BodyField::shoeShape(const Vec3& p) const {
    const int kind = footwearKind();
    if (kind < 1 || kind > 5) return 1e9f;
    const float L = m_.footLength, W = m_.footWidth, Hf = m_.footHeight;
    float wall = 0.008f;        /* how far the upper stands off the foot                      */
    float shaft = 0.0f;         /* > 0: a shaft round the leg, standing this far off the leg  */
    float soleStep = 0.0f;      /* > 0: the sole stands this far proud of the upper           */
    float soleTop = 0.0f;       /* height of the sole's top edge above the ground             */
    switch (kind) {
        case 1: wall = 0.010f; soleStep = 0.006f; soleTop = 0.026f; break;
        case 2: wall = 0.010f; shaft = 0.012f; soleStep = 0.004f; soleTop = 0.018f; break;
        case 3: wall = 0.012f; shaft = 0.015f; break;
        case 4: wall = 0.005f; break;
        case 5: wall = 0.020f; shaft = 0.030f; soleStep = 0.006f; soleTop = 0.030f; break;
        default: break;
    }
    wall = maxf(wall, minLayer() * 0.75f);
    const float topY = shoeTopY();
    if (p.y > topY + 0.06f) return p.y - topY - 0.02f;

    float d = 1e9f;
    for (int side = -1; side <= 1; side += 2) {
        const Chain& c = chain(side);
        const float sx = static_cast<float>(side);
        /* Everything of a shoe lies within a foot length of the midfoot, or along its shaft. */
        if (shaft <= 0.0f) {
            const float away = (p - (c.ankle + c.ball) * 0.5f).length() - (L * 0.80f + 0.05f);
            if (away > 0.04f) { d = minf(d, away); continue; }
        } else if (std::fabs(p.x - c.ankle.x) > W + 0.12f) {
            d = minf(d, std::fabs(p.x - c.ankle.x) - W - 0.08f);
            continue;
        }
        const Vec3 q = footLocal(p, c);
        const float ground = footGround(c) + 0.002f;
        const float ballZ = c.ballL.z;

        /*
         * The last: the form a shoe is built on. It is the foot, inflated, with one rounded box
         * over all five toes. The shoe used to be the inflated foot alone, which kept every toe
         * as a separate bump: a sock with a sole, the same for every kind of footwear.
         */
        float last = footShape(p, c) - wall;
        {
            const Vec3 boxC(sx * W * 0.02f, ground + Hf * 0.30f, ballZ - L * 0.125f);
            const float toeBox = sdEllipsoid(q - boxC, Vec3(W * 0.52f + wall, Hf * 0.36f + wall, L * 0.205f + wall));
            last = smin(last, toeBox, 0.020f);
        }
        if (kind == 3) {
            /* Sabaton: a pointed toe, and the lames of the instep as shallow steps. */
            const Vec3 a(sx * W * 0.02f, ground + Hf * 0.26f, ballZ - L * 0.06f);
            const Vec3 b(sx * W * 0.02f, ground + 0.014f, ballZ - L * 0.44f);
            last = smin(last, sdTaperedCapsule(q, a, b, W * 0.42f, 0.011f), 0.016f);
            last -= 0.0025f * (0.5f + 0.5f * std::cos(q.z * (6.2831853f / 0.030f)));
        }
        /* The wrap round the ankle: the opening is a ring round the leg, not a hole in the top of
           the foot. The clip at topY cuts it into the collar. */
        const float wrap = (q - Vec3(0.0f, -Hf * 0.30f, 0.004f)).length() - (m_.ankleRx + wall + 0.008f);
        float solid = smin(last, wrap, 0.008f);
        if (kind == 1) {
            /* Sneaker: a padded tongue up the instep. */
            const Vec3 a(0.0f, ground + Hf * 0.78f, -L * 0.15f);
            const Vec3 b(0.0f, 0.026f, -(m_.ankleRx + 0.012f));
            solid = smin(solid, sdCapsule(q, a, b, 0.017f), 0.012f);
        }
        if (shaft > 0.0f) {
            /* A shaft: the leg, inflated, from the ankle to the top. */
            const float leg = legChain(p, c) - shaft;
            solid = smin(solid, smax(leg, (c.ankle.y - 0.030f) - p.y, 0.010f), 0.014f);
        }
        if (soleStep > 0.0f) {
            /* The sole: the lowest part of the shoe, a few millimetres proud of the upper. */
            solid = minf(solid, smax(solid - soleStep, q.y - (ground + soleTop), 0.003f));
        }
        /*
         * The shoe has to stand ON the floor. The foot's sole is already at the field's ground
         * level, so inflating it would push the sole through y = 0 and the avatar would sink into
         * its own floor plane. Clipping at y = 0 flattens the sole exactly where the ground is.
         */
        const bool raised = (kind == 4 && m_.heelLift > 0.0f);
        if (raised) {
            /*
             * A raised heel. The shoe is pitched with the foot (footLocal), so its sole is flattened
             * in the foot's frame, and the heel itself is a tapered block from under the heel bone
             * straight down to the floor.
             */
            solid = smax(solid, (ground - 0.006f) - q.y, 0.003f);
            const Vec3 l = footLocalRaw(p, c);
            const float gs = ground - 0.002f;
            const float seatY = gs * heelCos_ + c.heelL.z * heelSin_;
            const float seatZ = -gs * heelSin_ + c.heelL.z * heelCos_;
            const float floorY = m_.y.soleY - c.ankle.y;
            const Vec3 a(c.heelL.x, seatY + 0.012f, seatZ + 0.006f);
            const Vec3 b(c.heelL.x, floorY + 0.012f, seatZ - 0.002f);
            solid = smin(solid, sdTaperedCapsule(l, a, b, 0.021f, 0.0095f), 0.006f);
        }
        solid = smax(solid, -p.y, 0.0025f);
        if (kind == 4) {
            /* Court / platform stiletto: cut low over the instep, so the top of the foot shows. */
            const Vec3 cutC(0.0f, ground + Hf * 1.02f, -L * 0.16f);
            const float throat = sdEllipsoid(q - cutC, Vec3(W * 0.30f, Hf * 0.62f, L * 0.20f));
            solid = smax(solid, -throat, 0.004f);
            /* Delicate patent-leather ankle strap with side buckle just above the throat cutout. */
            if (std::fabs(p.y - (c.ankle.y + 0.010f)) < 0.022f) {
                const float legRing = legChain(p, c) - maxf(0.0055f, minLayer() * 0.78f);
                const float strapBand = smax(legRing, std::fabs(p.y - (c.ankle.y + 0.010f)) - 0.0075f, 0.0025f);
                d = minf(d, strapBand);
            }
        }
        /* The opening: level with the floor, or with the foot's own sole when it is pitched. */
        solid = smax(solid, raised ? (q.y - (topY - c.ankle.y)) : (p.y - topY), (shaft > 0.0f) ? 0.004f : 0.006f);
        d = minf(d, solid);
    }
    return d;
}

/* The pieces of a kit, so that the texture bake can tell a breastplate from a belt. */
enum GearPiece {
    GEAR_NONE = 0, GEAR_CUIRASS, GEAR_PAULDRON, GEAR_ARM, GEAR_COUTER, GEAR_FAULD, GEAR_TASSET,
    GEAR_CUISSE, GEAR_POLEYN, GEAR_GREAVE, GEAR_BELT, GEAR_SKIRT, GEAR_BRACER, GEAR_NECKRING,
    GEAR_CHESTBOX, GEAR_PACK, GEAR_GLOVE,
    GEAR_HORNS, GEAR_HELM, GEAR_CREST, GEAR_VISOR, GEAR_BUNNY_EARS, GEAR_NURSE_CAP, GEAR_CROWN,
    GEAR_DEVIL_TAIL, GEAR_BUNNY_TAIL, GEAR_DEMON_WINGS, GEAR_FEATHER_WINGS, GEAR_RAM_HORNS, GEAR_HARNESS
};

bool BodyField::hasGear() const {
    const int o = apparel_.outfit;
    if (o == 5 || o == 6 || o == 7 || o == 13 || o == 14 ||
        o == 17 || o == 18 || o == 19 || o == 20 || o == 21 || o == 22 || o == 24 || o == 26 || o == 27) {
        return true;
    }
    if ((apparel_.headgear >= 1 && apparel_.headgear <= 7) || apparel_.headgear == 9) return true;
    if (apparel_.tailWings >= 1 && apparel_.tailWings <= 5) return true;
    return false;
}

float BodyField::gearShape(const Vec3& p) const { return gearField(p, nullptr); }

float BodyField::gearField(const Vec3& p, int* pieceOut) const {
    /*
     * Equipment: the parts of a kit that are not cloth — armors, collars, gauntlets, harnesses,
     * standalone 3D headgear/horns/ears/helmets, and standalone 3D tails/wings.
     */
    if (pieceOut) *pieceOut = GEAR_NONE;
    if (!hasGear()) return 1e9f;
    const int o = apparel_.outfit;
    const float H = m_.height;
    const float layer = minLayer();
    const bool plate = (o == 5 || o == 13);
    const bool hell = (o == 13);
    const bool leather = (o == 6);
    const bool suit = (o == 7);
    const bool cyborg = (o == 14);
    float d = 1e9f;
    int piece = GEAR_NONE;
    const auto take = [&](float v, int id) { if (v < d) { d = v; piece = id; } };
    const float neckTop = m_.y.neckBaseY + 0.012f * H;
    const float plateT = maxf(hell ? 0.018f : (plate ? 0.016f : 0.013f), layer + 0.0055f);
    const float limbT = maxf(hell ? 0.014f : (plate ? 0.013f : 0.010f), layer + 0.0045f);

    if (plate || leather) {
        const float skirtHem = m_.y.crotchY - m_.thighLen * 0.34f;
        if (p.y > (plate ? m_.y.crotchY : skirtHem) - 0.06f && p.y < neckTop + 0.10f) {
            /* Breastplate and backplate, or the jerkin: sculpted to the torso. */
            const float hem = plate ? (m_.y.waistY - 0.012f * H) : (m_.y.hipY + 0.012f * H);
            float cuirass = upperShell(p, plateT, hem, neckTop, plate ? 0.009f * H : 0.026f * H, 0.0f);
            if (plate && p.z < m_.chest.centreZ && p.y > hem + 0.02f && p.y < neckTop - 0.01f) {
                /* Central breastplate keel / sternum V-ridge + Gothic fluting ribs. */
                const float keel = 0.0058f * (1.0f - smoothstepf(0.0f, 0.032f, std::fabs(p.x)));
                const float vCoord = std::fabs(p.x) - (p.y - hem) * 0.38f;
                const float flute = 0.0018f * std::cos(vCoord * (6.2831853f / 0.032f));
                cuirass -= (keel + flute);
            }
            take(cuirass, GEAR_CUIRASS);
            if (plate) {
                /* Fauld: articulated hoops below the breastplate, over the hips. */
                const float dom = maxf((m_.y.crotchY + 0.012f * H) - p.y, p.y - (m_.y.waistY - 0.004f * H));
                take(trunkAndLegs(p) - layerOffset(dom, plateT + 0.003f, 0.020f), GEAR_FAULD);
            } else {
                /* Plush dark-fur shoulder mantle collar draped naturally along the trapezius/clavicle slope. */
                {
                    const float a = m_.neck.rx + 0.078f, b = m_.neck.rz + 0.068f;
                    const float rho = std::sqrt((p.x / a) * (p.x / a) +
                                                ((p.z - m_.neck.centreZ) / b) * ((p.z - m_.neck.centreZ) / b));
                    const float radial = (rho - 1.0f) * minf(a, b);
                    const float slopeDrop = 0.026f * clampf((p.x * p.x) / maxf(1e-4f, a * a), 0.0f, 1.4f);
                    const float dy = p.y - (m_.y.neckBaseY - 0.005f * H - slopeDrop);
                    float mantle = std::sqrt(radial * radial + dy * dy) - 0.025f;
                    mantle += 0.0020f * std::sin(p.x * 135.0f) * std::sin(p.z * 135.0f);
                    take(mantle, GEAR_NECKRING);
                }
                /* A wide belt, and a skirt of straps to mid-thigh. */
                const float dom = std::fabs(p.y - m_.y.waistY) - 0.024f;
                take(trunkAndLegs(p) - layerOffset(dom, plateT + 0.005f, 0.012f), GEAR_BELT);
                take(skirtShell(p, m_.y.waistY - 0.010f, skirtHem, 1.08f, plateT + 0.004f), GEAR_SKIRT);
            }
        }
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            const float sx = static_cast<float>(side);
            /* Pauldron: sculpted deltoid shell (haute-piece blade guard on knightly plate, swept horns on Hellknight!). */
            {
                const float r = m_.deltoidR * (hell ? 1.28f : (plate ? 1.24f : 1.12f)) + limbT * 0.5f;
                const Vec3 pc(c.shoulder.x + sx * r * (hell ? 0.24f : 0.18f),
                              c.shoulder.y - r * (hell ? 0.10f : 0.04f), c.shoulder.z);
                float pad = sdEllipsoid(p - pc, Vec3(r * (hell ? 1.22f : 1.00f),
                                                     r * (hell ? 0.78f : (plate ? 0.96f : 0.82f)),
                                                     r * (hell ? 1.04f : 0.98f)));
                pad = smax(pad, (c.shoulder.y - r * (plate ? 0.68f : 0.40f)) - p.y, 0.008f);
                if (hell) {
                    /* Swept double-horned gothic blade guard along the upper pauldron crest. */
                    const Vec3 crestA(pc.x - sx * r * 0.45f, pc.y + r * 0.42f, pc.z);
                    const Vec3 crestB(pc.x + sx * r * 0.98f, pc.y + r * 0.82f, pc.z + r * 0.12f);
                    pad = smin(pad, sdTaperedCapsule(p, crestA, crestB, 0.025f, 0.0085f), 0.016f);
                } else if (plate) {
                    /* Vertical knightly haute-piece neck/blade guard ridge on inner pauldron. */
                    const Vec3 guardA(pc.x - sx * r * 0.52f, pc.y + r * 0.34f, pc.z - r * 0.38f);
                    const Vec3 guardB(pc.x - sx * r * 0.48f, pc.y + r * 0.48f, pc.z + r * 0.34f);
                    pad = smin(pad, sdCapsule(p, guardA, guardB, 0.012f), 0.010f);
                }
                take(pad, GEAR_PAULDRON);
            }
            /* Arm defences. */
            if (p.y < c.shoulder.y + 0.05f && p.y > c.wrist.y - 0.06f && sx * p.x > 0.0f) {
                const float tube = armChain(p, c) - limbT;
                const Vec3 axisU = (c.elbow - c.shoulder).normalizedOr({0.0f, -1.0f, 0.0f});
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float u = (p - c.shoulder).dot(axisU);
                const float f = (p - c.elbow).dot(axisF);
                const float U = m_.upperArmLen, F = m_.forearmLen;
                if (plate) {
                    take(smax(tube, maxf(U * 0.44f - u, u - U * 0.86f), 0.004f), GEAR_ARM);       /* rerebrace */
                    take(smax(tube, maxf(F * 0.14f - f, f - F * 0.965f), 0.004f), GEAR_ARM);      /* vambrace  */
                    take((p - c.elbow).length() - (m_.elbowR + limbT + 0.007f), GEAR_COUTER);
                } else {
                    take(smax(tube, maxf(F * 0.32f - f, f - F * 0.955f), 0.004f), GEAR_BRACER);
                }
                if (hell) {
                    take(hand(p, side) - maxf(0.0045f, layer * 0.65f), GEAR_GLOVE);
                }
            }
            /* Leg defences. */
            if (plate && p.y < m_.y.crotchY + 0.02f && p.y > m_.y.ankleY - 0.02f && sx * p.x > -0.02f) {
                const float tube = legChain(p, c) - limbT;
                take(smax(tube, maxf((m_.y.kneeY + 0.075f) - p.y, p.y - (m_.y.crotchY - 0.012f)), 0.004f), GEAR_CUISSE);
                take(smax(tube, maxf((m_.y.ankleY + 0.030f) - p.y, p.y - (m_.y.kneeY - 0.065f)), 0.004f), GEAR_GREAVE);
                const float kr = m_.kneeR + limbT + 0.004f;
                take(sdEllipsoid(p - (c.knee + Vec3(0.0f, 0.004f, -m_.kneeR * 0.42f)), Vec3(kr * 0.98f, kr * 1.08f, kr * 0.84f)), GEAR_POLEYN);
            }
            if (plate) {
                /* Tassets: angular plates hanging from the fauld over the front-outer thigh. */
                const Vec3 hj = c.hipJoint;
                const float r = m_.thighRx * 1.16f + limbT * 0.5f;
                float t = sdEllipsoid(p - Vec3(hj.x + sx * 0.010f, hj.y - m_.thighLen * 0.16f, hj.z - m_.thighRz * 0.38f),
                                      Vec3(r * 0.90f, r * 0.95f, r * 0.78f));
                t = smax(t, (hj.y - m_.thighLen * 0.40f) - p.y, 0.010f);
                take(t, GEAR_TASSET);
            }
        }
    }
    if (cyborg) {
        /* Cybernetic Exosuit (/avatar/cyborgs & /avatar/female/17.jpg):
           sculpted thoracic titanium plating, central glowing arc core, dorsal exo-spine,
           deltoid/bicep actuators, cyber-gauntlets, and shin exo-shells! */
        const float exoT = maxf(0.0115f, layer + 0.0045f);
        if (p.y > m_.y.waistY - 0.02f * H && p.y < neckTop + 0.05f) {
            /* Sculpted high-cut thoracic plating leaving waist carbon-weave visible. */
            const float chestHem = lerpf(m_.y.waistY, m_.y.underbustY, 0.48f);
            take(upperShell(p, exoT, chestHem, neckTop, 0.008f * H, 0.0f), GEAR_CUIRASS);
            /* Glowing thoracic power core node on the sternum. */
            take(sdEllipsoid(p - Vec3(0.0f, suitBoxY_, suitFrontZ_ - 0.008f),
                             Vec3(0.036f, 0.036f, 0.018f)), GEAR_CHESTBOX);
            /* Articulated dorsal cyber-spine column from C7 down to L4! */
            const Vec3 spineTop(0.0f, m_.y.neckBaseY - 0.010f * H, suitBackZ_ + 0.012f);
            const Vec3 spineBot(0.0f, m_.y.waistY + 0.010f * H, m_.waist.centreZ + m_.waist.rz + 0.014f);
            float spine = sdTaperedCapsule(p, spineTop, spineBot, 0.028f, 0.021f);
            spine -= 0.0030f * std::cos((p.y - m_.y.waistY) * (6.2831853f / 0.028f));
            take(spine, GEAR_PACK);
            /* Pelvic cyber-belt ring. */
            const float beltDom = std::fabs(p.y - (m_.y.hipY + 0.022f * H)) - 0.016f;
            take(trunkAndLegs(p) - layerOffset(beltDom, exoT, 0.012f), GEAR_BELT);
        }
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            const float sx = static_cast<float>(side);
            /* Sleek cybernetic deltoid housing. */
            const float r = m_.deltoidR * 1.15f + exoT * 0.45f;
            const Vec3 pc(c.shoulder.x + sx * r * 0.14f, c.shoulder.y - r * 0.06f, c.shoulder.z);
            float pad = sdEllipsoid(p - pc, Vec3(r * 0.94f, r * 0.90f, r * 0.92f));
            pad = smax(pad, (c.shoulder.y - r * 0.56f) - p.y, 0.006f);
            take(pad, GEAR_PAULDRON);
            /* Forearm cyber-gauntlets. */
            if (p.y < c.elbow.y + 0.03f && p.y > c.wrist.y - 0.05f && sx * p.x > 0.0f) {
                const float tube = armChain(p, c) - exoT * 0.90f;
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                take(smax(tube, maxf(m_.forearmLen * 0.16f - f, f - m_.forearmLen * 0.96f), 0.004f), GEAR_BRACER);
            }
            /* Lower-leg shin exo-plates. */
            if (p.y < m_.y.kneeY + 0.04f && p.y > m_.y.ankleY - 0.01f && sx * p.x > -0.02f) {
                const float tube = legChain(p, c) - exoT * 0.92f;
                take(smax(tube, maxf((m_.y.ankleY + 0.030f) - p.y, p.y - (m_.y.kneeY - 0.030f)), 0.004f), GEAR_GREAVE);
            }
        }
    }
    if (suit) {
        /* The neck ring the helmet locks onto. */
        {
            const float a = m_.neck.rx + 0.048f, b = m_.neck.rz + 0.052f;
            const float rho = std::sqrt((p.x / a) * (p.x / a) + ((p.z - m_.neck.centreZ) / b) * ((p.z - m_.neck.centreZ) / b));
            const float radial = (rho - 1.0f) * minf(a, b);
            const float dy = p.y - (m_.y.neckBaseY + 0.020f * H);
            take(std::sqrt(radial * radial + dy * dy) - 0.018f, GEAR_NECKRING);
        }
        /* Sleeker telemetry unit on the front, compact life-support pack on the back. */
        take(sdRoundBox(p - Vec3(0.0f, suitBoxY_, suitFrontZ_ - 0.014f), Vec3(0.076f, 0.050f, 0.026f), 0.009f), GEAR_CHESTBOX);
        take(sdRoundBox(p - Vec3(0.0f, m_.y.bustY + 0.004f * H, suitBackZ_ + 0.048f), Vec3(0.132f, 0.195f, 0.050f), 0.024f), GEAR_PACK);
        /* Gloves. */
        for (int side = -1; side <= 1; side += 2) {
            take(hand(p, side) - maxf(0.0055f, layer * 0.72f), GEAR_GLOVE);
        }
    }

    /* --- Harley Jester (17) & Devil Succubus (18) & Velvet Bunny (22): Chokers, Cuffs & Belts --- */
    if (o == 17 || o == 18 || o == 22) {
        const float collarT = maxf(0.0068f, layer + 0.0018f);
        const float collarY = m_.y.neckBaseY + 0.024f * H;
        if (std::fabs(p.y - collarY) < 0.036f) {
            const float neckRing = smax(head(p) - collarT, std::fabs(p.y - collarY) - 0.0115f, 0.0025f);
            take(neckRing, GEAR_NECKRING);
            if (o == 22 && p.z < m_.neck.centreZ && std::fabs(p.x) < 0.042f && std::fabs(p.y - (collarY - 0.002f)) < 0.022f) {
                /* Sculpted 3D satin tuxedo bow-tie wings & centre knot proud of the white wing collar! */
                const Vec3 bowC(0.0f, collarY - 0.002f, m_.neck.centreZ - m_.neck.rz - 0.016f);
                const float knot = sdEllipsoid(p - bowC, Vec3(0.010f, 0.010f, 0.010f));
                const float wing = sdRoundBox(p - Vec3(0.0f, bowC.y, bowC.z + 0.002f), Vec3(0.028f, 0.012f, 0.008f), 0.004f);
                take(smin(knot, wing, 0.004f), GEAR_CHESTBOX);
            }
        }
        if (o == 17) {
            /* Angled pyramid-studded Harley hip belt! */
            const float tiltY = m_.y.waistY - 0.016f * H + 0.09f * p.x;
            if (std::fabs(p.y - tiltY) < 0.040f) {
                const float dom = std::fabs(p.y - tiltY) - 0.017f;
                take(trunkAndLegs(p) - layerOffset(dom, maxf(0.0095f, layer + 0.003f), 0.010f), GEAR_BELT);
            }
        }
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            if (p.y < c.elbow.y + 0.03f && p.y > c.wrist.y - 0.04f && static_cast<float>(side) * p.x > 0.0f) {
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                const float F = m_.forearmLen;
                const float loF = (o == 22) ? (F * 0.74f) : ((o == 17) ? (F * 0.44f) : (F * 0.24f));
                const float cuffT = maxf((o == 22) ? 0.0085f : 0.0080f, layer + 0.0025f);
                take(smax(armChain(p, c) - cuffT, maxf(loF - f, f - F * 0.965f), 0.0035f), GEAR_BRACER);
            }
        }
    }

    /* --- Imperial Roman Centurion / Hoplite (19): Bronze Musculata Cuirass, Epomis & Pteruges --- */
    if (o == 19) {
        const float romT = maxf(0.0145f, layer + 0.0050f);
        const float skirtHem = m_.y.crotchY - m_.thighLen * 0.34f;
        if (p.y > skirtHem - 0.05f && p.y < neckTop + 0.08f) {
            const float hem = m_.y.waistY - 0.006f * H;
            float cuirass = upperShell(p, romT, hem, neckTop, 0.016f * H, 0.0f);
            /* Sculpted anatomical pectoral crest & linea alba ridge on Roman bronze lorica musculata! */
            if (p.z < m_.chest.centreZ && p.y > hem + 0.02f && p.y < m_.y.bustY + 0.02f) {
                const float abGroove = 0.0024f * std::cos((p.y - hem) * (6.2831853f / 0.046f)) *
                                       (1.0f - smoothstepf(0.015f, 0.095f, std::fabs(p.x)));
                cuirass -= abGroove;
            }
            take(cuirass, GEAR_CUIRASS);
            /* Cingulum militare studded belt + fluted leather pteruges skirt straps! */
            const float beltDom = std::fabs(p.y - m_.y.waistY) - 0.022f;
            take(trunkAndLegs(p) - layerOffset(beltDom, romT + 0.005f, 0.010f), GEAR_BELT);
            float pteruges = skirtShell(p, m_.y.waistY - 0.008f, skirtHem, 1.12f, romT + 0.003f);
            const float angle = std::atan2(p.x, -(p.z - m_.hip.centreZ));
            pteruges += 0.0032f * (0.5f - 0.5f * std::cos(angle * 20.0f)); /* 20 distinct leather pteruges strips! */
            take(pteruges, GEAR_SKIRT);
        }
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            const float sx = static_cast<float>(side);
            /* Layered lorica segmentata curved shoulder plates! */
            const float r = m_.deltoidR * 1.22f + limbT * 0.45f;
            const Vec3 pc(c.shoulder.x + sx * r * 0.16f, c.shoulder.y - r * 0.02f, c.shoulder.z);
            float pad = sdEllipsoid(p - pc, Vec3(r * 1.04f, r * 0.90f, r * 0.98f));
            pad = smax(pad, (c.shoulder.y - r * 0.58f) - p.y, 0.006f);
            pad -= 0.0020f * std::cos((c.shoulder.y - p.y) * (6.2831853f / 0.028f));
            take(pad, GEAR_PAULDRON);
            /* Embossed bronze forearm bracers & shin ocreae greaves! */
            if (p.y < c.elbow.y + 0.02f && p.y > c.wrist.y - 0.04f && sx * p.x > 0.0f) {
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                take(smax(armChain(p, c) - limbT, maxf(m_.forearmLen * 0.24f - f, f - m_.forearmLen * 0.95f), 0.004f), GEAR_BRACER);
            }
            if (p.y < m_.y.kneeY + 0.05f && p.y > m_.y.ankleY - 0.01f && sx * p.x > -0.02f) {
                take(smax(legChain(p, c) - limbT, maxf((m_.y.ankleY + 0.028f) - p.y, p.y - (m_.y.kneeY + 0.018f)), 0.004f), GEAR_GREAVE);
            }
        }
    }

    /* --- Nordic Viking / Valkyrie (20): Plush Wolf-Fur Capelet Mantle, Cross-Harness & Kilt --- */
    if (o == 20) {
        const float vikT = maxf(0.0125f, layer + 0.0045f);
        const float skirtHem = m_.y.crotchY - m_.thighLen * 0.36f;
        if (p.y > skirtHem - 0.05f && p.y < neckTop + 0.10f) {
            /* Plush shoulder-hugging wolf/bear fur capelet draped directly across trapezius & deltoid caps! */
            {
                float mantle = upperShell(p, vikT + 0.020f, m_.y.shoulderY - 0.052f * H,
                                          m_.y.neckBaseY + 0.020f * H, 0.042f * H, m_.upperArmLen * 0.24f);
                /* Open deep V over sternum so leather cross-straps show clearly on the chest! */
                if (p.z < m_.chest.centreZ) {
                    const float sternV = 0.068f - std::fabs(p.x) - (p.y - m_.y.shoulderY) * 0.35f;
                    mantle = smax(mantle, sternV, 0.014f);
                }
                mantle += 0.0032f * std::sin(p.x * 118.0f) * std::sin(p.z * 118.0f + p.y * 85.0f);
                take(mantle, GEAR_NECKRING);
            }
            /* Cross-strapped Nordic leather chest baldric + wide rune war belt + layered fur/leather kilt! */
            const float cross1 = std::fabs(p.x - (p.y - m_.y.bustY) * 0.62f) - 0.022f;
            const float cross2 = std::fabs(p.x + (p.y - m_.y.bustY) * 0.62f) - 0.022f;
            const float strapDom = maxf(minf(cross1, cross2), maxf(m_.y.waistY - p.y, p.y - neckTop));
            take(trunkAndLegs(p) - layerOffset(strapDom, vikT, 0.010f), GEAR_CUIRASS);
            const float beltDom = std::fabs(p.y - m_.y.waistY) - 0.030f;
            take(trunkAndLegs(p) - layerOffset(beltDom, vikT + 0.006f, 0.012f), GEAR_BELT);
            float kilt = skirtShell(p, m_.y.waistY - 0.010f, skirtHem, 1.14f, vikT + 0.004f);
            if (p.z < m_.hip.centreZ && std::fabs(p.x) > 0.045f && std::fabs(p.x) < 0.085f) {
                kilt += 0.003f; /* front thigh panel splits */
            }
            take(kilt, GEAR_SKIRT);
        }
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            if (p.y < c.elbow.y + 0.02f && p.y > c.wrist.y - 0.04f && static_cast<float>(side) * p.x > 0.0f) {
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                take(smax(armChain(p, c) - limbT, maxf(m_.forearmLen * 0.22f - f, f - m_.forearmLen * 0.96f), 0.004f), GEAR_BRACER);
            }
        }
    }

    /* --- Heavy Ballistic Trench Armor / Sappenpanzer (24): Blast Collar + Lobster Iron Cuirass --- */
    if (o == 24) {
        const float trT = maxf(0.0185f, layer + 0.0065f);
        if (p.y > m_.y.crotchY - m_.thighLen * 0.28f - 0.05f && p.y < neckTop + 0.12f) {
            /* High ballistic steel blast gorget around lower jaw/neck! */
            {
                const float a = m_.neck.rx + 0.050f, b = m_.neck.rz + 0.052f;
                const float rho = std::sqrt((p.x / a) * (p.x / a) + ((p.z - m_.neck.centreZ) / b) * ((p.z - m_.neck.centreZ) / b));
                const float radial = (rho - 1.0f) * minf(a, b);
                const float dy = maxf((m_.y.neckBaseY + 0.004f * H) - p.y, p.y - (m_.y.neckBaseY + 0.042f * H));
                take(maxf(std::fabs(radial) - 0.011f, dy), GEAR_NECKRING);
            }
            /* Heavy Sappenpanzer iron breastplate + 3-tier overlapping abdominal/groin apron lames! */
            const float chestHem = m_.y.waistY + 0.005f * H;
            float sappen = upperShell(p, trT, chestHem, neckTop, 0.008f * H, 0.0f);
            take(sappen, GEAR_CUIRASS);
            const float apronBot = m_.y.crotchY - m_.thighLen * 0.20f;
            float fauldDom = maxf(apronBot - p.y, p.y - (chestHem + 0.010f));
            if (p.z > m_.hip.centreZ + 0.01f && p.y < m_.y.hipY) fauldDom = maxf(fauldDom, p.z - m_.hip.centreZ);
            float apron = trunkAndLegs(p) - layerOffset(fauldDom, trT + 0.004f, 0.014f);
            apron -= 0.0032f * (0.5f + 0.5f * std::cos((chestHem - p.y) * (6.2831853f / 0.052f)));
            take(apron, GEAR_FAULD);
        }
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            const float sx = static_cast<float>(side);
            const float r = m_.deltoidR * 1.28f + limbT * 0.5f;
            const Vec3 pc(c.shoulder.x + sx * r * 0.20f, c.shoulder.y - r * 0.05f, c.shoulder.z);
            float pad = sdEllipsoid(p - pc, Vec3(r * 1.05f, r * 0.98f, r * 1.02f));
            pad = smax(pad, (c.shoulder.y - r * 0.65f) - p.y, 0.006f);
            take(pad, GEAR_PAULDRON);
            if (p.y < c.elbow.y + 0.03f && p.y > c.wrist.y - 0.04f && sx * p.x > 0.0f) {
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                take(smax(armChain(p, c) - limbT * 1.08f, maxf(m_.forearmLen * 0.14f - f, f - m_.forearmLen * 0.96f), 0.004f), GEAR_ARM);
            }
            if (p.y < m_.y.kneeY + 0.07f && p.y > m_.y.ankleY - 0.01f && sx * p.x > -0.02f) {
                take(smax(legChain(p, c) - limbT * 1.08f, maxf((m_.y.ankleY + 0.028f) - p.y, p.y - (m_.y.kneeY - 0.055f)), 0.004f), GEAR_GREAVE);
                const float kr = m_.kneeR + limbT + 0.006f;
                take(sdEllipsoid(p - (c.knee + Vec3(0.0f, 0.004f, -m_.kneeR * 0.44f)), Vec3(kr, kr * 1.10f, kr * 0.88f)), GEAR_POLEYN);
            }
        }
    }

    /* --- Sculpted Leather & O-Ring Body Harness (26) --- */
    if (o == 26) {
        const float harT = maxf(0.0065f, layer + 0.0018f);
        const float collarY = m_.y.neckBaseY + 0.020f * H;
        /* Choker collar + vertical sternum strap + waist belt + twin thigh garter rings! */
        if (p.y > m_.y.kneeY && p.y < collarY + 0.03f) {
            if (std::fabs(p.y - collarY) < 0.030f) {
                take(smax(head(p) - harT, std::fabs(p.y - collarY) - 0.0105f, 0.002f), GEAR_HARNESS);
            }
            const float sternDom = maxf(std::fabs(p.x) - 0.012f, maxf(m_.y.waistY - p.y, p.y - collarY));
            const float waistDom = std::fabs(p.y - (m_.y.waistY + 0.006f * H)) - 0.012f;
            const float chestBandDom = std::fabs(p.y - (m_.y.bustY + 0.038f * H)) - 0.010f;
            const float bodyStraps = minf(sternDom, minf(waistDom, chestBandDom));
            take(trunkAndLegs(p) - layerOffset(bodyStraps, harT, 0.008f), GEAR_HARNESS);
            /* Twin mid-thigh leather garter rings + vertical front garter drops! */
            const float garterY = m_.y.kneeY + m_.thighLen * 0.44f;
            const float garterRing = std::fabs(p.y - garterY) - 0.011f;
            const float garterDrop = maxf(std::fabs(std::fabs(p.x) - m_.legSeparation * 1.02f) - 0.010f,
                                          maxf(garterY - p.y, p.y - (m_.y.waistY + 0.006f * H)));
            take(trunkAndLegs(p) - layerOffset(minf(garterRing, garterDrop), harT, 0.008f), GEAR_HARNESS);
        }
    }

    /* --- Victorian Gothic Doll (21) & Dark Valkyrie (27): Velvet/Silver Choker & Blood-Ruby Pendant --- */
    if (o == 21 || o == 27) {
        const float collarT = maxf(0.0068f, layer + 0.0018f);
        const float collarY = m_.y.neckBaseY + 0.024f * H;
        if (std::fabs(p.y - (collarY - 0.010f)) < 0.048f) {
            const float neckRing = smax(head(p) - collarT, std::fabs(p.y - collarY) - 0.0110f, 0.0025f);
            take(neckRing, GEAR_NECKRING);
            /* Faceted Blood-Ruby teardrop pendant nestled at the front hollow of the throat! */
            if (p.z < m_.neck.centreZ && std::fabs(p.x) < 0.024f) {
                const float frontZ = m_.neck.centreZ - m_.neck.rz - collarT;
                const Vec3 rubyTop(0.0f, collarY - 0.004f, frontZ - 0.004f);
                const Vec3 rubyBot(0.0f, collarY - 0.023f, frontZ - 0.008f);
                const float rubyDrop = sdTaperedCapsule(p, rubyTop, rubyBot, 0.0065f, 0.0095f);
                take(rubyDrop, GEAR_CHESTBOX);
            }
        }
        if (o == 21) {
            /* Delicate Victorian laced gothic wrist cuffs! */
            for (int side = -1; side <= 1; side += 2) {
                const Chain& c = chain(side);
                if (p.y < c.elbow.y + 0.02f && p.y > c.wrist.y - 0.03f && static_cast<float>(side) * p.x > 0.0f) {
                    const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                    const float f = (p - c.elbow).dot(axisF);
                    const float F = m_.forearmLen;
                    const float cuffT = maxf(0.0076f, layer + 0.0020f);
                    take(smax(armChain(p, c) - cuffT, maxf(F * 0.72f - f, f - F * 0.96f), 0.0032f), GEAR_BRACER);
                }
            }
        }
    }

    /* --- Dark Valkyrie Armoured Gothic Corset Plate, Spiked Pauldrons, Bracers & Heeled Greaves (27) --- */
    if (o == 27) {
        const float plateT = maxf(0.0075f, layer + 0.0022f);
        /* Sculpted V-pointed steel waist-cincher & gothic corset breastplate crest! */
        if (p.y > m_.y.hipY - 0.04f && p.y < m_.y.bustY + 0.07f * H) {
            const float vDip = 0.042f * H * std::exp(-(p.x * p.x) / (0.045f * 0.045f));
            const float band = maxf((m_.y.hipY + 0.022f * H - vDip) - p.y,
                                    p.y - (m_.y.waistY + 0.056f * H + vDip * 0.45f));
            take(torso(p) - layerOffset(band, plateT, 0.010f), GEAR_CUIRASS);
        }
        /* Bilateral swept spiked gothic wing-pauldrons, sculpted forearm bracers & knee-high plate greaves! */
        for (int side = -1; side <= 1; side += 2) {
            const Chain& c = chain(side);
            const float sx = static_cast<float>(side);
            const float r = m_.deltoidR * 1.18f + plateT * 0.5f;
            const Vec3 pc(c.shoulder.x + sx * r * 0.22f, c.shoulder.y + r * 0.04f, c.shoulder.z);
            float pad = sdEllipsoid(p - pc, Vec3(r * 1.08f, r * 0.88f, r * 0.96f));
            pad = smax(pad, (c.shoulder.y - r * 0.52f) - p.y, 0.006f);
            /* Swept gothic upper blade fin rising cleanly off the pauldron crest. */
            const Vec3 finA(c.shoulder.x + sx * r * 0.35f, c.shoulder.y + r * 0.45f, c.shoulder.z);
            const Vec3 finB(c.shoulder.x + sx * (r * 1.25f), c.shoulder.y + r * 1.12f, c.shoulder.z + 0.028f);
            pad = smin(pad, sdTaperedCapsule(p, finA, finB, 0.015f, 0.0055f), 0.006f);
            take(pad, GEAR_PAULDRON);
            if (p.y < c.elbow.y + 0.02f && p.y > c.wrist.y - 0.03f && sx * p.x > 0.0f) {
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                take(smax(armChain(p, c) - plateT * 0.92f,
                          maxf(m_.forearmLen * 0.22f - f, f - m_.forearmLen * 0.94f), 0.004f), GEAR_ARM);
            }
            if (p.y < m_.y.kneeY + 0.09f && p.y > m_.y.ankleY - 0.01f && sx * p.x > -0.02f) {
                take(smax(legChain(p, c) - plateT * 0.96f,
                          maxf((m_.y.ankleY + 0.020f) - p.y, p.y - (m_.y.kneeY - 0.015f)), 0.004f), GEAR_GREAVE);
                const float kr = m_.kneeR + plateT + 0.005f;
                const Vec3 poleynC = c.knee + Vec3(0.0f, 0.014f, -m_.kneeR * 0.48f);
                float poleyn = sdEllipsoid(p - poleynC, Vec3(kr * 0.92f, kr * 1.24f, kr * 0.82f));
                poleyn = smin(poleyn, sdTaperedCapsule(p, poleynC, poleynC + Vec3(0.0f, kr * 1.15f, -0.010f), 0.016f, 0.006f), 0.005f);
                take(poleyn, GEAR_POLEYN);
            }
        }
    }

    /* =====================================================================================
     * Standalone 3D Headgear / Horns / Ears / Helmets (apparel_.headgear = 1..7, 9)
     * ===================================================================================== */
    if ((apparel_.headgear >= 1 && apparel_.headgear <= 7) || apparel_.headgear == 9) {
        const float headH = m_.y.crownY - m_.y.chinY;
        const float crown = m_.y.crownY;
        const float zc = m_.head.centreZ;
        if (p.y > m_.y.chinY - 0.06f && p.y < crown + 0.28f) {
            switch (apparel_.headgear) {
                case 1: { /* Devil / Succubus Curved Ridged Horns */
                    for (int s = 0; s < 2; ++s) {
                        const float sx = (s == 0) ? 1.0f : -1.0f;
                        const Vec3 p0(sx * m_.head.rx * 0.54f, crown - headH * 0.14f, zc - m_.head.rz * 0.44f);
                        const Vec3 p1(sx * (m_.head.rx * 0.96f + 0.018f), crown + 0.042f, zc - m_.head.rz * 0.28f);
                        const Vec3 p2(sx * (m_.head.rx * 1.12f + 0.026f), crown + 0.118f, zc + m_.head.rz * 0.05f);
                        const Vec3 p3(sx * (m_.head.rx * 0.88f + 0.018f), crown + 0.172f, zc + m_.head.rz * 0.34f);
                        float horn = smin(sdTaperedCapsule(p, p0, p1, 0.021f, 0.016f),
                                          smin(sdTaperedCapsule(p, p1, p2, 0.016f, 0.011f),
                                               sdTaperedCapsule(p, p2, p3, 0.011f, 0.0055f), 0.008f), 0.008f);
                        horn -= 0.0014f * std::cos((p.y - p0.y) * 210.0f); /* organic keratin horn rings! */
                        take(horn, GEAR_HORNS);
                    }
                    break;
                }
                case 2: { /* Imperial Roman Centurion Galea Helmet + Crimson Crista Crest */
                    const float helmT = maxf(0.011f, layer + 0.0035f);
                    const float skullD = skull(p);
                    /* Bowl above brow + back nape lobster guard + hinged bucculae cheek-guards! */
                    float cutPlane = (browRidge_.y + 0.010f) - p.y;
                    if (p.z > zc + 0.01f) cutPlane = (m_.y.chinY + headH * 0.08f) - p.y; /* deep nape guard */
                    float bowl = smax(skullD - helmT, cutPlane, 0.005f);
                    /* Projecting angled Roman brow visor peak. */
                    const Vec3 peakC(0.0f, browRidge_.y + 0.020f, zc - m_.head.rz * 0.88f);
                    const float visorPeak = smax(sdEllipsoid(p - peakC, Vec3(m_.head.rx * 1.06f, 0.014f, 0.055f)),
                                                 -(skullD - 0.002f), 0.004f);
                    bowl = smin(bowl, visorPeak, 0.006f);
                    /* Hinged anatomical cheek-guards framing the jaw while leaving eyes/nose/mouth open! */
                    for (int s = 0; s < 2; ++s) {
                        const float sx = (s == 0) ? 1.0f : -1.0f;
                        const Vec3 ca(sx * m_.head.rx * 0.94f, m_.y.eyeY - 0.008f, zc - m_.head.rz * 0.18f);
                        const Vec3 cb(sx * m_.jaw.rx * 0.82f, m_.y.chinY + 0.024f, zc - m_.head.rz * 0.56f);
                        bowl = smin(bowl, sdTaperedCapsule(p, ca, cb, 0.022f, 0.015f), 0.008f);
                    }
                    take(bowl, GEAR_HELM);
                    /* Majestic longitudinal horsehair crista plume atop the bronze crest-holder! */
                    const Vec3 crestC(0.0f, crown + 0.068f, zc + 0.015f);
                    float crest = sdEllipsoid(p - crestC, Vec3(0.022f, 0.062f, m_.head.rz * 1.24f));
                    crest = smax(crest, (crown + 0.008f) - p.y, 0.006f);
                    take(crest, GEAR_CREST);
                    break;
                }
                case 3: { /* Articulated Gothic Knight Sallet / Close-Visor Helm */
                    const float helmT = maxf(0.012f, layer + 0.004f);
                    const float skullD = head(p);
                    float helm = smax(skullD - helmT, (m_.y.chinY - 0.012f) - p.y, 0.006f);
                    /* Pointed Gothic houndskull/sallet beak visor over the face! */
                    const Vec3 beakTip(0.0f, m_.y.eyeY - headH * 0.16f, zc - m_.head.rz * 1.34f);
                    const Vec3 beakBase(0.0f, m_.y.eyeY - headH * 0.04f, zc - m_.head.rz * 0.72f);
                    helm = smin(helm, sdTaperedCapsule(p, beakBase, beakTip, m_.head.rx * 0.78f, 0.018f), 0.014f);
                    take(helm, GEAR_HELM);
                    break;
                }
                case 4: { /* Plush Velvet Club Bunny Ears + Satin Headband */
                    const float bandR = m_.head.rx * 1.05f;
                    if (std::fabs(p.z - (zc - 0.012f)) < 0.024f && p.y > earCentre_[0].y) {
                        take(smax(skull(p) - maxf(0.007f, layer), std::fabs(p.z - (zc - 0.012f)) - 0.012f, 0.003f), GEAR_HELM);
                    }
                    for (int s = 0; s < 2; ++s) {
                        const float sx = (s == 0) ? 1.0f : -1.0f;
                        const float cock = (s == 0) ? 0.036f : 0.016f; /* charming slight ear tilt! */
                        const Vec3 e0(sx * m_.head.rx * 0.44f, crown - 0.006f, zc - 0.012f);
                        const Vec3 e1(sx * (m_.head.rx * 0.56f + cock * 0.4f), crown + 0.095f, zc - 0.006f);
                        const Vec3 e2(sx * (m_.head.rx * 0.64f + cock), crown + 0.185f, zc - 0.022f);
                        const Vec3 qFlat(p.x, p.y, zc - 0.012f + (p.z - (zc - 0.012f)) * 1.85f);
                        const Vec3 e0F(e0.x, e0.y, zc - 0.012f), e1F(e1.x, e1.y, zc - 0.012f), e2F(e2.x, e2.y, zc - 0.012f);
                        float ear = smin(sdTaperedCapsule(qFlat, e0F, e1F, 0.025f, 0.030f),
                                         sdTaperedCapsule(qFlat, e1F, e2F, 0.030f, 0.014f), 0.012f) / 1.45f;
                        take(ear, GEAR_BUNNY_EARS);
                    }
                    (void)bandR;
                    break;
                }
                case 5: { /* Crisp Folded Winged Nurse Cap */
                    const Vec3 capC(0.0f, crown + 0.026f, zc - 0.018f);
                    float cap = sdRoundBox(p - capC, Vec3(m_.head.rx * 0.86f, 0.030f, m_.head.rz * 0.48f), 0.008f);
                    /* Flared crisp upper corners of classic retro nurse cap! */
                    const float flareX = m_.head.rx * (0.80f + 2.8f * maxf(0.0f, p.y - crown));
                    cap = maxf(cap, std::fabs(p.x) - flareX);
                    cap = smax(cap, -(skull(p) - 0.002f), 0.004f);
                    take(cap, GEAR_NURSE_CAP);
                    break;
                }
                case 6: { /* Gothic Rose & Cathedral Spike Halo Crown */
                    const Vec3 bandC(0.0f, crown - headH * 0.06f, zc - 0.018f);
                    float tiara = smax(skull(p) - maxf(0.009f, layer + 0.002f),
                                       std::fabs(p.y - bandC.y - 0.018f * saturate(-(p.z - zc) / m_.head.rz)) - 0.012f, 0.003f);
                    /* 5 radiating gothic cathedral halo spikes + 3 sculpted front roses! */
                    for (int k = -2; k <= 2; ++k) {
                        const float ang = static_cast<float>(k) * 0.34f;
                        const Vec3 sBase(std::sin(ang) * m_.head.rx * 0.96f, crown - 0.005f, zc - std::cos(ang) * m_.head.rz * 0.86f);
                        const float len = (k == 0) ? 0.092f : ((std::abs(k) == 1) ? 0.072f : 0.054f);
                        const Vec3 sTip = sBase + Vec3(std::sin(ang) * len * 0.55f, len, -std::cos(ang) * len * 0.18f);
                        tiara = smin(tiara, sdTaperedCapsule(p, sBase, sTip, 0.0095f, 0.0045f), 0.005f);
                    }
                    for (int r = -1; r <= 1; ++r) {
                        const Vec3 roseC(static_cast<float>(r) * 0.036f, crown - headH * 0.035f, zc - m_.head.rz * 0.96f);
                        tiara = smin(tiara, sdEllipsoid(p - roseC, Vec3(0.016f, 0.015f, 0.014f)), 0.004f);
                    }
                    take(tiara, GEAR_CROWN);
                    break;
                }
                case 7: { /* Sleek Glowing Cyber Optic Visor & Cranial Halo */
                    const Vec3 vC(0.0f, m_.y.eyeY + 0.002f, zc - m_.head.rz * 0.62f);
                    float visor = smax(head(p) - maxf(0.010f, layer + 0.003f),
                                       maxf(std::fabs(p.y - vC.y) - 0.020f, p.z - (zc + 0.015f)), 0.004f);
                    /* Temple neural-link pods. */
                    for (int s = 0; s < 2; ++s) {
                        const float sx = (s == 0) ? 1.0f : -1.0f;
                        visor = smin(visor, sdEllipsoid(p - Vec3(sx * m_.head.rx * 1.06f, m_.y.eyeY + 0.004f, zc - 0.01f),
                                                        Vec3(0.014f, 0.022f, 0.028f)), 0.005f);
                    }
                    take(visor, GEAR_VISOR);
                    break;
                }
                case 9: { /* Swept Royal Ram / Arch-Succubus Spiral Horns with Ornamental Rings */
                    for (int s = 0; s < 2; ++s) {
                        const float sx = (s == 0) ? 1.0f : -1.0f;
                        const Vec3 p0(sx * m_.head.rx * 0.62f, crown - headH * 0.16f, zc - m_.head.rz * 0.26f);
                        const Vec3 p1(sx * (m_.head.rx * 1.18f + 0.018f), crown + 0.025f, zc + m_.head.rz * 0.10f);
                        const Vec3 p2(sx * (m_.head.rx * 1.48f + 0.030f), m_.y.eyeY + 0.015f, zc + m_.head.rz * 0.44f);
                        const Vec3 p3(sx * (m_.head.rx * 1.44f + 0.028f), m_.y.chinY + headH * 0.16f, zc - m_.head.rz * 0.02f);
                        const Vec3 p4(sx * (m_.head.rx * 1.66f + 0.038f), m_.y.chinY + headH * 0.28f, zc - m_.head.rz * 0.50f);
                        float horn = smin(sdTaperedCapsule(p, p0, p1, 0.024f, 0.020f),
                                          sdTaperedCapsule(p, p1, p2, 0.020f, 0.016f), 0.010f);
                        horn = smin(horn, sdTaperedCapsule(p, p2, p3, 0.016f, 0.012f), 0.010f);
                        horn = smin(horn, sdTaperedCapsule(p, p3, p4, 0.012f, 0.0055f), 0.008f);
                        horn -= 0.0016f * std::cos(((p.y - p0.y) * 165.0f) + ((p.z - p0.z) * 120.0f));
                        /* Sculpted royal metallic collar bands wrapping the upper horn spiral. */
                        const Vec3 bandA = p0.lerp(p1, 0.58f);
                        const Vec3 bandB = p1.lerp(p2, 0.46f);
                        horn = smin(horn, sdEllipsoid(p - bandA, Vec3(0.025f, 0.025f, 0.025f)), 0.004f);
                        horn = smin(horn, sdEllipsoid(p - bandB, Vec3(0.021f, 0.021f, 0.021f)), 0.004f);
                        take(horn, GEAR_RAM_HORNS);
                    }
                    break;
                }
                default: break;
            }
        }
    }

    /* =====================================================================================
     * Standalone 3D Tails & Wings (1=Devil Tail, 2=Bunny Tail, 3=Bat Wings, 4=Bat+Tail, 5=Feathered Wings)
     * ===================================================================================== */
    if (apparel_.tailWings == 1 || apparel_.tailWings == 4) {
        /* Devil Spade Whip Tail curving gracefully from sacrum out & up to the +X side! */
        const Vec3 t0(0.0f, m_.y.hipY + 0.020f * H, m_.hip.centreZ + m_.hip.rz * 0.92f);
        const Vec3 t1(0.045f, m_.y.hipY - 0.055f * H, t0.z + 0.105f);
        const Vec3 t2(0.135f, m_.y.hipY - 0.010f * H, t0.z + 0.145f);
        const Vec3 t3(0.185f, m_.y.waistY + 0.030f * H, t0.z + 0.110f);
        float tail = smin(sdTaperedCapsule(p, t0, t1, 0.015f, 0.011f),
                          smin(sdTaperedCapsule(p, t1, t2, 0.011f, 0.0095f),
                               sdTaperedCapsule(p, t2, t3, 0.0095f, 0.0085f), 0.008f), 0.008f);
        /* Sculpted spade/heart arrowhead tip at t3! */
        const Vec3 tipApex = t3 + Vec3(0.026f, 0.042f, -0.010f);
        const float spadeL = sdTaperedCapsule(p, t3 + Vec3(-0.014f, 0.008f, 0.0f), tipApex, 0.014f, 0.005f);
        const float spadeR = sdTaperedCapsule(p, t3 + Vec3(0.022f, -0.006f, 0.0f), tipApex, 0.014f, 0.005f);
        tail = smin(tail, smin(spadeL, spadeR, 0.006f), 0.006f);
        take(tail, GEAR_DEVIL_TAIL);
    }
    if (apparel_.tailWings == 2) {
        /* Plump Fluffy Bunny Cottontail Pom-Pom! */
        const Vec3 bc(0.0f, m_.y.hipY + 0.012f * H, m_.hip.centreZ + m_.hip.rz + 0.036f);
        float puff = sdEllipsoid(p - bc, Vec3(0.044f, 0.042f, 0.040f));
        puff += 0.0028f * std::sin(p.x * 130.0f) * std::sin(p.y * 130.0f) * std::sin(p.z * 130.0f);
        take(puff, GEAR_BUNNY_TAIL);
    }
    if (apparel_.tailWings == 3 || apparel_.tailWings == 4) {
        /* Sculpted Succubus / Demon Bat Wings emerging from scapulae with scalloped trailing arches! */
        if (p.z > m_.chest.centreZ - 0.02f && p.y > m_.y.hipY - 0.08f && p.y < m_.y.crownY + 0.14f) {
            for (int side = -1; side <= 1; side += 2) {
                const float sx = static_cast<float>(side);
                const Vec3 root(sx * 0.052f, m_.y.bustY + 0.045f * H, m_.chest.centreZ + m_.chest.rz * 0.90f);
                const Vec3 apex(sx * (m_.biacromialHalf + 0.125f), m_.y.shoulderY + 0.135f, root.z + 0.095f);
                const Vec3 outerTip(sx * (m_.biacromialHalf + 0.215f), m_.y.waistY + 0.035f * H, root.z + 0.135f);
                const Vec3 midTip(sx * (m_.biacromialHalf + 0.125f), m_.y.hipY + 0.015f * H, root.z + 0.125f);
                const Vec3 innerTip(sx * 0.068f, m_.y.waistY - 0.010f * H, root.z + 0.105f);
                const Vec3 spurTip = apex + Vec3(sx * 0.018f, 0.036f, -0.012f);
                float bones = smin(sdTaperedCapsule(p, root, apex, 0.017f, 0.013f),
                                   sdTaperedCapsule(p, apex, spurTip, 0.011f, 0.005f), 0.006f);
                bones = smin(bones, sdTaperedCapsule(p, apex, outerTip, 0.012f, 0.007f), 0.008f);
                bones = smin(bones, sdTaperedCapsule(p, apex, midTip, 0.011f, 0.007f), 0.008f);
                bones = smin(bones, sdTaperedCapsule(p, root.lerp(apex, 0.55f), innerTip, 0.010f, 0.007f), 0.008f);
                /* Thick 10 mm leathery bat-wing membrane webbing spanning between the wing bones! */
                auto triMembrane = [&](const Vec3& a, const Vec3& b, const Vec3& c3) {
                    const Vec3 ab = b - a, ac = c3 - a, ap = p - a;
                    const Vec3 n = ab.cross(ac);
                    const float area2 = n.lengthSq();
                    if (area2 < 1e-8f) return 1e9f;
                    const Vec3 u = (ab.cross(ap)), v = (ap.cross(ac));
                    float s1 = clampf(v.dot(n) / area2, 0.0f, 1.0f);
                    float s2 = clampf(u.dot(n) / area2, 0.0f, 1.0f);
                    if (s1 + s2 > 1.0f) { const float inv = 1.0f / (s1 + s2); s1 *= inv; s2 *= inv; }
                    const Vec3 closest = a + ab * s1 + ac * s2;
                    return (p - closest).length() - maxf(0.0055f, layer * 0.72f);
                };
                float membrane = triMembrane(apex, outerTip, midTip);
                membrane = smin(membrane, triMembrane(root, apex, midTip), 0.008f);
                membrane = smin(membrane, triMembrane(root, midTip, innerTip), 0.008f);
                /* Carve dramatic dark-fantasy scalloped arches along the trailing edge between tips. */
                const Vec3 scallopOuter = outerTip.lerp(midTip, 0.50f) + Vec3(sx * 0.016f, -0.024f, 0.0f);
                const Vec3 scallopInner = midTip.lerp(innerTip, 0.50f) + Vec3(0.0f, -0.026f, 0.0f);
                membrane = smax(membrane, -sdEllipsoid(p - scallopOuter, Vec3(0.042f, 0.055f, 0.060f)), 0.010f);
                membrane = smax(membrane, -sdEllipsoid(p - scallopInner, Vec3(0.044f, 0.052f, 0.060f)), 0.010f);
                const float wing = smin(bones, membrane, 0.008f);
                take(wing, GEAR_DEMON_WINGS);
            }
        }
    }
    if (apparel_.tailWings == 5) {
        /* Sculpted Feathered Angel / Valkyrie Wings: arched upper covert mantle + 7 layered
           cascading primary & secondary flight plumes, solidly rooted at the scapulae! */
        if (p.z > m_.chest.centreZ - 0.02f && p.y > m_.y.hipY - 0.14f && p.y < m_.y.crownY + 0.22f) {
            for (int side = -1; side <= 1; side += 2) {
                const float sx = static_cast<float>(side);
                const float rootZ = m_.chest.centreZ + m_.chest.rz * 0.90f;
                const Vec3 root(sx * 0.048f, m_.y.bustY + 0.045f * H, rootZ);
                const Vec3 wrist(sx * (m_.biacromialHalf + 0.115f), m_.y.shoulderY + 0.145f, rootZ + 0.085f);
                const Vec3 outerArch(sx * (m_.biacromialHalf + 0.235f), m_.y.shoulderY + 0.065f, rootZ + 0.135f);
                const Vec3 lowerAnchor(sx * 0.072f, m_.y.waistY - 0.015f * H, rootZ + 0.095f);

                /* Plush upper covert wing arch & sculpted covert body slab. */
                float wing = smin(sdTaperedCapsule(p, root, wrist, 0.024f, 0.022f),
                                  sdTaperedCapsule(p, wrist, outerArch, 0.022f, 0.014f), 0.012f);
                auto triSlab = [&](const Vec3& a, const Vec3& b, const Vec3& c3, float thick) {
                    const Vec3 ab = b - a, ac = c3 - a, ap = p - a;
                    const Vec3 n = ab.cross(ac);
                    const float area2 = n.lengthSq();
                    if (area2 < 1e-8f) return 1e9f;
                    const Vec3 u = ab.cross(ap), v = ap.cross(ac);
                    float s1 = clampf(v.dot(n) / area2, 0.0f, 1.0f);
                    float s2 = clampf(u.dot(n) / area2, 0.0f, 1.0f);
                    if (s1 + s2 > 1.0f) { const float inv = 1.0f / (s1 + s2); s1 *= inv; s2 *= inv; }
                    return (p - (a + ab * s1 + ac * s2)).length() - thick;
                };
                const Vec3 midFan(sx * (m_.biacromialHalf + 0.155f), m_.y.waistY + 0.040f * H, rootZ + 0.125f);
                const float slabT = maxf(0.0085f, layer * 0.95f);
                wing = smin(wing, triSlab(root, wrist, lowerAnchor, slabT), 0.012f);
                wing = smin(wing, triSlab(wrist, outerArch, midFan, slabT), 0.012f);
                wing = smin(wing, triSlab(root, wrist, midFan, slabT), 0.012f);

                /* 7 overlapping primary & secondary flight feather plumes fanning downward! */
                static const float kPlumeT[7]   = {0.18f, 0.32f, 0.46f, 0.60f, 0.74f, 0.87f, 0.98f};
                static const float kPlumeLen[7] = {0.20f, 0.25f, 0.30f, 0.34f, 0.37f, 0.36f, 0.31f};
                static const float kPlumeFan[7] = {0.02f, 0.04f, 0.07f, 0.10f, 0.13f, 0.16f, 0.19f};
                for (int k = 0; k < 7; ++k) {
                    const float t = kPlumeT[k];
                    const Vec3 start = (t < 0.50f)
                        ? root.lerp(wrist, t * 2.0f)
                        : wrist.lerp(outerArch, (t - 0.50f) * 2.0f);
                    const Vec3 tip(start.x + sx * kPlumeFan[k] * 0.42f,
                                   start.y - kPlumeLen[k],
                                   start.z + 0.024f + 0.008f * static_cast<float>(k % 2));
                    const float r0 = 0.0165f - 0.0020f * t;
                    const float r1 = 0.0090f;
                    const float plume = sdTaperedCapsule(p, start, tip, r0, r1);
                    wing = smin(wing, plume, 0.007f);
                }
                /* Subtle diagonal feather barb micro-undulation. */
                wing += 0.0011f * std::sin((std::fabs(p.x) * 190.0f) - (p.y * 140.0f));
                take(wing, GEAR_FEATHER_WINGS);
            }
        }
    }

    if (pieceOut) *pieceOut = piece;
    return d;
}

static const float kBraidLength = 0.46f;   /* from the crown to the end of a plait */
/* Amplitude of the afro's coil-scale undulation. The integration branch used 1.6 mm, which a
   render at the app's quality does not show at all; at 3 mm the outline stops being a ball. */
static const float kAfroCoil = 0.0030f;

void BodyField::setApparel(const ApparelOptions& a) {
    apparel_ = a;
    braidBeads_.clear();
    if (apparel_.outfit == 7 || apparel_.outfit == 14) {
        /*
         * Where the suit's / cyborg chassis's front and back are, at the heights of its chest core
         * and dorsal pack: found once by walking in from in front of and behind the body.
         */
        suitBoxY_ = (apparel_.outfit == 14)
            ? lerpf(m_.y.bustY, m_.y.neckBaseY, 0.22f)
            : lerpf(m_.y.underbustY, m_.y.waistY, 0.30f);
        const auto walk = [&](float y, float from, float dir) {
            float z = from;
            for (int i = 0; i < 64; ++i) {
                const float f = minf(skinUnion(Vec3(0.0f, y, z)), clothUpper(Vec3(0.0f, y, z)));
                if (f < 0.0005f) break;
                z += dir * f;
            }
            return z;
        };
        suitFrontZ_ = walk(suitBoxY_, -0.60f, 1.0f);
        suitBackZ_ = walk(m_.y.bustY, 0.60f, -1.0f);
    }
    if (apparel_.hair != 7) return;
    /*
     * The plaits are laid out once, here, because each bead has to rest ON whatever is under it -
     * neck, collarbone, chest, a jacket - and finding that surface for every sample of the field
     * would cost a body evaluation per bead per sample.
     *
     * A plait starts behind the ear lobe, comes forward over the shoulder and hangs down the front
     * of the chest. Its beads alternate left and right of the path, which is what a three-strand
     * plait looks like from outside.
     */
    const float crown = m_.y.crownY;
    const float zc = m_.head.centreZ;
    const float endY = crown - kBraidLength;
    const auto dressed = [&](const Vec3& q) { return minf(skinUnion(q), minf(clothUpper(q), gearShape(q))); };
    for (int side = -1; side <= 1; side += 2) {
        const float sx = static_cast<float>(side);
        const Vec3 start(sx * m_.head.rx * 0.86f, earCentre_[0].y - m_.earLength * 0.62f, zc + m_.head.rz * 0.18f);
        const Vec3 over(sx * (m_.neck.rx + 0.045f), m_.y.neckBaseY + 0.010f, m_.neck.centreZ - m_.neck.rz * 0.55f);
        const Vec3 down(sx * (m_.neck.rx + 0.050f), endY, m_.chest.centreZ - m_.chest.rz * 0.90f);
        const float len1 = (over - start).length(), len2 = (down - over).length();
        const float total = len1 + len2;
        float along = 0.0f;
        int index = 0;
        while (along < total) {
            const float t = along / total;
            const float r = lerpf(0.020f, 0.0145f, t);
            Vec3 c = (along < len1) ? start.lerp(over, along / len1) : over.lerp(down, (along - len1) / len2);
            /* Rest the bead on the surface: move it out along the surface normal until it sits
               nine tenths of its radius clear. */
            for (int it = 0; it < 6; ++it) {
                const float f = dressed(c);
                if (f >= r * 0.85f) break;
                const float e = 0.004f;
                Vec3 n(dressed(c + Vec3(e, 0, 0)) - dressed(c - Vec3(e, 0, 0)),
                       dressed(c + Vec3(0, e, 0)) - dressed(c - Vec3(0, e, 0)),
                       dressed(c + Vec3(0, 0, e)) - dressed(c - Vec3(0, 0, e)));
                n.y = 0.0f;                                   /* keep the bead at its height */
                n = n.normalizedOr({0.0f, 0.0f, -1.0f});
                c = c + n * (r * 0.85f - f + 0.001f);
            }
            const float zig = ((index & 1) ? 1.0f : -1.0f) * r * 0.36f;
            BraidBead bead;
            bead.centre = c + Vec3(zig, 0.0f, 0.0f);
            bead.radii = Vec3(r * 0.92f, r * 0.98f, r * 0.80f);
            braidBeads_.push_back(bead);
            along += r * 1.05f;
            ++index;
        }
        /* The end of the plait: a tie and a short brush below it. */
        if (!braidBeads_.empty()) {
            const Vec3 last = braidBeads_.back().centre;
            BraidBead tuft;
            tuft.centre = Vec3(last.x, last.y - 0.030f, last.z);
            tuft.radii = Vec3(0.012f, 0.026f, 0.011f);
            braidBeads_.push_back(tuft);
        }
    }
}

float BodyField::hairShape(const Vec3& p) const {
    if (apparel_.hair == 0) return 1e9f;
    const float headH = m_.y.crownY - m_.y.chinY;
    const float crown = m_.y.crownY;
    float thickness = 0.008f;   /* depth of the layer lying on the scalp                    */
    float puff = 0.0f;          /* how far the outer silhouette stands off the skull        */
    float hang = 0.0f;          /* > 0: the mass falls to this height (world Y)             */
    float backFall = 0.0f;      /* > 0: a sheet continues down the back to this height      */
    float crest = 0.0f;         /* mohawk: restrict to a midline strip                      */
    float bun = 0.0f, tail = 0.0f, braids = 0.0f, afro = 0.0f;
    bool blunt = false;         /* bob: a level cut with a square edge                      */
    bool fringe = false;        /* bangs: the front hangs over the forehead to the brows    */
    float curl = 0.0f;          /* curly: amplitude of the coils in the mass                */
    bool ropes = false;         /* box braids: the mass is divided into separate braids     */
    switch (apparel_.hair) {
        case 1: thickness = 0.004f; break;                                        /* buzz     */
        case 2: thickness = 0.010f; puff = 0.006f; break;                         /* short    */
        case 3: thickness = 0.012f; puff = 0.016f;                                /* medium   */
                hang = m_.y.neckBaseY + 0.014f * m_.height; break;
        case 4: thickness = 0.012f; puff = 0.018f;                                /* long     */
                hang = m_.y.neckBaseY + 0.006f * m_.height;
                backFall = crown - headH * 2.05f; break;
        case 5: thickness = 0.011f; puff = 0.004f; tail = 0.30f; break;           /* ponytail */
        case 6: thickness = 0.011f; puff = 0.004f; bun = 0.055f; break;           /* bun      */
        case 7: thickness = 0.010f; braids = kBraidLength; break;                 /* braids   */
        case 8: thickness = 0.012f; afro = 0.066f; break;                         /* afro     */
        case 9: thickness = 0.018f; puff = 0.002f; crest = 0.030f; break;         /* mohawk   */
        case 10: thickness = 0.012f; puff = 0.015f; blunt = true;                 /* bob      */
                 hang = m_.y.chinY - headH * 0.015f; break;
        case 11: thickness = 0.012f; puff = 0.016f; fringe = true;                /* bangs    */
                 hang = m_.y.neckBaseY + 0.014f * m_.height; break;
        case 12: thickness = 0.014f; puff = 0.040f; curl = 0.0042f;               /* curly    */
                 hang = m_.y.neckBaseY + 0.022f * m_.height; break;
        case 13: thickness = 0.012f; puff = 0.015f; ropes = true;                 /* box braids */
                 hang = m_.y.neckBaseY + 0.006f * m_.height;
                 backFall = crown - headH * 2.20f; break;
        case 14: { /* undercut: shaved -X temple buzz cap + swept +X side/crown volume */
            const float sweepBlend = smoothstepf(-m_.head.rx * 0.28f, m_.head.rx * 0.35f, p.x);
            thickness = lerpf(0.0042f, 0.0125f, sweepBlend);
            puff = lerpf(0.0f, 0.016f, sweepBlend);
            if (p.x > -m_.head.rx * 0.12f) {
                hang = m_.y.chinY + headH * 0.04f;
            }
            break;
        }
        case 15: { /* high twin pigtails: sleek parted scalp cap + twin side-crown tails */
            thickness = 0.0105f;
            puff = 0.005f;
            break;
        }
        default: return 1e9f;
    }
    thickness = maxf(thickness, minLayer() * 0.75f);   /* hair may be a little thinner than cloth */

    /* Far from the head there is no hair. Return a conservative distance instead of evaluating
       the whole head field: this function is sampled at every lattice point of the body. */
    {
        float lowest = m_.y.chinY - headH * 0.15f;
        if (hang > 0.0f) lowest = minf(lowest, hang);
        if (backFall > 0.0f) lowest = minf(lowest, backFall);
        if (tail > 0.0f) lowest = minf(lowest, crown - tail - 0.05f);
        if (braids > 0.0f) lowest = minf(lowest, crown - braids - 0.05f);
        if (apparel_.hair == 15) lowest = minf(lowest, crown - headH * 1.65f);
        if (p.y < lowest - 0.04f) return lowest - p.y;
        if (p.y > crown + 0.16f) return p.y - (crown + 0.12f);
    }

    /*
     * The hairline, as a height that depends on the direction around the head.
     */
    const float zc = m_.head.centreZ;
    const float phi = degrees(std::atan2(std::fabs(p.x), -(p.z - zc)));
    const bool femHair = (m_.sex == AF_SEX_FEMALE);
    /* Sex-aware hairline: smooth rounded oval arch on female faces vs crisp temple corner on male. */
    const float foreheadY = browRidge_.y + headH * (femHair ? 0.214f : 0.232f);
    const float templeY = browRidge_.y + headH * (femHair ? 0.146f : 0.132f);
    const float sideburnY = earCentre_[0].y - m_.earLength * (femHair ? 0.08f : 0.03f);
    const float overEarY = earCentre_[0].y + m_.earLength * 0.52f;
    const float behindEarY = earCentre_[0].y - m_.earLength * 0.40f;
    const float napeY = m_.y.chinY + headH * 0.10f;
    const float widowPeak = headH * (femHair ? 0.004f : 0.011f);
    const float templeRecession = headH * (femHair ? 0.003f : 0.016f);
    const float fringeY = browRidge_.y + headH * 0.032f;
    const auto hairlineAt = [&](float a) {
        if (fringe && a < 44.0f) return lerpf(fringeY, templeY, smoothstepf(31.0f, 44.0f, a));
        if (a < 40.0f) {
            const float base = lerpf(foreheadY, templeY, smoothstepf(14.0f, 40.0f, a));
            const float peak = widowPeak * maxf(0.0f, 1.0f - a / 11.0f);
            const float recess = templeRecession * smoothstepf(7.0f, 19.0f, a) * (1.0f - smoothstepf(21.0f, 33.0f, a));
            return base - peak + recess;
        }
        if (a < 55.0f) return lerpf(templeY, sideburnY, smoothstepf(40.0f, 55.0f, a));
        if (a < 66.0f) return lerpf(sideburnY, overEarY, smoothstepf(55.0f, 66.0f, a));
        if (a < 102.0f) return overEarY;
        if (a < 120.0f) return lerpf(overEarY, behindEarY, smoothstepf(102.0f, 120.0f, a));
        return lerpf(behindEarY, napeY, smoothstepf(120.0f, 180.0f, a));
    };
    /* Lower edge of the hanging mass: the hairline in front, the hang height behind the temples. */
    const auto lowerEdgeAt = [&](float a) {
        const float l = hairlineAt(a);
        return (hang > 0.0f) ? lerpf(l, hang, smoothstepf(46.0f, 70.0f, a)) : l;
    };
    const float radius = maxf(0.03f, std::sqrt(p.x * p.x + (p.z - zc) * (p.z - zc)));
    const auto edgeDistance = [&](const auto& height) {
        const float dy = p.y - height(phi);
        float best = dy * dy;
        const float reachDeg = minf(degrees(std::fabs(dy) / radius), 75.0f);
        if (reachDeg > 0.05f) {
            const int kSteps = 8;
            float prevArc = 0.0f, prevDh = 0.0f;
            for (int i = -kSteps; i <= kSteps; ++i) {
                const float offDeg = reachDeg * static_cast<float>(i) / static_cast<float>(kSteps);
                float aDeg = phi + offDeg;
                if (aDeg < 0.0f) aDeg = -aDeg;
                if (aDeg > 180.0f) aDeg = 360.0f - aDeg;
                const float arc = radius * radians(offDeg);
                const float dh = height(aDeg) - p.y;
                if (i > -kSteps) {
                    const float ex = arc - prevArc, ey = dh - prevDh;
                    const float len2 = ex * ex + ey * ey;
                    const float t = (len2 > 1e-12f) ? clampf(-(prevArc * ex + prevDh * ey) / len2, 0.0f, 1.0f) : 0.0f;
                    const float cx = prevArc + ex * t, cy = prevDh + ey * t;
                    best = minf(best, cx * cx + cy * cy);
                }
                prevArc = arc; prevDh = dh;
            }
        }
        return (dy > 0.0f ? -1.0f : 1.0f) * std::sqrt(best);
    };
    const float lineCut = edgeDistance(hairlineAt);
    const auto clumpChannel = [&](float outerD, float amount) {
        const float down = saturate((crown - headH * 0.30f - p.y) / maxf(1e-3f, headH * 1.6f));
        const float fade = amount * smoothstepf(0.0f, headH * 0.25f, crown - headH * 0.30f - p.y);
        const float r = lerpf(0.0090f, 0.0065f, down) * fade;
        if (r < 0.0032f) return 1.0f;
        float nearest = 1e9f;
        for (int g = -2; g <= 1; ++g) {
            const float xg = (static_cast<float>(g) + 0.5f) * m_.head.rx * 0.42f;
            nearest = minf(nearest, std::fabs(p.x - xg));
        }
        const float h = outerD - 0.003f;
        return std::sqrt(nearest * nearest + h * h) - r;
    };
    const auto ropeChannel = [&](float outerD, float across, float amount) {
        const float pitch = 0.022f;
        const float fade = amount * smoothstepf(0.0f, headH * 0.20f, crown - headH * 0.22f - p.y);
        const float r = 0.0080f * fade;
        if (r < 0.0032f) return 1.0f;
        const float k = across / pitch;
        const float nearest = std::fabs(k - std::floor(k + 0.5f)) * pitch;
        const float h = outerD - 0.0022f;
        return std::sqrt(nearest * nearest + h * h) - r;
    };

    /* The layer on the scalp: the skull inflated by the hair's depth, kept above the hairline
       with a gentle 42 mm ramp so the front hairline sits flush against forehead skin. */
    const float skinD = head(p);
    const float lineRamp = fringe ? lerpf(0.018f, 0.036f, smoothstepf(31.0f, 44.0f, phi)) : 0.042f;
    float d = skinD - layerOffset(lineCut, thickness, lineRamp);

    /*
     * Volume. The outer silhouette is a dome over the cranium that continues downwards as an
     * elliptical tube, and the mass is the WALL of that bell: a solid bell would fill the space
     * between the neck and the hair and read as a hood.
     */
    if (puff > 0.0f) {
        const float headC = (crown + m_.y.chinY) * 0.5f;
        const float ra = m_.head.rx * 1.02f + thickness + puff * 0.90f;
        const float rb = m_.head.rz * 1.04f + thickness + puff * 0.82f;
        const float ry = headH * 0.50f + thickness + puff * 0.52f;
        const Vec3 c(0.0f, headC, zc + m_.head.rz * 0.08f);
        const Vec3 q = p - c;
        float outer;
        if (q.y >= 0.0f) {
            outer = sdEllipsoid(q, Vec3(ra, ry, rb));
        } else {
            /* Below the widest point the bell narrows a little, the way hair gathers. */
            const float t = saturate(-q.y / maxf(1e-3f, headC - (hang > 0.0f ? hang : napeY)));
            /* (A bob keeps its width to the cut; curls spread.) */
            const float a = ra * lerpf(1.0f, blunt ? 0.99f : (curl > 0.0f ? 1.04f : 0.93f), t);
            const float bz = rb * lerpf(1.0f, blunt ? 0.96f : (curl > 0.0f ? 1.00f : 0.88f), t);
            const float k = std::sqrt((q.x / a) * (q.x / a) + (q.z / bz) * (q.z / bz));
            outer = (k - 1.0f) * minf(a, bz);
        }
        const float wall = maxf(0.024f, thickness + puff * 0.8f);
        float inner;
        {
            const Vec3 ri(maxf(ra - wall, 0.01f), maxf(ry - wall, 0.01f), maxf(rb - wall, 0.01f));
            if (q.y >= 0.0f) {
                inner = sdEllipsoid(q, ri);
            } else {
                const float k = std::sqrt((q.x / ri.x) * (q.x / ri.x) + (q.z / ri.z) * (q.z / ri.z));
                inner = (k - 1.0f) * minf(ri.x, ri.z);
            }
        }
        /*
         * The space inside the bell is hollow only where it is clear of the skin by 8 mm. Hair that
         * hangs beside a face lies against the temple and leaves the cheek lower down; with a
         * hollow that was simply "inside the inner wall" the gap between hair and cheek closed to
         * nothing where the two met, and no mesh can follow a gap of zero width - it came out as a
         * row of spikes down the cheek. Now the hair lies on the skin until the gap is wide enough
         * to be a shape, and the gap ends in a rounded end.
         */
        float hollow = smax(inner, 0.008f - skinD, 0.006f);
        /* ...and only below the jaw, round the neck. On the head the hair is solid from the scalp
           to its outer surface: a cavity there has nothing to show, and where the hair thins
           towards the hairline it was laid open as a slot under a flap. */
        hollow = smax(hollow, p.y - (m_.y.jawY + 0.010f), 0.010f);
        float bell = smax(outer, -hollow, 0.006f);
        if (curl > 0.0f) {
            /* Curls: the coil-scale field of the afro (integration 09b87e3), at an amplitude
               that shows in the outline. Applied before the hairline shapes the edge. */
            const float fx = p.x * 118.0f + 0.37f, fy = p.y * 112.0f - 0.21f, fz = p.z * 118.0f + 0.63f;
            bell += curl * (std::sin(fx) * std::sin(fy) * std::sin(fz)
                            + 0.45f * std::sin(fx * 0.53f + fy * 0.31f) * std::sin(fz * 0.61f - fy * 0.27f));
        } else if (ropes) {
            bell = smax(bell, -ropeChannel(outer, radians(phi) * maxf(ra, rb), 1.0f), 0.0015f);
        } else if (hang > 0.0f && !blunt) {
            bell = smax(bell, -clumpChannel(outer, smoothstepf(118.0f, 138.0f, phi)), 0.0015f);
        }
        /* The free edge of the mass - below the jaw, where it hangs clear of the neck - is rounded
           over almost its whole thickness. */
        const float edgeCut = edgeDistance(lowerEdgeAt);
        /* (A bob's edge is a cut: rounded over a few millimetres only, behind the temples.) */
        bell = smax(bell, edgeCut, blunt ? lerpf(0.026f, 0.007f, smoothstepf(50.0f, 72.0f, phi)) : 0.026f);
        /*
         * Where the mass lies against the head - across the forehead, at the temples, down the
         * side of the face to the jaw - it may stand no further off the skin than a ramp that
         * starts from nothing at its edge. Hair grows out of a hairline; it does not begin as a
         * wall three centimetres high. (As a wall it was a visor over the forehead and a cheek
         * plate beside the face, and the foot of the wall was a crease the mesher drew as a
         * saw-tooth.) Below the jaw the limit is released: there the hair hangs free.
         */
        const float below = maxf(0.0f, (m_.y.jawY + 0.005f) - p.y);
        /* The limit applies near the edge only: from five centimetres in it rises without bound. */
        const float inward = maxf(0.0f, -edgeCut - 0.050f);
        /* ...and, for hair that hangs, on the face's side only: round the back the lower edge is
           a free edge, a hand's breadth from the neck. */
        const float behind = (hang > 0.0f) ? 0.30f * smoothstepf(60.0f, 76.0f, phi) : 0.0f;
        const float release = 40.0f * below * below + 2.0f * inward + 30.0f * inward * inward + behind;
        bell = smax(bell, skinD - (layerOffset(edgeCut, thickness + puff, 0.070f) + release), 0.008f);
        /* A hard union: near the edge the two are the same surface, and a smooth union of a
           surface with itself inflates it. */
        d = minf(d, bell);
    }

    /* Hair that continues down the back: a tapered U-cascade sheet lying on whatever is outermost there. */
    if (backFall > 0.0f && p.z > zc && p.y < hang + 0.03f) {
        const float surface = minf(body(p), clothUpper(p));
        const float downFrac = saturate((hang - p.y) / maxf(1e-3f, hang - backFall));
        const float halfW = m_.head.rx * lerpf(1.30f, 0.78f, downFrac * downFrac);
        const float uHemLift = 0.048f * sqr(p.x / maxf(0.04f, halfW)) +
                               0.006f * (0.5f + 0.5f * std::cos(std::fabs(p.x) * 145.0f));
        float sheet = smax(surface - 0.016f, -(surface - 0.002f), 0.003f);
        sheet = smax(sheet, ropes ? -ropeChannel(surface - 0.016f, std::fabs(p.x) + 0.011f, 1.0f)
                                  : -clumpChannel(surface - 0.016f, 1.0f), 0.0015f);
        sheet = smax(sheet, std::fabs(p.x) - halfW, 0.014f);
        sheet = smax(sheet, maxf((backFall + uHemLift) - p.y, p.y - (hang + 0.02f)), 0.014f);
        sheet = smax(sheet, (zc + m_.head.rz * 0.25f) - p.z, 0.010f);
        d = smin(d, sheet, 0.008f);
    }

    /* A crest keeps only a strip along the midline; used by the mohawk. */
    if (crest > 0.0f) d = smax(d, std::fabs(p.x) - crest, 0.008f);

    /* Ponytail: a tapered rope from the crown, sweeping down and back. */
    if (tail > 0.0f) {
        const Vec3 a(0.0f, crown - headH * 0.12f, zc + m_.head.rz * 1.02f);
        const Vec3 b(0.0f, crown - tail, zc + m_.head.rz * 1.45f);
        d = smin(d, sdTaperedCapsule(p, a, b, m_.head.rx * 0.34f, m_.head.rx * 0.10f), 0.010f);
    }
    /* Bun: a flattened ball at the back of the crown. */
    if (bun > 0.0f) {
        const Vec3 c(0.0f, crown - headH * 0.16f, zc + m_.head.rz * 0.98f);
        d = smin(d, sdEllipsoid(p - c, Vec3(bun * 0.95f, bun * 0.80f, bun * 0.70f)), 0.010f);
    }
    /*
     * Afro: one rounded mass, wider than the head all round and standing well above the crown. It
     * grows out of the hairline: at the edge it stands no further off the skin than it is from the
     * edge, so it rises from the forehead instead of overhanging it. (It used to be the same bell
     * as the hanging styles with a larger offset, which came out as a lumpy bouffant.)
     */
    if (afro > 0.0f) {
        const float headC = (crown + m_.y.chinY) * 0.5f;
        const Vec3 c(0.0f, headC + headH * 0.15f, zc + m_.head.rz * 0.10f);
        const Vec3 radii(m_.head.rx + afro, headH * 0.42f + afro, m_.head.rz + afro * 0.95f);
        float mass = sdEllipsoid(p - c, radii);
        /*
         * Coil-scale undulation (integration 09b87e3): a bounded three-axis clump field breaks
         * the single smooth outline into broad overlapping coils. It is coarse enough for the
         * 8 mm lattice and is applied to the mass before the hairline feathers it, so the edge
         * on the forehead is not disturbed.
         */
        {
            const float fx = p.x * 92.0f + 0.37f;
            const float fy = p.y * 88.0f - 0.21f;
            const float fz = p.z * 92.0f + 0.63f;
            const float coil = std::sin(fx) * std::sin(fy) * std::sin(fz);
            const float secondary = std::sin(fx * 0.53f + fy * 0.31f) *
                                    std::sin(fz * 0.61f - fy * 0.27f);
            mass += kAfroCoil * coil + kAfroCoil * 0.28f * secondary;
        }
        /* Feathered to nothing at the hairline itself, like the layer on the scalp. */
        const float rise = layerOffset(lineCut, thickness, 0.030f) + 1.8f * maxf(0.0f, -lineCut);
        mass = smax(mass, skinD - rise, 0.016f);
        d = minf(d, mass);
    }
    /* Braids: two plaits, each a chain of overlapping beads laid over the shoulder. */
    if (!braidBeads_.empty()) {
        float b = 1e9f;
        for (const BraidBead& bead : braidBeads_) {
            const Vec3 r = p - bead.centre;
            if (std::fabs(r.x) > 0.06f || std::fabs(r.y) > 0.06f || std::fabs(r.z) > 0.06f) {
                b = minf(b, maxf(maxf(std::fabs(r.x), std::fabs(r.y)), std::fabs(r.z)) - 0.03f);
                continue;
            }
            b = minf(b, sdEllipsoid(r, bead.radii));
        }
        d = smin(d, b, 0.005f);
    }
    /* High Twin Pigtails (AF_HAIR_PIGTAILS = 15): high side-crown puffs + arched twin tails! */
    if (apparel_.hair == 15) {
        for (int s = 0; s < 2; ++s) {
            const float sx = (s == 0) ? 1.0f : -1.0f;
            const Vec3 tie(sx * m_.head.rx * 0.92f, crown - headH * 0.12f, zc + m_.head.rz * 0.18f);
            const Vec3 arch(sx * (m_.head.rx * 1.48f + 0.024f), crown - headH * 0.02f, zc + m_.head.rz * 0.28f);
            const Vec3 mid(sx * (m_.head.rx * 1.68f + 0.036f), crown - headH * 0.68f, zc + m_.head.rz * 0.34f);
            const Vec3 tip(sx * (m_.head.rx * 1.44f + 0.028f), crown - headH * 1.38f, zc + m_.head.rz * 0.24f);
            float pigtail = smin(sdEllipsoid(p - tie, Vec3(0.022f, 0.022f, 0.022f)),
                                 sdTaperedCapsule(p, tie, arch, 0.024f, 0.032f), 0.010f);
            pigtail = smin(pigtail, sdTaperedCapsule(p, arch, mid, 0.032f, 0.026f), 0.012f);
            pigtail = smin(pigtail, sdTaperedCapsule(p, mid, tip, 0.026f, 0.010f), 0.012f);
            d = smin(d, pigtail, 0.010f);
        }
    }
    return d;
}

float BodyField::apparelField(const Vec3& p) const {
    return apparelField(p, nullptr);
}

float BodyField::apparelField(const Vec3& p, float* hairOut) const {
    if (hairOut) *hairOut = 1e9f;
    if (!hasApparel()) return 1e9f;
    float d = minf(clothUpper(p), clothLower(p));
    d = minf(d, shoeShape(p));
    d = minf(d, gearShape(p));
    const float hair = hairShape(p);
    if (hairOut) *hairOut = hair;
    d = minf(d, hair);
    return d;
}

bool BodyField::boundsApparel(Vec3* lo, Vec3* hi) const {
    if (!hasApparel()) return false;
    /*
     * The apparel's extent, stated generously rather than derived: a coat hem, a long ponytail and
     * a boot all add a few centimetres to the body, and the only cost of a generous bound is a
     * slightly larger grid. The alternative - clipping a hem because the grid ended - is a
     * silhouette defect that no amount of downstream care can fix.
     */
    Vec3 blo, bhi, tlo, thi;
    boundsBody(&blo, &bhi);
    boundsHead(&tlo, &thi);
    blo = blo.minv(tlo); bhi = bhi.maxv(thi);
    for (int side = -1; side <= 1; side += 2) {
        boundsHand(side, &tlo, &thi);
        blo = blo.minv(tlo); bhi = bhi.maxv(thi);
        boundsFoot(side, &tlo, &thi);
        blo = blo.minv(tlo); bhi = bhi.maxv(thi);
    }
    const float padXZ = (apparel_.tailWings == 5) ? 0.42f
                      : ((apparel_.tailWings == 3 || apparel_.tailWings == 4) ? 0.36f
                      : ((apparel_.tailWings != 0 || apparel_.headgear != 0 || apparel_.earStyle != 0 || apparel_.hair == 15) ? 0.26f : 0.16f));
    const float padY = (apparel_.tailWings == 5) ? 0.28f
                     : ((apparel_.headgear != 0 || apparel_.earStyle != 0 || apparel_.tailWings == 3 || apparel_.tailWings == 4) ? 0.24f : 0.10f);
    *lo = Vec3(blo.x - padXZ, blo.y - padY, blo.z - padXZ);
    *hi = Vec3(bhi.x + padXZ, bhi.y + padY, bhi.z + padXZ);
    return true;
}

int BodyField::classifyRegion(const Vec3& p) const {
    /*
     * Material selection, in priority order. Each test asks the SAME shape function that built the
     * geometry, so a region label can never disagree with the surface it labels - the previous
     * revision re-derived the eyes from a radius test that disagreed with the field by a factor of
     * two at the socket rim, and the lips were missed entirely except for a single vertex.
     */
    /*
     * The tolerance on each test is not arbitrary: mesh vertices are projected onto the isosurface
     * to within about 0.2 mm but are not exactly on it, so a strict `d < 0` test classifies a
     * surface vertex as skin about half the time and the feature loses its material entirely (the
     * previous revision produced ZERO eye vertices that way). 1.5 mm is larger than the projection
     * error and smaller than the distance from these shapes to the surrounding skin.
     */
    const float kOnSurface = 0.0015f;
    /*
     * Apparel is tested first. Cloth, shoes, gear and hair all sit outside the skin, so a point on
     * one of their surfaces would otherwise be labelled as skin - the region labels drive the
     * material assignment in the texture bake, and a shirt baked as skin is exactly the kind of
     * silent failure this ordering prevents. Precedence runs outermost layer first: a pauldron
     * covers a jacket sleeve, and a boot covers a trouser hem.
     */
    {
        float nearest = 1e9f;
        int nearestRegion = -1;
        const auto test = [&](float d, int region) {
            if (d < nearest) { nearest = d; nearestRegion = region; }
            return d < kOnSurface;
        };
        /* A sabaton is plate: it takes the equipment material, like the rest of the harness. */
        const int shoeRegion = (footwearKind() == 3) ? REGION_GEAR : REGION_SHOE;
        if (footwearKind() != 0 && test(shoeShape(p), shoeRegion)) return shoeRegion;
        const float gearD = hasGear() ? gearShape(p) : 1e9f;
        const float hairD = (apparel_.hair != 0) ? hairShape(p) : 1e9f;
        if (hasGear() && gearD <= hairD + 0.001f && test(gearD, REGION_GEAR)) return REGION_GEAR;
        if (apparel_.hair != 0 && test(hairD, REGION_HAIR)) return REGION_HAIR;
        if (hasGear() && test(gearD, REGION_GEAR)) return REGION_GEAR;
        if (apparel_.outfit != 0 && test(clothUpper(p), REGION_CLOTH_UPPER)) return REGION_CLOTH_UPPER;
        if (apparel_.outfit != 0 && test(clothLower(p), REGION_CLOTH_LOWER)) return REGION_CLOTH_LOWER;
        /*
         * Not within tolerance of any garment. That does not make the point skin: in a concave
         * crease - between the two trouser legs, under a collar, along a hairline - a mesh vertex
         * can sit a few millimetres off both surfaces, and labelling it skin by default painted
         * skin-coloured specks along every such crease. The nearer surface decides.
         */
        if (nearestRegion >= 0 && nearest < skinUnion(p)) return nearestRegion;
    }

    if (apparel_.openMouth) {
        if (teethShape(p) < kOnSurface) return REGION_TEETH;
        if (tongueShape(p) < kOnSurface) return REGION_TONGUE;
        /* The walls of the oral cavity are mucosa, not skin. */
        if (oralCavity(p) < kOnSurface * 0.5f) return REGION_TONGUE;
    }
    if (lipsOutline(p) < 0.0f) return REGION_LIPS;
    if (browShape(p) < 0.0f) return REGION_LASH;
    /* Interior eyeball core queries classify as REGION_EYE_L/R for anatomical probes; af_body.cpp
       appends analytic dual-mesh eyeball + cornea shells with explicit REGION_EYE_* / REGION_CORNEA_*. */
    for (int side : {-1, 1}) {
        const float globe = eyeballShape(p, side);
        if (globe < -m_.eyeRadius * 0.5f) {
            return (side > 0) ? REGION_EYE_L : REGION_EYE_R;
        }
        bool upper = false;
        const float opening = eyeOpening(p, side, &upper);
        if (upper && opening >= 0.0f && opening < 0.0011f && globe < 0.0040f) return REGION_LASH;
    }
    /* Nails: dorsal nail-plate bed in each distal phalanx's local frame (strictly bounded
       laterally and distally so nail region never bleeds onto the lateral sides or finger pads). */
    for (int side = -1; side <= 1; side += 2) {
        const Chain& c = chain(side);
        if ((p - c.palmCentre).lengthSq() < 0.060f) {
            const float sx = static_cast<float>(side);
            const Vec3 dirDown = (c.wrist - c.elbow).normalizedOr({0, -1, 0});
            const Vec3 palmNormal(-sx, 0.0f, 0.0f);
            for (int i = 0; i < 5; ++i) {
                const bool thumb = (i == 0);
                const float baseR = maxf(m_.fingerRadius[i], 0.0046f);
                const float r3 = maxf(baseR * (thumb ? 0.84f : 0.75f), 0.0038f);
                const Vec3 j2 = c.fingerJoints[i][1];
                const Vec3 j3 = c.fingerJoints[i][2];
                const Vec3 alongAxis = (j3 - j2).normalizedOr(dirDown);
                Vec3 dorsalDir = (-palmNormal - alongAxis * palmNormal.dot(alongAxis)).normalizedOr(-palmNormal);
                const Vec3 latAxis = alongAxis.cross(dorsalDir).normalizedOr({0, 0, -1});
                const Vec3 rel = p - (j3 - alongAxis * (r3 * 0.14f));
                const float a = rel.dot(alongAxis);
                const float l = rel.dot(latAxis);
                const float d = rel.dot(dorsalDir);
                if (d > r3 * 0.40f && std::fabs(l) < r3 * 0.62f && a > -r3 * 0.85f && a < r3 * 0.52f) {
                    const float nx = l / (r3 * 0.62f);
                    const float ny = (a + r3 * 0.16f) / (r3 * 0.68f);
                    if (nx * nx + ny * ny < 1.0f) return REGION_NAIL;
                }
            }
        }
        if (p.y < c.ankle.y + 0.035f) {
            /* Toenails: strictly dorsal nail plate on each distal toe phalanx (never bleeding
               down the lateral toe walls or into inter-toe crevices). */
            const Vec3 q = footLocal(p, c);
            const float ground = footGround(c) + 0.002f;
            const float ballZ = c.ballL.z;
            for (int i = 0; i < 5; ++i) {
                Vec3 from, to;
                toeSegment(c, i, ground, ballZ, &from, &to);
                const float r = m_.toeRadius[i];
                const Vec3 rel = q - (to + Vec3(0.0f, r * 0.60f, r * 0.08f));
                if (rel.y > -r * 0.08f && std::fabs(rel.x) < r * 0.56f && std::fabs(rel.z) < r * 0.54f) {
                    const float nx = rel.x / (r * 0.56f);
                    const float nz = rel.z / (r * 0.54f);
                    if (nx * nx + nz * nz < 1.0f) return REGION_NAIL;
                }
            }
        }
    }
    return REGION_SKIN;
}

/* =======================================================================================
 * Parts of a garment
 * ======================================================================================= */
/*
 * Which part of its garment a surface point belongs to. The geometry gives each garment one
 * region and so one material; what makes a suit a suit and a sneaker a sneaker at the size of a
 * phone screen is the parts within it - the shirt and tie in the opening of the jacket, the white
 * sole, the laces. The texture bake asks this function for every texel, and it is written from the
 * same landmarks and the same local frames as the shapes above, so paint and form agree.
 */
int BodyField::apparelPart(const Vec3& p, int region) const {
    if (region == REGION_SHOE || (region == REGION_GEAR && footwearKind() == 3 && shoeShape(p) < 0.004f)) {
        const int kind = footwearKind();
        const int side = (p.x >= 0.0f) ? 1 : -1;
        const Chain& c = chain(side);
        const Vec3 q = footLocal(p, c);
        const float L = m_.footLength, W = m_.footWidth, Hf = m_.footHeight;
        const float ground = footGround(c) + 0.002f;
        const float ballZ = c.ballL.z;
        const float up = q.y - ground;                       /* height above the foot's own sole */
        switch (kind) {
            case 1: {
                if (up < 0.007f) return PART_OUTSOLE;
                if (up < 0.027f) {
                    /* Crisp foxing pinstripe near top of white cupsole. */
                    if (up > 0.021f && up < 0.0245f) return PART_TRIM;
                    return PART_SOLE;
                }
                /* Rubber toe cap. */
                if (q.z < ballZ - L * 0.085f && up < Hf * 0.95f) return PART_TOECAP;
                /* Metal eyelets + crossed flat laces up the tongue. */
                if (std::fabs(q.x) < W * 0.24f && q.z < -L * 0.04f && q.z > ballZ - L * 0.03f && up > Hf * 0.52f) {
                    const float bar = std::fmod(std::fabs(q.z) + 100.0f, 0.016f);
                    if (std::fabs(std::fabs(q.x) - W * 0.19f) < 0.0045f && bar < 0.0075f) return PART_METAL;
                    if (std::fabs(q.x) < W * 0.17f) return (bar < 0.0070f) ? PART_LACE : PART_ACCENT;
                }
                /* Lateral athletic chevron stripe + collar lining. */
                if (std::fabs(q.z + L * 0.04f - up * 0.55f) < 0.0085f && up > 0.028f && up < Hf * 0.95f) return PART_ACCENT;
                if (p.y > shoeTopY() - 0.009f) return PART_ACCENT;
                return PART_BASE;
            }
            case 2: {
                if (up < 0.019f) return PART_OUTSOLE;
                /* Goodyear stitched welt line above the lugged sole. */
                if (up < 0.024f) return PART_TRIM;
                const int bo = apparel_.outfit;
                const bool gothBoot = (bo == 11 || bo == 12 || bo == 14 || bo == 15 || bo == 16 ||
                                       bo == 17 || bo == 18 || bo == 21 || bo == 26 || bo == 27);
                if (gothBoot && p.y > c.ankle.y - 0.005f && p.y < shoeTopY() - 0.014f) {
                    /* 4 horizontal moto/gothic leather buckle straps with silver outer buckles! */
                    const float h = p.y - c.ankle.y;
                    const float band = std::fmod(h + 100.0f, 0.046f);
                    if (band < 0.013f) {
                        const bool outerSide = (static_cast<float>(side) * (p.x - c.ankle.x) > m_.ankleRx * 0.45f) &&
                                               std::fabs(p.z - c.ankle.z) < 0.022f;
                        return outerSide ? PART_METAL : PART_ACCENT;
                    }
                } else {
                    /* Classic combat/ranger front speed-hook lacing + reinforced toe-cap seam. */
                    if (q.z < ballZ - L * 0.075f && std::fabs(q.z - (ballZ - L * 0.078f)) < 0.004f) return PART_TRIM;
                    if (std::fabs(q.x) < W * 0.18f && q.z < -0.010f && p.y < shoeTopY() - 0.012f && up > Hf * 0.55f) {
                        const float bar = std::fmod(p.y + 100.0f, 0.022f);
                        if (std::fabs(std::fabs(q.x) - W * 0.14f) < 0.0045f && bar < 0.008f) return PART_METAL;
                        if (bar < 0.0065f) return PART_LACE;
                    }
                }
                if (p.y > shoeTopY() - 0.012f) return PART_TRIM;
                return PART_BASE;
            }
            case 3: {
                /* Articulated gothic sabaton lames + brass edge rivets! */
                if (p.y > c.ankle.y + 0.012f) {
                    const float band = std::fmod(p.y - c.ankle.y + 100.0f, 0.036f);
                    if (band < 0.0040f) return PART_TRIM;
                    if (band > 0.006f && band < 0.013f && std::fabs(q.x) > W * 0.34f && std::fabs(q.z) < 0.012f) return PART_METAL;
                } else {
                    const float lame = std::fmod(std::fabs(q.z) + 100.0f + 0.015f, 0.030f);
                    if (up > 0.012f && q.z < -L * 0.02f && lame < 0.0040f) return PART_TRIM;
                }
                return PART_STEEL;
            }
            case 4: {
                /* Ankle-strap platform stiletto: silver side buckle, metallic heel tip & crimson lacquered sole! */
                if (std::fabs(p.y - (c.ankle.y + 0.010f)) < 0.0085f) {
                    const bool outerBuckle = (static_cast<float>(side) * (p.x - c.ankle.x) > m_.ankleRx * 0.52f) &&
                                             std::fabs(p.z - c.ankle.z) < 0.016f;
                    return outerBuckle ? PART_METAL : PART_ACCENT;
                }
                if (p.y < 0.008f && q.z > c.heelL.z - 0.020f) return PART_METAL; /* metallic stiletto tip */
                if (up < -0.0045f && p.y > 0.008f) return PART_BASE;             /* gloss heel column     */
                if (up < 0.0045f) return PART_OUTSOLE;                           /* crimson lacquer sole  */
                return PART_BASE;
            }
            case 5: {
                if (up < 0.010f) return PART_OUTSOLE;
                if (up < 0.031f) return PART_SOLE;
                /* Two anodized fastening bands + front locking latch round the EVA shaft. */
                const float h = p.y - c.ankle.y;
                if ((h > 0.045f && h < 0.062f) || p.y > shoeTopY() - 0.016f) {
                    if (std::fabs(q.x) < 0.016f && p.z < c.ankle.z) return PART_METAL;
                    return PART_TRIM;
                }
                return PART_BASE;
            }
            default: return PART_BASE;
        }
    }
    const auto sq = [](float v) { return v * v; };
    const int o = apparel_.outfit;
    const float H = m_.height;
    if (region == REGION_GEAR) {
        int piece = GEAR_NONE;
        gearField(p, &piece);
        if (o == 5 || o == 13) {
            /* Articulated Gothic plate lames, brass rivets on Knight (o == 5), & molten magma runes on Hellknight (o == 13)! */
            if (piece == GEAR_NECKRING) return (o == 13 && p.y > m_.y.neckBaseY + 0.028f * H) ? PART_TRIM : PART_BASE;
            if (piece == GEAR_FAULD) {
                const float lame = std::fmod((m_.y.waistY - p.y) + 100.0f, 0.034f);
                if (lame < 0.005f) return PART_TRIM;
                if (o == 5 && lame > 0.012f && lame < 0.020f &&
                    std::fmod(std::fabs(p.x) + 0.035f, 0.070f) < 0.008f) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_CUIRASS) {
                if (p.y < m_.y.waistY + 0.008f * H) return PART_TRIM;
                const bool front = (p.z < m_.chest.centreZ);
                if (o == 5 && front) {
                    /* Heraldic gold/brass collar chain & sternum medallion on Gothic knight plate! */
                    const float chainArc = m_.y.neckBaseY - 0.024f * H + 0.026f * H * sq(p.x / maxf(0.08f, m_.chest.rx * 0.72f));
                    if (std::fabs(p.x) < m_.chest.rx * 0.72f && std::fabs(p.y - chainArc) < 0.0055f) return PART_METAL;
                    if (sq(p.x) + sq(p.y - (m_.y.neckBaseY - 0.032f * H)) < sq(0.014f)) return PART_METAL;
                    /* Gothic V-chevron edge trim. */
                    const float vLine = std::fabs(std::fabs(p.x) - (p.y - m_.y.waistY) * 0.38f);
                    if (std::fabs(vLine - 0.064f) < 0.0040f) return PART_METAL;
                }
                if (o == 13 && front) {
                    /* Incandescent molten-magma sternum core + branching gothic rune fissures! */
                    const float coreR = std::sqrt(sq(p.x) + sq((p.y - (m_.y.bustY + 0.010f * H)) * 0.82f));
                    if (coreR < 0.019f) return PART_BUTTON;
                    if (coreR < 0.026f) return PART_TRIM;
                    const float vLine = std::fabs(std::fabs(p.x) - (p.y - m_.y.waistY) * 0.42f);
                    const float vLine2 = std::fabs(std::fabs(p.x) - 0.038f - (p.y - m_.y.waistY) * 0.28f);
                    if (vLine < 0.0045f || vLine2 < 0.0038f || std::fabs(p.x) < 0.0042f) return PART_BUTTON;
                    if (vLine < 0.0085f || vLine2 < 0.0072f || std::fabs(p.x) < 0.0080f) return PART_TRIM;
                }
                return PART_BASE;
            }
            if (piece == GEAR_PAULDRON) {
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                const float drop = c.shoulder.y - p.y;
                if (drop > 0.0f && std::fmod(drop + 100.0f, 0.040f) < 0.0050f) return (o == 13) ? PART_BUTTON : PART_METAL;
                if (o == 13 && drop < -0.015f) return PART_TRIM; /* glowing horn/blade edge */
            }
            if (piece == GEAR_TASSET) {
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                const float botY = c.hipJoint.y - m_.thighLen * 0.36f;
                if (p.y < botY + 0.016f) return (o == 13) ? PART_TRIM : PART_METAL;
            }
            if (piece == GEAR_POLEYN || piece == GEAR_COUTER) {
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                const float refY = (piece == GEAR_POLEYN) ? c.knee.y : c.elbow.y;
                if (std::fabs(p.y - refY) < 0.0060f) return (o == 13) ? PART_BUTTON : PART_METAL;
            }
            return PART_BASE;
        }
        if (o == 14) {
            /* Cybernetic Exosuit: concentric glowing arc core, servo LED rings, dorsal spine & titanium panels! */
            if (piece == GEAR_CHESTBOX) {
                const float r = std::sqrt(sq(p.x) + sq(p.y - suitBoxY_));
                if (r < 0.014f) return PART_BUTTON;                      /* incandescent cyan-white core */
                if (r > 0.018f && r < 0.023f) return PART_ACCENT;        /* outer telemetry LED ring     */
                if (r < 0.030f) return PART_METAL;                       /* machined chrome bezel        */
                return PART_PANEL;
            }
            if (piece == GEAR_PACK) {
                /* Segmented cyber-spine vertebrae with glowing power nodes along midline. */
                const float seg = std::fmod((p.y - m_.y.waistY) + 100.0f, 0.028f);
                if (std::fabs(p.x) < 0.007f && seg < 0.010f) return PART_BUTTON;
                return (seg < 0.005f) ? PART_TRIM : PART_METAL;
            }
            if (piece == GEAR_BELT) {
                if (p.z < m_.waist.centreZ && std::fabs(p.x) < 0.022f) return PART_BUTTON;
                if (std::fabs(std::fabs(p.x) - m_.hip.rx * 0.76f) < 0.012f) return PART_ACCENT;
                return PART_PANEL;
            }
            if (piece == GEAR_CUIRASS) {
                const bool front = (p.z < m_.chest.centreZ);
                if (front) {
                    const float diag = std::fabs(std::fabs(p.x) - 0.048f - (p.y - m_.y.bustY) * 0.35f);
                    if (diag < 0.0045f) return PART_ACCENT;  /* glowing neon circuit trace */
                    if (std::fabs(std::fabs(p.x) - 0.088f) < 0.0030f) return PART_TRIM; /* panel seam */
                }
                if (p.y < lerpf(m_.y.waistY, m_.y.underbustY, 0.48f) + 0.010f) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_PAULDRON) {
                /* Circular glowing servo actuator LED ring on outer deltoid! */
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                const float ringR = std::sqrt(sq(p.y - (c.shoulder.y - 0.012f)) + sq(p.z - c.shoulder.z));
                if (std::fabs(ringR - 0.024f) < 0.0045f) return PART_BUTTON;
                if (ringR < 0.019f) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_BRACER || piece == GEAR_GREAVE) {
                const float stripe = std::fmod(p.y + 100.0f, 0.058f);
                if (stripe < 0.0050f) return PART_ACCENT;
                if (stripe > 0.0050f && stripe < 0.0095f) return PART_METAL;
                return PART_BASE;
            }
            return PART_BASE;
        }
        if (o == 6) {
            /* Ranger Leather & Steel Brigandine (/avatar/armor/copilot_image_1788557761477.jpeg):
               plush dark fur shoulder mantle, etched steel pectoral gorget, cross-laced sternum,
               buckled ranger baldric, silver-emerald belt buckle, & studded leather tassets! */
            if (piece == GEAR_NECKRING) return PART_PANEL; /* plush dark wolf-fur mantle */
            if (piece == GEAR_BELT) {
                const bool front = p.z < m_.waist.centreZ;
                if (front && std::fabs(p.x) < 0.026f && std::fabs(p.y - m_.y.waistY) < 0.020f) {
                    if (sq(p.x) + sq(p.y - m_.y.waistY) < sq(0.009f)) return PART_BUTTON; /* emerald cabochon */
                    return PART_METAL;                                                     /* ornate silver frame */
                }
                return PART_ACCENT;
            }
            if (piece == GEAR_SKIRT) {
                /* V-pointed embossed tasset straps with brass rivets & silver border trim. */
                const float turn = std::atan2(p.x, -(p.z - m_.hip.centreZ)) / 6.2831853f + 0.5f;
                const float strap = std::fmod(turn * 16.0f + 100.0f, 1.0f);
                if (strap < 0.11f) return PART_TRIM;
                const float hem = m_.y.crotchY - m_.thighLen * 0.34f;
                if (std::fabs(strap - 0.55f) < 0.15f && std::fabs(p.y - (hem + 0.028f)) < 0.009f) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_CUIRASS) {
                const bool front = p.z < m_.chest.centreZ;
                /* Etched darkened-steel pectoral gorget across the upper chest! */
                if (p.y > m_.y.bustY + 0.034f * H) {
                    if (p.y < m_.y.bustY + 0.041f * H) return PART_METAL;
                    return PART_STEEL;
                }
                if (front) {
                    /* Diagonal ranger baldric strap + brass chest buckle! */
                    const float baldric = std::fabs(p.x + (p.y - m_.y.bustY) * 0.58f);
                    if (baldric < 0.018f) {
                        if (std::fabs(p.y - m_.y.bustY) < 0.016f) return PART_METAL;
                        return PART_ACCENT;
                    }
                    /* Cross-laced sternum cord + brass eyelets! */
                    if (std::fabs(p.x) < 0.016f) {
                        const float laceCross = std::fabs(std::sin((p.y - m_.y.waistY) * 105.0f) * 0.012f - p.x);
                        const float laceCross2 = std::fabs(-std::sin((p.y - m_.y.waistY) * 105.0f) * 0.012f - p.x);
                        if (std::fabs(std::fabs(p.x) - 0.013f) < 0.0038f &&
                            std::fmod(p.y + 100.0f, 0.030f) < 0.008f) return PART_METAL;
                        if (minf(laceCross, laceCross2) < 0.0032f) return PART_LACE;
                        if (std::fabs(p.x) < 0.0040f) return PART_TRIM;
                    }
                }
                /* Brigandine brass rivet grid. */
                const float gx = std::fmod(std::fabs(p.x) + 0.0225f, 0.045f) - 0.0225f;
                const float gy = std::fmod(p.y + 100.0f, 0.050f) - 0.025f;
                if (sq(gx) + sq(gy) < sq(0.0052f)) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_BRACER) {
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                const Vec3 axisF = (c.wrist - c.elbow).normalizedOr({0.0f, -1.0f, 0.0f});
                const float f = (p - c.elbow).dot(axisF);
                const float strap = std::fmod(f + 100.0f, 0.038f);
                if (strap < 0.0075f) {
                    if (std::fabs(p.z - c.wrist.z) < 0.012f) return PART_METAL;
                    return PART_ACCENT;
                }
                return PART_BASE;
            }
            return PART_BASE;
        }
        if (o == 7) {
            if (piece == GEAR_NECKRING) {
                const float ang = std::atan2(p.x, -(p.z - m_.neck.centreZ));
                if (std::fmod(std::fabs(ang) * 1.91f + 100.0f, 1.0f) < 0.14f &&
                    p.y > m_.y.neckBaseY + 0.022f * H) return PART_BUTTON;
                return PART_METAL;
            }
            if (piece == GEAR_GLOVE) return PART_TRIM;
            if (piece == GEAR_CHESTBOX) {
                if (p.z > suitFrontZ_ - 0.034f) return PART_BASE;
                const float bx = p.x, by = p.y - suitBoxY_;
                if (std::fabs(bx) < 0.064f && std::fabs(by) < 0.038f) {
                    if (sq(bx + 0.038f) + sq(by + 0.010f) < sq(0.010f)) return PART_ACCENT;
                    if (sq(bx - 0.038f) + sq(by + 0.010f) < sq(0.010f)) return PART_METAL;
                    if (std::fabs(bx) < 0.028f && std::fabs(by - 0.015f) < 0.0075f) return PART_BUTTON;
                    if (std::fabs(bx) < 0.028f && std::fabs(by + 0.002f) < 0.0045f) return PART_BUTTON;
                    return PART_PANEL;
                }
                return PART_BASE;
            }
            if (piece == GEAR_PACK) {
                const float bx = std::fabs(p.x), by = p.y - (m_.y.bustY + 0.004f * H);
                if (p.z > suitBackZ_ + 0.084f) {
                    if (std::fabs(bx - 0.104f) < 0.004f && std::fabs(by) < 0.160f) return PART_TRIM;
                    if (std::fabs(std::fabs(by) - 0.160f) < 0.004f && bx < 0.104f) return PART_TRIM;
                    if (bx < 0.062f && std::fabs(by - 0.105f) < 0.018f) return PART_PANEL;
                    if (bx < 0.048f && std::fabs(by + 0.095f) < 0.010f) return PART_BUTTON;
                }
                return PART_BASE;
            }
            return PART_BASE;
        }
        /* --- Standalone 3D Headgear / Horns / Ears / Tails / Wings part classification --- */
        if (piece == GEAR_HORNS) return PART_SHIRT;     /* obsidian-to-crimson keratin horn gradient */
        if (piece == GEAR_RAM_HORNS) {
            /* Royal swept ram horns: metallic gold/obsidian ornamental bands + ridged keratin! */
            const float headH = m_.y.crownY - m_.y.chinY;
            const float zc = m_.head.centreZ;
            const float sx = (p.x >= 0.0f) ? 1.0f : -1.0f;
            const Vec3 p0(sx * m_.head.rx * 0.62f, m_.y.crownY - headH * 0.16f, zc - m_.head.rz * 0.26f);
            const Vec3 p1(sx * (m_.head.rx * 1.18f + 0.018f), m_.y.crownY + 0.025f, zc + m_.head.rz * 0.10f);
            const Vec3 p2(sx * (m_.head.rx * 1.48f + 0.030f), m_.y.eyeY + 0.015f, zc + m_.head.rz * 0.44f);
            if ((p - p0.lerp(p1, 0.58f)).length() < 0.029f || (p - p1.lerp(p2, 0.46f)).length() < 0.025f) {
                return PART_METAL;
            }
            return PART_SHIRT;
        }
        if (piece == GEAR_DEVIL_TAIL) return PART_SHIRT;
        if (piece == GEAR_BUNNY_TAIL) return PART_LACE; /* fluffy snow-white cottontail */
        if (piece == GEAR_DEMON_WINGS) {
            /* Dark obsidian wing bones along top crest + crimson-veined leathery bat membrane! */
            const float crestY = m_.y.shoulderY + 0.08f;
            return (p.y > crestY) ? PART_TRIM : PART_ACCENT;
        }
        if (piece == GEAR_FEATHER_WINGS) {
            /* Upper plush covert wing arch vs cascading flight feather plumes! */
            const float covertY = m_.y.shoulderY + 0.02f;
            return (p.y > covertY) ? PART_TRIM : PART_LACE;
        }
        if (piece == GEAR_CREST) return PART_ACCENT;    /* Imperial crimson Roman horsehair crista */
        if (piece == GEAR_HELM) {
            if (apparel_.headgear == 2) {
                /* Roman Galea: polished steel/bronze bowl + brass brow peak & cheek-guard trim! */
                if (std::fabs(p.y - (browRidge_.y + 0.018f)) < 0.008f) return PART_METAL;
                return PART_STEEL;
            }
            if (apparel_.headgear == 3) {
                /* Gothic Knight Visor Helm: dark ocular sight-slit + breathing holes + brass brow trim! */
                if (p.z < m_.head.centreZ - m_.head.rz * 0.65f && std::fabs(p.y - m_.y.eyeY) < 0.0055f &&
                    std::fabs(p.x) > 0.008f && std::fabs(p.x) < m_.head.rx * 0.65f) return PART_PANEL;
                if (std::fabs(p.y - (m_.y.eyeY + 0.014f)) < 0.0040f) return PART_METAL;
                return PART_STEEL;
            }
            return PART_PANEL; /* satin bunny headband */
        }
        if (piece == GEAR_BUNNY_EARS) {
            /* Recessed pale-blush satin inner ear facing forward (-Z), gloss velvet outer ear! */
            if (p.z < m_.head.centreZ - 0.014f) {
                const float sx = (p.x >= 0.0f) ? 1.0f : -1.0f;
                const float cock = (p.x >= 0.0f) ? 0.036f : 0.016f;
                const float t = saturate((p.y - m_.y.crownY) / 0.18f);
                const float spineX = sx * (m_.head.rx * lerpf(0.44f, 0.64f, t) + cock * t);
                if (std::fabs(p.x - spineX) < 0.013f && p.y < m_.y.crownY + 0.165f) return PART_TOECAP;
            }
            return PART_PANEL;
        }
        if (piece == GEAR_NURSE_CAP) {
            /* Crisp snow-white nurse cap + crimson medical cross emblem on the front turn-up! */
            if (p.z < m_.head.centreZ - m_.head.rz * 0.25f) {
                const float cx = p.x, cy = p.y - (m_.y.crownY + 0.026f);
                if ((std::fabs(cx) < 0.0055f && std::fabs(cy) < 0.015f) ||
                    (std::fabs(cy) < 0.0055f && std::fabs(cx) < 0.015f)) return PART_ACCENT;
                if (std::fabs(cy + 0.018f) < 0.004f) return PART_ACCENT;
            }
            return PART_SOLE;
        }
        if (piece == GEAR_CROWN) {
            /* Sculpted crimson gothic roses along the front band + blackened silver cathedral spikes! */
            const float headH = m_.y.crownY - m_.y.chinY;
            if (p.z < m_.head.centreZ - m_.head.rz * 0.72f && p.y < m_.y.crownY - headH * 0.012f &&
                std::fabs(p.x) < 0.056f) return PART_ACCENT;
            return PART_METAL;
        }
        if (piece == GEAR_VISOR) {
            /* Glowing neon cyber optic bar across the eyes + brushed titanium temple pods! */
            if (std::fabs(p.x) < m_.head.rx * 0.88f && p.z < m_.head.centreZ - m_.head.rz * 0.55f &&
                std::fabs(p.y - (m_.y.eyeY + 0.002f)) < 0.011f) return PART_BUTTON;
            return PART_METAL;
        }
        /* --- Outfit-specific Gear pieces (17, 18, 19, 20, 22, 24, 26) --- */
        if (o == 17) {
            /* Harley Jester: gold/silver pyramid-studded choker, angled diamond belt & split red/black gauntlets! */
            if (piece == GEAR_NECKRING) {
                if (std::fmod(std::fabs(p.x) + 0.014f, 0.028f) < 0.007f) return PART_METAL;
                return PART_PANEL;
            }
            if (piece == GEAR_BELT) {
                if (p.z < m_.waist.centreZ && std::fabs(p.x) < 0.024f) return PART_METAL;
                if (std::fmod(std::fabs(p.x) + 0.016f, 0.032f) < 0.008f) return PART_METAL;
                return PART_PANEL;
            }
            if (piece == GEAR_BRACER) return (p.x < 0.0f) ? PART_ACCENT : PART_PANEL;
        }
        if (o == 18) {
            /* Devil Succubus: spiked obsidian choker with ruby cabochon + laced gothic arm cuffs! */
            if (piece == GEAR_NECKRING) {
                if (p.z < m_.neck.centreZ && std::fabs(p.x) < 0.010f) return PART_BUTTON; /* crimson ruby */
                if (std::fmod(std::fabs(p.x) + 0.015f, 0.030f) < 0.006f) return PART_METAL;
                return PART_PANEL;
            }
            if (piece == GEAR_BRACER) {
                return (std::fmod(p.y + 100.0f, 0.026f) < 0.006f) ? PART_ACCENT : PART_PANEL;
            }
        }
        if (o == 19) {
            /* Imperial Roman Centurion: burnished bronze/steel lorica, brass medallions & leather pteruges! */
            if (piece == GEAR_CUIRASS || piece == GEAR_GREAVE || piece == GEAR_BRACER) {
                if (piece == GEAR_CUIRASS && p.y < m_.y.waistY + 0.010f) return PART_METAL;
                return PART_METAL; /* burnished Imperial bronze! */
            }
            if (piece == GEAR_PAULDRON) {
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                if (std::fmod(maxf(0.0f, c.shoulder.y - p.y) + 100.0f, 0.028f) < 0.0055f) return PART_METAL;
                return PART_STEEL; /* banded lorica segmentata steel with brass borders! */
            }
            if (piece == GEAR_BELT) {
                if (std::fmod(std::fabs(p.x) + 0.016f, 0.032f) < 0.010f) return PART_METAL;
                return PART_ACCENT;
            }
            if (piece == GEAR_SKIRT) {
                /* Leather pteruges straps studded with brass medallions! */
                if (std::fmod(p.y + 100.0f, 0.042f) < 0.012f) return PART_METAL;
                return PART_ACCENT;
            }
        }
        if (o == 20) {
            /* Nordic Viking / Valkyrie: wolf-fur shoulder capelet, bronze knotwork buckle & leather harness! */
            if (piece == GEAR_NECKRING) return PART_PANEL; /* directional wolf/bear fur mantle! */
            if (piece == GEAR_BELT) {
                if (p.z < m_.waist.centreZ && sq(p.x) + sq(p.y - m_.y.waistY) < sq(0.026f)) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_SKIRT) {
                if (p.y > m_.y.waistY - 0.038f) return PART_PANEL; /* fur kilt trim at waist */
                if (std::fmod(std::fabs(p.x) + 0.020f, 0.040f) < 0.008f &&
                    std::fmod(p.y + 100.0f, 0.048f) < 0.010f) return PART_METAL;
                return PART_BASE;
            }
            if (piece == GEAR_CUIRASS || piece == GEAR_BRACER) {
                if (std::fmod(p.y + 100.0f, 0.042f) < 0.008f) return PART_METAL;
                return PART_BASE;
            }
        }
        if (o == 22) {
            /* Velvet Club Bunny: crisp snow-white French tuxedo collar & wrist cuffs + black satin bow-tie! */
            if (piece == GEAR_CHESTBOX) return PART_PANEL; /* black satin bow-tie */
            if (piece == GEAR_NECKRING) return PART_SOLE;  /* crisp white wing collar */
            if (piece == GEAR_BRACER) {
                const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
                if (static_cast<float>(c.side) * (p.x - c.wrist.x) > m_.wristR * 0.45f &&
                    std::fabs(p.z - c.wrist.z) < 0.012f) return PART_METAL; /* gold/silver cufflink! */
                return PART_SOLE; /* crisp white French cuff! */
            }
        }
        if (o == 24) {
            /* Heavy Ballistic Trench Armor (Sappenpanzer): dark gunmetal iron plates + heavy rivets! */
            if (piece == GEAR_FAULD) {
                const float lame = std::fmod((m_.y.waistY - p.y) + 100.0f, 0.052f);
                if (lame < 0.006f) return PART_TRIM;
                if (std::fabs(std::fabs(p.x) - 0.085f) < 0.009f && lame > 0.018f && lame < 0.032f) return PART_METAL;
                return PART_STEEL;
            }
            if (piece == GEAR_CUIRASS && p.z < m_.chest.centreZ &&
                std::fabs(std::fabs(p.x) - 0.078f) < 0.014f && p.y > m_.y.bustY + 0.02f) {
                return PART_ACCENT; /* heavy leather suspension straps over the Sappenpanzer! */
            }
            return PART_STEEL;
        }
        if (o == 26 || piece == GEAR_HARNESS) {
            /* O-Ring Leather Body Harness: gleaming silver O-rings at throat, sternum, navel & mid-thighs! */
            const bool front = p.z < m_.chest.centreZ;
            const float garterY = m_.y.kneeY + m_.thighLen * 0.44f;
            if (front) {
                if (sq(p.x) + sq(p.y - (m_.y.neckBaseY + 0.020f * H)) < sq(0.014f)) return PART_METAL;
                if (sq(p.x) + sq(p.y - (m_.y.bustY + 0.038f * H)) < sq(0.015f)) return PART_METAL;
                if (sq(p.x) + sq(p.y - (m_.y.waistY + 0.006f * H)) < sq(0.015f)) return PART_METAL;
                if (sq(std::fabs(p.x) - m_.legSeparation * 1.02f) + sq(p.y - garterY) < sq(0.014f)) return PART_METAL;
                if (std::fmod(std::fabs(p.x) + 0.016f, 0.032f) < 0.006f &&
                    std::fabs(p.y - (m_.y.waistY + 0.006f * H)) < 0.006f) return PART_METAL;
            }
            return PART_PANEL; /* rich matte obsidian harness leather! */
        }
        if (o == 21) {
            /* Victorian Gothic Doll: faceted Blood-Ruby pendant, antique silver filigree choker rim & dark velvet cuffs! */
            const float collarY = m_.y.neckBaseY + 0.024f * H;
            if (piece == GEAR_CHESTBOX) return PART_BUTTON;
            if (piece == GEAR_NECKRING && std::fabs(p.y - collarY) > 0.0072f) return PART_METAL;
            return PART_PANEL;
        }
        if (o == 27) {
            /* Dark Valkyrie blackened obsidian plate with Blood-Ruby throat gem & crimson-silver embossed trim! */
            if (piece == GEAR_CHESTBOX) return PART_BUTTON;
            if (piece == GEAR_NECKRING) return PART_TRIM;
            if (piece == GEAR_PAULDRON && p.y > m_.y.shoulderY + m_.deltoidR * 0.40f) return PART_TRIM;
            if (piece == GEAR_CUIRASS && std::fabs(p.x) < 0.022f && p.z < m_.chest.centreZ) return PART_TRIM;
            if (piece == GEAR_POLEYN && p.y > m_.y.kneeY + m_.kneeR * 0.65f) return PART_TRIM;
            return PART_STEEL;
        }
        return PART_BASE;
    }
    if (region == REGION_CLOTH_UPPER) {
        const float ax = std::fabs(p.x);
        const float opening = frontOpening(p);
        const bool front = p.z < m_.chest.centreZ - m_.chest.rz * 0.20f;
        /* Sleeve or trunk, and how far along the arm (measured as a sleeve's reach is). */
        const Chain& c = chain((p.x >= 0.0f) ? 1 : -1);
        const bool onSleeve = armChain(p, c) < trunkAndLegs(p);
        const Vec3 armAxis = (c.elbow - c.shoulder).normalizedOr({0.0f, -1.0f, 0.0f});
        const float along = (p - c.shoulder).dot(armAxis);
        const float wristReach = m_.upperArmLen + m_.forearmLen;
        switch (o) {
            case 1: {   /* T-shirt: ribbed crew collar, shoulder seam & twin-needle sleeve/bottom hem */
                if (onSleeve && std::fabs(along - (m_.upperArmLen * 0.36f - 0.010f)) < 0.0045f) return PART_ACCENT;
                if (!onSleeve && p.y > m_.y.neckBaseY - 0.012f * H && ax < m_.neck.rx * 1.48f) return PART_ACCENT;
                if (!onSleeve && std::fabs(p.y - (m_.y.hipY - 0.016f * H)) < 0.0040f) return PART_TRIM;
                return PART_BASE;
            }
            case 2: {   /* Couture evening gown: sheer Chantilly lace sweetheart yoke, jeweled waist sash & lace hem */
                if (std::fabs(p.y - m_.y.waistY) < 0.015f) {
                    if (front && sq(p.x) + sq(p.y - m_.y.waistY) < sq(0.013f)) return PART_METAL; /* filigree brooch */
                    return PART_ACCENT;
                }
                const float sweetDip = front ? 0.016f * H * std::exp(-(p.x * p.x) / (0.042f * 0.042f)) : 0.012f * H;
                const float topEdge = m_.y.bustY + 0.054f * H - sweetDip;
                if (p.y > topEdge - 0.022f) return PART_TRIM; /* sheer floral Chantilly lace bodice trim */
                if (p.y < m_.y.soleY + 0.036f * H) return PART_TRIM; /* scalloped floral lace hem border */
                return PART_BASE;
            }
            case 3: {   /* Suit: pleated shirt, silk tie + silver tie bar, satin lapels, pocket square, cuff & front buttons */
                const float topY = m_.y.neckBaseY + 0.012f * H;
                const float apexY = lerpf(m_.y.waistY, m_.y.underbustY, 0.55f);
                if (opening < 0.0f) {
                    const float t = saturate((topY - p.y) / maxf(1e-3f, topY - apexY));
                    const float half = (t < 0.12f) ? 0.017f : lerpf(0.011f, 0.025f, (t - 0.12f) / 0.88f);
                    if (ax < half) {
                        if (std::fabs(p.y - lerpf(apexY, topY, 0.44f)) < 0.0032f && ax < half * 0.90f) return PART_METAL; /* silver tie bar */
                        return PART_TIE;
                    }
                    return PART_SHIRT;
                }
                if (opening < 0.0065f) return PART_TRIM;
                if (opening < 0.026f && p.y > apexY + 0.02f) return PART_ACCENT; /* silk satin lapel facing */
                if (onSleeve) {
                    if (along > wristReach * 0.955f - 0.018f) return PART_SHIRT;
                    if (p.z > c.wrist.z - 0.010f && along > wristReach * 0.955f - 0.068f && along < wristReach * 0.955f - 0.024f) {
                        if (std::fmod(along + 100.0f, 0.011f) < 0.0055f && std::fabs(p.z - (c.wrist.z + 0.014f)) < 0.0055f) return PART_BUTTON;
                    }
                    return PART_BASE;
                }
                if (front) {
                    if (p.y < apexY && ax < 0.0034f) return PART_TRIM;
                    for (int b = 0; b < 2; ++b) {
                        const float by = apexY - 0.030f - 0.075f * static_cast<float>(b);
                        if (sq(p.x - 0.014f) + sq(p.y - by) < sq(0.0085f)) return PART_BUTTON;
                    }
                    if (p.x > 0.050f && p.x < 0.098f && std::fabs(p.y - (m_.y.bustY + 0.022f * H)) < 0.0055f) return PART_SHIRT;
                    /* Jetted hip pocket flaps. */
                    if (ax > 0.058f && ax < 0.126f && std::fabs(p.y - (m_.y.waistY - 0.048f)) < 0.0055f) return PART_TRIM;
                }
                return PART_BASE;
            }
            case 4: {   /* Denim jacket: ribbed white tee, trucker V-pleats, copper top-stitching, shank buttons & flap pockets */
                if (opening < 0.0f) return PART_SHIRT;
                const float hemY = lerpf(m_.y.hipY, m_.y.waistY, 0.45f);
                if (onSleeve) {
                    if (std::fabs(along - (wristReach * 0.945f - 0.022f)) < 0.0055f && std::fabs(p.z - c.wrist.z) < 0.0065f) return PART_BUTTON;
                    return (std::fabs(along - (wristReach * 0.945f - 0.045f)) < 0.0038f) ? PART_TRIM : PART_BASE;
                }
                if (front) {
                    if (opening > 0.011f && opening < 0.0165f) return PART_TRIM;
                    /* Trucker V-tapered front pleats from chest pocket down to waist band! */
                    const float vPleat = 0.072f + (p.y - hemY) * 0.12f;
                    if (p.y > hemY + 0.036f && p.y < m_.y.bustY + 0.030f * H && std::fabs(ax - vPleat) < 0.0034f) return PART_TRIM;
                    if (p.x > 0.040f && p.x < 0.060f) {
                        const float u = std::fmod(p.y - hemY + 100.0f, 0.070f) - 0.035f;
                        if (sq(p.x - 0.0495f) + sq(u) < sq(0.0068f)) return PART_BUTTON;
                    }
                    const float flapY = m_.y.bustY + 0.030f * H;
                    if (ax > 0.060f && ax < 0.124f) {
                        if (std::fabs(p.y - flapY) < 0.0036f) return PART_TRIM;
                        const float v = flapY - 0.022f - 0.012f * (1.0f - std::fabs((ax - 0.092f) / 0.032f));
                        if (std::fabs(p.y - v) < 0.0036f) return PART_TRIM;
                        if (sq(ax - 0.092f) + sq(p.y - (flapY - 0.019f)) < sq(0.0065f)) return PART_BUTTON;
                    }
                }
                if (std::fabs(p.y - (m_.y.bustY + 0.062f * H)) < 0.0036f) return PART_TRIM;     /* yoke      */
                if (std::fabs(p.y - (hemY + 0.036f)) < 0.0036f) return PART_TRIM;              /* waistband */
                return PART_BASE;
            }
            case 7: {   /* Spacesuit: accordion joint bearings, commander stripes, wrist lock rings */
                if (onSleeve) {
                    if (along > wristReach * 0.985f - 0.026f) return PART_METAL;
                    if (std::fabs(along - m_.upperArmLen) < 0.034f) return PART_TRIM;
                    if (along > 0.015f && along < 0.052f) return PART_TRIM;
                    if (along > m_.upperArmLen * 0.40f && along < m_.upperArmLen * 0.40f + 0.036f) return PART_ACCENT;
                    return PART_BASE;
                }
                if (std::fabs(p.y - m_.y.waistY) < 0.016f) return PART_TRIM;
                return PART_BASE;
            }
            case 8: {   /* Sculpted athletic wear: breathable honeycomb mesh clavicle/side zones & contrast underband */
                if (m_.sex == AF_SEX_FEMALE) {
                    const float b = saturate(m_.bust);
                    const float hemY = m_.y.underbustY - 0.018f * H - 0.022f * H * b * b;
                    if (p.y < hemY + 0.018f) return PART_ACCENT;
                    if (p.y > m_.y.bustY + 0.032f * H) return PART_TRIM; /* breathable mesh yoke */
                }
                if (!onSleeve && ax > m_.waist.rx * 0.76f) return PART_ACCENT;
                if (!onSleeve && front && std::fabs(ax - m_.chest.rx * 0.48f) < 0.0035f) return PART_TRIM;
                return PART_BASE;
            }
            case 9: {   /* Tailored coat: ribbed turtleneck, epaulettes, lapels, belted waist with silver buckle & cuff straps */
                if (opening < 0.0f) return PART_SHIRT;
                if (opening < 0.0060f) return PART_TRIM;
                if (!onSleeve && p.y > m_.y.shoulderY - 0.008f && ax > m_.neck.rx * 1.35f && std::fabs(p.z) < 0.022f) {
                    if (std::fabs(ax - m_.biacromialHalf * 0.78f) < 0.008f) return PART_BUTTON;
                    return PART_ACCENT; /* shoulder epaulettes */
                }
                if (!onSleeve && std::fabs(p.y - m_.y.waistY) < 0.019f) {
                    if (front && ax < 0.022f) return PART_METAL;
                    return PART_ACCENT;
                }
                if (onSleeve && along > wristReach * 0.965f - 0.040f && along < wristReach * 0.965f - 0.022f) {
                    if (std::fabs(p.z - c.wrist.z) < 0.010f) return PART_METAL;
                    return PART_ACCENT;
                }
                if (front) {
                    const float apexY = lerpf(m_.y.waistY, m_.y.underbustY, 0.95f);
                    if (p.y < apexY && std::fabs(p.x + 0.006f) < 0.0034f) return PART_TRIM;
                    for (int b = 0; b < 3; ++b) {
                        const float by = apexY - 0.055f - 0.105f * static_cast<float>(b);
                        if (sq(p.x - 0.028f) + sq(p.y - by) < sq(0.010f)) return PART_BUTTON;
                        if (sq(p.x + 0.028f) + sq(p.y - by) < sq(0.010f)) return PART_BUTTON;
                    }
                }
                return PART_BASE;
            }
            case 10: {  /* Triangle plunge halter bikini (/avatar/guides/body): silver sternum ring, back clasp & halter binding */
                const float b = saturate(m_.bust);
                const float bandBot = m_.y.underbustY - 0.010f * H - 0.034f * H * b * b;
                const float bridgeY = lerpf(bandBot, m_.y.bustY, 0.44f);
                if (front && sq(p.x) + sq(p.y - bridgeY) < sq(0.0115f)) return PART_METAL; /* silver sternum O-ring */
                if (!front && ax < 0.014f && std::fabs(p.y - (bandBot + 0.014f)) < 0.014f) return PART_METAL; /* back clasp */
                if (p.y > m_.y.bustY + (0.042f + 0.008f * b) * H) return PART_ACCENT; /* halter neck straps */
                return PART_BASE;
            }
            case 11: {  /* Gothic Boned Corset (/avatar/female/7.jpg): Chantilly lace cup trim, 6 silver busk clasps, 12 bones, crimson brocade! */
                if (p.y < m_.y.hipY + 0.004f * H) {
                    const float skirtHem = m_.y.crotchY - m_.thighLen * 0.24f;
                    if (p.y < skirtHem + 0.020f) return PART_TRIM; /* scalloped floral lace hem */
                    return PART_BASE;
                }
                const float sweetDip = front ? 0.018f * H * std::exp(-(p.x * p.x) / (0.038f * 0.038f)) : 0.014f * H;
                const float topEdge = m_.y.bustY + 0.048f * H - sweetDip;
                if (p.y > topEdge - 0.018f || std::fabs(p.y - (m_.y.hipY + 0.014f * H)) < 0.009f) return PART_TRIM;
                /* 6 gleaming silver front busk clasps along x = 0. */
                if (front && ax < 0.0055f) {
                    const float clasp = std::fmod(p.y + 100.0f, 0.026f);
                    return (clasp < 0.010f) ? PART_METAL : PART_TRIM;
                }
                /* 12 vertical steel-boning satin channels around the corset! */
                const float angle = std::atan2(p.x, -(p.z - m_.waist.centreZ));
                const float bone = std::fmod(std::fabs(angle) * 5.73f + 100.0f, 1.0f);
                if (bone < 0.095f) return PART_TRIM;
                /* Crimson/velvet damask brocade hourglass front panel. */
                if (front && ax < m_.waist.rx * 0.58f) return PART_ACCENT;
                return PART_BASE;
            }
            case 12: {  /* Studded Gothic Biker Jacket (/avatar/new/gothic_biker_in_a_neon_garage): studded lapels, chrome zips, laced crop top */
                if (p.y > m_.y.neckBaseY - 0.002f * H && ax < m_.neck.rx * 1.25f) {
                    if (front && ax < 0.011f) return PART_METAL; /* silver O-ring choker */
                    return PART_TRIM;
                }
                if (opening < 0.0f) {
                    /* Sleek front-zip crimson-black inner bustier crop top! */
                    if (front && ax < 0.0032f) return PART_METAL;
                    return PART_SHIRT;
                }
                if (opening < 0.022f) {
                    /* Wide patent moto lapels with chrome pyramid studs + asymmetric zipper track! */
                    const float studRow = std::fmod(p.y + 100.0f, 0.034f) - 0.017f;
                    if (sq(opening - 0.011f) + sq(studRow) < sq(0.0058f)) return PART_METAL;
                    if (opening < 0.0040f) return PART_METAL; /* chrome zipper teeth */
                    return PART_ACCENT;
                }
                if (onSleeve) {
                    /* Quilted biker shoulder/elbow ribs & chrome cuff zipper. */
                    if ((along < m_.upperArmLen * 0.34f || std::fabs(along - m_.upperArmLen) < 0.032f) &&
                        std::fmod(along + 100.0f, 0.016f) < 0.005f) return PART_TRIM;
                    if (along > wristReach * 0.940f - 0.078f && std::fabs(p.z - c.wrist.z) < 0.0050f) return PART_METAL;
                    return PART_BASE;
                }
                /* Diagonal chrome chest pocket zipper! */
                if (front && p.x > 0.052f && p.x < 0.112f &&
                    std::fabs((p.y - (m_.y.bustY + 0.018f * H)) - (p.x - 0.082f) * 0.35f) < 0.0038f) return PART_METAL;
                if (std::fabs(p.y - (m_.y.waistY - 0.002f * H)) < 0.015f) {
                    if (front && ax < 0.022f) return PART_METAL;
                    return PART_TRIM;
                }
                return PART_BASE;
            }
            case 14: {  /* Cyborg biomechanical carbon-hex mesh & glowing power conduits */
                if (onSleeve && std::fabs(along - m_.upperArmLen) < 0.024f) return PART_METAL;
                if (!onSleeve && front && std::fabs(ax - 0.042f) < 0.0045f && p.y < m_.y.underbustY) return PART_ACCENT;
                return PART_BASE;
            }
            case 15: {  /* Sleeveless Sweetheart Floral Chantilly Lace Teddy (/avatar/clothes) */
                /* Delicate satin shoulder straps. */
                if (p.y > m_.y.bustY + 0.046f * H) return PART_ACCENT;
                const float sweetDip = front ? 0.028f * H * std::exp(-(p.x * p.x) / (0.042f * 0.042f)) : 0.022f * H;
                const float topEdge = m_.y.bustY + 0.048f * H - sweetDip;
                if (p.y > topEdge - 0.015f) return PART_TRIM; /* scalloped black lace sweetheart border */
                /* Sculpted rounded satin sweetheart bust cups + curved underwire! */
                if (front) {
                    const float cupX = m_.chest.rx * 0.44f;
                    const float cupR = std::sqrt(sq((ax - cupX) / maxf(0.042f, m_.chest.rx * 0.38f)) +
                                                 sq((p.y - (m_.y.bustY + 0.002f * H)) / (0.042f * H)));
                    if (sq(p.x) + sq(p.y - (m_.y.bustY - 0.008f * H)) < sq(0.009f)) return PART_METAL; /* silver bow charm */
                    if (std::fabs(cupR - 1.0f) < 0.11f && p.y < m_.y.bustY + 0.010f * H) return PART_ACCENT; /* satin underwire */
                    if (cupR < 0.94f) return PART_ACCENT; /* rounded crimson-noir satin cup */
                }
                /* Vertical satin princess boning channels down the sheer black lace corset waist! */
                if (std::fabs(ax - m_.waist.rx * 0.46f) < 0.0055f || (front && ax < 0.0050f)) return PART_ACCENT;
                return PART_SHIRT; /* translucent smoky-black floral Chantilly lace torso */
            }
            case 16: {  /* Cross-Halter Leather & Diamond Fishnet Rebel (/avatar/female/113350 & /avatar/new/neon_goth_rebellion) */
                if (!onSleeve && p.y > m_.y.neckBaseY - 0.004f * H) {
                    if (front && ax < 0.011f) return PART_METAL; /* silver O-ring leather choker */
                    return PART_ACCENT;
                }
                if (onSleeve) {
                    if (along > wristReach * 0.945f - 0.022f) return PART_ACCENT; /* leather wrist cuff */
                    return PART_SHIRT;                                            /* full-arm bold diamond fishnet! */
                }
                /* Teardrop keyhole diamond-fishnet window framed by angled leather halter straps + sternum O-ring! */
                if (front) {
                    const float xCenterY = m_.y.bustY + 0.024f * H;
                    const float ringR = std::sqrt(sq(p.x) + sq(p.y - xCenterY));
                    if (ringR > 0.007f && ringR < 0.014f) return PART_METAL;
                    const float keyCy = m_.y.bustY + 0.068f * H;
                    const float keyEll = sq(p.x / 0.052f) + sq((p.y - keyCy) / (0.042f * H));
                    if (keyEll < 1.0f) return PART_SHIRT;
                    if (keyEll < 1.32f) return PART_ACCENT;
                }
                const float b = (m_.sex == AF_SEX_FEMALE) ? saturate(m_.bust) : 0.0f;
                const float hemY = (m_.sex == AF_SEX_FEMALE)
                    ? (m_.y.underbustY - 0.018f * H - 0.024f * H * b * b)
                    : (m_.y.waistY + 0.008f * H);
                if (p.y < hemY + 0.015f) {
                    if (front && std::fmod(ax + 0.018f, 0.036f) < 0.006f && std::fabs(p.y - (hemY + 0.007f)) < 0.004f) return PART_METAL;
                    return PART_ACCENT;
                }
                return PART_BASE;
            }
            case 17: {  /* Harley Jester: split crimson (-X) & obsidian (+X) leather bustier + 4-diamond harlequin motif + silver zip! */
                if (front && ax < 0.0042f) return PART_METAL; /* front zipper */
                if (front) {
                    /* Iconic 4-diamond harlequin cluster on each side of the bustier! */
                    const float cx = 0.056f, cy = m_.y.bustY + 0.004f * H;
                    const float d1 = std::fabs(ax - (cx - 0.014f)) + std::fabs(p.y - (cy + 0.016f));
                    const float d2 = std::fabs(ax - (cx + 0.014f)) + std::fabs(p.y - (cy - 0.016f));
                    if (minf(d1, d2) < 0.013f) return (p.x < 0.0f) ? PART_BASE : PART_ACCENT;
                }
                return (p.x < 0.0f) ? PART_ACCENT : PART_BASE;
            }
            case 18: {  /* Devil Succubus: crimson satin corset + obsidian velvet steel boning + silver front criss-cross lacing & Chantilly lace trim! */
                if (p.y < m_.y.hipY + 0.002f * H) {
                    const float skirtHem = m_.y.crotchY - m_.thighLen * 0.22f;
                    if (p.y < skirtHem + 0.024f) return PART_TRIM; /* scalloped black Chantilly lace skirt hem */
                    return (std::fmod(p.y + 100.0f, 0.034f) < 0.008f) ? PART_TRIM : PART_ACCENT;
                }
                if (front && ax < 0.016f) {
                    const float cross = minf(std::fabs(std::sin((p.y - m_.y.waistY) * 115.0f) * 0.012f - p.x),
                                             std::fabs(-std::sin((p.y - m_.y.waistY) * 115.0f) * 0.012f - p.x));
                    if (std::fabs(ax - 0.013f) < 0.0038f && std::fmod(p.y + 100.0f, 0.026f) < 0.008f) return PART_METAL;
                    if (cross < 0.0032f) return PART_LACE;
                    return PART_TRIM;
                }
                const float angle = std::atan2(p.x, -(p.z - m_.waist.centreZ));
                if (std::fmod(std::fabs(angle) * 5.73f + 100.0f, 1.0f) < 0.11f) return PART_BASE;
                return PART_ACCENT;
            }
            case 19: {  /* Roman Centurion crimson tunica with gold embroidered sleeve hem! */
                if (onSleeve && std::fabs(along - (m_.upperArmLen * 0.42f - 0.012f)) < 0.006f) return PART_METAL;
                return PART_BASE;
            }
            case 21: {  /* Victorian Stitched Gothic Doll: white lace Peter-Pan collar, silver corset lacing & patchwork stitches! */
                if (!onSleeve && p.y > m_.y.neckBaseY - 0.016f * H && ax < m_.neck.rx * 1.85f) return PART_LACE;
                if (onSleeve && std::fabs(along - (m_.upperArmLen * 0.34f - 0.012f)) < 0.008f) return PART_LACE;
                if (p.y < m_.y.waistY) {
                    const float skirtHem = m_.y.kneeY + 0.042f * H;
                    if (p.y < skirtHem + 0.026f) return PART_TRIM; /* black Chantilly lace petticoat ruffle */
                    if (front && ax < 0.088f && p.y > skirtHem + 0.045f) {
                        /* Gothic stitched doll apron panel with cross-stitch border! */
                        if (ax > 0.078f || p.y < skirtHem + 0.055f) return PART_LACE;
                        return PART_ACCENT;
                    }
                    return PART_BASE;
                }
                if (front && ax < 0.014f) {
                    return (std::fmod(p.y + 100.0f, 0.022f) < 0.006f) ? PART_LACE : PART_TRIM;
                }
                return PART_BASE;
            }
            case 22: {  /* Velvet Club Bunny: glossy velvet sweetheart bodice + satin princess seams & gold hip buttons! */
                if (std::fabs(ax - m_.waist.rx * 0.48f) < 0.0045f) return PART_ACCENT;
                return PART_BASE;
            }
            case 23: {  /* Gloss Latex Nurse: crimson lapel/hem piping + chrome zip + red/white medical cross emblem! */
                if (opening < 0.0070f) return PART_ACCENT; /* crimson lapel piping */
                if (onSleeve && std::fabs(along - (m_.upperArmLen * 0.28f - 0.010f)) < 0.0065f) return PART_ACCENT;
                if (p.y < m_.y.waistY + 0.004f * H) {
                    const float skirtHem = m_.y.crotchY - m_.thighLen * 0.20f;
                    if (p.y < skirtHem + 0.014f) return PART_ACCENT; /* crimson skirt hem stripe */
                    /* Medical cross badge on right hip of pleated nurse miniskirt! */
                    const float bx = p.x - 0.072f, by = p.y - (skirtHem + 0.052f);
                    if (front && sq(bx) + sq(by) < sq(0.022f)) {
                        if ((std::fabs(bx) < 0.0055f && std::fabs(by) < 0.015f) ||
                            (std::fabs(by) < 0.0055f && std::fabs(bx) < 0.015f)) return PART_SHIRT;
                        return PART_ACCENT;
                    }
                    return PART_BASE;
                }
                if (front && ax < 0.0040f) return PART_METAL;
                /* Medical cross emblem over left chest! */
                if (front) {
                    const float cx = p.x + 0.058f, cy = p.y - (m_.y.bustY + 0.018f * H);
                    if ((std::fabs(cx) < 0.0050f && std::fabs(cy) < 0.014f) ||
                        (std::fabs(cy) < 0.0050f && std::fabs(cx) < 0.014f)) return PART_ACCENT;
                }
                return PART_BASE;
            }
            case 25: {  /* Sheer Silk Pareo Goddess Gown: gleaming gold halter neck & hip chains! */
                if (p.y > m_.y.bustY + 0.044f * H) return PART_METAL; /* gold halter chains */
                if (std::fabs(p.y - (m_.y.waistY - 0.006f * H)) < 0.012f) return PART_METAL; /* gold goddess waist belt */
                return PART_BASE;
            }
            case 26: {  /* Body Harness Bandeau: silver studs along edges */
                if (front && ax < 0.012f) return PART_METAL;
                return PART_BASE;
            }
            default: return PART_BASE;
        }
    }
    if (region == REGION_CLOTH_LOWER) {
        const float ax = std::fabs(p.x);
        const bool front = (p.z < m_.hip.centreZ);
        if (o == 7) {
            if (std::fabs(p.y - m_.y.kneeY) < 0.036f) return PART_TRIM;
            if (p.y > m_.y.kneeY + 0.150f && p.y < m_.y.kneeY + 0.184f) return PART_ACCENT;
            return PART_BASE;
        }
        if (o == 1 || o == 4) {
            /* Selvedge jeans: leather belt + brushed silver buckle, curved front scoop pockets, brass rivets & fly! */
            if (p.y > m_.y.waistY - 0.004f && p.y < m_.y.waistY + 0.024f) {
                if (front && ax < 0.022f) return PART_METAL; /* silver belt buckle */
                if (std::fabs(ax - 0.068f) < 0.006f) return PART_BASE; /* denim belt loops */
                return PART_ACCENT; /* espresso/black leather belt */
            }
            if (front && p.y > m_.y.crotchY + 0.02f && ax < 0.0042f) return PART_TRIM; /* fly topstitch */
            if (front && p.y > m_.y.hipY - 0.010f && p.y < m_.y.waistY - 0.006f && ax > 0.052f) {
                /* Curved front scoop pocket stitch + copper corner rivet! */
                const float pocketArc = (m_.y.waistY - 0.010f) - 0.042f * std::sqrt(saturate(1.0f - sq((ax - 0.052f) / maxf(0.04f, m_.hip.rx * 0.52f))));
                if (sq(ax - 0.056f) + sq(p.y - (m_.y.waistY - 0.014f)) < sq(0.0052f)) return PART_METAL;
                if (std::fabs(p.y - pocketArc) < 0.0038f) return PART_TRIM;
            }
            if (ax > m_.hip.rx * 0.90f && std::fabs(p.z - m_.hip.centreZ) < 0.008f) return PART_TRIM; /* copper outseam */
            return PART_BASE;
        }
        if (o == 3 || o == 9) {
            /* Bespoke suit / coat trousers: leather dress belt + silver rectangular buckle! */
            if (p.y > m_.y.waistY - 0.002f && p.y < m_.y.waistY + 0.022f) {
                if (front && ax < 0.020f) return PART_METAL;
                return PART_ACCENT;
            }
        }
        if (o == 8) {
            /* Athletic compression shorts: high-waist band & lateral twin racing piping. */
            if (p.y > m_.y.waistY - 0.010f || ax > m_.hip.rx * 0.86f) return PART_ACCENT;
        }
        if (o == 10) {
            /* Swimwear lower: silver side-hip tie rings on Female bikini; contrast waistband + drawstring on Male trunks! */
            if (m_.sex != AF_SEX_MALE) {
                if (ax > m_.hip.rx * 0.84f && p.y > m_.y.hipY + 0.016f * H) {
                    if (std::fabs(p.z - m_.hip.centreZ) < 0.016f) return PART_METAL; /* silver hip ring */
                    return PART_ACCENT;
                }
            } else {
                if (p.y > m_.y.hipY + 0.018f * H) return PART_ACCENT;
                if (front && std::fabs(ax - 0.012f) < 0.0032f && p.y > m_.y.hipY - 0.025f * H) return PART_LACE; /* drawstring */
                if (ax > m_.hip.rx * 0.88f) return PART_ACCENT;
            }
        }
        if ((o == 11 || o == 15) && m_.sex != AF_SEX_MALE) {
            /* Thigh-high stockings: 4cm wide scalloped floral Chantilly lace stay-up welt + sheer nylon leg! */
            const float stockingTop = m_.y.kneeY + m_.thighLen * ((o == 15) ? 0.36f : 0.34f);
            if (o == 15 && p.y > stockingTop + 0.02f) {
                /* Lace bodysuit French hip brief: satin centre gusset + scalloped Chantilly lace hips. */
                if (front && ax < m_.hip.rx * 0.42f) return PART_ACCENT;
                return PART_SHIRT;
            }
            if (p.y < stockingTop + 0.012f && p.y > stockingTop - 0.038f) return PART_TRIM;
            if (p.y <= stockingTop - 0.038f) return PART_SHIRT;
        }
        if (o == 12) {
            /* Biker goth leather pants: studded belt, draped dual silver hip chains, diamond-fishnet thigh windows & moto knees! */
            if (std::fabs(p.y - m_.y.waistY) < 0.019f) {
                if (front && ax < 0.024f) return PART_METAL;
                if (std::fmod(ax + 0.015f, 0.030f) < 0.007f && std::fabs(p.y - m_.y.waistY) < 0.006f) return PART_METAL;
                return PART_ACCENT;
            }
            /* Draped twin silver biker chains across the right/left hip! */
            if (ax > 0.035f && p.y > m_.y.crotchY - 0.04f && p.y < m_.y.waistY - 0.015f) {
                const float sag1 = (m_.y.waistY - 0.020f) - 0.052f * std::sin(saturate((ax - 0.035f) / maxf(0.05f, m_.hip.rx * 0.82f)) * 3.14159f);
                const float sag2 = sag1 - 0.024f;
                if (std::fabs(p.y - sag1) < 0.0042f || std::fabs(p.y - sag2) < 0.0038f) return PART_METAL;
            }
            /* Diamond-fishnet upper-thigh cutout window framed by buckled leather garter straps! */
            const float winLo = m_.y.kneeY + m_.thighLen * 0.28f;
            const float winHi = m_.y.crotchY - m_.thighLen * 0.20f;
            if (p.y > winLo && p.y < winHi && p.z < m_.hip.centreZ + 0.02f) {
                if (std::fabs(p.y - winLo) < 0.010f || std::fabs(p.y - winHi) < 0.010f) {
                    if (front && std::fabs(ax - m_.legSeparation) < 0.012f) return PART_METAL;
                    return PART_ACCENT;
                }
                return PART_SHIRT; /* diamond fishnet over skin! */
            }
            if (p.z < 0.0f && std::fabs(p.y - (m_.y.kneeY + 0.055f)) < 0.045f) {
                return (std::fmod(p.y + 100.0f, 0.014f) < 0.005f) ? PART_TRIM : PART_ACCENT;
            }
        }
        if (o == 14) {
            if (std::fabs(p.y - m_.y.kneeY) < 0.026f) return PART_METAL;
            if (p.z < 0.0f && std::fabs(ax - m_.legSeparation) < 0.0045f && p.y > m_.y.kneeY) return PART_ACCENT;
        }
        if (o == 16) {
            /* Fishnet Goth: studded patent leather micro-shorts + sleek chrome front zip + buckled garter straps + diamond fishnets! */
            const float shortHem = m_.y.crotchY - m_.thighLen * 0.17f;
            if (p.y > shortHem) {
                if (std::fabs(p.y - m_.y.waistY) < 0.016f) {
                    if (front && ax < 0.020f) return PART_METAL;
                    if (std::fmod(ax + 0.015f, 0.030f) < 0.0055f && std::fabs(p.y - m_.y.waistY) < 0.0055f) return PART_METAL;
                    return PART_ACCENT;
                }
                if (front && ax < 0.0032f && p.y > m_.y.crotchY + 0.02f) return PART_METAL; /* sleek chrome zipper rail */
                return PART_BASE;
            }
            /* Buckled leather garter ring mid-thigh over diamond fishnet tights! */
            const float garterY = m_.y.kneeY + m_.thighLen * 0.42f;
            if (std::fabs(p.y - garterY) < 0.010f) {
                if (front && std::fabs(ax - m_.legSeparation) < 0.010f) return PART_METAL;
                return PART_ACCENT;
            }
            return PART_SHIRT; /* full-leg diamond fishnet tights! */
        }
        if (o == 17) {
            /* Harley Jester: split obsidian (-X) & crimson (+X) harlequin booty shorts (inverted from top!) + diamond fishnet legs! */
            const float shortHem = m_.y.crotchY - m_.thighLen * 0.16f;
            if (p.y > shortHem || m_.sex == AF_SEX_MALE) {
                if (front && p.y > shortHem + 0.015f) {
                    const float d1 = std::fabs(ax - 0.068f) + std::fabs(p.y - (m_.y.hipY - 0.010f * H));
                    if (d1 < 0.016f) return (p.x < 0.0f) ? PART_ACCENT : PART_BASE;
                }
                return (p.x < 0.0f) ? PART_BASE : PART_ACCENT; /* inverted split from bustier! */
            }
            const float stockingTop = m_.y.kneeY + m_.thighLen * 0.35f;
            if (p.y > stockingTop - 0.022f) return (p.x < 0.0f) ? PART_ACCENT : PART_BASE;
            return PART_SHIRT; /* diamond fishnet stockings! */
        }
        if (o == 18 || o == 21 || o == 23) {
            /* Devil Succubus (18), Gothic Doll (21), Latex Nurse (23) thigh-high stockings! */
            if (m_.sex == AF_SEX_MALE) return PART_BASE;
            const float stockingTop = m_.y.kneeY + m_.thighLen * ((o == 21) ? 0.30f : 0.35f);
            if (p.y > stockingTop + 0.02f) return PART_BASE; /* under-skirt shorts */
            if (p.y > stockingTop - 0.032f) {
                /* Nurse gets a crimson top welt with medical cross; Succubus/Doll get scalloped black Chantilly lace welt! */
                return (o == 23) ? PART_ACCENT : PART_TRIM;
            }
            return PART_SHIRT;
        }
        if (o == 22) {
            /* Velvet Club Bunny: glossy sweetheart high-cut hip bodysuit + sheer 15-denier dark nylon pantyhose! */
            const float t = saturate(ax / maxf(1e-3f, m_.hip.rx * 0.96f));
            const float legY = lerpf(m_.y.crotchY - 0.012f * H, m_.y.hipY + 0.032f * H, std::pow(t, 1.15f));
            if (p.y > legY) {
                if (ax > m_.hip.rx * 0.72f && sq(ax - m_.hip.rx * 0.80f) + sq(p.y - (m_.y.hipY + 0.018f * H)) < sq(0.010f)) {
                    return PART_METAL; /* signature gold/silver side-hip bunny cuffbuttons! */
                }
                return PART_BASE;
            }
            return PART_SHIRT; /* sheer smoky nylon legs! */
        }
        if (o == 25 || o == 26) {
            if (ax > m_.hip.rx * 0.82f && p.y > m_.y.hipY + 0.014f * H) return PART_METAL;
            return PART_BASE;
        }
        return PART_BASE;
    }
    return PART_BASE;
}

/* =======================================================================================
 * Bounds
 * ======================================================================================= */
/*
 * Bounds philosophy: a domain is extracted on a dense grid, so its bounding box MUST fully
 * contain the surface. If it does not, the mesh is clipped by the grid wall and the extractor
 * legitimately reports boundary loops there - which the stitcher then cannot match against
 * the intended cut plane, leaving holes. The margins below are therefore derived from the
 * largest soft-tissue bulge and the widest rounding radius in each domain, not guessed.
 */
void BodyField::boundsBody(Vec3* mn, Vec3* mx) const {
    const float H = m_.height;
    const float armReach = m_.biacromialHalf + m_.deltoidR * 1.6f + m_.upperArmR * 1.5f;
    const float footExtent = m_.footLength + m_.footWidth;
    const float margin = 0.030f + 0.02f * H;
    mn->x = -armReach - margin;
    mx->x = armReach + margin;
    mn->y = -0.010f;
    mx->y = neckCutY();
    mn->z = -maxf(footExtent, m_.bustSeg.rz * 1.9f + m_.gluteBulge) - margin;
    mx->z = maxf(m_.footLength * 0.8f, m_.hip.rz * 1.8f + m_.gluteBulge) + margin;
}

void BodyField::boundsHead(Vec3* mn, Vec3* mx) const {
    /* Ears add ~0.6 head radii laterally, the nose ~1.35 forward, the occiput ~1.2 back. */
    const float pad = 0.030f;
    mn->x = -m_.head.rx * 1.75f - pad;
    mx->x = m_.head.rx * 1.75f + pad;
    mn->y = neckCutY() - 0.005f;
    mx->y = m_.y.crownY + 0.006f;
    mn->z = -m_.head.rz * 1.55f - pad;
    mx->z = m_.head.rz * 1.35f + pad;
}

void BodyField::boundsHand(int side, Vec3* mn, Vec3* mx) const {
    const Chain& c = chain(side);
    const float pad = 0.020f;
    const float widest = m_.fingerRadius[0] * 1.35f + m_.palmThickness * 0.5f;
    Vec3 lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
    auto include = [&](const Vec3& v, float r) {
        lo = lo.minv(v - Vec3(r));
        hi = hi.maxv(v + Vec3(r));
    };
    include(c.wrist, m_.wristR * 1.2f);
    include(c.palmCentre, m_.palmWidth * 0.75f);
    for (int i = 0; i < 5; ++i) {
        include(c.fingerTip[i], m_.fingerRadius[i] * 1.6f);
        include(c.fingerKnuckle[i], m_.fingerRadius[i] * 1.6f);
        include(c.fingerJoints[i][0], widest);
        include(c.fingerJoints[i][1], widest);
    }
    *mn = lo - Vec3(pad);
    *mx = hi + Vec3(pad);
    /* The domain must straddle its cut plane so the extracted mesh has a ring exactly there. */
    mx->y = maxf(mx->y, wristCutY(side) + 0.006f);
    mn->y = minf(mn->y, wristCutY(side) - 0.05f);
}

void BodyField::boundsFoot(int side, Vec3* mn, Vec3* mx) const {
    const Chain& c = chain(side);
    const float pad = 0.020f;
    mn->x = c.ankle.x - (m_.footWidth * 1.10f + m_.ankleRx * 1.5f) - pad;
    mx->x = c.ankle.x + (m_.footWidth * 1.10f + m_.ankleRx * 1.5f) + pad;
    /* The sole sits a fixed gap above the ground plane; nothing may poke below it. */
    mn->y = m_.y.soleY - 0.008f;
    mx->y = ankleCutY(side) + 0.006f;
    mn->z = c.heel.z - m_.footLength * 0.30f - pad;
    mx->z = c.ankle.z + m_.footLength * 0.30f + pad;
}

} // namespace af

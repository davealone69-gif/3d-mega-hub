/*
 * anthropometry_audit_test.cpp -- clinical millimeter anthropometry, digit separation,
 * bilateral lattice symmetry, and 2-manifold topology regression gate.
 *
 * Prevents regression to:
 *   - shrunken skull circumference / flat rectangular female chin
 *   - interdigital finger webbing or spherical knuckle beads
 *   - non-orthogonal wrist-to-hand basis shear
 *   - excessive female shoulder-drop or male-scaled female hands/feet
 *   - asymmetric X-lattice nail/eyelid sampling drift
 */
#include "afcore.h"
#include "af_anatomy.h"
#include "af_body.h"
#include "af_field.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

int gFailures = 0;

void check(bool cond, const char* msg, double got = 0.0, double lo = 0.0, double hi = 0.0) {
    if (cond) {
        std::printf("PASS  %s\n", msg);
    } else {
        std::fprintf(stderr, "FAIL  %s (got=%.4f, expected [%.4f, %.4f])\n", msg, got, lo, hi);
        ++gFailures;
    }
}

void checkRange(double val, double lo, double hi, const char* msg) {
    check(val >= lo && val <= hi, msg, val, lo, hi);
}

double maxAirGapMm(const af::BodyField& field, const af::Vec3& a, const af::Vec3& b) {
    double best = -1e9;
    for (int k = 0; k <= 64; ++k) {
        const float t = static_cast<float>(k) / 64.0f;
        const af::Vec3 p = a * (1.0f - t) + b * t;
        const double d = static_cast<double>(af::bodyUnionField(field, p)) * 1000.0;
        if (d > best) best = d;
    }
    return best;
}

void auditSexSpec(uint8_t sex, float heightM, uint8_t build, const char* label) {
    af_spec spec{};
    af_spec_init(&spec);
    spec.sex = sex;
    spec.height_m = heightM;
    spec.build = build;
    spec.outfit = AF_OUTFIT_NONE;
    spec.footwear = AF_FOOTWEAR_NONE;
    spec.hair_style = AF_HAIR_NONE;

    const af::BodyMetrics m = af::Anatomy::solve(spec);
    const af::BodyField field(m);
    const bool female = (sex == AF_SEX_FEMALE);

    std::printf("\n=== Anthropometry Audit: %s (H=%.2fm) ===\n", label, heightM);

    /* 1. Cranial & facial clinical dimensions (ANSUR II / Farkas norms). */
    const double headW = 2.0 * m.head.rx * 1000.0;
    const double headD = 2.0 * m.head.rz * 1000.0;
    const double faceW = m.faceWidth * 1000.0;
    const double ipd   = m.eyeSeparation * 1000.0;
    if (female) {
        checkRange(headW, 150.0, 164.0, "female cranial breadth (mm)");
        checkRange(headD, 188.0, 204.0, "female cranial depth (mm)");
        checkRange(faceW, 128.0, 142.0, "female bizygomatic face width (mm)");
        checkRange(ipd,   58.5,  65.5,  "female interpupillary distance (mm)");
        checkRange(m.y.shoulderY / heightM, 0.808, 0.820, "female shoulder height ratio (shoulderY/H)");
        checkRange(m.handLength / heightM,  0.103, 0.108, "female handLength/stature ratio");
        checkRange(m.footLength / heightM,  0.142, 0.148, "female footLength/stature ratio");
        checkRange(m.palmWidth * 1000.0,    71.0,  80.0,  "female metacarpal palm breadth (mm)");
        checkRange(m.palmThickness * 1000.0, 20.5, 26.5,  "female metacarpal palm thickness (mm)");
    } else {
        checkRange(headW, 156.0, 172.0, "male cranial breadth (mm)");
        checkRange(headD, 196.0, 214.0, "male cranial depth (mm)");
        checkRange(faceW, 136.0, 152.0, "male bizygomatic face width (mm)");
        checkRange(ipd,   61.5,  69.0,  "male interpupillary distance (mm)");
        checkRange(m.y.shoulderY / heightM, 0.812, 0.824, "male shoulder height ratio (shoulderY/H)");
        checkRange(m.handLength / heightM,  0.106, 0.111, "male handLength/stature ratio");
        checkRange(m.footLength / heightM,  0.149, 0.155, "male footLength/stature ratio");
        checkRange(m.palmWidth * 1000.0,    82.0,  93.0,  "male metacarpal palm breadth (mm)");
        checkRange(m.palmThickness * 1000.0, 24.5, 31.5,  "male metacarpal palm thickness (mm)");
    }

    /* 2. Anatomical digit cascade: Middle > Ring > Index > Little, with Little ~0.68x Middle. */
    check(m.fingerLength[2] > m.fingerLength[3] &&
          m.fingerLength[3] > m.fingerLength[1] &&
          m.fingerLength[1] > m.fingerLength[4],
          "finger length cascade Middle > Ring > Index > Little");
    const double pinkyRatio = m.fingerLength[4] / m.fingerLength[2];
    checkRange(pinkyRatio, 0.64, 0.72, "little-to-middle finger length ratio");

    /* 3. Interdigital finger separation, fingertip containment, and wrist continuity in SDF. */
    for (int side : {-1, 1}) {
        const af::Chain& c = field.chain(side);
        for (int i = 0; i < 5; ++i) {
            const float tipD = field.hand(c.fingerTip[i], side);
            check(tipD < 0.0f, "fingerTip landmark strictly inside hand SDF", tipD, -0.02, 0.0);
        }
        for (int i = 1; i < 4; ++i) {
            for (int ph = 0; ph < 3; ++ph) {
                const af::Vec3 a0 = (ph == 0) ? c.fingerKnuckle[i]     : c.fingerJoints[i][ph - 1];
                const af::Vec3 a1 = c.fingerJoints[i][ph];
                const af::Vec3 b0 = (ph == 0) ? c.fingerKnuckle[i + 1] : c.fingerJoints[i + 1][ph - 1];
                const af::Vec3 b1 = c.fingerJoints[i + 1][ph];
                const double halfGapMm = maxAirGapMm(field, (a0 + a1) * 0.5f, (b0 + b1) * 0.5f);
                check(halfGapMm >= 2.2, "positive interdigital SDF half-gap (mm)", halfGapMm, 2.2, 20.0);
            }
        }
        const double wristCoreMm = field.skinUnion(c.wrist) * 1000.0;
        check(wristCoreMm < -10.0, "coaxial forearm-wrist-hand core continuity (mm)", wristCoreMm, -40.0, -10.0);
    }
}

} // namespace

int main() {
    auditSexSpec(AF_SEX_FEMALE, 1.70f, AF_BUILD_ATHLETIC, "Female 1.70m Athletic");
    auditSexSpec(AF_SEX_FEMALE, 1.70f, AF_BUILD_CURVY,    "Female 1.70m Curvy");
    auditSexSpec(AF_SEX_MALE,   1.80f, AF_BUILD_ATHLETIC, "Male 1.80m Athletic");

    /* Full-mesh symmetry & watertightness audit on 8mm lattice for fast CI (<4s). */
    {
        af_spec spec{};
        af_spec_init(&spec);
        spec.sex = AF_SEX_FEMALE;
        spec.height_m = 1.70f;
        spec.build = AF_BUILD_CURVY;
        spec.outfit = AF_OUTFIT_SWIMWEAR;
        spec.hair_style = AF_HAIR_LONG;

        const af::BodyMetrics m = af::Anatomy::solve(spec);
        af::BodyField field(m);
        af::ApparelOptions app{};
        app.outfit = spec.outfit;
        app.hair = spec.hair_style;
        field.setApparel(app);

        af::BodyBuildOptions opts{};
        opts.bodyCell = 0.008f;
        opts.detailRounds = 1;
        opts.smoothPasses = 1;
        opts.threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));

        af::Mesh mesh;
        af::BodyBuildReport rep{};
        const bool ok = af::buildBodyMesh(field, opts, &mesh, &rep);
        check(ok, "buildBodyMesh succeeds on female curvy swimwear");
        check(rep.openEdgesAfterRepair == 0, "watertight mesh has 0 open edges",
              static_cast<double>(rep.openEdgesAfterRepair), 0.0, 0.0);
        check(rep.nonManifoldEdges == 0, "watertight mesh has 0 non-manifold edges",
              static_cast<double>(rep.nonManifoldEdges), 0.0, 0.0);

        af::Vec3 mn, mx;
        mesh.computeBounds(&mn, &mx);
        const double symErrMm = std::fabs(mn.x + mx.x) * 1000.0;
        checkRange(symErrMm, 0.0, 1.5, "bilateral X-bounds symmetry error (mm)");

        size_t nailL = 0, nailR = 0;
        for (size_t i = 0; i < mesh.positions.size(); ++i) {
            if (mesh.regions[i] == af::REGION_NAIL) {
                if (mesh.positions[i].x >= 0.0f) ++nailL;
                else ++nailR;
            }
        }
        const double nailAsym = (nailL + nailR > 0)
            ? std::fabs(static_cast<double>(nailL) - nailR) /
              static_cast<double>(std::max(nailL, nailR))
            : 1.0;
        checkRange(nailAsym, 0.0, 0.25, "left/right REGION_NAIL symmetric lattice balance");
    }

    /* Adult unclothed base anatomy (AF_OUTFIT_NONE, adultNudeAnatomy=true): watertight & symmetric. */
    for (uint8_t sex : {static_cast<uint8_t>(AF_SEX_FEMALE), static_cast<uint8_t>(AF_SEX_MALE)}) {
        af_spec spec{};
        af_spec_init(&spec);
        spec.sex = sex;
        spec.age_years = 28.0f;
        spec.height_m = (sex == AF_SEX_FEMALE) ? 1.70f : 1.80f;
        spec.build = (sex == AF_SEX_FEMALE) ? AF_BUILD_CURVY : AF_BUILD_ATHLETIC;
        spec.outfit = AF_OUTFIT_NONE;
        spec.footwear = AF_FOOTWEAR_NONE;
        spec.hair_style = AF_HAIR_NONE;

        const af::BodyMetrics m = af::Anatomy::solve(spec);
        af::BodyField field(m);
        af::ApparelOptions app{};
        app.outfit = spec.outfit;
        app.footwear = spec.footwear;
        app.hair = spec.hair_style;
        app.adultNudeAnatomy = true;
        field.setApparel(app);

        af::BodyBuildOptions opts{};
        opts.bodyCell = 0.008f;
        opts.detailRounds = 1;
        opts.smoothPasses = 1;
        opts.threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));

        af::Mesh mesh;
        af::BodyBuildReport rep{};
        const bool ok = af::buildBodyMesh(field, opts, &mesh, &rep);
        check(ok, "buildBodyMesh succeeds on adult AF_OUTFIT_NONE");
        check(rep.openEdgesAfterRepair == 0, "adult AF_OUTFIT_NONE mesh has 0 open edges",
              static_cast<double>(rep.openEdgesAfterRepair), 0.0, 0.0);
        check(rep.nonManifoldEdges == 0, "adult AF_OUTFIT_NONE mesh has 0 non-manifold edges",
              static_cast<double>(rep.nonManifoldEdges), 0.0, 0.0);
        af::Vec3 mn, mx;
        mesh.computeBounds(&mn, &mx);
        checkRange(std::fabs(mn.x + mx.x) * 1000.0, 0.0, 1.5,
                   "adult AF_OUTFIT_NONE bilateral X-symmetry error (mm)");
    }

    /* Sculpted little upper-canine fangs, open-mouth teeth+tongue, and stacked Horns + Succubus Ears. */
    {
        std::printf("\n=== Oral Fangs, Tongue & Stacked Horns + Succubus Ears Audit ===\n");
        af_spec spec{};
        af_spec_init(&spec);
        spec.sex = AF_SEX_FEMALE;
        spec.age_years = 26.0f;
        spec.height_m = 1.70f;
        spec.build = AF_BUILD_CURVY;
        spec.outfit = AF_OUTFIT_NONE;
        spec.footwear = AF_FOOTWEAR_NONE;
        spec.hair_style = AF_HAIR_NONE;

        const af::BodyMetrics m = af::Anatomy::solve(spec);
        af::BodyField noFangField(m);
        af::ApparelOptions noFangApp{};
        noFangApp.mouthMode = 2;
        noFangApp.openMouth = true;
        noFangApp.fangs = false;
        noFangField.setApparel(noFangApp);

        af::BodyField succubusField(m);
        af::ApparelOptions sucApp{};
        sucApp.headgear = 1;    /* Devil Horns */
        sucApp.earStyle = 2;    /* Long Swept Succubus Pointed Ears (stacked with Horns!) */
        sucApp.mouthMode = 3;   /* Open + Fangs & Tongue */
        sucApp.tailWings = 4;   /* Scalloped Demon Bat Wings + Curved Devil Spade Tail stacked! */
        sucApp.openMouth = true;
        sucApp.fangs = true;
        succubusField.setApparel(sucApp);

        const af::Vec3 archC = succubusField.archCentrePublic();
        const float archRx = m.mouthWidth * 0.46f;
        const float archRz = m.head.rz * 0.30f;
        const float crownH = (m.y.eyeY - m.y.chinY) * 0.052f;
        const float fangX = archRx * 0.56f;
        const float fangZ = archC.z - archRz * 0.83f - 0.0005f;
        const float fangProbeY = archC.y - crownH * 0.25f;

        for (int side : {-1, 1}) {
            const af::Vec3 fangPt(archC.x + static_cast<float>(side) * fangX, fangProbeY, fangZ);
            const float dFang = succubusField.teethPublic(fangPt);
            const float dNoFang = noFangField.teethPublic(fangPt);
            check(dFang < 0.0f, side > 0 ? "left upper canine fang is solid (teethSDF < 0)"
                                         : "right upper canine fang is solid (teethSDF < 0)",
                  dFang * 1000.0, -5.0, 0.0);
            check(dNoFang > 0.0f, side > 0 ? "left fang absent when fangs=false"
                                           : "right fang absent when fangs=false",
                  dNoFang * 1000.0, 0.0, 10.0);
            check(succubusField.classifyRegion(fangPt) == af::REGION_TEETH,
                  side > 0 ? "left fang classifies as REGION_TEETH"
                           : "right fang classifies as REGION_TEETH");
            const af::Vec3 lowerFangPt(archC.x + static_cast<float>(side) * (archRx * 0.49f),
                                       archC.y - crownH * 0.20f, archC.z - archRz * 0.80f);
            const float dLower = succubusField.teethPublic(lowerFangPt);
            check(dLower < 0.0f, side > 0 ? "left lower canine fang is solid (teethSDF < 0)"
                                          : "right lower canine fang is solid (teethSDF < 0)",
                  dLower * 1000.0, -5.0, 0.0);
        }

        /* Verify Long Succubus pointed ear blade is solid simultaneously with Devil Horns headgear. */
        const af::Vec3 earProbe(m.head.rx * 1.48f, m.y.eyeY + m.earLength * 0.30f, m.head.centreZ + m.head.rz * 0.28f);
        check(succubusField.elfEarPublic(earProbe) < 0.020f,
              "long succubus ear blade exists near outer pinna while headgear==1 (Devil Horns)",
              succubusField.elfEarPublic(earProbe) * 1000.0, -20.0, 20.0);

        /* Verify Demon Bat Wings AND Devil Spade Tail BOTH exist simultaneously when tailWings==4. */
        const float H = m.height;
        const af::Vec3 wingApex(m.biacromialHalf + 0.125f, m.y.shoulderY + 0.135f,
                                m.chest.centreZ + m.chest.rz * 0.90f + 0.095f);
        const af::Vec3 tailBend(0.135f, m.y.hipY - 0.010f * H, m.hip.centreZ + m.hip.rz * 0.92f + 0.145f);
        check(succubusField.gearPublic(wingApex) < 0.0f,
              "tailWings==4 builds solid Demon Bat Wing apex",
              succubusField.gearPublic(wingApex) * 1000.0, -30.0, 0.0);
        check(succubusField.gearPublic(tailBend) < 0.0f,
              "tailWings==4 builds solid curved Devil Spade Tail simultaneously with Wings",
              succubusField.gearPublic(tailBend) * 1000.0, -30.0, 0.0);

        af::BodyBuildOptions opts{};
        opts.bodyCell = 0.008f;
        opts.detailRounds = 1;
        opts.smoothPasses = 1;
        opts.threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));

        af::Mesh mesh;
        af::BodyBuildReport rep{};
        const bool ok = af::buildBodyMesh(succubusField, opts, &mesh, &rep);
        check(ok, "buildBodyMesh succeeds for Succubus (Horns + Long Ears + Open Fangs & Tongue)");
        check(rep.openEdgesAfterRepair == 0, "Succubus open-fangs mesh has 0 open edges",
              static_cast<double>(rep.openEdgesAfterRepair), 0.0, 0.0);
        check(rep.nonManifoldEdges == 0, "Succubus open-fangs mesh has 0 non-manifold edges",
              static_cast<double>(rep.nonManifoldEdges), 0.0, 0.0);

        size_t teethVerts = 0, tongueVerts = 0, gearVerts = 0;
        for (size_t i = 0; i < mesh.regions.size(); ++i) {
            if (mesh.regions[i] == af::REGION_TEETH) ++teethVerts;
            else if (mesh.regions[i] == af::REGION_TONGUE) ++tongueVerts;
            else if (mesh.regions[i] == af::REGION_GEAR) ++gearVerts;
        }
        check(teethVerts > 0, "Succubus extracted mesh contains REGION_TEETH vertices (dental arch + fangs)",
              static_cast<double>(teethVerts), 1.0, 100000.0);
        check(tongueVerts > 0, "Succubus extracted mesh contains REGION_TONGUE vertices (open mouth tongue)",
              static_cast<double>(tongueVerts), 1.0, 100000.0);
        check(gearVerts > 0, "Succubus extracted mesh contains REGION_GEAR vertices (Devil Horns stacked with Ears)",
              static_cast<double>(gearVerts), 1.0, 100000.0);

        /* Dark Valkyrie (AF_OUTFIT_DARK_VALKYRIE = 27): gothic armoured corset + spiked pauldrons + plate greaves. */
        af_spec valkSpec{};
        af_spec_init(&valkSpec);
        valkSpec.sex = AF_SEX_FEMALE;
        valkSpec.age_years = 26.0f;
        valkSpec.height_m = 1.73f;
        valkSpec.build = AF_BUILD_CURVY;
        valkSpec.outfit = AF_OUTFIT_DARK_VALKYRIE;
        valkSpec.footwear = AF_FOOTWEAR_HEEL;
        valkSpec.hair_style = AF_HAIR_NONE;

        const af::BodyMetrics vm = af::Anatomy::solve(valkSpec);
        af::BodyField valkField(vm);
        af::ApparelOptions valkApp{};
        valkApp.outfit = valkSpec.outfit;
        valkApp.footwear = valkSpec.footwear;
        valkApp.headgear = 1;
        valkApp.earStyle = 2;
        valkApp.mouthMode = 1;
        valkApp.openMouth = true;
        valkApp.fangs = true;
        valkField.setApparel(valkApp);

        af::Mesh valkMesh;
        af::BodyBuildReport valkRep{};
        const bool valkOk = af::buildBodyMesh(valkField, opts, &valkMesh, &valkRep);
        check(valkOk, "buildBodyMesh succeeds for AF_OUTFIT_DARK_VALKYRIE (armoured corset + greaves)");
        check(valkRep.openEdgesAfterRepair == 0, "Dark Valkyrie mesh has 0 open edges",
              static_cast<double>(valkRep.openEdgesAfterRepair), 0.0, 0.0);
        check(valkRep.nonManifoldEdges == 0, "Dark Valkyrie mesh has 0 non-manifold edges",
              static_cast<double>(valkRep.nonManifoldEdges), 0.0, 0.0);
        size_t valkGear = 0, valkCloth = 0;
        for (size_t i = 0; i < valkMesh.regions.size(); ++i) {
            if (valkMesh.regions[i] == af::REGION_GEAR) ++valkGear;
            else if (valkMesh.regions[i] == af::REGION_CLOTH_UPPER ||
                     valkMesh.regions[i] == af::REGION_CLOTH_LOWER) ++valkCloth;
        }
        check(valkGear > 100, "Dark Valkyrie extracted mesh has armoured plate REGION_GEAR vertices",
              static_cast<double>(valkGear), 100.0, 200000.0);
        check(valkCloth > 100, "Dark Valkyrie extracted mesh has corset REGION_CLOTH vertices",
              static_cast<double>(valkCloth), 100.0, 200000.0);

        /* Swept Royal Ram Horns (headgear = 9) + Feathered Angel/Valkyrie Wings (tailWings = 5). */
        af::BodyField seraphField(vm);
        af::ApparelOptions seraphApp{};
        seraphApp.outfit = AF_OUTFIT_DARK_VALKYRIE;
        seraphApp.footwear = AF_FOOTWEAR_HEEL;
        seraphApp.headgear = 9;
        seraphApp.tailWings = 5;
        seraphApp.earStyle = 2;
        seraphField.setApparel(seraphApp);

        /* Verify both Ram Horns and Feathered Wings SDFs carve real negative interior volume. */
        const float ramD = seraphField.gearPublic(af::Vec3(
            vm.head.rx * 1.48f + 0.030f, vm.y.eyeY + 0.015f, vm.head.centreZ + vm.head.rz * 0.44f));
        check(ramD < 0.0f, "Royal Ram Horns (headgear=9) carve solid interior volume behind temple",
              static_cast<double>(ramD), -0.06, -0.001);
        const float featherD = seraphField.gearPublic(af::Vec3(
            vm.biacromialHalf + 0.115f, vm.y.shoulderY + 0.145f,
            vm.chest.centreZ + vm.chest.rz * 0.90f + 0.085f));
        check(featherD < 0.0f, "Feathered Wings (tailWings=5) carve solid upper covert arch volume",
              static_cast<double>(featherD), -0.06, -0.001);

        af::Mesh seraphMesh;
        af::BodyBuildReport seraphRep{};
        const bool seraphOk = af::buildBodyMesh(seraphField, opts, &seraphMesh, &seraphRep);
        check(seraphOk, "buildBodyMesh succeeds for Royal Ram Horns (hg9) + Feathered Wings (tl5)");
        check(seraphRep.openEdgesAfterRepair == 0, "Ram Horns + Feathered Wings mesh has 0 open edges",
              static_cast<double>(seraphRep.openEdgesAfterRepair), 0.0, 0.0);
        check(seraphRep.nonManifoldEdges == 0, "Ram Horns + Feathered Wings mesh has 0 non-manifold edges",
              static_cast<double>(seraphRep.nonManifoldEdges), 0.0, 0.0);
        size_t seraphGear = 0;
        for (size_t i = 0; i < seraphMesh.regions.size(); ++i) {
            if (seraphMesh.regions[i] == af::REGION_GEAR) ++seraphGear;
        }
        check(seraphGear > valkGear + 150,
              "Ram Horns + Feathered Wings add substantial sculpted REGION_GEAR geometry",
              static_cast<double>(seraphGear), static_cast<double>(valkGear + 150), 300000.0);

        /* Victorian Gothic Doll (o == 21): sculpted velvet choker, Blood-Ruby teardrop pendant & wrist cuffs. */
        af::BodyField vampField(vm);
        af::ApparelOptions vampApp{};
        vampApp.outfit = AF_OUTFIT_GOTHIC_DOLL;
        vampApp.footwear = AF_FOOTWEAR_HEEL;
        vampApp.mouthMode = 3;
        vampApp.openMouth = true;
        vampApp.fangs = true;
        vampField.setApparel(vampApp);

        const float collarY = vm.y.neckBaseY + 0.024f * vm.height;
        const float rubyZ = vm.neck.centreZ - vm.neck.rz - 0.008f - 0.006f;
        const float rubyD = vampField.gearPublic(af::Vec3(0.0f, collarY - 0.015f, rubyZ));
        check(rubyD < 0.0f, "Gothic Doll Blood-Ruby throat pendant is solid (gearSDF < 0)",
              static_cast<double>(rubyD), -0.02, -0.0005);

        af::Mesh vampMesh;
        af::BodyBuildReport vampRep{};
        const bool vampOk = af::buildBodyMesh(vampField, opts, &vampMesh, &vampRep);
        check(vampOk, "buildBodyMesh succeeds for Vampire_Elenith (Gothic Doll + Choker + Blood-Ruby + Fangs)");
        check(vampRep.openEdgesAfterRepair == 0, "Vampire_Elenith mesh has 0 open edges",
              static_cast<double>(vampRep.openEdgesAfterRepair), 0.0, 0.0);
        check(vampRep.nonManifoldEdges == 0, "Vampire_Elenith mesh has 0 non-manifold edges",
              static_cast<double>(vampRep.nonManifoldEdges), 0.0, 0.0);
        size_t vampGear = 0;
        for (size_t i = 0; i < vampMesh.regions.size(); ++i) {
            if (vampMesh.regions[i] == af::REGION_GEAR) ++vampGear;
        }
        check(vampGear > 20, "Vampire_Elenith mesh extracts REGION_GEAR choker, Blood-Ruby pendant & cuffs",
              static_cast<double>(vampGear), 20.0, 100000.0);
    }

    if (gFailures > 0) {
        std::fprintf(stderr, "\nAnthropometry audit FAILED with %d error(s).\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("\nALL ANTHROPOMETRY & TOPOLOGY AUDITS PASSED.\n");
    return EXIT_SUCCESS;
}

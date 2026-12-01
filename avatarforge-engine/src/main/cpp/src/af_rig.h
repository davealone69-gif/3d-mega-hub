/*
 * af_rig.h -- skeleton, skinning, facial blendshapes and animation.
 *
 * The rig is DERIVED FROM THE SAME BodyMetrics/Chain that generated the mesh, not fitted to it
 * afterwards. That is why bind-pose skinning is exact: every joint sits at the analytic centre
 * of the limb it drives, so a zero rotation reproduces the rest mesh bit-for-bit.
 *
 * Joint set (71):
 *   root, hips, spine_01..04, chest, neck_01..02, head, jaw, eye_L/R
 *   clavicle/upperarm_01-02/forearm/hand + twist bones, per side
 *   15 finger joints per hand (thumb 3, index/middle/ring/little 3 each)
 *   thigh/shin/foot/toe + thigh_twist, per side
 *
 * Skinning: every vertex belongs to the bone it lies on (the capsule from a joint to its child)
 * and shares its weight only with bones within three joints of that one, by distance in limb
 * radii; a region mask keeps hair on the head and nails on the fingers. Top-4 influences,
 * normalised to sum 1, so the weights are valid linear-blend-skinning weights by construction
 * and survive GLB round-tripping.
 *
 * Facial rig: 52 ARKit-compatible blendshape channels, generated as analytic displacement
 * fields over the face vertices so the same rig drives both the .glb morph targets and the
 * renderer's runtime expression control.
 */
#ifndef AF_RIG_H
#define AF_RIG_H

#include "af_body.h"
#include "af_face.h"
#include "af_mesh.h"
#include <array>
#include <string>
#include <vector>

namespace af {

/* ARKit's 52 blendshape channel names, in the canonical order used by every ARKit content
   pipeline (and by Live Link / MediaPipe FaceMesh blendshape output). */
extern const char* const kBlendshapeNames[52];
constexpr int kBlendshapeCount = 52;

struct Joint {
    std::string name;
    int   parent = -1;
    Vec3  restTranslation{0, 0, 0};   /* local space, parent-relative                 */
    Quat  restRotation = Quat::identity();
    Vec3  restScale{1, 1, 1};
    Vec3  worldPosition{0, 0, 0};     /* rest-pose world position (bind pose)          */
    float radius = 0.03f;             /* influence radius for the weight falloff       */
    int   flags = 0;                  /* af_joint_flags                                */
    int   bodyRegion = 0;             /* af::Region this bone drives primarily         */
};

struct SkinWeights {
    std::array<uint16_t, 4> joints{0, 0, 0, 0};
    std::array<float, 4> weights{1, 0, 0, 0};
};

class Rig {
public:
    /** Builds skeleton + weights for `mesh` using the field that produced it. */
    bool build(const BodyField& field, const Mesh& mesh);

    const std::vector<Joint>& joints() const { return joints_; }
    const std::vector<SkinWeights>& weights() const { return weights_; }
    const std::vector<Mat4>& inverseBind() const { return inverseBind_; }
    int jointCount() const { return static_cast<int>(joints_.size()); }

    /**
     * Rebuilds a rig from stored data instead of from a field: the joints with their rest
     * transforms, the inverse bind matrices and the per-vertex weights, as a GLB skin carries
     * them. This is what lets an exported avatar be posed again after it is imported. No field is
     * attached, so the analytic blendshapes are not available on a restored rig.
     */
    bool restore(std::vector<Joint> joints, std::vector<Mat4> inverseBind, std::vector<SkinWeights> weights);

    /** Global matrix of a joint for the given local rotations (rest translation kept). */
    std::vector<Mat4> computeWorld(const std::vector<Quat>& localRotations) const;
    /** As above, with a translation offset added to each joint's rest translation (root motion). */
    std::vector<Mat4> computeWorld(const std::vector<Quat>& localRotations,
                                   const std::vector<Vec3>& localOffsets) const;

    /** LBS: writes the deformed vertex positions into `outPositions`. */
    void skin(const Mesh& restMesh, const std::vector<Mat4>& jointWorld, std::vector<Vec3>* outPositions) const;

    /** Applies one blendshape channel to the rest mesh (returns offsets, cached on demand). */
    const std::vector<Vec3>& blendshapeDeltas(int channel) const;

    /** Combined facial + body deformation: LBS then blendshape offsets. */
    void deform(const Mesh& restMesh, const std::vector<Mat4>& jointWorld,
                const std::vector<float>& blendshapeWeights, std::vector<Vec3>* outPositions) const;

    int jointIndex(const char* name) const;
    float radiusScale() const { return radiusScale_; }
    /** This figure's leg length over the 0.86 m the clip library's root translations assume. */
    float motionScale() const;

    /**
     * The face rig: the kernels the 52 blendshapes are made of (af_face.h). Built with the rig of
     * a generated avatar; a rig restored from a file has the one the file carried, or none.
     */
    const FaceRig& faceRig() const { return faceRig_; }
    void setFaceRig(FaceRig rig) { faceRig_ = std::move(rig); }

    /** True when the rig was auto-fitted to an arbitrary A-pose / T-pose imported mesh whose limb
        bind angles differ from the clip library's 14-degree hanging-arm / 2-degree leg frame. */
    bool autoRigAlign() const { return autoRigAlign_; }
    void setAutoRigAlign(bool v) { autoRigAlign_ = v; }

private:
    void buildSkeleton(const BodyField& field);
    void computeWeights(const BodyField& field, const Mesh& mesh);
    void buildBlendshapes(const BodyField& field, const Mesh& mesh);
    void finaliseRestPose();

    std::vector<Joint> joints_;
    std::vector<SkinWeights> weights_;
    std::vector<Mat4> inverseBind_;
    mutable std::vector<std::vector<Vec3>> shapeCache_;
    FaceRig faceRig_;
    float radiusScale_ = 1.0f;
    bool autoRigAlign_ = false;
    const BodyField* field_ = nullptr;
};

/* ------------------------------------------------------------------ animation ---------------- */

struct Keyframe {
    float time = 0.0f;
    Quat  rotation = Quat::identity();
    Vec3  translation{0, 0, 0};   /* root-relative offset; used by jump/hop style clips */
};

/**
 * A track for one joint, addressed by NAME so clips stay valid across rig revisions.
 * Joint indices are resolved once when a clip is bound to a rig.
 */
struct Track {
    std::string jointName;
    int joint = -1;               /* resolved index; -1 until bound */
    std::vector<Keyframe> keys;
    Quat sample(float t) const;
    Vec3 sampleTranslation(float t) const;
};

struct Clip {
    std::string name;
    float duration = 2.0f;
    bool  looping = true;
    std::vector<Track> tracks;
};

/** The built-in clip library. Every clip is authored key data, not a procedural stub. */
const std::vector<Clip>& builtinClips();
int clipIndexForId(int afClipId);           /* af_clip -> library index, -1 if none */
/** Canonical authored name of an af_clip id ("walk", "t_pose", ...), or nullptr if out of range.
    The ABI enum, this table and the clip library are cross-checked by the test harness so the
    three cannot drift apart. */
const char* clipNameForId(int afClipId);

/** Per-joint world alignment rotations mapping an auto-rigged mesh's bind limb axes onto the
    canonical 14-degree arm / 2-degree leg frame expected by `builtinClips()`. Returns identity
    for every joint when `!rig.autoRigAlign()`. */
std::vector<Quat> computeAutoRigCanonicalAlignment(const Rig& rig);

/** Evaluates `clip` at `t` onto `rig`, compensating for arbitrary A-pose / T-pose limb bind
    angles when `rig.autoRigAlign()` is true. */
void evaluateClipOnRig(const Rig& rig, const Clip& clip, float t,
                       const std::vector<Quat>& align,
                       std::vector<Quat>* outLocals,
                       std::vector<Vec3>* outTranslations);

} // namespace af
#endif /* AF_RIG_H */

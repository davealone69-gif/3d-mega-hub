/*
 * af_autorig.h -- automatic humanoid skeleton fitting & geodesic LBS skinning for static GLBs.
 *
 * Fits AvatarForge's canonical 71-joint skeleton to an arbitrary unrigged (or foreign-rigged)
 * A-pose / T-pose humanoid triangle mesh, normalising up-axis, metric scale and -Z forward
 * orientation, then solves welded-surface geodesic + capsule top-4 linear-blend skin weights.
 */
#ifndef AF_AUTORIG_H
#define AF_AUTORIG_H

#include "../include/afcore.h"
#include "af_rig.h"

#include <cstdint>
#include <string>
#include <vector>

namespace af {

/**
 * Normalises `*vertsRest` (grounding, metric height when unit-cube/cm, and -Z facing), updates
 * `*submeshes` bounds, constructs the 71-joint `Rig` in `*outRig` with `autoRigAlign = true`,
 * and writes top-4 normalised `JOINTS_0`/`WEIGHTS_0` into `*vertsRest`.
 */
bool autoRigHumanoid(std::vector<af_vertex>* vertsRest,
                     const std::vector<uint32_t>& indices,
                     std::vector<af_submesh>* submeshes,
                     Rig* outRig,
                     af_autorig_report* outReport,
                     std::string* outError);

} // namespace af

#endif /* AF_AUTORIG_H */

package com.davemega.hub.avatarforge.pose

import java.io.File
import kotlin.math.abs

/** Local joint Euler override in degrees (`pitchX`, `yawY`, `rollZ`). */
data class EulerAnglesDeg(
    val pitchX: Float = 0f,
    val yawY: Float = 0f,
    val rollZ: Float = 0f,
) {
    val isNonZero: Boolean
        get() = abs(pitchX) > 1e-3f || abs(yawY) > 1e-3f || abs(rollZ) > 1e-3f

    /** Reflects a local rotation across the character's sagittal X=0 plane (`+X` Left <-> `-X` Right). */
    fun mirroredSagittal(): EulerAnglesDeg = EulerAnglesDeg(
        pitchX = pitchX,
        yawY = -yawY,
        rollZ = -rollZ,
    )

    fun lerpTo(other: EulerAnglesDeg, t: Float): EulerAnglesDeg {
        val a = t.coerceIn(0f, 1f)
        return EulerAnglesDeg(
            pitchX = pitchX + (other.pitchX - pitchX) * a,
            yawY = yawY + (other.yawY - yawY) * a,
            rollZ = rollZ + (other.rollZ - rollZ) * a,
        )
    }
}

/** 3D offset in AvatarForge world metres (`+X` character left, `+Y` up, `-Z` forward toward front camera). */
data class Vec3Meters(
    val x: Float = 0f,
    val y: Float = 0f,
    val z: Float = 0f,
) {
    val isNonZero: Boolean
        get() = abs(x) > 1e-4f || abs(y) > 1e-4f || abs(z) > 1e-4f

    fun mirroredSagittal(): Vec3Meters = Vec3Meters(x = -x, y = y, z = z)

    fun lerpTo(other: Vec3Meters, t: Float): Vec3Meters {
        val a = t.coerceIn(0f, 1f)
        return Vec3Meters(
            x = x + (other.x - x) * a,
            y = y + (other.y - y) * a,
            z = z + (other.z - z) * a,
        )
    }
}

/** Four 2-bone analytic IK chains matching `af_engine_evaluate_pose` (`ik_chains20`). */
enum class LimbIkChain(
    val nativeIndex: Int,
    val label: String,
    val shortLabel: String,
    val endJointName: String,
) {
    LEFT_ARM(0, "Left Arm (Hand)", "L Arm", "hand_L"),
    RIGHT_ARM(1, "Right Arm (Hand)", "R Arm", "hand_R"),
    LEFT_LEG(2, "Left Leg (Foot)", "L Leg", "foot_L"),
    RIGHT_LEG(3, "Right Leg (Foot)", "R Leg", "foot_R");

    val mirrorCounterpart: LimbIkChain
        get() = when (this) {
            LEFT_ARM -> RIGHT_ARM
            RIGHT_ARM -> LEFT_ARM
            LEFT_LEG -> RIGHT_LEG
            RIGHT_LEG -> LEFT_LEG
        }
}

/** Analytic 2-bone limb IK effector target relative to the rest/posed hand or foot. */
data class LimbIkTarget(
    val weight: Float = 0f,
    val offset: Vec3Meters = Vec3Meters(),
    val swivelDeg: Float = 0f,
) {
    val isActive: Boolean
        get() = weight > 0.001f

    fun mirroredSagittal(): LimbIkTarget = LimbIkTarget(
        weight = weight,
        offset = offset.mirroredSagittal(),
        swivelDeg = -swivelDeg,
    )

    fun lerpTo(other: LimbIkTarget, t: Float): LimbIkTarget {
        val a = t.coerceIn(0f, 1f)
        return LimbIkTarget(
            weight = (weight + (other.weight - weight) * a).coerceIn(0f, 1f),
            offset = offset.lerpTo(other.offset, a),
            swivelDeg = swivelDeg + (other.swivelDeg - swivelDeg) * a,
        )
    }
}

enum class PoseJointGroup(val label: String) {
    CORE_HEAD("Core & Head"),
    LEFT_ARM("Left Arm"),
    RIGHT_ARM("Right Arm"),
    LEGS("Legs"),
}

/** Artist-friendly FK controls mapped directly to canonical AvatarForge rig joint names. */
enum class PoseControlJoint(
    val jointName: String,
    val label: String,
    val group: PoseJointGroup,
    val minDeg: Float = -85f,
    val maxDeg: Float = 85f,
    val mirrorJointName: String? = null,
) {
    HIPS("hips", "Pelvis / Hips", PoseJointGroup.CORE_HEAD, -45f, 45f),
    SPINE_LOWER("spine_02", "Waist / Spine", PoseJointGroup.CORE_HEAD, -45f, 45f),
    CHEST("chest", "Chest / Ribcage", PoseJointGroup.CORE_HEAD, -45f, 45f),
    NECK("neck_01", "Neck", PoseJointGroup.CORE_HEAD, -45f, 45f),
    HEAD("head", "Head", PoseJointGroup.CORE_HEAD, -55f, 55f),

    CLAVICLE_L("clavicle_L", "L Clavicle", PoseJointGroup.LEFT_ARM, -35f, 35f, "clavicle_R"),
    SHOULDER_L("upperarm_01_L", "L Shoulder", PoseJointGroup.LEFT_ARM, -110f, 110f, "upperarm_01_R"),
    ELBOW_L("forearm_01_L", "L Elbow", PoseJointGroup.LEFT_ARM, -125f, 125f, "forearm_01_R"),
    WRIST_L("hand_L", "L Wrist", PoseJointGroup.LEFT_ARM, -75f, 75f, "hand_R"),

    CLAVICLE_R("clavicle_R", "R Clavicle", PoseJointGroup.RIGHT_ARM, -35f, 35f, "clavicle_L"),
    SHOULDER_R("upperarm_01_R", "R Shoulder", PoseJointGroup.RIGHT_ARM, -110f, 110f, "upperarm_01_L"),
    ELBOW_R("forearm_01_R", "R Elbow", PoseJointGroup.RIGHT_ARM, -125f, 125f, "forearm_01_L"),
    WRIST_R("hand_R", "R Wrist", PoseJointGroup.RIGHT_ARM, -75f, 75f, "hand_L"),

    THIGH_L("thigh_L", "L Thigh", PoseJointGroup.LEGS, -95f, 95f, "thigh_R"),
    KNEE_L("shin_L", "L Knee", PoseJointGroup.LEGS, -125f, 125f, "shin_R"),
    ANKLE_L("foot_L", "L Ankle", PoseJointGroup.LEGS, -55f, 55f, "foot_R"),
    THIGH_R("thigh_R", "R Thigh", PoseJointGroup.LEGS, -95f, 95f, "thigh_L"),
    KNEE_R("shin_R", "R Knee", PoseJointGroup.LEGS, -125f, 125f, "shin_L"),
    ANKLE_R("foot_R", "R Ankle", PoseJointGroup.LEGS, -55f, 55f, "foot_L");

    companion object {
        fun byJointName(name: String): PoseControlJoint? = entries.firstOrNull { it.jointName == name }
    }
}

/** Packed native float arrays ready for `AvatarForgeSurfaceView.nativeSetPoseOverride`. */
data class PackedPoseBuffers(
    val eulerDeg: FloatArray?,
    val hipsOffset: FloatArray?,
    val ikChains: FloatArray?,
) {
    val isEmpty: Boolean
        get() = eulerDeg == null && hipsOffset == null && ikChains == null
}

/**
 * Immutable, serializable character pose combining FK joint Euler overrides, pelvis translation,
 * and 4-limb analytic 2-bone IK targets.
 */
data class AvatarPose(
    val id: String,
    val name: String,
    val category: String = "Custom",
    val jointEulers: Map<String, EulerAnglesDeg> = emptyMap(),
    val hipsOffset: Vec3Meters = Vec3Meters(),
    val ikTargets: Map<LimbIkChain, LimbIkTarget> = emptyMap(),
    val builtIn: Boolean = false,
) {
    val isIdentity: Boolean
        get() = jointEulers.values.none { it.isNonZero } &&
            !hipsOffset.isNonZero &&
            ikTargets.values.none { it.isActive }

    fun eulerFor(jointName: String): EulerAnglesDeg = jointEulers[jointName] ?: EulerAnglesDeg()

    fun withJointEuler(jointName: String, euler: EulerAnglesDeg): AvatarPose {
        val next = jointEulers.toMutableMap()
        if (euler.isNonZero) {
            next[jointName] = euler
        } else {
            next.remove(jointName)
        }
        return copy(jointEulers = next, builtIn = false)
    }

    fun ikFor(chain: LimbIkChain): LimbIkTarget = ikTargets[chain] ?: LimbIkTarget()

    fun withIkTarget(chain: LimbIkChain, target: LimbIkTarget): AvatarPose {
        val next = ikTargets.toMutableMap()
        if (target.isActive || target.offset.isNonZero || abs(target.swivelDeg) > 1e-3f) {
            next[chain] = target
        } else {
            next.remove(chain)
        }
        return copy(ikTargets = next, builtIn = false)
    }

    /** Copies Left (`_L`) joint rotations and IK targets onto Right (`_R`) with sagittal reflection. */
    fun mirrorLeftToRight(): AvatarPose {
        val nextEulers = jointEulers.toMutableMap()
        for ((jName, euler) in jointEulers) {
            if (jName.endsWith("_L")) {
                val rName = jName.removeSuffix("_L") + "_R"
                nextEulers[rName] = euler.mirroredSagittal()
            }
        }
        val nextIk = ikTargets.toMutableMap()
        ikTargets[LimbIkChain.LEFT_ARM]?.let { nextIk[LimbIkChain.RIGHT_ARM] = it.mirroredSagittal() } ?: nextIk.remove(LimbIkChain.RIGHT_ARM)
        ikTargets[LimbIkChain.LEFT_LEG]?.let { nextIk[LimbIkChain.RIGHT_LEG] = it.mirroredSagittal() } ?: nextIk.remove(LimbIkChain.RIGHT_LEG)
        return copy(jointEulers = nextEulers, ikTargets = nextIk, builtIn = false)
    }

    /** Copies Right (`_R`) joint rotations and IK targets onto Left (`_L`) with sagittal reflection. */
    fun mirrorRightToLeft(): AvatarPose {
        val nextEulers = jointEulers.toMutableMap()
        for ((jName, euler) in jointEulers) {
            if (jName.endsWith("_R")) {
                val lName = jName.removeSuffix("_R") + "_L"
                nextEulers[lName] = euler.mirroredSagittal()
            }
        }
        val nextIk = ikTargets.toMutableMap()
        ikTargets[LimbIkChain.RIGHT_ARM]?.let { nextIk[LimbIkChain.LEFT_ARM] = it.mirroredSagittal() } ?: nextIk.remove(LimbIkChain.LEFT_ARM)
        ikTargets[LimbIkChain.RIGHT_LEG]?.let { nextIk[LimbIkChain.LEFT_LEG] = it.mirroredSagittal() } ?: nextIk.remove(LimbIkChain.LEFT_LEG)
        return copy(jointEulers = nextEulers, ikTargets = nextIk, builtIn = false)
    }

    /** Reflects the entire pose left-to-right across the sagittal plane (`X = 0`). */
    fun flippedSymmetry(): AvatarPose {
        val nextEulers = mutableMapOf<String, EulerAnglesDeg>()
        for ((jName, euler) in jointEulers) {
            val targetName = when {
                jName.endsWith("_L") -> jName.removeSuffix("_L") + "_R"
                jName.endsWith("_R") -> jName.removeSuffix("_R") + "_L"
                else -> jName
            }
            nextEulers[targetName] = euler.mirroredSagittal()
        }
        val nextIk = mutableMapOf<LimbIkChain, LimbIkTarget>()
        for ((chain, target) in ikTargets) {
            nextIk[chain.mirrorCounterpart] = target.mirroredSagittal()
        }
        return copy(
            jointEulers = nextEulers,
            hipsOffset = hipsOffset.mirroredSagittal(),
            ikTargets = nextIk,
            builtIn = false,
        )
    }

    fun blendWith(other: AvatarPose, t: Float): AvatarPose {
        val alpha = t.coerceIn(0f, 1f)
        val allJoints = jointEulers.keys + other.jointEulers.keys
        val blendedEulers = mutableMapOf<String, EulerAnglesDeg>()
        for (j in allJoints) {
            val e = eulerFor(j).lerpTo(other.eulerFor(j), alpha)
            if (e.isNonZero) blendedEulers[j] = e
        }
        val allChains = ikTargets.keys + other.ikTargets.keys
        val blendedIk = mutableMapOf<LimbIkChain, LimbIkTarget>()
        for (c in allChains) {
            val ik = ikFor(c).lerpTo(other.ikFor(c), alpha)
            if (ik.isActive || ik.offset.isNonZero) blendedIk[c] = ik
        }
        return AvatarPose(
            id = "${id}_blend_${other.id}",
            name = "${name} -> ${other.name}",
            category = "Blended",
            jointEulers = blendedEulers,
            hipsOffset = hipsOffset.lerpTo(other.hipsOffset, alpha),
            ikTargets = blendedIk,
            builtIn = false,
        )
    }

    /** Packs joint names & IK chains into native float arrays aligned to [engineJointNames]. */
    fun packForEngine(engineJointNames: List<String>): PackedPoseBuffers {
        val eulerArray: FloatArray? = if (engineJointNames.isNotEmpty() && jointEulers.values.any { it.isNonZero }) {
            val arr = FloatArray(engineJointNames.size * 3)
            var anyMatched = false
            engineJointNames.forEachIndexed { idx, name ->
                val e = jointEulers[name]
                if (e != null && e.isNonZero) {
                    arr[idx * 3] = e.pitchX
                    arr[idx * 3 + 1] = e.yawY
                    arr[idx * 3 + 2] = e.rollZ
                    anyMatched = true
                }
            }
            if (anyMatched) arr else null
        } else {
            null
        }

        val hipsArray: FloatArray? = if (hipsOffset.isNonZero) {
            floatArrayOf(hipsOffset.x, hipsOffset.y, hipsOffset.z)
        } else {
            null
        }

        val ikArray: FloatArray? = if (ikTargets.values.any { it.isActive }) {
            val arr = FloatArray(20)
            for (chain in LimbIkChain.entries) {
                val t = ikTargets[chain] ?: continue
                if (!t.isActive) continue
                val base = chain.nativeIndex * 5
                arr[base] = t.weight.coerceIn(0f, 1f)
                arr[base + 1] = t.offset.x
                arr[base + 2] = t.offset.y
                arr[base + 3] = t.offset.z
                arr[base + 4] = t.swivelDeg
            }
            arr
        } else {
            null
        }

        return PackedPoseBuffers(eulerArray, hipsArray, ikArray)
    }

    /** Pure-Kotlin JSON serializer (works identically on Android runtime and plain JVM unit tests). */
    fun toJson(): String = buildString {
        append("{\n")
        append("  \"version\": 1,\n")
        append("  \"id\": ").append(jsonQuote(id)).append(",\n")
        append("  \"name\": ").append(jsonQuote(name)).append(",\n")
        append("  \"category\": ").append(jsonQuote(category)).append(",\n")
        append("  \"hipsOffset\": [")
            .append(fmt(hipsOffset.x)).append(", ")
            .append(fmt(hipsOffset.y)).append(", ")
            .append(fmt(hipsOffset.z)).append("],\n")
        append("  \"jointEulers\": {")
        val sortedJoints = jointEulers.entries.filter { it.value.isNonZero }.sortedBy { it.key }
        if (sortedJoints.isNotEmpty()) append("\n")
        sortedJoints.forEachIndexed { i, (k, v) ->
            append("    ").append(jsonQuote(k)).append(": [")
                .append(fmt(v.pitchX)).append(", ")
                .append(fmt(v.yawY)).append(", ")
                .append(fmt(v.rollZ)).append("]")
            if (i + 1 < sortedJoints.size) append(",")
            append("\n")
        }
        if (sortedJoints.isNotEmpty()) append("  ")
        append("},\n")
        append("  \"ikTargets\": {")
        val sortedIk = LimbIkChain.entries.mapNotNull { c -> ikTargets[c]?.let { c to it } }
        if (sortedIk.isNotEmpty()) append("\n")
        sortedIk.forEachIndexed { i, (c, t) ->
            append("    ").append(jsonQuote(c.name)).append(": [")
                .append(fmt(t.weight)).append(", ")
                .append(fmt(t.offset.x)).append(", ")
                .append(fmt(t.offset.y)).append(", ")
                .append(fmt(t.offset.z)).append(", ")
                .append(fmt(t.swivelDeg)).append("]")
            if (i + 1 < sortedIk.size) append(",")
            append("\n")
        }
        if (sortedIk.isNotEmpty()) append("  ")
        append("}\n")
        append("}")
    }

    companion object {
        fun neutral(id: String = "neutral", name: String = "Neutral Rest"): AvatarPose =
            AvatarPose(id = id, name = name, category = "Studio", builtIn = true)

        fun fromJson(json: String): AvatarPose {
            val root = MiniJsonParser(json).parseValue() as? Map<*, *>
                ?: throw IllegalArgumentException("Pose JSON root must be a JSON object.")
            val id = (root["id"] as? String)?.takeIf { it.isNotBlank() } ?: "custom_${System.currentTimeMillis()}"
            val name = (root["name"] as? String)?.takeIf { it.isNotBlank() } ?: "Imported Pose"
            val category = (root["category"] as? String)?.takeIf { it.isNotBlank() } ?: "Custom"

            val hipsList = (root["hipsOffset"] as? List<*>)?.mapNotNull { (it as? Number)?.toFloat() }.orEmpty()
            val hips = if (hipsList.size >= 3) Vec3Meters(hipsList[0], hipsList[1], hipsList[2]) else Vec3Meters()

            val eulers = mutableMapOf<String, EulerAnglesDeg>()
            val eulerObj = root["jointEulers"] as? Map<*, *>
            eulerObj?.forEach { (k, v) ->
                val jointName = k as? String ?: return@forEach
                val nums = (v as? List<*>)?.mapNotNull { (it as? Number)?.toFloat() } ?: return@forEach
                if (nums.size >= 3) {
                    val e = EulerAnglesDeg(nums[0], nums[1], nums[2])
                    if (e.isNonZero) eulers[jointName] = e
                }
            }

            val ikMap = mutableMapOf<LimbIkChain, LimbIkTarget>()
            val ikObj = root["ikTargets"] as? Map<*, *>
            ikObj?.forEach { (k, v) ->
                val chainName = k as? String ?: return@forEach
                val chain = LimbIkChain.entries.firstOrNull { it.name == chainName } ?: return@forEach
                val nums = (v as? List<*>)?.mapNotNull { (it as? Number)?.toFloat() } ?: return@forEach
                if (nums.size >= 5) {
                    ikMap[chain] = LimbIkTarget(
                        weight = nums[0].coerceIn(0f, 1f),
                        offset = Vec3Meters(nums[1], nums[2], nums[3]),
                        swivelDeg = nums[4],
                    )
                }
            }

            return AvatarPose(
                id = id,
                name = name,
                category = category,
                jointEulers = eulers,
                hipsOffset = hips,
                ikTargets = ikMap,
                builtIn = false,
            )
        }

        private fun fmt(v: Float): String {
            val clean = if (!v.isFinite() || abs(v) < 1e-5f) 0f else v
            return String.format(java.util.Locale.US, "%.4f", clean)
        }

        private fun jsonQuote(s: String): String = buildString {
            append('"')
            for (ch in s) {
                when (ch) {
                    '"' -> append("\\\"")
                    '\\' -> append("\\\\")
                    '\n' -> append("\\n")
                    '\r' -> append("\\r")
                    '\t' -> append("\\t")
                    else -> append(ch)
                }
            }
            append('"')
        }
    }
}

/** Curated studio poses + local JSON library persistence (`filesDir/avatar_poses`). */
object AvatarPoseLibrary {

    val builtInPoses: List<AvatarPose> = listOf(
        AvatarPose(
            id = "builtin_neutral",
            name = "Neutral Rest",
            category = "Studio",
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_heroic",
            name = "Heroic Power",
            category = "Heroic",
            jointEulers = mapOf(
                "spine_02" to EulerAnglesDeg(pitchX = -5f, yawY = 0f, rollZ = 0f),
                "chest" to EulerAnglesDeg(pitchX = -7f, yawY = 3f, rollZ = 0f),
                "head" to EulerAnglesDeg(pitchX = -4f, yawY = -6f, rollZ = 2f),
                "thigh_L" to EulerAnglesDeg(pitchX = 0f, yawY = 5f, rollZ = 7f),
                "thigh_R" to EulerAnglesDeg(pitchX = 0f, yawY = -5f, rollZ = -7f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.24f, y = 0.07f, z = 0.02f), swivelDeg = -34f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.24f, y = 0.07f, z = 0.02f), swivelDeg = 34f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_contrapposto",
            name = "Runway Poise",
            category = "Editorial",
            hipsOffset = Vec3Meters(x = 0.035f, y = -0.015f, z = 0f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = 2f, yawY = 10f, rollZ = -6f),
                "spine_02" to EulerAnglesDeg(pitchX = -4f, yawY = -6f, rollZ = 5f),
                "chest" to EulerAnglesDeg(pitchX = -5f, yawY = -6f, rollZ = 4f),
                "neck_01" to EulerAnglesDeg(pitchX = 2f, yawY = 8f, rollZ = -3f),
                "head" to EulerAnglesDeg(pitchX = -3f, yawY = 10f, rollZ = -4f),
                "thigh_R" to EulerAnglesDeg(pitchX = -10f, yawY = -8f, rollZ = -5f),
                "shin_R" to EulerAnglesDeg(pitchX = 16f, yawY = 0f, rollZ = 0f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.23f, y = 0.08f, z = 0.01f), swivelDeg = -30f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(0.75f, Vec3Meters(x = 0.04f, y = 0.02f, z = -0.05f), swivelDeg = 12f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_peace_selfie",
            name = "Victory Selfie",
            category = "Social",
            hipsOffset = Vec3Meters(x = -0.02f, y = -0.01f, z = 0f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = 0f, yawY = -8f, rollZ = 4f),
                "chest" to EulerAnglesDeg(pitchX = -6f, yawY = 10f, rollZ = -4f),
                "head" to EulerAnglesDeg(pitchX = 4f, yawY = -10f, rollZ = 9f),
                "hand_R" to EulerAnglesDeg(pitchX = -12f, yawY = 22f, rollZ = -8f),
            ),
            ikTargets = mapOf(
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.22f, y = 0.55f, z = -0.18f), swivelDeg = 26f),
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.23f, y = 0.07f, z = 0.02f), swivelDeg = -28f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_thinker",
            name = "Thoughtful Chin",
            category = "Portrait",
            jointEulers = mapOf(
                "spine_02" to EulerAnglesDeg(pitchX = 4f, yawY = -5f, rollZ = 2f),
                "chest" to EulerAnglesDeg(pitchX = 3f, yawY = -4f, rollZ = 0f),
                "head" to EulerAnglesDeg(pitchX = 8f, yawY = 10f, rollZ = -6f),
                "hand_R" to EulerAnglesDeg(pitchX = -18f, yawY = -15f, rollZ = 10f),
            ),
            ikTargets = mapOf(
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.43f, y = 0.49f, z = -0.15f), swivelDeg = -14f),
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.44f, y = 0.22f, z = -0.16f), swivelDeg = 16f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_wave_hello",
            name = "Warm Wave",
            category = "Social",
            jointEulers = mapOf(
                "chest" to EulerAnglesDeg(pitchX = -4f, yawY = -6f, rollZ = -3f),
                "clavicle_R" to EulerAnglesDeg(pitchX = 0f, yawY = 0f, rollZ = -12f),
                "head" to EulerAnglesDeg(pitchX = -3f, yawY = -5f, rollZ = 6f),
                "hand_R" to EulerAnglesDeg(pitchX = -10f, yawY = 16f, rollZ = -12f),
            ),
            ikTargets = mapOf(
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.12f, y = 0.63f, z = -0.14f), swivelDeg = 28f),
                LimbIkChain.LEFT_ARM to LimbIkTarget(0.6f, Vec3Meters(x = -0.06f, y = 0.04f, z = -0.04f), swivelDeg = -10f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_executive_arms",
            name = "Executive Fold",
            category = "Editorial",
            jointEulers = mapOf(
                "spine_02" to EulerAnglesDeg(pitchX = -4f, yawY = 5f, rollZ = 0f),
                "chest" to EulerAnglesDeg(pitchX = -5f, yawY = 6f, rollZ = 0f),
                "head" to EulerAnglesDeg(pitchX = -3f, yawY = -8f, rollZ = 2f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.56f, y = 0.25f, z = -0.18f), swivelDeg = -18f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.56f, y = 0.23f, z = -0.20f), swivelDeg = 18f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_action_ready",
            name = "Cyber Guard",
            category = "Action",
            hipsOffset = Vec3Meters(x = 0f, y = -0.09f, z = 0.02f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = 10f, yawY = -22f, rollZ = 0f),
                "spine_02" to EulerAnglesDeg(pitchX = 8f, yawY = 10f, rollZ = 0f),
                "chest" to EulerAnglesDeg(pitchX = 6f, yawY = 12f, rollZ = -3f),
                "head" to EulerAnglesDeg(pitchX = -10f, yawY = 8f, rollZ = 0f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.14f, y = 0.44f, z = -0.30f), swivelDeg = -22f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.18f, y = 0.38f, z = -0.22f), swivelDeg = 22f),
                LimbIkChain.LEFT_LEG to LimbIkTarget(1f, Vec3Meters(x = 0.04f, y = 0.0f, z = -0.14f), swivelDeg = 6f),
                LimbIkChain.RIGHT_LEG to LimbIkTarget(1f, Vec3Meters(x = -0.05f, y = 0.0f, z = 0.14f), swivelDeg = -6f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_sprint_launch",
            name = "Dynamic Sprint",
            category = "Action",
            hipsOffset = Vec3Meters(x = 0f, y = -0.07f, z = -0.04f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = 16f, yawY = 8f, rollZ = 0f),
                "spine_02" to EulerAnglesDeg(pitchX = 10f, yawY = -6f, rollZ = 0f),
                "chest" to EulerAnglesDeg(pitchX = 8f, yawY = -8f, rollZ = 0f),
                "head" to EulerAnglesDeg(pitchX = -18f, yawY = 4f, rollZ = 0f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.08f, y = 0.34f, z = -0.28f), swivelDeg = -18f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.06f, y = 0.18f, z = 0.22f), swivelDeg = 20f),
                LimbIkChain.RIGHT_LEG to LimbIkTarget(1f, Vec3Meters(x = -0.02f, y = 0.18f, z = -0.24f), swivelDeg = 0f),
                LimbIkChain.LEFT_LEG to LimbIkTarget(1f, Vec3Meters(x = 0.02f, y = 0.02f, z = 0.20f), swivelDeg = 0f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_zen_hover",
            name = "Zen Hover",
            category = "Fantasy",
            hipsOffset = Vec3Meters(x = 0f, y = 0.14f, z = 0f),
            jointEulers = mapOf(
                "chest" to EulerAnglesDeg(pitchX = -6f, yawY = 0f, rollZ = 0f),
                "head" to EulerAnglesDeg(pitchX = 6f, yawY = 0f, rollZ = 0f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.22f, y = 0.34f, z = -0.22f), swivelDeg = -25f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.22f, y = 0.34f, z = -0.22f), swivelDeg = 25f),
                LimbIkChain.LEFT_LEG to LimbIkTarget(1f, Vec3Meters(x = -0.14f, y = 0.36f, z = -0.16f), swivelDeg = 38f),
                LimbIkChain.RIGHT_LEG to LimbIkTarget(1f, Vec3Meters(x = 0.14f, y = 0.36f, z = -0.16f), swivelDeg = -38f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_vampire_prowl",
            name = "Vampire Prowl",
            category = "Gothic",
            hipsOffset = Vec3Meters(x = 0f, y = -0.11f, z = -0.02f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = 14f, yawY = -12f, rollZ = 0f),
                "spine_02" to EulerAnglesDeg(pitchX = 12f, yawY = 6f, rollZ = 0f),
                "chest" to EulerAnglesDeg(pitchX = 10f, yawY = 6f, rollZ = -2f),
                "neck_01" to EulerAnglesDeg(pitchX = -14f, yawY = 4f, rollZ = 0f),
                "head" to EulerAnglesDeg(pitchX = -16f, yawY = 4f, rollZ = 5f),
                "hand_L" to EulerAnglesDeg(pitchX = -26f, yawY = -14f, rollZ = 12f),
                "hand_R" to EulerAnglesDeg(pitchX = -26f, yawY = 14f, rollZ = -12f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.10f, y = 0.38f, z = -0.32f), swivelDeg = -32f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.14f, y = 0.44f, z = -0.28f), swivelDeg = 32f),
                LimbIkChain.LEFT_LEG to LimbIkTarget(1f, Vec3Meters(x = 0.05f, y = 0.0f, z = -0.15f), swivelDeg = 8f),
                LimbIkChain.RIGHT_LEG to LimbIkTarget(1f, Vec3Meters(x = -0.06f, y = 0.0f, z = 0.15f), swivelDeg = -8f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_gothic_throne",
            name = "Gothic Throne",
            category = "Gothic",
            hipsOffset = Vec3Meters(x = 0.03f, y = -0.01f, z = 0f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = -2f, yawY = 14f, rollZ = -5f),
                "spine_02" to EulerAnglesDeg(pitchX = -6f, yawY = -8f, rollZ = 4f),
                "chest" to EulerAnglesDeg(pitchX = -8f, yawY = -8f, rollZ = 3f),
                "head" to EulerAnglesDeg(pitchX = -9f, yawY = 12f, rollZ = -6f),
                "hand_R" to EulerAnglesDeg(pitchX = -22f, yawY = -10f, rollZ = 14f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.22f, y = 0.09f, z = 0.01f), swivelDeg = -34f),
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.34f, y = 0.43f, z = -0.16f), swivelDeg = 18f),
            ),
            builtIn = true,
        ),
        AvatarPose(
            id = "builtin_dark_valkyrie",
            name = "Dark Valkyrie",
            category = "Gothic",
            hipsOffset = Vec3Meters(x = 0f, y = -0.04f, z = 0f),
            jointEulers = mapOf(
                "hips" to EulerAnglesDeg(pitchX = 4f, yawY = -18f, rollZ = 0f),
                "spine_02" to EulerAnglesDeg(pitchX = -6f, yawY = 10f, rollZ = 0f),
                "chest" to EulerAnglesDeg(pitchX = -8f, yawY = 14f, rollZ = -2f),
                "head" to EulerAnglesDeg(pitchX = -4f, yawY = -14f, rollZ = 4f),
                "thigh_L" to EulerAnglesDeg(pitchX = -4f, yawY = 8f, rollZ = 8f),
                "thigh_R" to EulerAnglesDeg(pitchX = 4f, yawY = -8f, rollZ = -8f),
            ),
            ikTargets = mapOf(
                LimbIkChain.RIGHT_ARM to LimbIkTarget(1f, Vec3Meters(x = 0.16f, y = 0.62f, z = -0.18f), swivelDeg = 28f),
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(x = -0.18f, y = 0.24f, z = -0.22f), swivelDeg = -28f),
            ),
            builtIn = true,
        ),
    )

    fun loadSavedPoses(directory: File): List<AvatarPose> {
        if (!directory.exists() || !directory.isDirectory) return emptyList()
        return directory.listFiles { f -> f.isFile && f.extension.equals("json", ignoreCase = true) }
            .orEmpty()
            .sortedBy { it.name }
            .mapNotNull { file ->
                runCatching { AvatarPose.fromJson(file.readText(Charsets.UTF_8)) }.getOrNull()
            }
    }

    fun savePoseToDisk(directory: File, pose: AvatarPose): File {
        directory.mkdirs()
        val safeSlug = pose.id.replace(Regex("[^a-zA-Z0-9_-]"), "_").take(48).ifBlank { "pose" }
        val file = File(directory, "$safeSlug.json")
        file.writeText(pose.toJson(), Charsets.UTF_8)
        return file
    }

    fun deleteSavedPose(directory: File, poseId: String): Boolean {
        if (!directory.exists()) return false
        val safeSlug = poseId.replace(Regex("[^a-zA-Z0-9_-]"), "_").take(48)
        val file = File(directory, "$safeSlug.json")
        return file.exists() && file.delete()
    }
}

/** Minimal zero-dependency RFC-8259 JSON reader for pose files (safe in Android + plain JVM tests). */
private class MiniJsonParser(private val src: String) {
    private var pos = 0

    fun parseValue(): Any? {
        skipWs()
        if (pos >= src.length) throw IllegalArgumentException("Unexpected end of JSON")
        return when (val ch = src[pos]) {
            '{' -> parseObject()
            '[' -> parseArray()
            '"' -> parseString()
            't', 'f' -> parseBoolean()
            'n' -> parseNull()
            '-', in '0'..'9' -> parseNumber()
            else -> throw IllegalArgumentException("Unexpected JSON char '$ch' at $pos")
        }
    }

    private fun parseObject(): Map<String, Any?> {
        expect('{')
        skipWs()
        val map = LinkedHashMap<String, Any?>()
        if (pos < src.length && src[pos] == '}') {
            pos++
            return map
        }
        while (true) {
            skipWs()
            val key = parseString()
            skipWs()
            expect(':')
            val value = parseValue()
            map[key] = value
            skipWs()
            if (pos < src.length && src[pos] == ',') {
                pos++
                continue
            }
            expect('}')
            break
        }
        return map
    }

    private fun parseArray(): List<Any?> {
        expect('[')
        skipWs()
        val list = ArrayList<Any?>()
        if (pos < src.length && src[pos] == ']') {
            pos++
            return list
        }
        while (true) {
            list.add(parseValue())
            skipWs()
            if (pos < src.length && src[pos] == ',') {
                pos++
                continue
            }
            expect(']')
            break
        }
        return list
    }

    private fun parseString(): String {
        expect('"')
        val sb = StringBuilder()
        while (pos < src.length) {
            val c = src[pos++]
            if (c == '"') return sb.toString()
            if (c == '\\') {
                if (pos >= src.length) throw IllegalArgumentException("Unterminated escape")
                when (val esc = src[pos++]) {
                    '"', '\\', '/' -> sb.append(esc)
                    'b' -> sb.append('\b')
                    'f' -> sb.append('\u000C')
                    'n' -> sb.append('\n')
                    'r' -> sb.append('\r')
                    't' -> sb.append('\t')
                    'u' -> {
                        if (pos + 4 > src.length) throw IllegalArgumentException("Invalid \\u escape")
                        val hex = src.substring(pos, pos + 4)
                        pos += 4
                        sb.append(hex.toInt(16).toChar())
                    }
                    else -> sb.append(esc)
                }
            } else {
                sb.append(c)
            }
        }
        throw IllegalArgumentException("Unterminated string")
    }

    private fun parseNumber(): Double {
        val start = pos
        if (pos < src.length && src[pos] == '-') pos++
        while (pos < src.length && src[pos] in '0'..'9') pos++
        if (pos < src.length && src[pos] == '.') {
            pos++
            while (pos < src.length && src[pos] in '0'..'9') pos++
        }
        if (pos < src.length && (src[pos] == 'e' || src[pos] == 'E')) {
            pos++
            if (pos < src.length && (src[pos] == '+' || src[pos] == '-')) pos++
            while (pos < src.length && src[pos] in '0'..'9') pos++
        }
        return src.substring(start, pos).toDouble()
    }

    private fun parseBoolean(): Boolean {
        return if (src.startsWith("true", pos)) {
            pos += 4
            true
        } else if (src.startsWith("false", pos)) {
            pos += 5
            false
        } else {
            throw IllegalArgumentException("Invalid boolean at $pos")
        }
    }

    private fun parseNull(): Any? {
        if (src.startsWith("null", pos)) {
            pos += 4
            return null
        }
        throw IllegalArgumentException("Invalid null at $pos")
    }

    private fun skipWs() {
        while (pos < src.length && src[pos].isWhitespace()) pos++
    }

    private fun expect(ch: Char) {
        if (pos >= src.length || src[pos] != ch) {
            throw IllegalArgumentException("Expected '$ch' at $pos")
        }
        pos++
    }
}

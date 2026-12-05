package com.davemega.hub.avatarforge.pose

import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AvatarPoseLibraryTest {

    @Test
    fun builtInPosesSerializeAndRoundTripThroughJson() {
        val poses = AvatarPoseLibrary.builtInPoses
        assertTrue("Expected at least 13 studio poses including Gothic poses", poses.size >= 13)
        assertEquals(poses.size, poses.map { it.id }.toSet().size)
        val ids = poses.map { it.id }.toSet()
        assertTrue(ids.contains("builtin_vampire_prowl"))
        assertTrue(ids.contains("builtin_gothic_throne"))
        assertTrue(ids.contains("builtin_dark_valkyrie"))

        for (pose in poses) {
            val json = pose.toJson()
            val parsed = AvatarPose.fromJson(json)
            assertEquals(pose.id, parsed.id)
            assertEquals(pose.name, parsed.name)
            assertEquals(pose.hipsOffset.x, parsed.hipsOffset.x, 1e-3f)
            assertEquals(pose.hipsOffset.y, parsed.hipsOffset.y, 1e-3f)
            assertEquals(pose.hipsOffset.z, parsed.hipsOffset.z, 1e-3f)
            assertEquals(pose.jointEulers.keys, parsed.jointEulers.keys)
            for ((joint, e) in pose.jointEulers) {
                val pe = parsed.eulerFor(joint)
                assertEquals(e.pitchX, pe.pitchX, 1e-3f)
                assertEquals(e.yawY, pe.yawY, 1e-3f)
                assertEquals(e.rollZ, pe.rollZ, 1e-3f)
            }
            for ((chain, t) in pose.ikTargets) {
                val pt = parsed.ikFor(chain)
                assertEquals(t.weight, pt.weight, 1e-3f)
                assertEquals(t.offset.x, pt.offset.x, 1e-3f)
                assertEquals(t.offset.y, pt.offset.y, 1e-3f)
                assertEquals(t.offset.z, pt.offset.z, 1e-3f)
                assertEquals(t.swivelDeg, pt.swivelDeg, 1e-3f)
            }
        }
    }

    @Test
    fun mirrorAndFlipSymmetryFollowSagittalConventions() {
        val pose = AvatarPose(
            id = "test_asym",
            name = "Asymmetric",
            hipsOffset = Vec3Meters(0.05f, -0.08f, 0.02f),
            jointEulers = mapOf(
                "upperarm_01_L" to EulerAnglesDeg(pitchX = 12f, yawY = -20f, rollZ = 35f),
                "head" to EulerAnglesDeg(pitchX = -5f, yawY = 14f, rollZ = -8f),
            ),
            ikTargets = mapOf(
                LimbIkChain.LEFT_ARM to LimbIkTarget(1f, Vec3Meters(-0.24f, 0.40f, -0.18f), swivelDeg = -25f),
            ),
        )

        val mirrored = pose.mirrorLeftToRight()
        val rArm = mirrored.eulerFor("upperarm_01_R")
        assertEquals(12f, rArm.pitchX, 1e-4f)
        assertEquals(20f, rArm.yawY, 1e-4f)
        assertEquals(-35f, rArm.rollZ, 1e-4f)

        val rIk = mirrored.ikFor(LimbIkChain.RIGHT_ARM)
        assertEquals(1f, rIk.weight, 1e-4f)
        assertEquals(0.24f, rIk.offset.x, 1e-4f)
        assertEquals(0.40f, rIk.offset.y, 1e-4f)
        assertEquals(-0.18f, rIk.offset.z, 1e-4f)
        assertEquals(25f, rIk.swivelDeg, 1e-4f)

        // Double sagittal flip is the identity involution
        val doubleFlipped = pose.flippedSymmetry().flippedSymmetry()
        assertEquals(pose.hipsOffset.x, doubleFlipped.hipsOffset.x, 1e-4f)
        assertEquals(35f, doubleFlipped.eulerFor("upperarm_01_L").rollZ, 1e-4f)
        assertEquals(14f, doubleFlipped.eulerFor("head").yawY, 1e-4f)
        assertEquals(-0.24f, doubleFlipped.ikFor(LimbIkChain.LEFT_ARM).offset.x, 1e-4f)
    }

    @Test
    fun packForEngineAlignsBuffersToJointNames() {
        val joints = listOf("hips", "spine_02", "head", "upperarm_01_L", "hand_R")
        val neutralPacked = AvatarPose.neutral().packForEngine(joints)
        assertTrue(neutralPacked.isEmpty)
        assertNull(neutralPacked.eulerDeg)
        assertNull(neutralPacked.hipsOffset)
        assertNull(neutralPacked.ikChains)

        val active = AvatarPose(
            id = "pack_test",
            name = "Pack Test",
            hipsOffset = Vec3Meters(0.01f, -0.09f, 0.03f),
            jointEulers = mapOf("head" to EulerAnglesDeg(5f, -12f, 4f)),
            ikTargets = mapOf(
                LimbIkChain.RIGHT_ARM to LimbIkTarget(0.8f, Vec3Meters(0.22f, 0.50f, -0.16f), 24f)
            ),
        )
        val packed = active.packForEngine(joints)
        assertFalse(packed.isEmpty)
        val eulers = packed.eulerDeg
        assertNotNull(eulers)
        assertEquals(joints.size * 3, eulers!!.size)
        // "head" is at index 2
        assertEquals(5f, eulers[6], 1e-4f)
        assertEquals(-12f, eulers[7], 1e-4f)
        assertEquals(4f, eulers[8], 1e-4f)

        val ik = packed.ikChains
        assertNotNull(ik)
        assertEquals(20, ik!!.size)
        // RIGHT_ARM is chain 1 (offset 5)
        assertEquals(0.8f, ik[5], 1e-4f)
        assertEquals(0.22f, ik[6], 1e-4f)
        assertEquals(0.50f, ik[7], 1e-4f)
        assertEquals(-0.16f, ik[8], 1e-4f)
        assertEquals(24f, ik[9], 1e-4f)
    }

    @Test
    fun diskSaveLoadAndDeleteRoundTripsCleanly() {
        val tempDir = Files.createTempDirectory("avatar_poses_test").toFile()
        try {
            val custom = AvatarPoseLibrary.builtInPoses[1].copy(id = "my_hero_pose", name = "My Hero", builtIn = false)
            val savedFile = AvatarPoseLibrary.savePoseToDisk(tempDir, custom)
            assertTrue(savedFile.isFile && savedFile.length() > 20L)

            val loaded = AvatarPoseLibrary.loadSavedPoses(tempDir)
            assertEquals(1, loaded.size)
            assertEquals("my_hero_pose", loaded[0].id)
            assertEquals("My Hero", loaded[0].name)

            assertTrue(AvatarPoseLibrary.deleteSavedPose(tempDir, "my_hero_pose"))
            assertTrue(AvatarPoseLibrary.loadSavedPoses(tempDir).isEmpty())
        } finally {
            tempDir.deleteRecursively()
        }
    }
}

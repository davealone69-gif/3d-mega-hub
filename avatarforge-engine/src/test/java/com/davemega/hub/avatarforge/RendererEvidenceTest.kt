package com.davemega.hub.avatarforge

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** Pure evidence logic: runs on the host without Android or org.json. */
class RendererEvidenceTest {
    @Test
    fun morphInventoryIsNotMistakenForMeasuredMovement() {
        val response = MorphResponseEvidence.fromNative(
            doubleArrayOf(1.0, 0.0, 24.0, 100.0, 12.0, 0.02, 0.005), "AFHKIT01"
        )
        assertEquals("measured_response", response.status)
        assertEquals(12, response.verticesAffected)
        assertTrue(response.method.contains("AFHKIT01 sparse"))
        val zero = MorphResponseEvidence.fromNative(
            doubleArrayOf(1.0, 0.0, 24.0, 100.0, 0.0, 0.0, 0.0), "GLB"
        )
        assertEquals("measured_no_response", zero.status)
        assertTrue(zero.method.contains("CPU parity"))
        assertEquals("unsupported", MorphResponseEvidence.fromNative(
            doubleArrayOf(1.0, -3.0, 24.0, 0.0, 0.0, 0.0, 0.0), "GLB"
        ).status)
        assertEquals("not_measured", MorphResponseEvidence.fromNative(null, "GLB").status)
    }

    @Test
    fun malformedNativeEvidenceCannotClaimMeasuredMovement() {
        val valid = doubleArrayOf(1.0, 0.0, 24.0, 100.0, 12.0, 0.02, 0.005)
        val malformed = listOf(
            doubleArrayOf(1.0),
            valid.copyOf().also { it[0] = 2.0 },
            valid.copyOf().also { it[1] = Double.NaN },
            valid.copyOf().also { it[3] = 0.0 },
            valid.copyOf().also { it[4] = 101.0 },
            valid.copyOf().also { it[4] = 1.5 },
            valid.copyOf().also { it[5] = -1.0 },
            valid.copyOf().also { it[6] = Double.POSITIVE_INFINITY },
            valid.copyOf().also { it[6] = 0.03 }
        )
        malformed.forEach { values ->
            assertEquals("not_measured", MorphResponseEvidence.fromNative(values, "AFHKIT01").status)
        }
    }

    @Test
    fun thermalHistoryRetainsTimestampedChangesAndLabelsTruncation() {
        val history = ThermalStatusHistory(capacity = 3)
        history.add(ThermalStatusSample(0L, 0, "available"))
        history.add(ThermalStatusSample(1_000L, 1, "available"))
        history.add(ThermalStatusSample(2_000L, 3, "available"))
        val before = history.snapshot("available")
        history.add(ThermalStatusSample(3_000L, 1, "available"))
        val after = history.snapshot("available")
        assertEquals(0L, before.samples.first().uptimeMs)
        assertTrue(!before.historyTruncated)
        assertTrue(after.historyTruncated)
        assertEquals(3, after.samples.size)
        assertEquals(1_000L, after.samples.first().uptimeMs)
        assertEquals(2_000L, after.windowMs)
        assertEquals(2, after.statusTransitions)
        assertEquals(3, after.maximumStatus)
        assertTrue(after.summaryLine().contains("earlier readings truncated"))
    }

    @Test
    fun unsupportedThermalReadingsDoNotClaimNormalTemperature() {
        val history = ThermalStatusHistory()
        history.add(ThermalStatusSample(0L, null, "unsupported"))
        history.add(ThermalStatusSample(1_000L, null, "unsupported"))
        val result = history.snapshot("unsupported")
        assertEquals(null, result.minimumStatus)
        assertEquals(null, result.maximumStatus)
        assertEquals(0, result.statusTransitions)
        assertTrue(result.summaryLine().contains("no readings (unsupported"))
        assertEquals("NONE", ThermalStatusNames.label(0))
        assertEquals("SHUTDOWN", ThermalStatusNames.label(6))
    }
}

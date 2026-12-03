package com.davemega.hub.avatarforge

import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class AfHumanKitValidatorTest {
    @Test
    fun recognizesAndAcceptsBoundedAfHumanKitHeader() {
        val file = temporaryKit(header())
        try {
            assertTrue(AfHumanKitValidator.isAfHumanKit(file))
            val parsed = AfHumanKitValidator.validate(file)
            assertEquals(2L, parsed.metadataBytes)
            assertEquals(3L, parsed.renderVertexCount)
            assertEquals(3L, parsed.indexCount)
            assertEquals(100L, parsed.morphCount)
            assertEquals(26L, parsed.bundleBytes)
        } finally {
            file.delete()
        }
    }

    @Test
    fun rejectsBadMagicAndTruncatedHeaders() {
        val badMagic = header().also { it[0] = 0 }
        val truncated = header().copyOf(23)
        assertInvalid(badMagic)
        assertInvalid(truncated)
    }

    @Test
    fun rejectsExcessiveCountsAndMorphContractMismatch() {
        assertInvalid(header(renderVertices = 1_000_001))
        assertInvalid(header(indices = 4))
        assertInvalid(header(morphs = 52))
    }

    @Test
    fun rejectsFilesOverTheAndroidImportLimit() {
        val file = File.createTempFile("mega-hub-kit-oversize-", ".afhuman")
        try {
            RandomAccessFile(file, "rw").use { output ->
                output.write(header())
                output.setLength(AfHumanKitValidator.MAX_BUNDLE_BYTES + 1)
            }
            assertTrue(AfHumanKitValidator.isAfHumanKit(file))
            assertThrows(IllegalArgumentException::class.java) { AfHumanKitValidator.validate(file) }
        } finally {
            file.delete()
        }
    }

    private fun assertInvalid(bytes: ByteArray) {
        val file = temporaryKit(bytes)
        try {
            assertThrows(IllegalArgumentException::class.java) { AfHumanKitValidator.validate(file) }
        } finally {
            file.delete()
        }
    }

    private fun temporaryKit(bytes: ByteArray): File =
        File.createTempFile("mega-hub-kit-", ".afhuman").apply { writeBytes(bytes) }

    private fun header(
        metadata: Int = 2,
        renderVertices: Int = 3,
        indices: Int = 3,
        morphs: Int = 100,
    ): ByteArray = ByteBuffer.allocate(24 + metadata)
        .order(ByteOrder.LITTLE_ENDIAN)
        .put("AFHKIT01".toByteArray(Charsets.US_ASCII))
        .putInt(metadata)
        .putInt(renderVertices)
        .putInt(indices)
        .putInt(morphs)
        .put(byteArrayOf('{'.code.toByte(), '}'.code.toByte()))
        .array()
}

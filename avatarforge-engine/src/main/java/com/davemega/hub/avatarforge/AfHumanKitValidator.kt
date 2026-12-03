package com.davemega.hub.avatarforge

import java.io.DataInputStream
import java.io.File
import java.io.FileInputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Bounded header gate for the native AFHKIT01 loader. The C++ decoder validates all payload tables. */
object AfHumanKitValidator {
    const val MAX_BUNDLE_BYTES = 64L * 1024L * 1024L
    private const val HEADER_BYTES = 24
    private const val MAX_METADATA_BYTES = 16L * 1024L * 1024L
    private const val MAX_RENDER_VERTICES = 1_000_000L
    private const val MAX_INDICES = 12_000_000L
    private val MAGIC = "AFHKIT01".toByteArray(Charsets.US_ASCII)

    data class Header(
        val metadataBytes: Long,
        val renderVertexCount: Long,
        val indexCount: Long,
        val morphCount: Long,
        val bundleBytes: Long,
    )

    /** Cheap format sniff used before asking the user which native asset renderer to start. */
    fun isAfHumanKit(file: File): Boolean {
        if (!file.isFile || file.length() < MAGIC.size) return false
        return runCatching {
            FileInputStream(file).use { input ->
                val found = ByteArray(MAGIC.size)
                var offset = 0
                while (offset < found.size) {
                    val count = input.read(found, offset, found.size - offset)
                    if (count <= 0) return@use false
                    offset += count
                }
                found.contentEquals(MAGIC)
            }
        }.getOrDefault(false)
    }

    /**
     * Checks the fixed-size container header and file-size envelope without loading the payload.
     * The native decoder remains authoritative for metadata JSON, ranges, rig tables and morph data.
     */
    fun validate(file: File): Header {
        require(file.isFile) { "AFHKIT01 file is missing." }
        val fileBytes = file.length()
        require(fileBytes in HEADER_BYTES.toLong()..MAX_BUNDLE_BYTES) {
            "AFHKIT01 size is invalid: $fileBytes bytes (limit $MAX_BUNDLE_BYTES)."
        }
        val header = ByteArray(HEADER_BYTES)
        FileInputStream(file).use { input ->
            val stream = DataInputStream(input)
            stream.readFully(header)
        }
        val buffer = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN)
        val foundMagic = ByteArray(MAGIC.size)
        buffer.get(foundMagic)
        require(foundMagic.contentEquals(MAGIC)) { "File does not have the AFHKIT01 magic header." }
        val metadataBytes = buffer.int.toLong() and 0xffff_ffffL
        val renderVertexCount = buffer.int.toLong() and 0xffff_ffffL
        val indexCount = buffer.int.toLong() and 0xffff_ffffL
        val morphCount = buffer.int.toLong() and 0xffff_ffffL
        require(metadataBytes in 1L..MAX_METADATA_BYTES && metadataBytes <= fileBytes - HEADER_BYTES) {
            "AFHKIT01 metadata length is outside the supported file range."
        }
        require(renderVertexCount in 1L..MAX_RENDER_VERTICES) {
            "AFHKIT01 render-vertex count is outside the supported range."
        }
        require(indexCount in 3L..MAX_INDICES && indexCount % 3L == 0L) {
            "AFHKIT01 index count is empty, excessive, or not triangles."
        }
        require(morphCount == 100L) {
            "AFHKIT01 must contain exactly 100 morph targets (52 ARKit and 48 body)."
        }
        return Header(metadataBytes, renderVertexCount, indexCount, morphCount, fileBytes)
    }
}

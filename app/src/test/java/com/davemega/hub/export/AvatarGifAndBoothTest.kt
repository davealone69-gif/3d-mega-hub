package com.davemega.hub.export

import java.io.ByteArrayOutputStream
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class AvatarGifAndBoothTest {

    @Test
    fun aspectPresetsHaveEvenDimensionsForHardwareVideoCodecs() {
        for (preset in PhotoBoothAspectPreset.entries) {
            assertTrue(preset.photoWidth >= 64 && preset.photoWidth % 2 == 0)
            assertTrue(preset.photoHeight >= 64 && preset.photoHeight % 2 == 0)
            assertTrue(preset.videoWidth >= 64 && preset.videoWidth % 2 == 0)
            assertTrue(preset.videoHeight >= 64 && preset.videoHeight % 2 == 0)
            assertTrue(preset.gifWidth >= 64 && preset.gifWidth % 2 == 0)
            assertTrue(preset.gifHeight >= 64 && preset.gifHeight % 2 == 0)
        }
    }

    @Test
    fun backdropGeneratorAndAlphaOverCompositorPreserveCutoutsAndGradients() {
        val w = 32
        val h = 24
        val cutoutBg = PhotoBoothComposer.generateBackdropPixels(w, h, PhotoBoothBackdrop.TRANSPARENT_CUTOUT)
        assertTrue(cutoutBg.all { (it ushr 24) == 0 })

        val chromaBg = PhotoBoothComposer.generateBackdropPixels(w, h, PhotoBoothBackdrop.CHROMA_GREEN)
        assertTrue(chromaBg.all { it == 0xFF00B140.toInt() })

        val synthBg = PhotoBoothComposer.generateBackdropPixels(w, h, PhotoBoothBackdrop.SYNTHWAVE_GRID)
        assertTrue(synthBg.all { (it ushr 24) == 255 })
        assertTrue(synthBg.toSet().size > 12)

        val bloodMoonBg = PhotoBoothComposer.generateBackdropPixels(w, h, PhotoBoothBackdrop.BLOOD_MOON)
        assertTrue(bloodMoonBg.all { (it ushr 24) == 255 })
        // Center moon pixel near (w/2, 0.28*h) should be clearly red-dominant over dark corner
        val moonPx = bloodMoonBg[(h * 7 / 25) * w + (w / 2)]
        val cornerPx = bloodMoonBg[0]
        assertTrue(((moonPx ushr 16) and 0xFF) > ((cornerPx ushr 16) and 0xFF) + 80)

        val crimsonVelvetBg = PhotoBoothComposer.generateBackdropPixels(w, h, PhotoBoothBackdrop.CRIMSON_VELVET)
        assertTrue(crimsonVelvetBg.all { (it ushr 24) == 255 })
        assertTrue(crimsonVelvetBg.toSet().size > 8)

        // Foreground: pixel 0 transparent, pixel 1 opaque red, pixel 2 50% white over chroma green
        val fg = IntArray(w * h)
        fg[0] = 0x00000000
        fg[1] = 0xFFFF0000.toInt()
        fg[2] = 0x80FFFFFF.toInt()
        val composited = PhotoBoothComposer.compositeOverBackdrop(fg, chromaBg)
        assertEquals(0xFF00B140.toInt(), composited[0])
        assertEquals(0xFFFF0000.toInt(), composited[1])
        val semiG = (composited[2] ushr 8) and 0xFF
        assertTrue("Expected blended green between 0xB1 and 0xFF, got $semiG", semiG in 200..230)
    }

    @Test
    fun gif89aStreamEncoderProducesValidLoopingAndTransparentCutoutGif() {
        val w = 48
        val h = 48
        val baos = ByteArrayOutputStream()
        val encoder = Gif89aStreamEncoder(baos, width = w, height = h, loopCount = 0)
        encoder.start()

        for (frameIdx in 0 until 3) {
            val pixels = IntArray(w * h)
            for (y in 0 until h) {
                for (x in 0 until w) {
                    val insideCircle = (x - 24) * (x - 24) + (y - 24) * (y - 24) <= 16 * 16
                    pixels[y * w + x] = if (insideCircle) {
                        val r = (x * 5 + frameIdx * 40) and 0xFF
                        val g = (y * 5) and 0xFF
                        val b = 180
                        (-0x1000000) or (r shl 16) or (g shl 8) or b
                    } else {
                        0x00000000 // transparent cutout background
                    }
                }
            }
            encoder.addFrame(pixels, delayCentiseconds = 8, transparentCutout = true)
        }
        encoder.finish()

        val bytes = baos.toByteArray()
        assertTrue("GIF output too small: ${bytes.size}", bytes.size > 1200)
        assertEquals("GIF89a", String(bytes, 0, 6, Charsets.US_ASCII))
        assertEquals(w, (bytes[6].toInt() and 0xFF) or ((bytes[7].toInt() and 0xFF) shl 8))
        assertEquals(h, (bytes[8].toInt() and 0xFF) or ((bytes[9].toInt() and 0xFF) shl 8))
        assertEquals(0x3B, bytes.last().toInt() and 0xFF)

        // Verify NETSCAPE2.0 loop block and decompress all 3 frames via independent LZW reader
        val ascii = String(bytes, Charsets.ISO_8859_1)
        assertTrue("Missing NETSCAPE2.0 loop block", ascii.contains("NETSCAPE2.0"))

        val decodedFrames = decodeGifFramesForTest(bytes, w * h)
        assertEquals(3, decodedFrames.size)
        for (decoded in decodedFrames) {
            assertEquals(w * h, decoded.size)
            // Corner (0, 0) was transparent -> must map to TRANSPARENT_INDEX (255)
            assertEquals(Gif89aStreamEncoder.TRANSPARENT_INDEX, decoded[0].toInt() and 0xFF)
            // Center (24, 24) was inside opaque avatar circle -> must map to opaque index < 255
            val centerIdx = decoded[24 * w + 24].toInt() and 0xFF
            assertTrue("Center pixel should be opaque (<255), got $centerIdx", centerIdx < 255)
        }
    }

    /** Independent GIF89a sub-block + 12-bit LZW decoder for test verification. */
    private fun decodeGifFramesForTest(gif: ByteArray, expectedPixels: Int): List<ByteArray> {
        var p = 6 // skip GIF89a
        val packedLsd = gif[p + 4].toInt() and 0xFF
        p += 7
        if ((packedLsd and 0x80) != 0) {
            val gctEntries = 1 shl ((packedLsd and 0x07) + 1)
            p += gctEntries * 3
        }
        val frames = mutableListOf<ByteArray>()
        while (p < gif.size) {
            when (val intro = gif[p++].toInt() and 0xFF) {
                0x3B -> break
                0x21 -> {
                    p++ // label
                    while (true) {
                        val subLen = gif[p++].toInt() and 0xFF
                        if (subLen == 0) break
                        p += subLen
                    }
                }
                0x2C -> {
                    val imgPacked = gif[p + 8].toInt() and 0xFF
                    p += 9
                    if ((imgPacked and 0x80) != 0) {
                        val lctEntries = 1 shl ((imgPacked and 0x07) + 1)
                        p += lctEntries * 3
                    }
                    val minCodeSize = gif[p++].toInt() and 0xFF
                    val compressed = ByteArrayOutputStream()
                    while (true) {
                        val subLen = gif[p++].toInt() and 0xFF
                        if (subLen == 0) break
                        compressed.write(gif, p, subLen)
                        p += subLen
                    }
                    frames.add(lzwDecompress(compressed.toByteArray(), minCodeSize, expectedPixels))
                }
                else -> throw IllegalStateException("Unexpected GIF block 0x${intro.toString(16)} at $p")
            }
        }
        return frames
    }

    private fun lzwDecompress(data: ByteArray, minCodeSize: Int, expectedPixels: Int): ByteArray {
        val clearCode = 1 shl minCodeSize
        val endCode = clearCode + 1
        var codeSize = minCodeSize + 1
        var nextCode = endCode + 1

        val prefix = IntArray(4096)
        val suffix = ByteArray(4096)
        val length = IntArray(4096)
        for (i in 0 until clearCode) {
            prefix[i] = -1
            suffix[i] = i.toByte()
            length[i] = 1
        }

        var bitPos = 0
        fun readCode(): Int {
            var code = 0
            for (b in 0 until codeSize) {
                val byteIdx = bitPos ushr 3
                if (byteIdx >= data.size) return endCode
                val bit = (data[byteIdx].toInt() ushr (bitPos and 7)) and 1
                code = code or (bit shl b)
                bitPos++
            }
            return code
        }

        val out = ByteArrayOutputStream(expectedPixels)
        val stack = ByteArray(4096)
        var prevCode = -1

        while (true) {
            val code = readCode()
            if (code == endCode) break
            if (code == clearCode) {
                codeSize = minCodeSize + 1
                nextCode = endCode + 1
                prevCode = -1
                continue
            }

            val firstByte: Byte
            if (code < nextCode) {
                var c = code
                var sp = 0
                while (c >= 0) {
                    stack[sp++] = suffix[c]
                    c = prefix[c]
                }
                firstByte = stack[sp - 1]
                for (i in sp - 1 downTo 0) out.write(stack[i].toInt() and 0xFF)
            } else if (code == nextCode && prevCode >= 0) {
                var c = prevCode
                var sp = 0
                while (c >= 0) {
                    stack[sp++] = suffix[c]
                    c = prefix[c]
                }
                firstByte = stack[sp - 1]
                for (i in sp - 1 downTo 0) out.write(stack[i].toInt() and 0xFF)
                out.write(firstByte.toInt() and 0xFF)
            } else {
                throw IllegalStateException("Invalid LZW code $code (nextCode=$nextCode)")
            }

            if (prevCode >= 0 && nextCode < 4096) {
                prefix[nextCode] = prevCode
                suffix[nextCode] = firstByte
                length[nextCode] = length[prevCode] + 1
                nextCode++
                if (nextCode == (1 shl codeSize) && codeSize < 12) {
                    codeSize++
                }
            }
            prevCode = code
        }
        return out.toByteArray()
    }

    @Test
    fun vampireAwakeningTimelineLoopsSeamlesslyBetweenCalmSmirkAndPeakRage() {
        assertEquals(0f, VampireAwakeningTimeline.rageFactorAt(0f), 1e-4f)
        assertEquals(0f, VampireAwakeningTimeline.rageFactorAt(0.20f), 1e-4f)
        assertTrue(VampireAwakeningTimeline.rageFactorAt(0.36f) in 0.40f..0.60f)
        assertEquals(1f, VampireAwakeningTimeline.rageFactorAt(0.60f), 1e-4f)
        assertEquals(0f, VampireAwakeningTimeline.rageFactorAt(1f), 1e-4f)

        val startWeights = VampireAwakeningTimeline.weightsAt(0f)
        val endWeights = VampireAwakeningTimeline.weightsAt(1f)
        assertEquals(startWeights, endWeights)
        assertTrue((startWeights["browDownLeft"] ?: 0f) < 0.01f)
        assertTrue((startWeights["mouthSmileRight"] ?: 0f) > 0.40f)

        val peakWeights = VampireAwakeningTimeline.weightsAt(0.60f)
        assertTrue((peakWeights["browDownLeft"] ?: 0f) > 0.95f)
        assertTrue((peakWeights["noseSneerLeft"] ?: 0f) > 0.95f)
        assertTrue((peakWeights["eyeSquintLeft"] ?: 0f) > 0.65f)
        assertTrue((peakWeights["jawOpen"] ?: 0f) > 0.80f)
    }
}

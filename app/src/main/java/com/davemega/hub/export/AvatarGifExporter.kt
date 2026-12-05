package com.davemega.hub.export

import android.content.Context
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.util.Arrays
import java.util.Date
import java.util.Locale
import kotlin.coroutines.resume
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext

/**
 * Pure-Kotlin streaming GIF89a animated exporter for AvatarForge 3D turntables, poses, and
 * transparent-cutout sticker loops.
 *
 * Uses Median-Cut 255-color adaptive quantization (+ slot 255 reserved for transparency),
 * 4×4 ordered Bayer dithering, a 5-bit RGB nearest-color lookup cache, and RFC/CompuServe
 * 12-bit variable-length LSB-first LZW compression.
 */
object AvatarGifExporter {

    suspend fun recordGlesGif(
        context: Context,
        surfaceView: AvatarForgeSurfaceView,
        aspect: PhotoBoothAspectPreset,
        backdrop: PhotoBoothBackdrop,
        sweep: TurntableSweepPreset = TurntableSweepPreset.ORBIT_360,
        fps: Int = 12,
        saveToGallery: Boolean = true,
        onProgress: (Float) -> Unit = {},
    ): ExportArtifact {
        val width = aspect.gifWidth
        val height = aspect.gifHeight
        val safeFps = fps.coerceIn(6, 20)
        val totalFrames = max(8, (sweep.durationSec * safeFps).roundToInt())
        val delayCs = max(2, (100f / safeFps.toFloat()).roundToInt())

        val outDir = PhotoBoothComposer.exportDirectory(context, "gifs")
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val tag = if (backdrop.preservesAlpha) "cutout" else backdrop.name.lowercase(Locale.US)
        val outFile = File(outDir, "avatar_loop_${tag}_${width}x${height}_$stamp.gif")

        val bgPixels = if (backdrop.usesCutoutPass && !backdrop.preservesAlpha) {
            withContext(Dispatchers.Default) {
                PhotoBoothComposer.generateBackdropPixels(width, height, backdrop)
            }
        } else null
        val compositeScratch = if (bgPixels != null) IntArray(width * height) else null

        return withContext(Dispatchers.IO) {
            var encodeError: Throwable? = null
            BufferedOutputStream(FileOutputStream(outFile), 64 * 1024).use { outStream ->
                val encoder = Gif89aStreamEncoder(
                    out = outStream,
                    width = width,
                    height = height,
                    loopCount = 0,
                )
                encoder.start()

                val captureResult = suspendCancellableCoroutine<Result<Int>> { cont ->
                    surfaceView.captureTurntableFrames(
                        width = width,
                        height = height,
                        frameCount = totalFrames,
                        totalYawDegrees = sweep.yawDegrees,
                        fps = safeFps,
                        transparentCutout = backdrop.usesCutoutPass,
                        onBeforeFrame = if (sweep == TurntableSweepPreset.VAMPIRE_AWAKENING) {
                            { frameIdx, count ->
                                val progress = frameIdx.toFloat() / max(1, count - 1).toFloat()
                                surfaceView.setCustomFaceWeights(VampireAwakeningTimeline.weightsAt(progress))
                            }
                        } else null,
                        onFrame = { frameIdx, argb ->
                            try {
                                val framePixels = if (bgPixels != null && compositeScratch != null) {
                                    PhotoBoothComposer.compositeOverBackdrop(argb, bgPixels, compositeScratch)
                                } else {
                                    argb
                                }
                                encoder.addFrame(
                                    argbPixels = framePixels,
                                    delayCentiseconds = delayCs,
                                    transparentCutout = backdrop.preservesAlpha,
                                )
                                onProgress((frameIdx + 1).toFloat() / totalFrames.toFloat())
                                true
                            } catch (t: Throwable) {
                                encodeError = t
                                false
                            }
                        },
                        onComplete = { res ->
                            if (cont.isActive) cont.resume(res)
                        }
                    )
                }

                encoder.finish()
                encodeError?.let { throw it }
                captureResult.getOrThrow()
            }

            val galleryUri = if (saveToGallery) {
                runCatching {
                    PhotoBoothComposer.saveFileToMediaStore(
                        context = context,
                        sourceFile = outFile,
                        displayName = outFile.name,
                        mimeType = "image/gif",
                        isVideo = false,
                    )
                }.getOrNull()
            } else null

            ExportArtifact(
                file = outFile,
                galleryUri = galleryUri,
                mimeType = "image/gif",
                width = width,
                height = height,
                summary = "${aspect.badge} ${backdrop.label} GIF (${width}×${height} · $totalFrames frames)",
            )
        }
    }
}

/**
 * Standalone GIF89a stream writer (zero Android dependencies — directly unit-testable on JVM).
 */
class Gif89aStreamEncoder(
    private val out: OutputStream,
    private val width: Int,
    private val height: Int,
    private val loopCount: Int = 0,
) {
    private var started = false
    private var finished = false
    private val indexedPixels = ByteArray(width * height)
    private val rgbLookup555 = ShortArray(32768)
    private val lzwNext = IntArray(4096 * 256)
    private val subBlock = ByteArray(256)

    fun start() {
        require(width in 1..4096 && height in 1..4096) { "Invalid GIF dimensions ${width}x${height}" }
        check(!started) { "GIF stream already started" }
        started = true

        // 1. Header ("GIF89a")
        out.write(byteArrayOf('G'.code.toByte(), 'I'.code.toByte(), 'F'.code.toByte(), '8'.code.toByte(), '9'.code.toByte(), 'a'.code.toByte()))

        // 2. Logical Screen Descriptor (256-color Global Color Table fallback)
        writeShortLE(width)
        writeShortLE(height)
        out.write(0xF7) // Global Color Table Flag = 1, Color Res = 7 (8-bit), Table Size = 7 (256 colors)
        out.write(255)  // Background color index
        out.write(0)    // Pixel aspect ratio

        // Default 256-entry Global Color Table (6x6x6 cube + grayscale ramp)
        for (i in 0 until 216) {
            val r = (i / 36) * 51
            val g = ((i / 6) % 6) * 51
            val b = (i % 6) * 51
            out.write(r); out.write(g); out.write(b)
        }
        for (i in 216 until 256) {
            val g = ((i - 216) * 255) / 39
            out.write(g); out.write(g); out.write(g)
        }

        // 3. NETSCAPE2.0 Infinite/Counted Loop Extension
        if (loopCount >= 0) {
            out.write(0x21)
            out.write(0xFF)
            out.write(0x0B)
            out.write("NETSCAPE2.0".toByteArray(Charsets.US_ASCII))
            out.write(0x03)
            out.write(0x01)
            writeShortLE(loopCount and 0xFFFF)
            out.write(0x00)
        }
    }

    fun addFrame(
        argbPixels: IntArray,
        delayCentiseconds: Int = 8,
        transparentCutout: Boolean = false,
    ) {
        check(started && !finished) { "GIF encoder must be started and not finished" }
        require(argbPixels.size >= width * height) { "Pixel array smaller than ${width}x${height}" }

        val paletteRgb = buildMedianCutPalette256(argbPixels, width * height, reserveIndex255 = true)
        mapFrameToIndices(argbPixels, paletteRgb, transparentCutout)

        // 1. Graphic Control Extension
        out.write(0x21)
        out.write(0xF9)
        out.write(0x04)
        // Disposal 2 (Restore to Background) for transparent cutouts so silhouettes never ghost;
        // Disposal 1 (Do Not Dispose) for opaque frames.
        val packedGce = if (transparentCutout) ((2 shl 2) or 0x01) else (1 shl 2)
        out.write(packedGce)
        writeShortLE(delayCentiseconds.coerceIn(2, 65535))
        out.write(if (transparentCutout) TRANSPARENT_INDEX else 0)
        out.write(0x00)

        // 2. Image Descriptor + 256-entry Local Color Table (0x87)
        out.write(0x2C)
        writeShortLE(0)
        writeShortLE(0)
        writeShortLE(width)
        writeShortLE(height)
        out.write(0x87) // Local Color Table Flag = 1, Size = 7 (256 entries)
        out.write(paletteRgb, 0, 768)

        // 3. LZW Minimum Code Size (8) + Compressed Sub-blocks
        encodeLzwImageData(indexedPixels, width * height)
    }

    fun finish() {
        if (!started || finished) return
        finished = true
        out.write(0x3B) // GIF Trailer
        out.flush()
    }

    private fun mapFrameToIndices(
        argbPixels: IntArray,
        paletteRgb: ByteArray,
        transparentCutout: Boolean,
    ) {
        Arrays.fill(rgbLookup555, (-1).toShort())
        val activeColors = 255
        var idx = 0
        for (y in 0 until height) {
            val bayerRow = BAYER_4X4[y and 3]
            for (x in 0 until width) {
                val px = argbPixels[idx]
                val a = px ushr 24
                if (transparentCutout && a < 128) {
                    indexedPixels[idx] = TRANSPARENT_INDEX.toByte()
                } else {
                    val dither = bayerRow[x and 3]
                    val r = (((px ushr 16) and 0xFF) + dither).coerceIn(0, 255)
                    val g = (((px ushr 8) and 0xFF) + dither).coerceIn(0, 255)
                    val b = ((px and 0xFF) + dither).coerceIn(0, 255)
                    val key555 = ((r ushr 3) shl 10) or ((g ushr 3) shl 5) or (b ushr 3)
                    var best = rgbLookup555[key555].toInt()
                    if (best < 0) {
                        val rc = (r and 0xF8) + 4
                        val gc = (g and 0xF8) + 4
                        val bc = (b and 0xF8) + 4
                        var bestDist = Int.MAX_VALUE
                        best = 0
                        for (c in 0 until activeColors) {
                            val dr = rc - (paletteRgb[c * 3].toInt() and 0xFF)
                            val dg = gc - (paletteRgb[c * 3 + 1].toInt() and 0xFF)
                            val db = bc - (paletteRgb[c * 3 + 2].toInt() and 0xFF)
                            // Perceptual luma-weighted distance
                            val dist = dr * dr * 3 + dg * dg * 4 + db * db * 2
                            if (dist < bestDist) {
                                bestDist = dist
                                best = c
                                if (dist == 0) break
                            }
                        }
                        rgbLookup555[key555] = best.toShort()
                    }
                    indexedPixels[idx] = best.toByte()
                }
                idx++
            }
        }
    }

    private fun encodeLzwImageData(indices: ByteArray, length: Int) {
        val minCodeSize = 8
        out.write(minCodeSize)

        val clearCode = 1 shl minCodeSize // 256
        val endCode = clearCode + 1       // 257

        Arrays.fill(lzwNext, -1)
        var nextCode = endCode + 1        // 258
        var codeSize = minCodeSize + 1    // 9

        var bitBuf = 0
        var bitCount = 0
        var blockLen = 0

        fun flushBlock() {
            if (blockLen > 0) {
                out.write(blockLen)
                out.write(subBlock, 0, blockLen)
                blockLen = 0
            }
        }

        fun emitCode(code: Int) {
            bitBuf = bitBuf or (code shl bitCount)
            bitCount += codeSize
            while (bitCount >= 8) {
                subBlock[blockLen++] = (bitBuf and 0xFF).toByte()
                if (blockLen == 255) flushBlock()
                bitBuf = bitBuf ushr 8
                bitCount -= 8
            }
        }

        emitCode(clearCode)
        if (length == 0) {
            emitCode(endCode)
            if (bitCount > 0) {
                subBlock[blockLen++] = (bitBuf and 0xFF).toByte()
            }
            flushBlock()
            out.write(0x00)
            return
        }

        var prefix = indices[0].toInt() and 0xFF
        for (i in 1 until length) {
            val k = indices[i].toInt() and 0xFF
            val tableIdx = (prefix shl 8) or k
            val child = lzwNext[tableIdx]
            if (child >= 0) {
                prefix = child
            } else {
                emitCode(prefix)
                if (nextCode < 4096) {
                    lzwNext[tableIdx] = nextCode
                    if (nextCode == (1 shl codeSize) && codeSize < 12) {
                        codeSize++
                    }
                    nextCode++
                } else {
                    emitCode(clearCode)
                    Arrays.fill(lzwNext, -1)
                    nextCode = endCode + 1
                    codeSize = minCodeSize + 1
                }
                prefix = k
            }
        }

        emitCode(prefix)
        emitCode(endCode)
        if (bitCount > 0) {
            subBlock[blockLen++] = (bitBuf and 0xFF).toByte()
        }
        flushBlock()
        out.write(0x00) // Sub-block terminator
    }

    private fun writeShortLE(v: Int) {
        out.write(v and 0xFF)
        out.write((v ushr 8) and 0xFF)
    }

    companion object {
        const val TRANSPARENT_INDEX = 255

        // Balanced 4x4 Bayer matrix scaled to [-3..+4] for subtle banding-free studio gradients
        private val BAYER_4X4 = arrayOf(
            intArrayOf(-3,  1, -2,  2),
            intArrayOf( 3, -1,  4,  0),
            intArrayOf(-2,  2, -3,  1),
            intArrayOf( 4,  0,  3, -1),
        )

        /**
         * Builds a 256-entry RGB byte table (`768` bytes) via 5-bit histogram Median-Cut.
         * When [reserveIndex255] is true, entries `0..254` hold quantized opaque colors and
         * entry `255` is `[0, 0, 0]` for GIF89a transparency.
         */
        fun buildMedianCutPalette256(
            argbPixels: IntArray,
            pixelCount: Int,
            reserveIndex255: Boolean = true,
        ): ByteArray {
            val maxBoxes = if (reserveIndex255) 255 else 256
            val hist = IntArray(32768)
            val stride = if (pixelCount > 120_000) 2 else 1
            var i = 0
            while (i < pixelCount) {
                val px = argbPixels[i]
                if ((px ushr 24) >= 128) {
                    val r5 = (px ushr 19) and 0x1F
                    val g5 = (px ushr 11) and 0x1F
                    val b5 = (px ushr 3) and 0x1F
                    hist[(r5 shl 10) or (g5 shl 5) or b5]++
                }
                i += stride
            }

            var distinctCount = 0
            for (c in hist) if (c > 0) distinctCount++

            val palette = ByteArray(768)
            if (distinctCount == 0) {
                return palette
            }

            val colors = IntArray(distinctCount)
            val counts = IntArray(distinctCount)
            var ptr = 0
            for (c555 in hist.indices) {
                val cnt = hist[c555]
                if (cnt > 0) {
                    colors[ptr] = c555
                    counts[ptr] = cnt
                    ptr++
                }
            }

            if (distinctCount <= maxBoxes) {
                for (k in 0 until distinctCount) {
                    val c = colors[k]
                    palette[k * 3] = (((c ushr 10) and 0x1F) * 255 / 31).toByte()
                    palette[k * 3 + 1] = (((c ushr 5) and 0x1F) * 255 / 31).toByte()
                    palette[k * 3 + 2] = ((c and 0x1F) * 255 / 31).toByte()
                }
                for (k in distinctCount until maxBoxes) {
                    palette[k * 3] = palette[0]
                    palette[k * 3 + 1] = palette[1]
                    palette[k * 3 + 2] = palette[2]
                }
                return palette
            }

            data class ColorBox(val start: Int, val endExclusive: Int) {
                var rMin = 31; var rMax = 0
                var gMin = 31; var gMax = 0
                var bMin = 31; var bMax = 0
                var population = 0L

                init {
                    for (idx in start until endExclusive) {
                        val c = colors[idx]
                        val r = (c ushr 10) and 0x1F
                        val g = (c ushr 5) and 0x1F
                        val b = c and 0x1F
                        if (r < rMin) rMin = r; if (r > rMax) rMax = r
                        if (g < gMin) gMin = g; if (g > gMax) gMax = g
                        if (b < bMin) bMin = b; if (b > bMax) bMax = b
                        population += counts[idx]
                    }
                }

                val longestSpan: Int
                    get() = max(rMax - rMin, max(gMax - gMin, bMax - bMin))

                val canSplit: Boolean
                    get() = endExclusive - start >= 2 && longestSpan > 0
            }

            val boxes = ArrayList<ColorBox>(maxBoxes)
            boxes.add(ColorBox(0, distinctCount))

            val scratchPairs = LongArray(distinctCount)
            while (boxes.size < maxBoxes) {
                var bestIdx = -1
                var bestScore = -1L
                for (bi in boxes.indices) {
                    val box = boxes[bi]
                    if (!box.canSplit) continue
                    val score = box.longestSpan.toLong() * 1024L + min(box.population, 1_000_000L)
                    if (score > bestScore) {
                        bestScore = score
                        bestIdx = bi
                    }
                }
                if (bestIdx < 0) break

                val target = boxes.removeAt(bestIdx)
                val rSpan = target.rMax - target.rMin
                val gSpan = target.gMax - target.gMin
                val bSpan = target.bMax - target.bMin
                val axisShift = when {
                    gSpan >= rSpan && gSpan >= bSpan -> 5
                    rSpan >= gSpan && rSpan >= bSpan -> 10
                    else -> 0
                }

                val len = target.endExclusive - target.start
                for (j in 0 until len) {
                    val srcIdx = target.start + j
                    val key = (colors[srcIdx] ushr axisShift) and 0x1F
                    scratchPairs[j] = (key.toLong() shl 48) or
                        ((colors[srcIdx].toLong() and 0xFFFFL) shl 32) or
                        (counts[srcIdx].toLong() and 0xFFFFFFFFL)
                }
                Arrays.sort(scratchPairs, 0, len)
                for (j in 0 until len) {
                    val packed = scratchPairs[j]
                    colors[target.start + j] = ((packed ushr 32) and 0xFFFFL).toInt()
                    counts[target.start + j] = packed.toInt()
                }

                val halfPop = target.population / 2L
                var acc = 0L
                var midOffset = 1
                for (j in 0 until len - 1) {
                    acc += counts[target.start + j]
                    if (acc >= halfPop) {
                        midOffset = j + 1
                        break
                    }
                }
                val mid = (target.start + midOffset).coerceIn(target.start + 1, target.endExclusive - 1)
                boxes.add(ColorBox(target.start, mid))
                boxes.add(ColorBox(mid, target.endExclusive))
            }

            for (bi in 0 until maxBoxes) {
                val box = boxes[min(bi, boxes.lastIndex)]
                var rSum = 0L; var gSum = 0L; var bSum = 0L; var pop = 0L
                for (idx in box.start until box.endExclusive) {
                    val c = colors[idx]
                    val w = counts[idx].toLong()
                    rSum += ((c ushr 10) and 0x1F) * w
                    gSum += ((c ushr 5) and 0x1F) * w
                    bSum += (c and 0x1F) * w
                    pop += w
                }
                val denom = max(1L, pop)
                palette[bi * 3] = (((rSum * 255L) / (denom * 31L)).coerceIn(0L, 255L)).toByte()
                palette[bi * 3 + 1] = (((gSum * 255L) / (denom * 31L)).coerceIn(0L, 255L)).toByte()
                palette[bi * 3 + 2] = (((bSum * 255L) / (denom * 31L)).coerceIn(0L, 255L)).toByte()
            }
            return palette
        }
    }
}

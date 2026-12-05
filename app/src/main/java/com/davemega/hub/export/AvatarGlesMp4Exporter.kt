package com.davemega.hub.export

import android.content.Context
import android.media.Image
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaMuxer
import android.os.SystemClock
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.coroutines.resume
import kotlin.math.max
import kotlin.math.roundToInt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext

/**
 * Hardware-accelerated H.264 (`video/avc`) MP4 exporter for the native [AvatarForgeSurfaceView]
 * GLES studio renderer.
 *
 * Streams offscreen MSAA + ACES frames directly from the GLES render thread, composites any
 * selected [PhotoBoothBackdrop], converts to BT.601 `YUV_420_888` via `MediaCodec.getInputImage`,
 * and muxes into an MP4 with deterministic frame timestamps.
 */
object AvatarGlesMp4Exporter {

    private const val DEQUEUE_TIMEOUT_US = 15_000L
    private const val EOS_DEADLINE_MS = 12_000L

    suspend fun recordTurntableMp4(
        context: Context,
        surfaceView: AvatarForgeSurfaceView,
        aspect: PhotoBoothAspectPreset,
        backdrop: PhotoBoothBackdrop,
        sweep: TurntableSweepPreset = TurntableSweepPreset.ORBIT_360,
        fps: Int = 24,
        saveToGallery: Boolean = true,
        onProgress: (Float) -> Unit = {},
    ): ExportArtifact {
        val width = aspect.videoWidth and -2
        val height = aspect.videoHeight and -2
        val safeFps = fps.coerceIn(12, 30)
        val totalFrames = max(12, (sweep.durationSec * safeFps).roundToInt())

        // H.264 MP4 has no alpha channel; if Transparent Cutout is selected, composite onto Obsidian Cyber.
        val effectiveBackdrop = if (backdrop == PhotoBoothBackdrop.TRANSPARENT_CUTOUT) {
            PhotoBoothBackdrop.OBSIDIAN_CYBER
        } else {
            backdrop
        }

        val outDir = PhotoBoothComposer.exportDirectory(context, "videos")
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val tag = effectiveBackdrop.name.lowercase(Locale.US)
        val outFile = File(outDir, "avatar_turntable_${tag}_${width}x${height}_$stamp.mp4")

        val bgPixels = if (effectiveBackdrop.usesCutoutPass) {
            withContext(Dispatchers.Default) {
                PhotoBoothComposer.generateBackdropPixels(width, height, effectiveBackdrop)
            }
        } else null
        val compositeScratch = if (bgPixels != null) IntArray(width * height) else null

        return withContext(Dispatchers.IO) {
            var codec: MediaCodec? = null
            var muxer: MediaMuxer? = null
            var muxerStarted = false
            var trackIndex = -1
            var finalized = false

            try {
                if (outFile.exists()) outFile.delete()
                val activeMuxer = MediaMuxer(outFile.absolutePath, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
                muxer = activeMuxer

                val bitrate = (width.toLong() * height.toLong() * safeFps.toLong() / 5L)
                    .coerceIn(2_000_000L, 18_000_000L)
                    .toInt()
                val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
                    setInteger(
                        MediaFormat.KEY_COLOR_FORMAT,
                        MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Flexible
                    )
                    setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
                    setInteger(MediaFormat.KEY_FRAME_RATE, safeFps)
                    setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
                }

                val activeCodec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
                codec = activeCodec
                activeCodec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                activeCodec.start()

                val bufferInfo = MediaCodec.BufferInfo()

                fun drainEncoder(endOfStream: Boolean) {
                    val deadline = SystemClock.elapsedRealtime() + EOS_DEADLINE_MS
                    while (true) {
                        val outIdx = activeCodec.dequeueOutputBuffer(bufferInfo, if (endOfStream) DEQUEUE_TIMEOUT_US else 0L)
                        if (outIdx == MediaCodec.INFO_TRY_AGAIN_LATER) {
                            if (!endOfStream || SystemClock.elapsedRealtime() >= deadline) break
                        } else if (outIdx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                            if (!muxerStarted) {
                                trackIndex = activeMuxer.addTrack(activeCodec.outputFormat)
                                activeMuxer.start()
                                muxerStarted = true
                            }
                        } else if (outIdx >= 0) {
                            val outBuf = activeCodec.getOutputBuffer(outIdx)
                            if (outBuf != null &&
                                (bufferInfo.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0 &&
                                bufferInfo.size > 0
                            ) {
                                if (!muxerStarted) {
                                    trackIndex = activeMuxer.addTrack(activeCodec.outputFormat)
                                    activeMuxer.start()
                                    muxerStarted = true
                                }
                                outBuf.position(bufferInfo.offset)
                                outBuf.limit(bufferInfo.offset + bufferInfo.size)
                                activeMuxer.writeSampleData(trackIndex, outBuf, bufferInfo)
                            }
                            val isEos = (bufferInfo.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0
                            activeCodec.releaseOutputBuffer(outIdx, false)
                            if (isEos) break
                        }
                    }
                }

                var encodeFailure: Throwable? = null
                val captureOutcome = suspendCancellableCoroutine<Result<Int>> { cont ->
                    surfaceView.captureTurntableFrames(
                        width = width,
                        height = height,
                        frameCount = totalFrames,
                        totalYawDegrees = sweep.yawDegrees,
                        fps = safeFps,
                        transparentCutout = effectiveBackdrop.usesCutoutPass,
                        onBeforeFrame = if (sweep == TurntableSweepPreset.VAMPIRE_AWAKENING) {
                            { frameIdx, count ->
                                val progress = frameIdx.toFloat() / max(1, count - 1).toFloat()
                                surfaceView.setCustomFaceWeights(VampireAwakeningTimeline.weightsAt(progress))
                            }
                        } else null,
                        onFrame = { frameIdx, rawArgb ->
                            try {
                                val framePixels = if (bgPixels != null && compositeScratch != null) {
                                    PhotoBoothComposer.compositeOverBackdrop(rawArgb, bgPixels, compositeScratch)
                                } else {
                                    rawArgb
                                }
                                val ptsUs = (frameIdx.toLong() * 1_000_000L) / safeFps.toLong()
                                submitArgbFrameToEncoder(activeCodec, framePixels, width, height, ptsUs) {
                                    drainEncoder(endOfStream = false)
                                }
                                drainEncoder(endOfStream = false)
                                onProgress((frameIdx + 1).toFloat() / totalFrames.toFloat() * 0.92f)
                                true
                            } catch (t: Throwable) {
                                encodeFailure = t
                                false
                            }
                        },
                        onComplete = { res ->
                            if (cont.isActive) cont.resume(res)
                        }
                    )
                }

                encodeFailure?.let { throw it }
                captureOutcome.getOrThrow()

                // Signal End-Of-Stream input buffer
                val eosDeadline = SystemClock.elapsedRealtime() + EOS_DEADLINE_MS
                while (SystemClock.elapsedRealtime() < eosDeadline) {
                    val inIdx = activeCodec.dequeueInputBuffer(DEQUEUE_TIMEOUT_US)
                    if (inIdx >= 0) {
                        val eosPtsUs = (totalFrames.toLong() * 1_000_000L) / safeFps.toLong()
                        activeCodec.queueInputBuffer(
                            inIdx, 0, 0, eosPtsUs, MediaCodec.BUFFER_FLAG_END_OF_STREAM
                        )
                        break
                    }
                    drainEncoder(endOfStream = false)
                }

                drainEncoder(endOfStream = true)
                onProgress(1f)

                if (!muxerStarted) {
                    throw IllegalStateException("H.264 encoder produced no muxable frames.")
                }
                activeMuxer.stop()
                finalized = true
            } finally {
                runCatching { codec?.stop() }
                runCatching { codec?.release() }
                if (!finalized) {
                    runCatching { if (muxerStarted) muxer?.stop() }
                }
                runCatching { muxer?.release() }
                if (!finalized && outFile.exists()) {
                    outFile.delete()
                }
            }

            val galleryUri = if (saveToGallery) {
                runCatching {
                    PhotoBoothComposer.saveFileToMediaStore(
                        context = context,
                        sourceFile = outFile,
                        displayName = outFile.name,
                        mimeType = "video/mp4",
                        isVideo = true,
                    )
                }.getOrNull()
            } else null

            ExportArtifact(
                file = outFile,
                galleryUri = galleryUri,
                mimeType = "video/mp4",
                width = width,
                height = height,
                summary = "${aspect.badge} ${effectiveBackdrop.label} MP4 (${width}×${height} · ${sweep.label})",
            )
        }
    }

    private fun submitArgbFrameToEncoder(
        codec: MediaCodec,
        argb: IntArray,
        width: Int,
        height: Int,
        ptsUs: Long,
        onWaitDrain: () -> Unit,
    ) {
        val deadline = SystemClock.elapsedRealtime() + EOS_DEADLINE_MS
        var inputIdx = -1
        while (SystemClock.elapsedRealtime() < deadline) {
            inputIdx = codec.dequeueInputBuffer(DEQUEUE_TIMEOUT_US)
            if (inputIdx >= 0) break
            onWaitDrain()
        }
        if (inputIdx < 0) {
            throw IllegalStateException("Timed out waiting for H.264 encoder input buffer.")
        }

        val image: Image = codec.getInputImage(inputIdx)
            ?: throw IllegalStateException("Encoder did not provide YUV_420_888 input Image.")
        try {
            fillYuv420ImageFromArgb(image, argb, width, height)
        } finally {
            image.close()
        }
        val queuedBytes = codec.getInputBuffer(inputIdx)?.capacity() ?: ((width * height * 3) / 2)
        codec.queueInputBuffer(inputIdx, 0, queuedBytes, ptsUs, 0)
    }

    /** Writes BT.601 studio-swing YUV 4:2:0 planes respecting arbitrary OEM rowStride/pixelStride. */
    private fun fillYuv420ImageFromArgb(image: Image, argb: IntArray, width: Int, height: Int) {
        val planes = image.planes
        val yBuf = planes[0].buffer
        val yRowStride = planes[0].rowStride
        val yPixStride = planes[0].pixelStride

        val uBuf = planes[1].buffer
        val uRowStride = planes[1].rowStride
        val uPixStride = planes[1].pixelStride

        val vBuf = planes[2].buffer
        val vRowStride = planes[2].rowStride
        val vPixStride = planes[2].pixelStride

        // Luma plane
        for (y in 0 until height) {
            val srcRow = y * width
            val dstRow = y * yRowStride
            for (x in 0 until width) {
                val px = argb[srcRow + x]
                val r = (px ushr 16) and 0xFF
                val g = (px ushr 8) and 0xFF
                val b = px and 0xFF
                val luma = (((66 * r + 129 * g + 25 * b + 128) shr 8) + 16).coerceIn(16, 235)
                yBuf.put(dstRow + x * yPixStride, luma.toByte())
            }
        }

        // 2x2 box-sampled Chroma planes
        val halfW = width / 2
        val halfH = height / 2
        for (cy in 0 until halfH) {
            val y0 = cy * 2
            val row0 = y0 * width
            val row1 = (y0 + 1) * width
            val uRow = cy * uRowStride
            val vRow = cy * vRowStride
            for (cx in 0 until halfW) {
                val x0 = cx * 2
                val p00 = argb[row0 + x0]
                val p01 = argb[row0 + x0 + 1]
                val p10 = argb[row1 + x0]
                val p11 = argb[row1 + x0 + 1]

                val r = (((p00 ushr 16) and 0xFF) + ((p01 ushr 16) and 0xFF) + ((p10 ushr 16) and 0xFF) + ((p11 ushr 16) and 0xFF) + 2) shr 2
                val g = (((p00 ushr 8) and 0xFF) + ((p01 ushr 8) and 0xFF) + ((p10 ushr 8) and 0xFF) + ((p11 ushr 8) and 0xFF) + 2) shr 2
                val b = ((p00 and 0xFF) + (p01 and 0xFF) + (p10 and 0xFF) + (p11 and 0xFF) + 2) shr 2

                val u = (((-38 * r - 74 * g + 112 * b + 128) shr 8) + 128).coerceIn(16, 240)
                val v = (((112 * r - 94 * g - 18 * b + 128) shr 8) + 128).coerceIn(16, 240)

                uBuf.put(uRow + cx * uPixStride, u.toByte())
                vBuf.put(vRow + cx * vPixStride, v.toByte())
            }
        }
    }
}

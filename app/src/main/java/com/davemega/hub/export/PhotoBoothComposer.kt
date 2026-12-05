package com.davemega.hub.export

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import androidx.core.content.FileProvider
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import com.davemega.hub.avatarforge.animation.ExpressionPresets
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.coroutines.resume
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext

/** Social & studio aspect ratio presets (all dimensions strictly even for H.264 MediaCodec). */
enum class PhotoBoothAspectPreset(
    val label: String,
    val badge: String,
    val photoWidth: Int,
    val photoHeight: Int,
    val videoWidth: Int,
    val videoHeight: Int,
    val gifWidth: Int,
    val gifHeight: Int,
) {
    SQUARE_1_1("Square", "1:1", 1080, 1080, 720, 720, 440, 440),
    PORTRAIT_4_5("Portrait", "4:5", 1080, 1350, 720, 900, 400, 500),
    STORY_9_16("Story / Reels", "9:16", 1080, 1920, 720, 1280, 360, 640),
    CINEMA_16_9("Widescreen", "16:9", 1920, 1080, 1280, 720, 600, 338),
}

/** Studio photo-booth & turntable video/GIF backdrops. */
enum class PhotoBoothBackdrop(
    val label: String,
    val usesCutoutPass: Boolean,
    val preservesAlpha: Boolean,
    val previewTopArgb: Int,
    val previewBottomArgb: Int,
) {
    TRANSPARENT_CUTOUT(
        label = "Transparent Cutout",
        usesCutoutPass = true,
        preservesAlpha = true,
        previewTopArgb = 0xFF2B313C.toInt(),
        previewBottomArgb = 0xFF1A1E26.toInt(),
    ),
    STUDIO_STAGE(
        label = "3D Studio Floor",
        usesCutoutPass = false,
        preservesAlpha = false,
        previewTopArgb = 0xFF141923.toInt(),
        previewBottomArgb = 0xFF090C12.toInt(),
    ),
    OBSIDIAN_CYBER(
        label = "Obsidian Cyber",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFF122338.toInt(),
        previewBottomArgb = 0xFF070A12.toInt(),
    ),
    PURE_WHITE(
        label = "Pure White",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFFFAFAFC.toInt(),
        previewBottomArgb = 0xFFE4E7EE.toInt(),
    ),
    SUNSET_WARM(
        label = "Golden Sunset",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFFFF9A5A.toInt(),
        previewBottomArgb = 0xFF3A1C4A.toInt(),
    ),
    SYNTHWAVE_GRID(
        label = "Neon Grid",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFF180B2E.toInt(),
        previewBottomArgb = 0xFF071B2E.toInt(),
    ),
    BLOOD_MOON(
        label = "Blood Moon Gothic",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFF5A0A14.toInt(),
        previewBottomArgb = 0xFF0A040A.toInt(),
    ),
    CRIMSON_VELVET(
        label = "Crimson Velvet",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFF3A0712.toInt(),
        previewBottomArgb = 0xFF080205.toInt(),
    ),
    CHROMA_GREEN(
        label = "Chroma Green",
        usesCutoutPass = true,
        preservesAlpha = false,
        previewTopArgb = 0xFF00B140.toInt(),
        previewBottomArgb = 0xFF00B140.toInt(),
    ),
}

enum class TurntableSweepPreset(
    val label: String,
    val yawDegrees: Float,
    val durationSec: Float,
) {
    ORBIT_360("360° Orbit", 360f, 4.0f),
    ORBIT_720("720° Showcase", 720f, 6.0f),
    POSE_CLIP("Front Motion / Speech", 0f, 3.5f),
    VAMPIRE_AWAKENING("Vampire Awakening", 36f, 4.5f),
}

/**
 * Deterministic calm-to-feral facial transformation timeline for the 4.5-second Vampire Awakening
 * showcase reel (MP4 / Animated GIF) and live Studio transformation preview.
 *
 * - `0.00..0.28`: Calm poised `Dark Smirk` (`rage = 0.0`, natural eyes)
 * - `0.28..0.44`: Smooth cubic ignition into `Vampire Rage` (`0.0 -> 1.0`: HDR crimson eyes ignite,
 *                 sclera darkens, pale pallor + blood tears emerge, all 4 fangs bare)
 * - `0.44..0.84`: Peak feral `Vampire Rage` held (`rage = 1.0`)
 * - `0.84..1.00`: Smooth cool-down back to `Dark Smirk` for seamless GIF looping
 */
object VampireAwakeningTimeline {
    fun rageFactorAt(progress01: Float): Float {
        val p = progress01.coerceIn(0f, 1f)
        return when {
            p <= 0.28f -> 0f
            p < 0.44f -> smoothstep((p - 0.28f) / 0.16f)
            p <= 0.84f -> 1f
            else -> 1f - smoothstep((p - 0.84f) / 0.16f)
        }
    }

    fun weightsAt(progress01: Float): Map<String, Float> {
        val rage = rageFactorAt(progress01)
        val calmWeight = (1f - rage) * 0.65f
        val out = LinkedHashMap<String, Float>()
        for ((k, v) in ExpressionPresets.SMIRK.weights) {
            val w = (v * calmWeight).coerceIn(0f, 1f)
            if (w > 0.001f) out[k] = w
        }
        for ((k, v) in ExpressionPresets.VAMPIRE_RAGE.weights) {
            val blended = ((out[k] ?: 0f) + v * rage).coerceIn(0f, 1f)
            if (blended > 0.001f) out[k] = blended
        }
        return out
    }

    private fun smoothstep(t: Float): Float {
        val x = t.coerceIn(0f, 1f)
        return x * x * (3f - 2f * x)
    }
}

data class ExportArtifact(
    val file: File,
    val galleryUri: Uri?,
    val mimeType: String,
    val width: Int,
    val height: Int,
    val summary: String,
)

/**
 * Pure-Kotlin backdrop synthesizer, alpha-over cutout compositor, and Gallery/Share publisher
 * for AvatarForge Photo-Booth PNGs, looping GIF89a stickers, and H.264 turntable MP4s.
 */
object PhotoBoothComposer {

    /** Generates an `ARGB_8888` pixel buffer of size `width * height` for [backdrop]. */
    fun generateBackdropPixels(width: Int, height: Int, backdrop: PhotoBoothBackdrop): IntArray {
        val out = IntArray(width * height)
        if (backdrop == PhotoBoothBackdrop.TRANSPARENT_CUTOUT) {
            return out // all 0x00000000 transparent
        }
        if (backdrop == PhotoBoothBackdrop.CHROMA_GREEN) {
            out.fill(0xFF00B140.toInt())
            return out
        }

        val invW = 1f / max(1, width - 1).toFloat()
        val invH = 1f / max(1, height - 1).toFloat()

        for (y in 0 until height) {
            val v = y * invH
            val rowOffset = y * width
            for (x in 0 until width) {
                val u = x * invW
                val dx = (u - 0.5f) * 2f
                val dy = (v - 0.44f) * 2f
                val rad = min(1.4f, sqrt(dx * dx + dy * dy))

                val argb = when (backdrop) {
                    PhotoBoothBackdrop.OBSIDIAN_CYBER -> {
                        val glow = (1f - (rad / 1.15f)).coerceIn(0f, 1f)
                        val r = (10f + 16f * (1f - v) + 22f * glow * glow).toInt().coerceIn(0, 255)
                        val g = (14f + 28f * (1f - v) + 64f * glow * glow).toInt().coerceIn(0, 255)
                        val b = (24f + 46f * (1f - v) + 98f * glow * glow).toInt().coerceIn(0, 255)
                        packOpaque(r, g, b)
                    }
                    PhotoBoothBackdrop.PURE_WHITE -> {
                        val cyc = (1f - 0.10f * v * v - 0.05f * rad * rad).coerceIn(0.84f, 1f)
                        val floorShadow = if (v > 0.78f) {
                            val fx = dx / 0.46f
                            val fy = (v - 0.86f) / 0.06f
                            val d = hypot(fx, fy)
                            (1f - 0.11f * (1f - d).coerceIn(0f, 1f))
                        } else 1f
                        val c = (252f * cyc * floorShadow).toInt().coerceIn(200, 255)
                        packOpaque(c, c, min(255, c + 2))
                    }
                    PhotoBoothBackdrop.SUNSET_WARM -> {
                        val sunDist = hypot((u - 0.5f) * 1.6f, (v - 0.36f) * 1.6f)
                        val sun = (1f - sunDist).coerceIn(0f, 1f)
                        val r = lerpInt(255, 58, v) + (38f * sun * sun).toInt()
                        val g = lerpInt(152, 28, v) + (28f * sun * sun).toInt()
                        val b = lerpInt(92, 78, v)
                        packOpaque(r.coerceIn(0, 255), g.coerceIn(0, 255), b.coerceIn(0, 255))
                    }
                    PhotoBoothBackdrop.SYNTHWAVE_GRID -> {
                        val horizon = 0.62f
                        if (v <= horizon) {
                            val t = (v / horizon).coerceIn(0f, 1f)
                            val sun = (1f - hypot((u - 0.5f) * 2.4f, (v - 0.48f) * 2.8f)).coerceIn(0f, 1f)
                            val r = lerpInt(16, 62, t) + (175f * sun * sun).toInt()
                            val g = lerpInt(10, 22, t) + (45f * sun * sun).toInt()
                            val b = lerpInt(38, 88, t) + (95f * sun).toInt()
                            packOpaque(r.coerceIn(0, 255), g.coerceIn(0, 255), b.coerceIn(0, 255))
                        } else {
                            val depth = ((v - horizon) / (1f - horizon)).coerceIn(0.005f, 1f)
                            val z = 1f / depth
                            val wx = (u - 0.5f) * z * 3.2f
                            val lineX = abs(wx - kotlin.math.round(wx))
                            val lineZ = abs((z * 1.4f) - kotlin.math.round(z * 1.4f))
                            val gridMask = max(
                                (1f - lineX / (0.06f + depth * 0.04f)).coerceIn(0f, 1f),
                                (1f - lineZ / 0.07f).coerceIn(0f, 1f)
                            ) * (1f - 0.25f * (1f - depth))
                            val r = (14f + 36f * gridMask).toInt().coerceIn(0, 255)
                            val g = (14f + 210f * gridMask).toInt().coerceIn(0, 255)
                            val b = (34f + 225f * gridMask).toInt().coerceIn(0, 255)
                            packOpaque(r, g, b)
                        }
                    }
                    PhotoBoothBackdrop.BLOOD_MOON -> {
                        val aspectScale = width.toFloat() / max(1, height).toFloat()
                        val mdx = (u - 0.5f) * aspectScale
                        val mdy = v - 0.28f
                        val moonDist = hypot(mdx, mdy)
                        val moonDisk = (1f - ((moonDist - 0.16f) / 0.025f)).coerceIn(0f, 1f)
                        val halo = (1f - (moonDist / 0.68f)).coerceIn(0f, 1f)
                        val mist = ((v - 0.56f) / 0.44f).coerceIn(0f, 1f)
                        val r = (9f + 18f * (1f - v) + 92f * halo * halo + 128f * moonDisk + 24f * mist * (1f - abs(dx) * 0.5f)).toInt()
                        val g = (4f + 5f * (1f - v) + 12f * halo * halo + 22f * moonDisk + 6f * mist).toInt()
                        val b = (11f + 12f * (1f - v) + 18f * halo * halo + 18f * moonDisk + 14f * mist).toInt()
                        packOpaque(r.coerceIn(0, 255), g.coerceIn(0, 255), b.coerceIn(0, 255))
                    }
                    PhotoBoothBackdrop.CRIMSON_VELVET -> {
                        val spot = (1f - (rad / 1.18f)).coerceIn(0f, 1f)
                        val r = (8f + 14f * (1f - v) + 64f * spot * spot).toInt()
                        val g = (2f + 4f * (1f - v) + 10f * spot * spot).toInt()
                        val b = (5f + 8f * (1f - v) + 18f * spot * spot).toInt()
                        packOpaque(r.coerceIn(0, 255), g.coerceIn(0, 255), b.coerceIn(0, 255))
                    }
                    else -> packOpaque(14, 18, 26)
                }
                out[rowOffset + x] = argb
            }
        }
        return out
    }

    /**
     * Composites straight-alpha `ARGB_8888` foreground [fgArgb] over [bgArgb] into [outArgb].
     * Reuses [outArgb] in-place with zero allocations so multi-frame GIF/MP4 encoding stays fast.
     */
    fun compositeOverBackdrop(fgArgb: IntArray, bgArgb: IntArray, outArgb: IntArray = IntArray(fgArgb.size)): IntArray {
        val n = min(fgArgb.size, min(bgArgb.size, outArgb.size))
        for (i in 0 until n) {
            val fg = fgArgb[i]
            val a = fg ushr 24
            if (a >= 254) {
                outArgb[i] = fg or -0x1000000
            } else if (a <= 1) {
                outArgb[i] = bgArgb[i]
            } else {
                val bg = bgArgb[i]
                val invA = 255 - a
                val r = (((fg ushr 16) and 0xFF) * a + ((bg ushr 16) and 0xFF) * invA + 127) / 255
                val g = (((fg ushr 8) and 0xFF) * a + ((bg ushr 8) and 0xFF) * invA + 127) / 255
                val b = ((fg and 0xFF) * a + (bg and 0xFF) * invA + 127) / 255
                outArgb[i] = packOpaque(r, g, b)
            }
        }
        return outArgb
    }

    /** Captures a high-resolution Photo-Booth PNG (transparent cutout or custom studio backdrop). */
    suspend fun capturePhotoBoothPng(
        context: Context,
        surfaceView: AvatarForgeSurfaceView,
        aspect: PhotoBoothAspectPreset,
        backdrop: PhotoBoothBackdrop,
        saveToGallery: Boolean = true,
    ): ExportArtifact {
        val w = aspect.photoWidth
        val h = aspect.photoHeight
        val rawBitmap = suspendCancellableCoroutine<Bitmap> { cont ->
            surfaceView.captureOffscreenBitmap(
                width = w,
                height = h,
                transparentCutout = backdrop.usesCutoutPass,
            ) { res ->
                if (cont.isActive) {
                    res.fold(
                        onSuccess = { cont.resume(it) },
                        onFailure = { cont.cancel(it) }
                    )
                } else {
                    res.getOrNull()?.recycle()
                }
            }
        }

        return withContext(Dispatchers.IO) {
            val finalBitmap = if (backdrop.usesCutoutPass && !backdrop.preservesAlpha) {
                val fg = IntArray(w * h)
                rawBitmap.getPixels(fg, 0, w, 0, 0, w, h)
                rawBitmap.recycle()
                val bg = generateBackdropPixels(w, h, backdrop)
                val merged = compositeOverBackdrop(fg, bg, fg)
                Bitmap.createBitmap(merged, w, h, Bitmap.Config.ARGB_8888)
            } else {
                rawBitmap
            }

            try {
                val outDir = exportDirectory(context, "snapshots")
                val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
                val suffix = if (backdrop.preservesAlpha) "cutout" else backdrop.name.lowercase(Locale.US)
                val outFile = File(outDir, "avatar_${suffix}_${w}x${h}_$stamp.png")
                FileOutputStream(outFile).use { stream ->
                    if (!finalBitmap.compress(Bitmap.CompressFormat.PNG, 100, stream)) {
                        throw IllegalStateException("PNG compression failed.")
                    }
                }
                val galleryUri = if (saveToGallery) {
                    runCatching {
                        saveFileToMediaStore(
                            context = context,
                            sourceFile = outFile,
                            displayName = outFile.name,
                            mimeType = "image/png",
                            isVideo = false,
                        )
                    }.getOrNull()
                } else null
                ExportArtifact(
                    file = outFile,
                    galleryUri = galleryUri,
                    mimeType = "image/png",
                    width = w,
                    height = h,
                    summary = "${aspect.badge} ${backdrop.label} PNG (${w}×${h})",
                )
            } finally {
                finalBitmap.recycle()
            }
        }
    }

    fun exportDirectory(context: Context, subfolder: String): File {
        val dir = context.getExternalFilesDir(subfolder) ?: File(File(context.filesDir, "exports"), subfolder)
        dir.mkdirs()
        return dir
    }

    /** Copies an exported PNG/GIF/MP4 into Android's public Gallery (`Pictures/AvatarForge` or `Movies/AvatarForge`). */
    fun saveFileToMediaStore(
        context: Context,
        sourceFile: File,
        displayName: String,
        mimeType: String,
        isVideo: Boolean,
    ): Uri? {
        val resolver = context.contentResolver
        val collection = if (isVideo) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
            } else {
                MediaStore.Video.Media.EXTERNAL_CONTENT_URI
            }
        } else {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
            } else {
                MediaStore.Images.Media.EXTERNAL_CONTENT_URI
            }
        }

        val values = ContentValues().apply {
            put(MediaStore.MediaColumns.DISPLAY_NAME, displayName)
            put(MediaStore.MediaColumns.MIME_TYPE, mimeType)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val root = if (isVideo) Environment.DIRECTORY_MOVIES else Environment.DIRECTORY_PICTURES
                put(MediaStore.MediaColumns.RELATIVE_PATH, "$root/AvatarForge")
                put(MediaStore.MediaColumns.IS_PENDING, 1)
            }
        }

        val uri = resolver.insert(collection, values) ?: return null
        return try {
            resolver.openOutputStream(uri)?.use { out ->
                sourceFile.inputStream().use { input -> input.copyTo(out) }
            } ?: throw IllegalStateException("MediaStore returned null output stream.")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val ready = ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }
                resolver.update(uri, ready, null, null)
            }
            uri
        } catch (t: Throwable) {
            runCatching { resolver.delete(uri, null, null) }
            null
        }
    }

    /** Launches Android's share sheet for an exported PNG, GIF, MP4, or Pose JSON. */
    fun shareMediaFile(context: Context, file: File, mimeType: String, chooserTitle: String) {
        val authority = "${context.packageName}.fileprovider"
        val contentUri = FileProvider.getUriForFile(context, authority, file)
        val sendIntent = Intent(Intent.ACTION_SEND).apply {
            type = mimeType
            putExtra(Intent.EXTRA_STREAM, contentUri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        val chooser = Intent.createChooser(sendIntent, chooserTitle).apply {
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        context.startActivity(chooser)
    }

    private fun packOpaque(r: Int, g: Int, b: Int): Int =
        (-0x1000000) or ((r and 0xFF) shl 16) or ((g and 0xFF) shl 8) or (b and 0xFF)

    private fun lerpInt(a: Int, b: Int, t: Float): Int =
        (a + (b - a) * t.coerceIn(0f, 1f)).toInt()
}

package com.davemega.hub

import android.content.Context
import java.io.File

/**
 * Bundled sample-model selection, shared by every surface that falls back to a bundled GLB.
 *
 * The owner supplies the Elenith likeness out-of-band (it is a large, freshly generated
 * AI model that does not always belong in git history). If the build ships
 * `app/src/main/assets/models/elenith.glb`, every surface that would otherwise open the
 * legacy `models/female.glb` bundled sample opens Elenith instead. If the asset is absent
 * the behaviour is exactly what it was before: the legacy bundled sample (or the
 * procedural AvatarForge avatar) is shown and the copy helpers return null.
 */
object BundledSampleModel {
    const val ELENITH_ASSET = "models/elenith.glb"
    const val LEGACY_ASSET = "models/female.glb"

    fun pickBundledSampleAsset(assetExists: (String) -> Boolean): String =
        if (assetExists(ELENITH_ASSET)) ELENITH_ASSET else LEGACY_ASSET

    fun pickBundledSampleLabel(assetExists: (String) -> Boolean): String =
        if (assetExists(ELENITH_ASSET)) "Elenith (bundled)" else "Built-in sample model"

    fun hasAsset(context: Context, path: String): Boolean =
        runCatching {
            context.assets.open(path).use { }
            true
        }.getOrDefault(false)

    fun pickBundledSampleAsset(context: Context): String =
        pickBundledSampleAsset { hasAsset(context, it) }

    fun pickBundledSampleLabel(context: Context): String =
        pickBundledSampleLabel { hasAsset(context, it) }

    /** Name of the extracted copy placed in `files/avatars/`. */
    fun extractedNameFor(assetPath: String): String =
        File(assetPath).name.removeSuffix(".glb") + "-bundled.glb"

    /**
     * Copies the bundled sample into app-private `files/avatars/` so the file-based GLB
     * consumers (Talking Stage, Studio import path) can open it without an SAF picker.
     * Returns null when the picked asset cannot be read (e.g. asset absent and legacy copy missing).
     */
    fun ensureSampleExtracted(context: Context): File? {
        val asset = pickBundledSampleAsset(context)
        val outDir = File(context.filesDir, "avatars").apply { mkdirs() }
        val out = File(outDir, extractedNameFor(asset))
        if (out.isFile && out.length() > 0L) return out
        return runCatching {
            context.assets.open(asset).use { input ->
                out.outputStream().use { output -> input.copyTo(output, 256 * 1024) }
            }
            out
        }.getOrElse {
            runCatching { out.delete() }
            null
        }
    }
}

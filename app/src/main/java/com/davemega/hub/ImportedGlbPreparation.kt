package com.davemega.hub

import com.davemega.hub.avatarforge.GlbValidator
import java.io.File

/**
 * The step between "the file was copied and is a valid GLB" and "the file is the current avatar":
 * a model whose textures would not fit in memory is replaced by a copy with smaller ones.
 *
 * The copy is what the app keeps and what both previews open, so the cost is paid once, at import.
 * The file the user picked is not touched. An avatar this app generated is never rewritten.
 */
internal object ImportedGlbPreparation {
    /** [file] is the file to keep; [note] says what was done, in words for the status line. */
    class Result(val file: File, val note: String?)

    fun fitTextures(
        source: File,
        scaler: GlbTextureBudget.Scaler,
        budgetBytes: Long = GlbTextureBudget.MAX_DECODED_TEXTURE_BYTES,
        onProgress: (String) -> Unit = {}
    ): Result {
        if (GlbPreviewRouting.isAvatarForgeExport(GlbPreviewRouting.summarize(source))) return Result(source, null)

        var working = source
        var showcaseNote: String? = null
        val showcaseOut = File(source.parentFile, source.name + ".single")
        onProgress("Inspecting GLB scene…")
        val showcaseSummary = GlbShowcaseConverter.convertIfShowcase(source, showcaseOut)
        if (showcaseSummary != null && showcaseOut.isFile) {
            val validShowcase = runCatching {
                GlbValidator.validate(showcaseOut)
                true
            }.getOrDefault(false)
            if (validShowcase) {
                source.delete()
                working = showcaseOut
                showcaseNote = "split ${showcaseSummary.sourceSkins}-figure showcase into 1 figure with ${showcaseSummary.clipCount} clips"
            } else {
                showcaseOut.delete()
            }
        } else {
            showcaseOut.delete()
        }

        val images = GlbTextureBudget.inspect(working) ?: return Result(working, showcaseNote)
        val plan = GlbTextureBudget.plan(images, budgetBytes)
        if (!plan.needsRewrite) return Result(working, showcaseNote)

        val megabyte = 1024L * 1024L
        onProgress("Reducing ${plan.divisors.size} textures: they need ${plan.decodedBefore / megabyte} MB decoded…")
        val target = File(working.parentFile, working.name + ".fit")
        val rewritten = try {
            GlbTextureBudget.rewrite(working, target, plan, scaler) && target.isFile && run {
                GlbValidator.validate(target)
                true
            }
        } catch (_: Exception) {
            false
        } catch (_: OutOfMemoryError) {
            false
        }
        if (!rewritten) {
            target.delete()
            val texWarn = "its textures need ${plan.decodedBefore / megabyte} MB decoded and could not be reduced"
            return Result(working, listOfNotNull(showcaseNote, texWarn).joinToString("; "))
        }
        // Report what the rewritten file really holds, not what was planned.
        val after = GlbTextureBudget.inspect(target)?.sumOf { it.decodedBytes } ?: plan.decodedAfter
        working.delete()
        val texNote = "${plan.divisors.size} of ${plan.images.size} textures reduced to at most ${plan.sideLimit} pixels a side " +
            "(${plan.decodedBefore / megabyte} MB decoded before, ${after / megabyte} MB after)"
        return Result(
            target,
            listOfNotNull(showcaseNote, texNote).joinToString("; ")
        )
    }
}

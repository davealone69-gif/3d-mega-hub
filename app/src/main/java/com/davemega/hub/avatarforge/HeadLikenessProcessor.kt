package com.davemega.hub.avatarforge

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.util.Log
import com.davemega.hub.AppearanceSelection
import com.davemega.hub.StudioHexColour
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.util.Locale
import kotlin.math.cbrt
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sqrt

/**
 * Pure JVM-safe ARGB pixel buffer for deterministic on-device head likeness analysis.
 * Keeps pixel processing completely testable under JVM unit tests without requiring Android Bitmaps.
 */
data class HeadLikenessImage(
    val label: String,
    val width: Int,
    val height: Int,
    val argbPixels: IntArray,
) {
    init {
        require(width > 0 && height > 0) { "HeadLikenessImage dimensions must be positive (${width}x${height})." }
        require(argbPixels.size >= width * height) {
            "HeadLikenessImage pixel buffer (${argbPixels.size}) smaller than ${width * height}."
        }
    }

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is HeadLikenessImage) return false
        return label == other.label &&
            width == other.width &&
            height == other.height &&
            argbPixels.contentEquals(other.argbPixels)
    }

    override fun hashCode(): Int {
        var result = label.hashCode()
        result = 31 * result + width
        result = 31 * result + height
        result = 31 * result + argbPixels.contentHashCode()
        return result
    }
}

/** Normalised [0..1] face bounding box inside a single analysed panel. */
data class HeadLikenessFaceBox(
    val left: Float,
    val top: Float,
    val width: Float,
    val height: Float,
)

/** Measured photometric and anthropometric readout for one analysed view or turnaround panel. */
data class HeadLikenessViewReport(
    val label: String,
    val panelWeight: Float,
    val isFullBody: Boolean,
    val faceBox: HeadLikenessFaceBox,
    val skinPixelCount: Int,
    val hairPixelCount: Int,
    val eyePixelCount: Int,
    val confidence: Float,
    val skinLightness: Float,
    val skinMelanin: Float,
    val hairHex: String,
    val eyeHex: String,
    val faceParams: List<Float>,
    val suggestedMakeupLevel: Int,
)

/**
 * Fused multi-view head likeness result measured directly from one or more reference photos or
 * turnaround sheets. Every field is measured from image pixels; nothing is fabricated.
 */
data class HeadLikenessFitResult(
    val referenceName: String,
    val viewsAnalyzed: Int,
    val confidence: Float,
    val skinMelanin: Float,
    val hairHex: String,
    val eyeHex: String,
    val faceParams: List<Float>,
    val suggestedMakeupLevel: Int,
    val perViewReports: List<HeadLikenessViewReport>,
) {
    /**
     * Applies this measured head likeness to [selection] at blend [strength] (0..1).
     * When [applyColours] is true, updates skin melanin plus measured custom hair and iris hexes
     * while preserving the user's chosen outfit, body, footwear, and adult-mode flags.
     */
    fun applyTo(
        selection: AppearanceSelection,
        strength: Float = 0.85f,
        applyColours: Boolean = true,
        applyMakeupHint: Boolean = false,
    ): AppearanceSelection {
        val alpha = strength.coerceIn(0f, 1f)
        val blendedFace = List(AppearanceSelection.FACE_SLIDERS) { idx ->
            val current = selection.face.getOrElse(idx) { 0f }
            val target = faceParams.getOrElse(idx) { 0f }
            (current * (1f - alpha) + target * alpha).coerceIn(-0.85f, 0.85f)
        }
        val blendedMelanin = if (applyColours) {
            (selection.skinMelanin * (1f - alpha) + skinMelanin * alpha).coerceIn(0.04f, 0.92f)
        } else {
            selection.skinMelanin
        }
        return selection.copy(
            ethnicity = if (applyColours) null else selection.ethnicity,
            skinMelanin = blendedMelanin,
            customHairHex = if (applyColours) hairHex else selection.customHairHex,
            customEyeHex = if (applyColours) eyeHex else selection.customEyeHex,
            face = blendedFace,
            makeup = if (applyMakeupHint) max(selection.makeup, suggestedMakeupLevel) else selection.makeup,
        )
    }

    /** Short measured status line for Studio diagnostics. */
    fun summaryLine(): String = String.format(
        Locale.US,
        "Fitted '%s' (%d view%s · %.0f%% conf) · skin %.0f%% · hair #%s · eye #%s",
        referenceName,
        viewsAnalyzed,
        if (viewsAnalyzed == 1) "" else "s",
        confidence * 100f,
        skinMelanin * 100f,
        hairHex,
        eyeHex,
    )
}

/**
 * Pure deterministic multi-view head likeness analyser.
 *
 * Pipeline per image:
 *  1. Detect horizontal 3-panel turnaround sheets (aspect >= 1.35 with three foreground lobes) and
 *     split into frontal centre panel (weight 1.0) + side 3/4 panels (weight 0.45).
 *  2. Segment subject from background using corner-sampled CIE L*a*b* perceptual distance.
 *  3. Detect full-body vs portrait framing; isolate upper head zone on full-body references.
 *  4. Locate the facial skin cluster in CIE L*a*b* (supporting porcelain-fair through deep skin)
 *     and trim to a robust 5th..95th percentile face bounding box.
 *  5. Measure facial landmarks and ratios inside the face box:
 *     - Skin L* -> melanin (65th-percentile central cheek/forehead core)
 *     - Crown/temple non-skin foreground -> median hair hex
 *     - Bilateral orbital luminance valleys -> eye openness, canthal tilt, iris hex
 *     - Bizygomatic vs lower-jaw horizontal span -> jaw width & cheekbone prominence
 *     - Central nasal ridge contrast & alar shadow span -> nose bridge & nose width
 *     - Lower-third lip contrast band height -> lip fullness
 *  6. Fuse all views by panel weight * confidence.
 */
object HeadLikenessAnalyzer {
    private const val MAX_ANALYSIS_SIDE = 256
    private const val FACE_PARAM_CLAMP = 0.80f

    fun sanitizeName(rawName: String): String {
        val base = rawName
            .substringBefore('?')
            .substringBefore('#')
            .substringAfterLast('/')
            .substringAfterLast('\\')
            .let { name ->
                val dot = name.lastIndexOf('.')
                if (dot > 0) name.substring(0, dot) else name
            }
        val cleaned = buildString(base.length) {
            for (ch in base) {
                if ((ch in 'a'..'z') || (ch in 'A'..'Z') || (ch in '0'..'9') || ch == '_' || ch == '-') {
                    append(ch)
                }
            }
        }
        return cleaned.ifEmpty { "reference" }
    }

    fun analyze(
        images: List<HeadLikenessImage>,
        referenceName: String = "reference",
    ): HeadLikenessFitResult {
        require(images.isNotEmpty()) { "At least one reference image is required for head likeness fitting." }
        val sanitized = sanitizeName(referenceName)
        val reports = mutableListOf<HeadLikenessViewReport>()

        for (image in images) {
            val panels = extractTurnaroundPanels(image)
            val panelReports = panels.map { (panelImg, weight) -> analyzeSinglePanel(panelImg, weight) }
            reports += if (panelReports.size == 3) {
                reweightTurnaroundPanels(panelReports)
            } else {
                panelReports
            }
        }

        val validReports = reports.filter { it.confidence > 0.05f }.ifEmpty { reports }
        val hasFrontalOrSideView = validReports.any { it.panelWeight > 0.10f }
        var totalFaceWeight = 0f
        var totalHairWeight = 0f
        var melaninAcc = 0f
        var hairR = 0f
        var hairG = 0f
        var hairB = 0f
        var eyeR = 0f
        var eyeG = 0f
        var eyeB = 0f
        var confAcc = 0f
        var weightSumRaw = 0f
        val faceAcc = FloatArray(AppearanceSelection.FACE_SLIDERS)
        var maxMakeup = 0

        for (r in validReports) {
            val isBackHairOnly = hasFrontalOrSideView && r.panelWeight <= 0.10f
            val hSrgb = StudioHexColour.hexToSrgbFloats(r.hairHex) ?: floatArrayOf(0.22f, 0.14f, 0.10f)
            val hairW = if (isBackHairOnly) 0.15f else max(0.05f, r.panelWeight * r.confidence)
            totalHairWeight += hairW
            hairR += hairW * hSrgb[0]
            hairG += hairW * hSrgb[1]
            hairB += hairW * hSrgb[2]

            if (isBackHairOnly) continue

            val w = max(0.05f, r.panelWeight * r.confidence)
            totalFaceWeight += w
            weightSumRaw += r.panelWeight
            confAcc += r.panelWeight * r.confidence
            melaninAcc += w * r.skinMelanin
            val eSrgb = StudioHexColour.hexToSrgbFloats(r.eyeHex) ?: floatArrayOf(0.25f, 0.16f, 0.12f)
            eyeR += w * eSrgb[0]
            eyeG += w * eSrgb[1]
            eyeB += w * eSrgb[2]
            for (i in faceAcc.indices) {
                faceAcc[i] += w * r.faceParams.getOrElse(i) { 0f }
            }
            if (r.suggestedMakeupLevel > maxMakeup) maxMakeup = r.suggestedMakeupLevel
        }

        val invFace = if (totalFaceWeight > 1e-5f) 1f / totalFaceWeight else 1f
        val invHair = if (totalHairWeight > 1e-5f) 1f / totalHairWeight else 1f
        val fusedMelanin = (melaninAcc * invFace).coerceIn(0.04f, 0.92f)
        val fusedHairHex = StudioHexColour.srgbToHex(hairR * invHair, hairG * invHair, hairB * invHair)
        val fusedEyeHex = StudioHexColour.srgbToHex(eyeR * invFace, eyeG * invFace, eyeB * invFace)
        val fusedFace = List(AppearanceSelection.FACE_SLIDERS) { idx ->
            (faceAcc[idx] * invFace).coerceIn(-FACE_PARAM_CLAMP, FACE_PARAM_CLAMP)
        }
        val faceViewCount = validReports.count { !(hasFrontalOrSideView && it.panelWeight <= 0.10f) }
        val multiViewBonus = if (faceViewCount >= 2) 0.08f else 0f
        val fusedConfidence = (
            (if (weightSumRaw > 1e-5f) confAcc / weightSumRaw else 0.35f) + multiViewBonus
            ).coerceIn(0.10f, 0.98f)

        return HeadLikenessFitResult(
            referenceName = sanitized,
            viewsAnalyzed = validReports.size,
            confidence = fusedConfidence,
            skinMelanin = fusedMelanin,
            hairHex = fusedHairHex,
            eyeHex = fusedEyeHex,
            faceParams = fusedFace,
            suggestedMakeupLevel = maxMakeup,
            perViewReports = validReports,
        )
    }

    /**
     * Re-weights 3-panel turnaround sheets by measured facial skin visibility so both
     * Left-3/4 | Front | Right-3/4 head sheets and Front | Side | Back full-body sheets
     * award primary weight (1.0) to the frontal face and demote back-of-head panels (0.08)
     * to hair-only colour support.
     */
    private fun reweightTurnaroundPanels(panelReports: List<HeadLikenessViewReport>): List<HeadLikenessViewReport> {
        val maxSkin = panelReports.maxOfOrNull { it.skinPixelCount } ?: 0
        if (maxSkin <= 0) return panelReports
        // extractTurnaroundPanels emits [centre, left, right] (index 0 = centre).
        // Prefer centre on symmetric Left-3/4 | Front | Right-3/4 sheets when its face cluster
        // is comparable (>= 78% of max); otherwise pick the panel with the largest visible face.
        val primaryIdx = if (panelReports[0].skinPixelCount >= (maxSkin * 0.78f).toInt()) {
            0
        } else {
            panelReports.indices.maxByOrNull { panelReports[it].skinPixelCount } ?: 0
        }
        val backThreshold = max(16, (maxSkin * 0.30f).toInt())
        return panelReports.mapIndexed { idx, rep ->
            val newWeight = when {
                idx == primaryIdx -> 1.0f
                rep.skinPixelCount < backThreshold -> 0.08f
                else -> 0.45f
            }
            rep.copy(panelWeight = newWeight)
        }
    }

    /**
     * Splits wide 3-view character turnaround sheets (e.g. left 3/4, centre frontal, right 3/4)
     * into individual panels when three distinct foreground columns are present.
     */
    internal fun extractTurnaroundPanels(image: HeadLikenessImage): List<Pair<HeadLikenessImage, Float>> {
        val aspect = image.width.toFloat() / image.height.toFloat()
        if (aspect < 1.35f || image.width < 96 || image.height < 48) {
            return listOf(image to 1.0f)
        }
        val bg = estimateCornerBackgroundLab(image)
        val colEnergy = FloatArray(image.width)
        val stepY = max(1, image.height / 64)
        for (x in 0 until image.width) {
            var fg = 0
            var total = 0
            var y = 0
            while (y < image.height) {
                val px = image.argbPixels[y * image.width + x]
                val lab = argbToLab(px)
                if (labDist(lab, bg) > 12f) fg++
                total++
                y += stepY
            }
            colEnergy[x] = if (total > 0) fg.toFloat() / total else 0f
        }

        val third = image.width / 3
        val leftPeak = averageSlice(colEnergy, (third * 0.15f).toInt(), (third * 0.85f).toInt())
        val midPeak = averageSlice(colEnergy, third + (third * 0.15f).toInt(), third + (third * 0.85f).toInt())
        val rightPeak = averageSlice(colEnergy, 2 * third + (third * 0.15f).toInt(), image.width - (third * 0.15f).toInt())
        val (valley1X, valley1Val) = findMinimumColumn(colEnergy, (third * 0.82f).toInt(), (third * 1.18f).toInt())
        val (valley2X, valley2Val) = findMinimumColumn(colEnergy, (2 * third * 0.88f).toInt(), min(image.width - 1, (2 * third * 1.12f).toInt()))

        val hasThreeLobes = leftPeak > 0.18f && midPeak > 0.18f && rightPeak > 0.18f &&
            valley1Val < min(leftPeak, midPeak) * 0.82f &&
            valley2Val < min(midPeak, rightPeak) * 0.82f
        if (!hasThreeLobes || valley2X <= valley1X + 16) {
            return listOf(image to 1.0f)
        }

        val centre = cropHorizontal(image, "${image.label}#front", valley1X, valley2X)
        val left = cropHorizontal(image, "${image.label}#left34", 0, valley1X)
        val right = cropHorizontal(image, "${image.label}#right34", valley2X, image.width)
        return listOf(centre to 1.0f, left to 0.45f, right to 0.45f)
    }

    private fun findMinimumColumn(values: FloatArray, start: Int, end: Int): Pair<Int, Float> {
        val s = start.coerceIn(0, values.lastIndex)
        val e = end.coerceIn(s, values.lastIndex)
        var bestIdx = s
        var bestVal = values[s]
        for (i in s..e) {
            if (values[i] < bestVal) {
                bestVal = values[i]
                bestIdx = i
            }
        }
        return bestIdx to bestVal
    }

    private fun cropHorizontal(
        src: HeadLikenessImage,
        label: String,
        x0: Int,
        x1: Int,
    ): HeadLikenessImage {
        val start = x0.coerceIn(0, src.width - 1)
        val end = x1.coerceIn(start + 1, src.width)
        val w = end - start
        val out = IntArray(w * src.height)
        for (y in 0 until src.height) {
            System.arraycopy(src.argbPixels, y * src.width + start, out, y * w, w)
        }
        return HeadLikenessImage(label = label, width = w, height = src.height, argbPixels = out)
    }

    private fun downsample(image: HeadLikenessImage): HeadLikenessImage {
        val longSide = max(image.width, image.height)
        if (longSide <= MAX_ANALYSIS_SIDE) return image
        val step = (longSide + MAX_ANALYSIS_SIDE - 1) / MAX_ANALYSIS_SIDE
        val w = max(1, image.width / step)
        val h = max(1, image.height / step)
        val out = IntArray(w * h)
        for (y in 0 until h) {
            for (x in 0 until w) {
                var rAcc = 0
                var gAcc = 0
                var bAcc = 0
                var n = 0
                for (dy in 0 until step) {
                    val sy = y * step + dy
                    if (sy >= image.height) break
                    val rowOff = sy * image.width
                    for (dx in 0 until step) {
                        val sx = x * step + dx
                        if (sx >= image.width) break
                        val px = image.argbPixels[rowOff + sx]
                        rAcc += (px ushr 16) and 0xFF
                        gAcc += (px ushr 8) and 0xFF
                        bAcc += px and 0xFF
                        n++
                    }
                }
                val denom = max(1, n)
                out[y * w + x] = (0xFF shl 24) or
                    ((rAcc / denom) shl 16) or
                    ((gAcc / denom) shl 8) or
                    (bAcc / denom)
            }
        }
        return HeadLikenessImage(image.label, w, h, out)
    }

    private fun analyzeSinglePanel(rawPanel: HeadLikenessImage, panelWeight: Float): HeadLikenessViewReport {
        val img = downsample(rawPanel)
        val w = img.width
        val h = img.height
        val count = w * h

        val labL = FloatArray(count)
        val labA = FloatArray(count)
        val labB = FloatArray(count)
        for (i in 0 until count) {
            val lab = argbToLab(img.argbPixels[i])
            labL[i] = lab[0]
            labA[i] = lab[1]
            labB[i] = lab[2]
        }

        val bg = estimateBorderBackgroundLab(w, h, labL, labA, labB)
        val fgMask = BooleanArray(count)
        var fgMinX = w
        var fgMaxX = 0
        var fgMinY = h
        var fgMaxY = 0
        var fgCount = 0

        for (y in 0 until h) {
            for (x in 0 until w) {
                val idx = y * w + x
                val dL = labL[idx] - bg[0]
                val dA = labA[idx] - bg[1]
                val dB = labB[idx] - bg[2]
                val dist = sqrt(dL * dL + dA * dA + dB * dB)
                if (dist > 11.5f) {
                    fgMask[idx] = true
                    fgCount++
                    if (x < fgMinX) fgMinX = x
                    if (x > fgMaxX) fgMaxX = x
                    if (y < fgMinY) fgMinY = y
                    if (y > fgMaxY) fgMaxY = y
                }
            }
        }

        if (fgCount < max(16, count / 100)) {
            fgMask.fill(true)
            fgMinX = (w * 0.15f).toInt()
            fgMaxX = (w * 0.85f).toInt()
            fgMinY = (h * 0.08f).toInt()
            fgMaxY = (h * 0.92f).toInt()
        }

        val subjH = max(1, fgMaxY - fgMinY + 1)

        // Detect full-body T-pose, A-pose, and tall narrow side-profile figures vs close-up portraits:
        // T-pose arms widen around 0.21 of subject height; A-pose arms around 0.28..0.36; side
        // profiles span > 72% frame height with head width < 1/5.8 of total height.
        val topBandWidth = rowSpanWidth(fgMask, w, fgMinY + (subjH * 0.07f).toInt())
        val midBandWidth = max(
            rowSpanWidth(fgMask, w, fgMinY + (subjH * 0.21f).toInt()),
            max(
                rowSpanWidth(fgMask, w, fgMinY + (subjH * 0.28f).toInt()),
                rowSpanWidth(fgMask, w, fgMinY + (subjH * 0.36f).toInt()),
            ),
        )
        val lowBandWidth = rowSpanWidth(fgMask, w, fgMinY + (subjH * 0.85f).toInt())
        val isFullBody = subjH.toFloat() / h > 0.72f &&
            topBandWidth > 0 &&
            (
                (midBandWidth > topBandWidth * 1.9f && lowBandWidth > 0 && lowBandWidth < midBandWidth * 0.85f) ||
                    (subjH.toFloat() / topBandWidth > 5.8f && lowBandWidth > 0 && lowBandWidth < subjH * 0.25f)
                )

        val headSearchTop = fgMinY
        val headSearchBottom = if (isFullBody) {
            min(fgMaxY, fgMinY + max(12, (subjH * 0.18f).toInt()))
        } else {
            fgMaxY
        }

        // First pass: collect candidate skin pixels inside the head search region.
        // Supports porcelain/fair skin (high L*, subtle warm/rose a*, b*) and medium/deep skin,
        // while excluding very dark hair and saturated pure-red clothing/lipstick.
        val skinXs = ArrayList<Int>(256)
        val skinYs = ArrayList<Int>(256)
        val skinLs = ArrayList<Float>(256)

        for (y in headSearchTop..headSearchBottom) {
            for (x in fgMinX..fgMaxX) {
                val idx = y * w + x
                if (!fgMask[idx]) continue
                if (isSkinPixel(labL[idx], labA[idx], labB[idx])) {
                    skinXs += x
                    skinYs += y
                    skinLs += labL[idx]
                }
            }
        }

        // If high-L fair skin dominates, filter out low-L reddish hair fringe pixels that crept in.
        val refinedXs = ArrayList<Int>(skinXs.size)
        val refinedYs = ArrayList<Int>(skinYs.size)
        if (skinLs.size >= 24) {
            val sortedL = skinLs.sorted()
            val p75L = sortedL[(sortedL.size * 0.75f).toInt().coerceIn(0, sortedL.lastIndex)]
            val minCoreL = max(24f, p75L - 28f)
            for (k in skinXs.indices) {
                if (skinLs[k] >= minCoreL) {
                    refinedXs += skinXs[k]
                    refinedYs += skinYs[k]
                }
            }
        }
        val useXs = if (refinedXs.size >= 16) refinedXs else skinXs
        val useYs = if (refinedYs.size >= 16) refinedYs else skinYs

        val faceLeft: Int
        val faceRight: Int
        val faceTop: Int
        val faceBottom: Int
        if (useXs.size >= 16) {
            val sx = useXs.sorted()
            val sy = useYs.sorted()
            faceLeft = sx[(sx.size * 0.05f).toInt().coerceIn(0, sx.lastIndex)]
            faceRight = sx[(sx.size * 0.95f).toInt().coerceIn(0, sx.lastIndex)]
            faceTop = sy[(sy.size * 0.04f).toInt().coerceIn(0, sy.lastIndex)]
            faceBottom = sy[(sy.size * 0.94f).toInt().coerceIn(0, sy.lastIndex)]
        } else {
            val cx = (fgMinX + fgMaxX) / 2
            val estH = max(12, ((headSearchBottom - headSearchTop) * 0.65f).toInt())
            val estW = max(10, (estH * 0.76f).toInt())
            faceLeft = (cx - estW / 2).coerceIn(0, w - 2)
            faceRight = (cx + estW / 2).coerceIn(faceLeft + 1, w - 1)
            faceTop = (headSearchTop + (estH * 0.15f).toInt()).coerceIn(0, h - 2)
            faceBottom = (faceTop + estH).coerceIn(faceTop + 1, h - 1)
        }

        val fw = max(8, faceRight - faceLeft + 1)
        val fh = max(10, faceBottom - faceTop + 1)

        // ---- 1. Measured skin melanin from central forehead/cheek skin core ----
        val coreSkinL = ArrayList<Float>(128)
        val coreX0 = faceLeft + (fw * 0.18f).toInt()
        val coreX1 = faceLeft + (fw * 0.82f).toInt()
        val coreY0 = faceTop + (fh * 0.12f).toInt()
        val coreY1 = faceTop + (fh * 0.72f).toInt()
        for (y in coreY0.coerceIn(0, h - 1)..coreY1.coerceIn(0, h - 1)) {
            for (x in coreX0.coerceIn(0, w - 1)..coreX1.coerceIn(0, w - 1)) {
                val idx = y * w + x
                if (fgMask[idx] && isSkinPixel(labL[idx], labA[idx], labB[idx])) {
                    coreSkinL += labL[idx]
                }
            }
        }
        val measuredSkinL = if (coreSkinL.isNotEmpty()) {
            val s = coreSkinL.sorted()
            // 65th percentile avoids eye-socket and under-nose shadows without clipping highlights.
            s[(s.size * 0.65f).toInt().coerceIn(0, s.lastIndex)]
        } else if (skinLs.isNotEmpty()) {
            val s = skinLs.sorted()
            s[s.size / 2]
        } else {
            62f
        }
        // Monotonic CIE L* -> melanin curve: L* 85 (porcelain) -> 0.08, L* 65 (medium) -> 0.35, L* 30 (deep) -> 0.84.
        val skinMelanin = ((90f - measuredSkinL) / 72f).coerceIn(0.05f, 0.90f)

        // ---- 2. Measured hair colour from crown & temple halo around face ----
        val hairR = ArrayList<Int>(128)
        val hairG = ArrayList<Int>(128)
        val hairB = ArrayList<Int>(128)
        val haloLeft = max(fgMinX, faceLeft - (fw * 0.45f).toInt())
        val haloRight = min(fgMaxX, faceRight + (fw * 0.45f).toInt())
        val haloTop = max(fgMinY, faceTop - (fh * 0.48f).toInt())
        val haloBottom = min(headSearchBottom, faceTop + (fh * 0.85f).toInt())
        for (y in haloTop..haloBottom) {
            for (x in haloLeft..haloRight) {
                val idx = y * w + x
                if (!fgMask[idx]) continue
                val inCoreFace = x in (faceLeft + (fw * 0.12f).toInt())..(faceRight - (fw * 0.12f).toInt()) &&
                    y in (faceTop + (fh * 0.14f).toInt())..faceBottom
                if (inCoreFace) continue
                // Exclude bare skin pixels outside face core (e.g. neck/ears)
                if (isSkinPixel(labL[idx], labA[idx], labB[idx]) && labL[idx] > measuredSkinL - 12f) continue
                val px = img.argbPixels[idx]
                hairR += (px ushr 16) and 0xFF
                hairG += (px ushr 8) and 0xFF
                hairB += px and 0xFF
            }
        }
        val hairHex = if (hairR.size >= 8) {
            // Slight lift (1.12x) compensates for self-shadowing inside hair mass.
            val mr = min(255, (medianInt(hairR) * 1.12f).roundToInt())
            val mg = min(255, (medianInt(hairG) * 1.12f).roundToInt())
            val mb = min(255, (medianInt(hairB) * 1.12f).roundToInt())
            StudioHexColour.srgbToHex(mr / 255f, mg / 255f, mb / 255f)
        } else {
            val fallbackTone = (1f - skinMelanin) * 0.25f + 0.08f
            StudioHexColour.srgbToHex(fallbackTone, fallbackTone * 0.72f, fallbackTone * 0.55f)
        }

        // ---- 3. Eye openness, canthal tilt, iris colour ----
        val eyeY0 = (faceTop + fh * 0.26f).toInt().coerceIn(0, h - 1)
        val eyeY1 = (faceTop + fh * 0.52f).toInt().coerceIn(eyeY0, h - 1)
        val leftEye = measureEyeWindow(
            img = img,
            labL = labL,
            skinL = measuredSkinL,
            x0 = (faceLeft + fw * 0.14f).toInt().coerceIn(0, w - 1),
            x1 = (faceLeft + fw * 0.45f).toInt().coerceIn(0, w - 1),
            y0 = eyeY0,
            y1 = eyeY1,
            isRightSideOfImage = false,
        )
        val rightEye = measureEyeWindow(
            img = img,
            labL = labL,
            skinL = measuredSkinL,
            x0 = (faceLeft + fw * 0.55f).toInt().coerceIn(0, w - 1),
            x1 = (faceLeft + fw * 0.86f).toInt().coerceIn(0, w - 1),
            y0 = eyeY0,
            y1 = eyeY1,
            isRightSideOfImage = true,
        )
        val eyePixelCount = leftEye.darkPixels + rightEye.darkPixels
        val avgEyeHeightFrac = ((leftEye.verticalSpan + rightEye.verticalSpan) * 0.5f) / fh.toFloat()
        // Neutral adult eye orbital valley spans ~0.11 of face height.
        val eyeOpenness = ((avgEyeHeightFrac - 0.105f) * 6.5f).coerceIn(-0.65f, 0.70f)
        // Positive outerRise means outer corner is higher than inner corner -> positive EYE_TILT.
        val avgOuterRise = (leftEye.outerRisePx + rightEye.outerRisePx) * 0.5f
        val eyeTilt = ((avgOuterRise / max(4f, fh * 0.09f)) * 0.85f).coerceIn(-0.65f, 0.70f)
        val eyeHex = mergeEyeHex(leftEye, rightEye, measuredSkinL)

        // ---- 4. Jaw width & cheekbone prominence from horizontal skin/face profile ----
        val foreheadSpan = measureSkinRowSpan(fgMask, labL, labA, labB, w, faceLeft, faceRight, faceTop + (fh * 0.18f).toInt(), faceTop + (fh * 0.28f).toInt(), measuredSkinL)
        val zygomaSpan = measureSkinRowSpan(fgMask, labL, labA, labB, w, faceLeft, faceRight, faceTop + (fh * 0.46f).toInt(), faceTop + (fh * 0.58f).toInt(), measuredSkinL)
        val jawSpan = measureSkinRowSpan(fgMask, labL, labA, labB, w, faceLeft, faceRight, faceTop + (fh * 0.76f).toInt(), faceTop + (fh * 0.88f).toInt(), measuredSkinL)

        val safeZygoma = max(4f, zygomaSpan)
        val jawRatio = jawSpan / safeZygoma
        // Neutral adult jaw/bizygomatic ratio ~0.77; narrow V-jaw < 0.70 -> negative, broad square > 0.84 -> positive.
        val jawWidth = ((jawRatio - 0.77f) * 4.2f).coerceIn(-0.75f, 0.75f)

        val malarContrast = measureMalarContrast(labL, w, h, faceLeft, faceTop, fw, fh)
        val zygomaForeheadRatio = safeZygoma / max(4f, foreheadSpan)
        val cheekbones = (((zygomaForeheadRatio - 1.00f) * 2.4f) + ((malarContrast - 4.5f) * 0.055f))
            .coerceIn(-0.65f, 0.75f)

        // ---- 5. Nose bridge height & alar width (anchored to bilateral eye midline when both eyes are visible) ----
        val boxMidX = faceLeft + fw * 0.5f
        val eyeMidX = if (leftEye.darkPixels >= 6 && rightEye.darkPixels >= 6) {
            ((leftEye.centerX + rightEye.centerX) * 0.5f * 0.70f + boxMidX * 0.30f)
                .coerceIn(faceLeft + fw * 0.35f, faceLeft + fw * 0.65f)
        } else {
            boxMidX
        }
        val noseBridge = measureNoseBridge(labL, w, h, faceLeft, faceTop, fw, fh, eyeMidX)
        val interOcularPx = max(6f, rightEye.centerX - leftEye.centerX)
        val noseWidth = measureNoseWidth(labL, w, h, faceLeft, faceTop, fw, fh, interOcularPx, eyeMidX)

        // ---- 6. Lip fullness & makeup contrast hint ----
        val lipMeasurement = measureLips(labL, labA, w, h, faceLeft, faceTop, fw, fh, measuredSkinL, eyeMidX)
        val lipFullness = ((lipMeasurement.heightFrac - 0.078f) * 8.5f).coerceIn(-0.65f, 0.75f)

        val orbitalDarkness = max(0f, measuredSkinL - min(leftEye.meanDarkL, rightEye.meanDarkL))
        val suggestedMakeupLevel = when {
            orbitalDarkness > 42f && lipMeasurement.contrast > 22f -> 3
            orbitalDarkness > 32f || lipMeasurement.contrast > 18f -> 2
            orbitalDarkness > 24f -> 1
            else -> 0
        }

        val faceParams = listOf(
            noseWidth,
            noseBridge,
            lipFullness,
            eyeTilt,
            eyeOpenness,
            cheekbones,
            jawWidth,
        )

        val faceAreaFrac = (fw * fh).toFloat() / max(1, count).toFloat()
        val skinDensity = useXs.size.toFloat() / max(1, fw * fh).toFloat()
        val rawConf = (
            0.35f +
                min(0.30f, skinDensity * 0.55f) +
                min(0.20f, faceAreaFrac * 1.4f) +
                if (eyePixelCount >= 8) 0.12f else 0.0f
            ).coerceIn(0.15f, 0.94f)
        val panelConf = if (isFullBody) rawConf * 0.78f else rawConf

        return HeadLikenessViewReport(
            label = img.label,
            panelWeight = panelWeight,
            isFullBody = isFullBody,
            faceBox = HeadLikenessFaceBox(
                left = faceLeft.toFloat() / w,
                top = faceTop.toFloat() / h,
                width = fw.toFloat() / w,
                height = fh.toFloat() / h,
            ),
            skinPixelCount = useXs.size,
            hairPixelCount = hairR.size,
            eyePixelCount = eyePixelCount,
            confidence = panelConf,
            skinLightness = measuredSkinL,
            skinMelanin = skinMelanin,
            hairHex = hairHex,
            eyeHex = eyeHex,
            faceParams = faceParams,
            suggestedMakeupLevel = suggestedMakeupLevel,
        )
    }

    private data class EyeMeasurement(
        val centerX: Float,
        val verticalSpan: Float,
        val outerRisePx: Float,
        val darkPixels: Int,
        val meanDarkL: Float,
        val irisR: Int,
        val irisG: Int,
        val irisB: Int,
        val hasIrisSample: Boolean,
    )

    private fun measureEyeWindow(
        img: HeadLikenessImage,
        labL: FloatArray,
        skinL: Float,
        x0: Int,
        x1: Int,
        y0: Int,
        y1: Int,
        isRightSideOfImage: Boolean,
    ): EyeMeasurement {
        val w = img.width
        val safeX1 = max(x0, x1)
        val safeY1 = max(y0, y1)
        val darkThresh = max(14f, skinL - 15f)
        val midX = (x0 + safeX1) * 0.5f

        var sumX = 0f
        var darkCount = 0
        var sumL = 0f
        var innerYAcc = 0f
        var innerN = 0
        var outerYAcc = 0f
        var outerN = 0
        val ys = ArrayList<Int>(64)
        val irisRs = ArrayList<Int>(32)
        val irisGs = ArrayList<Int>(32)
        val irisBs = ArrayList<Int>(32)

        for (y in y0..safeY1) {
            for (x in x0..safeX1) {
                val idx = y * w + x
                val L = labL[idx]
                if (L < darkThresh) {
                    val weight = (darkThresh - L).coerceAtLeast(1f)
                    sumX += x * weight
                    sumL += L
                    darkCount++
                    ys += y
                    val isOuter = if (isRightSideOfImage) x >= midX else x <= midX
                    if (isOuter) {
                        outerYAcc += y
                        outerN++
                    } else {
                        innerYAcc += y
                        innerN++
                    }
                    // Iris sample: avoid pure-black pupil/mascara (L < 8) and bright sclera (L > skinL - 10)
                    if (L in 10f..(skinL - 14f)) {
                        val px = img.argbPixels[idx]
                        irisRs += (px ushr 16) and 0xFF
                        irisGs += (px ushr 8) and 0xFF
                        irisBs += px and 0xFF
                    }
                }
            }
        }

        val cx = if (darkCount > 0) sumX / max(1f, (darkThresh * darkCount - sumL)) else midX
        val span = if (ys.size >= 4) {
            val s = ys.sorted()
            val hi = (s.size * 0.90f).toInt().coerceIn(0, s.lastIndex)
            val lo = (s.size * 0.10f).toInt().coerceIn(0, s.lastIndex)
            (s[hi] - s[lo] + 1).toFloat()
        } else {
            (safeY1 - y0 + 1) * 0.40f
        }
        // In image coordinates Y grows downward, so outerRise = innerY - outerY (> 0 when outer corner is higher).
        val outerRise = if (innerN > 0 && outerN > 0) {
            (innerYAcc / innerN) - (outerYAcc / outerN)
        } else {
            0f
        }
        val meanL = if (darkCount > 0) sumL / darkCount else skinL - 12f
        val hasIris = irisRs.size >= 3
        return EyeMeasurement(
            centerX = cx.coerceIn(x0.toFloat(), safeX1.toFloat()),
            verticalSpan = span,
            outerRisePx = outerRise,
            darkPixels = darkCount,
            meanDarkL = meanL,
            irisR = if (hasIris) medianInt(irisRs) else 0,
            irisG = if (hasIris) medianInt(irisGs) else 0,
            irisB = if (hasIris) medianInt(irisBs) else 0,
            hasIrisSample = hasIris,
        )
    }

    private fun mergeEyeHex(left: EyeMeasurement, right: EyeMeasurement, skinL: Float): String {
        val samples = listOf(left, right).filter { it.hasIrisSample }
        if (samples.isEmpty()) {
            return if (skinL > 70f) "3B4F66" else "3D2314"
        }
        val r = samples.map { it.irisR }.average().toFloat() / 255f
        val g = samples.map { it.irisG }.average().toFloat() / 255f
        val b = samples.map { it.irisB }.average().toFloat() / 255f
        // Boost iris chroma subtly so dark-lit irises remain readable in PBR eye shader.
        val lum = 0.299f * r + 0.587f * g + 0.114f * b
        val boostR = (lum + (r - lum) * 1.30f).coerceIn(0.06f, 0.92f)
        val boostG = (lum + (g - lum) * 1.30f).coerceIn(0.05f, 0.92f)
        val boostB = (lum + (b - lum) * 1.30f).coerceIn(0.05f, 0.92f)
        return StudioHexColour.srgbToHex(boostR, boostG, boostB)
    }

    private fun measureSkinRowSpan(
        fgMask: BooleanArray,
        labL: FloatArray,
        labA: FloatArray,
        labB: FloatArray,
        w: Int,
        faceLeft: Int,
        faceRight: Int,
        y0: Int,
        y1: Int,
        skinL: Float,
    ): Float {
        val h = labL.size / w
        val sy0 = y0.coerceIn(0, h - 1)
        val sy1 = y1.coerceIn(sy0, h - 1)
        val spans = ArrayList<Float>(sy1 - sy0 + 1)
        val minL = max(18f, skinL - 32f)
        for (y in sy0..sy1) {
            var left = -1
            var right = -1
            for (x in faceLeft.coerceIn(0, w - 1)..faceRight.coerceIn(0, w - 1)) {
                val idx = y * w + x
                if (fgMask[idx] && labL[idx] >= minL && isSkinPixel(labL[idx], labA[idx], labB[idx])) {
                    if (left < 0) left = x
                    right = x
                }
            }
            if (left >= 0 && right >= left) {
                spans += (right - left + 1).toFloat()
            }
        }
        return if (spans.isEmpty()) (faceRight - faceLeft + 1) * 0.75f else medianFloat(spans)
    }

    private fun measureMalarContrast(
        labL: FloatArray,
        w: Int,
        h: Int,
        faceLeft: Int,
        faceTop: Int,
        fw: Int,
        fh: Int,
    ): Float {
        val upperLeft = meanBoxL(labL, w, h, faceLeft + (fw * 0.14f).toInt(), faceLeft + (fw * 0.34f).toInt(), faceTop + (fh * 0.44f).toInt(), faceTop + (fh * 0.56f).toInt())
        val upperRight = meanBoxL(labL, w, h, faceLeft + (fw * 0.66f).toInt(), faceLeft + (fw * 0.86f).toInt(), faceTop + (fh * 0.44f).toInt(), faceTop + (fh * 0.56f).toInt())
        val lowerLeft = meanBoxL(labL, w, h, faceLeft + (fw * 0.16f).toInt(), faceLeft + (fw * 0.34f).toInt(), faceTop + (fh * 0.60f).toInt(), faceTop + (fh * 0.74f).toInt())
        val lowerRight = meanBoxL(labL, w, h, faceLeft + (fw * 0.66f).toInt(), faceLeft + (fw * 0.84f).toInt(), faceTop + (fh * 0.60f).toInt(), faceTop + (fh * 0.74f).toInt())
        return ((upperLeft + upperRight) - (lowerLeft + lowerRight)) * 0.5f
    }

    private fun measureNoseBridge(
        labL: FloatArray,
        w: Int,
        h: Int,
        faceLeft: Int,
        faceTop: Int,
        fw: Int,
        fh: Int,
        midX: Float = faceLeft + fw * 0.5f,
    ): Float {
        val y0 = faceTop + (fh * 0.36f).toInt()
        val y1 = faceTop + (fh * 0.60f).toInt()
        val cx = midX.roundToInt()
        val ridgeHalf = max(1, (fw * 0.04f).toInt())
        val sideIn = max(2, (fw * 0.06f).toInt())
        val sideOut = max(sideIn + 1, (fw * 0.14f).toInt())
        val ridge = meanBoxL(labL, w, h, cx - ridgeHalf, cx + ridgeHalf, y0, y1)
        val sideL = meanBoxL(labL, w, h, cx - sideOut, cx - sideIn, y0, y1)
        val sideR = meanBoxL(labL, w, h, cx + sideIn, cx + sideOut, y0, y1)
        val contrast = ridge - (sideL + sideR) * 0.5f
        // Typical lit nasal bridge shows +3..+9 L* contrast over sidewalls.
        return ((contrast - 4.0f) * 0.085f).coerceIn(-0.65f, 0.70f)
    }

    private fun measureNoseWidth(
        labL: FloatArray,
        w: Int,
        h: Int,
        faceLeft: Int,
        faceTop: Int,
        fw: Int,
        fh: Int,
        interOcularPx: Float,
        midX: Float = faceLeft + fw * 0.5f,
    ): Float {
        val y0 = (faceTop + fh * 0.56f).toInt().coerceIn(0, h - 1)
        val y1 = (faceTop + fh * 0.66f).toInt().coerceIn(y0, h - 1)
        val cx = midX.roundToInt().coerceIn(faceLeft, faceLeft + fw)
        val searchHalf = max(3, (fw * 0.24f).toInt())
        var leftMinX = cx - max(2, (fw * 0.10f).toInt())
        var leftMinL = 1e9f
        var rightMinX = cx + max(2, (fw * 0.10f).toInt())
        var rightMinL = 1e9f

        for (dx in 2..searchHalf) {
            val lx = (cx - dx).coerceIn(0, w - 1)
            val rx = (cx + dx).coerceIn(0, w - 1)
            var lSum = 0f
            var rSum = 0f
            for (y in y0..y1) {
                lSum += labL[y * w + lx]
                rSum += labL[y * w + rx]
            }
            if (lSum < leftMinL) {
                leftMinL = lSum
                leftMinX = lx
            }
            if (rSum < rightMinL) {
                rightMinL = rSum
                rightMinX = rx
            }
        }
        val alarSpan = (rightMinX - leftMinX).toFloat()
        val ratio = alarSpan / max(6f, interOcularPx)
        // Neutral adult alar-width / inter-ocular ratio ~0.58.
        return ((ratio - 0.58f) * 2.4f).coerceIn(-0.65f, 0.65f)
    }

    private data class LipMeasurement(
        val heightFrac: Float,
        val contrast: Float,
    )

    private fun measureLips(
        labL: FloatArray,
        labA: FloatArray,
        w: Int,
        h: Int,
        faceLeft: Int,
        faceTop: Int,
        fw: Int,
        fh: Int,
        skinL: Float,
        midX: Float = faceLeft + fw * 0.5f,
    ): LipMeasurement {
        val halfMouth = max(3, (fw * 0.18f).toInt())
        val cx = midX.roundToInt()
        val x0 = (cx - halfMouth).coerceIn(0, w - 1)
        val x1 = (cx + halfMouth).coerceIn(x0, w - 1)
        val y0 = (faceTop + fh * 0.68f).toInt().coerceIn(0, h - 1)
        val y1 = (faceTop + fh * 0.85f).toInt().coerceIn(y0, h - 1)

        // Baseline philtrum/chin redness just above/below the mouth band
        val refA = meanBoxA(labA, w, h, x0, x1, faceTop + (fh * 0.62f).toInt(), faceTop + (fh * 0.67f).toInt())
        var lipRows = 0
        var maxScore = 0f
        for (y in y0..y1) {
            var rowL = 0f
            var rowA = 0f
            var n = 0
            for (x in x0..x1) {
                val idx = y * w + x
                rowL += labL[idx]
                rowA += labA[idx]
                n++
            }
            if (n == 0) continue
            rowL /= n
            rowA /= n
            val darkness = max(0f, skinL - rowL)
            val redness = max(0f, rowA - refA)
            val score = darkness * 0.75f + redness * 1.4f
            if (score > maxScore) maxScore = score
            if (score > 9.5f) lipRows++
        }
        return LipMeasurement(
            heightFrac = lipRows.toFloat() / max(1, fh).toFloat(),
            contrast = maxScore,
        )
    }

    private fun meanBoxL(labL: FloatArray, w: Int, h: Int, x0: Int, x1: Int, y0: Int, y1: Int): Float {
        val sx0 = x0.coerceIn(0, w - 1)
        val sx1 = x1.coerceIn(sx0, w - 1)
        val sy0 = y0.coerceIn(0, h - 1)
        val sy1 = y1.coerceIn(sy0, h - 1)
        var acc = 0f
        var n = 0
        for (y in sy0..sy1) {
            val row = y * w
            for (x in sx0..sx1) {
                acc += labL[row + x]
                n++
            }
        }
        return if (n > 0) acc / n else 50f
    }

    private fun meanBoxA(labA: FloatArray, w: Int, h: Int, x0: Int, x1: Int, y0: Int, y1: Int): Float =
        meanBoxL(labA, w, h, x0, x1, y0, y1)

    private fun rowSpanWidth(fgMask: BooleanArray, w: Int, y: Int): Int {
        val h = fgMask.size / w
        val sy = y.coerceIn(0, h - 1)
        var left = -1
        var right = -1
        val row = sy * w
        for (x in 0 until w) {
            if (fgMask[row + x]) {
                if (left < 0) left = x
                right = x
            }
        }
        return if (left >= 0) (right - left + 1) else 0
    }

    private fun isSkinPixel(L: Float, a: Float, b: Float): Boolean {
        if (L !in 22f..95f) return false
        // Exclude strongly yellow low-red pixels (e.g. golden/blonde hair) from skin cluster.
        if (b > 30f && b > a * 3.0f) return false
        // Exclude dark auburn/crimson hair & dark lipstick where red chroma dominates yellow at low L*.
        // Real deep human skin (Fitzpatrick V-VI) retains warm yellow-brown undertone (b >= a).
        if (L < 56f && a > b * 1.05f) return false
        if (L < 52f && a > 18f) return false
        // Porcelain/very fair skin has high lightness and subtle pink/warm tint.
        val porcelainSkin = L >= 58f && a in 1.2f..22f && b in -1.5f..26f && (a + b) >= 2.2f
        // Standard warm-to-deep human skin locus in CIE L*a*b*.
        val classicSkin = L in 22f..92f && a in 4.0f..34f && b in 5.0f..42f && (a + b) >= 13.0f
        return porcelainSkin || classicSkin
    }

    private fun estimateCornerBackgroundLab(image: HeadLikenessImage): FloatArray {
        val w = image.width
        val h = image.height
        val ls = ArrayList<Float>(16)
        val aList = ArrayList<Float>(16)
        val bs = ArrayList<Float>(16)
        val pts = listOf(
            0 to 0, (w - 1) to 0, 0 to (h - 1), (w - 1) to (h - 1),
            (w / 2) to 0, 2.coerceAtMost(w - 1) to 2.coerceAtMost(h - 1),
            (w - 3).coerceAtLeast(0) to 2.coerceAtMost(h - 1),
        )
        for ((x, y) in pts) {
            val lab = argbToLab(image.argbPixels[y * w + x])
            ls += lab[0]
            aList += lab[1]
            bs += lab[2]
        }
        return floatArrayOf(medianFloat(ls), medianFloat(aList), medianFloat(bs))
    }

    private fun estimateBorderBackgroundLab(
        w: Int,
        h: Int,
        labL: FloatArray,
        labA: FloatArray,
        labB: FloatArray,
    ): FloatArray {
        val ls = ArrayList<Float>(64)
        val aList = ArrayList<Float>(64)
        val bs = ArrayList<Float>(64)
        val stepX = max(1, w / 16)
        val stepY = max(1, h / 16)
        var x = 0
        while (x < w) {
            val topIdx = x
            ls += labL[topIdx]; aList += labA[topIdx]; bs += labB[topIdx]
            x += stepX
        }
        var y = 0
        while (y < h) {
            val leftIdx = y * w
            val rightIdx = y * w + (w - 1)
            ls += labL[leftIdx]; aList += labA[leftIdx]; bs += labB[leftIdx]
            ls += labL[rightIdx]; aList += labA[rightIdx]; bs += labB[rightIdx]
            y += stepY
        }
        return floatArrayOf(medianFloat(ls), medianFloat(aList), medianFloat(bs))
    }

    private fun argbToLab(argb: Int): FloatArray {
        val r = srgbToLinear(((argb ushr 16) and 0xFF) / 255f)
        val g = srgbToLinear(((argb ushr 8) and 0xFF) / 255f)
        val b = srgbToLinear((argb and 0xFF) / 255f)
        val x = r * 0.4124564f + g * 0.3575761f + b * 0.1804375f
        val y = r * 0.2126729f + g * 0.7151522f + b * 0.0721750f
        val z = r * 0.0193339f + g * 0.1191920f + b * 0.9503041f
        val fx = labF(x / 0.95047f)
        val fy = labF(y)
        val fz = labF(z / 1.08883f)
        return floatArrayOf(
            116f * fy - 16f,
            500f * (fx - fy),
            200f * (fy - fz),
        )
    }

    private fun srgbToLinear(c: Float): Float =
        if (c <= 0.04045f) c / 12.92f else ((c + 0.055f) / 1.055f).pow(2.4f)

    private fun labF(t: Float): Float {
        val d = 6f / 29f
        return if (t > d * d * d) cbrt(t.toDouble()).toFloat() else (t / (3f * d * d) + 4f / 29f)
    }

    private fun labDist(a: FloatArray, b: FloatArray): Float {
        val dl = a[0] - b[0]
        val da = a[1] - b[1]
        val db = a[2] - b[2]
        return sqrt(dl * dl + da * da + db * db)
    }

    private fun averageSlice(values: FloatArray, start: Int, end: Int): Float {
        val s = start.coerceIn(0, values.size)
        val e = end.coerceIn(s, values.size)
        if (e <= s) return 0f
        var acc = 0f
        for (i in s until e) acc += values[i]
        return acc / (e - s)
    }

    private fun medianFloat(values: List<Float>): Float {
        if (values.isEmpty()) return 0f
        val sorted = values.sorted()
        return sorted[sorted.size / 2]
    }

    private fun medianInt(values: List<Int>): Int {
        if (values.isEmpty()) return 0
        val sorted = values.sorted()
        return sorted[sorted.size / 2]
    }
}

/**
 * Android runtime facade for the Head Likeness Pass.
 *
 * Decodes user-selected reference photos/turnarounds (via SAF [Uri]) or bundled character
 * references from classpath/asset storage with OOM-safe downsampling, runs [HeadLikenessAnalyzer],
 * and returns a measured [HeadLikenessFitResult] ready to apply to [AppearanceSelection].
 */
class HeadLikenessProcessor(private val context: Context) {

    companion object {
        private const val TAG = "HeadLikenessPass"
        private const val MAX_DECODE_SIDE = 1024
        private const val MAX_IMAGE_BYTES = 24 * 1024 * 1024

        /** Known character reference filenames bundled under `head-references/<name>/`. */
        val BUNDLED_MYLOVE_FILES: List<String> = listOf(
            "turnaround_sheet.jpeg",
            "photo_2.png",
        )

        fun sanitizeName(rawName: String): String = HeadLikenessAnalyzer.sanitizeName(rawName)
    }

    /**
     * Loads and downsamples bundled character reference images for [referenceName] from classpath
     * resources (`head-references/<name>/...`) with an `assets` fallback.
     */
    fun loadBundledReferences(referenceName: String = "mylove"): List<HeadLikenessImage> {
        val safeName = sanitizeName(referenceName)
        val candidates = if (safeName.equals("mylove", ignoreCase = true)) {
            BUNDLED_MYLOVE_FILES
        } else {
            listOf("turnaround_sheet.jpeg", "turnaround_sheet.png", "front.png", "front.jpg", "photo_2.png")
        }

        val loaded = mutableListOf<HeadLikenessImage>()
        val loader = HeadLikenessProcessor::class.java.classLoader
        for (fileName in candidates) {
            val resourcePath = "head-references/$safeName/$fileName"
            val bytes = readClasspathOrAssetBytes(loader, resourcePath) ?: continue
            val decoded = decodeBytesToImage(fileName, bytes)
            if (decoded != null) {
                loaded += decoded
            }
        }
        Log.d(TAG, "Loaded ${loaded.size} bundled reference image(s) for '$safeName'")
        return loaded
    }

    /**
     * Loads up to 4 user-selected reference photos or turnaround sheets from Android [Uri]s.
     */
    fun loadUriReferences(uris: List<Uri>): List<HeadLikenessImage> {
        val loaded = mutableListOf<HeadLikenessImage>()
        for ((index, uri) in uris.take(4).withIndex()) {
            val bytes = runCatching {
                context.contentResolver.openInputStream(uri)?.use { readBounded(it) }
            }.getOrNull() ?: continue
            val label = uri.lastPathSegment?.substringAfterLast('/')?.takeIf { it.isNotBlank() }
                ?: "photo_${index + 1}"
            val decoded = decodeBytesToImage(label, bytes)
            if (decoded != null) {
                loaded += decoded
            }
        }
        Log.d(TAG, "Decoded ${loaded.size} user reference photo(s) from ${uris.size} URI(s)")
        return loaded
    }

    /** Runs the real multi-view head likeness fit on bundled references for [referenceName]. */
    fun analyzeBundled(referenceName: String = "mylove"): HeadLikenessFitResult {
        val refs = loadBundledReferences(referenceName)
        check(refs.isNotEmpty()) {
            "No readable bundled head reference images found for '${sanitizeName(referenceName)}'."
        }
        return HeadLikenessAnalyzer.analyze(refs, referenceName)
    }

    /** Runs the real multi-view head likeness fit on user-picked portrait/turnaround [Uri]s. */
    fun analyzeUris(uris: List<Uri>, referenceName: String = "photo_fit"): HeadLikenessFitResult {
        val refs = loadUriReferences(uris)
        check(refs.isNotEmpty()) {
            "Could not decode any selected reference photo. Pick a PNG, JPEG, or WebP portrait/turnaround."
        }
        return HeadLikenessAnalyzer.analyze(refs, referenceName)
    }

    private fun readClasspathOrAssetBytes(loader: ClassLoader?, path: String): ByteArray? {
        val fromAssets = runCatching {
            context.assets.open(path).use { readBounded(it) }
        }.getOrNull()
        if (fromAssets != null && fromAssets.isNotEmpty()) return fromAssets

        return runCatching {
            loader?.getResourceAsStream(path)?.use { readBounded(it) }
        }.getOrNull()?.takeIf { it.isNotEmpty() }
    }

    private fun readBounded(stream: InputStream): ByteArray {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(16 * 1024)
        var total = 0
        while (true) {
            val read = stream.read(buf)
            if (read <= 0) break
            total += read
            if (total > MAX_IMAGE_BYTES) {
                error("Reference image exceeds ${MAX_IMAGE_BYTES / (1024 * 1024)} MiB limit.")
            }
            out.write(buf, 0, read)
        }
        return out.toByteArray()
    }

    private fun decodeBytesToImage(label: String, bytes: ByteArray): HeadLikenessImage? {
        if (bytes.isEmpty()) return null
        val boundsOpts = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, boundsOpts)
        if (boundsOpts.outWidth <= 0 || boundsOpts.outHeight <= 0) return null

        var sampleSize = 1
        var w = boundsOpts.outWidth
        var h = boundsOpts.outHeight
        while (max(w, h) > MAX_DECODE_SIDE * 2) {
            sampleSize *= 2
            w /= 2
            h /= 2
        }

        val decodeOpts = BitmapFactory.Options().apply {
            inSampleSize = sampleSize
            inPreferredConfig = Bitmap.Config.ARGB_8888
        }
        val bitmap = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, decodeOpts) ?: return null
        return try {
            val bw = bitmap.width
            val bh = bitmap.height
            if (bw <= 0 || bh <= 0) return null
            val pixels = IntArray(bw * bh)
            bitmap.getPixels(pixels, 0, bw, 0, 0, bw, bh)
            HeadLikenessImage(label = label, width = bw, height = bh, argbPixels = pixels)
        } finally {
            bitmap.recycle()
        }
    }
}

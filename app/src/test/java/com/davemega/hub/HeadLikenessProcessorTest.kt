package com.davemega.hub

import com.davemega.hub.avatarforge.FaceParam
import com.davemega.hub.avatarforge.HeadLikenessAnalyzer
import com.davemega.hub.avatarforge.HeadLikenessImage
import com.davemega.hub.avatarforge.HeadLikenessProcessor
import java.io.File
import kotlin.math.abs
import kotlin.math.roundToInt
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

class HeadLikenessProcessorTest {

    @Test
    fun sanitizeNameStripsSpecialCharsAndPathTraversal() {
        assertEquals("mylove", HeadLikenessProcessor.sanitizeName("mylove"))
        assertEquals("my_love-01", HeadLikenessProcessor.sanitizeName("../my_love-01.png?dl=1"))
        assertEquals("reference", HeadLikenessProcessor.sanitizeName("///...   "))
    }

    @Test
    fun skinMelaninDistinguishesFairPorcelainFromDeepSkin() {
        val fair = renderSyntheticPortrait(
            label = "fair",
            skinRgb = rgb(232, 206, 198),
            hairRgb = rgb(58, 22, 24),
            eyeRgb = rgb(78, 28, 30),
            lipRgb = rgb(135, 36, 44),
            jawTaper = 0.64f,
            lipHeightFrac = 0.11f,
            eyeTiltOffsetPx = 3,
        )
        val deep = renderSyntheticPortrait(
            label = "deep",
            skinRgb = rgb(98, 66, 48),
            hairRgb = rgb(22, 18, 16),
            eyeRgb = rgb(44, 28, 18),
            lipRgb = rgb(82, 46, 40),
            jawTaper = 0.86f,
            lipHeightFrac = 0.12f,
            eyeTiltOffsetPx = 0,
        )

        val fairFit = HeadLikenessAnalyzer.analyze(listOf(fair), "fair")
        val deepFit = HeadLikenessAnalyzer.analyze(listOf(deep), "deep")

        assertTrue(
            "Expected fair porcelain skinMelanin (${fairFit.skinMelanin}) < deep skinMelanin (${deepFit.skinMelanin})",
            fairFit.skinMelanin + 0.30f < deepFit.skinMelanin,
        )
        assertTrue("Fair melanin should be < 0.30, got ${fairFit.skinMelanin}", fairFit.skinMelanin < 0.30f)
        assertTrue("Deep melanin should be > 0.55, got ${deepFit.skinMelanin}", deepFit.skinMelanin > 0.55f)
    }

    @Test
    fun jawWidthAndEyeTiltAndLipFullnessTrackReferenceGeometry() {
        val narrowV = renderSyntheticPortrait(
            label = "narrow_upturned_full",
            skinRgb = rgb(222, 188, 174),
            hairRgb = rgb(62, 24, 26),
            eyeRgb = rgb(60, 120, 180),
            lipRgb = rgb(165, 58, 68),
            jawTaper = 0.60f,
            lipHeightFrac = 0.12f,
            eyeTiltOffsetPx = 4,
        )
        val broadSquare = renderSyntheticPortrait(
            label = "broad_downturned_thin",
            skinRgb = rgb(222, 188, 174),
            hairRgb = rgb(215, 178, 112),
            eyeRgb = rgb(60, 120, 180),
            lipRgb = rgb(165, 58, 68),
            jawTaper = 0.90f,
            lipHeightFrac = 0.045f,
            eyeTiltOffsetPx = -4,
        )

        val fitA = HeadLikenessAnalyzer.analyze(listOf(narrowV), "narrow")
        val fitB = HeadLikenessAnalyzer.analyze(listOf(broadSquare), "broad")

        assertTrue(
            "Narrow V-jaw (${fitA.faceParams[FaceParam.JAW_WIDTH.index]}) must be lower than broad square jaw (${fitB.faceParams[FaceParam.JAW_WIDTH.index]})",
            fitA.faceParams[FaceParam.JAW_WIDTH.index] < fitB.faceParams[FaceParam.JAW_WIDTH.index] - 0.15f,
        )
        assertTrue(
            "Upturned eyes (${fitA.faceParams[FaceParam.EYE_TILT.index]}) must exceed downturned eyes (${fitB.faceParams[FaceParam.EYE_TILT.index]})",
            fitA.faceParams[FaceParam.EYE_TILT.index] > fitB.faceParams[FaceParam.EYE_TILT.index] + 0.10f,
        )
        assertTrue(
            "Full lips (${fitA.faceParams[FaceParam.LIP_FULLNESS.index]}) must exceed thin lips (${fitB.faceParams[FaceParam.LIP_FULLNESS.index]})",
            fitA.faceParams[FaceParam.LIP_FULLNESS.index] > fitB.faceParams[FaceParam.LIP_FULLNESS.index] + 0.10f,
        )

        // Hair colour separation: burgundy dark vs warm blonde
        val hairA = StudioHexColour.hexToSrgbFloats(fitA.hairHex)!!
        val hairB = StudioHexColour.hexToSrgbFloats(fitB.hairHex)!!
        assertTrue("Burgundy hair should be darker than blonde hair", hairA[0] < hairB[0] && hairA[1] < hairB[1])
        assertTrue("Burgundy hair should have R > B (${fitA.hairHex})", hairA[0] > hairA[2])
    }

    @Test
    fun turnaroundSheetSplitsIntoThreeViewsAndFusesCleanly() {
        val single = renderSyntheticPortrait(
            label = "panel",
            width = 120,
            height = 160,
            skinRgb = rgb(225, 198, 190),
            hairRgb = rgb(64, 24, 26),
            eyeRgb = rgb(88, 28, 32),
            lipRgb = rgb(140, 32, 42),
            jawTaper = 0.66f,
            lipHeightFrac = 0.10f,
            eyeTiltOffsetPx = 3,
        )
        val sheetW = single.width * 3
        val sheetH = single.height
        val sheetPixels = IntArray(sheetW * sheetH)
        for (p in 0 until 3) {
            for (y in 0 until sheetH) {
                System.arraycopy(single.argbPixels, y * single.width, sheetPixels, y * sheetW + p * single.width, single.width)
            }
        }
        val sheet = HeadLikenessImage("turnaround_sheet.jpeg", sheetW, sheetH, sheetPixels)
        val panels = HeadLikenessAnalyzer.extractTurnaroundPanels(sheet)
        assertEquals("3-view horizontal turnaround must split into 3 panels", 3, panels.size)

        val fit = HeadLikenessAnalyzer.analyze(listOf(sheet), "turnaround_test")
        assertEquals(3, fit.viewsAnalyzed)
        assertTrue("Multi-view confidence must be > 0.50, got ${fit.confidence}", fit.confidence > 0.50f)
        assertTrue(fit.summaryLine().contains("turnaround_test"))
    }

    @Test
    fun frontSideBackTurnaroundWeightsFrontalFaceOverBackOfHead() {
        val bgRgb = rgb(105, 112, 120)
        val auburnHair = rgb(108, 42, 36)
        val porcelainSkin = rgb(232, 206, 198)
        val pw = 120
        val ph = 160

        val front = renderSyntheticPortrait(
            label = "front",
            width = pw,
            height = ph,
            skinRgb = porcelainSkin,
            hairRgb = auburnHair,
            eyeRgb = rgb(78, 28, 30),
            lipRgb = rgb(138, 28, 38),
            jawTaper = 0.64f,
            lipHeightFrac = 0.11f,
            eyeTiltOffsetPx = 3,
        )

        // Side profile: auburn hair across back half + smaller side-face skin strip
        val sidePixels = IntArray(pw * ph) { bgRgb }
        for (y in (ph * 0.10f).toInt()..(ph * 0.88f).toInt()) {
            for (x in (pw * 0.22f).toInt()..(pw * 0.80f).toInt()) {
                sidePixels[y * pw + x] = auburnHair
            }
        }
        for (y in (ph * 0.24f).toInt()..(ph * 0.78f).toInt()) {
            for (x in (pw * 0.24f).toInt()..(pw * 0.46f).toInt()) {
                sidePixels[y * pw + x] = porcelainSkin
            }
        }

        // Back of head: auburn hair mass only, zero facial skin
        val backPixels = IntArray(pw * ph) { bgRgb }
        for (y in (ph * 0.10f).toInt()..(ph * 0.90f).toInt()) {
            for (x in (pw * 0.18f).toInt()..(pw * 0.82f).toInt()) {
                backPixels[y * pw + x] = auburnHair
            }
        }

        val sheetW = pw * 3
        val sheetPixels = IntArray(sheetW * ph) { bgRgb }
        val panelsSrc = listOf(front.argbPixels, sidePixels, backPixels)
        for ((pIdx, src) in panelsSrc.withIndex()) {
            for (y in 0 until ph) {
                System.arraycopy(src, y * pw, sheetPixels, y * sheetW + pIdx * pw, pw)
            }
        }
        val sheet = HeadLikenessImage("elenith_fsb.png", sheetW, ph, sheetPixels)
        val fit = HeadLikenessAnalyzer.analyze(listOf(sheet), "elenith")

        assertEquals(3, fit.viewsAnalyzed)
        val frontReport = fit.perViewReports.firstOrNull { it.label.endsWith("#left34") }
        val backReport = fit.perViewReports.firstOrNull { it.label.endsWith("#right34") }
        assertNotNull("Expected left panel report", frontReport)
        assertNotNull("Expected right panel report", backReport)
        assertEquals("Frontal left panel must receive primary weight 1.0", 1.0f, frontReport!!.panelWeight, 0.01f)
        assertTrue(
            "Back-of-head right panel must be demoted to hair-only weight (<= 0.10), got ${backReport!!.panelWeight}",
            backReport.panelWeight <= 0.10f,
        )
        assertTrue(
            "Porcelain skin melanin must remain fair (< 0.25) and not be darkened by auburn hair, got ${fit.skinMelanin}",
            fit.skinMelanin < 0.25f,
        )
        val hairSrgb = StudioHexColour.hexToSrgbFloats(fit.hairHex)!!
        assertTrue("Auburn hair must have R > B (#${fit.hairHex})", hairSrgb[0] > hairSrgb[2])
    }

    @Test
    fun applyToProducesValidAdultAvatarSpecWithinSafeBounds() {
        val portrait = renderSyntheticPortrait(
            label = "gothic_ref",
            skinRgb = rgb(230, 204, 198),
            hairRgb = rgb(68, 24, 28),
            eyeRgb = rgb(95, 26, 30),
            lipRgb = rgb(138, 28, 38),
            jawTaper = 0.64f,
            lipHeightFrac = 0.10f,
            eyeTiltOffsetPx = 3,
        )
        val fit = HeadLikenessAnalyzer.analyze(listOf(portrait), "mylove")
        val base = AppearanceSelection()
        val applied = fit.applyTo(base, strength = 0.85f, applyColours = true, applyMakeupHint = true)

        assertEquals(AppearanceSelection.FACE_SLIDERS, applied.face.size)
        assertNotNull(applied.customHairHex)
        assertNotNull(applied.customEyeHex)
        assertTrue("Hair hex must be 6 chars", applied.customHairHex!!.length == 6)
        assertTrue("Eye hex must be 6 chars", applied.customEyeHex!!.length == 6)
        assertFalse("Outfit must remain preserved", applied.outfit != base.outfit)

        val spec = applied.toSpec()
        assertTrue("Adults-only invariant preserved", spec.ageYears >= 18f)
        for (i in 0 until FaceParam.COUNT) {
            assertTrue("Face param $i must be finite and in [-1, 1]", spec.face[i].isFinite() && abs(spec.face[i]) <= 1f)
        }
    }

    @Test
    fun bundledMyloveReferencesExcludeUiMockupAndAnalyzeRealImages() {
        val assetDir = File("src/main/assets/head-references/mylove")
        assertTrue("Expected bundled asset dir at ${assetDir.absolutePath}", assetDir.isDirectory)
        // Verify external UI mockup screenshot was removed (AGENTS.md Rule 5 compliance)
        assertFalse(
            "UI mockup screenshot photo_1.png must NOT be bundled in head-references/mylove",
            File(assetDir, "photo_1.png").exists(),
        )

        val images = HeadLikenessProcessor.BUNDLED_MYLOVE_FILES.map { fileName ->
            val file = File(assetDir, fileName)
            assertTrue("Expected bundled reference ${file.absolutePath}", file.isFile)
            decodeImageViaJdkImageIo(file)
        }

        val fit = HeadLikenessAnalyzer.analyze(images, "mylove")
        // turnaround_sheet.jpeg splits into 3 panels + photo_2.png full-body = 4 analysed views
        assertTrue("Expected multi-view fit (>= 3 views), got ${fit.viewsAnalyzed}", fit.viewsAnalyzed >= 3)
        assertTrue("Expected fair skin melanin < 0.42 on mylove refs, got ${fit.skinMelanin}", fit.skinMelanin < 0.42f)
        val hairSrgb = StudioHexColour.hexToSrgbFloats(fit.hairHex)!!
        assertTrue(
            "Expected dark burgundy/auburn hair (R > B and dark luminance) on mylove refs, got #${fit.hairHex}",
            hairSrgb[0] > hairSrgb[2] && hairSrgb[1] < 0.35f,
        )
        assertTrue("Confidence should be meaningful (> 0.45), got ${fit.confidence}", fit.confidence > 0.45f)
    }

    private fun decodeImageViaJdkImageIo(file: File): HeadLikenessImage {
        val imageIoClass = Class.forName("javax.imageio.ImageIO")
        val readMethod = imageIoClass.getMethod("read", File::class.java)
        val buffered = readMethod.invoke(null, file)
        assertNotNull("Failed to decode ${file.name} via JDK ImageIO", buffered)
        val imgClass = buffered!!.javaClass
        val w = imgClass.getMethod("getWidth").invoke(buffered) as Int
        val h = imgClass.getMethod("getHeight").invoke(buffered) as Int
        val pixels = IntArray(w * h)
        val getRgb = imgClass.getMethod(
            "getRGB",
            Int::class.java,
            Int::class.java,
            Int::class.java,
            Int::class.java,
            IntArray::class.java,
            Int::class.java,
            Int::class.java,
        )
        getRgb.invoke(buffered, 0, 0, w, h, pixels, 0, w)
        return HeadLikenessImage(file.name, w, h, pixels)
    }

    private fun rgb(r: Int, g: Int, b: Int): Int =
        (0xFF shl 24) or ((r and 0xFF) shl 16) or ((g and 0xFF) shl 8) or (b and 0xFF)

    /**
     * Renders a deterministic synthetic frontal head portrait with controllable skin tone, hair
     * colour, eye colour, canthal tilt, lip thickness, and jaw-to-cheekbone taper.
     */
    private fun renderSyntheticPortrait(
        label: String,
        width: Int = 160,
        height: Int = 200,
        skinRgb: Int,
        hairRgb: Int,
        eyeRgb: Int,
        lipRgb: Int,
        jawTaper: Float,
        lipHeightFrac: Float,
        eyeTiltOffsetPx: Int,
    ): HeadLikenessImage {
        val bgRgb = rgb(105, 112, 120)
        val pixels = IntArray(width * height) { bgRgb }
        val cx = width / 2f
        val faceTop = (height * 0.24f).roundToInt()
        val faceBottom = (height * 0.80f).roundToInt()
        val faceH = (faceBottom - faceTop).toFloat()
        val maxHalfW = width * 0.27f

        // Hair halo around crown and sides
        for (y in (height * 0.08f).toInt()..(height * 0.90f).toInt()) {
            val ny = (y - height * 0.45f) / (height * 0.42f)
            val hairHalfW = (width * 0.38f) * (1f - 0.18f * ny * ny)
            for (x in 0 until width) {
                if (abs(x - cx) <= hairHalfW && y >= (height * 0.10f).toInt()) {
                    pixels[y * width + x] = hairRgb
                }
            }
        }

        // Sculpted face oval with controllable jaw taper
        for (y in faceTop..faceBottom) {
            val t = (y - faceTop) / faceH // 0 = hairline, 0.5 = cheekbones, 1.0 = chin
            val halfW = when {
                t < 0.20f -> maxHalfW * (0.78f + 0.22f * (t / 0.20f))
                t < 0.55f -> maxHalfW
                else -> {
                    val u = (t - 0.55f) / 0.45f
                    maxHalfW * (1f - u * (1f - jawTaper * 0.85f))
                }
            }
            for (x in 0 until width) {
                if (abs(x - cx) <= halfW) {
                    // Subtle nasal bridge highlight along centreline
                    val sr = (skinRgb ushr 16) and 0xFF
                    val sg = (skinRgb ushr 8) and 0xFF
                    val sb = skinRgb and 0xFF
                    val bridgeBoost = if (t in 0.36f..0.60f && abs(x - cx) <= maxHalfW * 0.14f) 14 else 0
                    pixels[y * width + x] = rgb(
                        (sr + bridgeBoost).coerceIn(0, 255),
                        (sg + bridgeBoost).coerceIn(0, 255),
                        (sb + bridgeBoost).coerceIn(0, 255),
                    )
                }
            }
        }

        // Bilateral eyes with controllable outer-corner canthal tilt
        val eyeBaseY = faceTop + (faceH * 0.40f).roundToInt()
        val eyeHalfH = maxOf(3, (faceH * 0.055f).roundToInt())
        val eyeHalfW = maxOf(6, (maxHalfW * 0.25f).roundToInt())
        val leftEyeCx = (cx - maxHalfW * 0.44f).roundToInt()
        val rightEyeCx = (cx + maxHalfW * 0.44f).roundToInt()

        for (dx in -eyeHalfW..eyeHalfW) {
            // Left eye: outer corner is dx < 0; positive eyeTiltOffsetPx raises outer corner (smaller Y)
            val leftSlope = (dx.toFloat() / eyeHalfW) * eyeTiltOffsetPx
            val lyCenter = eyeBaseY + leftSlope.roundToInt()
            for (dy in -eyeHalfH..eyeHalfH) {
                val py = (lyCenter + dy).coerceIn(0, height - 1)
                val px = (leftEyeCx + dx).coerceIn(0, width - 1)
                pixels[py * width + px] = eyeRgb
            }
            // Right eye: outer corner is dx > 0
            val rightSlope = -(dx.toFloat() / eyeHalfW) * eyeTiltOffsetPx
            val ryCenter = eyeBaseY + rightSlope.roundToInt()
            for (dy in -eyeHalfH..eyeHalfH) {
                val py = (ryCenter + dy).coerceIn(0, height - 1)
                val px = (rightEyeCx + dx).coerceIn(0, width - 1)
                pixels[py * width + px] = eyeRgb
            }
        }

        // Lips with controllable vertical fullness
        val lipCenterY = faceTop + (faceH * 0.76f).roundToInt()
        val lipHalfH = maxOf(2, (faceH * lipHeightFrac * 0.5f).roundToInt())
        val lipHalfW = maxOf(6, (maxHalfW * 0.34f).roundToInt())
        for (y in (lipCenterY - lipHalfH)..(lipCenterY + lipHalfH)) {
            for (x in (cx.roundToInt() - lipHalfW)..(cx.roundToInt() + lipHalfW)) {
                if (y in 0 until height && x in 0 until width) {
                    pixels[y * width + x] = lipRgb
                }
            }
        }

        return HeadLikenessImage(label = label, width = width, height = height, argbPixels = pixels)
    }
}

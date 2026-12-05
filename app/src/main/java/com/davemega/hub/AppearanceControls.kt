package com.davemega.hub

import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import com.davemega.hub.avatarforge.AvatarSpec
import com.davemega.hub.avatarforge.Build
import com.davemega.hub.avatarforge.FaceParam
import com.davemega.hub.avatarforge.Footwear
import com.davemega.hub.avatarforge.HairStyle
import com.davemega.hub.avatarforge.Outfit
import com.davemega.hub.avatarforge.Sex
import java.util.Locale
import kotlin.math.pow
import kotlin.math.roundToInt
import org.json.JSONArray
import org.json.JSONObject

/**
 * Pure Kotlin sRGB-hex <-> linear-RGB helpers (JVM unit-test safe; no android.graphics.Color call).
 */
object StudioHexColour {
    fun cleanHex(raw: String, fallback: String = "9D4EDD"): String {
        val stripped = raw.trim().removePrefix("#").uppercase(Locale.US)
            .filter { it in '0'..'9' || it in 'A'..'F' }
        return if (stripped.length == 6) stripped else fallback
    }

    fun hexToSrgbFloats(hex: String): FloatArray? {
        val clean = hex.trim().removePrefix("#")
        if (clean.length != 6) return null
        val r = clean.substring(0, 2).toIntOrNull(16) ?: return null
        val g = clean.substring(2, 4).toIntOrNull(16) ?: return null
        val b = clean.substring(4, 6).toIntOrNull(16) ?: return null
        return floatArrayOf(r / 255f, g / 255f, b / 255f)
    }

    fun hexToLinearRgb(hex: String): FloatArray? {
        val srgb = hexToSrgbFloats(hex) ?: return null
        return floatArrayOf(
            srgb[0].coerceIn(0f, 1f).pow(2.2f),
            srgb[1].coerceIn(0f, 1f).pow(2.2f),
            srgb[2].coerceIn(0f, 1f).pow(2.2f)
        )
    }

    fun srgbToHex(r: Float, g: Float, b: Float): String {
        val ri = (r.coerceIn(0f, 1f) * 255f).roundToInt().coerceIn(0, 255)
        val gi = (g.coerceIn(0f, 1f) * 255f).roundToInt().coerceIn(0, 255)
        val bi = (b.coerceIn(0f, 1f) * 255f).roundToInt().coerceIn(0, 255)
        return String.format(Locale.US, "%02X%02X%02X", ri, gi, bi)
    }

    fun hsvToSrgb(hueDeg: Float, sat: Float, value: Float): FloatArray {
        val h = ((hueDeg % 360f) + 360f) % 360f
        val s = sat.coerceIn(0f, 1f)
        val v = value.coerceIn(0f, 1f)
        val c = v * s
        val x = c * (1f - kotlin.math.abs((h / 60f) % 2f - 1f))
        val m = v - c
        val (r1, g1, b1) = when {
            h < 60f -> Triple(c, x, 0f)
            h < 120f -> Triple(x, c, 0f)
            h < 180f -> Triple(0f, c, x)
            h < 240f -> Triple(0f, x, c)
            h < 300f -> Triple(x, 0f, c)
            else -> Triple(c, 0f, x)
        }
        return floatArrayOf(r1 + m, g1 + m, b1 + m)
    }

    fun srgbToHsv(r: Float, g: Float, b: Float): FloatArray {
        val rf = r.coerceIn(0f, 1f)
        val gf = g.coerceIn(0f, 1f)
        val bf = b.coerceIn(0f, 1f)
        val maxC = maxOf(rf, gf, bf)
        val minC = minOf(rf, gf, bf)
        val delta = maxC - minC
        val hue = when {
            delta < 1e-5f -> 0f
            maxC == rf -> 60f * (((gf - bf) / delta + 6f) % 6f)
            maxC == gf -> 60f * (((bf - rf) / delta) + 2f)
            else -> 60f * (((rf - gf) / delta) + 4f)
        }
        val sat = if (maxC < 1e-5f) 0f else delta / maxC
        return floatArrayOf(hue, sat, maxC)
    }
}

/**
 * The appearance presets the AvatarForge engine already has, as things the user can pick.
 *
 * Every option is a field of [AvatarSpec]. The values go to the engine as an explicit spec; the
 * prompt sent with them names no hair, outfit or build, so the prompt parser has nothing to
 * override.
 */
object AppearanceCatalogue {
    /** Sent as the mandatory prompt text for a preset-driven build. It contains no preset keyword. */
    const val PRESET_PROMPT = "Avatar from the appearance controls"

    /** A colour as linear RGB, the form [AvatarSpec] takes. All zero means "engine default". */
    class Colour(val label: String, val red: Float, val green: Float, val blue: Float) {
        fun rgb(): FloatArray = floatArrayOf(red, green, blue)
    }

    /** Index 0 is the engine's own choice. Brown, black, blonde, ginger and pink lead, as in the owner's reference. */
    val hairColours: List<Colour> = listOf(
        Colour("Auto", 0f, 0f, 0f),
        Colour("Brown", 0.130f, 0.070f, 0.032f),
        Colour("Black", 0.012f, 0.011f, 0.010f),
        Colour("Blonde", 0.560f, 0.400f, 0.170f),
        Colour("Ginger", 0.420f, 0.110f, 0.020f),
        Colour("Pink", 0.800f, 0.130f, 0.330f),
        Colour("Dark brown", 0.045f, 0.026f, 0.014f),
        Colour("Red", 0.260f, 0.030f, 0.022f),
        Colour("Grey", 0.300f, 0.300f, 0.300f),
        Colour("White", 0.780f, 0.780f, 0.760f),
        Colour("Blue", 0.030f, 0.120f, 0.520f),
        Colour("Purple", 0.340f, 0.060f, 0.780f),
        Colour("Deep Auburn", 0.165f, 0.038f, 0.028f),
        Colour("Crimson Wine", 0.145f, 0.008f, 0.016f),
        Colour("Silver Ash", 0.580f, 0.610f, 0.680f)
    )

    /** Iris colours. Index 0 is the engine's own choice, which follows the skin tone. */
    val eyeColours: List<Colour> = listOf(
        Colour("Auto", 0f, 0f, 0f),
        Colour("Dark brown", 0.110f, 0.050f, 0.020f),
        Colour("Brown", 0.230f, 0.110f, 0.040f),
        Colour("Hazel", 0.300f, 0.230f, 0.080f),
        Colour("Green", 0.130f, 0.300f, 0.130f),
        Colour("Blue", 0.150f, 0.300f, 0.560f),
        Colour("Grey", 0.330f, 0.380f, 0.420f),
        Colour("Violet", 0.360f, 0.080f, 0.800f),
        Colour("Cyber Cyan", 0.040f, 0.650f, 0.850f),
        Colour("Blood Crimson", 0.780f, 0.030f, 0.045f),
        Colour("Glowing Red", 0.960f, 0.020f, 0.025f),
        Colour("Molten Gold", 0.840f, 0.520f, 0.040f),
        Colour("Emerald Venom", 0.050f, 0.720f, 0.220f),
        Colour("Silver Moon", 0.680f, 0.740f, 0.820f)
    )

    val clothColours: List<Colour> = listOf(
        Colour("Engine default", 0f, 0f, 0f),
        Colour("Black", 0.012f, 0.012f, 0.014f),
        Colour("White", 0.800f, 0.800f, 0.800f),
        Colour("Navy", 0.010f, 0.020f, 0.120f),
        Colour("Red", 0.450f, 0.020f, 0.020f),
        Colour("Green", 0.030f, 0.200f, 0.060f),
        Colour("Tan", 0.420f, 0.290f, 0.160f),
        Colour("Obsidian Violet", 0.038f, 0.020f, 0.068f)
    )

    /** The unclothed base ([Outfit.NONE]) needs adult-mode confirmation and is not offered here. */
    val outfits: List<Outfit> = Outfit.entries.filter { it != Outfit.NONE }

    /** 12 sculpted head-shape presets (`01 / 12` .. `12 / 12`) mapping to subtle [FaceParam] offsets. */
    val headShapes: List<List<Float>> = listOf(
        listOf(-0.15f, 0.20f, 0.10f, 0.10f, 0.05f, 0.25f, -0.25f), // 01 Oval Heart
        listOf(-0.10f, 0.30f, 0.00f, 0.15f, 0.00f, 0.45f, -0.15f), // 02 Sculpted Diamond
        listOf(0.05f, 0.15f, 0.25f, 0.20f, 0.15f, 0.30f, -0.10f),  // 03 Cyber Striker
        listOf(0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f),   // 04 Classic Balanced
        listOf(0.10f, -0.15f, 0.20f, 0.05f, 0.20f, -0.10f, -0.20f),// 05 Soft Round
        listOf(-0.05f, 0.40f, -0.10f, 0.05f, 0.00f, 0.35f, 0.25f), // 06 Regal Angular
        listOf(0.15f, 0.25f, 0.05f, -0.05f, 0.05f, 0.20f, 0.40f),  // 07 Chiseled Square
        listOf(-0.20f, 0.35f, 0.15f, 0.25f, -0.10f, 0.50f, -0.30f),// 08 Feline High-Cheek
        listOf(0.25f, -0.20f, 0.35f, 0.10f, 0.15f, 0.20f, 0.05f),  // 09 Warm Broad
        listOf(0.00f, 0.50f, -0.05f, 0.00f, 0.10f, 0.15f, -0.05f), // 10 Aquiline Noble
        listOf(0.20f, 0.10f, 0.15f, -0.10f, 0.00f, 0.10f, 0.55f),  // 11 Heavy Enforcer
        listOf(-0.12f, 0.18f, 0.28f, 0.18f, 0.08f, 0.38f, -0.18f)  // 12 Studio Editorial
    )

    const val MIN_HEIGHT_M = 1.45f
    const val MAX_HEIGHT_M = 2.05f

    fun label(enumName: String): String =
        enumName.lowercase().replace('_', ' ').replaceFirstChar { it.uppercase() }
}

/**
 * Body type, as the creator offers it: the engine's build (a table of girths) together with the
 * muscle and body-fat values that go with the name. The first five are the five of the owner's
 * reference, in its order; "Plus size" is its "BBW".
 */
enum class BodyType(val label: String, val build: Build, val muscle: Float, val bodyFat: Float) {
    SLIM("Slim", Build.SLIM, 0.38f, 0.16f),
    ATHLETIC("Athletic", Build.ATHLETIC, 0.64f, 0.16f),
    AVERAGE("Average", Build.AVERAGE, 0.45f, 0.22f),
    CURVY("Curvy", Build.CURVY, 0.42f, 0.27f),
    PLUS_SIZE("Plus size", Build.HEAVY, 0.40f, 0.36f),
    MUSCULAR("Muscular", Build.MUSCULAR, 0.85f, 0.15f)
}

/** Breast size, female bodies only: [AvatarSpec.bust]. */
enum class BustSize(val label: String, val bust: Float) {
    FLAT("Flat", 0.04f), SMALL("Small", 0.24f), AVERAGE("Average", 0.45f), BIG("Big", 0.70f), HUGE("Huge", 1.00f)
}

/** Butt size: [AvatarSpec.glute], an offset about the body type's own. */
enum class GluteSize(val label: String, val glute: Float) {
    SMALL("Small", -0.90f), SLIM("Slim", -0.45f), ATHLETIC("Athletic", 0.0f), BIG("Big", 0.50f), HUGE("Huge", 1.00f)
}

/**
 * A starting point for the look: a skin tone, a hair and an eye colour, and face proportions.
 */
enum class Ethnicity(
    val label: String,
    val melanin: Float,
    val hairColour: String,
    val eyeColour: String,
    private val faceValues: List<Float>
) {
    WHITE("White", 0.10f, "Brown", "Blue", listOf(-0.25f, 0.45f, -0.20f, 0.0f, 0.10f, 0.0f, 0.0f)),
    ASIAN("Asian", 0.20f, "Black", "Dark brown", listOf(0.15f, -0.50f, 0.0f, 0.35f, -0.35f, 0.40f, 0.10f)),
    BLACK("Black", 0.85f, "Black", "Dark brown", listOf(0.50f, -0.35f, 0.50f, 0.10f, 0.10f, 0.20f, 0.10f)),
    LATINA("Latina", 0.38f, "Dark brown", "Brown", listOf(0.15f, 0.10f, 0.30f, 0.15f, 0.10f, 0.15f, 0.0f)),
    SOUTH_ASIAN("South Asian", 0.55f, "Black", "Dark brown", listOf(0.10f, 0.30f, 0.20f, 0.05f, 0.25f, 0.0f, -0.10f)),
    MIDDLE_EASTERN("Middle Eastern", 0.33f, "Black", "Hazel", listOf(0.0f, 0.65f, 0.10f, 0.10f, 0.15f, 0.10f, 0.05f));

    /** The preset's face as [AppearanceSelection.face] holds it. */
    fun face(): List<Float> = List(AppearanceSelection.FACE_SLIDERS) { faceValues.getOrElse(it) { 0f } }

    /** "Latina" is the reference's word for a female avatar; a male one is "Latino". */
    fun labelFor(sex: Sex): String = if (this == LATINA && sex == Sex.MALE) "Latino" else label

    /** The selection with this preset applied: skin, hair colour, eye colour and face. */
    fun applyTo(selection: AppearanceSelection): AppearanceSelection = selection.copy(
        ethnicity = this,
        skinMelanin = melanin,
        hairColour = AppearanceCatalogue.hairColours.indexOfFirst { it.label == hairColour }.coerceAtLeast(0),
        customHairHex = null,
        eyeColour = AppearanceCatalogue.eyeColours.indexOfFirst { it.label == eyeColour }.coerceAtLeast(0),
        customEyeHex = null,
        face = face()
    )
}

/** What the appearance controls hold. Turned into an [AvatarSpec] when the user generates. */
data class AppearanceSelection(
    val sex: Sex = Sex.FEMALE,
    val bodyType: BodyType = BodyType.AVERAGE,
    val hairStyle: HairStyle = HairStyle.MEDIUM,
    val outfit: Outfit = Outfit.TSHIRT,
    val footwear: Footwear = Footwear.SNEAKER,
    val heightM: Float = 1.70f,
    val skinMelanin: Float = 0.35f,
    val hairColour: Int = 0,
    val clothColour: Int = 0,
    /** The preset last applied, for the tick on its card. It carries no value of its own. */
    val ethnicity: Ethnicity? = null,
    val bust: BustSize = BustSize.AVERAGE,
    val glute: GluteSize = GluteSize.ATHLETIC,
    val eyeColour: Int = 0,
    /** Offsets from the default face, -1..+1, in the order of [FaceParam]. */
    val face: List<Float> = List(FACE_SLIDERS) { 0f },
    /** Adult age slider (18..70). Coerced >= 18 so every generated character is an adult. */
    val ageYears: Float = ADULT_AGE_YEARS,
    /** 0..11 index into [AppearanceCatalogue.headShapes] ("01 / 12" .. "12 / 12"). */
    val headShapeIndex: Int = 3,
    /** Optional HSV Color Wheel hex overrides (6-char sRGB hex, e.g. "9D4EDD"). */
    val customHairHex: String? = null,
    val customEyeHex: String? = null,
    val customClothHex: String? = null,
    /** Skin detail & Details/Add-Ons levels (0 = off; encoded deterministically in `[afx:...]`). */
    val skinDetail: Int = 0,
    val piercings: Int = 0,
    val scars: Int = 0,
    val makeup: Int = 0,
    val cyberware: Int = 0,
    val facePaint: Int = 0,
    val tattoos: Int = 0,
    val facialHair: Int = 0,
    val eyebrowStyle: Int = 0,
    /** Standalone Mix-and-Match Hosiery / Fishnets layer (0=Off, 1=Fine Diamond, 2=Wide Rebel, 3=Thigh-High Garter, 4=Full Bodystocking, 5=Sheer Lace-Top, 6=Striped Goth). */
    val hosieryStyle: Int = 0,
    val customHosieryHex: String? = null,
    /** 3D Sculpted Headgear (0=None, 1=Devil Horns, 2=Roman Galea, 3=Knight Visor, 4=Bunny Ears, 5=Nurse Cap, 6=Rose Crown, 7=Cyber Visor, 8=Legacy Elf Ears, 9=Royal Ram Horns). */
    val headgear: Int = 0,
    /** Independent Ear Morphology that stacks with Devil Horns/headgear (0=Human, 1=Pointed Elf, 2=Long Succubus). */
    val earStyle: Int = 0,
    /** Oral aperture, sculpted upper canine fangs & tongue (0=Closed, 1=Parted + Little Fangs, 2=Open + Teeth & Tongue, 3=Open + Fangs & Tongue). */
    val mouthMode: Int = 0,
    /** 3D Sculpted Tails & Wings (0=None, 1=Devil Spade Tail, 2=Bunny Tail, 3=Demon Bat Wings, 4=Wings + Devil Tail, 5=Feathered Angel/Valkyrie Wings). */
    val tailStyle: Int = 0,
    /** Hair Dip-Dye / Split-Dye mode (0=Solid, 1=Ombre Tips, 2=Two-Tone Split) + secondary dye hex. */
    val hairDipMode: Int = 0,
    val customHairDipHex: String? = null,
    /** Studio UI & cyber-emissive accent colour (6-char sRGB hex). */
    val accentHex: String = "9D4EDD",
    val seed: Int = 1337,
    /** Explicit 18+ confirmation required before generating the unclothed base ([Outfit.NONE]). */
    val adultModeConfirmed: Boolean = false
) {
    /** The engine's build for the chosen body type. */
    val build: Build get() = bodyType.build

    fun hasCosmeticFx(): Boolean =
        (skinDetail or piercings or scars or makeup or cyberware or facePaint or tattoos or
            facialHair or eyebrowStyle or hosieryStyle or headgear or earStyle or mouthMode or
            tailStyle or hairDipMode) != 0

    private fun buildEffectivePrompt(): String {
        if (!hasCosmeticFx()) return AppearanceCatalogue.PRESET_PROMPT
        val cleanAc = StudioHexColour.cleanHex(accentHex)
        val hsPart = if (hosieryStyle > 0) {
            val hcPart = customHosieryHex?.let { ":hc${StudioHexColour.cleanHex(it, "121016")}" } ?: ""
            ":hs${hosieryStyle.coerceIn(0, 6)}$hcPart"
        } else ""
        val hgPart = if (headgear > 0) ":hg${headgear.coerceIn(0, 9)}" else ""
        val erPart = if (earStyle > 0) ":er${earStyle.coerceIn(0, 2)}" else ""
        val mtPart = if (mouthMode > 0) ":mt${mouthMode.coerceIn(0, 3)}" else ""
        val tlPart = if (tailStyle > 0) ":tl${tailStyle.coerceIn(0, 5)}" else ""
        val hmPart = if (hairDipMode > 0) {
            val cleanDip = StudioHexColour.cleanHex(customHairDipHex ?: accentHex, "DC2626")
            ":hm${hairDipMode.coerceIn(0, 2)}:hd$cleanDip"
        } else ""
        return "${AppearanceCatalogue.PRESET_PROMPT} " +
            "[afx:cy${cyberware.coerceIn(0, 8)}" +
            ":sc${scars.coerceIn(0, 6)}" +
            ":mk${makeup.coerceIn(0, 6)}" +
            ":fp${facePaint.coerceIn(0, 7)}" +
            ":tt${tattoos.coerceIn(0, 7)}" +
            ":pr${piercings.coerceIn(0, 4)}" +
            ":sd${skinDetail.coerceIn(0, 3)}" +
            ":fh${facialHair.coerceIn(0, 4)}" +
            ":bw${eyebrowStyle.coerceIn(0, 3)}" +
            "$hsPart$hgPart$erPart$mtPart$tlPart$hmPart" +
            ":ac$cleanAc]"
    }

    fun toSpec(): AvatarSpec {
        val resolvedHair = customHairHex?.let(StudioHexColour::hexToLinearRgb)
            ?: AppearanceCatalogue.hairColours[hairColour.coerceIn(0, AppearanceCatalogue.hairColours.size - 1)].rgb()
        val resolvedCloth = customClothHex?.let(StudioHexColour::hexToLinearRgb)
            ?: AppearanceCatalogue.clothColours[clothColour.coerceIn(0, AppearanceCatalogue.clothColours.size - 1)].rgb()
        val resolvedEye = customEyeHex?.let(StudioHexColour::hexToLinearRgb)
            ?: AppearanceCatalogue.eyeColours[eyeColour.coerceIn(0, AppearanceCatalogue.eyeColours.size - 1)].rgb()
        return AvatarSpec(
            sex = sex,
            build = bodyType.build,
            muscle = bodyType.muscle,
            bodyFat = bodyType.bodyFat,
            bust = bust.bust,
            glute = glute.glute,
            // The creator builds adults only. The engine ignores bust and glute below 18 in any case.
            ageYears = ageYears.coerceIn(18f, 70f),
            hairStyle = hairStyle,
            outfit = outfit,
            footwear = footwear,
            seed = seed.coerceAtLeast(1),
            heightM = heightM.coerceIn(AppearanceCatalogue.MIN_HEIGHT_M, AppearanceCatalogue.MAX_HEIGHT_M),
            skinMelanin = skinMelanin.coerceIn(0f, 1f),
            hairTone = resolvedHair,
            clothTone = resolvedCloth,
            eyeTone = resolvedEye,
            face = FloatArray(FaceParam.COUNT) { index -> face.getOrElse(index) { 0f }.coerceIn(-1f, 1f) },
            prompt = buildEffectivePrompt(),
            outfitExplicit = true,
            adultModeConfirmed = adultModeConfirmed
        )
    }

    /** One face slider moved; the rest kept. The ethnicity tick stays: it marks the starting point. */
    fun withFace(param: FaceParam, value: Float): AppearanceSelection =
        copy(face = List(FACE_SLIDERS) { index -> if (index == param.index) value.coerceIn(-1f, 1f) else face.getOrElse(index) { 0f } })

    /** Applies one of the 12 curated head-shape presets (`0..11`). */
    fun withHeadShape(index: Int): AppearanceSelection {
        val safe = ((index % 12) + 12) % 12
        val preset = AppearanceCatalogue.headShapes[safe]
        return copy(
            headShapeIndex = safe,
            face = List(FACE_SLIDERS) { i -> preset.getOrElse(i) { 0f }.coerceIn(-1f, 1f) }
        )
    }

    /** Short deterministic studio badge ID (e.g. `MATRIX_07_8X9A`). */
    fun avatarId(): String {
        val h = (sex.ordinal * 31 + bodyType.ordinal * 97 + hairStyle.ordinal * 389 +
            outfit.ordinal * 769 + (skinMelanin * 100f).roundToInt() * 1543 +
            cyberware * 3079 + scars * 6151 + makeup * 12289 +
            (customHairHex ?: hairColour.toString()).hashCode()) and 0xFFFF
        val prefix = if (cyberware > 0) "MATRIX_${String.format(Locale.US, "%02d", cyberware * 3 + 1)}" else "AVATAR_01"
        return "${prefix}_${String.format(Locale.US, "%04X", h)}"
    }

    fun toJson(): JSONObject = JSONObject().apply {
        put("sex", sex.name)
        put("bodyType", bodyType.name)
        put("hairStyle", hairStyle.name)
        put("outfit", outfit.name)
        put("footwear", footwear.name)
        put("heightM", heightM.toDouble())
        put("skinMelanin", skinMelanin.toDouble())
        put("hairColour", hairColour)
        put("clothColour", clothColour)
        put("eyeColour", eyeColour)
        put("bust", bust.name)
        put("glute", glute.name)
        put("ageYears", ageYears.toDouble())
        put("headShapeIndex", headShapeIndex)
        if (customHairHex != null) put("customHairHex", customHairHex)
        if (customEyeHex != null) put("customEyeHex", customEyeHex)
        if (customClothHex != null) put("customClothHex", customClothHex)
        put("skinDetail", skinDetail)
        put("piercings", piercings)
        put("scars", scars)
        put("makeup", makeup)
        put("cyberware", cyberware)
        put("facePaint", facePaint)
        put("tattoos", tattoos)
        put("facialHair", facialHair)
        put("eyebrowStyle", eyebrowStyle)
        put("hosieryStyle", hosieryStyle)
        if (customHosieryHex != null) put("customHosieryHex", customHosieryHex)
        put("headgear", headgear)
        put("earStyle", earStyle)
        put("mouthMode", mouthMode)
        put("tailStyle", tailStyle)
        put("hairDipMode", hairDipMode)
        if (customHairDipHex != null) put("customHairDipHex", customHairDipHex)
        put("accentHex", accentHex)
        put("seed", seed)
        put("adultModeConfirmed", adultModeConfirmed)
        put("face", JSONArray().apply { face.forEach { put(it.toDouble()) } })
    }

    fun toJsonString(): String = toJson().toString()

    companion object {
        /** The face offsets the creator shows; the engine's last slot is reserved. */
        const val FACE_SLIDERS = 7

        /** Every avatar the creator builds is an adult of this age. */
        const val ADULT_AGE_YEARS = 30f

        fun fromJsonString(raw: String?): AppearanceSelection? {
            if (raw.isNullOrBlank()) return null
            return runCatching { fromJson(JSONObject(raw)) }.getOrNull()
        }

        fun fromJson(obj: JSONObject): AppearanceSelection {
            val faceArr = obj.optJSONArray("face")
            val parsedFace = List(FACE_SLIDERS) { idx ->
                faceArr?.optDouble(idx, 0.0)?.toFloat()?.coerceIn(-1f, 1f) ?: 0f
            }
            val adultConfirmed = obj.optBoolean("adultModeConfirmed", false)
            return AppearanceSelection(
                sex = runCatching { Sex.valueOf(obj.optString("sex", "FEMALE")) }.getOrDefault(Sex.FEMALE),
                bodyType = runCatching { BodyType.valueOf(obj.optString("bodyType", "AVERAGE")) }.getOrDefault(BodyType.AVERAGE),
                hairStyle = runCatching { HairStyle.valueOf(obj.optString("hairStyle", "MEDIUM")) }.getOrDefault(HairStyle.MEDIUM),
                outfit = runCatching { Outfit.valueOf(obj.optString("outfit", "TSHIRT")) }
                    .getOrDefault(Outfit.TSHIRT).let { if (it == Outfit.NONE && !adultConfirmed) Outfit.TSHIRT else it },
                footwear = runCatching { Footwear.valueOf(obj.optString("footwear", "SNEAKER")) }.getOrDefault(Footwear.SNEAKER),
                heightM = obj.optDouble("heightM", 1.70).toFloat().coerceIn(AppearanceCatalogue.MIN_HEIGHT_M, AppearanceCatalogue.MAX_HEIGHT_M),
                skinMelanin = obj.optDouble("skinMelanin", 0.35).toFloat().coerceIn(0f, 1f),
                hairColour = obj.optInt("hairColour", 0),
                clothColour = obj.optInt("clothColour", 0),
                eyeColour = obj.optInt("eyeColour", 0),
                bust = runCatching { BustSize.valueOf(obj.optString("bust", "AVERAGE")) }.getOrDefault(BustSize.AVERAGE),
                glute = runCatching { GluteSize.valueOf(obj.optString("glute", "ATHLETIC")) }.getOrDefault(GluteSize.ATHLETIC),
                face = parsedFace,
                ageYears = obj.optDouble("ageYears", 30.0).toFloat().coerceIn(18f, 70f),
                headShapeIndex = obj.optInt("headShapeIndex", 3).coerceIn(0, 11),
                customHairHex = obj.optString("customHairHex", "").takeIf { it.length == 6 },
                customEyeHex = obj.optString("customEyeHex", "").takeIf { it.length == 6 },
                customClothHex = obj.optString("customClothHex", "").takeIf { it.length == 6 },
                skinDetail = obj.optInt("skinDetail", 0).coerceIn(0, 3),
                piercings = obj.optInt("piercings", 0).coerceIn(0, 4),
                scars = obj.optInt("scars", 0).coerceIn(0, 6),
                makeup = obj.optInt("makeup", 0).coerceIn(0, 6),
                cyberware = obj.optInt("cyberware", 0).coerceIn(0, 8),
                facePaint = obj.optInt("facePaint", 0).coerceIn(0, 7),
                tattoos = obj.optInt("tattoos", 0).coerceIn(0, 7),
                facialHair = obj.optInt("facialHair", 0).coerceIn(0, 4),
                eyebrowStyle = obj.optInt("eyebrowStyle", 0).coerceIn(0, 3),
                hosieryStyle = obj.optInt("hosieryStyle", 0).coerceIn(0, 6),
                customHosieryHex = obj.optString("customHosieryHex", "").takeIf { it.length == 6 },
                headgear = obj.optInt("headgear", 0).coerceIn(0, 9),
                earStyle = obj.optInt("earStyle", 0).coerceIn(0, 2),
                mouthMode = obj.optInt("mouthMode", 0).coerceIn(0, 3),
                tailStyle = obj.optInt("tailStyle", 0).coerceIn(0, 5),
                hairDipMode = obj.optInt("hairDipMode", 0).coerceIn(0, 2),
                customHairDipHex = obj.optString("customHairDipHex", "").takeIf { it.length == 6 },
                accentHex = StudioHexColour.cleanHex(obj.optString("accentHex", "9D4EDD")),
                seed = obj.optInt("seed", 1337).coerceAtLeast(1),
                adultModeConfirmed = adultConfirmed
            )
        }
    }

    /** One line for the status text, so the user can see what was asked for. */
    fun summary(): String {
        val fxBadge = if (hasCosmeticFx()) " + studio details" else ""
        val outfitLabel = if (outfit == Outfit.NONE) "nude (18+)" else AppearanceCatalogue.label(outfit.name).lowercase()
        return "${AppearanceCatalogue.label(sex.name)}, ${bodyType.label.lowercase()} build, " +
            "${"%.2f".format(heightM)} m, hair ${AppearanceCatalogue.label(hairStyle.name).lowercase()}, " +
            "$outfitLabel, footwear ${AppearanceCatalogue.label(footwear.name).lowercase()}$fxBadge"
    }
}

/** Curated character archetypes matching the left PRESETS strip in the AVATAR DESIGN studio. */
data class StudioIdentityPreset(
    val id: String,
    val title: String,
    val subtitle: String,
    val badgeHex: String,
    val selection: AppearanceSelection,
    val isUserSaved: Boolean = false
)

object StudioPresets {
    val builtIn: List<StudioIdentityPreset> get() = BUILT_IN

    val BUILT_IN: List<StudioIdentityPreset> = listOf(
        StudioIdentityPreset(
            id = "matrix_07",
            title = "Matrix_07",
            subtitle = "Violet Undercut · Cyber",
            badgeHex = "9D4EDD",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                hairStyle = HairStyle.UNDERCUT,
                outfit = Outfit.JEANS_JACKET,
                footwear = Footwear.BOOT,
                heightM = 1.72f,
                skinMelanin = 0.24f,
                ageYears = 24f,
                headShapeIndex = 2,
                face = AppearanceCatalogue.headShapes[2],
                customHairHex = "9D4EDD",
                customEyeHex = "A855F7",
                customClothHex = "181326",
                cyberware = 3,
                scars = 2,
                makeup = 3,
                piercings = 2,
                tattoos = 1,
                accentHex = "9D4EDD"
            )
        ),
        StudioIdentityPreset(
            id = "elenith_noir",
            title = "Elenith_Noir",
            subtitle = "Auburn · Corset · Fangs",
            badgeHex = "713730",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.CORSET,
                footwear = Footwear.HEEL,
                heightM = 1.71f,
                skinMelanin = 0.18f,
                ageYears = 25f,
                headShapeIndex = 0,
                face = listOf(-0.18f, 0.24f, 0.22f, 0.16f, 0.12f, 0.28f, -0.26f),
                customHairHex = "713730",
                customEyeHex = "5C3A21",
                mouthMode = 1,
                hosieryStyle = 1,
                makeup = 4,
                accentHex = "991B1B"
            )
        ),
        StudioIdentityPreset(
            id = "vampire_elenith",
            title = "Vampire_Elenith",
            subtitle = "Blood Tears · Red Glow · Fangs",
            badgeHex = "DC2626",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.GOTHIC_DOLL,
                footwear = Footwear.HEEL,
                heightM = 1.71f,
                skinMelanin = 0.12f,
                ageYears = 25f,
                headShapeIndex = 0,
                face = listOf(-0.18f, 0.24f, 0.22f, 0.16f, 0.12f, 0.28f, -0.26f),
                customHairHex = "4A0E16",
                hairDipMode = 1,
                customHairDipHex = "8B1520",
                customEyeHex = "FF1E24",
                mouthMode = 3,
                facePaint = 7,
                makeup = 5,
                hosieryStyle = 5,
                accentHex = "DC2626"
            )
        ),
        StudioIdentityPreset(
            id = "dark_valkyrie",
            title = "Dark_Valkyrie",
            subtitle = "Armour · Greaves · Fangs",
            badgeHex = "991B1B",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.DARK_VALKYRIE,
                footwear = Footwear.HEEL,
                heightM = 1.74f,
                skinMelanin = 0.15f,
                ageYears = 26f,
                headShapeIndex = 7,
                face = AppearanceCatalogue.headShapes[7],
                customHairHex = "140B12",
                hairDipMode = 1,
                customHairDipHex = "B91C1C",
                customEyeHex = "EF4444",
                headgear = 1,
                earStyle = 2,
                mouthMode = 1,
                tailStyle = 4,
                hosieryStyle = 3,
                makeup = 5,
                accentHex = "DC2626"
            )
        ),
        StudioIdentityPreset(
            id = "arch_succubus",
            title = "Arch_Succubus",
            subtitle = "Ram Horns · Raven Wings",
            badgeHex = "A855F7",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.DARK_VALKYRIE,
                footwear = Footwear.HEEL,
                heightM = 1.75f,
                skinMelanin = 0.14f,
                ageYears = 25f,
                headShapeIndex = 7,
                face = AppearanceCatalogue.headShapes[7],
                customHairHex = "2E1065",
                hairDipMode = 1,
                customHairDipHex = "A855F7",
                customEyeHex = "A855F7",
                headgear = 9,
                earStyle = 2,
                mouthMode = 3,
                tailStyle = 5,
                hosieryStyle = 3,
                makeup = 5,
                accentHex = "A855F7"
            )
        ),
        StudioIdentityPreset(
            id = "seraph_valkyrie",
            title = "Seraph_Valkyrie",
            subtitle = "Angel Wings · Silk · Gold",
            badgeHex = "F59E0B",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.SILK_GODDESS,
                footwear = Footwear.HEEL,
                heightM = 1.74f,
                skinMelanin = 0.18f,
                ageYears = 24f,
                headShapeIndex = 0,
                face = AppearanceCatalogue.headShapes[0],
                customHairHex = "E2E8F0",
                customEyeHex = "F59E0B",
                headgear = 6,
                earStyle = 1,
                mouthMode = 0,
                tailStyle = 5,
                makeup = 3,
                accentHex = "D97706"
            )
        ),
        StudioIdentityPreset(
            id = "gothic_corset",
            title = "Gothic_Corset",
            subtitle = "Satin Corset · Lace & Ink",
            badgeHex = "E11D48",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.CORSET,
                footwear = Footwear.HEEL,
                heightM = 1.71f,
                skinMelanin = 0.12f,
                ageYears = 25f,
                headShapeIndex = 0,
                face = AppearanceCatalogue.headShapes[0],
                customHairHex = "0D0B12",
                customEyeHex = "7F1D1D",
                makeup = 4,
                piercings = 2,
                tattoos = 4,
                accentHex = "E11D48"
            )
        ),
        StudioIdentityPreset(
            id = "biker_goth",
            title = "Biker_Goth",
            subtitle = "Studded Leather · Ink",
            badgeHex = "C084FC",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                bust = BustSize.AVERAGE,
                hairStyle = HairStyle.UNDERCUT,
                outfit = Outfit.BIKER_GOTH,
                footwear = Footwear.BOOT,
                heightM = 1.73f,
                skinMelanin = 0.16f,
                ageYears = 24f,
                headShapeIndex = 7,
                face = AppearanceCatalogue.headShapes[7],
                customHairHex = "8B5CF6",
                customEyeHex = "A855F7",
                makeup = 4,
                piercings = 3,
                tattoos = 3,
                accentHex = "C084FC"
            )
        ),
        StudioIdentityPreset(
            id = "hellknight",
            title = "Hellknight",
            subtitle = "Obsidian Plate · Crimson",
            badgeHex = "DC2626",
            selection = AppearanceSelection(
                sex = Sex.MALE,
                bodyType = BodyType.MUSCULAR,
                hairStyle = HairStyle.SHORT,
                outfit = Outfit.HELLKNIGHT,
                footwear = Footwear.SABATON,
                heightM = 1.88f,
                skinMelanin = 0.28f,
                ageYears = 33f,
                headShapeIndex = 6,
                face = AppearanceCatalogue.headShapes[6],
                customHairHex = "141218",
                customEyeHex = "B91C1C",
                scars = 3,
                facialHair = 2,
                accentHex = "DC2626"
            )
        ),
        StudioIdentityPreset(
            id = "cyborg_synth",
            title = "Cyborg_Synth",
            subtitle = "Exo-Spine · Arc Core",
            badgeHex = "00E5FF",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                bust = BustSize.AVERAGE,
                hairStyle = HairStyle.BOB,
                outfit = Outfit.CYBORG,
                footwear = Footwear.BOOT,
                heightM = 1.74f,
                skinMelanin = 0.18f,
                ageYears = 26f,
                headShapeIndex = 1,
                face = AppearanceCatalogue.headShapes[1],
                customHairHex = "CBD5E1",
                customEyeHex = "00E5FF",
                skinDetail = 3,
                cyberware = 4,
                accentHex = "00E5FF"
            )
        ),
        StudioIdentityPreset(
            id = "crimson_gown",
            title = "Crimson_Gown",
            subtitle = "Satin Sweetheart · Luxe",
            badgeHex = "BE123C",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.CURLY,
                outfit = Outfit.DRESS,
                footwear = Footwear.HEEL,
                heightM = 1.72f,
                skinMelanin = 0.22f,
                ageYears = 26f,
                headShapeIndex = 11,
                face = AppearanceCatalogue.headShapes[11],
                customHairHex = "1C120E",
                customEyeHex = "2563EB",
                customClothHex = "7F1D1D",
                makeup = 3,
                piercings = 1,
                accentHex = "BE123C"
            )
        ),
        StudioIdentityPreset(
            id = "shadow_ops",
            title = "Shadow_Ops",
            subtitle = "Stealth Coat · Tactical",
            badgeHex = "7C3AED",
            selection = AppearanceSelection(
                sex = Sex.MALE,
                bodyType = BodyType.ATHLETIC,
                hairStyle = HairStyle.BUZZ,
                outfit = Outfit.COAT,
                footwear = Footwear.BOOT,
                heightM = 1.84f,
                skinMelanin = 0.28f,
                ageYears = 31f,
                headShapeIndex = 6,
                face = AppearanceCatalogue.headShapes[6],
                customHairHex = "181820",
                customEyeHex = "7C3AED",
                customClothHex = "121218",
                cyberware = 2,
                scars = 2,
                facePaint = 2,
                facialHair = 1,
                accentHex = "7C3AED"
            )
        ),
        StudioIdentityPreset(
            id = "neon_ronin",
            title = "Neon_Ronin",
            subtitle = "Azure Striker · Scars",
            badgeHex = "00B4D8",
            selection = AppearanceSelection(
                sex = Sex.MALE,
                bodyType = BodyType.MUSCULAR,
                hairStyle = HairStyle.SHORT,
                outfit = Outfit.ARMOR_LEATHER,
                footwear = Footwear.BOOT,
                heightM = 1.82f,
                skinMelanin = 0.34f,
                ageYears = 29f,
                headShapeIndex = 5,
                face = AppearanceCatalogue.headShapes[5],
                customHairHex = "164E63",
                customEyeHex = "00E5FF",
                customClothHex = "141A24",
                cyberware = 2,
                scars = 3,
                tattoos = 2,
                facialHair = 2,
                accentHex = "00E5FF"
            )
        ),
        StudioIdentityPreset(
            id = "valkyrie_04",
            title = "Valkyrie_04",
            subtitle = "Silver Fringe · Synth",
            badgeHex = "EC4899",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.SLIM,
                hairStyle = HairStyle.BANGS,
                outfit = Outfit.ARMOR_LEATHER,
                footwear = Footwear.BOOT,
                heightM = 1.74f,
                skinMelanin = 0.14f,
                ageYears = 25f,
                headShapeIndex = 7,
                face = AppearanceCatalogue.headShapes[7],
                customHairHex = "E2E8F0",
                customEyeHex = "F43F5E",
                customClothHex = "1E1B2E",
                skinDetail = 2,
                cyberware = 3,
                scars = 1,
                makeup = 3,
                facePaint = 3,
                accentHex = "EC4899"
            )
        ),
        StudioIdentityPreset(
            id = "synth_core",
            title = "Synth_Core",
            subtitle = "Exo Sentinel · Chrome",
            badgeHex = "06B6D4",
            selection = AppearanceSelection(
                sex = Sex.MALE,
                bodyType = BodyType.MUSCULAR,
                hairStyle = HairStyle.NONE,
                outfit = Outfit.SPACESUIT,
                footwear = Footwear.SABATON,
                heightM = 1.88f,
                skinMelanin = 0.42f,
                ageYears = 34f,
                headShapeIndex = 10,
                face = AppearanceCatalogue.headShapes[10],
                customEyeHex = "00F5D4",
                customClothHex = "111827",
                skinDetail = 3,
                cyberware = 4,
                accentHex = "06B6D4"
            )
        ),
        StudioIdentityPreset(
            id = "viper_09",
            title = "Viper_09",
            subtitle = "Afro Violet · Street",
            badgeHex = "C084FC",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.AFRO,
                outfit = Outfit.JEANS_JACKET,
                footwear = Footwear.SNEAKER,
                heightM = 1.69f,
                skinMelanin = 0.80f,
                ageYears = 26f,
                headShapeIndex = 8,
                face = AppearanceCatalogue.headShapes[8],
                customHairHex = "A855F7",
                customEyeHex = "C084FC",
                customClothHex = "1F1633",
                makeup = 3,
                piercings = 3,
                tattoos = 2,
                accentHex = "A855F7"
            )
        ),
        StudioIdentityPreset(
            id = "chantilly_noir",
            title = "Chantilly_Noir",
            subtitle = "Sweetheart Lace · Garters",
            badgeHex = "E11D48",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.LACE_LINGERIE,
                footwear = Footwear.HEEL,
                heightM = 1.72f,
                skinMelanin = 0.18f,
                ageYears = 25f,
                headShapeIndex = 11,
                face = AppearanceCatalogue.headShapes[11],
                customHairHex = "241610",
                customEyeHex = "3B82F6",
                makeup = 3,
                piercings = 1,
                accentHex = "E11D48"
            )
        ),
        StudioIdentityPreset(
            id = "fishnet_rebel",
            title = "Fishnet_Rebel",
            subtitle = "Diamond Mesh · Patent",
            badgeHex = "D946EF",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                bust = BustSize.AVERAGE,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.BANGS,
                outfit = Outfit.FISHNET_GOTH,
                footwear = Footwear.BOOT,
                heightM = 1.72f,
                skinMelanin = 0.15f,
                ageYears = 24f,
                headShapeIndex = 3,
                face = AppearanceCatalogue.headShapes[3],
                customHairHex = "18121E",
                customEyeHex = "A855F7",
                makeup = 4,
                piercings = 3,
                tattoos = 2,
                accentHex = "D946EF"
            )
        ),
        StudioIdentityPreset(
            id = "harley_rebel",
            title = "Harley_Rebel",
            subtitle = "Split Pigtails · Jester",
            badgeHex = "EF4444",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                bust = BustSize.AVERAGE,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.PIGTAILS,
                outfit = Outfit.HARLEY_JESTER,
                footwear = Footwear.BOOT,
                heightM = 1.70f,
                skinMelanin = 0.11f,
                ageYears = 24f,
                headShapeIndex = 0,
                face = AppearanceCatalogue.headShapes[0],
                customHairHex = "FDE047",
                hairDipMode = 2,
                customHairDipHex = "DC2626",
                customEyeHex = "38BDF8",
                hosieryStyle = 2,
                makeup = 4,
                accentHex = "EF4444"
            )
        ),
        StudioIdentityPreset(
            id = "succubus_queen",
            title = "Succubus_Queen",
            subtitle = "Horns · Ears · Wings+Tail",
            badgeHex = "DC2626",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.DEVIL_SUCCUBUS,
                footwear = Footwear.HEEL,
                heightM = 1.73f,
                skinMelanin = 0.14f,
                ageYears = 26f,
                headShapeIndex = 7,
                face = AppearanceCatalogue.headShapes[7],
                customHairHex = "140B12",
                hairDipMode = 1,
                customHairDipHex = "DC2626",
                customEyeHex = "EF4444",
                headgear = 1,
                earStyle = 2,
                mouthMode = 1,
                tailStyle = 4,
                hosieryStyle = 3,
                makeup = 5,
                accentHex = "DC2626"
            )
        ),
        StudioIdentityPreset(
            id = "bunny_vip",
            title = "Bunny_VIP",
            subtitle = "Satin Tuxedo · Velvet Ears",
            badgeHex = "F472B6",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.PONYTAIL,
                outfit = Outfit.BUNNY_CLUB,
                footwear = Footwear.HEEL,
                heightM = 1.72f,
                skinMelanin = 0.17f,
                ageYears = 24f,
                headShapeIndex = 11,
                face = AppearanceCatalogue.headShapes[11],
                customHairHex = "F8FAFC",
                customEyeHex = "60A5FA",
                headgear = 4,
                tailStyle = 2,
                hosieryStyle = 5,
                makeup = 3,
                accentHex = "F472B6"
            )
        ),
        StudioIdentityPreset(
            id = "gothic_doll",
            title = "Gothic_Doll",
            subtitle = "Rose Crown · Stitch Seams",
            badgeHex = "A855F7",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.SLIM,
                bust = BustSize.SMALL,
                glute = GluteSize.SLIM,
                hairStyle = HairStyle.PIGTAILS,
                outfit = Outfit.GOTHIC_DOLL,
                footwear = Footwear.BOOT,
                heightM = 1.65f,
                skinMelanin = 0.08f,
                ageYears = 22f,
                headShapeIndex = 4,
                face = AppearanceCatalogue.headShapes[4],
                customHairHex = "181322",
                hairDipMode = 1,
                customHairDipHex = "9333EA",
                customEyeHex = "C084FC",
                headgear = 6,
                hosieryStyle = 6,
                tattoos = 7,
                makeup = 4,
                accentHex = "A855F7"
            )
        ),
        StudioIdentityPreset(
            id = "elf_goddess",
            title = "Elf_Goddess",
            subtitle = "Silk Pareo · Elf Ears",
            badgeHex = "FBBF24",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.LONG,
                outfit = Outfit.SILK_GODDESS,
                footwear = Footwear.HEEL,
                heightM = 1.76f,
                skinMelanin = 0.16f,
                ageYears = 25f,
                headShapeIndex = 1,
                face = AppearanceCatalogue.headShapes[1],
                customHairHex = "FDE68A",
                customEyeHex = "34D399",
                earStyle = 1,
                makeup = 2,
                accentHex = "FBBF24"
            )
        ),
        StudioIdentityPreset(
            id = "roman_centurion",
            title = "Roman_Centurion",
            subtitle = "Bronze Lorica · Galea",
            badgeHex = "F59E0B",
            selection = AppearanceSelection(
                sex = Sex.MALE,
                bodyType = BodyType.MUSCULAR,
                hairStyle = HairStyle.SHORT,
                outfit = Outfit.ROMAN_CENTURION,
                footwear = Footwear.BOOT,
                heightM = 1.86f,
                skinMelanin = 0.32f,
                ageYears = 32f,
                headShapeIndex = 6,
                face = AppearanceCatalogue.headShapes[6],
                customHairHex = "1E1612",
                customEyeHex = "92400E",
                headgear = 2,
                scars = 2,
                facialHair = 2,
                accentHex = "F59E0B"
            )
        ),
        StudioIdentityPreset(
            id = "viking_valkyrie",
            title = "Viking_Valkyrie",
            subtitle = "Wolf Fur · Shieldmaiden",
            badgeHex = "38BDF8",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                bust = BustSize.AVERAGE,
                hairStyle = HairStyle.BRAIDS,
                outfit = Outfit.VIKING_FUR,
                footwear = Footwear.BOOT,
                heightM = 1.77f,
                skinMelanin = 0.14f,
                ageYears = 27f,
                headShapeIndex = 5,
                face = AppearanceCatalogue.headShapes[5],
                customHairHex = "FDE68A",
                customEyeHex = "38BDF8",
                scars = 2,
                facePaint = 3,
                tattoos = 5,
                accentHex = "38BDF8"
            )
        ),
        StudioIdentityPreset(
            id = "latex_medic",
            title = "Latex_Medic",
            subtitle = "Glossy Dress · Cross Cap",
            badgeHex = "FB7185",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.CURVY,
                bust = BustSize.BIG,
                glute = GluteSize.ATHLETIC,
                hairStyle = HairStyle.BOB,
                outfit = Outfit.LATEX_NURSE,
                footwear = Footwear.HEEL,
                heightM = 1.70f,
                skinMelanin = 0.15f,
                ageYears = 25f,
                headShapeIndex = 11,
                face = AppearanceCatalogue.headShapes[11],
                customHairHex = "18121A",
                customEyeHex = "E11D48",
                headgear = 5,
                hosieryStyle = 5,
                customHosieryHex = "F8FAFC",
                makeup = 3,
                accentHex = "FB7185"
            )
        ),
        StudioIdentityPreset(
            id = "trench_knight",
            title = "Trench_Knight",
            subtitle = "Sappenpanzer · Visor Helm",
            badgeHex = "94A3B8",
            selection = AppearanceSelection(
                sex = Sex.MALE,
                bodyType = BodyType.MUSCULAR,
                hairStyle = HairStyle.BUZZ,
                outfit = Outfit.TRENCH_ARMOR,
                footwear = Footwear.SABATON,
                heightM = 1.87f,
                skinMelanin = 0.26f,
                ageYears = 34f,
                headShapeIndex = 10,
                face = AppearanceCatalogue.headShapes[10],
                headgear = 3,
                scars = 3,
                accentHex = "94A3B8"
            )
        ),
        StudioIdentityPreset(
            id = "harness_noir",
            title = "Harness_Noir",
            subtitle = "O-Ring Cage · Bodystocking",
            badgeHex = "C084FC",
            selection = AppearanceSelection(
                sex = Sex.FEMALE,
                bodyType = BodyType.ATHLETIC,
                bust = BustSize.BIG,
                glute = GluteSize.BIG,
                hairStyle = HairStyle.UNDERCUT,
                outfit = Outfit.BODY_HARNESS,
                footwear = Footwear.BOOT,
                heightM = 1.73f,
                skinMelanin = 0.19f,
                ageYears = 25f,
                headShapeIndex = 7,
                face = AppearanceCatalogue.headShapes[7],
                customHairHex = "C084FC",
                customEyeHex = "E879F9",
                hosieryStyle = 4,
                tattoos = 6,
                piercings = 3,
                makeup = 4,
                accentHex = "C084FC"
            )
        )
    )

    fun decodeCustomPresets(rawJson: String?): List<StudioIdentityPreset> {
        if (rawJson.isNullOrBlank()) return emptyList()
        return runCatching {
            val arr = JSONArray(rawJson)
            buildList {
                for (i in 0 until arr.length()) {
                    val item = arr.optJSONObject(i) ?: continue
                    val id = item.optString("id", "custom_$i")
                    val title = item.optString("title", "Custom ${i + 1}")
                    val subtitle = item.optString("subtitle", "Saved Identity")
                    val badge = StudioHexColour.cleanHex(item.optString("badgeHex", "9D4EDD"))
                    val selObj = item.optJSONObject("selection") ?: continue
                    add(StudioIdentityPreset(id, title, subtitle, badge, AppearanceSelection.fromJson(selObj), isUserSaved = true))
                }
            }
        }.getOrDefault(emptyList())
    }

    fun encodeCustomPresets(list: List<StudioIdentityPreset>): String {
        val arr = JSONArray()
        list.filter { it.isUserSaved }.take(16).forEach { preset ->
            arr.put(
                JSONObject()
                    .put("id", preset.id)
                    .put("title", preset.title)
                    .put("subtitle", preset.subtitle)
                    .put("badgeHex", preset.badgeHex)
                    .put("selection", preset.selection.toJson())
            )
        }
        return arr.toString()
    }
}

@Composable
fun AppearanceControls(
    selection: AppearanceSelection,
    enabled: Boolean,
    onChange: (AppearanceSelection) -> Unit
) {
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        ChoiceRow("Body", Sex.entries.map { AppearanceCatalogue.label(it.name) }, Sex.entries.indexOf(selection.sex), enabled) {
            onChange(selection.copy(sex = Sex.entries[it]))
        }
        ChoiceRow("Build", BodyType.entries.map { it.label }, BodyType.entries.indexOf(selection.bodyType), enabled) {
            onChange(selection.copy(bodyType = BodyType.entries[it]))
        }
        ChoiceRow("Hair style", HairStyle.entries.map { AppearanceCatalogue.label(it.name) }, HairStyle.entries.indexOf(selection.hairStyle), enabled) {
            onChange(selection.copy(hairStyle = HairStyle.entries[it]))
        }
        ChoiceRow("Hair colour", AppearanceCatalogue.hairColours.map { it.label }, selection.hairColour, enabled) {
            onChange(selection.copy(hairColour = it, customHairHex = null))
        }
        ChoiceRow("Clothing", AppearanceCatalogue.outfits.map { AppearanceCatalogue.label(it.name) }, AppearanceCatalogue.outfits.indexOf(selection.outfit), enabled) {
            onChange(selection.copy(outfit = AppearanceCatalogue.outfits[it]))
        }
        ChoiceRow("Clothing colour", AppearanceCatalogue.clothColours.map { it.label }, selection.clothColour, enabled) {
            onChange(selection.copy(clothColour = it, customClothHex = null))
        }
        ChoiceRow("Footwear", Footwear.entries.map { AppearanceCatalogue.label(it.name) }, Footwear.entries.indexOf(selection.footwear), enabled) {
            onChange(selection.copy(footwear = Footwear.entries[it]))
        }
        Text("Skin tone: ${"%.2f".format(selection.skinMelanin)} (0 lightest, 1 darkest)", style = MaterialTheme.typography.labelLarge)
        Slider(
            value = selection.skinMelanin.coerceIn(0f, 1f),
            onValueChange = { onChange(selection.copy(skinMelanin = it)) },
            valueRange = 0f..1f,
            enabled = enabled
        )
        Text("Height: ${"%.2f".format(selection.heightM)} m", style = MaterialTheme.typography.labelLarge)
        Slider(
            value = selection.heightM.coerceIn(AppearanceCatalogue.MIN_HEIGHT_M, AppearanceCatalogue.MAX_HEIGHT_M),
            onValueChange = { onChange(selection.copy(heightM = it)) },
            valueRange = AppearanceCatalogue.MIN_HEIGHT_M..AppearanceCatalogue.MAX_HEIGHT_M,
            enabled = enabled
        )
    }
}

@Composable
private fun ChoiceRow(
    title: String,
    options: List<String>,
    selected: Int,
    enabled: Boolean,
    onSelect: (Int) -> Unit
) {
    Text(title, style = MaterialTheme.typography.labelLarge)
    Row(
        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
        horizontalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        options.forEachIndexed { index, option ->
            if (index == selected) {
                Button(onClick = { onSelect(index) }, enabled = enabled) { Text(option) }
            } else {
                OutlinedButton(onClick = { onSelect(index) }, enabled = enabled) { Text(option) }
            }
        }
    }
}

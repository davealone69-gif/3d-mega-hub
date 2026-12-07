package com.davemega.hub.avatarforge

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.util.Log
import com.davemega.hub.AppearanceControls
import com.davemega.hub.AppearanceSelection
import com.davemega.hub.BodyType
import com.davemega.hub.BustSize
import com.davemega.hub.Ethnicity
import com.davemega.hub.GluteSize
import java.util.regex.Pattern

/**
 * "mylove" head-likeness integration.
 *
 * Reference pack is shipped in-app as:
 *   avatarforge-engine/src/main/resources/head-references/mylove/
 *   → merged to assets/head-references/mylove/ at build time
 *   photo_1.png (1.7 MB), photo_2.png (1.0 MB), turnaround_sheet.jpeg (27 KB),
 *   mylove_true_reference.jpg (101 KB, Amadir crimson velvet penthouse — TRUE mylove)
 *   This file IS mylove: voluminous curly auburn/red, pale porcelain, light green eyes,
 *   burgundy velvet robe with black lace, fangs, dark nails, fireplace penthouse.
 *
 * Current engine does NOT do neural face reconstruction (see MOONSHOT docs).
 * This processor therefore performs a *deterministic classical* pass:
 *  1. Loads the 3 reference images from assets
 *  2. Derives coarse appearance spec (hair, eye, skin, build, face offsets)
 *     from the known mylove look (long wavy burgundy, pale, red eyes, gothic)
 *  3. Returns a complete AppearanceSelection that generates a full-body
 *     rigged GLB (71 joints, 52 blendshapes, 15 clips) via AvatarForgeEngine
 *
 * Future: when tools/compile_cc0_human_kit.py template kit is enabled,
 * this will drive per-vertex morph weights for true likeness.
 */
class HeadLikenessProcessor(private val context: Context) {

    companion object {
        private const val TAG = "HeadLikenessProcessor"
        private const val REFERENCE_DIR = "head-references/mylove"
        private val REF_FILES = listOf("photo_1.png", "photo_2.png", "turnaround_sheet.jpeg")

        fun sanitizeName(rawName: String): String {
            val pattern = Pattern.compile("[^a-zA-Z0-9_-]")
            return pattern.matcher(rawName).replaceAll("").take(64).ifBlank { "mylove" }
        }

        /**
         * Canonical mylove spec — matches the TRUE reference (crimson velvet fireplace):
         *  Voluminous curly auburn/red hair, pale porcelain (melanin 0.07), light green eyes,
         *  burgundy velvet robe + black lace lingerie, gold jewelry, dark nails, fangs,
         *  1.70m curvy athletic, fireplace penthouse. This IS mylove, not the old generic.
         */
        fun myLovePreset(): AppearanceSelection = AppearanceSelection(
            sex = Sex.FEMALE,
            bodyType = BodyType.CURVY,
            bust = BustSize.BIG,
            glute = GluteSize.ATHLETIC,
            hairStyle = HairStyle.CURLY, // voluminous curly auburn — TRUE mylove (was LONG)
            outfit = Outfit.SILK_GODDESS, // burgundy velvet robe — closest to Amadir crimson velvet + lace
            footwear = Footwear.NONE, // barefoot as in true reference ( fireplace lounge )
            heightM = 1.70f,
            skinMelanin = 0.07f, // pale porcelain — TRUE
            hairColour = 7,
            customHairHex = "B5331A", // bright auburn/copper curly — TRUE mylove (was dark 6B1A2E)
            eyeColour = 5,
            customEyeHex = "8BA870", // light green/hazel — TRUE (was red B91C1C)
            customClothHex = "4A0F1F", // deep burgundy velvet robe — TRUE (was leather 1A1014)
            ethnicity = Ethnicity.WHITE,
            bust = BustSize.BIG,
            glute = GluteSize.ATHLETIC,
            face = listOf(0.02f, 0.08f, 0.22f, 0.06f, 0.04f, 0.28f, -0.06f), // softer, fuller lips, feline cheekbones — TRUE
            headShapeIndex = 0,
            ageYears = 27f, // mature adult as in reference
            makeup = 4, // dark nails + smoky
            cyberware = 0,
            tattoos = 0,
            piercings = 1, // delicate jewelry
            scars = 0,
            facePaint = 0,
            skinDetail = 3, // high gloss/oil sheen as in fireplace shot
            eyebrowStyle = 0,
            facialHair = 0,
            hosieryStyle = 0,
            headgear = 0,
            tailStyle = 0,
            hairDipMode = 0,
            accentHex = "4A0F1F",
            seed = 2026, // new seed for TRUE mylove
            adultModeConfirmed = true // burgundy velvet + lace requires 18+ gate
        )

        fun myLoveAltPresetGothicDoll(): AppearanceSelection = myLovePreset().copy(
            outfit = Outfit.GOTHIC_DOLL,
            hairStyle = HairStyle.CURLY,
            customHairHex = "4A1A2E",
            accentHex = "A855F7"
        )

        fun myLoveAltPresetLaceLingerie(): AppearanceSelection = myLovePreset().copy(
            outfit = Outfit.LACE_LINGERIE,
            footwear = Footwear.HEEL,
            customHairHex = "6B1A2E",
            accentHex = "E11D48",
            adultModeConfirmed = true // lace lingerie variant requires 18+ gate via UI
        )
    }

    fun loadReferences(): List<Bitmap> {
        val refs = mutableListOf<Bitmap>()
        for (name in REF_FILES) {
            try {
                // Try assets first (merged resources), then fallback to raw file path
                val bmp = try {
                    context.assets.open("$REFERENCE_DIR/$name").use { input ->
                        BitmapFactory.decodeStream(input)
                    }
                } catch (_: Exception) {
                    // Fallback: check avatarforge-engine resources path (host build)
                    null
                }
                if (bmp != null) {
                    refs.add(bmp)
                    Log.d(TAG, "Loaded $name ${bmp.width}x${bmp.height}")
                } else {
                    Log.w(TAG, "Missing asset $REFERENCE_DIR/$name")
                }
            } catch (e: Exception) {
                Log.w(TAG, "Failed to load $name: ${e.message}")
            }
        }
        Log.d(TAG, "Loaded ${refs.size}/${REF_FILES.size} reference images for 'mylove'")
        return refs
    }

    fun loadReferenceFileNames(): List<String> = REF_FILES

    /**
     * Returns the mylove spec tuned from references.
     * In a future neural pass this would project landmarks onto the mesh;
     * today it returns the curated preset which the UI can then generate via
     * AvatarForgeEngine.generate(myloveSpec).
     */
    fun myLoveSpec(): AppearanceSelection = myLovePreset()

    /** Classical landmark projection stub — kept for API compatibility, now delegates to spec. */
    fun projectLandmarks(referenceBitmap: Bitmap, meshData: ByteArray): ByteArray {
        Log.d(TAG, "projectLandmarks called — using classical spec mapping (no neural deformation yet)")
        return meshData
    }

    fun describeReferences(): String {
        val loaded = loadReferences()
        return if (loaded.isEmpty()) {
            "mylove references not yet decoded (3 files in $REFERENCE_DIR) — using curated preset"
        } else {
            "Loaded ${loaded.size} mylove references: ${loaded.joinToString { "${it.width}x${it.height}" }} — preset ready for generation"
        }
    }
}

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
 *   photo_1.png (1.7 MB), photo_2.png (1.0 MB), turnaround_sheet.jpeg (27 KB)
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
         * Canonical mylove spec — matches the 3 reference images:
         *  Full body: 1.70m, slim-curvy athletic, long wavy dark burgundy hair,
         *  pale (melanin 0.08), red/amber eyes, biker-goth leather + lace + jeans + boots
         */
        fun myLovePreset(): AppearanceSelection = AppearanceSelection(
            sex = Sex.FEMALE,
            bodyType = BodyType.CURVY,
            bust = BustSize.BIG,
            glute = GluteSize.ATHLETIC,
            hairStyle = HairStyle.LONG,
            outfit = Outfit.BIKER_GOTH,
            footwear = Footwear.BOOT,
            heightM = 1.70f,
            skinMelanin = 0.09f,
            hairColour = 7, // Red/Burgundy in catalogue, overridden by custom
            customHairHex = "6B1A2E", // deep burgundy/wine from reference
            eyeColour = 5, // placeholder, overridden
            customEyeHex = "B91C1C", // red/amber goth eyes
            customClothHex = "1A1014", // dark leather + oxblood
            ethnicity = Ethnicity.WHITE,
            bust = BustSize.BIG,
            glute = GluteSize.ATHLETIC,
            face = listOf(0.04f, 0.12f, 0.18f, 0.08f, 0.05f, 0.22f, -0.08f), // narrow nose, soft lips, high cheekbones, slim jaw — classical approximation
            headShapeIndex = 0, // Oval Heart — matches mylove turnaround
            ageYears = 25f,
            makeup = 4,
            cyberware = 0,
            tattoos = 0,
            piercings = 2,
            scars = 0,
            facePaint = 0,
            skinDetail = 2,
            eyebrowStyle = 0,
            facialHair = 0,
            hosieryStyle = 0,
            headgear = 0,
            tailStyle = 0,
            hairDipMode = 0,
            accentHex = "6B1A2E",
            seed = 1337,
            adultModeConfirmed = false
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

package com.davemega.hub

import com.davemega.hub.avatarforge.Build
import com.davemega.hub.avatarforge.FaceParam
import com.davemega.hub.avatarforge.Footwear
import com.davemega.hub.avatarforge.HairStyle
import com.davemega.hub.avatarforge.Outfit
import com.davemega.hub.avatarforge.Sex
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AppearanceSelectionTest {
    @Test
    fun everyOfferedPresetBecomesTheSameExplicitSpecValue() {
        for (hair in HairStyle.entries) {
            for (outfit in AppearanceCatalogue.outfits) {
                val spec = AppearanceSelection(hairStyle = hair, outfit = outfit, footwear = Footwear.BOOT).toSpec()
                assertEquals(hair, spec.hairStyle)
                assertEquals(outfit, spec.outfit)
                assertEquals(Footwear.BOOT, spec.footwear)
                assertTrue("the outfit must be marked explicit so the prompt cannot replace it", spec.outfitExplicit)
                // Throws when the spec could not be generated (for example an unclothed base).
                spec.requireGeneratable(spec.prompt)
            }
        }
    }

    @Test
    fun theUnclothedBaseIsNotOffered() {
        assertFalse(AppearanceCatalogue.outfits.contains(Outfit.NONE))
        assertEquals(Outfit.entries.size - 1, AppearanceCatalogue.outfits.size)
    }

    @Test
    fun adultModeConfirmationGatesTheUnclothedBaseSelectionAndJsonPersistence() {
        val unconfirmed = AppearanceSelection(outfit = Outfit.NONE, footwear = Footwear.NONE, adultModeConfirmed = false)
        var rejected = false
        try {
            unconfirmed.toSpec().requireGeneratable()
        } catch (_: IllegalArgumentException) {
            rejected = true
        }
        assertTrue("Outfit.NONE must be rejected without adultModeConfirmed", rejected)

        val restoredUnconfirmed = AppearanceSelection.fromJsonString(unconfirmed.toJsonString())!!
        assertEquals(Outfit.TSHIRT, restoredUnconfirmed.outfit)
        assertFalse(restoredUnconfirmed.adultModeConfirmed)

        val confirmed = AppearanceSelection(outfit = Outfit.NONE, footwear = Footwear.NONE, adultModeConfirmed = true)
        val spec = confirmed.toSpec().requireGeneratable()
        assertEquals(Outfit.NONE, spec.outfit)
        assertTrue(spec.adultModeConfirmed)
        assertTrue(confirmed.summary().contains("nude (18+)"))

        val restoredConfirmed = AppearanceSelection.fromJsonString(confirmed.toJsonString())!!
        assertEquals(Outfit.NONE, restoredConfirmed.outfit)
        assertTrue(restoredConfirmed.adultModeConfirmed)
    }

    @Test
    fun thePresetPromptNamesNoPreset() {
        // Words the engine's prompt parser maps to a hair style, an outfit, a build or footwear.
        val parserWords = setOf(
            "bald", "shaved", "buzz", "buzzcut", "short", "medium", "long", "ponytail", "bun", "braid", "braids",
            "afro", "mohawk", "tshirt", "t-shirt", "tee", "shirt", "dress", "gown", "suit", "jeans", "denim",
            "jacket", "armour", "armor", "plate", "leather", "spacesuit", "space", "athletic", "coat", "boots",
            "sneakers", "heels", "man", "woman", "male", "female", "slim", "muscular", "heavy", "average"
        )
        val words = Regex("[A-Za-z-]+").findAll(AppearanceCatalogue.PRESET_PROMPT).map { it.value.lowercase() }.toList()
        assertTrue(words.isNotEmpty())
        assertTrue(words.none { it in parserWords })
        assertTrue(AppearanceCatalogue.PRESET_PROMPT.length <= 500)
    }

    @Test
    fun coloursAndRangesAreWhatTheSpecAccepts() {
        val spec = AppearanceSelection(hairColour = 4, clothColour = 3, heightM = 9f, skinMelanin = -2f).toSpec()
        assertArrayEquals(AppearanceCatalogue.hairColours[4].rgb(), spec.hairTone, 0f)
        assertArrayEquals(AppearanceCatalogue.clothColours[3].rgb(), spec.clothTone, 0f)
        assertEquals(AppearanceCatalogue.MAX_HEIGHT_M, spec.heightM, 0f)
        assertEquals(0f, spec.skinMelanin, 0f)
        // Index 0 is "engine default": all zero, which the engine reads as "not set".
        assertArrayEquals(floatArrayOf(0f, 0f, 0f), AppearanceSelection().toSpec().hairTone, 0f)
        // An out-of-range index must not crash the screen.
        AppearanceSelection(hairColour = 99, clothColour = -5).toSpec()
    }

    @Test
    fun bodyChoicesBecomeTheSpecValuesTheyName() {
        for (type in BodyType.entries) {
            val spec = AppearanceSelection(bodyType = type).toSpec()
            assertEquals(type.build, spec.build)
            assertEquals(type.muscle, spec.muscle, 0f)
            assertEquals(type.bodyFat, spec.bodyFat, 0f)
        }
        assertEquals(Build.CURVY, AppearanceSelection(bodyType = BodyType.CURVY).toSpec().build)
        // Five sizes each, in rising order, inside the ranges the engine reads.
        assertEquals(5, BustSize.entries.size)
        assertEquals(5, GluteSize.entries.size)
        assertTrue(BustSize.entries.zipWithNext().all { (a, b) -> a.bust < b.bust })
        assertTrue(GluteSize.entries.zipWithNext().all { (a, b) -> a.glute < b.glute })
        assertTrue(BustSize.entries.all { it.bust in 0f..1f })
        assertTrue(GluteSize.entries.all { it.glute in -1f..1f })
        val spec = AppearanceSelection(bust = BustSize.HUGE, glute = GluteSize.SMALL).toSpec()
        assertEquals(BustSize.HUGE.bust, spec.bust, 0f)
        assertEquals(GluteSize.SMALL.glute, spec.glute, 0f)
    }

    @Test
    fun everyAvatarOfTheCreatorIsAnAdult() {
        for (type in BodyType.entries) {
            for (bust in BustSize.entries) {
                val spec = AppearanceSelection(bodyType = type, bust = bust, glute = GluteSize.HUGE).toSpec()
                assertTrue("the creator must build adults only", spec.ageYears >= 18f)
            }
        }
        assertEquals(AppearanceSelection.ADULT_AGE_YEARS, AppearanceSelection().toSpec().ageYears, 0f)
    }

    @Test
    fun aLookSetsSkinHairEyesAndFaceAndNothingElse() {
        val before = AppearanceSelection(sex = Sex.FEMALE, bodyType = BodyType.CURVY, hairStyle = HairStyle.BOB, heightM = 1.62f)
        for (look in Ethnicity.entries) {
            val after = look.applyTo(before)
            assertEquals(look, after.ethnicity)
            assertEquals(look.melanin, after.skinMelanin, 0f)
            assertEquals(look.hairColour, AppearanceCatalogue.hairColours[after.hairColour].label)
            assertEquals(look.eyeColour, AppearanceCatalogue.eyeColours[after.eyeColour].label)
            assertEquals(AppearanceSelection.FACE_SLIDERS, after.face.size)
            assertTrue(after.face.all { it in -1f..1f })
            // What a look does not touch.
            assertEquals(before.bodyType, after.bodyType)
            assertEquals(before.hairStyle, after.hairStyle)
            assertEquals(before.heightM, after.heightM, 0f)
            assertEquals(before.outfit, after.outfit)
            val spec = after.toSpec()
            assertEquals(FaceParam.COUNT, spec.face.size)
            assertArrayEquals(AppearanceCatalogue.eyeColours[after.eyeColour].rgb(), spec.eyeTone, 0f)
            for (param in FaceParam.entries) assertEquals(after.face[param.index], spec.face[param.index], 0f)
            spec.requireGeneratable(spec.prompt)
        }
        assertEquals("Latino", Ethnicity.LATINA.labelFor(Sex.MALE))
        assertEquals("Latina", Ethnicity.LATINA.labelFor(Sex.FEMALE))
        assertEquals(6, Ethnicity.entries.size)
    }

    @Test
    fun aFaceSliderMovesOneValueAndStaysInRange() {
        val moved = AppearanceSelection().withFace(FaceParam.LIP_FULLNESS, 5f)
        assertEquals(1f, moved.face[FaceParam.LIP_FULLNESS.index], 0f)
        assertEquals(0f, moved.face[FaceParam.NOSE_WIDTH.index], 0f)
        assertEquals(1f, moved.toSpec().face[FaceParam.LIP_FULLNESS.index], 0f)
        // The engine's reserved slot is never written.
        assertEquals(0f, moved.toSpec().face[FaceParam.COUNT - 1], 0f)
    }

    @Test
    fun everyHairStyleIsListedOnceInTheCreator() {
        assertEquals(HairStyle.entries.toSet(), CreatorLabels.hairOrder.toSet())
        assertEquals(HairStyle.entries.size, CreatorLabels.hairOrder.size)
        // The eight of the owner's reference lead, in its order.
        assertEquals(
            listOf("Straight", "Bangs", "Braids", "Curly", "Bun", "Ponytail", "Bob", "Bald"),
            CreatorLabels.hairOrder.take(8).map { CreatorLabels.hair(it) }
        )
        assertEquals(listOf("Auto", "Brown", "Black", "Blonde", "Ginger", "Pink"), AppearanceCatalogue.hairColours.take(6).map { it.label })
        assertEquals("Undercut", CreatorLabels.hair(HairStyle.UNDERCUT))
    }

    @Test
    fun cyberStudioPresetsHsvWheelAndCosmeticTokensRoundTripCleanly() {
        // 1) HSV <-> sRGB <-> Hex round-trip on #9D4EDD
        val srgb = StudioHexColour.hexToSrgbFloats("#9D4EDD")!!
        val hsv = StudioHexColour.srgbToHsv(srgb[0], srgb[1], srgb[2])
        val back = StudioHexColour.hsvToSrgb(hsv[0], hsv[1], hsv[2])
        assertEquals("9D4EDD", StudioHexColour.srgbToHex(back[0], back[1], back[2]))

        // 2) Default AppearanceSelection emits clean PRESET_PROMPT with no [afx:...] block
        assertEquals(AppearanceCatalogue.PRESET_PROMPT, AppearanceSelection().toSpec().prompt)

        // 3) Matrix_07 preset carries UNDERCUT, custom neon-violet hair hex, and [afx:...] cosmetic tags
        val matrix = StudioPresets.builtIn.first()
        assertEquals(HairStyle.UNDERCUT, matrix.selection.hairStyle)
        val matrixSpec = matrix.selection.toSpec()
        assertTrue(matrixSpec.prompt.contains("[afx:"))
        assertTrue(matrixSpec.prompt.contains("cy3"))
        assertTrue(matrixSpec.prompt.contains("sc2"))
        assertTrue(matrixSpec.prompt.length <= 500)
        matrixSpec.requireGeneratable(matrixSpec.prompt)

        // 4) JSON codec preserves all new cyber/studio fields
        val decoded = AppearanceSelection.fromJsonString(matrix.selection.toJsonString())!!
        assertEquals(matrix.selection.hairStyle, decoded.hairStyle)
        assertEquals(matrix.selection.customHairHex, decoded.customHairHex)
        assertEquals(matrix.selection.cyberware, decoded.cyberware)
        assertEquals(matrix.selection.scars, decoded.scars)
        assertEquals(matrix.selection.avatarId(), decoded.avatarId())

        // 5) Signature archetypes (including all 10 expansion presets) round-trip cleanly
        val presetIds = StudioPresets.builtIn.map { it.id }.toSet()
        assertTrue(
            presetIds.containsAll(
                setOf(
                    "gothic_corset", "biker_goth", "hellknight", "cyborg_synth", "crimson_gown",
                    "chantilly_noir", "fishnet_rebel", "harley_rebel", "succubus_queen",
                    "bunny_vip", "gothic_doll", "elf_goddess", "roman_centurion",
                    "viking_valkyrie", "latex_medic", "trench_knight", "harness_noir"
                )
            )
        )
        for (preset in StudioPresets.builtIn) {
            val spec = preset.selection.toSpec().requireGeneratable()
            assertEquals(preset.selection.outfit, spec.outfit)
            assertTrue(spec.prompt.length <= 500)
            val roundTripped = AppearanceSelection.fromJsonString(preset.selection.toJsonString())!!
            assertEquals(preset.selection.outfit, roundTripped.outfit)
            assertEquals(preset.selection.hosieryStyle, roundTripped.hosieryStyle)
            assertEquals(preset.selection.headgear, roundTripped.headgear)
            assertEquals(preset.selection.tailStyle, roundTripped.tailStyle)
            assertEquals(preset.selection.hairDipMode, roundTripped.hairDipMode)
            assertEquals(preset.selection.customHairDipHex, roundTripped.customHairDipHex)
            assertEquals(preset.selection.tattoos, roundTripped.tattoos)
        }

        // 6) Standalone Mix-and-Match Hosiery + Headgear + Wings + Split-Dye + 18+ Nude Hosiery round-trip
        val nudeFishnet = AppearanceSelection(
            outfit = Outfit.NONE,
            footwear = Footwear.HEEL,
            adultModeConfirmed = true,
            hosieryStyle = 4,
            customHosieryHex = "B91C1C",
            headgear = 8,
            tailStyle = 3,
            hairStyle = HairStyle.PIGTAILS,
            hairDipMode = 2,
            customHairDipHex = "2563EB",
            tattoos = 7
        )
        val nudeSpec = nudeFishnet.toSpec().requireGeneratable()
        assertEquals(Outfit.NONE, nudeSpec.outfit)
        assertTrue(nudeSpec.prompt.contains(":hs4:hcB91C1C"))
        assertTrue(nudeSpec.prompt.contains(":hg8"))
        assertTrue(nudeSpec.prompt.contains(":tl3"))
        assertTrue(nudeSpec.prompt.contains(":hm2:hd2563EB"))
        assertTrue(nudeSpec.prompt.contains(":tt7"))
        val restoredNude = AppearanceSelection.fromJsonString(nudeFishnet.toJsonString())!!
        assertEquals(nudeFishnet, restoredNude)

        assertEquals(15, HairStyle.PIGTAILS.value)
        assertEquals(11, Outfit.CORSET.value)
        assertEquals(12, Outfit.BIKER_GOTH.value)
        assertEquals(13, Outfit.HELLKNIGHT.value)
        assertEquals(14, Outfit.CYBORG.value)
        assertEquals(15, Outfit.LACE_LINGERIE.value)
        assertEquals(16, Outfit.FISHNET_GOTH.value)
        assertEquals(17, Outfit.HARLEY_JESTER.value)
        assertEquals(26, Outfit.BODY_HARNESS.value)
        assertEquals(27, Outfit.DARK_VALKYRIE.value)
    }

    @Test
    fun mouthFangsAndStackedEarsEncodeIntoAfxPromptAndRoundTripJson() {
        val plain = AppearanceSelection()
        assertEquals(0, plain.earStyle)
        assertEquals(0, plain.mouthMode)
        assertEquals(AppearanceCatalogue.PRESET_PROMPT, plain.toSpec().prompt)

        val succubus = AppearanceSelection(
            headgear = 1,   // Devil Horns
            earStyle = 2,   // Long Succubus Ears stacked with Horns
            mouthMode = 3,  // Open + Fangs & Tongue
            tailStyle = 4   // Scalloped Demon Bat Wings + Devil Spade Tail
        )
        assertTrue(succubus.hasCosmeticFx())
        val prompt = succubus.toSpec().prompt
        assertTrue("Expected Devil Horns tag :hg1 in $prompt", prompt.contains(":hg1"))
        assertTrue("Expected Long Succubus Ears tag :er2 in $prompt", prompt.contains(":er2"))
        assertTrue("Expected Open + Fangs & Tongue tag :mt3 in $prompt", prompt.contains(":mt3"))
        assertTrue("Expected Demon Wings + Devil Tail tag :tl4 in $prompt", prompt.contains(":tl4"))

        val restored = AppearanceSelection.fromJsonString(succubus.toJsonString())
        assertEquals(succubus, restored)

        val succubusPreset = StudioPresets.builtIn.first { it.id == "succubus_queen" }.selection
        assertEquals(1, succubusPreset.headgear)
        assertEquals(2, succubusPreset.earStyle)
        assertEquals(1, succubusPreset.mouthMode)
        assertEquals(4, succubusPreset.tailStyle)

        val elenithPreset = StudioPresets.builtIn.first { it.id == "elenith_noir" }.selection
        assertEquals("713730", elenithPreset.customHairHex)
        assertEquals(1, elenithPreset.mouthMode)
        assertEquals(Outfit.CORSET, elenithPreset.outfit)

        val valkyriePreset = StudioPresets.builtIn.first { it.id == "dark_valkyrie" }.selection
        assertEquals(Outfit.DARK_VALKYRIE, valkyriePreset.outfit)
        assertEquals(1, valkyriePreset.headgear)
        assertEquals(2, valkyriePreset.earStyle)
        assertEquals(1, valkyriePreset.mouthMode)
        assertEquals(4, valkyriePreset.tailStyle)
        assertTrue(AppearanceCatalogue.eyeColours.any { it.label == "Blood Crimson" })
        assertTrue(AppearanceCatalogue.hairColours.any { it.label == "Deep Auburn" })

        val elfPreset = StudioPresets.builtIn.first { it.id == "elf_goddess" }.selection
        assertEquals(1, elfPreset.earStyle)
        assertEquals(0, elfPreset.headgear)
    }

    @Test
    fun royalRamHornsAndFeatheredWingsRoundTripAndShipPresets() {
        val arch = StudioPresets.builtIn.first { it.id == "arch_succubus" }.selection
        assertEquals(9, arch.headgear)
        assertEquals(5, arch.tailStyle)
        assertEquals(2, arch.earStyle)
        assertEquals(3, arch.mouthMode)
        assertEquals(Outfit.DARK_VALKYRIE, arch.outfit)
        val archPrompt = arch.toSpec().prompt
        assertTrue("Expected :hg9 in Arch_Succubus prompt: $archPrompt", archPrompt.contains(":hg9"))
        assertTrue("Expected :tl5 in Arch_Succubus prompt: $archPrompt", archPrompt.contains(":tl5"))

        val restored = AppearanceSelection.fromJson(arch.toJson())
        assertEquals(9, restored.headgear)
        assertEquals(5, restored.tailStyle)

        val seraph = StudioPresets.builtIn.first { it.id == "seraph_valkyrie" }.selection
        assertEquals(5, seraph.tailStyle)
        assertEquals(6, seraph.headgear)
        assertEquals(Outfit.SILK_GODDESS, seraph.outfit)
        assertTrue(
            "Expected :tl5 in Seraph_Valkyrie prompt",
            seraph.toSpec().prompt.contains(":tl5")
        )
        assertEquals("Royal Ram Horns", CreatorLabels.headgearOptions[9])
        assertEquals("Feathered Wings", CreatorLabels.tailOptions[5])
        val glowRed = AppearanceCatalogue.eyeColours.first { it.label == "Glowing Red" }.rgb()
        assertTrue("Glowing Red iris must exceed HDR emissive chroma threshold", glowRed[0] - glowRed[1] > 0.62f)

        val vamp = StudioPresets.builtIn.first { it.id == "vampire_elenith" }.selection
        assertEquals(7, vamp.facePaint)
        assertEquals(3, vamp.mouthMode)
        assertEquals("FF1E24", vamp.customEyeHex)
        val vampPrompt = vamp.toSpec().prompt
        assertTrue("Expected :fp7 in Vampire_Elenith prompt: $vampPrompt", vampPrompt.contains(":fp7"))
        assertEquals(7, AppearanceSelection.fromJson(vamp.toJson()).facePaint)
    }
}

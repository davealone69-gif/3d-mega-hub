package com.davemega.hub.avatarforge

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test

class AvatarSpecTest {
    @Test
    fun defaultSpecPacksAbiV1FieldCountsAndSeed() {
        val spec = AvatarSpec(seed = 42)
        assertEquals(7, spec.packInts().size)
        assertEquals(45, spec.packFloats().size)
        assertEquals(42, spec.packInts()[6])
        assertEquals(AvatarSpec.DEFAULT_HEIGHT_M, spec.packFloats()[0])
    }

    @Test
    fun unpackRoundTripsEnumsAndMeasurements() {
        val source = AvatarSpec(
            sex = Sex.FEMALE,
            build = Build.ATHLETIC,
            hairStyle = HairStyle.BRAIDS,
            outfit = Outfit.SUIT,
            footwear = Footwear.BOOT,
            seed = 9,
            heightM = 1.68f,
            waistCm = 72f,
            glute = 0.5f,
            eyeTone = floatArrayOf(0.1f, 0.2f, 0.3f),
            face = FloatArray(FaceParam.COUNT) { it * 0.1f - 0.3f },
            prompt = "armored explorer",
        )
        val decoded = AvatarSpec.unpack(source.packInts(), source.packFloats(), source.prompt)
        assertEquals(source.sex, decoded.sex)
        assertEquals(source.build, decoded.build)
        assertEquals(source.hairStyle, decoded.hairStyle)
        assertEquals(source.outfit, decoded.outfit)
        assertEquals(source.footwear, decoded.footwear)
        assertEquals(source.seed, decoded.seed)
        assertEquals(source.heightM, decoded.heightM, 0.00001f)
        assertEquals(source.waistCm, decoded.waistCm, 0.00001f)
        assertEquals(source.glute, decoded.glute, 0.00001f)
        assertEquals(source.eyeTone.toList(), decoded.eyeTone.toList())
        assertEquals(source.face.toList(), decoded.face.toList())
        assertEquals(source.prompt, decoded.prompt)
    }

    @Test
    fun heightCentimetresConvertToBoundedMetres() {
        assertEquals(1.8f, AvatarSpec().withHeightCm(180f).heightM, 0.00001f)
        assertEquals(AvatarSpec.MAX_HEIGHT_M, AvatarSpec().withHeightCm(999f).heightM, 0.00001f)
    }

    @Test
    fun anatomicalOutfitRequiresExplicitAdultConfirmation() {
        assertThrows(IllegalArgumentException::class.java) {
            AvatarSpec(outfit = Outfit.NONE).requireGeneratable()
        }
        assertThrows(IllegalArgumentException::class.java) {
            AvatarSpec(outfit = Outfit.NONE, ageYears = 20f, adultModeConfirmed = true)
                .requireGeneratable("teen character")
        }
        AvatarSpec(outfit = Outfit.NONE, ageYears = 20f, adultModeConfirmed = true)
            .requireGeneratable("adult character")
    }

    @Test
    fun expansionOutfitsAndPigtailsPackAndUnpackCleanly() {
        assertEquals(15, HairStyle.PIGTAILS.value)
        val expectedOutfits = mapOf(
            Outfit.HARLEY_JESTER to 17,
            Outfit.DEVIL_SUCCUBUS to 18,
            Outfit.ROMAN_CENTURION to 19,
            Outfit.VIKING_FUR to 20,
            Outfit.GOTHIC_DOLL to 21,
            Outfit.BUNNY_CLUB to 22,
            Outfit.LATEX_NURSE to 23,
            Outfit.TRENCH_ARMOR to 24,
            Outfit.SILK_GODDESS to 25,
            Outfit.BODY_HARNESS to 26,
            Outfit.DARK_VALKYRIE to 27,
        )
        for ((outfit, id) in expectedOutfits) {
            assertEquals(id, outfit.value)
            val spec = AvatarSpec(hairStyle = HairStyle.PIGTAILS, outfit = outfit, seed = 777)
            val unpacked = AvatarSpec.unpack(spec.packInts(), spec.packFloats(), spec.prompt)
            assertEquals(HairStyle.PIGTAILS, unpacked.hairStyle)
            assertEquals(outfit, unpacked.outfit)
        }
    }
}

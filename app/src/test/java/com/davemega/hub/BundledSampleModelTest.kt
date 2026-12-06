package com.davemega.hub

import org.junit.Assert.assertEquals
import org.junit.Test

class BundledSampleModelTest {

    private fun existsFor(vararg paths: String): (String) -> Boolean {
        val present = paths.toSet()
        return { it in present }
    }

    @Test
    fun prefersElenithWhenBothAssetsExist() {
        val pick = BundledSampleModel.pickBundledSampleAsset(
            existsFor(BundledSampleModel.ELENITH_ASSET, BundledSampleModel.LEGACY_ASSET)
        )
        assertEquals(BundledSampleModel.ELENITH_ASSET, pick)
    }

    @Test
    fun fallsBackToFemaleWhenElenithIsMissing() {
        val pick = BundledSampleModel.pickBundledSampleAsset(
            existsFor(BundledSampleModel.LEGACY_ASSET)
        )
        assertEquals(BundledSampleModel.LEGACY_ASSET, pick)
    }

    @Test
    fun labelReflectsElenithPresence() {
        assertEquals(
            "Elenith (bundled)",
            BundledSampleModel.pickBundledSampleLabel(existsFor(BundledSampleModel.ELENITH_ASSET))
        )
        assertEquals(
            "Built-in sample model",
            BundledSampleModel.pickBundledSampleLabel(existsFor(BundledSampleModel.LEGACY_ASSET))
        )
    }

    @Test
    fun extractedNameDerivesFromAssetFileName() {
        assertEquals("elenith-bundled.glb", BundledSampleModel.extractedNameFor("models/elenith.glb"))
        assertEquals("female-bundled.glb", BundledSampleModel.extractedNameFor("models/female.glb"))
    }
}

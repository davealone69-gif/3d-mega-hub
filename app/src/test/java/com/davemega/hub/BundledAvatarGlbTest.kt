package com.davemega.hub

import com.davemega.hub.avatarforge.GlbValidator
import java.io.File
import org.junit.Assert.assertTrue
import org.junit.Test

class BundledAvatarGlbTest {
    @Test
    fun bundledAvatarIsCompatibleWithFilamentMorphRequirements() {
        val asset = File("src/main/assets/models/female.glb")
        assertTrue("Bundled avatar asset is missing at ${asset.absolutePath}", asset.isFile)
        GlbValidator.validate(asset)
    }

    @Test
    fun bundledElenithIsCompatibleWhenTheOwnerShipsIt() {
        // Optional asset: the owner pushes models/elenith.glb out-of-band. When present it
        // must pass the same Filament morph requirements as the legacy sample.
        val elenith = File("src/main/assets/models/elenith.glb")
        if (elenith.isFile) {
            assertTrue("Elenith bundled asset must be non-empty", elenith.length() > 0L)
            GlbValidator.validate(elenith)
        }
    }
}

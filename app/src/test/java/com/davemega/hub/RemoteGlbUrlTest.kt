package com.davemega.hub

import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Test
import java.net.URI

class RemoteGlbUrlTest {
    @Test
    fun rewritesDropboxShareLinkDlZeroToDirectDownloadPreservingRlkey() {
        val input =
            "https://www.dropbox.com/scl/fi/kib2ndd9ec1bwkza8jc0j/mylove.glb?rlkey=kn1mngyrmlir2p6650xwxo1pv&st=rv0d7501&dl=0"
        val normalized = RemoteGlbUrl.normalizeDownloadUrl(input)
        assertEquals(
            "https://www.dropbox.com/scl/fi/kib2ndd9ec1bwkza8jc0j/mylove.glb?rlkey=kn1mngyrmlir2p6650xwxo1pv&st=rv0d7501&dl=1",
            normalized.toString()
        )
        assertEquals("mylove.glb", RemoteGlbUrl.deriveDisplayName(normalized))
    }

    @Test
    fun extractsUrlFromSharedTextAndAddsDlOneWhenMissing() {
        val shared =
            "Open my model https://www.dropbox.com/s/abc123xyz/avatar_mesh.glb?raw=0."
        val normalized = RemoteGlbUrl.normalizeDownloadUrl(shared)
        assertEquals("https://www.dropbox.com/s/abc123xyz/avatar_mesh.glb?dl=1", normalized.toString())
        assertEquals("avatar_mesh.glb", RemoteGlbUrl.deriveDisplayName(normalized))
    }

    @Test
    fun rejectsCleartextRemoteHttpAndDowngradeRedirects() {
        assertThrows(IllegalArgumentException::class.java) {
            RemoteGlbUrl.normalizeDownloadUrl("http://example.com/model.glb")
        }
        val origin = URI("https://www.dropbox.com/scl/fi/id/mylove.glb?dl=1")
        assertThrows(IllegalArgumentException::class.java) {
            RemoteGlbUrl.validateRedirectTarget(origin, "http://dl.dropboxusercontent.com/mylove.glb")
        }
        assertThrows(IllegalArgumentException::class.java) {
            RemoteGlbUrl.validateRedirectTarget(origin, "https://localhost:8443/mylove.glb")
        }
    }

    @Test
    fun unescapesMarkdownUnderscoresAndHtmlAmpersandsInDropboxShowcaseLink() {
        val pasted =
            "Use this https://www.dropbox.com/scl/fi/exampleid/showcase\\_pack\\_-\\_14\\_anims.glb?rlkey=testkey&amp;st=testst&amp;dl=0"
        val normalized = RemoteGlbUrl.normalizeDownloadUrl(pasted)
        assertEquals(
            "https://www.dropbox.com/scl/fi/exampleid/showcase_pack_-_14_anims.glb?rlkey=testkey&st=testst&dl=1",
            normalized.toString()
        )
        assertEquals("showcase_pack_-_14_anims.glb", RemoteGlbUrl.deriveDisplayName(normalized))
    }

    @Test
    fun preservesPercentEncodedSpacesAndParenthesesInDropboxPathWithoutDoubleEncoding() {
        val input =
            "https://www.dropbox.com/scl/fi/abc123/heather%20%281%29.glb?rlkey=xyz987&st=123456&dl=0"
        val normalized = RemoteGlbUrl.normalizeDownloadUrl(input)
        assertEquals(
            "https://www.dropbox.com/scl/fi/abc123/heather%20%281%29.glb?rlkey=xyz987&st=123456&dl=1",
            normalized.toString()
        )
        assertEquals("heather (1).glb", RemoteGlbUrl.deriveDisplayName(normalized))
    }

    @Test
    fun encodesRawSpacesInDirectDropboxUrlAndRewritesGoogleDriveViewLink() {
        val rawSpaced = "https://www.dropbox.com/scl/fi/abc123/New folder/gothic duelist (1).glb?rlkey=key1&dl=0"
        val normalizedDropbox = RemoteGlbUrl.normalizeDownloadUrl(rawSpaced)
        assertEquals(
            "https://www.dropbox.com/scl/fi/abc123/New%20folder/gothic%20duelist%20(1).glb?rlkey=key1&dl=1",
            normalizedDropbox.toString()
        )
        assertEquals("gothic duelist (1).glb", RemoteGlbUrl.deriveDisplayName(normalizedDropbox))

        val driveView = "https://drive.google.com/file/d/1AbCdEfGhIjKlMnOpQrStUv/view?usp=sharing"
        assertEquals(
            "https://drive.google.com/uc?export=download&id=1AbCdEfGhIjKlMnOpQrStUv",
            RemoteGlbUrl.normalizeDownloadUrl(driveView).toString()
        )
    }
}


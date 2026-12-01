package com.davemega.hub

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class DropboxCloudManagerTest {
    @Test
    fun roundTripsMultipleDropboxProfilesAndActiveSelection() {
        val state = DropboxProfileState(
            profiles = listOf(
                DropboxAccountProfile(
                    id = "dbx_personal",
                    label = "Personal Dropbox",
                    folderPath = "/New folder",
                    accessToken = "sl.tokenOne123"
                ),
                DropboxAccountProfile(
                    id = "dbx_studio",
                    label = "3D Models Dropbox",
                    folderPath = "3d real/",
                    accessToken = ""
                )
            ),
            activeProfileId = "dbx_studio"
        )
        val encoded = DropboxCloudManager.encodeState(state)
        val decoded = DropboxCloudManager.decodeState(encoded)
        assertEquals(2, decoded.profiles.size)
        assertEquals("dbx_studio", decoded.activeProfileId)
        assertEquals("3D Models Dropbox", decoded.activeProfile.label)
        assertEquals("/3d real", decoded.activeProfile.folderPath)
        assertEquals("sl.tokenOne123", decoded.profiles[0].accessToken)
    }

    @Test
    fun buildsAsciiSafeDropboxApiArgHeaderForUnicodeAndSpaces() {
        val dest = DropboxCloudManager.buildUploadDestinationPath("New folder", "café_avatar (1)")
        assertEquals("/New folder/café_avatar (1).glb", dest)
        val header = DropboxCloudManager.buildUploadApiArgHeader(dest, autorename = true)
        assertTrue("Dropbox-API-Arg header must be pure ASCII", header.all { it.code in 0x20..0x7E })
        assertTrue(header.contains("""/New folder/caf\u00e9_avatar (1).glb"""))
    }

    @Test
    fun parsesDropboxSearchV2GlbMatches() {
        val sampleJson = """
            {
              "matches": [
                {
                  "metadata": {
                    ".tag": "metadata",
                    "metadata": {
                      ".tag": "file",
                      "name": "gothic-crimson-duelist-rigged.glb",
                      "path_display": "/New folder/gothic-crimson-duelist-rigged.glb",
                      "size": 6034512
                    }
                  }
                },
                {
                  "metadata": {
                    ".tag": "metadata",
                    "metadata": {
                      ".tag": "file",
                      "name": "heather (1).glb",
                      "path_display": "/3d real/heather (1).glb",
                      "size": 6591200
                    }
                  }
                }
              ]
            }
        """.trimIndent()
        val parsed = DropboxCloudManager.parseSearchMatches(sampleJson)
        assertEquals(2, parsed.size)
        assertEquals("gothic-crimson-duelist-rigged.glb", parsed[0].name)
        assertEquals("/New folder/gothic-crimson-duelist-rigged.glb", parsed[0].pathDisplay)
        assertEquals(6034512L, parsed[0].sizeBytes)
        assertEquals("/3d real/heather (1).glb", parsed[1].pathDisplay)
    }
}

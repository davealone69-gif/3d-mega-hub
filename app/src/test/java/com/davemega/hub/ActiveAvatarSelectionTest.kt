package com.davemega.hub

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ActiveAvatarSelectionTest {
    @Test fun selectedModelWinsEvenWhenAnotherModelIsNewer() {
        val directory = java.nio.file.Files.createTempDirectory("avatar-selection-").toFile()
        try {
            val selected = File(directory, "Elenith.glb").apply { writeBytes(byteArrayOf(1)); setLastModified(1000L) }
            File(directory, "generated.glb").writeBytes(byteArrayOf(2))
            assertEquals(selected, ActiveAvatarSelection.resolve(selected.path))
        } finally { directory.deleteRecursively() }
    }

    @Test fun absentMissingEmptyAndDirectorySelectionsNeverSubstitute() {
        val directory = java.nio.file.Files.createTempDirectory("avatar-selection-").toFile()
        try {
            File(directory, "another-avatar.glb").writeBytes(byteArrayOf(1))
            val empty = File(directory, "empty.glb").apply { createNewFile() }
            assertNull(ActiveAvatarSelection.resolve(null))
            assertNull(ActiveAvatarSelection.resolve(File(directory, "deleted.glb").path))
            assertNull(ActiveAvatarSelection.resolve(empty.path))
            assertNull(ActiveAvatarSelection.resolve(directory.path))
        } finally { directory.deleteRecursively() }
    }
}

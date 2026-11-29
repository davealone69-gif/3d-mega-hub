package com.davemega.hub.avatarforge

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class DiagnosticDownloadsPolicyTest {

    @After
    fun resetFlag() {
        DiagnosticDownloads.instrumentationExportEnabled = false
    }

    @Test
    fun defaultPhoneSessionsDoNotExportReportsToDownloads() {
        assertFalse(DiagnosticDownloads.instrumentationExportEnabled)
        assertFalse(DiagnosticDownloads.shouldExport(isInstrumentation = false, userOptIn = false))
    }

    @Test
    fun instrumentationOrExplicitUserOptInEnablesDedicatedSubfolderExport() {
        assertTrue(DiagnosticDownloads.shouldExport(isInstrumentation = true, userOptIn = false))
        assertTrue(DiagnosticDownloads.shouldExport(isInstrumentation = false, userOptIn = true))
        assertTrue(DiagnosticDownloads.shouldExport(isInstrumentation = true, userOptIn = true))
        assertEquals("3D Mega Hub Diagnostics", DiagnosticDownloads.DIRECTORY_NAME)
    }
}

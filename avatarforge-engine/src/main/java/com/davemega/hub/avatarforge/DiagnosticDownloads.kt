package com.davemega.hub.avatarforge

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import java.io.File
import java.io.OutputStream

/**
 * Controls persistence and automatic cleanup of renderer diagnostic artifacts.
 *
 * By default on end-user devices, diagnostic JSON/PNG reports are NOT exported to public
 * `Downloads` (which Android file managers flatten into the top-level Downloads feed), and any
 * stale diagnostic files are cleaned up automatically.
 *
 * Export to `Downloads/3D Mega Hub Diagnostics/` occurs only when:
 * 1. Automated Android instrumentation tests explicitly set [instrumentationExportEnabled], or
 * 2. The user explicitly opts in via [setUserDownloadsExportEnabled] in Studio settings.
 */
object DiagnosticDownloads {
    const val DIRECTORY_NAME = "3D Mega Hub Diagnostics"
    private const val PREFS_NAME = "avatarforge_diagnostic_exports"
    private const val KEY_EXPORT_ENABLED = "export_reports_to_downloads"
    private const val RETENTION_MAX_AGE_SECONDS = 24L * 60L * 60L

    private val APP_PRIVATE_DIAGNOSTIC_FILES = listOf(
        "renderer_diagnostics.json",
        "renderer_telemetry.json",
        "imported_glb_diagnostic.png",
        "generated_avatar_diagnostic.png",
        "failed_render.png"
    )

    /** Enabled only by AndroidJUnitRunner smoke/runtime instrumentation suites. */
    @Volatile
    var instrumentationExportEnabled: Boolean = false

    internal fun shouldExport(
        isInstrumentation: Boolean,
        userOptIn: Boolean
    ): Boolean = isInstrumentation || userOptIn

    fun isUserDownloadsExportEnabled(context: Context): Boolean =
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .getBoolean(KEY_EXPORT_ENABLED, false)

    fun setUserDownloadsExportEnabled(context: Context, enabled: Boolean) {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            .edit()
            .putBoolean(KEY_EXPORT_ENABLED, enabled)
            .apply()
        if (!enabled && !instrumentationExportEnabled) {
            deleteAllReports(context)
        }
    }

    fun shouldExportToDownloads(context: Context): Boolean =
        shouldExport(
            isInstrumentation = instrumentationExportEnabled,
            userOptIn = isUserDownloadsExportEnabled(context)
        )

    fun saveIfEnabled(
        context: Context,
        displayName: String,
        mimeType: String,
        write: (OutputStream) -> Unit
    ): Uri? {
        if (!shouldExportToDownloads(context)) return null
        return save(context, displayName, mimeType, write)
    }

    fun save(
        context: Context,
        displayName: String,
        mimeType: String,
        write: (OutputStream) -> Unit
    ): Uri {
        require(displayName.isNotBlank() && File(displayName).name == displayName) {
            "Diagnostic filename must not contain a path."
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val resolver = context.contentResolver
            val collection = MediaStore.Downloads.EXTERNAL_CONTENT_URI
            val relativePath = "${Environment.DIRECTORY_DOWNLOADS}/$DIRECTORY_NAME/"
            if (!instrumentationExportEnabled) {
                pruneNumberedDuplicatesQ(resolver, collection, relativePath, displayName)
            }
            val existing = resolver.query(
                collection,
                arrayOf(MediaStore.MediaColumns._ID),
                "${MediaStore.MediaColumns.DISPLAY_NAME}=? AND ${MediaStore.MediaColumns.RELATIVE_PATH}=?",
                arrayOf(displayName, relativePath),
                null
            )?.use { cursor ->
                if (cursor.moveToFirst()) {
                    Uri.withAppendedPath(collection, cursor.getLong(0).toString())
                } else null
            }
            val values = ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, displayName)
                put(MediaStore.MediaColumns.MIME_TYPE, mimeType)
                put(MediaStore.MediaColumns.RELATIVE_PATH, relativePath)
                put(MediaStore.MediaColumns.IS_PENDING, 1)
            }
            val uri = existing ?: resolver.insert(collection, values)
                ?: error("Android could not create a Downloads entry for $displayName.")
            if (existing != null) {
                val updated = runCatching { resolver.update(uri, values, null, null) }.getOrDefault(0)
                if (updated != 1) {
                    val fallback = resolver.insert(collection, values)
                        ?: error("Android could not recreate the Downloads entry for $displayName.")
                    return writePendingEntry(resolver, fallback, isExisting = false, displayName = displayName, write = write)
                }
            }
            return writePendingEntry(resolver, uri, isExisting = existing != null, displayName = displayName, write = write)
        }

        val directory = File(
            context.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS)
                ?: context.filesDir,
            DIRECTORY_NAME
        )
        check(directory.isDirectory || directory.mkdirs()) {
            "Could not create the app-specific diagnostic Downloads directory."
        }
        val destination = File(directory, displayName)
        val temporary = File(directory, "$displayName.part")
        try {
            temporary.outputStream().buffered().use(write)
            check(temporary.renameTo(destination)) {
                "Could not atomically publish $displayName in app-specific Downloads."
            }
        } catch (failure: Throwable) {
            temporary.delete()
            throw failure
        }
        return Uri.fromFile(destination)
    }

    /**
     * Automatically cleans up diagnostic clutter on app launch:
     * - When Downloads export is disabled (default), deletes all app-owned diagnostic entries
     *   from `Downloads/3D Mega Hub Diagnostics/` and app-private diagnostic scratch files.
     * - When Downloads export is explicitly enabled by the user, auto-expires entries older
     *   than 24 hours so reports never accumulate.
     */
    fun autoCleanOnStartup(context: Context): Int {
        if (instrumentationExportEnabled) return 0
        if (!isUserDownloadsExportEnabled(context)) {
            return deleteAllReports(context)
        }
        return pruneExpiredReports(context, RETENTION_MAX_AGE_SECONDS)
    }

    /**
     * Deletes all app-owned render/diagnostic reports from `Downloads/3D Mega Hub Diagnostics/`
     * as well as app-private diagnostic scratch files. Returns the number of removed items.
     */
    fun deleteAllReports(context: Context): Int {
        var removed = 0
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val resolver = context.contentResolver
            val collection = MediaStore.Downloads.EXTERNAL_CONTENT_URI
            val relativePath = "${Environment.DIRECTORY_DOWNLOADS}/$DIRECTORY_NAME/"
            val ids = mutableListOf<Long>()
            runCatching {
                resolver.query(
                    collection,
                    arrayOf(MediaStore.MediaColumns._ID),
                    "${MediaStore.MediaColumns.RELATIVE_PATH}=?",
                    arrayOf(relativePath),
                    null
                )?.use { cursor ->
                    while (cursor.moveToNext()) {
                        ids += cursor.getLong(0)
                    }
                }
            }
            for (id in ids) {
                val uri = Uri.withAppendedPath(collection, id.toString())
                val count = runCatching { resolver.delete(uri, null, null) }.getOrDefault(0)
                if (count > 0) removed += count
            }
        }

        runCatching {
            val appDownloadsDir = File(
                context.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS) ?: context.filesDir,
                DIRECTORY_NAME
            )
            if (appDownloadsDir.isDirectory) {
                appDownloadsDir.listFiles()?.forEach { file ->
                    if (file.delete()) removed++
                }
                appDownloadsDir.delete()
            }
        }

        runCatching {
            context.getExternalFilesDir(null)?.let { extDir ->
                for (name in APP_PRIVATE_DIAGNOSTIC_FILES) {
                    val file = File(extDir, name)
                    if (file.isFile && file.delete()) removed++
                }
            }
        }

        runCatching {
            val avatarsDir = File(context.filesDir, "avatars")
            avatarsDir.listFiles()?.forEach { file ->
                if (file.isFile && file.name.startsWith("diagnostic-seed-1337-") && file.delete()) {
                    removed++
                }
            }
        }

        return removed
    }

    private fun pruneExpiredReports(context: Context, maxAgeSeconds: Long): Int {
        var removed = 0
        val nowSeconds = System.currentTimeMillis() / 1000L
        val cutoffSeconds = nowSeconds - maxAgeSeconds
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val resolver = context.contentResolver
            val collection = MediaStore.Downloads.EXTERNAL_CONTENT_URI
            val relativePath = "${Environment.DIRECTORY_DOWNLOADS}/$DIRECTORY_NAME/"
            val expiredIds = mutableListOf<Long>()
            runCatching {
                resolver.query(
                    collection,
                    arrayOf(MediaStore.MediaColumns._ID, MediaStore.MediaColumns.DATE_MODIFIED),
                    "${MediaStore.MediaColumns.RELATIVE_PATH}=? AND ${MediaStore.MediaColumns.DATE_MODIFIED}<?",
                    arrayOf(relativePath, cutoffSeconds.toString()),
                    null
                )?.use { cursor ->
                    while (cursor.moveToNext()) {
                        expiredIds += cursor.getLong(0)
                    }
                }
            }
            for (id in expiredIds) {
                val uri = Uri.withAppendedPath(collection, id.toString())
                val count = runCatching { resolver.delete(uri, null, null) }.getOrDefault(0)
                if (count > 0) removed += count
            }
        }
        return removed
    }

    private fun pruneNumberedDuplicatesQ(
        resolver: android.content.ContentResolver,
        collection: Uri,
        relativePath: String,
        displayName: String
    ) {
        val dot = displayName.lastIndexOf('.')
        val stem = if (dot > 0) displayName.substring(0, dot) else displayName
        val ext = if (dot > 0) displayName.substring(dot) else ""
        val duplicatePattern = "$stem (%)$ext"
        val ids = mutableListOf<Long>()
        runCatching {
            resolver.query(
                collection,
                arrayOf(MediaStore.MediaColumns._ID),
                "${MediaStore.MediaColumns.RELATIVE_PATH}=? AND ${MediaStore.MediaColumns.DISPLAY_NAME} LIKE ?",
                arrayOf(relativePath, duplicatePattern),
                null
            )?.use { cursor ->
                while (cursor.moveToNext()) {
                    ids += cursor.getLong(0)
                }
            }
        }
        for (id in ids) {
            runCatching {
                resolver.delete(Uri.withAppendedPath(collection, id.toString()), null, null)
            }
        }
    }

    private fun writePendingEntry(
        resolver: android.content.ContentResolver,
        uri: Uri,
        isExisting: Boolean,
        displayName: String,
        write: (OutputStream) -> Unit
    ): Uri {
        try {
            resolver.openOutputStream(uri, "wt")?.use(write)
                ?: error("Android could not open the Downloads entry for $displayName.")
            val completed = ContentValues().apply {
                put(MediaStore.MediaColumns.IS_PENDING, 0)
            }
            check(resolver.update(uri, completed, null, null) == 1) {
                "Android could not publish $displayName in Downloads."
            }
            return uri
        } catch (failure: Throwable) {
            if (!isExisting) {
                runCatching { resolver.delete(uri, null, null) }
            } else {
                runCatching {
                    resolver.update(
                        uri,
                        ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) },
                        null,
                        null
                    )
                }
            }
            throw failure
        }
    }

    fun locationLabel(): String =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            "Downloads/$DIRECTORY_NAME"
        } else {
            "app-specific Downloads/$DIRECTORY_NAME"
        }
}

package com.davemega.hub

import com.davemega.hub.avatarforge.GlbValidator
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.nio.charset.StandardCharsets
import java.util.Locale

data class DropboxAccountProfile(
    val id: String,
    val label: String,
    val folderPath: String = "/3D Mega Hub",
    val accessToken: String = ""
) {
    val hasDirectToken: Boolean
        get() = accessToken.trim().isNotEmpty()
}

data class DropboxProfileState(
    val profiles: List<DropboxAccountProfile>,
    val activeProfileId: String
) {
    val activeProfile: DropboxAccountProfile
        get() = profiles.firstOrNull { it.id == activeProfileId } ?: profiles.first()
}

data class DropboxRemoteGlbEntry(
    val name: String,
    val pathDisplay: String,
    val sizeBytes: Long
)

data class DropboxUploadResult(
    val name: String,
    val pathDisplay: String,
    val sizeBytes: Long
)

/**
 * Multi-Dropbox profile manager and direct Dropbox HTTP v2 `.glb` client.
 *
 * Uses pure-Kotlin JSON serialization (no Android `org.json.JSONObject` dependency) so all
 * profile, path, and `Dropbox-API-Arg` header codecs run deterministically in plain JVM unit tests.
 */
internal object DropboxCloudManager {
    private const val UPLOAD_ENDPOINT = "https://content.dropboxapi.com/2/files/upload"
    private const val DOWNLOAD_ENDPOINT = "https://content.dropboxapi.com/2/files/download"
    private const val SEARCH_ENDPOINT = "https://api.dropboxapi.com/2/files/search_v2"
    private const val ACCOUNT_ENDPOINT = "https://api.dropboxapi.com/2/users/get_current_account"

    fun defaultState(): DropboxProfileState {
        val p1 = DropboxAccountProfile(
            id = "dropbox_1",
            label = "Dropbox 1 (Main)",
            folderPath = "/3D Mega Hub"
        )
        val p2 = DropboxAccountProfile(
            id = "dropbox_2",
            label = "Dropbox 2 (Alt)",
            folderPath = "/3D Mega Hub"
        )
        return DropboxProfileState(profiles = listOf(p1, p2), activeProfileId = p1.id)
    }

    fun normalizeFolderPath(raw: String): String {
        val cleaned = raw.trim().replace('\\', '/')
            .replace(Regex("/+"), "/")
            .trimEnd('/')
        if (cleaned.isEmpty() || cleaned == "/") return ""
        return if (cleaned.startsWith('/')) cleaned else "/$cleaned"
    }

    fun sanitizeGlbFileName(rawName: String): String {
        val cleaned = rawName
            .replace('\\', '_')
            .replace('/', '_')
            .filter { ch -> !ch.isISOControl() && ch !in charArrayOf(':', '*', '?', '"', '<', '>', '|') }
            .trim()
            .take(96)
        val base = cleaned.ifEmpty { "avatar_export.glb" }
        return if (base.lowercase(Locale.ROOT).endsWith(".glb")) base else "$base.glb"
    }

    fun buildUploadDestinationPath(folderPath: String, desiredFileName: String): String {
        val normFolder = normalizeFolderPath(folderPath)
        val safeName = sanitizeGlbFileName(desiredFileName)
        return "$normFolder/$safeName"
    }

    /**
     * Dropbox HTTP headers (`Dropbox-API-Arg`) strictly reject raw bytes >= 0x7F; non-ASCII
     * characters must be `\uXXXX`-escaped inside the JSON header string.
     */
    fun escapeJsonAsciiHeaderString(value: String): String {
        val sb = StringBuilder(value.length + 8)
        for (ch in value) {
            when {
                ch == '"' -> sb.append("\\\"")
                ch == '\\' -> sb.append("\\\\")
                ch == '\b' -> sb.append("\\b")
                ch == '\u000C' -> sb.append("\\f")
                ch == '\n' -> sb.append("\\n")
                ch == '\r' -> sb.append("\\r")
                ch == '\t' -> sb.append("\\t")
                ch.code < 0x20 || ch.code > 0x7E -> {
                    sb.append(String.format(Locale.US, "\\u%04x", ch.code))
                }
                else -> sb.append(ch)
            }
        }
        return sb.toString()
    }

    fun buildUploadApiArgHeader(destinationPath: String, autorename: Boolean = true): String {
        val escapedPath = escapeJsonAsciiHeaderString(destinationPath)
        val autoFlag = if (autorename) "true" else "false"
        return """{"path":"$escapedPath","mode":"add","autorename":$autoFlag,"mute":false,"strict_conflict":false}"""
    }

    fun buildDownloadApiArgHeader(remotePath: String): String {
        val normalized = if (remotePath.trim().startsWith('/')) remotePath.trim() else "/${remotePath.trim()}"
        return """{"path":"${escapeJsonAsciiHeaderString(normalized)}"}"""
    }

    fun encodeState(state: DropboxProfileState): String {
        val profilesJson = state.profiles.joinToString(",") { p ->
            """{"id":"${escapeJsonAsciiHeaderString(p.id)}","label":"${escapeJsonAsciiHeaderString(p.label)}","folder":"${escapeJsonAsciiHeaderString(normalizeFolderPath(p.folderPath).ifEmpty { "/" })}","token":"${escapeJsonAsciiHeaderString(p.accessToken.trim())}"}"""
        }
        return """{"active":"${escapeJsonAsciiHeaderString(state.activeProfileId)}","profiles":[$profilesJson]}"""
    }

    fun decodeState(rawJson: String?): DropboxProfileState {
        if (rawJson.isNullOrBlank()) return defaultState()
        val active = extractJsonStringField(rawJson, "active")
        val profilesBlock = Regex(""""profiles"\s*:\s*\[(.*)\]""", RegexOption.DOT_MATCHES_ALL)
            .find(rawJson)?.groupValues?.getOrNull(1).orEmpty()
        val objectRegex = Regex("""\{[^{}]*\}""")
        val parsed = objectRegex.findAll(profilesBlock).mapNotNull { match ->
            val obj = match.value
            val id = extractJsonStringField(obj, "id")?.takeIf { it.isNotBlank() } ?: return@mapNotNull null
            val label = extractJsonStringField(obj, "label")?.takeIf { it.isNotBlank() } ?: "Dropbox"
            val folder = extractJsonStringField(obj, "folder") ?: "/3D Mega Hub"
            val token = extractJsonStringField(obj, "token").orEmpty()
            DropboxAccountProfile(
                id = id,
                label = label,
                folderPath = if (folder == "/") "/" else normalizeFolderPath(folder).ifEmpty { "/3D Mega Hub" },
                accessToken = token
            )
        }.toList()

        if (parsed.isEmpty()) return defaultState()
        val resolvedActive = parsed.firstOrNull { it.id == active }?.id ?: parsed.first().id
        return DropboxProfileState(profiles = parsed, activeProfileId = resolvedActive)
    }

    fun verifyAccountSummary(profile: DropboxAccountProfile): String {
        val token = requireBearerToken(profile)
        val conn = (URL(ACCOUNT_ENDPOINT).openConnection() as HttpURLConnection).apply {
            connectTimeout = 15_000
            readTimeout = 20_000
            requestMethod = "POST"
            doOutput = true
            useCaches = false
            setRequestProperty("Authorization", "Bearer $token")
            setRequestProperty("Content-Type", "application/json")
        }
        try {
            conn.outputStream.use { it.write("null".toByteArray(StandardCharsets.UTF_8)) }
            val code = conn.responseCode
            val body = readResponseBody(conn, code)
            if (code !in 200..299) {
                throw IllegalStateException(formatDropboxHttpError("Account check", code, body))
            }
            val displayName = extractJsonStringField(body, "display_name").orEmpty()
            val email = extractJsonStringField(body, "email").orEmpty()
            return when {
                displayName.isNotBlank() && email.isNotBlank() -> "$displayName ($email)"
                email.isNotBlank() -> email
                displayName.isNotBlank() -> displayName
                else -> "Connected Dropbox account"
            }
        } finally {
            conn.disconnect()
        }
    }

    fun uploadGlbToDropbox(
        profile: DropboxAccountProfile,
        sourceFile: File,
        desiredFileName: String = sourceFile.name,
        autorename: Boolean = true,
        onProgress: (uploadedBytes: Long, totalBytes: Long) -> Unit = { _, _ -> }
    ): DropboxUploadResult {
        val token = requireBearerToken(profile)
        GlbValidator.validate(sourceFile)
        val totalBytes = sourceFile.length()
        val destinationPath = buildUploadDestinationPath(profile.folderPath, desiredFileName)
        val apiArg = buildUploadApiArgHeader(destinationPath, autorename = autorename)

        val conn = (URL(UPLOAD_ENDPOINT).openConnection() as HttpURLConnection).apply {
            connectTimeout = 20_000
            readTimeout = 90_000
            requestMethod = "POST"
            doOutput = true
            useCaches = false
            setFixedLengthStreamingMode(totalBytes)
            setRequestProperty("Authorization", "Bearer $token")
            setRequestProperty("Content-Type", "application/octet-stream")
            setRequestProperty("Dropbox-API-Arg", apiArg)
        }
        try {
            sourceFile.inputStream().use { input ->
                conn.outputStream.use { output ->
                    val buffer = ByteArray(64 * 1024)
                    var sent = 0L
                    while (true) {
                        val n = input.read(buffer)
                        if (n < 0) break
                        output.write(buffer, 0, n)
                        sent += n
                        onProgress(sent, totalBytes)
                    }
                    output.flush()
                }
            }
            val code = conn.responseCode
            val body = readResponseBody(conn, code)
            if (code !in 200..299) {
                throw IllegalStateException(formatDropboxHttpError("Dropbox upload", code, body))
            }
            val uploadedName = extractJsonStringField(body, "name") ?: sanitizeGlbFileName(desiredFileName)
            val pathDisplay = extractJsonStringField(body, "path_display") ?: destinationPath
            val size = Regex(""""size"\s*:\s*(\d+)""").find(body)?.groupValues?.getOrNull(1)?.toLongOrNull() ?: totalBytes
            return DropboxUploadResult(name = uploadedName, pathDisplay = pathDisplay, sizeBytes = size)
        } finally {
            conn.disconnect()
        }
    }

    fun searchGlbFiles(profile: DropboxAccountProfile, maxResults: Int = 35): List<DropboxRemoteGlbEntry> {
        val token = requireBearerToken(profile)
        val scopedPath = normalizeFolderPath(profile.folderPath)
        val scopedMatches = executeSearchV2(token, scopedPath, maxResults)
        if (scopedMatches.isNotEmpty() || scopedPath.isEmpty()) {
            return scopedMatches
        }
        // If the configured subfolder had no .glb files yet, fall back to searching the entire Dropbox account.
        return executeSearchV2(token, "", maxResults)
    }

    private fun executeSearchV2(token: String, folderPath: String, maxResults: Int): List<DropboxRemoteGlbEntry> {
        val pathField = if (folderPath.isNotEmpty()) {
            ""","path":"${escapeJsonAsciiHeaderString(folderPath)}""""
        } else {
            ""
        }
        val requestJson =
            """{"query":"glb","options":{"max_results":${maxResults.coerceIn(1, 100)},"file_extensions":["glb"],"filename_only":true$pathField}}"""

        val conn = (URL(SEARCH_ENDPOINT).openConnection() as HttpURLConnection).apply {
            connectTimeout = 15_000
            readTimeout = 30_000
            requestMethod = "POST"
            doOutput = true
            useCaches = false
            setRequestProperty("Authorization", "Bearer $token")
            setRequestProperty("Content-Type", "application/json")
        }
        try {
            conn.outputStream.use { it.write(requestJson.toByteArray(StandardCharsets.UTF_8)) }
            val code = conn.responseCode
            val body = readResponseBody(conn, code)
            if (code !in 200..299) {
                throw IllegalStateException(formatDropboxHttpError("Dropbox search", code, body))
            }
            return parseSearchMatches(body)
        } finally {
            conn.disconnect()
        }
    }

    internal fun parseSearchMatches(responseJson: String): List<DropboxRemoteGlbEntry> {
        val results = mutableListOf<DropboxRemoteGlbEntry>()
        val seenPaths = HashSet<String>()
        // Match metadata blocks containing `.glb` names and paths.
        val blockRegex = Regex("""\{[^{}]*"path_display"\s*:\s*"(?:\\.|[^"\\])*\.glb"[^{}]*\}""", RegexOption.IGNORE_CASE)
        for (match in blockRegex.findAll(responseJson)) {
            val block = match.value
            val pathDisplay = extractJsonStringField(block, "path_display") ?: continue
            if (!pathDisplay.lowercase(Locale.ROOT).endsWith(".glb")) continue
            if (!seenPaths.add(pathDisplay.lowercase(Locale.ROOT))) continue
            val name = extractJsonStringField(block, "name")
                ?: pathDisplay.substringAfterLast('/')
            val size = Regex(""""size"\s*:\s*(\d+)""").find(block)?.groupValues?.getOrNull(1)?.toLongOrNull() ?: 0L
            results.add(DropboxRemoteGlbEntry(name = name, pathDisplay = pathDisplay, sizeBytes = size))
        }
        return results
    }

    fun downloadGlbToFile(
        profile: DropboxAccountProfile,
        remotePath: String,
        destinationTempFile: File,
        maxBytes: Long = GlbValidator.MAX_GLB_BYTES,
        onProgress: (downloadedBytes: Long, totalBytes: Long) -> Unit = { _, _ -> }
    ): String {
        val token = requireBearerToken(profile)
        val apiArg = buildDownloadApiArgHeader(remotePath)
        val conn = (URL(DOWNLOAD_ENDPOINT).openConnection() as HttpURLConnection).apply {
            connectTimeout = 20_000
            readTimeout = 90_000
            requestMethod = "POST"
            doOutput = false
            useCaches = false
            setRequestProperty("Authorization", "Bearer $token")
            setRequestProperty("Dropbox-API-Arg", apiArg)
        }
        try {
            val code = conn.responseCode
            if (code !in 200..299) {
                val errBody = readResponseBody(conn, code)
                throw IllegalStateException(formatDropboxHttpError("Dropbox download", code, errBody))
            }
            val totalLength = conn.contentLengthLong
            if (totalLength > maxBytes) {
                throw IllegalArgumentException(
                    "Dropbox GLB (${totalLength / (1024L * 1024L)} MiB) exceeds the ${maxBytes / (1024L * 1024L)} MiB import limit."
                )
            }
            conn.inputStream.use { input ->
                destinationTempFile.outputStream().use { output ->
                    val buffer = ByteArray(64 * 1024)
                    var total = 0L
                    while (true) {
                        val n = input.read(buffer)
                        if (n < 0) break
                        total += n
                        require(total <= maxBytes) {
                            "Dropbox GLB exceeds the ${maxBytes / (1024L * 1024L)} MiB import limit."
                        }
                        output.write(buffer, 0, n)
                        onProgress(total, totalLength)
                    }
                    require(total > 0L) { "Downloaded Dropbox GLB file was empty." }
                }
            }
            GlbValidator.validate(destinationTempFile)
            val resultHeader = conn.getHeaderField("Dropbox-API-Result").orEmpty()
            val headerName = extractJsonStringField(resultHeader, "name")
            return sanitizeGlbFileName(headerName ?: remotePath.substringAfterLast('/'))
        } finally {
            conn.disconnect()
        }
    }

    private fun requireBearerToken(profile: DropboxAccountProfile): String {
        val raw = profile.accessToken.trim().removePrefix("Bearer ").removePrefix("bearer ").trim()
        require(raw.isNotEmpty()) {
            "No Dropbox access token set for \"${profile.label}\". Paste a token for direct multi-account upload/browse, or tap \"Choose Dropbox App / Cloud Folder\"."
        }
        require(raw.none { it.isISOControl() || it.isWhitespace() }) {
            "Dropbox access token for \"${profile.label}\" must not contain spaces or line breaks."
        }
        return raw
    }

    private fun readResponseBody(conn: HttpURLConnection, code: Int): String {
        val stream = if (code in 200..299) conn.inputStream else conn.errorStream
        return stream?.bufferedReader(StandardCharsets.UTF_8)?.use { it.readText() }.orEmpty()
    }

    private fun formatDropboxHttpError(action: String, code: Int, body: String): String {
        val summary = extractJsonStringField(body, "error_summary")
        return when {
            code == 401 -> "$action unauthorized (HTTP 401): token for this Dropbox slot expired or is invalid. Generate a fresh token or use Choose Dropbox App."
            !summary.isNullOrBlank() -> "$action failed (HTTP $code): $summary"
            body.isNotBlank() -> "$action failed (HTTP $code): ${body.take(160)}"
            else -> "$action failed with HTTP $code."
        }
    }

    internal fun extractJsonStringField(json: String, key: String): String? {
        val pattern = Regex(""""${Regex.escape(key)}"\s*:\s*"((?:\\.|[^"\\])*)"""")
        val raw = pattern.find(json)?.groupValues?.getOrNull(1) ?: return null
        return unescapeJsonString(raw)
    }

    internal fun unescapeJsonString(raw: String): String {
        val sb = StringBuilder(raw.length)
        var i = 0
        while (i < raw.length) {
            val c = raw[i]
            if (c == '\\' && i + 1 < raw.length) {
                when (val next = raw[i + 1]) {
                    '"', '\\', '/' -> { sb.append(next); i += 2 }
                    'b' -> { sb.append('\b'); i += 2 }
                    'f' -> { sb.append('\u000C'); i += 2 }
                    'n' -> { sb.append('\n'); i += 2 }
                    'r' -> { sb.append('\r'); i += 2 }
                    't' -> { sb.append('\t'); i += 2 }
                    'u' -> {
                        if (i + 5 < raw.length) {
                            val hex = raw.substring(i + 2, i + 6)
                            val code = hex.toIntOrNull(16)
                            if (code != null) {
                                sb.append(code.toChar())
                                i += 6
                                continue
                            }
                        }
                        sb.append(c)
                        i += 1
                    }
                    else -> { sb.append(next); i += 2 }
                }
            } else {
                sb.append(c)
                i += 1
            }
        }
        return sb.toString()
    }
}

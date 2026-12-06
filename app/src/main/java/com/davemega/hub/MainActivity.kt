package com.davemega.hub

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.res.Configuration
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.OpenableColumns
import android.view.WindowManager
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.davemega.hub.avatarforge.GlbValidator
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.net.URL
import java.util.Locale
import java.util.UUID
import kotlin.concurrent.thread

private enum class HubPage(val label: String) {
    HOME("Home"), AVATAR("Avatar"), AI("AI"), VOICE("Voice"), SETTINGS("Settings")
}

private data class ChatLine(val fromUser: Boolean, val text: String)

private data class IncomingGlbRequest(
    val seq: Int,
    val url: String? = null,
    val uri: Uri? = null
)

class MainActivity : ComponentActivity() {
    private var incomingRequest by mutableStateOf<IncomingGlbRequest?>(null)
    private var incomingSeq = 0

    /**
     * Auto-hides Android's on-screen navigation buttons / gesture pill and status bar using
     * sticky transient swipe mode: swiping from an edge reveals system bars briefly and Android
     * automatically hides them again after a moment.
     */
    private fun applyImmersiveSystemBars() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        WindowInsetsControllerCompat(window, window.decorView).apply {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }
    }

    private fun dispatchIncomingIntent(sourceIntent: Intent?) {
        val url = extractIncomingGlbUrl(sourceIntent)
        val uri = if (url == null) extractIncomingGlbUri(sourceIntent) else null
        if (!url.isNullOrBlank() || uri != null) {
            incomingSeq += 1
            incomingRequest = IncomingGlbRequest(seq = incomingSeq, url = url, uri = uri)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        applyImmersiveSystemBars()
        if (savedInstanceState == null) {
            dispatchIncomingIntent(intent)
        }
        val initialImportUrl = extractIncomingGlbUrl(intent)
        val initialImportUri = if (initialImportUrl == null) extractIncomingGlbUri(intent) else null
        val startPage = resolveHubStartPage(
            openAvatarStudio = intent.getBooleanExtra(EXTRA_OPEN_AVATAR_STUDIO, false) ||
                initialImportUrl != null || initialImportUri != null
        )
        setContent {
            MaterialTheme(colorScheme = darkColorScheme()) {
                Surface(Modifier.fillMaxSize()) {
                    MegaHubApp(
                        startPage = startPage,
                        incomingRequest = incomingRequest
                    )
                }
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        dispatchIncomingIntent(intent)
    }

    override fun onResume() {
        super.onResume()
        applyImmersiveSystemBars()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            applyImmersiveSystemBars()
        }
    }
}

private fun extractIncomingGlbUrl(intent: Intent?): String? {
    if (intent == null) return null
    intent.getStringExtra(EXTRA_IMPORT_GLB_URL)?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
    if (intent.action == Intent.ACTION_SEND) {
        val sharedText = intent.getStringExtra(Intent.EXTRA_TEXT)?.trim().orEmpty()
        if (sharedText.contains("http://", ignoreCase = true) || sharedText.contains("https://", ignoreCase = true)) {
            return sharedText
        }
    }
    if (intent.action == Intent.ACTION_VIEW) {
        val data = intent.data
        val scheme = data?.scheme?.lowercase(Locale.ROOT)
        if (scheme == "https" || scheme == "http") {
            return data.toString()
        }
    }
    return null
}

private fun extractIncomingGlbUri(intent: Intent?): Uri? {
    if (intent == null) return null
    if (intent.action == Intent.ACTION_VIEW) {
        val data = intent.data
        val scheme = data?.scheme?.lowercase(Locale.ROOT)
        if (scheme == "content" || scheme == "file") return data
    }
    if (intent.action == Intent.ACTION_SEND) {
        @Suppress("DEPRECATION")
        val stream = intent.getParcelableExtra<Uri>(Intent.EXTRA_STREAM)
        if (stream != null) return stream
    }
    return null
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun MegaHubApp(
    startPage: HubStartPage,
    incomingRequest: IncomingGlbRequest? = null
) {
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("mega_hub", Context.MODE_PRIVATE) }
    var page by remember {
        mutableStateOf(if (startPage == HubStartPage.AVATAR) HubPage.AVATAR else HubPage.HOME)
    }
    var endpoint by remember { mutableStateOf(prefs.getString("ollama_url", "http://localhost:11434") ?: "http://localhost:11434") }
    var model by remember { mutableStateOf(prefs.getString("ollama_model", "llama3.2:1b") ?: "llama3.2:1b") }
    var connection by remember { mutableStateOf("Not checked") }
    var busy by remember { mutableStateOf(false) }
    var prompt by remember { mutableStateOf("") }
    var chat by remember { mutableStateOf(listOf<ChatLine>()) }
    var pendingReply by remember { mutableStateOf(false) }
    /* What the model actually said, i.e. the display transcript minus failed requests. */
    var history by remember { mutableStateOf(listOf<ChatTurn>()) }
    var avatarUri by remember { mutableStateOf(prefs.getString("avatar_uri", null)?.let(Uri::parse)) }
    var avatarName by remember { mutableStateOf(prefs.getString("avatar_name", null)?.takeIf { it.isNotBlank() } ?: BundledSampleModel.pickBundledSampleLabel(context)) }
    var avatarImporting by remember { mutableStateOf(false) }
    var avatarImportStatus by remember { mutableStateOf("Imported GLB files are copied into app-private storage and validated before use.") }
    var voiceText by remember {
        mutableStateOf("Hello there! Think how smooth fifty-two GPU face channels feel when we talk face to face.")
    }
    var showAiAvatarStage by remember { mutableStateOf(prefs.getBoolean("show_ai_avatar_stage", true)) }
    var autoSpeakAiReplies by remember { mutableStateOf(prefs.getBoolean("auto_speak_ai_replies", true)) }

    val speechController = remember(context) {
        AvatarSpeechController(
            context = context,
            initialSettings = SpeechSettings.decode(prefs.getString("speech_settings", null)),
            onPersistSettings = { saved ->
                prefs.edit().putString("speech_settings", SpeechSettings.encode(saved)).apply()
            }
        )
    }
    val speech = speechController.settings
    val availableVoices = speechController.availableVoices
    val voiceStatus = speechController.voiceStatus

    fun updateSpeech(updated: SpeechSettings) {
        speechController.updateSettings(updated)
    }

    DisposableEffect(speechController) {
        onDispose { speechController.shutdown() }
    }

    fun queryDisplayName(uri: Uri): String? {
        runCatching {
            context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val col = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    if (col >= 0 && !cursor.isNull(col)) {
                        return cursor.getString(col)?.trim()?.takeIf { it.isNotEmpty() }
                    }
                }
            }
        }
        return uri.lastPathSegment?.substringAfterLast('/')?.trim()?.takeIf { it.isNotEmpty() }
    }

    fun importAvatar(uri: Uri) {
        if (avatarImporting) return
        val activity = context as? ComponentActivity ?: return
        avatarImporting = true
        avatarImportStatus = "Copying and validating selected GLB…"
        thread(name = "MegaHubAvatarImport") {
            var temporaryFile: File? = null
            try {
                val directory = File(context.filesDir, "avatars")
                check(directory.isDirectory || directory.mkdirs()) { "Could not create the private avatar library directory." }
                val outputFile = File.createTempFile("imported-avatar-", ".glb.part", directory)
                temporaryFile = outputFile
                val sourceDisplayName = queryDisplayName(uri)
                    ?.let { DropboxCloudManager.sanitizeGlbFileName(it) }
                val input = context.contentResolver.openInputStream(uri)
                    ?: context.contentResolver.openAssetFileDescriptor(uri, "r")?.createInputStream()
                    ?: error("Android could not open the selected document.")
                input.use { source ->
                    outputFile.outputStream().use { target ->
                        val buffer = ByteArray(64 * 1024)
                        var total = 0L
                        while (true) {
                            val count = source.read(buffer)
                            if (count < 0) break
                            total += count
                            require(total <= GlbValidator.MAX_GLB_BYTES) {
                                "GLB exceeds the ${GlbValidator.MAX_GLB_BYTES / (1024L * 1024L)} MiB import limit."
                            }
                            target.write(buffer, 0, count)
                        }
                    }
                }
                GlbValidator.validate(outputFile)
                // A model whose textures would not fit in memory is replaced by a copy with smaller ones.
                val prepared = ImportedGlbPreparation.fitTextures(outputFile, AndroidGlbImageScaler) { progress ->
                    if (!activity.isFinishing && !activity.isDestroyed) {
                        activity.runOnUiThread { avatarImportStatus = progress }
                    }
                }
                temporaryFile = prepared.file
                val safeStem = (sourceDisplayName ?: "imported.glb")
                    .removeSuffix(".glb")
                    .replace(Regex("[^A-Za-z0-9._-]"), "_")
                    .take(48)
                    .ifEmpty { "imported" }
                val fileName = "$safeStem-${System.currentTimeMillis()}-${UUID.randomUUID().toString().take(8)}.glb"
                val shownName = sourceDisplayName ?: fileName
                val destination = File(directory, fileName)
                Files.move(prepared.file.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE)
                temporaryFile = null
                val importedUri = Uri.fromFile(destination)
                prefs.edit().putString("avatar_uri", importedUri.toString())
                    .putString("avatar_name", shownName).apply()
                if (!activity.isFinishing && !activity.isDestroyed) {
                    activity.runOnUiThread {
                        avatarUri = importedUri
                        avatarName = shownName
                        avatarImporting = false
                        avatarImportStatus = "Imported $shownName · ${destination.length() / 1024L} KiB" +
                            (prepared.note?.let { " · $it" } ?: "")
                    }
                }
            } catch (failure: Exception) {
                temporaryFile?.delete()
                if (!activity.isFinishing && !activity.isDestroyed) {
                    activity.runOnUiThread {
                        avatarImporting = false
                        avatarImportStatus = "Import failed: ${failure.message ?: failure.javaClass.simpleName}"
                        Toast.makeText(context, avatarImportStatus, Toast.LENGTH_LONG).show()
                    }
                }
            }
        }
    }

    fun importAvatarUrl(rawUrl: String) {
        if (avatarImporting) return
        val activity = context as? ComponentActivity ?: return
        avatarImporting = true
        avatarImportStatus = "Connecting to remote URL and downloading GLB…"
        thread(name = "MegaHubRemoteGlbImport") {
            var temporaryFile: File? = null
            try {
                val directory = File(context.filesDir, "avatars")
                check(directory.isDirectory || directory.mkdirs()) { "Could not create the private avatar library directory." }
                val outputFile = File.createTempFile("remote-avatar-", ".glb.part", directory)
                temporaryFile = outputFile
                var lastProgressStep = -1L
                val displayName = RemoteGlbUrl.downloadToFile(
                    rawUrl = rawUrl,
                    destinationTempFile = outputFile,
                    maxBytes = GlbValidator.MAX_GLB_BYTES
                ) { downloadedBytes, totalBytes ->
                    val step = downloadedBytes / (512L * 1024L)
                    if (step != lastProgressStep && !activity.isFinishing && !activity.isDestroyed) {
                        lastProgressStep = step
                        val mb = String.format(Locale.US, "%.1f", downloadedBytes / (1024.0 * 1024.0))
                        val progressLabel = if (totalBytes > 0L) {
                            val totalMb = String.format(Locale.US, "%.1f", totalBytes / (1024.0 * 1024.0))
                            "Downloading GLB… $mb / $totalMb MiB"
                        } else {
                            "Downloading GLB… $mb MiB"
                        }
                        activity.runOnUiThread { avatarImportStatus = progressLabel }
                    }
                }
                // Remote sources receive the same bounded structural validation as document-picker imports.
                GlbValidator.validate(outputFile)
                val prepared = ImportedGlbPreparation.fitTextures(outputFile, AndroidGlbImageScaler) { progress ->
                    if (!activity.isFinishing && !activity.isDestroyed) {
                        activity.runOnUiThread { avatarImportStatus = progress }
                    }
                }
                temporaryFile = prepared.file
                val safeStem = displayName.removeSuffix(".glb").replace(Regex("[^A-Za-z0-9._-]"), "_").take(48).ifEmpty { "remote" }
                val fileName = "$safeStem-${System.currentTimeMillis()}-${UUID.randomUUID().toString().take(8)}.glb"
                val destination = File(directory, fileName)
                Files.move(prepared.file.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE)
                temporaryFile = null
                val importedUri = Uri.fromFile(destination)
                prefs.edit().putString("avatar_uri", importedUri.toString())
                    .putString("avatar_name", displayName).apply()
                if (!activity.isFinishing && !activity.isDestroyed) {
                    activity.runOnUiThread {
                        avatarUri = importedUri
                        avatarName = displayName
                        avatarImporting = false
                        avatarImportStatus = "Downloaded & validated $displayName · ${destination.length() / 1024L} KiB" +
                            (prepared.note?.let { " · $it" } ?: "")
                    }
                }
            } catch (failure: Exception) {
                temporaryFile?.delete()
                if (!activity.isFinishing && !activity.isDestroyed) {
                    activity.runOnUiThread {
                        avatarImporting = false
                        avatarImportStatus = "URL import failed: ${failure.message ?: failure.javaClass.simpleName}"
                        Toast.makeText(context, avatarImportStatus, Toast.LENGTH_LONG).show()
                    }
                }
            }
        }
    }

    fun importDropboxFile(profile: DropboxAccountProfile, remotePath: String) {
        if (avatarImporting) return
        val activity = context as? ComponentActivity ?: return
        avatarImporting = true
        avatarImportStatus = "Downloading ${remotePath.substringAfterLast('/')} from ${profile.label}…"
        thread(name = "MegaHubDropboxGlbImport") {
            var temporaryFile: File? = null
            try {
                val directory = File(context.filesDir, "avatars")
                check(directory.isDirectory || directory.mkdirs()) { "Could not create the private avatar library directory." }
                val outputFile = File.createTempFile("dropbox-avatar-", ".glb.part", directory)
                temporaryFile = outputFile
                var lastProgressStep = -1L
                val displayName = DropboxCloudManager.downloadGlbToFile(
                    profile = profile,
                    remotePath = remotePath,
                    destinationTempFile = outputFile,
                    maxBytes = GlbValidator.MAX_GLB_BYTES
                ) { downloadedBytes, totalBytes ->
                    val step = downloadedBytes / (512L * 1024L)
                    if (step != lastProgressStep && !activity.isFinishing && !activity.isDestroyed) {
                        lastProgressStep = step
                        val mb = String.format(Locale.US, "%.1f", downloadedBytes / (1024.0 * 1024.0))
                        val progressLabel = if (totalBytes > 0L) {
                            val totalMb = String.format(Locale.US, "%.1f", totalBytes / (1024.0 * 1024.0))
                            "Downloading from ${profile.label}… $mb / $totalMb MiB"
                        } else {
                            "Downloading from ${profile.label}… $mb MiB"
                        }
                        activity.runOnUiThread { avatarImportStatus = progressLabel }
                    }
                }
                val prepared = ImportedGlbPreparation.fitTextures(outputFile, AndroidGlbImageScaler) { progress ->
                    if (!activity.isFinishing && !activity.isDestroyed) {
                        activity.runOnUiThread { avatarImportStatus = progress }
                    }
                }
                temporaryFile = prepared.file
                val safeStem = displayName.removeSuffix(".glb").replace(Regex("[^A-Za-z0-9._-]"), "_").take(48).ifEmpty { "dropbox" }
                val fileName = "$safeStem-${System.currentTimeMillis()}-${UUID.randomUUID().toString().take(8)}.glb"
                val destination = File(directory, fileName)
                Files.move(prepared.file.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE)
                temporaryFile = null
                val importedUri = Uri.fromFile(destination)
                prefs.edit().putString("avatar_uri", importedUri.toString())
                    .putString("avatar_name", displayName).apply()
                if (!activity.isFinishing && !activity.isDestroyed) {
                    activity.runOnUiThread {
                        avatarUri = importedUri
                        avatarName = displayName
                        avatarImporting = false
                        avatarImportStatus = "Imported $displayName from ${profile.label} · ${destination.length() / 1024L} KiB" +
                            (prepared.note?.let { " · $it" } ?: "")
                    }
                }
            } catch (failure: Exception) {
                temporaryFile?.delete()
                if (!activity.isFinishing && !activity.isDestroyed) {
                    activity.runOnUiThread {
                        avatarImporting = false
                        avatarImportStatus = "Dropbox import failed: ${failure.message ?: failure.javaClass.simpleName}"
                        Toast.makeText(context, avatarImportStatus, Toast.LENGTH_LONG).show()
                    }
                }
            }
        }
    }

    LaunchedEffect(incomingRequest?.seq) {
        val req = incomingRequest ?: return@LaunchedEffect
        page = HubPage.AVATAR
        when {
            !req.url.isNullOrBlank() -> importAvatarUrl(req.url)
            req.uri != null -> importAvatar(req.uri)
        }
    }

    val avatarPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) importAvatar(uri)
    }

    val avatarChooserLauncher = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        if (result.resultCode == Activity.RESULT_OK) {
            val data = result.data
            val uri = data?.data ?: data?.clipData?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.uri
            if (uri != null) importAvatar(uri)
        }
    }

    fun launchChooseDropboxOrFileApp() {
        runCatching {
            val getContent = Intent(Intent.ACTION_GET_CONTENT).apply {
                type = "*/*"
                addCategory(Intent.CATEGORY_OPENABLE)
                putExtra(Intent.EXTRA_LOCAL_ONLY, false)
            }
            avatarChooserLauncher.launch(
                Intent.createChooser(getContent, "Choose Which Dropbox or Cloud App (.GLB)")
            )
        }.onFailure {
            avatarPicker.launch(arrayOf("*/*"))
        }
    }

    fun checkOllama() {
        val baseUrl = try {
            OllamaEndpoint.normalize(endpoint)
        } catch (error: IllegalArgumentException) {
            connection = error.message ?: "Invalid Ollama endpoint."
            return
        }
        endpoint = baseUrl
        prefs.edit().putString("ollama_url", baseUrl).apply()
        busy = true
        connection = "Checking $baseUrl ..."
        thread(name = "MegaHubOllamaCheck") {
            val result = try {
                val conn = (URL("$baseUrl/api/tags").openConnection() as HttpURLConnection).apply {
                    connectTimeout = 4_000
                    readTimeout = 5_000
                    requestMethod = "GET"
                    instanceFollowRedirects = false
                    useCaches = false
                    setRequestProperty("Accept", "application/json")
                }
                try {
                    val code = conn.responseCode
                    val stream = if (code in 200..299) conn.inputStream else conn.errorStream
                    val body = stream?.use { readLimitedResponse(it, 1_048_576) }.orEmpty()
                    if (code !in 200..299) error("Ollama returned HTTP $code: ${body.take(1_024)}")
                    val names = JSONObject(body).optJSONArray("models")
                    "Connected. Ollama returned ${names?.length() ?: 0} model(s)."
                } finally {
                    conn.disconnect()
                }
            } catch (error: Exception) {
                "Connection failed: ${error.message ?: error.javaClass.simpleName}"
            }
            (context as? ComponentActivity)?.runOnUiThread {
                connection = result
                busy = false
            }
        }
    }

    fun sendPrompt(overrideQuestion: String? = null) {
        if (busy) return
        val question = (overrideQuestion ?: prompt).trim()
        if (question.isEmpty()) return
        if (question.length > 32_768) {
            connection = "Message is too long. Keep it under 32,768 characters."
            return
        }
        val baseUrl = try {
            OllamaEndpoint.normalize(endpoint)
        } catch (error: IllegalArgumentException) {
            connection = error.message ?: "Invalid Ollama endpoint."
            return
        }
        val modelName = try {
            OllamaEndpoint.validateModel(model)
        } catch (error: IllegalArgumentException) {
            connection = error.message ?: "Invalid model name."
            return
        }
        endpoint = baseUrl
        model = modelName
        prefs.edit().putString("ollama_url", baseUrl).putString("ollama_model", modelName).apply()
        val updatedHistory = history + ChatTurn(true, question)
        chat = chat + ChatLine(true, question)
        history = updatedHistory
        if (overrideQuestion == null) prompt = ""
        busy = true
        pendingReply = true
        thread(name = "MegaHubOllamaChat") {
            val outcome = try {
                val payload = JSONObject()
                    .put("model", modelName)
                    .put("stream", false)
                    .put("messages", ChatTranscript.messages(updatedHistory))
                val conn = (URL("$baseUrl/api/chat").openConnection() as HttpURLConnection).apply {
                    connectTimeout = 8_000
                    readTimeout = 120_000
                    requestMethod = "POST"
                    instanceFollowRedirects = false
                    useCaches = false
                    doOutput = true
                    setRequestProperty("Content-Type", "application/json; charset=utf-8")
                    setRequestProperty("Accept", "application/json")
                }
                try {
                    conn.outputStream.use { it.write(payload.toString().toByteArray(Charsets.UTF_8)) }
                    val code = conn.responseCode
                    val stream = if (code in 200..299) conn.inputStream else conn.errorStream
                    val body = stream?.use { readLimitedResponse(it, 4_194_304) }.orEmpty()
                    if (code !in 200..299) error("Ollama returned HTTP $code: ${body.take(2_048)}")
                    true to JSONObject(body).optJSONObject("message")?.optString("content").orEmpty()
                        .ifBlank { "Ollama returned an empty response." }
                } finally {
                    conn.disconnect()
                }
            } catch (error: Exception) {
                false to "Request failed: ${error.message ?: error.javaClass.simpleName}"
            }
            (context as? ComponentActivity)?.runOnUiThread {
                chat = chat + ChatLine(false, outcome.second)
                if (outcome.first) {
                    history = history + ChatTurn(false, outcome.second)
                    if (autoSpeakAiReplies) {
                        speechController.speak(outcome.second)
                    }
                }
                pendingReply = false
                busy = false
            }
        }
    }

    val aiMicPermLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { granted ->
        if (granted) {
            speechController.startListening { spoken ->
                prompt = spoken
                sendPrompt(spoken)
            }
        } else {
            Toast.makeText(context, "Microphone permission is required for voice chat", Toast.LENGTH_SHORT).show()
        }
    }

    val voiceMicPermLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { granted ->
        if (granted) {
            speechController.startListening { spoken ->
                voiceText = spoken
                speechController.speak(spoken)
            }
        } else {
            Toast.makeText(context, "Microphone permission is required for Mic Echo", Toast.LENGTH_SHORT).show()
        }
    }

    val onAvatarGeneratedShared: (Uri, String) -> Unit = { uri, name ->
        avatarUri = uri
        avatarName = name
        prefs.edit().putString("avatar_uri", uri.toString())
            .putString("avatar_name", name).apply()
    }

    val configuration = LocalConfiguration.current
    val isLandscape = configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
    val inLandscapeAvatarCockpit = (page == HubPage.AVATAR && isLandscape)

    fun openHubDestination(target: String) {
        when (target.uppercase(Locale.ROOT)) {
            "HOME" -> page = HubPage.HOME
            "AVATAR" -> page = HubPage.AVATAR
            "AI" -> page = HubPage.AI
            "VOICE" -> page = HubPage.VOICE
            "SETTINGS" -> page = HubPage.SETTINGS
        }
    }

    if (inLandscapeAvatarCockpit) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .displayCutoutPadding()
        ) {
            AvatarStudioScreen(
                avatarUri = avatarUri,
                avatarName = avatarName,
                onImport = { avatarPicker.launch(arrayOf("*/*")) },
                onImportChooseApp = ::launchChooseDropboxOrFileApp,
                onImportDropboxFile = ::importDropboxFile,
                onImportUrl = { url -> importAvatarUrl(url) },
                onRemove = {
                    avatarUri = null
                    avatarName = BundledSampleModel.pickBundledSampleLabel(context)
                    prefs.edit().remove("avatar_uri").remove("avatar_name").apply()
                },
                onGenerated = onAvatarGeneratedShared,
                isImporting = avatarImporting,
                importStatus = avatarImportStatus,
                onNavigateHub = ::openHubDestination,
                speechController = speechController
            )
        }
        return
    }

    Scaffold(
        topBar = {
            if (page != HubPage.AVATAR) {
                TopAppBar(title = { Text("3D Mega Hub", fontWeight = FontWeight.Bold) })
            }
        },
        bottomBar = {
            NavigationBar {
                HubPage.entries.forEach { item ->
                    NavigationBarItem(
                        selected = page == item,
                        onClick = { page = item },
                        alwaysShowLabel = true,
                        icon = { Text(when (item) { HubPage.HOME -> "⌂"; HubPage.AVATAR -> "◇"; HubPage.AI -> "✦"; HubPage.VOICE -> "♫"; HubPage.SETTINGS -> "⚙" }) },
                        label = {
                            Text(
                                text = item.label,
                                maxLines = 1,
                                softWrap = false,
                                overflow = TextOverflow.Ellipsis,
                                fontSize = 11.sp
                            )
                        }
                    )
                }
            }
        }
    ) { padding ->
        Column(
            Modifier
                .fillMaxSize()
                .padding(padding)
                .imePadding()
                .verticalScroll(rememberScrollState())
                .padding(if (page == HubPage.AVATAR) 6.dp else 16.dp),
            verticalArrangement = Arrangement.spacedBy(if (page == HubPage.AVATAR) 8.dp else 14.dp)
        ) {
            when (page) {
                HubPage.HOME -> {
                    Text("Your creative workspace", style = MaterialTheme.typography.headlineSmall)
                    Text("A single hub for 3D assets, local AI and voice. Each integration reports its real connection state.")
                    HubCard("3D / Avatar", avatarName, "Import a GLB or generate a 52-channel talking avatar on-device.") { page = HubPage.AVATAR }
                    HubCard("Local AI + Companion", connection, "Endpoint: $endpoint · Model: $model · Spoken 3D avatar loop") { page = HubPage.AI }
                    HubCard("Voice & Lip-Sync", voiceStatus, "Android TTS + 52 ARKit GPU viseme sync + live mic") { page = HubPage.VOICE }
                    HubCard("Device", "${Build.MANUFACTURER} ${Build.MODEL}", "Android ${Build.VERSION.RELEASE} · API ${Build.VERSION.SDK_INT}") { page = HubPage.SETTINGS }
                }
                HubPage.AVATAR -> {
                    AvatarStudioScreen(
                        avatarUri = avatarUri,
                        avatarName = avatarName,
                        onImport = {
                            // Use */* so Android DocumentProviders (Downloads, Dropbox, Drive) do not grey out .glb files;
                            // GlbValidator strictly verifies binary glTF 2.0 headers and chunks on import.
                            avatarPicker.launch(arrayOf("*/*"))
                        },
                        onImportChooseApp = ::launchChooseDropboxOrFileApp,
                        onImportDropboxFile = ::importDropboxFile,
                        onImportUrl = { url -> importAvatarUrl(url) },
                        onRemove = {
                            avatarUri = null
                            avatarName = BundledSampleModel.pickBundledSampleLabel(context)
                            prefs.edit().remove("avatar_uri").remove("avatar_name").apply()
                        },
                        onGenerated = onAvatarGeneratedShared,
                        isImporting = avatarImporting,
                        importStatus = avatarImportStatus,
                        onNavigateHub = ::openHubDestination,
                        speechController = speechController
                    )
                }
                HubPage.AI -> {
                    Text("Local AI & talking companion", style = MaterialTheme.typography.headlineSmall)
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        FilterChip(
                            selected = showAiAvatarStage,
                            onClick = {
                                showAiAvatarStage = !showAiAvatarStage
                                prefs.edit().putBoolean("show_ai_avatar_stage", showAiAvatarStage).apply()
                            },
                            label = { Text(if (showAiAvatarStage) "3D Stage: ON" else "3D Stage: OFF") }
                        )
                        FilterChip(
                            selected = autoSpeakAiReplies,
                            onClick = {
                                autoSpeakAiReplies = !autoSpeakAiReplies
                                prefs.edit().putBoolean("auto_speak_ai_replies", autoSpeakAiReplies).apply()
                            },
                            label = { Text(if (autoSpeakAiReplies) "Auto-Speak: ON" else "Auto-Speak: OFF") }
                        )
                        if (speechController.isSpeaking) {
                            OutlinedButton(onClick = { speechController.stopSpeaking() }) {
                                Text("Stop Voice")
                            }
                        }
                    }
                    if (showAiAvatarStage) {
                        TalkingAvatarStage(
                            avatarUri = avatarUri,
                            avatarName = avatarName,
                            speechController = speechController,
                            onAvatarGenerated = onAvatarGeneratedShared,
                            onOpenStudio = { page = HubPage.AVATAR },
                            viewportHeight = 250.dp,
                            showEmotionSelector = true
                        )
                    }
                    OutlinedTextField(endpoint, { endpoint = it }, label = { Text("Ollama URL") }, modifier = Modifier.fillMaxWidth(), singleLine = true)
                    OutlinedTextField(model, { model = it }, label = { Text("Model name") }, modifier = Modifier.fillMaxWidth(), singleLine = true)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                        Button(onClick = { checkOllama() }, enabled = !busy) { Text("Test connection") }
                        Text(connection, modifier = Modifier.weight(1f), style = MaterialTheme.typography.bodySmall)
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                        Text("Chat", style = MaterialTheme.typography.titleLarge, modifier = Modifier.weight(1f))
                        OutlinedButton(
                            onClick = {
                                speechController.speak("Hey! My fifty-two ARKit face channels are ready whenever your local Ollama model replies!")
                            },
                            enabled = !busy
                        ) { Text("Demo Greeting") }
                        OutlinedButton(
                            onClick = {
                                speechController.stopSpeaking()
                                chat = emptyList()
                                history = emptyList()
                                pendingReply = false
                                connection = "Conversation cleared."
                            },
                            enabled = chat.isNotEmpty() && !busy
                        ) { Text("New chat") }
                    }
                    chat.forEach { line ->
                        Card(Modifier.fillMaxWidth()) {
                            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.SpaceBetween,
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Text(
                                        if (line.fromUser) "YOU" else "ASSISTANT",
                                        style = MaterialTheme.typography.labelSmall,
                                        color = MaterialTheme.colorScheme.primary
                                    )
                                    if (!line.fromUser) {
                                        TextButton(onClick = { speechController.speak(line.text) }) {
                                            Text("Speak on Avatar")
                                        }
                                    }
                                }
                                Text(line.text)
                            }
                        }
                    }
                    if (pendingReply) {
                        Card(Modifier.fillMaxWidth()) {
                            Column(Modifier.padding(12.dp)) {
                                Text("ASSISTANT", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.primary)
                                Text("Thinking…")
                            }
                        }
                    }
                    Text(
                        ChatTranscript.describe(history),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    OutlinedTextField(prompt, { prompt = it }, label = { Text("Message or speak to your local model") }, modifier = Modifier.fillMaxWidth(), minLines = 2)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                        Button(
                            onClick = { sendPrompt() },
                            enabled = !busy && prompt.isNotBlank(),
                            modifier = Modifier.weight(1f)
                        ) {
                            Text(if (busy) "Working…" else "Send to Ollama")
                        }
                        OutlinedButton(
                            onClick = {
                                if (speechController.isListening) {
                                    speechController.stopListening()
                                } else if (speechController.hasRecordAudioPermission()) {
                                    speechController.startListening { spoken ->
                                        prompt = spoken
                                        sendPrompt(spoken)
                                    }
                                } else {
                                    aiMicPermLauncher.launch(Manifest.permission.RECORD_AUDIO)
                                }
                            },
                            enabled = !busy
                        ) {
                            Text(if (speechController.isListening) "Listening…" else "🎙 Talk")
                        }
                    }
                    Text(
                        "${speechController.micStatus} · Sends directly to your configured Ollama /api/chat endpoint and speaks replies through the 3D avatar.",
                        style = MaterialTheme.typography.bodySmall
                    )
                }
                HubPage.VOICE -> {
                    Text("Voice & 3D viseme lip-sync", style = MaterialTheme.typography.headlineSmall)
                    Text(voiceStatus, style = MaterialTheme.typography.bodyMedium)
                    TalkingAvatarStage(
                        avatarUri = avatarUri,
                        avatarName = avatarName,
                        speechController = speechController,
                        onAvatarGenerated = onAvatarGeneratedShared,
                        onOpenStudio = { page = HubPage.AVATAR },
                        viewportHeight = 290.dp,
                        showEmotionSelector = true
                    )
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        AssistChip(
                            onClick = {
                                voiceText = "Come a little closer, darling. The night belongs to us."
                                speechController.speak(voiceText, com.davemega.hub.avatarforge.animation.SpeechEmotion.SULTRY)
                            },
                            label = { Text("Sample: Calm Gothic") }
                        )
                        AssistChip(
                            onClick = {
                                voiceText = "Step into the crimson dark and watch my fangs gleam as the hunt begins!"
                                speechController.speak(voiceText, com.davemega.hub.avatarforge.animation.SpeechEmotion.FERAL)
                            },
                            label = { Text("Sample: Vampire Rage") }
                        )
                        AssistChip(
                            onClick = {
                                voiceText = "Hello there! Think how smooth fifty-two GPU face channels feel when we talk face to face."
                                speechController.speak(voiceText)
                            },
                            label = { Text("Sample: Greeting") }
                        )
                        AssistChip(
                            onClick = {
                                voiceText = "Wow, she chose the bright neon studio lighting right now!"
                                speechController.speak(voiceText)
                            },
                            label = { Text("Sample: Surprise") }
                        )
                        AssistChip(
                            onClick = {
                                voiceText = "Sorry to interrupt — how can your local AI companion help you today?"
                                speechController.speak(voiceText)
                            },
                            label = { Text("Sample: Question") }
                        )
                    }
                    OutlinedTextField(voiceText, { voiceText = it }, label = { Text("Text to speak") }, modifier = Modifier.fillMaxWidth(), minLines = 3)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                        Button(
                            onClick = {
                                if (speechController.isSpeaking) {
                                    speechController.stopSpeaking()
                                } else {
                                    speechController.speak(voiceText)
                                }
                            },
                            enabled = voiceText.isNotBlank() || speechController.isSpeaking,
                            modifier = Modifier.weight(1f)
                        ) {
                            Text(if (speechController.isSpeaking) "Stop Speaking" else "Speak on 3D Avatar")
                        }
                        OutlinedButton(
                            onClick = {
                                if (speechController.isListening) {
                                    speechController.stopListening()
                                } else if (speechController.hasRecordAudioPermission()) {
                                    speechController.startListening { spoken ->
                                        voiceText = spoken
                                        speechController.speak(spoken)
                                    }
                                } else {
                                    voiceMicPermLauncher.launch(Manifest.permission.RECORD_AUDIO)
                                }
                            }
                        ) {
                            Text(if (speechController.isListening) "Listening…" else "🎙 Mic Echo")
                        }
                    }
                    HubCard(
                        "Voice settings",
                        speech.describe(),
                        "${availableVoices.size} voice(s) reported by this device's speech engine."
                    )
                    Text("Voice persona presets", style = MaterialTheme.typography.bodySmall)
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        VoicePersona.entries.forEach { persona ->
                            AssistChip(
                                onClick = {
                                    updateSpeech(persona.toSpeechSettings(availableVoices, speech.voiceName))
                                },
                                label = { Text(persona.label) }
                            )
                        }
                    }
                    Text("Speech rate ${format(speech.rate)}x", style = MaterialTheme.typography.bodySmall)
                    Slider(
                        value = speech.rate.coerceIn(0.5f, 2.0f),
                        onValueChange = { updateSpeech(speech.copy(rate = it)) },
                        valueRange = 0.5f..2.0f,
                        steps = 5
                    )
                    Text("Pitch ${format(speech.pitch)}", style = MaterialTheme.typography.bodySmall)
                    Slider(
                        value = speech.pitch.coerceIn(0.5f, 2.0f),
                        onValueChange = { updateSpeech(speech.copy(pitch = it)) },
                        valueRange = 0.5f..2.0f
                    )
                    OutlinedButton(
                        onClick = {
                            updateSpeech(speech.copy(voiceName = SpeechVoices.cycle(availableVoices, speech.voiceName)))
                        },
                        modifier = Modifier.fillMaxWidth()
                    ) { Text("Voice: ${SpeechVoices.label(speech.voiceName, availableVoices)}") }
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                        OutlinedButton(
                            onClick = { updateSpeech(SpeechSettings()) },
                            modifier = Modifier.weight(1f)
                        ) { Text("Reset") }
                        OutlinedButton(
                            onClick = { speechController.stopSpeaking() },
                            modifier = Modifier.weight(1f)
                        ) { Text("Stop speech") }
                    }
                    Text(
                        "Connected live: Android TTS + UtteranceProgressListener.onRangeStart word resync -> 52-channel ARKit GPU FaceRig visemes, conversational brows, and blinks.",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
                HubPage.SETTINGS -> {
                    Text("System & settings", style = MaterialTheme.typography.headlineSmall)
                    HubCard("Runtime", "Android ${Build.VERSION.RELEASE}", "API ${Build.VERSION.SDK_INT} · ${Build.SUPPORTED_ABIS.joinToString()}")
                    HubCard(
                        "Graphics",
                        "AvatarForge native OpenGL ES · Filament OpenGL ES",
                        "Imported and generated GLBs render through the AvatarForge native OpenGL ES renderer. " +
                            "The bundled sample uses Filament on OpenGL ES, with Vulkan tried only if Filament's " +
                            "OpenGL ES start-up fails. Measured frame, memory and error numbers appear under the Avatar viewport."
                    )
                    val exitHistory = remember { readProcessExitHistory(context) }
                    HubCard("Previous app exits", exitHistory.headline, exitHistory.detail)
                    HubCard("AI endpoint", endpoint, "Saved locally on this device.")
                    Button(onClick = {
                        try {
                            val normalized = OllamaEndpoint.normalize(endpoint)
                            val validModel = OllamaEndpoint.validateModel(model)
                            endpoint = normalized
                            model = validModel
                            prefs.edit().putString("ollama_url", normalized).putString("ollama_model", validModel).apply()
                            Toast.makeText(context, "Settings saved", Toast.LENGTH_SHORT).show()
                        } catch (error: IllegalArgumentException) {
                            Toast.makeText(context, error.message ?: "Invalid settings", Toast.LENGTH_LONG).show()
                        }
                    }, modifier = Modifier.fillMaxWidth()) { Text("Save settings") }
                }
            }
        }
    }
}


private fun readLimitedResponse(input: java.io.InputStream, maxBytes: Int): String {
    val output = java.io.ByteArrayOutputStream()
    val buffer = ByteArray(8_192)
    var total = 0
    while (true) {
        val count = input.read(buffer)
        if (count < 0) break
        total += count
        require(total <= maxBytes) { "Ollama response exceeded the $maxBytes-byte safety limit." }
        output.write(buffer, 0, count)
    }
    return output.toString(Charsets.UTF_8.name())
}

@Composable
private fun HubCard(title: String, status: String, detail: String, onClick: (() -> Unit)? = null) {
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
            Text(status, style = MaterialTheme.typography.bodyLarge)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            if (onClick != null) TextButton(onClick = onClick) { Text("Open") }
        }
    }
}


package com.davemega.hub

import android.content.Context
import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.FilterChip
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import com.davemega.hub.avatarforge.AvatarForgeEngine
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import com.davemega.hub.avatarforge.CameraPreset
import com.davemega.hub.avatarforge.LightingPreset
import com.davemega.hub.avatarforge.animation.ExpressionPresets
import com.davemega.hub.avatarforge.animation.SpeechEmotion
import java.io.File
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch

/**
 * Resolves the active `.glb` file inside app-private `files/avatars/` if available, falling back to
 * the most recently generated `avatar-*.glb` on disk, and finally to the bundled sample
 * (`models/elenith.glb` when the build ships it, else `models/female.glb`) so the Talking Stage and
 * other chat surfaces open something real on a fresh install.
 */
internal fun resolveTalkingAvatarGlb(context: Context, avatarUri: Uri?): File? {
    val avatarsDir = File(context.filesDir, "avatars")
    if (avatarUri != null && avatarUri.scheme == "file") {
        val candidate = avatarUri.path?.let { File(it) }
        if (candidate != null && candidate.isFile && candidate.length() > 0L) {
            return candidate
        }
    }
    if (!avatarsDir.isDirectory) return BundledSampleModel.ensureSampleExtracted(context)
    return avatarsDir.listFiles { file ->
        file.isFile &&
            file.name.endsWith(".glb", ignoreCase = true) &&
            !file.name.startsWith("diagnostic-") &&
            file.length() > 0L
    }?.maxByOrNull { it.lastModified() }
        ?: BundledSampleModel.ensureSampleExtracted(context)
}

private val StageBgTop = Color(0xFF090D18)
private val StageBgBottom = Color(0xFF141B2D)
private val StageCyan = Color(0xFF38BDF8)
private val StageAmber = Color(0xFFFBBF24)
private val StageEmerald = Color(0xFF34D399)
private val StageCrimson = Color(0xFFEF4444)
private val StageBorder = Color(0xFF23324D)

/**
 * Live 3D OpenGL ES talking-avatar stage shared by the Voice and Local AI pages.
 *
 * Connects [AvatarForgeSurfaceView]'s 52-channel GPU `FaceRig` (`54` analytical vertex kernels) to
 * [AvatarSpeechController], framing the avatar's head for conversation, highlighting each spoken
 * word in real time via `UtteranceProgressListener.onRangeStart`, and offering a 1-tap
 * `"Spawn Talking Avatar"` action if no FaceRig-capable avatar exists yet.
 */
@Composable
fun TalkingAvatarStage(
    avatarUri: Uri?,
    avatarName: String,
    speechController: AvatarSpeechController,
    onAvatarGenerated: (Uri, String) -> Unit,
    onOpenStudio: () -> Unit,
    viewportHeight: Dp = 280.dp,
    showEmotionSelector: Boolean = true
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val engineHealth = remember { AvatarForgeEngine.health() }

    val resolvedFile = remember(avatarUri) { resolveTalkingAvatarGlb(context, avatarUri) }
    var stageView by remember { mutableStateOf<AvatarForgeSurfaceView?>(null) }
    var faceChannelCount by remember(resolvedFile?.absolutePath) { mutableIntStateOf(-1) }
    var rendererHeadline by remember(resolvedFile?.absolutePath) { mutableStateOf("Ready") }
    var cameraMode by remember { mutableIntStateOf(0) } // 0 = Face Close-Up, 1 = Fangs Macro, 2 = Bust, 3 = Full
    var lightingPreset by remember { mutableStateOf(LightingPreset.STUDIO) }
    var vampireRageActive by remember(resolvedFile?.absolutePath) { mutableStateOf(false) }
    var spawning by remember { mutableStateOf(false) }
    var spawnMessage by remember { mutableStateOf<String?>(null) }

    DisposableEffect(resolvedFile?.absolutePath) {
        onDispose {
            speechController.unbindSurfaceView(stageView)
            stageView = null
        }
    }

    fun spawnTalkingAvatar() {
        if (spawning || !engineHealth.usable) return
        spawning = true
        spawnMessage = "Synthesizing 52-channel talking avatar on-device…"
        scope.launch {
            try {
                val savedRaw = context.getSharedPreferences("avatar_creator", Context.MODE_PRIVATE)
                    .getString("last_studio_appearance", null)
                val selection = AppearanceSelection.fromJsonString(savedRaw) ?: AppearanceSelection()
                val spec = selection.toSpec()
                val result = AvatarForgeEngine.generate(context = context, spec = spec)
                val uri = Uri.fromFile(result.file)
                onAvatarGenerated(uri, "Talking Avatar (${selection.avatarId()})")
                spawnMessage = "Ready · ${result.blendshapeCount} ARKit channels · ${result.triangleCount} tris"
            } catch (_: CancellationException) {
                spawnMessage = "Avatar generation cancelled."
            } catch (failure: Exception) {
                spawnMessage = "Generation failed: ${failure.message ?: failure.javaClass.simpleName}"
            } finally {
                spawning = false
            }
        }
    }

    Card(
        modifier = Modifier
            .fillMaxWidth()
            .border(1.dp, StageBorder, RoundedCornerShape(16.dp)),
        shape = RoundedCornerShape(16.dp)
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .background(Brush.verticalGradient(listOf(StageBgTop, StageBgBottom)))
                .padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            // Top telemetry bar
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = "LIVE 3D TALKING STAGE",
                        color = StageCyan,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Bold,
                        fontFamily = FontFamily.Monospace
                    )
                    Text(
                        text = resolvedFile?.let { avatarName } ?: "No 52-channel avatar generated yet",
                        color = Color(0xFFE2E8F0),
                        style = MaterialTheme.typography.bodySmall
                    )
                }
                val rigBadgeText = when {
                    resolvedFile == null -> "NO AVATAR"
                    faceChannelCount > 0 -> "$faceChannelCount ARKIT CH"
                    faceChannelCount == 0 -> "STATIC MESH"
                    else -> "LOADING RIG"
                }
                val rigBadgeColor = when {
                    vampireRageActive && faceChannelCount > 0 -> StageCrimson
                    faceChannelCount > 0 -> StageEmerald
                    faceChannelCount == 0 -> StageAmber
                    else -> StageCyan
                }
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(rigBadgeColor.copy(alpha = 0.16f))
                        .border(1.dp, rigBadgeColor.copy(alpha = 0.55f), RoundedCornerShape(8.dp))
                        .padding(horizontal = 8.dp, vertical = 4.dp)
                ) {
                    Text(
                        text = if (vampireRageActive && speechController.isSpeaking) {
                            "RAGE · ${speechController.activeViseme.name}"
                        } else if (vampireRageActive) {
                            "VAMPIRE RAGE · $rigBadgeText"
                        } else if (speechController.isSpeaking) {
                            "VISEME ${speechController.activeViseme.name} · $rigBadgeText"
                        } else if (speechController.isListening) {
                            "MIC LIVE · $rigBadgeText"
                        } else {
                            rigBadgeText
                        },
                        color = rigBadgeColor,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.SemiBold,
                        fontFamily = FontFamily.Monospace
                    )
                }
            }

            // 3D OpenGL ES Viewport or 1-tap Spawn Stage
            if (resolvedFile != null) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(viewportHeight)
                        .clip(RoundedCornerShape(12.dp))
                        .border(1.dp, StageBorder, RoundedCornerShape(12.dp))
                ) {
                    key(resolvedFile.absolutePath) {
                        AndroidView(
                            modifier = Modifier.fillMaxSize(),
                            factory = { viewContext ->
                                AvatarForgeSurfaceView(
                                    context = viewContext,
                                    glbFile = resolvedFile,
                                    verifyVisiblePixels = false,
                                    preferVulkan = false,
                                    allowLiveRig = true,
                                    onCapabilities = { _, shapes, _ ->
                                        if (faceChannelCount < 0) faceChannelCount = shapes
                                    },
                                    onStatus = { status -> rendererHeadline = status }
                                ).also { view ->
                                    view.setFaceChannelsListener { channels ->
                                        faceChannelCount = channels.size
                                        if (channels.isNotEmpty() && cameraMode == 0) {
                                            view.focusCamera(true)
                                        } else {
                                            view.setCameraPreset(CameraPreset.PORTRAIT)
                                        }
                                    }
                                    view.setCameraPreset(CameraPreset.PORTRAIT)
                                    view.setLightingPreset(lightingPreset)
                                    stageView = view
                                    speechController.bindSurfaceView(view)
                                }
                            },
                            update = { view ->
                                stageView = view
                                speechController.bindSurfaceView(view)
                            }
                        )
                    }
                }

                // Framing, lighting, live Calm <-> Vampire Rage & blink controls
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    if (faceChannelCount > 0) {
                        FilterChip(
                            selected = vampireRageActive,
                            onClick = {
                                val next = !vampireRageActive
                                vampireRageActive = next
                                stageView?.setExpressionPreset(
                                    if (next) ExpressionPresets.VAMPIRE_RAGE else ExpressionPresets.NEUTRAL
                                )
                            },
                            label = {
                                Text(
                                    if (vampireRageActive) "Rage: ON" else "Calm -> Rage",
                                    color = if (vampireRageActive) StageCrimson else Color(0xFFE2E8F0),
                                    fontWeight = if (vampireRageActive) FontWeight.Bold else FontWeight.Medium
                                )
                            }
                        )
                    }
                    OutlinedButton(onClick = {
                        cameraMode = (cameraMode + 1) % 4
                        stageView?.let { v ->
                            when (cameraMode) {
                                0 -> if (faceChannelCount > 0) v.focusCamera(true) else v.setCameraPreset(CameraPreset.PORTRAIT)
                                1 -> v.setCameraPreset(CameraPreset.MOUTH_MACRO)
                                2 -> v.setCameraPreset(CameraPreset.BUST)
                                else -> v.setCameraPreset(CameraPreset.FULL_BODY)
                            }
                        }
                    }) {
                        Text(
                            when (cameraMode) {
                                0 -> "Cam: Face"
                                1 -> "Cam: Fangs"
                                2 -> "Cam: Bust"
                                else -> "Cam: Full"
                            }
                        )
                    }
                    OutlinedButton(onClick = {
                        val next = when (lightingPreset) {
                            LightingPreset.STUDIO -> LightingPreset.CYBER_NEON
                            LightingPreset.CYBER_NEON -> LightingPreset.GOTHIC_CRIMSON
                            LightingPreset.GOTHIC_CRIMSON -> LightingPreset.REMBRANDT
                            else -> LightingPreset.STUDIO
                        }
                        lightingPreset = next
                        stageView?.setLightingPreset(next)
                    }) {
                        Text("Light: ${lightingPreset.label}")
                    }
                    OutlinedButton(onClick = { stageView?.triggerBlink() }) {
                        Text("Blink")
                    }
                    OutlinedButton(onClick = onOpenStudio) {
                        Text("Edit in Studio")
                    }
                }

                if (faceChannelCount == 0) {
                    Text(
                        text = "Current imported GLB has 0 ARKit face channels (static mesh). Spawn an AvatarForge character below to unlock 52-channel GPU lip-sync.",
                        color = StageAmber,
                        style = MaterialTheme.typography.bodySmall
                    )
                    Button(
                        onClick = ::spawnTalkingAvatar,
                        enabled = !spawning && engineHealth.usable,
                        modifier = Modifier.fillMaxWidth()
                    ) {
                        Text(if (spawning) "Synthesizing Talking Avatar…" else "Spawn 52-Channel Talking Avatar")
                    }
                }
            } else {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(12.dp))
                        .background(Color(0xFF0F172A))
                        .padding(16.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Text(
                        text = "Generate an on-device AvatarForge character to drive all 52 ARKit GPU face channels (jaw, lips, tongue, cheeks, brows, and natural blinks) live from speech.",
                        color = Color(0xFFCBD5E1),
                        style = MaterialTheme.typography.bodyMedium
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                        Button(
                            onClick = ::spawnTalkingAvatar,
                            enabled = !spawning && engineHealth.usable,
                            modifier = Modifier.weight(1f)
                        ) {
                            Text(if (spawning) "Spawning…" else "Spawn Talking Avatar")
                        }
                        OutlinedButton(onClick = onOpenStudio) {
                            Text("Open Studio")
                        }
                    }
                }
            }

            spawnMessage?.let { msg ->
                Text(msg, color = StageCyan, style = MaterialTheme.typography.bodySmall)
            }

            // Live Speech Progress & Word-Synced Subtitle Ribbon
            if (speechController.isSpeaking && speechController.spokenText.isNotEmpty()) {
                LinearProgressIndicator(
                    progress = { speechController.lipSyncProgress.coerceIn(0f, 1f) },
                    modifier = Modifier.fillMaxWidth(),
                    color = StageCyan,
                    trackColor = StageBorder
                )
                val text = speechController.spokenText
                val start = speechController.activeWordStart.coerceIn(0, text.length)
                val end = speechController.activeWordEnd.coerceIn(start, text.length)
                val highlighted = buildAnnotatedString {
                    if (start > 0) {
                        withStyle(SpanStyle(color = Color(0xFF94A3B8))) {
                            append(text.substring(0, start))
                        }
                    }
                    if (end > start) {
                        withStyle(
                            SpanStyle(
                                color = StageAmber,
                                fontWeight = FontWeight.Bold,
                                background = StageAmber.copy(alpha = 0.18f)
                            )
                        ) {
                            append(text.substring(start, end))
                        }
                    }
                    if (end < text.length) {
                        withStyle(SpanStyle(color = Color(0xFFE2E8F0))) {
                            append(text.substring(end))
                        }
                    }
                }
                Text(
                    text = highlighted,
                    style = MaterialTheme.typography.bodyMedium,
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(8.dp))
                        .background(Color(0xFF0B1120))
                        .padding(10.dp)
                )
            } else if (speechController.isListening || speechController.liveTranscript.isNotBlank()) {
                if (speechController.isListening) {
                    LinearProgressIndicator(
                        progress = { speechController.micLevel01.coerceIn(0.06f, 1f) },
                        modifier = Modifier.fillMaxWidth(),
                        color = StageEmerald,
                        trackColor = StageBorder
                    )
                }
                if (speechController.liveTranscript.isNotBlank()) {
                    Text(
                        text = "🎙 \"${speechController.liveTranscript}\"",
                        color = Color(0xFFE2E8F0),
                        style = MaterialTheme.typography.bodyMedium,
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(8.dp))
                            .background(Color(0xFF0B1120))
                            .padding(10.dp)
                    )
                }
            }

            if (showEmotionSelector) {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    SpeechEmotion.entries.forEach { mood ->
                        FilterChip(
                            selected = speechController.emotion == mood,
                            onClick = { speechController.emotion = mood },
                            label = { Text(mood.label, fontSize = 12.sp) }
                        )
                    }
                }
            }

            Text(
                text = rendererHeadline,
                color = Color(0xFF64748B),
                fontSize = 11.sp
            )
        }
    }
}

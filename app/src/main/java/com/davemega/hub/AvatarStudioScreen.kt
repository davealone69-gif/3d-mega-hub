package com.davemega.hub

import android.Manifest
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.res.Configuration
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.FileProvider
import com.davemega.hub.avatarforge.AvatarForgeEngine
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import com.davemega.hub.avatarforge.AvatarRegionNames
import com.davemega.hub.avatarforge.AvatarSpec
import com.davemega.hub.avatarforge.Build
import com.davemega.hub.avatarforge.CameraPreset
import com.davemega.hub.avatarforge.DiagnosticDownloads
import com.davemega.hub.avatarforge.EvidenceIdentity
import com.davemega.hub.avatarforge.FaceParam
import com.davemega.hub.avatarforge.HairStyle
import com.davemega.hub.avatarforge.HeadLikenessFitResult
import com.davemega.hub.avatarforge.HeadLikenessProcessor
import com.davemega.hub.avatarforge.LightingPreset
import com.davemega.hub.avatarforge.Outfit
import com.davemega.hub.avatarforge.Sex
import com.davemega.hub.avatarforge.ViewportDragMode
import com.davemega.hub.avatarforge.animation.AnimationCategory
import com.davemega.hub.avatarforge.animation.AnimationLibrary
import com.davemega.hub.avatarforge.animation.AnimationPlaybackState
import com.davemega.hub.avatarforge.animation.ExpressionPreset
import com.davemega.hub.avatarforge.animation.ExpressionPresets
import com.davemega.hub.avatarforge.animation.JointMask
import com.davemega.hub.avatarforge.animation.SpeechEmotion
import com.davemega.hub.avatarforge.pose.AvatarPose
import com.davemega.hub.avatarforge.pose.AvatarPoseLibrary
import com.davemega.hub.export.AvatarGifExporter
import com.davemega.hub.export.AvatarGlesMp4Exporter
import com.davemega.hub.export.AvatarMp4Exporter
import com.davemega.hub.export.ExportArtifact
import com.davemega.hub.export.PhotoBoothAspectPreset
import com.davemega.hub.export.PhotoBoothBackdrop
import com.davemega.hub.export.PhotoBoothComposer
import com.davemega.hub.export.TurntableSweepPreset
import com.davemega.hub.export.VampireAwakeningTimeline
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * Responsive Obsidian + Neon-Violet ("AVATAR DESIGN — CREATE YOUR IDENTITY") Studio Screen.
 *
 * Dual-orientation responsive architecture:
 *  - Upright Portrait (`!isLandscape`): Clean, streamlined interface with minimal viewport buttons,
 *    generous 3D viewport height, horizontal category pills, single active drawer, and sticky CTA.
 *  - Landscape (`isLandscape`): Full-bleed 4-zone desktop-class cockpit with left category rail,
 *    PRESETS portrait column, interactive 3D viewport + ROTATE/ZOOM/PAN/RANDOM gizmos, bottom
 *    HSV rainbow ring color wheel + DETAILS & ADD-ONS deck, right APPEARANCE inspector, and
 *    AVATAR ID / LOAD OUTFIT / SAVE AVATAR studio footer.
 */
@Composable
fun AvatarStudioScreen(
    avatarUri: Uri?,
    avatarName: String,
    onImport: () -> Unit,
    onImportChooseApp: () -> Unit = onImport,
    onImportDropboxFile: (DropboxAccountProfile, String) -> Unit = { _, _ -> },
    onImportUrl: (String) -> Unit = {},
    onRemove: () -> Unit,
    onGenerated: (Uri, String) -> Unit,
    isImporting: Boolean = false,
    importStatus: String = "",
    onNavigateHub: (String) -> Unit = {},
    speechController: AvatarSpeechController? = null
) {
    val context = LocalContext.current
    val configuration = LocalConfiguration.current
    val isLandscape = configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
    val scope = rememberCoroutineScope()
    val engineHealth = remember { AvatarForgeEngine.health() }
    val isDebuggable = remember { (context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0 }
    val creatorPrefs = remember { context.getSharedPreferences("avatar_creator", Context.MODE_PRIVATE) }

    var pixelDiagnosticPath by remember { mutableStateOf<String?>(null) }
    var diagnosticScreenshot by remember { mutableStateOf<File?>(null) }
    var exportReportsToDownloads by remember {
        mutableStateOf(DiagnosticDownloads.isUserDownloadsExportEnabled(context))
    }
    var reportsCleanupStatus by remember { mutableStateOf("") }
    LaunchedEffect(Unit) {
        if (!DiagnosticDownloads.instrumentationExportEnabled) {
            val cleaned = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                DiagnosticDownloads.autoCleanOnStartup(context)
            }
            if (cleaned > 0) {
                diagnosticScreenshot = null
                reportsCleanupStatus = "Auto-deleted $cleaned old diagnostic report file(s)."
            }
        }
    }
    var remoteGlbUrl by remember { mutableStateOf("") }
    var generationPrompt by remember {
        mutableStateOf("Adult woman, athletic build, 175 cm tall, swept purple undercut hair, black jacket and jeans")
    }
    var generationStatus by remember { mutableStateOf("Select presets or customize appearance, then tap RENDER 3D AVATAR.") }
    var rendererStatus by remember { mutableStateOf("Studio viewport ready.") }
    var telemetryLines by remember { mutableStateOf<List<String>>(emptyList()) }

    val importedFile = avatarUri?.takeIf { it.scheme == "file" }?.path?.let(::File)?.takeIf { it.isFile }
    val fileSummary = remember(avatarUri) { importedFile?.let { GlbPreviewRouting.summarize(it) } }
    var useFilamentAnimationPreview by remember(avatarUri, pixelDiagnosticPath) {
        val isActiveDiagnostic = pixelDiagnosticPath != null && avatarUri?.path == pixelDiagnosticPath
        mutableStateOf(!isActiveDiagnostic && GlbPreviewRouting.opensInAnimationPreview(fileSummary))
    }

    // Studio appearance, undo/redo history, presets & HSV recent swatches
    var appearance by remember {
        val saved = creatorPrefs.getString("last_studio_appearance", null)?.let(AppearanceSelection::fromJsonString)
        mutableStateOf(saved ?: StudioPresets.builtIn.first().selection)
    }
    var lastRenderedSelection by remember { mutableStateOf<AppearanceSelection?>(null) }
    val undoStack = remember { mutableStateListOf<AppearanceSelection>() }
    val redoStack = remember { mutableStateListOf<AppearanceSelection>() }
    var activePresetId by remember { mutableStateOf<String?>("matrix_07") }
    var customPresets by remember {
        mutableStateOf(StudioPresets.decodeCustomPresets(creatorPrefs.getString("custom_studio_presets", null)))
    }
    val allPresets = remember(customPresets) { StudioPresets.builtIn + customPresets }
    val recentHexes = remember {
        mutableStateListOf("9D4EDD", "C084FC", "00E5FF", "EC4899", "241B38")
    }

    fun updateAppearance(next: AppearanceSelection, presetId: String? = null) {
        if (next == appearance) return
        undoStack.add(appearance)
        if (undoStack.size > 32) undoStack.removeAt(0)
        redoStack.clear()
        appearance = next
        activePresetId = presetId
        creatorPrefs.edit().putString("last_studio_appearance", next.toJsonString()).apply()
    }

    fun pushRecentHex(hex: String) {
        val clean = StudioHexColour.cleanHex(hex)
        recentHexes.removeAll { it.equals(clean, ignoreCase = true) }
        recentHexes.add(0, clean)
        while (recentHexes.size > 5) recentHexes.removeAt(recentHexes.lastIndex)
    }

    // Top studio mode & active panels
    var topTab by remember { mutableStateOf(StudioTopTab.BUILDER) }
    var category by remember { mutableStateOf(CreatorCategory.HAIR) }
    var hairSubTab by remember { mutableStateOf(HairDeckSubTab.HAIR_STYLE) }

    // Studio viewport & inspection state
    var avatarView by remember { mutableStateOf<AvatarForgeSurfaceView?>(null) }
    var viewportDragMode by remember { mutableStateOf(ViewportDragMode.ROTATE) }
    var selectedCameraPreset by remember(avatarUri) { mutableStateOf(CameraPreset.FULL_BODY) }
    var faceCameraFocused by remember(avatarUri) { mutableStateOf(false) }
    var selectedLightingPreset by remember(avatarUri) { mutableStateOf(LightingPreset.CYBER_NEON) }
    var liveMicroLife by remember(avatarUri) { mutableStateOf(true) }
    var autoTurntable by remember(avatarUri) { mutableStateOf(false) }
    var showSkeleton by remember(avatarUri) { mutableStateOf(false) }
    var flatShading by remember(avatarUri) { mutableStateOf(false) }
    var snapshotStatus by remember(avatarUri) { mutableStateOf("") }
    var liveJointCount by remember(avatarUri) { mutableStateOf(0) }
    var liveBlendshapeCount by remember(avatarUri) { mutableStateOf(0) }
    var liveRigActive by remember(avatarUri) { mutableStateOf(false) }
    var pickedRegionId by remember(avatarUri) { mutableStateOf(-1) }
    var pickedRegionDistance by remember(avatarUri) { mutableStateOf(0f) }

    LaunchedEffect(viewportDragMode, avatarView) {
        avatarView?.viewportDragMode = viewportDragMode
    }

    // GLES skeletal animation library & FaceRig expression state
    var avatarClips by remember(avatarUri) { mutableStateOf<List<AvatarForgeSurfaceView.AnimationClip>>(emptyList()) }
    var avatarLibrary by remember(avatarUri) { mutableStateOf(AnimationLibrary.EMPTY) }
    var avatarPlaybackState by remember(avatarUri) { mutableStateOf(AnimationPlaybackState()) }
    var faceChannels by remember(avatarUri) { mutableStateOf<List<String>>(emptyList()) }
    var selectedExpressionPreset by remember(avatarUri) { mutableStateOf(ExpressionPresets.NEUTRAL) }
    var awakeningPreviewJob by remember(avatarUri) { mutableStateOf<Job?>(null) }
    var isAwakeningPreviewRunning by remember(avatarUri) { mutableStateOf(false) }
    var autoBlinkEnabled by remember(avatarUri) { mutableStateOf(true) }
    DisposableEffect(avatarUri) {
        onDispose {
            awakeningPreviewJob?.cancel()
            awakeningPreviewJob = null
            isAwakeningPreviewRunning = false
        }
    }
    var studioVoiceLine by remember {
        mutableStateOf("Hello there! Think how smooth fifty-two GPU face channels look up close.")
    }
    val studioMicPermLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { granted ->
        if (granted && speechController != null) {
            avatarView?.focusCamera(true)
            speechController.startListening { spoken ->
                studioVoiceLine = spoken
                speechController.speak(spoken)
            }
        }
    }
    var avatarClip by remember(avatarUri) { mutableStateOf(AvatarForgeSurfaceView.NO_ANIMATION) }
    var overlayClip by remember(avatarUri) { mutableStateOf(AvatarForgeSurfaceView.NO_ANIMATION) }
    var selectedAnimCategory by remember(avatarUri) { mutableStateOf<AnimationCategory?>(null) }
    var animSearchQuery by remember(avatarUri) { mutableStateOf("") }
    var avatarPaused by remember(avatarUri) { mutableStateOf(false) }
    var avatarLoop by remember(avatarUri) { mutableStateOf(true) }
    var avatarSpeed by remember(avatarUri) { mutableStateOf(1.0f) }
    var motionImportStatus by remember { mutableStateOf("") }
    var remoteMotionUrl by remember { mutableStateOf("") }
    var isImportingMotion by remember { mutableStateOf(false) }
    var pendingSelectClipIndex by remember { mutableStateOf(-1) }

    // Filament gltfio preview & MP4 hardware video export state
    var filamentPreviewView by remember { mutableStateOf<FilamentPreviewView?>(null) }
    var animationCount by remember { mutableStateOf(0) }
    var selectedAnimation by remember { mutableStateOf(0) }
    var animationPlaying by remember { mutableStateOf(false) }
    var animationLoop by remember { mutableStateOf(true) }
    var animationSpeed by remember { mutableStateOf(1.0f) }
    var animationDuration by remember { mutableStateOf(0.0f) }
    var animationPosition by remember { mutableStateOf(0.0f) }
    var animationNames by remember { mutableStateOf<List<String>>(emptyList()) }
    var mp4Exporting by remember { mutableStateOf(false) }
    var mp4Progress by remember { mutableStateOf(0f) }
    var mp4Turntable by remember { mutableStateOf(true) }
    var mp4Status by remember(avatarUri) { mutableStateOf("") }
    var lastExportedMp4 by remember(avatarUri) { mutableStateOf<File?>(null) }

    // Pose Mode (FK + 2-bone IK + saved JSON library) & Photo/Video Booth state
    val poseStorageDir = remember(context) { File(context.filesDir, "avatar_poses") }
    var rigJointNames by remember(avatarUri) { mutableStateOf<List<String>>(emptyList()) }
    var currentPose by remember { mutableStateOf(AvatarPose.neutral()) }
    var savedPoses by remember { mutableStateOf<List<AvatarPose>>(emptyList()) }
    var boothAspect by remember { mutableStateOf(PhotoBoothAspectPreset.PORTRAIT_4_5) }
    var boothBackdrop by remember { mutableStateOf(PhotoBoothBackdrop.TRANSPARENT_CUTOUT) }
    var boothSweep by remember { mutableStateOf(TurntableSweepPreset.ORBIT_360) }
    var boothExporting by remember { mutableStateOf(false) }
    var boothProgress by remember { mutableStateOf(0f) }
    var boothStatus by remember(avatarUri) { mutableStateOf("") }
    var lastBoothArtifact by remember { mutableStateOf<ExportArtifact?>(null) }

    LaunchedEffect(poseStorageDir) {
        savedPoses = withContext(Dispatchers.IO) { AvatarPoseLibrary.loadSavedPoses(poseStorageDir) }
    }

    var generationJob by remember { mutableStateOf<Job?>(null) }
    var isAutoRigging by remember { mutableStateOf(false) }
    var autoRigStatus by remember { mutableStateOf("") }
    var autoPlayAfterRig by remember { mutableStateOf(false) }
    val generating = generationJob?.isActive == true
    val controlsEnabled = !generating && !isImporting && !mp4Exporting && !boothExporting && !isImportingMotion
    val isDiagnosticActive = pixelDiagnosticPath != null && avatarUri?.path == pixelDiagnosticPath
    val isStaticImportedMesh = importedFile != null &&
        (fileSummary?.skinCount ?: 0) == 0 &&
        liveJointCount == 0 &&
        !isDiagnosticActive
    val palette = remember(appearance.accentHex) { CyberPalette.fromHex(appearance.accentHex) }

    fun playAvatarClip(index: Int, crossFade: Boolean = true) {
        avatarClip = index
        avatarPaused = false
        val view = avatarView ?: return
        if (crossFade) {
            view.crossFadeTo(index, fadeSeconds = 0.25f, loop = avatarLoop, speed = avatarSpeed)
        } else {
            view.playAnimation(index)
        }
    }

    suspend fun retargetMotionFileOntoCurrentModel(tempGlb: File) {
        val view = avatarView
        val targetFile = importedFile
        if (view != null && !useFilamentAnimationPreview) {
            val previousCount = avatarClips.size
            view.importMotionsFromGlb(tempGlb) { report ->
                tempGlb.delete()
                isImportingMotion = false
                if (report.succeeded) {
                    motionImportStatus = "Added ${report.animationsAdded}/${report.animationsInFile} retargeted clip(s) " +
                        "(${report.mappedJoints}/${report.sourceJoints} joints) · ready to play & export."
                    playAvatarClip(previousCount)
                } else {
                    motionImportStatus = "Motion import (${report.rc}): ${report.message}"
                }
            }
            return
        }
        if (targetFile != null && engineHealth.usable) {
            try {
                motionImportStatus = "Baking retargeted motions onto ${targetFile.name}…"
                pixelDiagnosticPath = null
                val baked = AvatarForgeEngine.importMotionsOntoGlb(
                    context = context,
                    targetGlb = targetFile,
                    motionGlb = tempGlb,
                )
                val firstNewClip = (baked.totalAnimations - baked.animationsAdded).coerceAtLeast(0)
                val summary = baked.summaryLine()
                motionImportStatus = summary
                generationStatus = summary
                pendingSelectClipIndex = firstNewClip
                autoPlayAfterRig = true
                onGenerated(Uri.fromFile(baked.file), baked.file.name)
            } catch (cancelled: CancellationException) {
                motionImportStatus = "Motion retargeting cancelled."
            } catch (err: Throwable) {
                motionImportStatus = "Motion import failed: ${err.message ?: err.javaClass.simpleName}"
            } finally {
                tempGlb.delete()
                isImportingMotion = false
            }
            return
        }
        tempGlb.delete()
        isImportingMotion = false
        motionImportStatus = "Create an avatar or import a humanoid .glb before retargeting motions."
    }

    fun retargetMotionFromUrl(rawUrl: String) {
        if (rawUrl.isBlank() || !controlsEnabled) return
        if (avatarView == null && importedFile == null) {
            motionImportStatus = "Create an avatar or import a humanoid .glb before retargeting motions."
            return
        }
        isImportingMotion = true
        motionImportStatus = "Downloading motion GLB…"
        scope.launch {
            val downloaded = withContext(Dispatchers.IO) {
                val dst = File(context.cacheDir, "remote_motion_${System.currentTimeMillis()}.glb")
                runCatching {
                    RemoteGlbUrl.downloadToFile(
                        rawUrl = rawUrl,
                        destinationTempFile = dst,
                        onProgress = { got, total ->
                            val mb = got / (1024L * 1024L)
                            val totalMb = if (total > 0L) " / ${total / (1024L * 1024L)} MB" else " MB"
                            motionImportStatus = "Downloading motion GLB ($mb$totalMb)…"
                        }
                    )
                    dst
                }.onFailure { dst.delete() }
            }
            downloaded.fold(
                onSuccess = { tempGlb ->
                    motionImportStatus = "Retargeting humanoid motion GLB…"
                    retargetMotionFileOntoCurrentModel(tempGlb)
                },
                onFailure = { err ->
                    isImportingMotion = false
                    motionImportStatus = "Motion download failed: ${err.message ?: err.javaClass.simpleName}"
                }
            )
        }
    }

    val motionPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        if (avatarView == null && importedFile == null) {
            motionImportStatus = "Create an avatar or import a humanoid .glb before retargeting motions."
            return@rememberLauncherForActivityResult
        }
        isImportingMotion = true
        motionImportStatus = "Retargeting humanoid motion GLB…"
        scope.launch {
            val copied = withContext(Dispatchers.IO) {
                runCatching {
                    val dst = File(context.cacheDir, "imported_motion_${System.currentTimeMillis()}.glb")
                    context.contentResolver.openInputStream(uri)?.use { input ->
                        dst.outputStream().use { output -> input.copyTo(output) }
                    } ?: error("Could not read selected motion file.")
                    dst
                }
            }
            copied.fold(
                onSuccess = { tempGlb -> retargetMotionFileOntoCurrentModel(tempGlb) },
                onFailure = { err ->
                    isImportingMotion = false
                    motionImportStatus = "Motion import failed: ${err.message ?: err.javaClass.simpleName}"
                }
            )
        }
    }

    var dropboxState by remember {
        mutableStateOf(DropboxCloudManager.decodeState(creatorPrefs.getString("dropbox_profiles_v1", null)))
    }
    fun updateDropboxState(next: DropboxProfileState) {
        dropboxState = next
        creatorPrefs.edit().putString("dropbox_profiles_v1", DropboxCloudManager.encodeState(next)).apply()
    }
    var pendingCloudSaveSourceFile by remember { mutableStateOf<File?>(null) }
    var dropboxExportTargetFile by remember { mutableStateOf<File?>(null) }
    var tallPortraitViewport by remember { mutableStateOf(false) }

    // On-device Head Likeness Pass state (photo / 3-view turnaround fitting)
    var headLikenessFit by remember { mutableStateOf<HeadLikenessFitResult?>(null) }
    var headLikenessBaseSelection by remember { mutableStateOf<AppearanceSelection?>(null) }
    var headLikenessStrength by remember { mutableStateOf(0.85f) }
    var headLikenessApplyColours by remember { mutableStateOf(true) }
    var headLikenessApplyMakeup by remember { mutableStateOf(false) }
    var headLikenessBusy by remember { mutableStateOf(false) }
    var headLikenessStatus by remember { mutableStateOf("") }

    fun reapplyHeadLikeness(
        fit: HeadLikenessFitResult,
        base: AppearanceSelection,
        strength: Float,
        applyColours: Boolean,
        applyMakeup: Boolean,
    ) {
        val updated = fit.applyTo(
            selection = base,
            strength = strength,
            applyColours = applyColours,
            applyMakeupHint = applyMakeup,
        )
        updateAppearance(updated)
    }

    fun runBundledHeadLikeness(referenceName: String = "mylove") {
        if (headLikenessBusy) return
        val baseSnapshot = headLikenessBaseSelection ?: appearance
        headLikenessBusy = true
        headLikenessStatus = "Analysing '${HeadLikenessProcessor.sanitizeName(referenceName)}' reference views…"
        scope.launch {
            val outcome = withContext(Dispatchers.IO) {
                runCatching { HeadLikenessProcessor(context).analyzeBundled(referenceName) }
            }
            headLikenessBusy = false
            outcome.fold(
                onSuccess = { fit ->
                    headLikenessBaseSelection = baseSnapshot
                    headLikenessFit = fit
                    reapplyHeadLikeness(
                        fit = fit,
                        base = baseSnapshot,
                        strength = headLikenessStrength,
                        applyColours = headLikenessApplyColours,
                        applyMakeup = headLikenessApplyMakeup,
                    )
                    val summary = fit.summaryLine()
                    headLikenessStatus = summary
                    generationStatus = "$summary — tap Generate to sculpt 3D head."
                },
                onFailure = { err ->
                    val msg = "Head likeness failed: ${err.message ?: err.javaClass.simpleName}"
                    headLikenessStatus = msg
                    generationStatus = msg
                }
            )
        }
    }

    val headReferencePicker = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenMultipleDocuments()
    ) { uris ->
        if (uris.isEmpty() || headLikenessBusy) return@rememberLauncherForActivityResult
        val baseSnapshot = headLikenessBaseSelection ?: appearance
        headLikenessBusy = true
        headLikenessStatus = "Analysing ${uris.size} reference photo(s)…"
        scope.launch {
            val outcome = withContext(Dispatchers.IO) {
                runCatching { HeadLikenessProcessor(context).analyzeUris(uris, "photo_fit") }
            }
            headLikenessBusy = false
            outcome.fold(
                onSuccess = { fit ->
                    headLikenessBaseSelection = baseSnapshot
                    headLikenessFit = fit
                    reapplyHeadLikeness(
                        fit = fit,
                        base = baseSnapshot,
                        strength = headLikenessStrength,
                        applyColours = headLikenessApplyColours,
                        applyMakeup = headLikenessApplyMakeup,
                    )
                    val summary = fit.summaryLine()
                    headLikenessStatus = summary
                    generationStatus = "$summary — tap Generate to sculpt 3D head."
                },
                onFailure = { err ->
                    val msg = "Photo likeness failed: ${err.message ?: err.javaClass.simpleName}"
                    headLikenessStatus = msg
                    generationStatus = msg
                }
            )
        }
    }

    val saveGlbDocumentLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/octet-stream")
    ) { destUri ->
        val src = pendingCloudSaveSourceFile
        pendingCloudSaveSourceFile = null
        if (destUri == null || src == null || !src.isFile) return@rememberLauncherForActivityResult
        scope.launch {
            val saved = withContext(Dispatchers.IO) {
                runCatching {
                    val out = context.contentResolver.openOutputStream(destUri)
                        ?: error("Cloud / folder provider did not open an output stream.")
                    out.use { target ->
                        src.inputStream().use { input -> input.copyTo(target, 64 * 1024) }
                    }
                }
            }
            generationStatus = saved.fold(
                onSuccess = { "Saved ${src.name} (${src.length() / 1024L} KiB) to selected cloud / Dropbox folder." },
                onFailure = { err -> "Cloud save failed: ${err.message ?: err.javaClass.simpleName}" }
            )
        }
    }

    fun launchCloudFolderSavePicker(file: File, suggestedName: String) {
        pendingCloudSaveSourceFile = file
        saveGlbDocumentLauncher.launch(DropboxCloudManager.sanitizeGlbFileName(suggestedName))
    }

    fun suggestedGlbExportName(source: File): String {
        val cleanAvatarName = avatarName.trim()
        return if (cleanAvatarName.endsWith(".glb", ignoreCase = true)) {
            DropboxCloudManager.sanitizeGlbFileName(cleanAvatarName)
        } else {
            DropboxCloudManager.sanitizeGlbFileName(source.name)
        }
    }

    fun shareAppFile(file: File, mimeType: String, chooserTitle: String) {
        runCatching {
            val uri = FileProvider.getUriForFile(context, "${context.packageName}.fileprovider", file)
            // Android Dropbox ("Add to Dropbox") filters ACTION_SEND on application/octet-stream rather than
            // model/gltf-binary; using application/octet-stream ensures all installed Dropbox instances appear.
            val effectiveMime = if (file.name.endsWith(".glb", ignoreCase = true) || mimeType == "model/gltf-binary") {
                "application/octet-stream"
            } else {
                mimeType
            }
            val displayName = if (file.name.endsWith(".glb", ignoreCase = true)) suggestedGlbExportName(file) else file.name
            val shareIntent = Intent(Intent.ACTION_SEND).apply {
                type = effectiveMime
                putExtra(Intent.EXTRA_STREAM, uri)
                putExtra(Intent.EXTRA_TITLE, displayName)
                putExtra(Intent.EXTRA_SUBJECT, displayName)
                clipData = ClipData.newUri(context.contentResolver, displayName, uri)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            context.startActivity(Intent.createChooser(shareIntent, chooserTitle))
        }.onFailure { failure ->
            generationStatus = "Could not share ${file.name}: ${failure.message ?: failure.javaClass.simpleName}"
        }
    }

    fun triggerAutoRigImported() {
        val source = importedFile ?: return
        if (!engineHealth.usable || !controlsEnabled) return
        generationJob = scope.launch {
            isAutoRigging = true
            val startStatus = "Auto-rigging ${source.name} (71 joints + geodesic weights + 17 clips)…"
            autoRigStatus = startStatus
            generationStatus = startStatus
            try {
                pixelDiagnosticPath = null
                val result = AvatarForgeEngine.autoRig(
                    context = context,
                    sourceGlb = source,
                )
                val summary = result.summaryLine()
                autoRigStatus = summary
                generationStatus = summary
                autoPlayAfterRig = true
                onGenerated(Uri.fromFile(result.file), result.file.name)
            } catch (cancelled: CancellationException) {
                autoRigStatus = "Auto-rigging cancelled."
                generationStatus = "Auto-rigging cancelled."
            } catch (failure: Exception) {
                val msg = "Auto-rig failed: ${failure.message ?: failure.javaClass.simpleName}"
                autoRigStatus = msg
                generationStatus = msg
            } finally {
                isAutoRigging = false
                generationJob = null
            }
        }
    }

    LaunchedEffect(avatarClips, animationCount, useFilamentAnimationPreview, autoPlayAfterRig) {
        if (!autoPlayAfterRig) return@LaunchedEffect
        if (!useFilamentAnimationPreview && avatarClips.isNotEmpty()) {
            autoPlayAfterRig = false
            val targetIdx = if (pendingSelectClipIndex >= 0) {
                pendingSelectClipIndex.coerceIn(0, avatarClips.lastIndex)
            } else {
                avatarClips.first().index
            }
            pendingSelectClipIndex = -1
            playAvatarClip(targetIdx)
        } else if (useFilamentAnimationPreview && animationCount > 0) {
            autoPlayAfterRig = false
            val targetIdx = if (pendingSelectClipIndex >= 0) {
                pendingSelectClipIndex.coerceIn(0, animationCount - 1)
            } else {
                0
            }
            pendingSelectClipIndex = -1
            filamentPreviewView?.selectAnimation(targetIdx)
            filamentPreviewView?.setAnimationPlaying(true)
        }
    }

    fun triggerGenerateAvatar(chosen: AppearanceSelection = appearance) {
        if (!engineHealth.usable || !controlsEnabled) return
        generationJob = scope.launch {
            generationStatus = "Synthesizing 3D mesh & textures (${chosen.summary()})…"
            try {
                pixelDiagnosticPath = null
                val spec = chosen.toSpec()
                val result = AvatarForgeEngine.generate(
                    context = context,
                    spec = spec
                )
                lastRenderedSelection = chosen
                onGenerated(Uri.fromFile(result.file), result.file.name)
                generationStatus = "Ready · ${chosen.avatarId()} · ${result.triangleCount} tris · ${result.jointCount} joints"
            } catch (cancelled: CancellationException) {
                generationStatus = "Generation cancelled."
            } catch (failure: Exception) {
                generationStatus = "Generation failed: ${failure.message ?: failure.javaClass.simpleName}"
            } finally {
                generationJob = null
            }
        }
    }

    fun triggerDiagnosticRun() {
        val diagnosticPrefs = context.getSharedPreferences("avatarforge_renderer_smoke", Context.MODE_PRIVATE)
        diagnosticPrefs.edit().clear().putString("status", "GENERATING").commit()
        generationJob = scope.launch {
            val diagnosticPrompt = "Adult woman, athletic build, 175 cm tall, medium dark hair, black t-shirt and jeans"
            pixelDiagnosticPath = null
            diagnosticScreenshot = null
            generationStatus = "Generating deterministic seed-1337 avatar; validating deformed vertices and indexed submesh bounds before export."
            try {
                val result = AvatarForgeEngine.generate(
                    context = context,
                    spec = AvatarSpec(
                        sex = Sex.FEMALE,
                        build = Build.ATHLETIC,
                        hairStyle = HairStyle.MEDIUM,
                        outfit = Outfit.TSHIRT,
                        seed = 1337,
                        heightM = 1.75f,
                        prompt = diagnosticPrompt
                    ),
                    prompt = diagnosticPrompt,
                    outputName = "diagnostic-seed-1337-${System.currentTimeMillis()}.glb",
                    preserveLiveRig = false
                )
                check(result.deformedMeshValidated) { "Native deformed-mesh validation was not confirmed." }
                pixelDiagnosticPath = result.file.absolutePath
                diagnosticPrefs.edit()
                    .putString(
                        "generation_report",
                        "seed=1337 vertices=${result.vertexCount} triangles=${result.triangleCount} joints=${result.jointCount} blendshapes=${result.blendshapeCount} bytes=${result.glbBytes} deformed_mesh_validated=${result.deformedMeshValidated}"
                    )
                    .commit()
                onGenerated(Uri.fromFile(result.file), result.file.name)
                generationStatus = "Native generation and deformed-mesh validation passed. Waiting for successful GLES swaps and PixelCopy visibility proof."
            } catch (cancelled: CancellationException) {
                diagnosticPrefs.edit().putString("status", "FAILED").putString("error", "Diagnostic cancelled").commit()
                generationStatus = "Generated-avatar GLES diagnostic cancelled."
            } catch (failure: Exception) {
                val message = failure.message ?: failure.javaClass.simpleName
                diagnosticPrefs.edit().putString("status", "FAILED").putString("error", "Generation failed: $message").commit()
                generationStatus = "Generated-avatar GLES diagnostic failed: $message"
            } finally {
                generationJob = null
            }
        }
    }

    fun handleUndo() {
        if (undoStack.isEmpty()) return
        val prev = undoStack.removeAt(undoStack.lastIndex)
        redoStack.add(appearance)
        appearance = prev
        creatorPrefs.edit().putString("last_studio_appearance", prev.toJsonString()).apply()
    }

    fun handleRedo() {
        if (redoStack.isEmpty()) return
        val next = redoStack.removeAt(redoStack.lastIndex)
        undoStack.add(appearance)
        appearance = next
        creatorPrefs.edit().putString("last_studio_appearance", next.toJsonString()).apply()
    }

    fun saveCurrentAsNewPreset() {
        val nextIndex = customPresets.size + 1
        val newPreset = StudioIdentityPreset(
            id = "custom_${System.currentTimeMillis()}",
            title = "Custom_%02d".format(Locale.US, nextIndex),
            subtitle = "ID ${appearance.avatarId().take(9)}",
            badgeHex = appearance.customHairHex ?: appearance.accentHex,
            selection = appearance,
            isUserSaved = true
        )
        val updated = customPresets + newPreset
        customPresets = updated
        activePresetId = newPreset.id
        creatorPrefs.edit().putString("custom_studio_presets", StudioPresets.encodeCustomPresets(updated)).apply()
        Toast.makeText(context, "Saved ${newPreset.title} to Presets", Toast.LENGTH_SHORT).show()
    }

    fun copyAvatarIdToClipboard() {
        val id = appearance.avatarId()
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
        cm?.setPrimaryClip(ClipData.newPlainText("Avatar ID", id))
        Toast.makeText(context, "Copied Avatar ID: $id", Toast.LENGTH_SHORT).show()
    }

    fun cycleLighting() {
        val all = LightingPreset.entries
        val next = all[(all.indexOf(selectedLightingPreset) + 1) % all.size]
        selectedLightingPreset = next
        avatarView?.setLightingPreset(next)
        generationStatus = "Studio Lighting: ${next.label}"
    }

    fun runBoothPngCapture() {
        val view = avatarView
        if (view == null) {
            Toast.makeText(context, "Render a 3D avatar in the GLES Studio first.", Toast.LENGTH_SHORT).show()
            return
        }
        if (boothExporting) return
        boothExporting = true
        boothProgress = 0.25f
        boothStatus = "Rendering ${boothAspect.photoWidth}×${boothAspect.photoHeight} ${boothBackdrop.label} PNG…"
        snapshotStatus = boothStatus
        scope.launch {
            val outcome = runCatching {
                PhotoBoothComposer.capturePhotoBoothPng(
                    context = context,
                    surfaceView = view,
                    aspect = boothAspect,
                    backdrop = boothBackdrop,
                    saveToGallery = true,
                )
            }
            boothExporting = false
            boothProgress = 1f
            outcome.fold(
                onSuccess = { artifact ->
                    lastBoothArtifact = artifact
                    boothStatus = "Saved ${artifact.summary} to Gallery."
                    snapshotStatus = boothStatus
                    Toast.makeText(context, boothStatus, Toast.LENGTH_SHORT).show()
                },
                onFailure = { err ->
                    boothStatus = "PNG capture failed: ${err.message ?: err.javaClass.simpleName}"
                    snapshotStatus = boothStatus
                    Toast.makeText(context, boothStatus, Toast.LENGTH_SHORT).show()
                }
            )
        }
    }

    fun runBoothGifExport() {
        val view = avatarView
        if (view == null) {
            Toast.makeText(context, "Switch to the GLES Studio viewport to export an animated GIF.", Toast.LENGTH_SHORT).show()
            return
        }
        if (boothExporting) return
        boothExporting = true
        boothProgress = 0f
        boothStatus = "Encoding ${boothAspect.gifWidth}×${boothAspect.gifHeight} ${boothBackdrop.label} GIF89a…"
        scope.launch {
            val outcome = runCatching {
                AvatarGifExporter.recordGlesGif(
                    context = context,
                    surfaceView = view,
                    aspect = boothAspect,
                    backdrop = boothBackdrop,
                    sweep = boothSweep,
                    fps = 12,
                    saveToGallery = true,
                    onProgress = { p -> boothProgress = p },
                )
            }
            boothExporting = false
            outcome.fold(
                onSuccess = { artifact ->
                    lastBoothArtifact = artifact
                    val kb = artifact.file.length() / 1024L
                    boothStatus = "Saved ${artifact.summary} ($kb KiB) to Gallery."
                    Toast.makeText(context, boothStatus, Toast.LENGTH_SHORT).show()
                },
                onFailure = { err ->
                    boothStatus = "GIF export failed: ${err.message ?: err.javaClass.simpleName}"
                    Toast.makeText(context, boothStatus, Toast.LENGTH_SHORT).show()
                }
            )
        }
    }

    fun runBoothMp4Export() {
        if (boothExporting || mp4Exporting) return
        val glesView = avatarView
        val filView = filamentPreviewView
        if (glesView != null && !useFilamentAnimationPreview) {
            boothExporting = true
            boothProgress = 0f
            boothStatus = "Encoding ${boothAspect.videoWidth}×${boothAspect.videoHeight} H.264 MP4…"
            mp4Exporting = true
            mp4Progress = 0f
            mp4Status = boothStatus
            scope.launch {
                val outcome = runCatching {
                    AvatarGlesMp4Exporter.recordTurntableMp4(
                        context = context,
                        surfaceView = glesView,
                        aspect = boothAspect,
                        backdrop = boothBackdrop,
                        sweep = boothSweep,
                        fps = 24,
                        saveToGallery = true,
                        onProgress = { p ->
                            boothProgress = p
                            mp4Progress = p
                        },
                    )
                }
                boothExporting = false
                mp4Exporting = false
                outcome.fold(
                    onSuccess = { artifact ->
                        lastBoothArtifact = artifact
                        lastExportedMp4 = artifact.file
                        val kb = artifact.file.length() / 1024L
                        boothStatus = "Saved ${artifact.summary} ($kb KiB) to Gallery."
                        mp4Status = boothStatus
                        Toast.makeText(context, boothStatus, Toast.LENGTH_SHORT).show()
                    },
                    onFailure = { err ->
                        boothStatus = "MP4 export failed: ${err.message ?: err.javaClass.simpleName}"
                        mp4Status = boothStatus
                        Toast.makeText(context, boothStatus, Toast.LENGTH_SHORT).show()
                    }
                )
            }
            return
        }

        if (filView != null) {
            boothExporting = true
            boothProgress = 0f
            mp4Exporting = true
            mp4Progress = 0f
            val w = boothAspect.videoWidth and -2
            val h = boothAspect.videoHeight and -2
            boothStatus = "Encoding ${w}×${h} 30 fps H.264 MP4…"
            mp4Status = boothStatus
            scope.launch {
                val result = withContext(Dispatchers.Default) {
                    runCatching {
                        val outDir = PhotoBoothComposer.exportDirectory(context, "videos")
                        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
                        val outFile = File(outDir, "avatar_preview_${w}x${h}_$stamp.mp4")
                        AvatarMp4Exporter.exportMp4(
                            view = filView,
                            file = outFile,
                            width = w,
                            height = h,
                            fps = 30,
                            seconds = boothSweep.durationSec.roundToInt().coerceIn(3, 12),
                            turntable = boothSweep.yawDegrees != 0f,
                            onProgress = { p ->
                                boothProgress = p
                                mp4Progress = p
                            }
                        )
                    }
                }
                boothExporting = false
                mp4Exporting = false
                result.fold(
                    onSuccess = { exported ->
                        val galleryUri = runCatching {
                            PhotoBoothComposer.saveFileToMediaStore(
                                context = context,
                                sourceFile = exported.file,
                                displayName = exported.file.name,
                                mimeType = "video/mp4",
                                isVideo = true,
                            )
                        }.getOrNull()
                        val artifact = ExportArtifact(
                            file = exported.file,
                            galleryUri = galleryUri,
                            mimeType = "video/mp4",
                            width = w,
                            height = h,
                            summary = "${boothAspect.badge} Turntable MP4 (${w}×${h})",
                        )
                        lastBoothArtifact = artifact
                        lastExportedMp4 = exported.file
                        val kb = exported.container.bytes / 1024L
                        boothStatus = "Exported ${exported.file.name} ($kb KiB · ${exported.framesSubmitted} frames)."
                        mp4Status = boothStatus
                    },
                    onFailure = { err ->
                        boothStatus = "MP4 export failed: ${err.message ?: err.javaClass.simpleName}"
                        mp4Status = boothStatus
                    }
                )
            }
        } else {
            Toast.makeText(context, "Render or load a 3D avatar first.", Toast.LENGTH_SHORT).show()
        }
    }

    fun capturePhoto() {
        runBoothPngCapture()
    }

    @Composable
    fun StudioViewportStage(modifier: Modifier) {
        val stageShape = RoundedCornerShape(18.dp)
        Box(
            modifier = modifier
                .clip(stageShape)
                .background(
                    Brush.radialGradient(
                        colors = listOf(palette.accent.copy(alpha = 0.14f), Color(0xFF0A0814), Color(0xFF06050B))
                    )
                )
                .border(1.dp, palette.border, stageShape)
                .padding(4.dp)
        ) {
            key(avatarUri, useFilamentAnimationPreview, exportReportsToDownloads) {
                if (importedFile != null && !useFilamentAnimationPreview) {
                    val viewportActive = remember { java.util.concurrent.atomic.AtomicBoolean(true) }
                    val isDiagnosticSession = pixelDiagnosticPath != null && importedFile.absolutePath == pixelDiagnosticPath
                    val shouldVerifyPixels = isDebuggable && (
                        isDiagnosticSession ||
                            DiagnosticDownloads.instrumentationExportEnabled ||
                            exportReportsToDownloads
                        )
                    DisposableEffect(Unit) {
                        onDispose {
                            viewportActive.set(false)
                            telemetryLines = emptyList()
                            speechController?.unbindSurfaceView(avatarView)
                            avatarView = null
                        }
                    }
                    AndroidView(
                        factory = { viewContext ->
                            AvatarForgeSurfaceView(
                                context = viewContext,
                                glbFile = importedFile,
                                verifyVisiblePixels = shouldVerifyPixels,
                                preferVulkan = false,
                                allowLiveRig = !isDiagnosticSession,
                                onCapabilities = { joints, shapes, isLive ->
                                    if (viewportActive.get()) {
                                        liveJointCount = joints
                                        liveBlendshapeCount = shapes
                                        liveRigActive = isLive
                                    }
                                },
                                onRegionPicked = { regionId, distanceM ->
                                    if (viewportActive.get()) {
                                        pickedRegionId = regionId
                                        pickedRegionDistance = distanceM
                                    }
                                },
                                onTelemetry = { snapshot ->
                                    val lines = snapshot.summaryLines() +
                                        EvidenceIdentity.summaryLines(viewContext, importedFile)
                                    android.os.Handler(android.os.Looper.getMainLooper()).post {
                                        if (viewportActive.get()) telemetryLines = lines
                                    }
                                }
                            ) { status ->
                                android.os.Handler(android.os.Looper.getMainLooper()).post {
                                    rendererStatus = status
                                    val savedPath = context.getSharedPreferences("avatarforge_renderer_smoke", Context.MODE_PRIVATE)
                                        .getString("screenshot_path", null)
                                    diagnosticScreenshot = savedPath?.let(::File)?.takeIf { it.isFile }
                                }
                            }.also { view ->
                                view.viewportDragMode = viewportDragMode
                                view.setAnimationListener { clips ->
                                    if (viewportActive.get()) avatarClips = clips
                                }
                                view.setAnimationLibraryListener { library ->
                                    if (viewportActive.get()) avatarLibrary = library
                                }
                                view.setPlaybackStateListener { state ->
                                    if (viewportActive.get()) avatarPlaybackState = state
                                }
                                view.setFaceChannelsListener { channels ->
                                    if (viewportActive.get()) faceChannels = channels
                                }
                                view.setJointNamesListener { joints ->
                                    if (viewportActive.get()) rigJointNames = joints
                                }
                                val initialLight = if (isDiagnosticSession) LightingPreset.STUDIO else selectedLightingPreset
                                view.setLightingPreset(initialLight)
                                view.setSkeletonVisible(showSkeleton)
                                view.setFlatShading(flatShading)
                                view.setAutoTurntable(autoTurntable)
                                view.setLiveMicroLife(liveMicroLife)
                                if (!isDiagnosticSession && !currentPose.isIdentity) {
                                    view.applyPose(currentPose)
                                }
                                speechController?.bindSurfaceView(view)
                                avatarView = view
                            }
                        },
                        update = { view ->
                            view.viewportDragMode = viewportDragMode
                            speechController?.bindSurfaceView(view)
                            avatarView = view
                        },
                        modifier = Modifier.fillMaxSize().clip(RoundedCornerShape(14.dp))
                    )
                } else {
                    AndroidView(
                        factory = { viewContext ->
                            FilamentPreviewView(viewContext).apply {
                                setStatusListener { rendererStatus = it }
                                setAnimationInfoListener { count, index, playing, loop, speed, duration, position ->
                                    animationCount = count
                                    selectedAnimation = index
                                    animationPlaying = playing
                                    animationLoop = loop
                                    animationSpeed = speed
                                    animationDuration = duration
                                    animationPosition = position
                                }
                                setAnimationNamesListener { names -> animationNames = names }
                                setModel(avatarUri)
                                filamentPreviewView = this
                            }
                        },
                        update = { view ->
                            filamentPreviewView = view
                            view.setModel(avatarUri)
                        },
                        modifier = Modifier.fillMaxSize().clip(RoundedCornerShape(14.dp))
                    )
                }
            }

            if (importedFile != null && !useFilamentAnimationPreview) {
                ViewportFloatingHud(
                    isLandscape = isLandscape,
                    dragMode = viewportDragMode,
                    onSelectDragMode = { viewportDragMode = it },
                    onCycleLighting = ::cycleLighting,
                    selectedCameraPreset = selectedCameraPreset,
                    faceFocused = faceCameraFocused,
                    onSelectPortrait = {
                        faceCameraFocused = true
                        selectedCameraPreset = CameraPreset.PORTRAIT
                        avatarView?.setCameraPreset(CameraPreset.PORTRAIT)
                    },
                    onSelectFullBody = {
                        faceCameraFocused = false
                        selectedCameraPreset = CameraPreset.FULL_BODY
                        avatarView?.setCameraPreset(CameraPreset.FULL_BODY)
                    },
                    onSelectBust = {
                        faceCameraFocused = false
                        selectedCameraPreset = CameraPreset.BUST
                        avatarView?.setCameraPreset(CameraPreset.BUST)
                    },
                    flatShading = flatShading,
                    onToggleInspect3D = {
                        flatShading = !flatShading
                        avatarView?.setFlatShading(flatShading)
                    },
                    onRandomize = {
                        if (controlsEnabled) updateAppearance(randomAppearance(appearance))
                    },
                    onResetView = {
                        faceCameraFocused = false
                        viewportDragMode = ViewportDragMode.ROTATE
                        selectedCameraPreset = CameraPreset.FULL_BODY
                        avatarView?.resetView()
                    },
                    palette = palette
                )
            }

            if (pickedRegionId >= 0 && importedFile != null && !useFilamentAnimationPreview) {
                Row(
                    modifier = Modifier
                        .align(Alignment.TopStart)
                        .padding(8.dp)
                        .clip(RoundedCornerShape(50))
                        .background(Color(0xD9100D1E))
                        .border(1.dp, palette.accent, RoundedCornerShape(50))
                        .clickable {
                            pickedRegionId = -1
                            pickedRegionDistance = 0f
                            avatarView?.clearRegionHighlight()
                        }
                        .padding(horizontal = 10.dp, vertical = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    Text(
                        "${AvatarRegionNames.displayName(pickedRegionId)} · ${String.format(Locale.US, "%.2f", pickedRegionDistance)}m  \u2715",
                        color = palette.textPrimary,
                        fontSize = 10.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }

            if (isLandscape && isStaticImportedMesh && !generating) {
                Box(
                    modifier = Modifier
                        .align(Alignment.TopStart)
                        .padding(10.dp)
                        .clip(RoundedCornerShape(50))
                        .background(Brush.horizontalGradient(listOf(palette.accent, palette.accentDeep)))
                        .clickable(enabled = engineHealth.usable && controlsEnabled) {
                            triggerAutoRigImported()
                        }
                        .padding(horizontal = 12.dp, vertical = 6.dp)
                ) {
                    Text(
                        "\u26A1 AUTO-RIG HUMANOID (A/T-POSE)",
                        color = Color.White,
                        fontSize = 10.sp,
                        fontWeight = FontWeight.ExtraBold
                    )
                }
            }

            if (generating) {
                Box(
                    modifier = Modifier
                        .align(Alignment.TopEnd)
                        .padding(10.dp)
                        .clip(RoundedCornerShape(50))
                        .background(Color(0xE6120E24))
                        .border(1.dp, palette.accent, RoundedCornerShape(50))
                        .padding(horizontal = 12.dp, vertical = 6.dp)
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        CircularProgressIndicator(modifier = Modifier.size(14.dp), strokeWidth = 2.dp, color = palette.accent)
                        Text(
                            if (isAutoRigging) "AUTO-RIGGING 71 JOINTS…" else "SYNTHESIZING 3D…",
                            color = palette.textPrimary,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold
                        )
                    }
                }
            }
        }
    }

    @Composable
    fun ActiveCategoryControlsContent(compactDeck: Boolean) {
        when (category) {
            CreatorCategory.APPEARANCE -> {
                LookPanel(appearance, controlsEnabled) { updateAppearance(it) }
                if (!compactDeck) {
                    Spacer(Modifier.height(6.dp))
                    StudioAppearanceInspector(
                        selection = appearance,
                        palette = palette,
                        enabled = controlsEnabled,
                        selectedCameraPreset = selectedCameraPreset,
                        onSelectCameraPreset = { preset ->
                            faceCameraFocused = preset == CameraPreset.PORTRAIT
                            selectedCameraPreset = preset
                            avatarView?.setCameraPreset(preset)
                        },
                        onJumpCategory = { category = it },
                        onChange = { updateAppearance(it) },
                        showAccordionLinks = false
                    )
                }
            }
            CreatorCategory.HAIR -> {
                // Sub-tabs matching mockup: HAIR STYLE | HAIR COLOR | FACIAL HAIR | EYEBROWS
                Row(
                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    HairDeckSubTab.entries.forEach { sub ->
                        val active = hairSubTab == sub
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(8.dp))
                                .background(if (active) palette.accent.copy(alpha = 0.24f) else palette.bgCard)
                                .border(1.dp, if (active) palette.accent else palette.border, RoundedCornerShape(8.dp))
                                .clickable { hairSubTab = sub }
                                .padding(horizontal = 10.dp, vertical = 5.dp)
                        ) {
                            Text(sub.label, color = if (active) palette.textPrimary else palette.textMuted, fontSize = 9.5.sp, fontWeight = FontWeight.Bold)
                        }
                    }
                }
                when (hairSubTab) {
                    HairDeckSubTab.HAIR_STYLE -> {
                        if (compactDeck) {
                            Row(
                                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                horizontalArrangement = Arrangement.spacedBy(8.dp),
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                // Show Undercut + Twin Pigtails + studio silhouette cards first!
                                val ordered = remember {
                                    listOf(HairStyle.UNDERCUT, HairStyle.PIGTAILS) +
                                        CreatorLabels.hairOrder.filter { it != HairStyle.UNDERCUT && it != HairStyle.PIGTAILS }
                                }
                                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                    ordered.forEach { style ->
                                        HairSilhouetteCard(
                                            style = style,
                                            selected = appearance.hairStyle == style,
                                            enabled = controlsEnabled,
                                            palette = palette
                                        ) { updateAppearance(appearance.copy(hairStyle = style)) }
                                    }
                                }
                            }
                        } else {
                            // Portrait mode: rich photo preset cards + HSV custom dye wheel
                            Row(
                                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                horizontalArrangement = Arrangement.spacedBy(8.dp)
                            ) {
                                val portraitOrder = remember {
                                    listOf(HairStyle.UNDERCUT, HairStyle.PIGTAILS) +
                                        CreatorLabels.hairOrder.filter { it != HairStyle.UNDERCUT && it != HairStyle.PIGTAILS }
                                }
                                portraitOrder.forEach { style ->
                                    PictureCard(
                                        label = CreatorLabels.hair(style),
                                        image = PresetThumbnails.hair(style),
                                        selected = appearance.hairStyle == style,
                                        enabled = controlsEnabled,
                                        imageHeight = 110.dp,
                                        modifier = Modifier.width(84.dp)
                                    ) { updateAppearance(appearance.copy(hairStyle = style)) }
                                }
                            }
                            Text("HAIR COLOR & NEON DYE WHEEL", color = palette.textMuted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
                            ColourTileRow(
                                AppearanceCatalogue.hairColours,
                                if (appearance.customHairHex == null) appearance.hairColour else -1,
                                controlsEnabled
                            ) { idx ->
                                updateAppearance(appearance.copy(hairColour = idx, customHairHex = null))
                            }
                            StudioHsvColorWheel(
                                currentHex = appearance.customHairHex ?: "9D4EDD",
                                recentHexes = recentHexes,
                                palette = palette,
                                enabled = controlsEnabled,
                                compact = true
                            ) { hex ->
                                pushRecentHex(hex)
                                updateAppearance(appearance.copy(customHairHex = hex))
                            }
                        }
                    }
                    HairDeckSubTab.HAIR_COLOR -> {
                        StudioHsvColorWheel(
                            currentHex = appearance.customHairHex ?: "9D4EDD",
                            recentHexes = recentHexes,
                            palette = palette,
                            enabled = controlsEnabled,
                            compact = compactDeck
                        ) { hex ->
                            pushRecentHex(hex)
                            updateAppearance(appearance.copy(customHairHex = hex))
                        }
                        ColourTileRow(
                            AppearanceCatalogue.hairColours,
                            if (appearance.customHairHex == null) appearance.hairColour else -1,
                            controlsEnabled
                        ) { idx ->
                            updateAppearance(appearance.copy(hairColour = idx, customHairHex = null))
                        }
                        Text("DIP-DYE & HARLEY SPLIT DYE", color = palette.textMuted, fontSize = 9.5.sp, fontWeight = FontWeight.Bold)
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            CreatorLabels.hairDipOptions.forEachIndexed { idx, label ->
                                CreatorChip(label, selected = appearance.hairDipMode == idx, enabled = controlsEnabled) {
                                    val defaultDip = appearance.customHairDipHex ?: "DC2626"
                                    updateAppearance(
                                        appearance.copy(
                                            hairDipMode = idx,
                                            customHairDipHex = if (idx > 0) defaultDip else appearance.customHairDipHex
                                        )
                                    )
                                }
                            }
                        }
                        if (appearance.hairDipMode > 0) {
                            val dipPresets = listOf(
                                "Crimson" to "DC2626",
                                "Royal Blue" to "2563EB",
                                "Hot Pink" to "EC4899",
                                "Cyber Cyan" to "00E5FF",
                                "Neon Violet" to "9333EA",
                                "Platinum" to "F8FAFC"
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                horizontalArrangement = Arrangement.spacedBy(6.dp)
                            ) {
                                dipPresets.forEach { (label, hex) ->
                                    CreatorChip(
                                        label,
                                        selected = appearance.customHairDipHex.equals(hex, ignoreCase = true),
                                        enabled = controlsEnabled
                                    ) {
                                        updateAppearance(appearance.copy(customHairDipHex = hex))
                                    }
                                }
                            }
                        }
                    }
                    HairDeckSubTab.FACIAL_HAIR -> {
                        val styles = listOf("Clean Shaven", "Light Stubble", "Heavy Stubble", "Sculpted Goatee", "Full Beard")
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(8.dp)
                        ) {
                            styles.forEachIndexed { idx, label ->
                                CreatorChip(label, selected = appearance.facialHair == idx, enabled = controlsEnabled) {
                                    updateAppearance(appearance.copy(facialHair = idx))
                                }
                            }
                        }
                    }
                    HairDeckSubTab.EYEBROWS -> {
                        val brows = listOf("Natural Arch", "Sleek Razor", "Bold Sculpted", "Slit Cyber Brow")
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(8.dp)
                        ) {
                            brows.forEachIndexed { idx, label ->
                                CreatorChip(label, selected = appearance.eyebrowStyle == idx, enabled = controlsEnabled) {
                                    updateAppearance(appearance.copy(eyebrowStyle = idx))
                                }
                            }
                        }
                    }
                }
            }
            CreatorCategory.BODY -> BodyPanel(appearance, controlsEnabled) { updateAppearance(it) }
            CreatorCategory.CLOTHING -> {
                OutfitPanel(appearance, controlsEnabled) { next ->
                    val resetCloth = next.outfit != appearance.outfit || next.clothColour != appearance.clothColour
                    updateAppearance(if (resetCloth) next.copy(customClothHex = null) else next)
                }
                if (appearance.outfit != Outfit.NONE) {
                    Text("CUSTOM OUTFIT TINT", color = palette.textMuted, fontSize = 9.5.sp, fontWeight = FontWeight.Bold)
                    StudioHsvColorWheel(
                        currentHex = appearance.customClothHex ?: "1C1926",
                        recentHexes = recentHexes,
                        palette = palette,
                        enabled = controlsEnabled,
                        compact = true
                    ) { hex ->
                        pushRecentHex(hex)
                        updateAppearance(appearance.copy(customClothHex = hex))
                    }
                }
            }
            CreatorCategory.FACE -> {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(12.dp))
                        .background(palette.bgCard)
                        .border(1.dp, palette.accent.copy(alpha = 0.55f), RoundedCornerShape(12.dp))
                        .padding(10.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Text(
                        "HEAD LIKENESS PASS (PHOTO / TURNAROUND FIT)",
                        color = palette.textPrimary,
                        fontSize = 10.5.sp,
                        fontWeight = FontWeight.ExtraBold
                    )
                    Text(
                        "Measures facial proportions, skin melanin, hair & iris tones directly from 1–4 portraits or a 3-view turnaround sheet.",
                        color = palette.textMuted,
                        fontSize = 10.sp
                    )
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Button(
                            onClick = { headReferencePicker.launch(arrayOf("image/*")) },
                            enabled = controlsEnabled && !headLikenessBusy,
                            modifier = Modifier.weight(1f),
                            colors = ButtonDefaults.buttonColors(containerColor = palette.accent)
                        ) {
                            Text(
                                if (headLikenessBusy) "Analysing…" else "Pick Photo(s)",
                                fontSize = 11.sp,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                        }
                        OutlinedButton(
                            onClick = { runBundledHeadLikeness("mylove") },
                            enabled = controlsEnabled && !headLikenessBusy,
                            modifier = Modifier.weight(1f)
                        ) {
                            Text(
                                "Fit 'mylove' Ref",
                                fontSize = 11.sp,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                        }
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        CreatorChip("Match Skin/Hair/Eyes", headLikenessApplyColours) {
                            val nextColours = !headLikenessApplyColours
                            headLikenessApplyColours = nextColours
                            val fit = headLikenessFit
                            val base = headLikenessBaseSelection
                            if (fit != null && base != null) {
                                reapplyHeadLikeness(fit, base, headLikenessStrength, nextColours, headLikenessApplyMakeup)
                            }
                        }
                        CreatorChip("Match Makeup Hint", headLikenessApplyMakeup) {
                            val nextMakeup = !headLikenessApplyMakeup
                            headLikenessApplyMakeup = nextMakeup
                            val fit = headLikenessFit
                            val base = headLikenessBaseSelection
                            if (fit != null && base != null) {
                                reapplyHeadLikeness(fit, base, headLikenessStrength, headLikenessApplyColours, nextMakeup)
                            }
                        }
                    }
                    Text(
                        "LIKENESS STRENGTH: ${(headLikenessStrength * 100f).roundToInt()}%",
                        color = palette.textMuted,
                        fontSize = 9.5.sp,
                        fontWeight = FontWeight.Bold
                    )
                    Slider(
                        value = headLikenessStrength,
                        onValueChange = { nextStrength ->
                            headLikenessStrength = nextStrength
                            val fit = headLikenessFit
                            val base = headLikenessBaseSelection
                            if (fit != null && base != null) {
                                reapplyHeadLikeness(fit, base, nextStrength, headLikenessApplyColours, headLikenessApplyMakeup)
                            }
                        },
                        valueRange = 0.1f..1.0f,
                        enabled = controlsEnabled && !headLikenessBusy
                    )
                    if (headLikenessStatus.isNotBlank()) {
                        Text(headLikenessStatus, color = palette.accent, fontSize = 10.sp)
                    }
                    val activeFit = headLikenessFit
                    if (activeFit != null) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Box(
                                modifier = Modifier
                                    .size(16.dp)
                                    .clip(RoundedCornerShape(4.dp))
                                    .background(skinSwatch(activeFit.skinMelanin))
                                    .border(1.dp, palette.border, RoundedCornerShape(4.dp))
                            )
                            Text("Skin ${(activeFit.skinMelanin * 100f).roundToInt()}%", color = palette.textMuted, fontSize = 9.5.sp)
                            Box(
                                modifier = Modifier
                                    .size(16.dp)
                                    .clip(RoundedCornerShape(4.dp))
                                    .background(hexToComposeColor(activeFit.hairHex))
                                    .border(1.dp, palette.border, RoundedCornerShape(4.dp))
                            )
                            Text("#${activeFit.hairHex}", color = palette.textMuted, fontSize = 9.5.sp, fontFamily = FontFamily.Monospace)
                            Box(
                                modifier = Modifier
                                    .size(16.dp)
                                    .clip(RoundedCornerShape(4.dp))
                                    .background(hexToComposeColor(activeFit.eyeHex))
                                    .border(1.dp, palette.border, RoundedCornerShape(4.dp))
                            )
                            Text("#${activeFit.eyeHex}", color = palette.textMuted, fontSize = 9.5.sp, fontFamily = FontFamily.Monospace)
                        }
                        val faceReadout = FaceParam.entries.joinToString(" · ") { param ->
                            val v = activeFit.faceParams.getOrElse(param.index) { 0f }
                            "${CreatorLabels.face(param)} ${String.format(Locale.US, "%+.0f", v * 100f)}"
                        }
                        Text(
                            faceReadout,
                            color = palette.textMuted,
                            fontSize = 9.5.sp,
                            fontFamily = FontFamily.Monospace
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(8.dp)
                        ) {
                            Button(
                                onClick = { triggerGenerateAvatar(appearance) },
                                enabled = engineHealth.usable && controlsEnabled && !headLikenessBusy,
                                modifier = Modifier.weight(1f)
                            ) {
                                Text("Generate 3D Head", fontSize = 11.sp)
                            }
                            OutlinedButton(
                                onClick = {
                                    headLikenessBaseSelection?.let { updateAppearance(it) }
                                    headLikenessFit = null
                                    headLikenessBaseSelection = null
                                    headLikenessStatus = "Head likeness reset to prior face sliders."
                                },
                                enabled = controlsEnabled && !headLikenessBusy
                            ) {
                                Text("Reset", fontSize = 11.sp)
                            }
                        }
                    }
                }
                Spacer(Modifier.height(6.dp))
                FacePanel(appearance, controlsEnabled) { updateAppearance(it) }
                if (!useFilamentAnimationPreview && faceChannels.isNotEmpty()) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text(
                            "LIVE EXPRESSIONS (${faceChannels.size} ARKit channels)",
                            color = palette.textMuted,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold
                        )
                        val isRage = selectedExpressionPreset.name == ExpressionPresets.VAMPIRE_RAGE.name
                        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            CreatorChip(
                                label = if (isAwakeningPreviewRunning) "Stop Awaken" else "Awaken",
                                selected = isAwakeningPreviewRunning
                            ) {
                                if (isAwakeningPreviewRunning) {
                                    awakeningPreviewJob?.cancel()
                                    awakeningPreviewJob = null
                                    isAwakeningPreviewRunning = false
                                    avatarView?.setExpressionPreset(selectedExpressionPreset)
                                } else {
                                    awakeningPreviewJob?.cancel()
                                    val view = avatarView ?: return@CreatorChip
                                    view.focusCamera(true)
                                    isAwakeningPreviewRunning = true
                                    awakeningPreviewJob = scope.launch {
                                        try {
                                            val steps = 135 // 4.5s @ ~30 Hz
                                            for (step in 0..steps) {
                                                val progress = step.toFloat() / steps.toFloat()
                                                view.setCustomFaceWeights(VampireAwakeningTimeline.weightsAt(progress))
                                                delay(33L)
                                            }
                                        } finally {
                                            isAwakeningPreviewRunning = false
                                            awakeningPreviewJob = null
                                            view.setExpressionPreset(selectedExpressionPreset)
                                        }
                                    }
                                }
                            }
                            CreatorChip(
                                label = if (isRage) "Rage: ON" else "Calm -> Rage",
                                selected = isRage
                            ) {
                                awakeningPreviewJob?.cancel()
                                awakeningPreviewJob = null
                                isAwakeningPreviewRunning = false
                                val next = if (isRage) ExpressionPresets.NEUTRAL else ExpressionPresets.VAMPIRE_RAGE
                                selectedExpressionPreset = next
                                avatarView?.setExpressionPreset(next)
                            }
                        }
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        ExpressionPresets.ALL.forEach { preset: ExpressionPreset ->
                            CreatorChip(preset.label, selectedExpressionPreset.name == preset.name) {
                                awakeningPreviewJob?.cancel()
                                awakeningPreviewJob = null
                                isAwakeningPreviewRunning = false
                                selectedExpressionPreset = preset
                                avatarView?.setExpressionPreset(preset)
                            }
                        }
                    }
                    if (speechController != null) {
                        Spacer(Modifier.height(6.dp))
                        Text(
                            if (speechController.isSpeaking) {
                                "LIVE VOICE & LIP-SYNC · VISEME ${speechController.activeViseme.name}"
                            } else {
                                "LIVE VOICE & LIP-SYNC (TTS + MIC)"
                            },
                            color = palette.textMuted,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            SpeechEmotion.entries.forEach { mood ->
                                CreatorChip(mood.label, speechController.emotion == mood) {
                                    speechController.emotion = mood
                                }
                            }
                        }
                        OutlinedTextField(
                            value = studioVoiceLine,
                            onValueChange = { studioVoiceLine = it },
                            label = { Text("Line for avatar to speak") },
                            modifier = Modifier.fillMaxWidth(),
                            minLines = 2,
                            maxLines = 3
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            CreatorChip("Greeting", false) {
                                studioVoiceLine = "Hello there! Think how smooth fifty-two GPU face channels look up close."
                                avatarView?.focusCamera(true)
                                speechController.speak(studioVoiceLine)
                            }
                            CreatorChip("Vampire Rage", false) {
                                studioVoiceLine = "Step into the crimson dark and watch my fangs gleam as the hunt begins!"
                                avatarView?.focusCamera(true)
                                speechController.speak(studioVoiceLine, SpeechEmotion.FERAL)
                            }
                            CreatorChip("Dark Smirk", false) {
                                studioVoiceLine = "Come a little closer, darling. The night belongs to us."
                                avatarView?.focusCamera(true)
                                speechController.speak(studioVoiceLine, SpeechEmotion.SULTRY)
                            }
                            CreatorChip("Surprise", false) {
                                studioVoiceLine = "Wow, she chose the neon studio lights right now!"
                                avatarView?.focusCamera(true)
                                speechController.speak(studioVoiceLine, SpeechEmotion.SURPRISED)
                            }
                            CreatorChip("Question", false) {
                                studioVoiceLine = "How would you like to customize my outfit or hair next?"
                                avatarView?.focusCamera(true)
                                speechController.speak(studioVoiceLine, SpeechEmotion.INQUISITIVE)
                            }
                        }
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                            Button(
                                onClick = {
                                    if (speechController.isSpeaking) {
                                        speechController.stopSpeaking()
                                    } else {
                                        avatarView?.focusCamera(true)
                                        speechController.speak(studioVoiceLine)
                                    }
                                },
                                enabled = studioVoiceLine.isNotBlank() || speechController.isSpeaking,
                                modifier = Modifier.weight(1f)
                            ) {
                                Text(if (speechController.isSpeaking) "Stop Speaking" else "Speak Line")
                            }
                            OutlinedButton(
                                onClick = {
                                    if (speechController.isListening) {
                                        speechController.stopListening()
                                    } else if (speechController.hasRecordAudioPermission()) {
                                        avatarView?.focusCamera(true)
                                        speechController.startListening { spoken ->
                                            studioVoiceLine = spoken
                                            speechController.speak(spoken)
                                        }
                                    } else {
                                        studioMicPermLauncher.launch(Manifest.permission.RECORD_AUDIO)
                                    }
                                },
                                modifier = Modifier.weight(1f)
                            ) {
                                Text(if (speechController.isListening) "Listening…" else "Mic Echo")
                            }
                        }
                    }
                }
            }
            CreatorCategory.EYES -> {
                Text("IRIS COLOR & CYBER OPTICS", color = palette.textMuted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
                ColourTileRow(
                    AppearanceCatalogue.eyeColours,
                    if (appearance.customEyeHex == null) appearance.eyeColour else -1,
                    controlsEnabled
                ) { idx ->
                    updateAppearance(appearance.copy(eyeColour = idx, customEyeHex = null))
                }
                StudioHsvColorWheel(
                    currentHex = appearance.customEyeHex ?: "A855F7",
                    recentHexes = recentHexes,
                    palette = palette,
                    enabled = controlsEnabled,
                    compact = true
                ) { hex ->
                    pushRecentHex(hex)
                    updateAppearance(appearance.copy(customEyeHex = hex))
                }
            }
            CreatorCategory.ACCESSORIES -> {
                ShoesPanel(appearance, controlsEnabled) { updateAppearance(it) }
                Text("PIERCINGS & EAR HARDWARE", color = palette.textMuted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
                DetailsAddOnsRow(appearance, palette, controlsEnabled) { updateAppearance(it) }
            }
            CreatorCategory.AUGMENTS -> {
                Text("CYBERWARE, SCARS & ADD-ONS (TAP CARDS TO CYCLE INTENSITY)", color = palette.textMuted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
                DetailsAddOnsRow(appearance, palette, controlsEnabled) { updateAppearance(it) }
            }
            CreatorCategory.TATTOOS -> {
                Text("INK, BACK TATTOOS, DOLL STITCHES & FACE PAINT", color = palette.textMuted, fontSize = 10.sp, fontWeight = FontWeight.Bold)
                val tattooLabels = listOf(
                    "None",
                    "Minimal Neck",
                    "Cyber Collar",
                    "Full Throat Matrix",
                    "Blackout Sigil",
                    "Dragon Back Ink",
                    "Skull & Rose Sleeves",
                    "Stitched Doll Seams"
                )
                Row(
                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    tattooLabels.forEachIndexed { idx, label ->
                        CreatorChip(label, selected = appearance.tattoos == idx, enabled = controlsEnabled) {
                            updateAppearance(appearance.copy(tattoos = idx))
                        }
                    }
                }
                DetailsAddOnsRow(appearance, palette, controlsEnabled) { updateAppearance(it) }
            }
            CreatorCategory.POSE -> {
                val rigReady = avatarView != null && (liveJointCount > 0 || rigJointNames.isNotEmpty())
                PoseAndIkStudioPanel(
                    palette = palette,
                    currentPose = currentPose,
                    savedPoses = savedPoses,
                    rigReady = rigReady,
                    onPoseChange = { nextPose ->
                        currentPose = nextPose
                        avatarView?.applyPose(nextPose)
                    },
                    onSavePose = { poseName ->
                        val slug = "saved_${System.currentTimeMillis()}"
                        val toSave = currentPose.copy(id = slug, name = poseName, category = "Saved", builtIn = false)
                        currentPose = toSave
                        scope.launch {
                            withContext(Dispatchers.IO) {
                                AvatarPoseLibrary.savePoseToDisk(poseStorageDir, toSave)
                            }
                            savedPoses = withContext(Dispatchers.IO) {
                                AvatarPoseLibrary.loadSavedPoses(poseStorageDir)
                            }
                            Toast.makeText(context, "Saved pose \"${toSave.name}\"", Toast.LENGTH_SHORT).show()
                        }
                    },
                    onDeleteSavedPose = { poseId ->
                        scope.launch {
                            withContext(Dispatchers.IO) {
                                AvatarPoseLibrary.deleteSavedPose(poseStorageDir, poseId)
                            }
                            savedPoses = withContext(Dispatchers.IO) {
                                AvatarPoseLibrary.loadSavedPoses(poseStorageDir)
                            }
                            if (currentPose.id == poseId) {
                                currentPose = AvatarPose.neutral()
                                avatarView?.clearPose()
                            }
                        }
                    },
                    onCopyPoseJson = {
                        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                        cm?.setPrimaryClip(ClipData.newPlainText("AvatarForge Pose JSON", currentPose.toJson()))
                        Toast.makeText(context, "Pose JSON copied to clipboard.", Toast.LENGTH_SHORT).show()
                    },
                    onImportPoseJsonFromClipboard = {
                        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                        val clipText = cm?.primaryClip?.getItemAt(0)?.coerceToText(context)?.toString().orEmpty()
                        if (clipText.isBlank()) {
                            Toast.makeText(context, "Clipboard is empty.", Toast.LENGTH_SHORT).show()
                        } else {
                            runCatching { AvatarPose.fromJson(clipText) }.fold(
                                onSuccess = { imported ->
                                    currentPose = imported
                                    avatarView?.applyPose(imported)
                                    Toast.makeText(context, "Applied pose \"${imported.name}\"", Toast.LENGTH_SHORT).show()
                                },
                                onFailure = { err ->
                                    Toast.makeText(context, "Invalid Pose JSON: ${err.message}", Toast.LENGTH_SHORT).show()
                                }
                            )
                        }
                    },
                )
            }
            CreatorCategory.MOTION -> {
                OutlinedButton(
                    onClick = { category = CreatorCategory.BOOTH },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text("\uD83D\uDCF8 Open Photo / GIF / Turntable MP4 Booth \u2192")
                }
                MotionAndVideoPanel(
                    useFilamentAnimationPreview = useFilamentAnimationPreview,
                    animationCount = animationCount,
                    selectedAnimation = selectedAnimation,
                    animationNames = animationNames,
                    animationDuration = animationDuration,
                    animationPosition = animationPosition,
                    animationPlaying = animationPlaying,
                    animationLoop = animationLoop,
                    animationSpeed = animationSpeed,
                    filamentPreviewView = filamentPreviewView,
                    onSeekPosition = { pos ->
                        animationPosition = pos
                        filamentPreviewView?.seekAnimation(pos)
                    },
                    onToggleFilamentLoop = {
                        animationLoop = !animationLoop
                        filamentPreviewView?.setAnimationLoop(animationLoop)
                    },
                    onSetFilamentSpeed = { spd ->
                        animationSpeed = spd
                        filamentPreviewView?.setAnimationSpeed(spd)
                    },
                    mp4Turntable = mp4Turntable,
                    onToggleMp4Turntable = { if (!mp4Exporting) mp4Turntable = !mp4Turntable },
                    mp4Exporting = mp4Exporting,
                    mp4Progress = mp4Progress,
                    mp4Status = mp4Status,
                    lastExportedMp4 = lastExportedMp4,
                    onExportMp4 = ::runBoothMp4Export,
                    onShareMp4 = { file -> shareAppFile(file, "video/mp4", "Share exported MP4 video") },
                    avatarLibrary = avatarLibrary,
                    avatarClips = avatarClips,
                    avatarPlaybackState = avatarPlaybackState,
                    animSearchQuery = animSearchQuery,
                    onAnimSearchQuery = { animSearchQuery = it.take(80) },
                    selectedAnimCategory = selectedAnimCategory,
                    onSelectAnimCategory = { selectedAnimCategory = it },
                    avatarClip = avatarClip,
                    onPlayAvatarClip = { playAvatarClip(it) },
                    overlayClip = overlayClip,
                    onSelectOverlay = { idx ->
                        overlayClip = idx
                        if (idx == AvatarForgeSurfaceView.NO_ANIMATION) {
                            avatarView?.clearOverlay(0.2f)
                        } else {
                            avatarView?.setOverlay(idx, JointMask.UPPER_BODY, 1f, true, 0.22f, avatarSpeed)
                        }
                    },
                    avatarPaused = avatarPaused,
                    onTogglePause = {
                        if (avatarClip == AvatarForgeSurfaceView.NO_ANIMATION && avatarClips.isNotEmpty()) {
                            playAvatarClip(avatarClips.first().index)
                        } else {
                            avatarPaused = !avatarPaused
                            avatarView?.setAnimationPaused(avatarPaused)
                        }
                    },
                    onStopAvatar = {
                        overlayClip = AvatarForgeSurfaceView.NO_ANIMATION
                        avatarView?.clearOverlay(0.2f)
                        playAvatarClip(AvatarForgeSurfaceView.NO_ANIMATION)
                    },
                    avatarLoop = avatarLoop,
                    onToggleAvatarLoop = {
                        avatarLoop = !avatarLoop
                        avatarView?.setAnimationLoop(avatarLoop)
                    },
                    avatarSpeed = avatarSpeed,
                    onSetAvatarSpeed = { spd ->
                        avatarSpeed = spd
                        avatarView?.setAnimationSpeed(spd)
                    },
                    onSeekAvatar = { sec ->
                        avatarView?.seekAnimation(sec)
                    },
                    onLaunchMotionPicker = { motionPicker.launch(arrayOf("*/*")) },
                    remoteMotionUrl = remoteMotionUrl,
                    onRemoteMotionUrlChange = { remoteMotionUrl = it.take(4_096) },
                    isImportingMotion = isImportingMotion,
                    onImportMotionUrl = { retargetMotionFromUrl(remoteMotionUrl) },
                    motionImportStatus = motionImportStatus,
                    controlsEnabled = controlsEnabled,
                    importedFile = importedFile,
                    canAutoRig = importedFile != null && !GlbPreviewRouting.isAvatarForgeExport(fileSummary) && engineHealth.usable,
                    isAutoRigging = isAutoRigging,
                    onAutoRig = ::triggerAutoRigImported
                )
            }
            CreatorCategory.BOOTH -> {
                val rendererReady = (avatarView != null && !useFilamentAnimationPreview) || filamentPreviewView != null
                PhotoVideoBoothPanel(
                    palette = palette,
                    aspect = boothAspect,
                    onSelectAspect = { boothAspect = it },
                    backdrop = boothBackdrop,
                    onSelectBackdrop = { boothBackdrop = it },
                    sweep = boothSweep,
                    onSelectSweep = { boothSweep = it },
                    rendererReady = rendererReady,
                    isExporting = boothExporting || mp4Exporting,
                    exportProgress = if (boothExporting) boothProgress else mp4Progress,
                    exportStatus = boothStatus.ifBlank { mp4Status },
                    lastArtifact = lastBoothArtifact,
                    onCapturePng = ::runBoothPngCapture,
                    onExportGif = ::runBoothGifExport,
                    onExportMp4 = ::runBoothMp4Export,
                    onShareLastArtifact = { artifact ->
                        PhotoBoothComposer.shareMediaFile(
                            context = context,
                            file = artifact.file,
                            mimeType = artifact.mimeType,
                            chooserTitle = "Share ${artifact.summary}",
                        )
                    },
                )
            }
        }
    }

    @Composable
    fun ImportAndDiagnosticsPanel() {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(16.dp))
                .background(palette.bgPanel)
                .border(1.dp, palette.border, RoundedCornerShape(16.dp))
                .padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Text("IMPORT GLB / CLOUD DROPBOX & TEXT GENERATOR", color = palette.textPrimary, fontSize = 12.sp, fontWeight = FontWeight.Bold)
            Text("Current model: $avatarName", color = palette.textMuted, fontSize = 11.sp)
            if (importStatus.isNotBlank()) {
                Text(importStatus, color = palette.accent, fontSize = 11.sp)
            }
            DropboxMultiAccountCard(
                palette = palette,
                dropboxState = dropboxState,
                onUpdateDropboxState = ::updateDropboxState,
                currentGlbFile = importedFile,
                suggestedExportName = importedFile?.let(::suggestedGlbExportName) ?: "avatar_export.glb",
                controlsEnabled = controlsEnabled,
                onImportChooseApp = onImportChooseApp,
                onImportDocumentPicker = onImport,
                onShareGlbChooseApp = { file ->
                    shareAppFile(file, "application/octet-stream", "Upload / Send .GLB — Choose Dropbox or App")
                },
                onSaveGlbToCloudFolder = ::launchCloudFolderSavePicker,
                onSaveGlbToDownloads = { file ->
                    runCatching {
                        AvatarForgeEngine.saveGlbToDownloads(context, file, suggestedGlbExportName(file))
                    }.fold(
                        onSuccess = {
                            generationStatus = "Saved ${suggestedGlbExportName(file)} to Downloads/3D Mega Hub/"
                        },
                        onFailure = { err ->
                            generationStatus = "Save failed: ${err.message ?: err.javaClass.simpleName}"
                        }
                    )
                },
                onImportDropboxRemoteFile = onImportDropboxFile
            )
            if (avatarUri != null) {
                OutlinedButton(onClick = onRemove, enabled = controlsEnabled, modifier = Modifier.fillMaxWidth()) {
                    Text("Reset Model to Built-In Sample")
                }
            }
            OutlinedTextField(
                value = remoteGlbUrl,
                onValueChange = { remoteGlbUrl = it.take(4_096) },
                label = { Text("HTTPS / Dropbox / Google Drive .glb URL") },
                placeholder = { Text("https://www.dropbox.com/.../avatar.glb?dl=0") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth()
            )
            OutlinedButton(
                onClick = { onImportUrl(remoteGlbUrl) },
                enabled = controlsEnabled && remoteGlbUrl.isNotBlank(),
                modifier = Modifier.fillMaxWidth()
            ) {
                Text(if (isImporting) "Downloading GLB…" else "Download & Render URL")
            }
            if (importedFile != null && !GlbPreviewRouting.isAvatarForgeExport(fileSummary)) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(12.dp))
                        .background(palette.bgCard)
                        .border(1.dp, palette.accent.copy(alpha = 0.65f), RoundedCornerShape(12.dp))
                        .padding(10.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    val skinTag = if ((fileSummary?.skinCount ?: 0) > 0 || liveJointCount > 0) {
                        "Rigged (${maxOf(liveJointCount, 71)} joints · ${maxOf(fileSummary?.animationCount ?: 0, avatarClips.size)} clips)"
                    } else {
                        "Unrigged static mesh (0 joints — ready for A/T-pose auto-rigging)"
                    }
                    Text("ON-DEVICE HUMANOID AUTO-RIGGER", color = palette.textPrimary, fontSize = 11.sp, fontWeight = FontWeight.ExtraBold)
                    Text(skinTag, color = palette.textMuted, fontSize = 10.5.sp)
                    if (autoRigStatus.isNotBlank()) {
                        Text(autoRigStatus, color = palette.accent, fontSize = 10.5.sp)
                    }
                    Button(
                        onClick = ::triggerAutoRigImported,
                        enabled = engineHealth.usable && controlsEnabled,
                        colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
                        modifier = Modifier.fillMaxWidth()
                    ) {
                        Text(
                            if (isAutoRigging) "Auto-Rigging 71 Joints & 17 Clips…"
                            else "\u26A1 Auto-Rig Humanoid (A/T-Pose \u2192 71 Joints + 17 Clips)"
                        )
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        OutlinedButton(
                            onClick = {
                                runCatching {
                                    AvatarForgeEngine.saveGlbToDownloads(context, importedFile, importedFile.name)
                                }.fold(
                                    onSuccess = {
                                        autoRigStatus = "Saved ${importedFile.name} to Downloads/3D Mega Hub/"
                                    },
                                    onFailure = { err ->
                                        autoRigStatus = "Save failed: ${err.message ?: err.javaClass.simpleName}"
                                    }
                                )
                            },
                            enabled = controlsEnabled,
                            modifier = Modifier.weight(1f)
                        ) {
                            Text("Save to Downloads", fontSize = 11.sp)
                        }
                        OutlinedButton(
                            onClick = { dropboxExportTargetFile = importedFile },
                            enabled = controlsEnabled,
                            modifier = Modifier.weight(1f)
                        ) {
                            Text("Dropbox / Share .GLB", fontSize = 11.sp)
                        }
                    }
                }
            }
            if (importedFile != null && GlbPreviewRouting.mayOfferAnimationPreview(fileSummary)) {
                OutlinedButton(
                    onClick = {
                        useFilamentAnimationPreview = !useFilamentAnimationPreview
                        if (!useFilamentAnimationPreview) {
                            filamentPreviewView = null
                            animationCount = 0
                            animationPosition = 0f
                        }
                    },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text(if (useFilamentAnimationPreview) "Switch to AvatarForge GLES Studio" else "Open in glTF Viewer (Embedded Clips & MP4 Export)")
                }
            }
            Text("PROMPT-DRIVEN SYNTHESIS", color = palette.textPrimary, fontSize = 11.sp, fontWeight = FontWeight.Bold)
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                CreatorChip(
                    label = if (appearance.adultModeConfirmed) "18+ Adult Prompt Mode: ON" else "18+ Adult Prompt Mode: OFF",
                    selected = appearance.adultModeConfirmed,
                    enabled = controlsEnabled
                ) {
                    val nextAdult = !appearance.adultModeConfirmed
                    appearance = appearance.copy(
                        adultModeConfirmed = nextAdult,
                        outfit = if (!nextAdult && appearance.outfit == Outfit.NONE) Outfit.TSHIRT else appearance.outfit
                    )
                    creatorPrefs.edit().putString("last_studio_appearance", appearance.toJsonString()).apply()
                }
            }
            OutlinedTextField(
                value = generationPrompt,
                onValueChange = { generationPrompt = it.take(500) },
                label = { Text("Describe your character") },
                modifier = Modifier.fillMaxWidth(),
                minLines = 2
            )
            Button(
                onClick = {
                    generationJob = scope.launch {
                        generationStatus = "Generating from prompt…"
                        try {
                            pixelDiagnosticPath = null
                            val result = AvatarForgeEngine.generate(
                                context = context,
                                spec = AvatarSpec(
                                    prompt = generationPrompt.trim(),
                                    adultModeConfirmed = appearance.adultModeConfirmed
                                ),
                                prompt = generationPrompt.trim()
                            )
                            onGenerated(Uri.fromFile(result.file), result.file.name)
                            generationStatus = "Generated ${result.triangleCount} tris · ${result.jointCount} joints · ${result.glbBytes / 1024L} KiB GLB"
                        } catch (cancelled: CancellationException) {
                            generationStatus = "Cancelled."
                        } catch (failure: Exception) {
                            generationStatus = "Prompt generation failed: ${failure.message ?: failure.javaClass.simpleName}"
                        } finally {
                            generationJob = null
                        }
                    }
                },
                enabled = engineHealth.usable && !generating && !isImporting && generationPrompt.isNotBlank(),
                colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
                modifier = Modifier.fillMaxWidth()
            ) {
                Text(if (generating) "Generating…" else "Generate from Prompt")
            }
            Text("ENGINE TELEMETRY: $rendererStatus", color = palette.textMuted, fontSize = 10.sp)
            telemetryLines.take(4).forEach { line ->
                Text(line, color = palette.textMuted, fontSize = 9.5.sp, fontFamily = FontFamily.Monospace)
            }
            diagnosticScreenshot?.takeIf { it.isFile }?.let { screenshot ->
                OutlinedButton(
                    onClick = { shareAppFile(screenshot, "image/png", "Share diagnostic capture") },
                    modifier = Modifier.fillMaxWidth()
                ) { Text("Share Diagnostic Capture") }
            }
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(12.dp))
                    .background(palette.bgCard)
                    .border(1.dp, palette.border, RoundedCornerShape(12.dp))
                    .padding(10.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                Text(
                    "RENDER REPORTS & DOWNLOADS CLEANUP",
                    color = palette.textPrimary,
                    fontSize = 10.5.sp,
                    fontWeight = FontWeight.Bold
                )
                Text(
                    if (exportReportsToDownloads)
                        "Opt-in enabled: saving reports inside Downloads/${DiagnosticDownloads.DIRECTORY_NAME}/ (auto-expires after 24h)."
                    else
                        "Downloads stays clean: render reports are NOT saved to Downloads and old reports auto-delete on launch.",
                    color = palette.textMuted,
                    fontSize = 10.sp
                )
                Row(
                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    CreatorChip(
                        label = "Auto-Delete / Keep Downloads Clean",
                        selected = !exportReportsToDownloads,
                        enabled = controlsEnabled
                    ) {
                        exportReportsToDownloads = false
                        scope.launch {
                            val removed = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                                DiagnosticDownloads.setUserDownloadsExportEnabled(context, false)
                                DiagnosticDownloads.deleteAllReports(context)
                            }
                            diagnosticScreenshot = null
                            reportsCleanupStatus = "Downloads export OFF · Deleted $removed saved report file(s)."
                        }
                    }
                    CreatorChip(
                        label = "Save to Downloads/${DiagnosticDownloads.DIRECTORY_NAME}/",
                        selected = exportReportsToDownloads,
                        enabled = controlsEnabled
                    ) {
                        exportReportsToDownloads = true
                        DiagnosticDownloads.setUserDownloadsExportEnabled(context, true)
                        reportsCleanupStatus = "Saving future reports inside Downloads/${DiagnosticDownloads.DIRECTORY_NAME}/."
                    }
                }
                OutlinedButton(
                    onClick = {
                        scope.launch {
                            val removed = kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) {
                                DiagnosticDownloads.deleteAllReports(context)
                            }
                            diagnosticScreenshot = null
                            reportsCleanupStatus = if (removed > 0) {
                                "Deleted $removed report file(s) from Downloads/${DiagnosticDownloads.DIRECTORY_NAME}/ and app cache."
                            } else {
                                "No app-owned render reports left to delete. (Tip: to wipe older builds' reports in one go, open My Files → Internal storage → Download → delete folder \"3D Mega Hub Diagnostics\".)"
                            }
                        }
                    },
                    enabled = controlsEnabled,
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text("Delete All Diagnostic Reports", fontSize = 11.sp)
                }
                if (reportsCleanupStatus.isNotBlank()) {
                    Text(reportsCleanupStatus, color = palette.accent, fontSize = 10.sp)
                }
            }
        }
    }

    @Composable
    fun PresetsGalleryGrid() {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(16.dp))
                .background(palette.bgPanel)
                .border(1.dp, palette.border, RoundedCornerShape(16.dp))
                .padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Text("IDENTITY ARCHETYPES", color = palette.textPrimary, fontSize = 12.sp, fontWeight = FontWeight.Bold, modifier = Modifier.weight(1f))
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(palette.bgCard)
                        .border(1.dp, palette.accent, RoundedCornerShape(8.dp))
                        .clickable(enabled = controlsEnabled, onClick = ::saveCurrentAsNewPreset)
                        .padding(horizontal = 10.dp, vertical = 5.dp)
                ) {
                    Text("+ NEW PRESET", color = palette.textPrimary, fontSize = 10.sp, fontWeight = FontWeight.Bold)
                }
            }
            allPresets.chunked(2).forEach { pair ->
                Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    pair.forEach { preset ->
                        val selected = preset.id == activePresetId
                        val badgeColor = hexToComposeColor(preset.badgeHex, palette.accent)
                        Column(
                            modifier = Modifier
                                .weight(1f)
                                .clip(RoundedCornerShape(12.dp))
                                .background(if (selected) badgeColor.copy(alpha = 0.16f) else palette.bgCard)
                                .border(if (selected) 1.8.dp else 1.dp, if (selected) badgeColor else palette.border, RoundedCornerShape(12.dp))
                                .clickable(enabled = controlsEnabled) {
                                    updateAppearance(preset.selection, presetId = preset.id)
                                }
                                .padding(10.dp),
                            verticalArrangement = Arrangement.spacedBy(4.dp)
                        ) {
                            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                Box(Modifier.size(10.dp).clip(RoundedCornerShape(3.dp)).background(badgeColor))
                                Text(preset.title, color = palette.textPrimary, fontSize = 12.sp, fontWeight = FontWeight.Bold, maxLines = 1)
                            }
                            Text(preset.subtitle, color = palette.textMuted, fontSize = 10.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            Text("ID: ${preset.selection.avatarId()}", color = badgeColor, fontSize = 9.sp, fontFamily = FontFamily.Monospace)
                        }
                    }
                    if (pair.size == 1) Spacer(Modifier.weight(1f))
                }
            }
        }
    }

    MaterialTheme(colorScheme = CreatorColoursDark) {
        CompositionLocalProvider(LocalContentColor provides palette.textPrimary) {
            if (isLandscape) {
                /* ============================================================================
                 * LANDSCAPE MODE: FULL-BLEED 4-ZONE "AVATAR DESIGN" STUDIO COCKPIT
                 * ============================================================================ */
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .background(Brush.verticalGradient(listOf(Color(0xFF120B22), palette.bgDeep)))
                        .padding(horizontal = 8.dp, vertical = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    StudioTopHeaderBar(
                        activeTab = topTab,
                        onSelectTab = { topTab = it },
                        isLandscape = true,
                        canUndo = undoStack.isNotEmpty(),
                        canRedo = redoStack.isNotEmpty(),
                        onUndo = ::handleUndo,
                        onRedo = ::handleRedo,
                        flatShading = flatShading,
                        onToggleFlatShading = {
                            flatShading = !flatShading
                            avatarView?.setFlatShading(flatShading)
                        },
                        showSkeleton = showSkeleton,
                        onToggleSkeleton = {
                            showSkeleton = !showSkeleton
                            avatarView?.setSkeletonVisible(showSkeleton)
                        },
                        onCaptureSnapshot = ::capturePhoto,
                        onNavigateHub = onNavigateHub,
                        palette = palette
                    )

                    if (isDebuggable) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.End
                        ) {
                            Text(
                                text = if (generating) "Diagnostic running…" else "Run generated-avatar GLES diagnostic",
                                color = palette.textMuted,
                                fontSize = 9.sp,
                                modifier = Modifier
                                    .clip(RoundedCornerShape(6.dp))
                                    .background(palette.bgPanel)
                                    .border(1.dp, palette.border, RoundedCornerShape(6.dp))
                                    .clickable(enabled = engineHealth.usable && !generating && !isImporting) { triggerDiagnosticRun() }
                                    .padding(horizontal = 8.dp, vertical = 3.dp)
                            )
                        }
                    }

                    // 4-Column Main Studio Workspace
                    Row(
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        // Col 1: Vertical 10-Category Icon Rail
                        StudioVerticalCategoryRail(
                            selected = category,
                            palette = palette,
                            onSelect = {
                                category = it
                                topTab = StudioTopTab.BUILDER
                            }
                        )

                        // Col 2: Presets Portrait Strip + "+ NEW PRESET"
                        StudioPresetsColumn(
                            presets = allPresets,
                            activePresetId = activePresetId,
                            palette = palette,
                            enabled = controlsEnabled,
                            onSelectPreset = { preset ->
                                updateAppearance(preset.selection, presetId = preset.id)
                            },
                            onSaveNewPreset = ::saveCurrentAsNewPreset
                        )

                        // Col 3: Center 3D Viewport + Bottom Contextual HSV/Add-Ons Deck
                        Column(
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            verticalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            when (topTab) {
                                StudioTopTab.BUILDER -> {
                                    StudioViewportStage(modifier = Modifier.weight(1f).fillMaxWidth())

                                    if (useFilamentAnimationPreview && animationNames.isNotEmpty()) {
                                        Row(
                                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                            horizontalArrangement = Arrangement.spacedBy(8.dp)
                                        ) {
                                            animationNames.forEachIndexed { idx, name ->
                                                AccessibleClipChip(name, selectedAnimation == idx, palette) {
                                                    filamentPreviewView?.selectAnimation(idx)
                                                }
                                            }
                                        }
                                    }

                                    // Bottom Contextual Studio Deck (Hair/HSV Wheel + Details & Add-Ons)
                                    Row(
                                        modifier = Modifier
                                            .fillMaxWidth()
                                            .height(148.dp)
                                            .clip(RoundedCornerShape(14.dp))
                                            .background(palette.bgPanel)
                                            .border(1.dp, palette.border, RoundedCornerShape(14.dp))
                                            .padding(8.dp),
                                        horizontalArrangement = Arrangement.spacedBy(10.dp)
                                    ) {
                                        if (category == CreatorCategory.HAIR) {
                                            // Exact 3-part bottom deck from mockup: Hair Grid + HSV Rainbow Wheel + Details & Add-Ons!
                                            Column(
                                                modifier = Modifier.weight(1.25f).fillMaxHeight().verticalScroll(rememberScrollState()),
                                                verticalArrangement = Arrangement.spacedBy(6.dp)
                                            ) {
                                                ActiveCategoryControlsContent(compactDeck = true)
                                            }
                                            StudioHsvColorWheel(
                                                currentHex = appearance.customHairHex ?: "9D4EDD",
                                                recentHexes = recentHexes,
                                                palette = palette,
                                                enabled = controlsEnabled,
                                                compact = true
                                            ) { hex ->
                                                pushRecentHex(hex)
                                                updateAppearance(appearance.copy(customHairHex = hex))
                                            }
                                            Column(
                                                modifier = Modifier.weight(0.95f).fillMaxHeight(),
                                                verticalArrangement = Arrangement.spacedBy(5.dp)
                                            ) {
                                                Text(
                                                    "DETAILS & ADD-ONS",
                                                    color = palette.textMuted,
                                                    fontSize = 9.sp,
                                                    fontWeight = FontWeight.Bold,
                                                    letterSpacing = 0.7.sp
                                                )
                                                DetailsAddOnsRow(appearance, palette, controlsEnabled) { updateAppearance(it) }
                                            }
                                        } else {
                                            Column(
                                                modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState()),
                                                verticalArrangement = Arrangement.spacedBy(6.dp)
                                            ) {
                                                ActiveCategoryControlsContent(compactDeck = true)
                                            }
                                        }
                                    }
                                }
                                StudioTopTab.PRESETS -> {
                                    Box(modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState())) {
                                        PresetsGalleryGrid()
                                    }
                                }
                                StudioTopTab.IMPORT -> {
                                    Box(modifier = Modifier.fillMaxSize().verticalScroll(rememberScrollState())) {
                                        ImportAndDiagnosticsPanel()
                                    }
                                }
                            }
                        }

                        // Col 4: Right-Side APPEARANCE Inspector
                        StudioAppearanceInspector(
                            selection = appearance,
                            palette = palette,
                            enabled = controlsEnabled,
                            selectedCameraPreset = selectedCameraPreset,
                            onSelectCameraPreset = { preset ->
                                faceCameraFocused = preset == CameraPreset.PORTRAIT
                                selectedCameraPreset = preset
                                avatarView?.setCameraPreset(preset)
                            },
                            onJumpCategory = {
                                category = it
                                topTab = StudioTopTab.BUILDER
                            },
                            onChange = { updateAppearance(it) },
                            modifier = Modifier
                                .width(226.dp)
                                .fillMaxHeight()
                                .verticalScroll(rememberScrollState())
                        )
                    }

                    // Studio Footer Bar: AVATAR ID | Status | LOAD OUTFIT | RENDER / SAVE AVATAR
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(12.dp))
                            .background(palette.bgPanel)
                            .border(1.dp, palette.border, RoundedCornerShape(12.dp))
                            .padding(horizontal = 10.dp, vertical = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Row(
                            modifier = Modifier
                                .clip(RoundedCornerShape(8.dp))
                                .background(palette.bgCard)
                                .border(1.dp, palette.border, RoundedCornerShape(8.dp))
                                .clickable(onClick = ::copyAvatarIdToClipboard)
                                .padding(horizontal = 10.dp, vertical = 6.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            Text(
                                "AVATAR ID: ${appearance.avatarId()}",
                                color = palette.textMuted,
                                fontSize = 10.sp,
                                fontFamily = FontFamily.Monospace
                            )
                            Text("\u2398", color = palette.accent, fontSize = 12.sp)
                        }

                        Text(
                            generationStatus,
                            color = palette.textMuted,
                            fontSize = 10.sp,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f)
                        )

                        if (generating) {
                            Box(
                                modifier = Modifier
                                    .clip(RoundedCornerShape(9.dp))
                                    .background(palette.bgCard)
                                    .border(1.dp, palette.border, RoundedCornerShape(9.dp))
                                    .clickable { generationJob?.cancel() }
                                    .padding(horizontal = 12.dp, vertical = 7.dp)
                            ) {
                                Text("CANCEL", color = Color(0xFFFF8A80), fontSize = 10.sp, fontWeight = FontWeight.Bold)
                            }
                        }

                        // LOAD OUTFIT (.GLB)
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(9.dp))
                                .background(palette.bgCard)
                                .border(1.dp, palette.border, RoundedCornerShape(9.dp))
                                .clickable(enabled = controlsEnabled, onClick = onImport)
                                .padding(horizontal = 14.dp, vertical = 7.dp)
                        ) {
                            Text("LOAD OUTFIT", color = palette.textPrimary, fontSize = 10.5.sp, fontWeight = FontWeight.Bold)
                        }

                        if (importedFile != null) {
                            Box(
                                modifier = Modifier
                                    .clip(RoundedCornerShape(9.dp))
                                    .background(palette.bgCard)
                                    .border(1.dp, palette.accent.copy(alpha = 0.65f), RoundedCornerShape(9.dp))
                                    .clickable(enabled = controlsEnabled) {
                                        dropboxExportTargetFile = importedFile
                                    }
                                    .padding(horizontal = 12.dp, vertical = 7.dp)
                            ) {
                                Text("DROPBOX / .GLB", color = palette.textPrimary, fontSize = 10.5.sp, fontWeight = FontWeight.Bold)
                            }
                        }

                        // Primary Neon-Violet SAVE / RENDER AVATAR Button
                        val needsRender = importedFile == null || lastRenderedSelection != appearance
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(9.dp))
                                .background(Brush.horizontalGradient(listOf(palette.accent, palette.accentDeep)))
                                .clickable(enabled = engineHealth.usable && controlsEnabled) {
                                    if (needsRender) {
                                        triggerGenerateAvatar(appearance)
                                    } else if (importedFile != null) {
                                        dropboxExportTargetFile = importedFile
                                    }
                                }
                                .padding(horizontal = 18.dp, vertical = 7.dp)
                        ) {
                            Text(
                                text = when {
                                    generating -> "RENDERING…"
                                    needsRender -> "SAVE & RENDER AVATAR"
                                    else -> "SAVE AVATAR"
                                },
                                color = Color.White,
                                fontSize = 11.sp,
                                fontWeight = FontWeight.ExtraBold,
                                letterSpacing = 0.6.sp
                            )
                        }
                    }
                }
            } else {
                /* ============================================================================
                 * UPRIGHT PORTRAIT MODE: BALANCED 3D STAGE + SPACIOUS BUILDER DRAWER
                 * ============================================================================ */
                val portraitStageHeight = if (tallPortraitViewport) {
                    380.dp
                } else {
                    (configuration.screenHeightDp * 0.37f).dp.coerceIn(248.dp, 304.dp)
                }
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(20.dp))
                        .background(Brush.verticalGradient(listOf(Color(0xFF130C24), palette.bgDeep)))
                        .border(1.dp, palette.border, RoundedCornerShape(20.dp))
                        .padding(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    StudioTopHeaderBar(
                        activeTab = topTab,
                        onSelectTab = { topTab = it },
                        isLandscape = false,
                        canUndo = undoStack.isNotEmpty(),
                        canRedo = redoStack.isNotEmpty(),
                        onUndo = ::handleUndo,
                        onRedo = ::handleRedo,
                        flatShading = flatShading,
                        onToggleFlatShading = {
                            flatShading = !flatShading
                            avatarView?.setFlatShading(flatShading)
                        },
                        showSkeleton = showSkeleton,
                        onToggleSkeleton = {
                            showSkeleton = !showSkeleton
                            avatarView?.setSkeletonVisible(showSkeleton)
                        },
                        onCaptureSnapshot = ::capturePhoto,
                        onNavigateHub = onNavigateHub,
                        palette = palette
                    )

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text(
                            text = if (tallPortraitViewport) "Stage: Tall ▾" else "Stage: Balanced ▴",
                            color = palette.textMuted,
                            fontSize = 9.sp,
                            modifier = Modifier
                                .clip(RoundedCornerShape(6.dp))
                                .background(palette.bgPanel)
                                .border(1.dp, palette.border, RoundedCornerShape(6.dp))
                                .clickable { tallPortraitViewport = !tallPortraitViewport }
                                .padding(horizontal = 8.dp, vertical = 3.dp)
                        )
                        if (isDebuggable) {
                            Text(
                                text = if (generating) "Diagnostic running…" else "Run generated-avatar GLES diagnostic",
                                color = palette.textMuted,
                                fontSize = 9.sp,
                                modifier = Modifier
                                    .clip(RoundedCornerShape(6.dp))
                                    .background(palette.bgPanel)
                                    .border(1.dp, palette.border, RoundedCornerShape(6.dp))
                                    .clickable(enabled = engineHealth.usable && !generating && !isImporting) {
                                        triggerDiagnosticRun()
                                    }
                                    .padding(horizontal = 8.dp, vertical = 3.dp)
                            )
                        }
                    }

                    // Clean 3D Stage (balanced height so active Builder / Booth / Pose controls stay uncrushed)
                    StudioViewportStage(modifier = Modifier.fillMaxWidth().height(portraitStageHeight))

                    // Accessible clip strip for imported glTF files (height >= 50dp for GlbClipPreviewTest)
                    if (useFilamentAnimationPreview && animationNames.isNotEmpty()) {
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            animationNames.forEachIndexed { index, name ->
                                AccessibleClipChip(name, selectedAnimation == index, palette) {
                                    filamentPreviewView?.selectAnimation(index)
                                }
                            }
                        }
                    } else if (avatarClips.isNotEmpty() && !useFilamentAnimationPreview) {
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            CreatorChip("Stand", avatarClip == AvatarForgeSurfaceView.NO_ANIMATION) {
                                playAvatarClip(AvatarForgeSurfaceView.NO_ANIMATION)
                            }
                            avatarClips.forEach { clip ->
                                CreatorChip(CreatorLabels.animation(clip.name), avatarClip == clip.index) {
                                    playAvatarClip(clip.index)
                                }
                            }
                        }
                    } else if (isStaticImportedMesh && !generating) {
                        Box(
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(42.dp)
                                .clip(RoundedCornerShape(12.dp))
                                .background(Brush.horizontalGradient(listOf(palette.accent.copy(alpha = 0.28f), palette.accentDeep.copy(alpha = 0.34f))))
                                .border(1.dp, palette.accent, RoundedCornerShape(12.dp))
                                .clickable(enabled = engineHealth.usable && controlsEnabled) {
                                    triggerAutoRigImported()
                                }
                                .padding(horizontal = 12.dp),
                            contentAlignment = Alignment.Center
                        ) {
                            Text(
                                "\u26A1 Static Mesh Detected · Tap to Auto-Rig (71 Joints + 17 Clips)",
                                color = palette.textPrimary,
                                fontSize = 11.5.sp,
                                fontWeight = FontWeight.ExtraBold
                            )
                        }
                    }

                    when (topTab) {
                        StudioTopTab.BUILDER -> {
                            StudioHorizontalCategoryStrip(
                                selected = category,
                                palette = palette,
                                onSelect = { category = it }
                            )

                            Column(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clip(RoundedCornerShape(18.dp))
                                    .background(palette.bgPanel)
                                    .border(1.dp, palette.border, RoundedCornerShape(18.dp))
                                    .padding(12.dp),
                                verticalArrangement = Arrangement.spacedBy(10.dp)
                            ) {
                                ActiveCategoryControlsContent(compactDeck = false)
                            }
                        }
                        StudioTopTab.PRESETS -> PresetsGalleryGrid()
                        StudioTopTab.IMPORT -> ImportAndDiagnosticsPanel()
                    }

                    // Clean Primary Neon-Violet Action Button + Compact Footer (minimal upright clutter)
                    val needsRender = importedFile == null || lastRenderedSelection != appearance
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Box(
                            modifier = Modifier
                                .weight(1f)
                                .height(50.dp)
                                .clip(RoundedCornerShape(14.dp))
                                .background(Brush.horizontalGradient(listOf(palette.accent, palette.accentDeep)))
                                .clickable(enabled = engineHealth.usable && controlsEnabled) {
                                    triggerGenerateAvatar(appearance)
                                },
                            contentAlignment = Alignment.Center
                        ) {
                            Text(
                                text = if (generating) "RENDERING 3D AVATAR…" else if (needsRender) "CREATE / RENDER AVATAR  \u2192" else "RE-RENDER AVATAR",
                                color = Color.White,
                                fontWeight = FontWeight.ExtraBold,
                                fontSize = 14.sp,
                                letterSpacing = 0.6.sp
                            )
                        }
                        if (importedFile != null) {
                            Box(
                                modifier = Modifier
                                    .height(50.dp)
                                    .clip(RoundedCornerShape(14.dp))
                                    .background(palette.bgPanel)
                                    .border(1.dp, palette.accent, RoundedCornerShape(14.dp))
                                    .clickable(enabled = controlsEnabled) {
                                        dropboxExportTargetFile = importedFile
                                    }
                                    .padding(horizontal = 14.dp),
                                contentAlignment = Alignment.Center
                            ) {
                                Text("SAVE / DROPBOX", color = palette.textPrimary, fontSize = 11.5.sp, fontWeight = FontWeight.Bold)
                            }
                        }
                    }

                    if (generating) {
                        OutlinedButton(onClick = { generationJob?.cancel() }, modifier = Modifier.fillMaxWidth()) {
                            Text("Cancel Generation")
                        }
                    }

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Text(
                            "ID: ${appearance.avatarId()}  \u2398",
                            color = palette.accent,
                            fontSize = 10.sp,
                            fontFamily = FontFamily.Monospace,
                            modifier = Modifier.clickable(onClick = ::copyAvatarIdToClipboard)
                        )
                        Text(
                            "Rotate phone sideways for full studio cockpit",
                            color = palette.textMuted,
                            fontSize = 10.sp
                        )
                    }
                    Text(generationStatus, color = palette.textMuted, fontSize = 11.sp)
                    if (!engineHealth.usable) {
                        Text(
                            "UNAVAILABLE: ${engineHealth.problem ?: "native engine health check failed"}",
                            color = MaterialTheme.colorScheme.error,
                            fontSize = 11.sp
                        )
                    }
                }
            }

            dropboxExportTargetFile?.takeIf { it.isFile }?.let { exportFile ->
                ChooseDropboxExportDialog(
                    palette = palette,
                    file = exportFile,
                    suggestedFileName = suggestedGlbExportName(exportFile),
                    dropboxState = dropboxState,
                    onUpdateDropboxState = ::updateDropboxState,
                    onDismiss = { dropboxExportTargetFile = null },
                    onShareToChosenApp = { target ->
                        shareAppFile(target, "application/octet-stream", "Upload / Send .GLB — Choose Dropbox or App")
                    },
                    onSaveToCloudFolder = ::launchCloudFolderSavePicker,
                    onSaveToDownloads = { target ->
                        runCatching {
                            AvatarForgeEngine.saveGlbToDownloads(context, target, suggestedGlbExportName(target))
                        }.fold(
                            onSuccess = {
                                generationStatus = "Saved ${suggestedGlbExportName(target)} to Downloads/3D Mega Hub/"
                            },
                            onFailure = { err ->
                                generationStatus = "Save failed: ${err.message ?: err.javaClass.simpleName}"
                            }
                        )
                    },
                    onOpenFullCloudConfig = {
                        topTab = StudioTopTab.IMPORT
                    }
                )
            }
        }
    }
}

@Composable
private fun MotionAndVideoPanel(
    useFilamentAnimationPreview: Boolean,
    animationCount: Int,
    selectedAnimation: Int,
    animationNames: List<String>,
    animationDuration: Float,
    animationPosition: Float,
    animationPlaying: Boolean,
    animationLoop: Boolean,
    animationSpeed: Float,
    filamentPreviewView: FilamentPreviewView?,
    onSeekPosition: (Float) -> Unit,
    onToggleFilamentLoop: () -> Unit,
    onSetFilamentSpeed: (Float) -> Unit,
    mp4Turntable: Boolean,
    onToggleMp4Turntable: () -> Unit,
    mp4Exporting: Boolean,
    mp4Progress: Float,
    mp4Status: String,
    lastExportedMp4: File?,
    onExportMp4: () -> Unit,
    onShareMp4: (File) -> Unit,
    avatarLibrary: AnimationLibrary,
    avatarClips: List<AvatarForgeSurfaceView.AnimationClip>,
    avatarPlaybackState: AnimationPlaybackState,
    animSearchQuery: String,
    onAnimSearchQuery: (String) -> Unit,
    selectedAnimCategory: AnimationCategory?,
    onSelectAnimCategory: (AnimationCategory?) -> Unit,
    avatarClip: Int,
    onPlayAvatarClip: (Int) -> Unit,
    overlayClip: Int,
    onSelectOverlay: (Int) -> Unit,
    avatarPaused: Boolean,
    onTogglePause: () -> Unit,
    onStopAvatar: () -> Unit,
    avatarLoop: Boolean,
    onToggleAvatarLoop: () -> Unit,
    avatarSpeed: Float,
    onSetAvatarSpeed: (Float) -> Unit,
    onSeekAvatar: (Float) -> Unit = {},
    onLaunchMotionPicker: () -> Unit,
    remoteMotionUrl: String = "",
    onRemoteMotionUrlChange: (String) -> Unit = {},
    isImportingMotion: Boolean = false,
    onImportMotionUrl: () -> Unit = {},
    motionImportStatus: String,
    controlsEnabled: Boolean,
    importedFile: File?,
    canAutoRig: Boolean = false,
    isAutoRigging: Boolean = false,
    onAutoRig: () -> Unit = {}
) {
    val canRetargetMotions = importedFile != null || !avatarLibrary.isEmpty()
    if (useFilamentAnimationPreview) {
        if (animationCount > 0) {
            Text(
                "Embedded Clips · ${selectedAnimation + 1}/$animationCount · " +
                    "${animationNames.getOrNull(selectedAnimation) ?: "Clip ${selectedAnimation + 1}"} · " +
                    "${"%.2f".format(animationDuration)} s",
                fontSize = 11.sp
            )
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                OutlinedButton(
                    onClick = { filamentPreviewView?.selectAnimation((selectedAnimation - 1).coerceAtLeast(0)) },
                    enabled = selectedAnimation > 0 && !mp4Exporting
                ) { Text("Previous") }
                Button(
                    onClick = { filamentPreviewView?.setAnimationPlaying(!animationPlaying) },
                    enabled = !mp4Exporting
                ) { Text(if (animationPlaying) "Pause" else "Play") }
                OutlinedButton(
                    onClick = { filamentPreviewView?.stopAnimation() },
                    enabled = !mp4Exporting
                ) { Text("Stop / reset") }
                OutlinedButton(
                    onClick = { filamentPreviewView?.selectAnimation((selectedAnimation + 1).coerceAtMost(animationCount - 1)) },
                    enabled = selectedAnimation < animationCount - 1 && !mp4Exporting
                ) { Text("Next") }
            }
            if (animationDuration > 0f) {
                Slider(
                    value = animationPosition.coerceIn(0f, animationDuration),
                    onValueChange = onSeekPosition,
                    valueRange = 0f..animationDuration,
                    enabled = !mp4Exporting
                )
            }
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                CreatorChip(if (animationLoop) "Loop: on" else "Loop: off", animationLoop, onClick = onToggleFilamentLoop)
                listOf(0.5f, 1.0f, 1.5f, 2.0f).forEach { speed ->
                    CreatorChip("${speed}x", animationSpeed == speed) { onSetFilamentSpeed(speed) }
                }
            }
        } else if (canAutoRig) {
            Text(
                "Static multi-material humanoid mesh (0 embedded animations). Auto-rig on-device to bind 71 joints + 17 animations while keeping every texture.",
                fontSize = 11.sp
            )
            Button(
                onClick = onAutoRig,
                enabled = controlsEnabled,
                modifier = Modifier.fillMaxWidth()
            ) {
                Text(if (isAutoRigging) "Auto-Rigging 71 Joints…" else "\u26A1 Auto-Rig Humanoid (71 Joints + 17 Clips)")
            }
        }
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            CreatorChip(if (mp4Turntable) "360° Turntable: on" else "Turntable: off", mp4Turntable, onClick = onToggleMp4Turntable)
            Button(onClick = onExportMp4, enabled = filamentPreviewView != null && !mp4Exporting) {
                Text(if (mp4Exporting) "Exporting ${(mp4Progress * 100f).roundToInt()}%…" else "Export MP4 Video")
            }
            lastExportedMp4?.takeIf { it.isFile }?.let { mp4File ->
                OutlinedButton(onClick = { onShareMp4(mp4File) }) { Text("Share MP4") }
            }
        }
        if (mp4Status.isNotBlank()) Text(mp4Status, fontSize = 11.sp)
    } else if (!avatarLibrary.isEmpty()) {
        val filteredEntries = remember(avatarLibrary, animSearchQuery, selectedAnimCategory) {
            avatarLibrary.search(animSearchQuery, category = selectedAnimCategory)
        }
        Text(
            "${avatarLibrary.size} animations · ${avatarPlaybackState.layers} layer(s) · ${"%.1f".format(avatarPlaybackState.timeSeconds)} s",
            fontSize = 11.sp
        )
        if (avatarLibrary.categories.size > 1) {
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                CreatorChip("All", selectedAnimCategory == null) { onSelectAnimCategory(null) }
                avatarLibrary.categories.forEach { cat ->
                    CreatorChip(cat.label, selectedAnimCategory == cat) {
                        onSelectAnimCategory(if (selectedAnimCategory == cat) null else cat)
                    }
                }
            }
        }
        OutlinedTextField(
            value = animSearchQuery,
            onValueChange = onAnimSearchQuery,
            label = { Text("Search animations") },
            singleLine = true,
            modifier = Modifier.fillMaxWidth()
        )
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            CreatorChip("Stand", avatarClip == AvatarForgeSurfaceView.NO_ANIMATION) {
                onPlayAvatarClip(AvatarForgeSurfaceView.NO_ANIMATION)
            }
            filteredEntries.forEach { entry ->
                val badge = if (entry.imported) " ★" else ""
                CreatorChip("${entry.label}$badge · ${"%.1f".format(entry.durationSeconds)} s", avatarClip == entry.index) {
                    onPlayAvatarClip(entry.index)
                }
            }
        }
        val gestureEntries = remember(avatarLibrary) {
            avatarLibrary.inCategory(AnimationCategory.GESTURE).ifEmpty { avatarLibrary.entries.take(4) }
        }
        if (gestureEntries.isNotEmpty()) {
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                CreatorChip("Overlay: None", overlayClip == AvatarForgeSurfaceView.NO_ANIMATION) {
                    onSelectOverlay(AvatarForgeSurfaceView.NO_ANIMATION)
                }
                gestureEntries.forEach { entry ->
                    CreatorChip(entry.label, overlayClip == entry.index) { onSelectOverlay(entry.index) }
                }
            }
        }
        val activeEntry = remember(avatarLibrary, avatarClip) {
            avatarLibrary.entries.firstOrNull { it.index == avatarClip }
        }
        val activeDuration = activeEntry?.durationSeconds ?: 0f
        if (avatarClip != AvatarForgeSurfaceView.NO_ANIMATION && activeDuration > 0.05f) {
            val wrappedTime = ((avatarPlaybackState.timeSeconds % activeDuration) + activeDuration) % activeDuration
            Text(
                "Seek · ${activeEntry?.label ?: "Clip"} · ${"%.2f".format(wrappedTime)} / ${"%.2f".format(activeDuration)} s",
                fontSize = 10.5.sp
            )
            Slider(
                value = wrappedTime.coerceIn(0f, activeDuration),
                onValueChange = { sec -> onSeekAvatar(sec.coerceIn(0f, activeDuration)) },
                valueRange = 0f..activeDuration,
                enabled = controlsEnabled && !mp4Exporting
            )
        }
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Button(onClick = onTogglePause) {
                Text(if (avatarClip != AvatarForgeSurfaceView.NO_ANIMATION && !avatarPaused) "Pause" else "Play")
            }
            OutlinedButton(onClick = onStopAvatar) { Text("Stop") }
            CreatorChip(if (avatarLoop) "Loop: on" else "Loop: off", avatarLoop, onClick = onToggleAvatarLoop)
            listOf(0.5f, 1.0f, 1.5f, 2.0f).forEach { speed ->
                CreatorChip("${speed}x", avatarSpeed == speed) { onSetAvatarSpeed(speed) }
            }
        }
    } else {
        Text(
            if (importedFile == null) {
                "Tap CREATE / RENDER AVATAR first to unlock built-in 71-joint animations, ARKit expressions, and motion retargeting."
            } else if (canAutoRig) {
                "Static humanoid mesh detected (0 joints). Tap below to fit the 71-joint skeleton and bake all 17 animations offline."
            } else {
                "No GLES skeletal animations on this model. Open the glTF viewer under IMPORT if it carries embedded clips."
            },
            fontSize = 11.sp
        )
        if (importedFile != null && canAutoRig) {
            Button(
                onClick = onAutoRig,
                enabled = controlsEnabled,
                modifier = Modifier.fillMaxWidth()
            ) {
                Text(if (isAutoRigging) "Auto-Rigging 71 Joints…" else "\u26A1 Auto-Rig Humanoid (A/T-Pose \u2192 71 Joints + 17 Clips)")
            }
        }
    }

    if (canRetargetMotions) {
        Text(
            "Retarget Motion Pack (.glb / Mixamo / Multi-Figure Showcase)",
            fontSize = 11.5.sp,
            fontWeight = FontWeight.Bold
        )
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            OutlinedButton(onClick = onLaunchMotionPicker, enabled = controlsEnabled) {
                Text(if (isImportingMotion) "Retargeting…" else "Import Motion .GLB")
            }
            OutlinedButton(
                onClick = onImportMotionUrl,
                enabled = controlsEnabled && remoteMotionUrl.isNotBlank()
            ) {
                Text(if (isImportingMotion) "Downloading…" else "Apply Motion URL")
            }
        }
        OutlinedTextField(
            value = remoteMotionUrl,
            onValueChange = onRemoteMotionUrlChange,
            label = { Text("Dropbox / HTTPS Motion .glb URL") },
            placeholder = { Text("https://www.dropbox.com/.../14_anims.glb?dl=0") },
            singleLine = true,
            modifier = Modifier.fillMaxWidth()
        )
        if (motionImportStatus.isNotBlank()) Text(motionImportStatus, fontSize = 11.sp)
    }
}

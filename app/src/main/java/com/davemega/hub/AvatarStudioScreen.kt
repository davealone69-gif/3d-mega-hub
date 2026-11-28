package com.davemega.hub

import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilterChip
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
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
import com.davemega.hub.avatarforge.EvidenceIdentity
import com.davemega.hub.avatarforge.HairStyle
import com.davemega.hub.avatarforge.LightingPreset
import com.davemega.hub.avatarforge.Outfit
import com.davemega.hub.avatarforge.Sex
import com.davemega.hub.avatarforge.animation.AnimationCategory
import com.davemega.hub.avatarforge.animation.AnimationLibrary
import com.davemega.hub.avatarforge.animation.AnimationPlaybackState
import com.davemega.hub.avatarforge.animation.ExpressionPreset
import com.davemega.hub.avatarforge.animation.ExpressionPresets
import com.davemega.hub.avatarforge.animation.JointMask
import com.davemega.hub.export.AvatarMp4Exporter
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * Unified AvatarForge Studio & Creator screen.
 *
 * Combines:
 *  - Dark/light "Create Your Avatar" stage + 8-category CreatorRail + 54 preset photo cards;
 *  - MetaHuman-grade GLES 3.1 viewport controls (camera framing presets, FaceRig camera focus,
 *    6 studio HDR lighting presets + key-light rotation, tap-to-inspect region picking, skeleton &
 *    clay shading, turntable, live micro-life, lossless HD PNG snapshot);
 *  - GPU 54-kernel ARKit live facial expression presets + natural BlinkController;
 *  - Categorised, searchable AnimationLibrary with smooth crossfading, upper-body overlay blending,
 *    and external humanoid GLB motion retargeting (`nativeImportMotions`);
 *  - Safe GlbPreviewRouting + hardware H.264 MP4 turntable/animation video export (`AvatarMp4Exporter`).
 */
@Composable
fun AvatarStudioScreen(
    avatarUri: Uri?,
    avatarName: String,
    onImport: () -> Unit,
    onImportUrl: (String) -> Unit = {},
    onRemove: () -> Unit,
    onGenerated: (Uri, String) -> Unit,
    isImporting: Boolean = false,
    importStatus: String = ""
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val engineHealth = remember { AvatarForgeEngine.health() }
    val isDebuggable = remember { (context.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0 }
    var pixelDiagnosticPath by remember { mutableStateOf<String?>(null) }
    var diagnosticScreenshot by remember { mutableStateOf<File?>(null) }
    var remoteGlbUrl by remember { mutableStateOf("") }
    var generationPrompt by remember {
        mutableStateOf("Adult woman, athletic build, 175 cm tall, medium dark hair, black t-shirt and jeans")
    }
    var generationStatus by remember { mutableStateOf("Pick a look, then press Create avatar.") }
    var rendererStatus by remember { mutableStateOf("Waiting for the 3D view.") }
    var telemetryLines by remember { mutableStateOf<List<String>>(emptyList()) }
    val importedFile = avatarUri?.takeIf { it.scheme == "file" }?.path?.let(::File)?.takeIf { it.isFile }
    val fileSummary = remember(avatarUri) { importedFile?.let { GlbPreviewRouting.summarize(it) } }
    var useFilamentAnimationPreview by remember(avatarUri, pixelDiagnosticPath) {
        val isActiveDiagnostic = pixelDiagnosticPath != null && avatarUri?.path == pixelDiagnosticPath
        mutableStateOf(!isActiveDiagnostic && GlbPreviewRouting.opensInAnimationPreview(fileSummary))
    }

    // Studio viewport & inspection state
    var avatarView by remember { mutableStateOf<AvatarForgeSurfaceView?>(null) }
    var selectedCameraPreset by remember(avatarUri) { mutableStateOf(CameraPreset.FULL_BODY) }
    var faceCameraFocused by remember(avatarUri) { mutableStateOf(false) }
    var selectedLightingPreset by remember(avatarUri) { mutableStateOf(LightingPreset.STUDIO) }
    var lightRotationDeg by remember(avatarUri) { mutableStateOf(0f) }
    var liveMicroLife by remember(avatarUri) { mutableStateOf(true) }
    var autoTurntable by remember(avatarUri) { mutableStateOf(false) }
    var showSkeleton by remember(avatarUri) { mutableStateOf(false) }
    var flatShading by remember(avatarUri) { mutableStateOf(false) }
    var showStageTools by remember { mutableStateOf(false) }
    var snapshotStatus by remember(avatarUri) { mutableStateOf("") }
    var liveJointCount by remember(avatarUri) { mutableStateOf(0) }
    var liveBlendshapeCount by remember(avatarUri) { mutableStateOf(0) }
    var liveRigActive by remember(avatarUri) { mutableStateOf(false) }
    var pickedRegionId by remember(avatarUri) { mutableStateOf(-1) }
    var pickedRegionDistance by remember(avatarUri) { mutableStateOf(0f) }

    // GLES skeletal animation library, crossfade, overlay & GPU FaceRig expression state
    var avatarClips by remember(avatarUri) { mutableStateOf<List<AvatarForgeSurfaceView.AnimationClip>>(emptyList()) }
    var avatarLibrary by remember(avatarUri) { mutableStateOf(AnimationLibrary.EMPTY) }
    var avatarPlaybackState by remember(avatarUri) { mutableStateOf(AnimationPlaybackState()) }
    var faceChannels by remember(avatarUri) { mutableStateOf<List<String>>(emptyList()) }
    var selectedExpressionPreset by remember(avatarUri) { mutableStateOf(ExpressionPresets.NEUTRAL) }
    var autoBlinkEnabled by remember(avatarUri) { mutableStateOf(true) }
    var avatarClip by remember(avatarUri) { mutableStateOf(AvatarForgeSurfaceView.NO_ANIMATION) }
    var overlayClip by remember(avatarUri) { mutableStateOf(AvatarForgeSurfaceView.NO_ANIMATION) }
    var selectedAnimCategory by remember(avatarUri) { mutableStateOf<AnimationCategory?>(null) }
    var animSearchQuery by remember(avatarUri) { mutableStateOf("") }
    var avatarPaused by remember(avatarUri) { mutableStateOf(false) }
    var avatarLoop by remember(avatarUri) { mutableStateOf(true) }
    var avatarSpeed by remember(avatarUri) { mutableStateOf(1.0f) }
    var motionImportStatus by remember(avatarUri) { mutableStateOf("") }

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

    var generationJob by remember { mutableStateOf<Job?>(null) }
    var appearance by remember { mutableStateOf(AppearanceSelection()) }
    var category by remember { mutableStateOf(CreatorCategory.LOOK) }
    val creatorPrefs = remember { context.getSharedPreferences("avatar_creator", Context.MODE_PRIVATE) }
    var darkCreator by remember { mutableStateOf(creatorPrefs.getBoolean("dark_look", true)) }
    var showAdvanced by remember { mutableStateOf(false) }
    val generating = generationJob?.isActive == true
    val controlsEnabled = !generating && !isImporting && !mp4Exporting

    val motionPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        val view = avatarView ?: run {
            motionImportStatus = "Open an avatar in the 3D view before importing motions."
            return@rememberLauncherForActivityResult
        }
        motionImportStatus = "Reading and retargeting humanoid motion GLB…"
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
                onSuccess = { tempGlb ->
                    view.importMotionsFromGlb(tempGlb) { report ->
                        tempGlb.delete()
                        motionImportStatus = if (report.succeeded) {
                            "Added ${report.animationsAdded}/${report.animationsInFile} retargeted clip(s) " +
                                "(${report.mappedJoints}/${report.sourceJoints} joints mapped)."
                        } else {
                            "Motion import (${report.rc}): ${report.message}"
                        }
                    }
                },
                onFailure = { err ->
                    motionImportStatus = "Motion import failed: ${err.message ?: err.javaClass.simpleName}"
                }
            )
        }
    }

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

    fun shareAppFile(file: File, mimeType: String, chooserTitle: String) {
        runCatching {
            val uri = FileProvider.getUriForFile(context, "${context.packageName}.fileprovider", file)
            val shareIntent = Intent(Intent.ACTION_SEND).apply {
                type = mimeType
                putExtra(Intent.EXTRA_STREAM, uri)
                clipData = ClipData.newUri(context.contentResolver, file.name, uri)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            context.startActivity(Intent.createChooser(shareIntent, chooserTitle))
        }.onFailure { failure ->
            generationStatus = "Could not share ${file.name}: ${failure.message ?: failure.javaClass.simpleName}"
        }
    }

    MaterialTheme(colorScheme = if (darkCreator) CreatorColoursDark else CreatorColours) {
        CompositionLocalProvider(LocalContentColor provides MaterialTheme.colorScheme.onBackground) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(28.dp))
                    .background(if (darkCreator) CreatorBackdropDark else CreatorBackdrop)
                    .padding(12.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        "Create Your Avatar",
                        style = MaterialTheme.typography.headlineSmall,
                        fontWeight = FontWeight.Bold,
                        color = MaterialTheme.colorScheme.onBackground,
                        modifier = Modifier.weight(1f)
                    )
                    CreatorChip(if (showStageTools) "Stage \u25B2" else "Stage \u2699", selected = showStageTools) {
                        showStageTools = !showStageTools
                    }
                    CreatorChip(if (darkCreator) "\u2600 Light" else "\u263E Dark", selected = false) {
                        darkCreator = !darkCreator
                        creatorPrefs.edit().putBoolean("dark_look", darkCreator).apply()
                    }
                }
                if (isDebuggable) {
                    OutlinedButton(
                        onClick = {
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
                                        .putString("generation_report", "seed=1337 vertices=${result.vertexCount} triangles=${result.triangleCount} joints=${result.jointCount} blendshapes=${result.blendshapeCount} bytes=${result.glbBytes} deformed_mesh_validated=${result.deformedMeshValidated}")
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
                        },
                        enabled = engineHealth.usable && !generating && !isImporting,
                        modifier = Modifier.fillMaxWidth()
                    ) {
                        Text(if (generating) "Diagnostic running…" else "Run generated-avatar GLES diagnostic")
                    }
                }

                /* ------------------------------------------------------------ stage and rail ---- */
                Row(
                    modifier = Modifier.fillMaxWidth().height(440.dp),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Box(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .background(CreatorStage, RoundedCornerShape(20.dp))
                            .padding(6.dp)
                    ) {
                        key(avatarUri, useFilamentAnimationPreview) {
                            if (importedFile != null && !useFilamentAnimationPreview) {
                                val viewportActive = remember { java.util.concurrent.atomic.AtomicBoolean(true) }
                                val isDiagnosticSession = pixelDiagnosticPath != null && importedFile.absolutePath == pixelDiagnosticPath
                                DisposableEffect(Unit) {
                                    onDispose {
                                        viewportActive.set(false)
                                        telemetryLines = emptyList()
                                        avatarView = null
                                    }
                                }
                                AndroidView(
                                    factory = { viewContext ->
                                        AvatarForgeSurfaceView(
                                            context = viewContext,
                                            glbFile = importedFile,
                                            verifyVisiblePixels = isDebuggable,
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
                                            view.setLightingPreset(selectedLightingPreset)
                                            view.setSkeletonVisible(showSkeleton)
                                            view.setFlatShading(flatShading)
                                            view.setAutoTurntable(autoTurntable)
                                            view.setLiveMicroLife(liveMicroLife)
                                            avatarView = view
                                        }
                                    },
                                    update = { view ->
                                        avatarView = view
                                    },
                                    modifier = Modifier.fillMaxSize()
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
                                    modifier = Modifier.fillMaxSize()
                                )
                            }
                        }
                        if (importedFile != null && !useFilamentAnimationPreview) {
                            Column(
                                modifier = Modifier.align(Alignment.CenterStart).padding(4.dp),
                                verticalArrangement = Arrangement.spacedBy(8.dp)
                            ) {
                                StageButton("\u21BB") { avatarView?.turnBy(45f) }
                                StageButton("+") { avatarView?.zoomBy(0.8f) }
                                StageButton("\u2212") { avatarView?.zoomBy(1.25f) }
                                StageButton(if (faceCameraFocused) "\uD83E\uDDCD" else "\uD83D\uDE42") {
                                    faceCameraFocused = !faceCameraFocused
                                    avatarView?.focusCamera(faceCameraFocused)
                                }
                                StageButton("\u2302") {
                                    faceCameraFocused = false
                                    selectedCameraPreset = CameraPreset.FULL_BODY
                                    avatarView?.resetView()
                                }
                            }
                        }
                    }
                    CreatorRail(
                        selected = category,
                        onSelect = { category = it },
                        modifier = Modifier.width(78.dp).fillMaxHeight()
                    )
                }
                Text(
                    "Drag to turn · pinch to zoom · tap to inspect region · double-tap to reset view",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )

                if (pickedRegionId >= 0 && importedFile != null && !useFilamentAnimationPreview) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text(
                            "Inspecting: ${AvatarRegionNames.displayName(pickedRegionId)} (${String.format(Locale.US, "%.2f", pickedRegionDistance)} m)",
                            style = MaterialTheme.typography.labelMedium,
                            fontWeight = FontWeight.SemiBold,
                            color = MaterialTheme.colorScheme.primary,
                            modifier = Modifier.weight(1f)
                        )
                        CreatorChip("Clear", selected = false) {
                            pickedRegionId = -1
                            pickedRegionDistance = 0f
                            avatarView?.clearRegionHighlight()
                        }
                    }
                }

                /* Studio camera, HDR lighting, inspection & HD snapshot drawer */
                if (showStageTools && importedFile != null && !useFilamentAnimationPreview) {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(20.dp))
                            .background(MaterialTheme.colorScheme.surface.copy(alpha = 0.92f))
                            .padding(12.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Text("Camera framing", style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.SemiBold)
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            CameraPreset.entries.forEach { preset ->
                                FilterChip(
                                    selected = !faceCameraFocused && selectedCameraPreset == preset,
                                    onClick = {
                                        faceCameraFocused = false
                                        selectedCameraPreset = preset
                                        avatarView?.setCameraPreset(preset)
                                    },
                                    label = { Text(preset.label) }
                                )
                            }
                            if (faceChannels.isNotEmpty()) {
                                FilterChip(
                                    selected = faceCameraFocused,
                                    onClick = {
                                        faceCameraFocused = !faceCameraFocused
                                        avatarView?.focusCamera(faceCameraFocused)
                                    },
                                    label = { Text("Face Focus") }
                                )
                            }
                        }
                        Text("Studio lighting", style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.SemiBold)
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            LightingPreset.entries.forEach { preset ->
                                FilterChip(
                                    selected = selectedLightingPreset == preset,
                                    onClick = {
                                        selectedLightingPreset = preset
                                        avatarView?.setLightingPreset(preset)
                                    },
                                    label = { Text(preset.label) }
                                )
                            }
                        }
                        Text(
                            "Key light angle: ${lightRotationDeg.roundToInt()}°",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                        Slider(
                            value = lightRotationDeg,
                            onValueChange = { deg ->
                                lightRotationDeg = deg
                                avatarView?.setLightRotationDeg(deg)
                            },
                            valueRange = 0f..360f
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            if (liveRigActive || faceChannels.isNotEmpty()) {
                                FilterChip(
                                    selected = liveMicroLife,
                                    onClick = {
                                        liveMicroLife = !liveMicroLife
                                        avatarView?.setLiveMicroLife(liveMicroLife)
                                    },
                                    label = { Text("Alive") }
                                )
                            }
                            FilterChip(
                                selected = autoTurntable,
                                onClick = {
                                    autoTurntable = !autoTurntable
                                    avatarView?.setAutoTurntable(autoTurntable)
                                },
                                label = { Text("Turntable") }
                            )
                            FilterChip(
                                selected = showSkeleton,
                                onClick = {
                                    showSkeleton = !showSkeleton
                                    avatarView?.setSkeletonVisible(showSkeleton)
                                },
                                label = { Text("Skeleton") }
                            )
                            FilterChip(
                                selected = flatShading,
                                onClick = {
                                    flatShading = !flatShading
                                    avatarView?.setFlatShading(flatShading)
                                },
                                label = { Text("Clay") }
                            )
                            FilterChip(
                                selected = false,
                                onClick = {
                                    snapshotStatus = "Capturing HD studio snapshot…"
                                    avatarView?.captureStudioSnapshot { result ->
                                        snapshotStatus = result.fold(
                                            onSuccess = { file -> "HD snapshot saved: ${file.name}" },
                                            onFailure = { err -> "Snapshot failed: ${err.message ?: "unknown error"}" }
                                        )
                                    }
                                },
                                label = { Text("HD Photo") }
                            )
                        }
                        if (snapshotStatus.isNotBlank()) {
                            Text(snapshotStatus, style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.primary)
                        }
                    }
                }

                /* ------------------------------------------------------------ animation strip --- */
                if (avatarClips.isNotEmpty() && !useFilamentAnimationPreview) {
                    Row(
                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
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
                }

                if (useFilamentAnimationPreview && animationNames.isNotEmpty()) {
                    Row(
                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        animationNames.forEachIndexed { index, name ->
                            CreatorChip(name, selectedAnimation == index) { filamentPreviewView?.selectAnimation(index) }
                        }
                    }
                }

                /* ------------------------------------------------------------ section panel ------ */
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(24.dp))
                        .background(MaterialTheme.colorScheme.surface.copy(alpha = 0.92f))
                        .padding(14.dp),
                    verticalArrangement = Arrangement.spacedBy(10.dp)
                ) {
                    when (category) {
                        CreatorCategory.LOOK -> LookPanel(appearance, controlsEnabled) { appearance = it }
                        CreatorCategory.HAIR -> HairPanel(appearance, controlsEnabled) { appearance = it }
                        CreatorCategory.BODY -> BodyPanel(appearance, controlsEnabled) { appearance = it }
                        CreatorCategory.FACE -> {
                            FacePanel(appearance, controlsEnabled) { appearance = it }
                            if (!useFilamentAnimationPreview && faceChannels.isNotEmpty()) {
                                Text(
                                    "Live expressions (${faceChannels.size} ARKit channels · ${avatarPlaybackState.faceKernels} active GPU kernels)",
                                    style = MaterialTheme.typography.labelLarge,
                                    fontWeight = FontWeight.SemiBold
                                )
                                Row(
                                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                                ) {
                                    ExpressionPresets.ALL.forEach { preset: ExpressionPreset ->
                                        CreatorChip(preset.label, selectedExpressionPreset.name == preset.name) {
                                            selectedExpressionPreset = preset
                                            avatarView?.setExpressionPreset(preset)
                                        }
                                    }
                                }
                                Row(
                                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                                ) {
                                    CreatorChip(if (autoBlinkEnabled) "Auto-blink: on" else "Auto-blink: off", autoBlinkEnabled) {
                                        autoBlinkEnabled = !autoBlinkEnabled
                                        avatarView?.setAutoBlink(autoBlinkEnabled)
                                    }
                                    CreatorChip(if (faceCameraFocused) "Full body view" else "Zoom to face", faceCameraFocused) {
                                        faceCameraFocused = !faceCameraFocused
                                        avatarView?.focusCamera(faceCameraFocused)
                                    }
                                }
                            }
                        }
                        CreatorCategory.SKIN -> SkinPanel(appearance, controlsEnabled) { appearance = it }
                        CreatorCategory.OUTFIT -> OutfitPanel(appearance, controlsEnabled) { appearance = it }
                        CreatorCategory.SHOES -> ShoesPanel(appearance, controlsEnabled) { appearance = it }
                        CreatorCategory.MOTION -> {
                            Text("Motion & Video Export", style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                            if (useFilamentAnimationPreview) {
                                if (animationCount > 0) {
                                    Text(
                                        "Animations in this file · ${selectedAnimation + 1} of $animationCount · " +
                                            "${animationNames.getOrNull(selectedAnimation) ?: "Clip ${selectedAnimation + 1}"} · " +
                                            "${"%.2f".format(animationDuration)} s"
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
                                        ) {
                                            Text(if (animationPlaying) "Pause" else "Play")
                                        }
                                        OutlinedButton(
                                            onClick = { filamentPreviewView?.stopAnimation() },
                                            enabled = !mp4Exporting
                                        ) {
                                            Text("Stop / reset")
                                        }
                                        OutlinedButton(
                                            onClick = { filamentPreviewView?.selectAnimation((selectedAnimation + 1).coerceAtMost(animationCount - 1)) },
                                            enabled = selectedAnimation < animationCount - 1 && !mp4Exporting
                                        ) { Text("Next") }
                                    }
                                    if (animationDuration > 0f) {
                                        Slider(
                                            value = animationPosition.coerceIn(0f, animationDuration),
                                            onValueChange = { value ->
                                                animationPosition = value
                                                filamentPreviewView?.seekAnimation(value)
                                            },
                                            valueRange = 0f..animationDuration,
                                            enabled = !mp4Exporting
                                        )
                                        Text("${"%.2f".format(animationPosition)} / ${"%.2f".format(animationDuration)} seconds")
                                    }
                                    Row(
                                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                                    ) {
                                        CreatorChip(if (animationLoop) "Loop: on" else "Loop: off", animationLoop) {
                                            animationLoop = !animationLoop
                                            filamentPreviewView?.setAnimationLoop(animationLoop)
                                        }
                                        listOf(0.5f, 1.0f, 1.5f, 2.0f).forEach { speed ->
                                            CreatorChip("${speed}x", animationSpeed == speed) {
                                                animationSpeed = speed
                                                filamentPreviewView?.setAnimationSpeed(speed)
                                            }
                                        }
                                    }
                                } else {
                                    Text(
                                        "Waiting for this file's animation tracks. You can still export a 360° turntable MP4 below.",
                                        style = MaterialTheme.typography.bodySmall
                                    )
                                }
                                Row(
                                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    CreatorChip(if (mp4Turntable) "360° Turntable: on" else "Turntable: off", mp4Turntable) {
                                        if (!mp4Exporting) mp4Turntable = !mp4Turntable
                                    }
                                    Button(
                                        onClick = {
                                            val preview = filamentPreviewView ?: return@Button
                                            mp4Exporting = true
                                            mp4Progress = 0f
                                            mp4Status = "Encoding 720x1280 30 fps H.264 MP4…"
                                            scope.launch {
                                                val result = withContext(Dispatchers.Default) {
                                                    runCatching {
                                                        val outDir = context.getExternalFilesDir("exports")
                                                            ?: File(context.filesDir, "avatars").apply { mkdirs() }
                                                        outDir.mkdirs()
                                                        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
                                                        val outFile = File(outDir, "avatar_preview_$stamp.mp4")
                                                        AvatarMp4Exporter.exportMp4(
                                                            view = preview,
                                                            file = outFile,
                                                            width = 720,
                                                            height = 1280,
                                                            fps = 30,
                                                            seconds = 6,
                                                            turntable = mp4Turntable,
                                                            onProgress = { p -> mp4Progress = p }
                                                        )
                                                    }
                                                }
                                                mp4Exporting = false
                                                result.fold(
                                                    onSuccess = { exported ->
                                                        lastExportedMp4 = exported.file
                                                        val kb = exported.container.bytes / 1024L
                                                        mp4Status = "Exported ${exported.file.name} ($kb KiB · ${exported.framesSubmitted} frames)."
                                                    },
                                                    onFailure = { err ->
                                                        mp4Status = "MP4 export failed: ${err.message ?: err.javaClass.simpleName}"
                                                    }
                                                )
                                            }
                                        },
                                        enabled = filamentPreviewView != null && !mp4Exporting
                                    ) {
                                        Text(if (mp4Exporting) "Exporting ${(mp4Progress * 100f).roundToInt()}%…" else "Export MP4 Video")
                                    }
                                    lastExportedMp4?.takeIf { it.isFile }?.let { mp4File ->
                                        OutlinedButton(onClick = {
                                            shareAppFile(mp4File, "video/mp4", "Share exported MP4 video")
                                        }) {
                                            Text("Share MP4")
                                        }
                                    }
                                }
                                if (mp4Status.isNotBlank()) {
                                    Text(mp4Status, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.primary)
                                }
                            } else if (!avatarLibrary.isEmpty()) {
                                val filteredEntries = remember(avatarLibrary, animSearchQuery, selectedAnimCategory) {
                                    avatarLibrary.search(animSearchQuery, category = selectedAnimCategory)
                                }
                                Text(
                                    "${avatarLibrary.size} animations (${avatarLibrary.importedCount} imported) · " +
                                        "${avatarPlaybackState.layers} active layer(s) · " +
                                        "${"%.1f".format(avatarPlaybackState.timeSeconds)} s",
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant
                                )
                                if (avatarLibrary.categories.size > 1) {
                                    Row(
                                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                                    ) {
                                        CreatorChip("All", selectedAnimCategory == null) { selectedAnimCategory = null }
                                        avatarLibrary.categories.forEach { cat ->
                                            CreatorChip(cat.label, selectedAnimCategory == cat) {
                                                selectedAnimCategory = if (selectedAnimCategory == cat) null else cat
                                            }
                                        }
                                    }
                                }
                                OutlinedTextField(
                                    value = animSearchQuery,
                                    onValueChange = { animSearchQuery = it.take(80) },
                                    label = { Text("Search animations") },
                                    singleLine = true,
                                    modifier = Modifier.fillMaxWidth()
                                )
                                Row(
                                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                                ) {
                                    CreatorChip("Stand", avatarClip == AvatarForgeSurfaceView.NO_ANIMATION) {
                                        playAvatarClip(AvatarForgeSurfaceView.NO_ANIMATION)
                                    }
                                    filteredEntries.forEach { entry ->
                                        val badge = if (entry.imported) " ★" else ""
                                        CreatorChip(
                                            "${entry.label}$badge · ${"%.1f".format(entry.durationSeconds)} s",
                                            avatarClip == entry.index
                                        ) { playAvatarClip(entry.index) }
                                    }
                                }
                                val gestureEntries = remember(avatarLibrary) {
                                    avatarLibrary.inCategory(AnimationCategory.GESTURE).ifEmpty { avatarLibrary.entries.take(4) }
                                }
                                if (gestureEntries.isNotEmpty()) {
                                    Text(
                                        "Upper-body overlay (plays over walk/idle)",
                                        style = MaterialTheme.typography.labelMedium,
                                        fontWeight = FontWeight.SemiBold
                                    )
                                    Row(
                                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                                    ) {
                                        CreatorChip("None", overlayClip == AvatarForgeSurfaceView.NO_ANIMATION) {
                                            overlayClip = AvatarForgeSurfaceView.NO_ANIMATION
                                            avatarView?.clearOverlay(0.2f)
                                        }
                                        gestureEntries.forEach { entry ->
                                            CreatorChip(entry.label, overlayClip == entry.index) {
                                                overlayClip = entry.index
                                                avatarView?.setOverlay(
                                                    index = entry.index,
                                                    mask = JointMask.UPPER_BODY,
                                                    weight = 1f,
                                                    loop = true,
                                                    fadeSeconds = 0.22f,
                                                    speed = avatarSpeed
                                                )
                                            }
                                        }
                                    }
                                }
                                Row(
                                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Button(
                                        onClick = {
                                            if (avatarClip == AvatarForgeSurfaceView.NO_ANIMATION) {
                                                playAvatarClip(avatarClips.first().index)
                                            } else {
                                                avatarPaused = !avatarPaused
                                                avatarView?.setAnimationPaused(avatarPaused)
                                            }
                                        }
                                    ) {
                                        Text(if (avatarClip != AvatarForgeSurfaceView.NO_ANIMATION && !avatarPaused) "Pause" else "Play")
                                    }
                                    OutlinedButton(onClick = {
                                        overlayClip = AvatarForgeSurfaceView.NO_ANIMATION
                                        avatarView?.clearOverlay(0.2f)
                                        playAvatarClip(AvatarForgeSurfaceView.NO_ANIMATION)
                                    }) { Text("Stop") }
                                    CreatorChip(if (avatarLoop) "Loop: on" else "Loop: off", avatarLoop) {
                                        avatarLoop = !avatarLoop
                                        avatarView?.setAnimationLoop(avatarLoop)
                                    }
                                    OutlinedButton(
                                        onClick = { motionPicker.launch(arrayOf("*/*")) },
                                        enabled = controlsEnabled
                                    ) {
                                        Text("Import Motion GLB")
                                    }
                                }
                                if (motionImportStatus.isNotBlank()) {
                                    Text(motionImportStatus, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.primary)
                                }
                                Row(
                                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Text("Speed", style = MaterialTheme.typography.labelLarge)
                                    listOf(0.5f, 1.0f, 1.5f, 2.0f).forEach { speed ->
                                        CreatorChip("${speed}x", avatarSpeed == speed) {
                                            avatarSpeed = speed
                                            avatarView?.setAnimationSpeed(speed)
                                        }
                                    }
                                }
                            } else {
                                Text(
                                    if (importedFile == null) {
                                        "Create an avatar first. Every avatar made here comes with built-in animations, expressions, and motion retargeting."
                                    } else {
                                        "This model has no skeletal animations on the GLES path. Switch to the glTF viewer under Advanced if it carries embedded clips."
                                    },
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant
                                )
                            }
                        }
                    }
                }

                /* ------------------------------------------------------------ actions ------------ */
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    OutlinedButton(
                        onClick = { appearance = randomAppearance(appearance) },
                        enabled = controlsEnabled,
                        modifier = Modifier.weight(1f)
                    ) { Text("Randomize", maxLines = 1) }
                    OutlinedButton(
                        onClick = {
                            val source = importedFile
                            if (source == null) {
                                generationStatus = "There is no avatar file to save yet."
                            } else {
                                shareAppFile(source, "model/gltf-binary", "Save or share the avatar (.glb)")
                            }
                        },
                        enabled = importedFile != null && controlsEnabled,
                        modifier = Modifier.weight(1f)
                    ) { Text("Save", maxLines = 1) }
                }
                Button(
                    onClick = {
                        val chosen = appearance
                        generationJob = scope.launch {
                            generationStatus = "Creating: ${chosen.summary()}."
                            try {
                                pixelDiagnosticPath = null
                                val result = AvatarForgeEngine.generate(
                                    context = context,
                                    spec = chosen.toSpec(),
                                    prompt = AppearanceCatalogue.PRESET_PROMPT
                                )
                                onGenerated(Uri.fromFile(result.file), result.file.name)
                                generationStatus = "Created (${chosen.summary()}): ${result.triangleCount} triangles · " +
                                    "${result.vertexCount} vertices · ${result.jointCount} joints."
                            } catch (cancelled: CancellationException) {
                                generationStatus = "Cancelled."
                            } catch (failure: Exception) {
                                generationStatus = "Could not create the avatar: ${failure.message ?: failure.javaClass.simpleName}"
                            } finally {
                                generationJob = null
                            }
                        }
                    },
                    enabled = engineHealth.usable && controlsEnabled,
                    modifier = Modifier.fillMaxWidth().height(54.dp)
                ) {
                    Text(if (generating) "Creating…" else "Create avatar  \u2192", fontWeight = FontWeight.Bold, fontSize = 16.sp)
                }
                if (generating) {
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                        CircularProgressIndicator(modifier = Modifier.size(28.dp))
                        OutlinedButton(onClick = { generationJob?.cancel() }) { Text("Cancel") }
                    }
                }
                Text(generationStatus, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onBackground)
                if (!engineHealth.usable) {
                    Text(
                        "UNAVAILABLE: ${engineHealth.problem ?: "native engine health check failed"}",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.error
                    )
                }

                /* ------------------------------------------------------------ everything else ---- */
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(16.dp))
                        .background(MaterialTheme.colorScheme.surface.copy(alpha = 0.7f))
                        .clickable { showAdvanced = !showAdvanced }
                        .padding(horizontal = 14.dp, vertical = 10.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(
                        "Import, describe in words, diagnostics",
                        style = MaterialTheme.typography.titleSmall,
                        modifier = Modifier.weight(1f)
                    )
                    Text(if (showAdvanced) "\u25B2" else "\u25BC")
                }
                if (showAdvanced) {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(24.dp))
                            .background(MaterialTheme.colorScheme.surface.copy(alpha = 0.92f))
                            .padding(14.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Text("Model", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
                        Text("Selected: $avatarName", style = MaterialTheme.typography.bodySmall)
                        if (importStatus.isNotBlank()) {
                            Text(importStatus, style = MaterialTheme.typography.bodySmall)
                        }
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            Button(onClick = onImport, enabled = controlsEnabled) {
                                Text(if (isImporting) "Importing…" else "Import GLB")
                            }
                            if (avatarUri != null) OutlinedButton(onClick = onRemove, enabled = controlsEnabled) { Text("Use sample model") }
                        }
                        OutlinedTextField(
                            value = remoteGlbUrl,
                            onValueChange = { remoteGlbUrl = it.take(4_096) },
                            label = { Text("HTTPS or Dropbox .glb link") },
                            placeholder = { Text("https://www.dropbox.com/.../model.glb?dl=0") },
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
                        if (importedFile != null) {
                            val refusal = GlbPreviewRouting.animationPreviewRefusal(fileSummary)
                            if (GlbPreviewRouting.mayOfferAnimationPreview(fileSummary)) {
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
                                    Text(if (useFilamentAnimationPreview) "Use the engine's own renderer" else "Open in the glTF viewer (all materials, file animations & MP4 export)")
                                }
                            } else if (refusal != null) {
                                Text(
                                    "The glTF viewer is not offered for this file: $refusal.",
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant
                                )
                            }
                        }

                        Text("Describe it in words", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
                        OutlinedTextField(
                            value = generationPrompt,
                            onValueChange = { generationPrompt = it.take(500) },
                            label = { Text("Describe your avatar") },
                            modifier = Modifier.fillMaxWidth(),
                            minLines = 3
                        )
                        Text(
                            "Generation uses AvatarForge's deterministic prompt/measurement parser. It is not photo-to-identity reconstruction or an embedded LLM.",
                            style = MaterialTheme.typography.bodySmall
                        )
                        Button(
                            onClick = {
                                generationJob = scope.launch {
                                    generationStatus = "Running native generation on this device. Resource and thermal gates are checked before work begins."
                                    try {
                                        pixelDiagnosticPath = null
                                        val result = AvatarForgeEngine.generate(
                                            context = context,
                                            spec = AvatarSpec(prompt = generationPrompt.trim()),
                                            prompt = generationPrompt.trim()
                                        )
                                        onGenerated(Uri.fromFile(result.file), result.file.name)
                                        val warning = result.promptMatchWarning?.let { " · WARNING: $it" }.orEmpty()
                                        generationStatus = "Generated ${result.triangleCount} triangles · ${result.vertexCount} vertices · ${result.jointCount} joints · ${result.blendshapeCount} blendshapes · ${result.glbBytes / 1024L} KiB GLB · deformed mesh validated=${result.deformedMeshValidated}$warning"
                                    } catch (cancelled: CancellationException) {
                                        generationStatus = "Generation cancelled."
                                    } catch (failure: Exception) {
                                        generationStatus = "Generation failed: ${failure.message ?: failure.javaClass.simpleName}"
                                    } finally {
                                        generationJob = null
                                    }
                                }
                            },
                            enabled = engineHealth.usable && !generating && !isImporting && generationPrompt.isNotBlank(),
                            modifier = Modifier.fillMaxWidth()
                        ) {
                            Text(if (generating) "Generating…" else "Generate avatar")
                        }
                        Text("Renderer", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Bold)
                        if (engineHealth.usable) {
                            Text("Native library loaded · ABI ${engineHealth.abiVersion} · ${engineHealth.engineVersion}", style = MaterialTheme.typography.bodySmall)
                        }
                        Text(rendererStatus, style = MaterialTheme.typography.bodySmall)
                        if (telemetryLines.isNotEmpty()) {
                            Text("Measured renderer diagnostics", style = MaterialTheme.typography.titleSmall)
                            telemetryLines.forEach { line ->
                                Text(line, style = MaterialTheme.typography.bodySmall)
                            }
                            Text(
                                "Measured on this device by the render thread and updated about once per second. " +
                                    "GPU byte figures are the sizes requested from the driver.",
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant
                            )
                        }
                        Text(
                            "Renderer reports are saved to Downloads/3D Mega Hub Diagnostics: renderer_diagnostics.json when a " +
                                "renderer check runs, and renderer_telemetry.json with the final measured numbers when this viewport closes.",
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                        diagnosticScreenshot?.takeIf { it.isFile }?.let { screenshot ->
                            OutlinedButton(
                                onClick = {
                                    runCatching {
                                        val appFilesRoot = requireNotNull(context.getExternalFilesDir(null)) {
                                            "App-specific external files directory is unavailable."
                                        }.canonicalFile
                                        val safeFile = screenshot.canonicalFile
                                        require(safeFile.isFile && safeFile.parentFile == appFilesRoot) {
                                            "Diagnostic capture is missing or outside the app-private files directory."
                                        }
                                        shareAppFile(safeFile, "image/png", "Save or share renderer capture")
                                    }.onFailure { failure ->
                                        rendererStatus = "BLOCKED: could not share renderer capture: ${failure.message ?: failure.javaClass.simpleName}"
                                    }
                                },
                                modifier = Modifier.fillMaxWidth()
                            ) {
                                Text(if (screenshot.name == "failed_render.png") "Save / Share failed_render.png" else "Save / Share renderer capture")
                            }
                        }
                    }
                }
            }
        }
    }
}

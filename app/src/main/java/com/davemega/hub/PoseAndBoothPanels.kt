package com.davemega.hub

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.davemega.hub.avatarforge.pose.AvatarPose
import com.davemega.hub.avatarforge.pose.AvatarPoseLibrary
import com.davemega.hub.avatarforge.pose.EulerAnglesDeg
import com.davemega.hub.avatarforge.pose.LimbIkChain
import com.davemega.hub.avatarforge.pose.LimbIkTarget
import com.davemega.hub.avatarforge.pose.PoseControlJoint
import com.davemega.hub.avatarforge.pose.PoseJointGroup
import com.davemega.hub.avatarforge.pose.Vec3Meters
import com.davemega.hub.export.ExportArtifact
import com.davemega.hub.export.PhotoBoothAspectPreset
import com.davemega.hub.export.PhotoBoothBackdrop
import com.davemega.hub.export.TurntableSweepPreset
import java.util.Locale
import kotlin.math.roundToInt

private enum class PoseEditMode(val label: String) {
    LIMB_IK("2-Bone Limb IK"),
    FK_JOINTS("FK Joint Gizmos"),
    PELVIS("Pelvis & Balance"),
}

@Composable
fun PoseAndIkStudioPanel(
    palette: CyberPalette,
    currentPose: AvatarPose,
    savedPoses: List<AvatarPose>,
    rigReady: Boolean,
    onPoseChange: (AvatarPose) -> Unit,
    onSavePose: (name: String) -> Unit,
    onDeleteSavedPose: (poseId: String) -> Unit,
    onCopyPoseJson: () -> Unit,
    onImportPoseJsonFromClipboard: () -> Unit,
) {
    var editMode by remember { mutableStateOf(PoseEditMode.LIMB_IK) }
    var selectedChain by remember { mutableStateOf(LimbIkChain.RIGHT_ARM) }
    var selectedGroup by remember { mutableStateOf(PoseJointGroup.CORE_HEAD) }
    var selectedJoint by remember { mutableStateOf(PoseControlJoint.HEAD) }
    var customPoseName by remember { mutableStateOf("") }

    Column(
        modifier = Modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                "POSE MODE · 2-BONE IK & FK RIG",
                color = palette.textPrimary,
                fontSize = 12.sp,
                fontWeight = FontWeight.ExtraBold,
                letterSpacing = 0.6.sp,
            )
            if (!currentPose.isIdentity) {
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(palette.bgCard)
                        .border(1.dp, palette.accent.copy(alpha = 0.7f), RoundedCornerShape(8.dp))
                        .clickable { onPoseChange(AvatarPose.neutral()) }
                        .padding(horizontal = 10.dp, vertical = 4.dp)
                ) {
                    Text("Reset Pose", color = palette.accent, fontSize = 10.5.sp, fontWeight = FontWeight.Bold)
                }
            }
        }

        if (!rigReady) {
            Text(
                "Generate or load a rigged 3D avatar to pose its 71-joint skeleton interactively.",
                color = palette.textPrimary.copy(alpha = 0.75f),
                fontSize = 11.sp,
            )
        }

        // 1. Saved + Curated Studio Pose Library Strip
        Text(
            "Pose Library (${AvatarPoseLibrary.builtInPoses.size} Studio + ${savedPoses.size} Saved)",
            fontSize = 11.sp,
            fontWeight = FontWeight.SemiBold,
            color = palette.textPrimary.copy(alpha = 0.88f),
        )
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            AvatarPoseLibrary.builtInPoses.forEach { preset ->
                CreatorChip(
                    label = preset.name,
                    selected = currentPose.id == preset.id,
                    enabled = rigReady,
                ) {
                    onPoseChange(preset)
                }
            }
            savedPoses.forEach { saved ->
                CreatorChip(
                    label = "\u2605 ${saved.name}",
                    selected = currentPose.id == saved.id,
                    enabled = rigReady,
                ) {
                    onPoseChange(saved)
                }
            }
        }

        // 2. Symmetry & Quick Pose Actions
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            CreatorChip("Mirror L \u2192 R", selected = false, enabled = rigReady) {
                onPoseChange(currentPose.mirrorLeftToRight())
            }
            CreatorChip("Mirror R \u2192 L", selected = false, enabled = rigReady) {
                onPoseChange(currentPose.mirrorRightToLeft())
            }
            CreatorChip("Flip L \u2194 R", selected = false, enabled = rigReady) {
                onPoseChange(currentPose.flippedSymmetry())
            }
            CreatorChip("Copy JSON", selected = false, enabled = rigReady) {
                onCopyPoseJson()
            }
            CreatorChip("Paste JSON", selected = false, enabled = rigReady) {
                onImportPoseJsonFromClipboard()
            }
        }

        // 3. Mode Switcher (2-Bone Limb IK vs FK Joint Gizmos vs Pelvis)
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            PoseEditMode.entries.forEach { mode ->
                CreatorChip(
                    label = mode.label,
                    selected = editMode == mode,
                    enabled = rigReady,
                ) {
                    editMode = mode
                }
            }
        }

        when (editMode) {
            PoseEditMode.LIMB_IK -> {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    LimbIkChain.entries.forEach { chain ->
                        val active = currentPose.ikFor(chain).isActive
                        val badge = if (active) " \u25CF" else ""
                        CreatorChip(
                            label = "${chain.shortLabel}$badge",
                            selected = selectedChain == chain,
                            enabled = rigReady,
                        ) {
                            selectedChain = chain
                        }
                    }
                }

                val target = currentPose.ikFor(selectedChain)
                // Screen-space mapping at Front camera (yaw=180°):
                // +screenX corresponds to -worldX; +screenY (up) corresponds to +worldY.
                val padNormX = (-target.offset.x / 0.65f).coerceIn(-1f, 1f)
                val padNormY = (target.offset.y / 0.70f).coerceIn(-1f, 1f)

                GizmoReticlePad2D(
                    title = "${selectedChain.label} · Drag Target in 2D (X / Y)",
                    subtitle = String.format(
                        Locale.US,
                        "Offset: X %+.2fm · Y %+.2fm · Z %+.2fm",
                        target.offset.x,
                        target.offset.y,
                        target.offset.z,
                    ),
                    normX = padNormX,
                    normY = padNormY,
                    accent = palette.accent,
                    bgCard = palette.bgCard,
                    border = palette.border,
                    enabled = rigReady,
                    onUpdateNorm = { nx, ny ->
                        val nextTarget = target.copy(
                            weight = if (target.weight < 0.05f) 1f else target.weight,
                            offset = target.offset.copy(
                                x = (-nx * 0.65f).coerceIn(-0.65f, 0.65f),
                                y = (ny * 0.70f).coerceIn(-0.70f, 0.70f),
                            ),
                        )
                        onPoseChange(currentPose.withIkTarget(selectedChain, nextTarget))
                    },
                )

                // Depth Z (Forward toward camera = -Z in AvatarForge world)
                val forwardMeters = -target.offset.z
                PoseLabeledSlider(
                    label = "Reach Depth (Back \u2194 Forward)",
                    valueText = String.format(Locale.US, "%+.2f m", forwardMeters),
                    value = forwardMeters,
                    range = -0.45f..0.55f,
                    enabled = rigReady,
                ) { fwd ->
                    val nextTarget = target.copy(
                        weight = if (target.weight < 0.05f) 1f else target.weight,
                        offset = target.offset.copy(z = -fwd),
                    )
                    onPoseChange(currentPose.withIkTarget(selectedChain, nextTarget))
                }

                PoseLabeledSlider(
                    label = if (selectedChain == LimbIkChain.LEFT_ARM || selectedChain == LimbIkChain.RIGHT_ARM) {
                        "Elbow Pole Swivel"
                    } else {
                        "Knee Pole Swivel"
                    },
                    valueText = "${target.swivelDeg.roundToInt()}°",
                    value = target.swivelDeg,
                    range = -90f..90f,
                    enabled = rigReady,
                ) { sw ->
                    val nextTarget = target.copy(
                        weight = if (target.weight < 0.05f) 1f else target.weight,
                        swivelDeg = sw,
                    )
                    onPoseChange(currentPose.withIkTarget(selectedChain, nextTarget))
                }

                PoseLabeledSlider(
                    label = "IK Blend Weight",
                    valueText = "${(target.weight * 100f).roundToInt()}%",
                    value = target.weight,
                    range = 0f..1f,
                    enabled = rigReady,
                ) { w ->
                    onPoseChange(currentPose.withIkTarget(selectedChain, target.copy(weight = w)))
                }

                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(
                        onClick = { onPoseChange(currentPose.withIkTarget(selectedChain, LimbIkTarget())) },
                        enabled = rigReady && (target.isActive || target.offset.isNonZero),
                    ) {
                        Text("Release ${selectedChain.shortLabel}")
                    }
                    OutlinedButton(
                        onClick = {
                            onPoseChange(
                                currentPose.withIkTarget(
                                    selectedChain.mirrorCounterpart,
                                    target.mirroredSagittal()
                                )
                            )
                        },
                        enabled = rigReady && target.isActive,
                    ) {
                        Text("Mirror to ${selectedChain.mirrorCounterpart.shortLabel}")
                    }
                }
            }

            PoseEditMode.FK_JOINTS -> {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    PoseJointGroup.entries.forEach { grp ->
                        CreatorChip(grp.label, selected = selectedGroup == grp, enabled = rigReady) {
                            selectedGroup = grp
                            val firstInGroup = PoseControlJoint.entries.firstOrNull { it.group == grp }
                            if (firstInGroup != null) selectedJoint = firstInGroup
                        }
                    }
                }

                val jointsInGroup = remember(selectedGroup) {
                    PoseControlJoint.entries.filter { it.group == selectedGroup }
                }
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    jointsInGroup.forEach { joint ->
                        val active = currentPose.eulerFor(joint.jointName).isNonZero
                        val dot = if (active) " \u25CF" else ""
                        CreatorChip("${joint.label}$dot", selected = selectedJoint == joint, enabled = rigReady) {
                            selectedJoint = joint
                        }
                    }
                }

                val euler = currentPose.eulerFor(selectedJoint.jointName)
                val limit = selectedJoint.maxDeg
                GizmoReticlePad2D(
                    title = "${selectedJoint.label} · 2D Gimbal (Yaw / Pitch)",
                    subtitle = String.format(
                        Locale.US,
                        "Pitch %+.0f° · Yaw %+.0f° · Roll %+.0f°",
                        euler.pitchX,
                        euler.yawY,
                        euler.rollZ,
                    ),
                    normX = (euler.yawY / limit).coerceIn(-1f, 1f),
                    normY = (-euler.pitchX / limit).coerceIn(-1f, 1f),
                    accent = palette.accent,
                    bgCard = palette.bgCard,
                    border = palette.border,
                    enabled = rigReady,
                    onUpdateNorm = { nx, ny ->
                        val updated = euler.copy(
                            yawY = (nx * limit).coerceIn(selectedJoint.minDeg, selectedJoint.maxDeg),
                            pitchX = (-ny * limit).coerceIn(selectedJoint.minDeg, selectedJoint.maxDeg),
                        )
                        onPoseChange(currentPose.withJointEuler(selectedJoint.jointName, updated))
                    },
                )

                PoseLabeledSlider(
                    label = "Bend / Pitch (X)",
                    valueText = "${euler.pitchX.roundToInt()}°",
                    value = euler.pitchX,
                    range = selectedJoint.minDeg..selectedJoint.maxDeg,
                    enabled = rigReady,
                ) { v ->
                    onPoseChange(currentPose.withJointEuler(selectedJoint.jointName, euler.copy(pitchX = v)))
                }
                PoseLabeledSlider(
                    label = "Twist / Yaw (Y)",
                    valueText = "${euler.yawY.roundToInt()}°",
                    value = euler.yawY,
                    range = selectedJoint.minDeg..selectedJoint.maxDeg,
                    enabled = rigReady,
                ) { v ->
                    onPoseChange(currentPose.withJointEuler(selectedJoint.jointName, euler.copy(yawY = v)))
                }
                PoseLabeledSlider(
                    label = "Tilt / Roll (Z)",
                    valueText = "${euler.rollZ.roundToInt()}°",
                    value = euler.rollZ,
                    range = selectedJoint.minDeg..selectedJoint.maxDeg,
                    enabled = rigReady,
                ) { v ->
                    onPoseChange(currentPose.withJointEuler(selectedJoint.jointName, euler.copy(rollZ = v)))
                }

                OutlinedButton(
                    onClick = { onPoseChange(currentPose.withJointEuler(selectedJoint.jointName, EulerAnglesDeg())) },
                    enabled = rigReady && euler.isNonZero,
                ) {
                    Text("Zero ${selectedJoint.label}")
                }
            }

            PoseEditMode.PELVIS -> {
                val hips = currentPose.hipsOffset
                PoseLabeledSlider(
                    label = "Crouch / Hover Height (Y)",
                    valueText = String.format(Locale.US, "%+.2f m", hips.y),
                    value = hips.y,
                    range = -0.45f..0.35f,
                    enabled = rigReady,
                ) { y ->
                    onPoseChange(currentPose.copy(hipsOffset = hips.copy(y = y), builtIn = false))
                }
                PoseLabeledSlider(
                    label = "Hip Sway (Screen Left \u2194 Right)",
                    valueText = String.format(Locale.US, "%+.2f m", -hips.x),
                    value = -hips.x,
                    range = -0.35f..0.35f,
                    enabled = rigReady,
                ) { screenX ->
                    onPoseChange(currentPose.copy(hipsOffset = hips.copy(x = -screenX), builtIn = false))
                }
                PoseLabeledSlider(
                    label = "Step Offset (Back \u2194 Forward)",
                    valueText = String.format(Locale.US, "%+.2f m", -hips.z),
                    value = -hips.z,
                    range = -0.35f..0.35f,
                    enabled = rigReady,
                ) { fwd ->
                    onPoseChange(currentPose.copy(hipsOffset = hips.copy(z = -fwd), builtIn = false))
                }
                OutlinedButton(
                    onClick = { onPoseChange(currentPose.copy(hipsOffset = Vec3Meters(), builtIn = false)) },
                    enabled = rigReady && hips.isNonZero,
                ) {
                    Text("Center Pelvis")
                }
            }
        }

        // 4. Save Custom Pose Row
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            OutlinedTextField(
                value = customPoseName,
                onValueChange = { customPoseName = it },
                label = { Text("Save Pose Name") },
                placeholder = { Text("e.g. Cyber Hero Pose") },
                singleLine = true,
                modifier = Modifier.weight(1f),
            )
            Button(
                onClick = {
                    val finalName = customPoseName.trim().ifBlank { "Pose ${savedPoses.size + 1}" }
                    onSavePose(finalName)
                    customPoseName = ""
                },
                enabled = rigReady && !currentPose.isIdentity,
                colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
            ) {
                Text("Save")
            }
        }

        val activeSaved = savedPoses.firstOrNull { it.id == currentPose.id }
        if (activeSaved != null) {
            OutlinedButton(
                onClick = { onDeleteSavedPose(activeSaved.id) },
                modifier = Modifier.fillMaxWidth(),
            ) {
                Text("Delete Saved Pose \"${activeSaved.name}\"")
            }
        }
    }
}

@Composable
fun PhotoVideoBoothPanel(
    palette: CyberPalette,
    aspect: PhotoBoothAspectPreset,
    onSelectAspect: (PhotoBoothAspectPreset) -> Unit,
    backdrop: PhotoBoothBackdrop,
    onSelectBackdrop: (PhotoBoothBackdrop) -> Unit,
    sweep: TurntableSweepPreset,
    onSelectSweep: (TurntableSweepPreset) -> Unit,
    rendererReady: Boolean,
    isExporting: Boolean,
    exportProgress: Float,
    exportStatus: String,
    lastArtifact: ExportArtifact?,
    onCapturePng: () -> Unit,
    onExportGif: () -> Unit,
    onExportMp4: () -> Unit,
    onShareLastArtifact: (ExportArtifact) -> Unit,
) {
    Column(
        modifier = Modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Text(
            "PHOTO & TURNTABLE VIDEO BOOTH",
            color = palette.textPrimary,
            fontSize = 12.sp,
            fontWeight = FontWeight.ExtraBold,
            letterSpacing = 0.6.sp,
        )
        Text(
            "Export posed & animated characters as Transparent Cutout PNGs, looping GIF89a stickers, or H.264 Turntable MP4 videos.",
            color = palette.textPrimary.copy(alpha = 0.78f),
            fontSize = 11.sp,
        )

        // 1. Aspect Ratio Presets
        Text("Aspect Ratio Preset", fontSize = 11.sp, fontWeight = FontWeight.SemiBold, color = palette.textPrimary)
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            PhotoBoothAspectPreset.entries.forEach { item ->
                CreatorChip(
                    label = "${item.badge} ${item.label}",
                    selected = aspect == item,
                    enabled = !isExporting,
                ) {
                    onSelectAspect(item)
                }
            }
        }
        Text(
            "PNG ${aspect.photoWidth}×${aspect.photoHeight} · MP4 ${aspect.videoWidth}×${aspect.videoHeight} · GIF ${aspect.gifWidth}×${aspect.gifHeight}",
            fontSize = 10.5.sp,
            color = palette.textPrimary.copy(alpha = 0.68f),
        )

        // 2. Studio Backdrop Swatches
        Text("Backdrop / Cutout Mode", fontSize = 11.sp, fontWeight = FontWeight.SemiBold, color = palette.textPrimary)
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            PhotoBoothBackdrop.entries.forEach { bg ->
                val isSelected = backdrop == bg
                Row(
                    modifier = Modifier
                        .clip(RoundedCornerShape(10.dp))
                        .background(if (isSelected) palette.accent.copy(alpha = 0.22f) else palette.bgCard)
                        .border(
                            width = if (isSelected) 1.5.dp else 1.dp,
                            color = if (isSelected) palette.accent else palette.border,
                            shape = RoundedCornerShape(10.dp),
                        )
                        .clickable(enabled = !isExporting) { onSelectBackdrop(bg) }
                        .padding(horizontal = 10.dp, vertical = 7.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(14.dp)
                            .clip(CircleShape)
                            .background(
                                Brush.verticalGradient(
                                    listOf(Color(bg.previewTopArgb), Color(bg.previewBottomArgb))
                                )
                            )
                            .border(1.dp, Color.White.copy(alpha = 0.35f), CircleShape)
                    )
                    Text(
                        bg.label,
                        color = palette.textPrimary,
                        fontSize = 11.sp,
                        fontWeight = if (isSelected) FontWeight.Bold else FontWeight.Medium,
                    )
                }
            }
        }

        // 3. Turntable / Motion Sweep for GIF & MP4
        Text("Turntable / Motion Sweep (GIF & MP4)", fontSize = 11.sp, fontWeight = FontWeight.SemiBold, color = palette.textPrimary)
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            TurntableSweepPreset.entries.forEach { item ->
                CreatorChip(
                    label = "${item.label} (${item.durationSec}s)",
                    selected = sweep == item,
                    enabled = !isExporting,
                ) {
                    onSelectSweep(item)
                }
            }
        }

        // 4. Primary Export Actions
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Button(
                onClick = onCapturePng,
                enabled = rendererReady && !isExporting,
                modifier = Modifier.weight(1f),
                colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
            ) {
                Text(
                    if (backdrop.preservesAlpha) "Cutout PNG" else "Studio PNG",
                    fontSize = 11.5.sp,
                    fontWeight = FontWeight.Bold,
                )
            }
            Button(
                onClick = onExportGif,
                enabled = rendererReady && !isExporting,
                modifier = Modifier.weight(1f),
                colors = ButtonDefaults.buttonColors(containerColor = palette.accentDeep),
            ) {
                Text("Animated GIF", fontSize = 11.5.sp, fontWeight = FontWeight.Bold)
            }
        }

        Button(
            onClick = onExportMp4,
            enabled = rendererReady && !isExporting,
            modifier = Modifier.fillMaxWidth(),
            colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
        ) {
            Text(
                if (isExporting) "Rendering & Encoding (${(exportProgress * 100f).roundToInt()}%)…"
                else "Record Turntable Video (H.264 MP4)",
                fontWeight = FontWeight.ExtraBold,
            )
        }

        if (isExporting) {
            LinearProgressIndicator(
                progress = { exportProgress.coerceIn(0f, 1f) },
                modifier = Modifier.fillMaxWidth(),
                color = palette.accent,
            )
        }

        if (exportStatus.isNotBlank()) {
            Text(exportStatus, fontSize = 11.sp, color = palette.textPrimary.copy(alpha = 0.88f))
        }

        if (lastArtifact != null && !isExporting) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(10.dp))
                    .background(palette.bgCard)
                    .border(1.dp, palette.border, RoundedCornerShape(10.dp))
                    .padding(horizontal = 10.dp, vertical = 8.dp),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        lastArtifact.summary,
                        color = palette.textPrimary,
                        fontSize = 11.sp,
                        fontWeight = FontWeight.Bold,
                    )
                    Text(
                        if (lastArtifact.galleryUri != null) "Saved to Gallery (AvatarForge) · ${lastArtifact.file.name}"
                        else lastArtifact.file.name,
                        color = palette.textPrimary.copy(alpha = 0.68f),
                        fontSize = 10.sp,
                    )
                }
                Spacer(Modifier.width(8.dp))
                OutlinedButton(onClick = { onShareLastArtifact(lastArtifact) }) {
                    Text("Share", fontSize = 11.sp)
                }
            }
        }
    }
}

@Composable
private fun GizmoReticlePad2D(
    title: String,
    subtitle: String,
    normX: Float,
    normY: Float,
    accent: Color,
    bgCard: Color,
    border: Color,
    enabled: Boolean,
    onUpdateNorm: (Float, Float) -> Unit,
) {
    val latestCallback by rememberUpdatedState(onUpdateNorm)
    val latestEnabled by rememberUpdatedState(enabled)

    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(title, fontSize = 11.sp, fontWeight = FontWeight.SemiBold)
        Text(subtitle, fontSize = 10.sp, color = Color.White.copy(alpha = 0.68f))
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(132.dp)
                .clip(RoundedCornerShape(12.dp))
                .background(bgCard)
                .border(1.dp, border, RoundedCornerShape(12.dp))
                .pointerInput(Unit) {
                    detectTapGestures { pos ->
                        if (!latestEnabled || size.width <= 0 || size.height <= 0) return@detectTapGestures
                        val nx = ((pos.x / size.width.toFloat()) * 2f - 1f).coerceIn(-1f, 1f)
                        val ny = (1f - (pos.y / size.height.toFloat()) * 2f).coerceIn(-1f, 1f)
                        latestCallback(nx, ny)
                    }
                }
                .pointerInput(Unit) {
                    detectDragGestures { change, _ ->
                        change.consume()
                        if (!latestEnabled || size.width <= 0 || size.height <= 0) return@detectDragGestures
                        val nx = ((change.position.x / size.width.toFloat()) * 2f - 1f).coerceIn(-1f, 1f)
                        val ny = (1f - (change.position.y / size.height.toFloat()) * 2f).coerceIn(-1f, 1f)
                        latestCallback(nx, ny)
                    }
                }
        ) {
            Canvas(modifier = Modifier.matchParentSize()) {
                val cx = size.width * 0.5f
                val cy = size.height * 0.5f
                val gridColor = Color.White.copy(alpha = 0.08f)

                drawLine(gridColor, Offset(0f, cy), Offset(size.width, cy), strokeWidth = 1.2f)
                drawLine(gridColor, Offset(cx, 0f), Offset(cx, size.height), strokeWidth = 1.2f)
                drawLine(gridColor, Offset(0f, size.height * 0.25f), Offset(size.width, size.height * 0.25f), strokeWidth = 0.8f)
                drawLine(gridColor, Offset(0f, size.height * 0.75f), Offset(size.width, size.height * 0.75f), strokeWidth = 0.8f)
                drawLine(gridColor, Offset(size.width * 0.25f, 0f), Offset(size.width * 0.25f, size.height), strokeWidth = 0.8f)
                drawLine(gridColor, Offset(size.width * 0.75f, 0f), Offset(size.width * 0.75f, size.height), strokeWidth = 0.8f)

                val px = ((normX.coerceIn(-1f, 1f) + 1f) * 0.5f) * size.width
                val py = ((1f - normY.coerceIn(-1f, 1f)) * 0.5f) * size.height

                drawLine(accent.copy(alpha = 0.45f), Offset(cx, cy), Offset(px, py), strokeWidth = 2.2f)
                drawCircle(accent.copy(alpha = 0.25f), radius = 16.dp.toPx(), center = Offset(px, py))
                drawCircle(accent, radius = 7.dp.toPx(), center = Offset(px, py))
                drawCircle(Color.White, radius = 7.dp.toPx(), center = Offset(px, py), style = Stroke(width = 1.6f))
            }
        }
    }
}

@Composable
private fun PoseLabeledSlider(
    label: String,
    valueText: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    enabled: Boolean,
    onChange: (Float) -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth()) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(label, fontSize = 10.5.sp)
            Text(valueText, fontSize = 10.5.sp, fontWeight = FontWeight.Bold)
        }
        Slider(
            value = value.coerceIn(range.start, range.endInclusive),
            onValueChange = onChange,
            valueRange = range,
            enabled = enabled,
            modifier = Modifier.height(28.dp),
        )
    }
}

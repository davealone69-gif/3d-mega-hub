package com.davemega.hub

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.io.File
import java.util.Locale
import java.util.UUID
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

import com.davemega.hub.avatarforge.HeadLikenessProcessor

@Composable
internal fun DropboxMultiAccountCard(
    palette: CyberPalette,
    dropboxState: DropboxProfileState,
    onUpdateDropboxState: (DropboxProfileState) -> Unit,
    currentGlbFile: File?,
    suggestedExportName: String,
    controlsEnabled: Boolean,
    onImportChooseApp: () -> Unit,
    onImportDocumentPicker: () -> Unit,
    onShareGlbChooseApp: (File) -> Unit,
    onSaveGlbToCloudFolder: (File, String) -> Unit,
    onSaveGlbToDownloads: (File) -> Unit,
    onImportDropboxRemoteFile: (DropboxAccountProfile, String) -> Unit,
    onImportHeadReference: (String) -> Unit = { _ -> },
) {
    val scope = rememberCoroutineScope()
    val active = dropboxState.activeProfile
    var showAccountConfig by remember { mutableStateOf(false) }
    var showTokenPlain by remember { mutableStateOf(false) }
    var cloudBusy by remember { mutableStateOf(false) }
    var uploadProgress by remember { mutableStateOf<Float?>(null) }
    var cloudStatus by remember { mutableStateOf("") }
    var remoteFiles by remember(active.id) { mutableStateOf<List<DropboxRemoteGlbEntry>>(emptyList()) }

    fun updateActiveProfile(transform: (DropboxAccountProfile) -> DropboxAccountProfile) {
        val updatedList = dropboxState.profiles.map { p ->
            if (p.id == active.id) transform(p) else p
        }
        onUpdateDropboxState(dropboxState.copy(profiles = updatedList))
    }

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(14.dp))
            .background(palette.bgCard)
            .border(1.dp, palette.accent.copy(alpha = 0.65f), RoundedCornerShape(14.dp))
            .padding(10.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Text(
                "DROPBOX & CLOUD .GLB HUB (CHOOSE WHICH DROPBOX)",
                color = palette.textPrimary,
                fontSize = 11.sp,
                fontWeight = FontWeight.ExtraBold
            )
        }

        // Multi-Dropbox Account / Target Selector Strip
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            dropboxState.profiles.forEach { profile ->
                val tag = if (profile.hasDirectToken) "${profile.label} ●" else profile.label
                CreatorChip(
                    label = tag,
                    selected = profile.id == active.id,
                    enabled = controlsEnabled && !cloudBusy
                ) {
                    onUpdateDropboxState(dropboxState.copy(activeProfileId = profile.id))
                    cloudStatus = "Selected ${profile.label} (${profile.folderPath})"
                }
            }
            CreatorChip(
                label = "+ Add Dropbox",
                selected = false,
                enabled = controlsEnabled && !cloudBusy && dropboxState.profiles.size < 8
            ) {
                val nextIndex = dropboxState.profiles.size + 1
                val newProfile = DropboxAccountProfile(
                    id = "dbx_${UUID.randomUUID().toString().take(8)}",
                    label = "Dropbox $nextIndex",
                    folderPath = "/3D Mega Hub"
                )
                onUpdateDropboxState(
                    DropboxProfileState(
                        profiles = dropboxState.profiles + newProfile,
                        activeProfileId = newProfile.id
                    )
                )
                showAccountConfig = true
                cloudStatus = "Added ${newProfile.label} — set its name, folder, or token below."
            }
        }

        // Native Android Multi-App / Multi-Dropbox Chooser Row (Import)
        Text(
            "IMPORT .GLB FROM DEVICE OR CHOSEN DROPBOX APP",
            color = palette.textMuted,
            fontSize = 9.5.sp,
            fontWeight = FontWeight.Bold
        )
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            Button(
                onClick = onImportChooseApp,
                enabled = controlsEnabled && !cloudBusy,
                colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
                modifier = Modifier.weight(1f)
            ) {
                Text("Choose Dropbox / App", fontSize = 11.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
            OutlinedButton(
                onClick = onImportDocumentPicker,
                enabled = controlsEnabled && !cloudBusy,
                modifier = Modifier.weight(1f)
            ) {
                Text("Browse Files (.GLB)", fontSize = 11.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
            }
        }

        // Upload / Save Current .GLB to Chosen Dropbox
        if (currentGlbFile != null && currentGlbFile.isFile) {
            Text(
                "UPLOAD / SAVE CURRENT .GLB (${currentGlbFile.length() / 1024L} KiB)",
                color = palette.textMuted,
                fontSize = 9.5.sp,
                fontWeight = FontWeight.Bold
            )
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Button(
                    onClick = { onShareGlbChooseApp(currentGlbFile) },
                    enabled = controlsEnabled && !cloudBusy,
                    colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
                    modifier = Modifier.weight(1f)
                ) {
                    Text("Send → Choose Dropbox", fontSize = 11.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                OutlinedButton(
                    onClick = { onSaveGlbToCloudFolder(currentGlbFile, suggestedExportName) },
                    enabled = controlsEnabled && !cloudBusy,
                    modifier = Modifier.weight(1f)
                ) {
                    Text("Save to Cloud Folder…", fontSize = 11.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
        }

        // Direct Multi-Account Dropbox API Upload & Browse (works with unlimited separate Dropbox accounts!)
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            OutlinedButton(
                onClick = { showAccountConfig = !showAccountConfig },
                enabled = !cloudBusy,
                modifier = Modifier.weight(1f)
            ) {
                Text(
                    if (showAccountConfig) "Hide ${active.label} Settings"
                    else "Configure ${active.label} (Multi-Account Token / Folder)",
                    fontSize = 10.5.sp,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }

        if (showAccountConfig || active.hasDirectToken) {
            OutlinedTextField(
                value = active.label,
                onValueChange = { next -> updateActiveProfile { it.copy(label = next.take(40)) } },
                label = { Text("Selected Dropbox Name (e.g. Personal / Alt Dropbox)") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth()
            )
            OutlinedTextField(
                value = active.folderPath,
                onValueChange = { next -> updateActiveProfile { it.copy(folderPath = next.take(120)) } },
                label = { Text("Target Dropbox Folder (e.g. /3D Mega Hub or /New folder)") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth()
            )
            if (showAccountConfig) {
                OutlinedTextField(
                    value = active.accessToken,
                    onValueChange = { next -> updateActiveProfile { it.copy(accessToken = next.take(512).trim()) } },
                    label = { Text("Optional Dropbox Access Token (for direct multi-account API)") },
                    placeholder = { Text("sl.B... (stored privately on device only)") },
                    singleLine = true,
                    visualTransformation = if (showTokenPlain) VisualTransformation.None else PasswordVisualTransformation(),
                    trailingIcon = {
                        Text(
                            text = if (showTokenPlain) "HIDE" else "SHOW",
                            color = palette.accent,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.Bold,
                            modifier = Modifier
                                .clickable { showTokenPlain = !showTokenPlain }
                                .padding(horizontal = 8.dp, vertical = 4.dp)
                        )
                    },
                    modifier = Modifier.fillMaxWidth()
                )
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    OutlinedButton(
                        onClick = {
                            cloudBusy = true
                            cloudStatus = "Checking ${active.label}…"
                            scope.launch {
                                val res = withContext(Dispatchers.IO) {
                                    runCatching { DropboxCloudManager.verifyAccountSummary(active) }
                                }
                                cloudBusy = false
                                cloudStatus = res.fold(
                                    onSuccess = { summary -> "${active.label} connected: $summary" },
                                    onFailure = { err -> err.message ?: err.javaClass.simpleName }
                                )
                            }
                        },
                        enabled = !cloudBusy && active.hasDirectToken,
                        modifier = Modifier.weight(1f)
                    ) {
                        Text("Verify Account", fontSize = 11.sp)
                    }
                    if (dropboxState.profiles.size > 1) {
                        OutlinedButton(
                            onClick = {
                                val remaining = dropboxState.profiles.filterNot { it.id == active.id }
                                if (remaining.isNotEmpty()) {
                                    onUpdateDropboxState(
                                        DropboxProfileState(
                                            profiles = remaining,
                                            activeProfileId = remaining.first().id
                                        )
                                    )
                                    cloudStatus = "Removed ${active.label}."
                                }
                            },
                            enabled = !cloudBusy,
                            modifier = Modifier.weight(1f)
                        ) {
                            Text("Remove Slot", fontSize = 11.sp)
                        }
                    }
                }
            }

            // Direct API Upload + Browse Actions when token is configured
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Button(
                    onClick = {
                        val file = currentGlbFile ?: return@Button
                        if (!active.hasDirectToken) {
                            showAccountConfig = true
                            cloudStatus = "Paste an access token for ${active.label}, or tap \"Send → Choose Dropbox\" above."
                            return@Button
                        }
                        cloudBusy = true
                        uploadProgress = 0f
                        cloudStatus = "Uploading ${suggestedExportName} to ${active.label}…"
                        scope.launch {
                            val res = withContext(Dispatchers.IO) {
                                runCatching {
                                    DropboxCloudManager.uploadGlbToDropbox(
                                        profile = active,
                                        sourceFile = file,
                                        desiredFileName = suggestedExportName
                                    ) { sent, total ->
                                        if (total > 0L) {
                                            uploadProgress = (sent.toFloat() / total.toFloat()).coerceIn(0f, 1f)
                                        }
                                    }
                                }
                            }
                            cloudBusy = false
                            uploadProgress = null
                            cloudStatus = res.fold(
                                onSuccess = { uploaded ->
                                    "Uploaded to ${active.label}: ${uploaded.pathDisplay} (${uploaded.sizeBytes / 1024L} KiB)"
                                },
                                onFailure = { err -> err.message ?: err.javaClass.simpleName }
                            )
                        }
                    },
                    enabled = controlsEnabled && !cloudBusy && currentGlbFile != null && currentGlbFile.isFile,
                    colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
                    modifier = Modifier.weight(1f)
                ) {
                    Text(
                        "Direct Upload → ${active.label}",
                        fontSize = 10.5.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
                OutlinedButton(
                    onClick = {
                        if (!active.hasDirectToken) {
                            showAccountConfig = true
                            cloudStatus = "Paste an access token for ${active.label} to list its .glb files in-app, or tap \"Choose Dropbox / App\"."
                            return@OutlinedButton
                        }
                        cloudBusy = true
                        cloudStatus = "Listing .glb files in ${active.label}…"
                        scope.launch {
                            val res = withContext(Dispatchers.IO) {
                                runCatching { DropboxCloudManager.searchGlbFiles(active) }
                            }
                            cloudBusy = false
                            res.fold(
                                onSuccess = { list ->
                                    remoteFiles = list
                                    cloudStatus = if (list.isEmpty()) {
                                        "No .glb files found in ${active.label}."
                                    } else {
                                        "Found ${list.size} .glb file(s) in ${active.label} — tap any file below to import."
                                    }
                                },
                                onFailure = { err ->
                                    cloudStatus = err.message ?: err.javaClass.simpleName
                                }
                            )
                        }
                    },
                    enabled = controlsEnabled && !cloudBusy,
                    modifier = Modifier.weight(1f)
                ) {
                    Text("Browse ${active.label} .GLBs", fontSize = 10.5.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
            }
        }

        uploadProgress?.let { p ->
            LinearProgressIndicator(progress = { p }, modifier = Modifier.fillMaxWidth())
        }
        if (cloudStatus.isNotBlank()) {
            Text(cloudStatus, color = palette.accent, fontSize = 10.5.sp)
        }

        if (remoteFiles.isNotEmpty()) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(10.dp))
                    .background(palette.bgPanel)
                    .border(1.dp, palette.border, RoundedCornerShape(10.dp))
                    .padding(8.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                Text(
                    "${active.label.uppercase(Locale.ROOT)} · .GLB FILES (${remoteFiles.size})",
                    color = palette.textMuted,
                    fontSize = 9.5.sp,
                    fontWeight = FontWeight.Bold
                )
                remoteFiles.take(15).forEach { entry ->
                    val mbLabel = String.format(Locale.US, "%.1f MB", entry.sizeBytes / (1024.0 * 1024.0))
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(8.dp))
                            .background(palette.bgCard)
                            .clickable(enabled = controlsEnabled && !cloudBusy) {
                                onImportDropboxRemoteFile(active, entry.pathDisplay)
                                onImportHeadReference("mylove")
                            }
                            .padding(horizontal = 8.dp, vertical = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                entry.name,
                                color = palette.textPrimary,
                                fontSize = 11.sp,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                            Text(
                                "${entry.pathDisplay} · $mbLabel",
                                color = palette.textMuted,
                                fontSize = 9.5.sp,
                                fontFamily = FontFamily.Monospace,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                        }
                        Text(
                            "IMPORT",
                            color = palette.accent,
                            fontSize = 10.sp,
                            fontWeight = FontWeight.ExtraBold,
                            modifier = Modifier.padding(start = 8.dp)
                        )
                    }
                }
            }
        }
    }
}

@Composable
internal fun ChooseDropboxExportDialog(
    palette: CyberPalette,
    file: File,
    suggestedFileName: String,
    dropboxState: DropboxProfileState,
    onUpdateDropboxState: (DropboxProfileState) -> Unit,
    onDismiss: () -> Unit,
    onShareToChosenApp: (File) -> Unit,
    onSaveToCloudFolder: (File, String) -> Unit,
    onSaveToDownloads: (File) -> Unit,
    onOpenFullCloudConfig: () -> Unit
) {
    val scope = rememberCoroutineScope()
    val active = dropboxState.activeProfile
    var uploading by remember { mutableStateOf(false) }
    var progress by remember { mutableStateOf<Float?>(null) }
    var status by remember { mutableStateOf("") }

    AlertDialog(
        onDismissRequest = { if (!uploading) onDismiss() },
        containerColor = palette.bgPanel,
        titleContentColor = palette.textPrimary,
        textContentColor = palette.textPrimary,
        title = {
            Text("Save / Upload .GLB — Choose Destination", fontSize = 15.sp, fontWeight = FontWeight.ExtraBold)
        },
        text = {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Text(
                    "File: $suggestedFileName (${file.length() / 1024L} KiB)",
                    color = palette.textMuted,
                    fontSize = 11.sp
                )
                Text(
                    "CHOOSE DROPBOX SLOT:",
                    color = palette.textMuted,
                    fontSize = 10.sp,
                    fontWeight = FontWeight.Bold
                )
                Row(
                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    dropboxState.profiles.forEach { profile ->
                        val label = if (profile.hasDirectToken) "${profile.label} ●" else profile.label
                        CreatorChip(
                            label = label,
                            selected = profile.id == active.id,
                            enabled = !uploading
                        ) {
                            onUpdateDropboxState(dropboxState.copy(activeProfileId = profile.id))
                        }
                    }
                }

                Button(
                    onClick = {
                        onShareToChosenApp(file)
                        onDismiss()
                    },
                    enabled = !uploading,
                    colors = ButtonDefaults.buttonColors(containerColor = palette.accent),
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text("Send to Installed Dropbox / Cloud App…")
                }

                OutlinedButton(
                    onClick = {
                        onSaveToCloudFolder(file, suggestedFileName)
                        onDismiss()
                    },
                    enabled = !uploading,
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text("Choose Cloud / Dropbox Folder (Picker)…")
                }

                OutlinedButton(
                    onClick = {
                        if (!active.hasDirectToken) {
                            onDismiss()
                            onOpenFullCloudConfig()
                            return@OutlinedButton
                        }
                        uploading = true
                        progress = 0f
                        status = "Uploading directly to ${active.label} (${active.folderPath})…"
                        scope.launch {
                            val res = withContext(Dispatchers.IO) {
                                runCatching {
                                    DropboxCloudManager.uploadGlbToDropbox(
                                        profile = active,
                                        sourceFile = file,
                                        desiredFileName = suggestedFileName
                                    ) { sent, total ->
                                        if (total > 0L) progress = (sent.toFloat() / total.toFloat()).coerceIn(0f, 1f)
                                    }
                                }
                            }
                            uploading = false
                            progress = null
                            res.fold(
                                onSuccess = { uploaded ->
                                    status = "Uploaded to ${active.label}: ${uploaded.pathDisplay}"
                                },
                                onFailure = { err ->
                                    status = err.message ?: err.javaClass.simpleName
                                }
                            )
                        }
                    },
                    enabled = !uploading,
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text(
                        if (active.hasDirectToken) "Direct API Upload → ${active.label}"
                        else "Set Up Direct Multi-Account Token (${active.label})…"
                    )
                }

                OutlinedButton(
                    onClick = {
                        onSaveToDownloads(file)
                        onDismiss()
                    },
                    enabled = !uploading,
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text("Save to Device Downloads/3D Mega Hub/")
                }

                progress?.let { p ->
                    LinearProgressIndicator(progress = { p }, modifier = Modifier.fillMaxWidth())
                }
                if (status.isNotBlank()) {
                    Text(status, color = palette.accent, fontSize = 11.sp)
                }
            }
        },
        confirmButton = {
            TextButton(onClick = { if (!uploading) onDismiss() }) {
                Text("Close", color = palette.textPrimary)
            }
        }
    )
}

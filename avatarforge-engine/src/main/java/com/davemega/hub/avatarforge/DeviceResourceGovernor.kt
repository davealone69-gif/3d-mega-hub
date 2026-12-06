package com.davemega.hub.avatarforge

import android.app.ActivityManager
import android.content.Context
import android.os.Build
import android.os.PowerManager
import android.os.StatFs

/**
 * A measured snapshot of resources available to AvatarForge.
 *
 * This is a policy input, not a guarantee of available memory or frame rate. Android can reclaim
 * memory at any time, and thermal state can change after this snapshot; callers should refresh it
 * before starting a heavy generation job and after a job completes.
 */
enum class DeviceResourceState {
    NORMAL,
    LOW_MEMORY,
    LOW_STORAGE,
    THERMAL_LIMIT
}

data class DeviceResourceSnapshot(
    val state: DeviceResourceState,
    val availableRamBytes: Long,
    val totalRamBytes: Long,
    val availableStorageBytes: Long,
    val lowMemory: Boolean,
    val cpuCores: Int,
    val thermalStatus: Int?,
    /** available, unsupported (pre-API 29), unavailable (service missing), or error */
    val thermalStatusAvailability: String
) {
    val generationShouldBeDeferred: Boolean
        get() = lowMemory ||
            state == DeviceResourceState.LOW_MEMORY ||
            state == DeviceResourceState.LOW_STORAGE ||
            state == DeviceResourceState.THERMAL_LIMIT
}

/**
 * Android resource governor adapted from the Aaa avatar SDK.
 *
 * It deliberately does not claim to unload GPU/model memory itself. It reports current OS
 * measurements so the engine can choose a conservative render tier and refuse/defer expensive
 * work when the phone is under pressure.
 */
class DeviceResourceGovernor(private val context: Context) {
    fun snapshot(): DeviceResourceSnapshot {
        val manager = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        val memory = ActivityManager.MemoryInfo().also(manager::getMemoryInfo)
        val storage = StatFs(context.filesDir.absolutePath).availableBytes
        val powerManager = context.getSystemService(PowerManager::class.java)
        val (thermal, thermalAvailability) = when {
            Build.VERSION.SDK_INT < Build.VERSION_CODES.Q -> null to "unsupported"
            powerManager == null -> null to "unavailable"
            else -> runCatching { powerManager.currentThermalStatus }.fold(
                onSuccess = { it to "available" },
                onFailure = { null to "error" }
            )
        }
        val state = when {
            memory.lowMemory || memory.availMem < MIN_AVAILABLE_RAM_BYTES ->
                DeviceResourceState.LOW_MEMORY
            storage < MIN_AVAILABLE_STORAGE_BYTES ->
                DeviceResourceState.LOW_STORAGE
            thermal != null && thermal >= PowerManager.THERMAL_STATUS_EMERGENCY ->
                DeviceResourceState.THERMAL_LIMIT
            else -> DeviceResourceState.NORMAL
        }
        return DeviceResourceSnapshot(
            state = state,
            availableRamBytes = memory.availMem,
            totalRamBytes = memory.totalMem,
            availableStorageBytes = storage,
            lowMemory = memory.lowMemory,
            cpuCores = Runtime.getRuntime().availableProcessors(),
            thermalStatus = thermal,
            thermalStatusAvailability = thermalAvailability
        )
    }

    companion object {
        const val MIN_AVAILABLE_RAM_BYTES: Long = 1024L * 1024 * 1024
        const val MIN_AVAILABLE_STORAGE_BYTES: Long = 512L * 1024 * 1024
    }
}

package com.davemega.hub.avatarforge

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import java.io.File
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.Locale
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runInterruptible

data class AvatarForgeHealth(
    val nativeLibraryLoaded: Boolean,
    val abiVersion: Int? = null,
    val engineVersion: String? = null,
    val problem: String? = null,
) {
    val usable: Boolean get() = nativeLibraryLoaded && problem == null
}

data class AvatarGenerationResult(
    val file: File,
    val vertexCount: Int,
    val indexCount: Int,
    val triangleCount: Int,
    val submeshCount: Int,
    val jointCount: Int,
    val blendshapeCount: Int,
    val textureBytes: Long,
    val geometryBytes: Long,
    val peakFieldBytes: Long,
    val memoryBudgetBytes: Long,
    val promptMatchedAttributes: Int,
    val deformedMeshValidated: Boolean,
) {
    val glbBytes: Long get() = file.length()
    val promptMatchWarning: String?
        get() = if (promptMatchedAttributes == 0) {
            "AvatarForge's deterministic parser recognized no prompt attributes; review the defaults before using this avatar."
        } else null
}

data class AvatarAutoRigResult(
    val file: File,
    val vertexCount: Int,
    val indexCount: Int,
    val triangleCount: Int,
    val submeshCount: Int,
    val jointCount: Int,
    val animationCount: Int,
    val detectedHeightM: Float,
    val appliedScale: Float,
    val leftArmAngleDeg: Float,
    val rightArmAngleDeg: Float,
    val poseLabel: String,
    val flippedFacingZ: Boolean,
    val convertedZUp: Boolean,
    val deformedMeshValidated: Boolean,
) {
    val glbBytes: Long get() = file.length()
    fun summaryLine(): String {
        val normH = detectedHeightM * appliedScale
        val notes = buildList {
            if (flippedFacingZ) add("+Z→-Z aligned")
            if (convertedZUp) add("Z-up→Y-up")
        }.joinToString(", ")
        val suffix = if (notes.isNotEmpty()) " · $notes" else ""
        return String.format(
            Locale.US,
            "Auto-rigged %s (%.1f°/%.1f° arms) · %d joints · %d clips · %.2f m · %d KiB%s",
            poseLabel,
            leftArmAngleDeg,
            rightArmAngleDeg,
            jointCount,
            animationCount,
            normH,
            glbBytes / 1024L,
            suffix,
        )
    }
}

data class AvatarMotionBakeResult(
    val file: File,
    val sourceJoints: Int,
    val recognisedJoints: Int,
    val mappedJoints: Int,
    val animationsInFile: Int,
    val animationsAdded: Int,
    val totalAnimations: Int,
    val autoRiggedFirst: Boolean,
) {
    fun summaryLine(): String {
        val prefix = if (autoRiggedFirst) "Auto-rigged (71 joints) + retargeted" else "Retargeted"
        return "$prefix $animationsAdded/$animationsInFile clip(s) ($mappedJoints/$sourceJoints joints) · $totalAnimations total clips"
    }
}

/**
 * Renderer-independent host facade for the pinned AvatarForge C++ generation kernel.
 * Generation is a native, on-device operation; it is not run merely by opening the app.
 */
object AvatarForgeEngine {
    private const val EXPECTED_ABI_VERSION = 1
    private const val MIB = 1024L * 1024L
    const val DEFAULT_MEMORY_BUDGET_BYTES: Long = 1536L * MIB
    private const val MIN_MEMORY_BUDGET_BYTES = 512L * MIB

    private val cachedHealth: AvatarForgeHealth by lazy(LazyThreadSafetyMode.SYNCHRONIZED) {
        val load = runCatching { System.loadLibrary("mega_hub_avatarforge") }
        val loadError = load.exceptionOrNull()
        if (loadError != null) {
            AvatarForgeHealth(
                nativeLibraryLoaded = false,
                problem = "Native AvatarForge library could not load: ${loadError.message ?: loadError.javaClass.simpleName}",
            )
        } else {
            runCatching {
                val abi = NativeMethods.abiVersion()
                val version = NativeMethods.engineVersion()
                AvatarForgeHealth(
                    nativeLibraryLoaded = true,
                    abiVersion = abi,
                    engineVersion = version,
                    problem = if (abi != EXPECTED_ABI_VERSION) {
                        "AvatarForge ABI mismatch: app expects $EXPECTED_ABI_VERSION, native engine reports $abi"
                    } else null,
                )
            }.getOrElse { failure ->
                AvatarForgeHealth(
                    nativeLibraryLoaded = true,
                    problem = "AvatarForge native health check failed: ${failure.message ?: failure.javaClass.simpleName}",
                )
            }
        }
    }

    fun health(): AvatarForgeHealth = cachedHealth

    /**
     * Generates a GLB in app-private storage. The caller must keep the prompt/spec visible to the
     * user; resource checks are a conservative gate, not a promise that Android will not reclaim RAM.
     * Cancellation is cooperative at the kernel's callback safe points.
     */
    suspend fun generate(
        context: Context,
        spec: AvatarSpec,
        prompt: String = spec.prompt,
        outputName: String = "avatar-${spec.seed}-${System.currentTimeMillis()}.glb",
        requestedMemoryBudgetBytes: Long = DEFAULT_MEMORY_BUDGET_BYTES,
        preserveLiveRig: Boolean = true,
    ): AvatarGenerationResult = runInterruptible(Dispatchers.IO) {
        require(requestedMemoryBudgetBytes >= MIN_MEMORY_BUDGET_BYTES) {
            "AvatarForge generation budget must be at least 512 MiB"
        }
        val safePrompt = prompt.trim()
        require(safePrompt.isNotEmpty()) { "A non-empty avatar prompt is required" }
        require(safePrompt.length <= 500) { "Avatar prompt must be 500 characters or fewer" }
        spec.copy(prompt = safePrompt).requireGeneratable(safePrompt)

        val engineHealth = health()
        check(engineHealth.usable) {
            engineHealth.problem ?: "AvatarForge native engine is unavailable"
        }

        val appContext = context.applicationContext
        val resources = DeviceResourceGovernor(appContext).snapshot()
        check(!resources.generationShouldBeDeferred) {
            "AvatarForge generation deferred: ${resources.state}; available RAM=${resources.availableRamBytes} bytes, " +
                "free app storage=${resources.availableStorageBytes} bytes, thermal=${resources.thermalStatus ?: "unavailable"}"
        }
        val budget = minOf(requestedMemoryBudgetBytes, DEFAULT_MEMORY_BUDGET_BYTES, resources.availableRamBytes / 2)
        check(budget >= MIN_MEMORY_BUDGET_BYTES) {
            "AvatarForge generation deferred: measured RAM headroom only supports a ${budget / MIB} MiB engine budget"
        }

        require(outputName == File(outputName).name && outputName.endsWith(".glb", ignoreCase = true)) {
            "Output name must be a plain .glb filename inside app-private storage"
        }
        val directory = File(appContext.filesDir, "avatars")
        check(directory.isDirectory || directory.mkdirs()) { "Could not create the private avatar library directory" }
        val destination = File(directory, outputName)
        check(!destination.exists()) { "Avatar output already exists: $outputName" }
        val temporaryOutput = File.createTempFile("avatar-${spec.seed}-", ".glb.part", directory)

        val stats = try {
            NativeMethods.generate(
                ints = spec.packInts(),
                floats = spec.packFloats(),
                prompt = safePrompt,
                outputPath = temporaryOutput.absolutePath,
                memoryBudgetBytes = budget,
                adultModeConfirmed = spec.adultModeConfirmed,
                cancellationToken = NativeCancellationToken(),
                preserveLiveRig = preserveLiveRig,
            ).also { result ->
                check(result.size == 11) { "AvatarForge returned ${result.size} result fields; expected 11" }
                check(result.all { it >= 0L }) { "AvatarForge returned a negative statistic." }
                check(temporaryOutput.isFile && temporaryOutput.length() > 0L) {
                    "AvatarForge reported success but no non-empty GLB was written"
                }
                GlbValidator.validate(temporaryOutput)
                check(result[0] in 1..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid vertex count." }
                check(result[1] in 1..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid index count." }
                check(result[2] in 1..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid triangle count." }
                check(result[1] >= result[2] * 3L) { "AvatarForge index count is inconsistent with its triangle count." }
                check(result[3] in 1..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid submesh count." }
                check(result[8] <= budget) { "AvatarForge reported peak field memory above its assigned budget." }
                check(result[4] in 0..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid joint count." }
                check(result[5] in 0..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid blendshape count." }
                check(result[9] in 0..Int.MAX_VALUE.toLong()) { "AvatarForge returned an invalid prompt-match count." }
                check(result[10] == 1L) { "AvatarForge did not confirm post-skinning geometry and bounds validation." }
            }
        } catch (failure: Throwable) {
            temporaryOutput.delete()
            NativeMethods.clearLiveRig()
            throw failure
        }

        try {
            Files.move(temporaryOutput.toPath(), destination.toPath(), StandardCopyOption.ATOMIC_MOVE)
        } catch (failure: Exception) {
            temporaryOutput.delete()
            NativeMethods.clearLiveRig()
            throw IllegalStateException("Could not atomically publish the validated avatar GLB.", failure)
        }

        if (preserveLiveRig) {
            NativeMethods.bindLiveRigPath(destination.absolutePath)
        } else {
            NativeMethods.clearLiveRig()
        }

        AvatarGenerationResult(
            file = destination,
            vertexCount = stats[0].toInt(),
            indexCount = stats[1].toInt(),
            triangleCount = stats[2].toInt(),
            submeshCount = stats[3].toInt(),
            jointCount = stats[4].toInt(),
            blendshapeCount = stats[5].toInt(),
            textureBytes = stats[6],
            geometryBytes = stats[7],
            peakFieldBytes = stats[8],
            memoryBudgetBytes = budget,
            promptMatchedAttributes = stats[9].toInt(),
            deformedMeshValidated = stats[10] == 1L,
        )
    }

    /**
     * Auto-rigs an unrigged (or foreign-rigged) static A-pose / T-pose humanoid `.glb` on-device:
     * normalizes orientation & stature, fits the 71-joint AvatarForge skeleton, computes smooth
     * 4-bone geodesic LBS weights, bakes all 17 built-in animations, and preserves every original
     * submesh material & embedded PBR texture in the exported `.glb`.
     */
    suspend fun autoRig(
        context: Context,
        sourceGlb: File,
        outputName: String = buildRiggedFilename(sourceGlb.name),
        requestedMemoryBudgetBytes: Long = DEFAULT_MEMORY_BUDGET_BYTES,
        preserveLiveRig: Boolean = true,
    ): AvatarAutoRigResult = runInterruptible(Dispatchers.IO) {
        require(sourceGlb.isFile && sourceGlb.length() > 20L) {
            "Source GLB file is missing or empty"
        }
        val engineHealth = health()
        check(engineHealth.usable) {
            engineHealth.problem ?: "AvatarForge native engine is unavailable"
        }

        val appContext = context.applicationContext
        val resources = DeviceResourceGovernor(appContext).snapshot()
        val minAutoRigBudget = 192L * MIB
        val budget = minOf(requestedMemoryBudgetBytes, DEFAULT_MEMORY_BUDGET_BYTES, maxOf(minAutoRigBudget, resources.availableRamBytes / 2))

        require(outputName == File(outputName).name && outputName.endsWith(".glb", ignoreCase = true)) {
            "Output name must be a plain .glb filename inside app-private storage"
        }
        val directory = File(appContext.filesDir, "avatars")
        check(directory.isDirectory || directory.mkdirs()) { "Could not create the private avatar library directory" }
        val destination = File(directory, outputName)
        val temporaryOutput = File.createTempFile("autorig-", ".glb.part", directory)

        val stats = try {
            NativeMethods.autoRig(
                inputPath = sourceGlb.absolutePath,
                outputPath = temporaryOutput.absolutePath,
                memoryBudgetBytes = budget,
                cancellationToken = NativeCancellationToken(),
                preserveLiveRig = preserveLiveRig,
            ).also { result ->
                check(result.size == 13) { "AvatarForge autoRig returned ${result.size} fields; expected 13" }
                check(temporaryOutput.isFile && temporaryOutput.length() > 0L) {
                    "AvatarForge autoRig reported success but wrote an empty GLB"
                }
                GlbValidator.validate(temporaryOutput)
                check(result[0] > 0L && result[2] > 0L) { "Auto-rigged GLB reported invalid vertex/triangle counts" }
                check(result[4] == 71L) { "Expected 71 canonical humanoid joints, got ${result[4]}" }
                check(result[5] > 0L) { "Auto-rigged GLB reported 0 baked animations" }
                check(result[12] == 1L) { "Post-skinning deformed mesh validation was not confirmed" }
            }
        } catch (failure: Throwable) {
            temporaryOutput.delete()
            NativeMethods.clearLiveRig()
            throw failure
        }

        try {
            Files.move(temporaryOutput.toPath(), destination.toPath(), StandardCopyOption.REPLACE_EXISTING)
        } catch (failure: Exception) {
            temporaryOutput.delete()
            NativeMethods.clearLiveRig()
            throw IllegalStateException("Could not publish the auto-rigged GLB.", failure)
        }

        if (preserveLiveRig) {
            NativeMethods.bindLiveRigPath(destination.absolutePath)
        } else {
            NativeMethods.clearLiveRig()
        }

        val poseLabel = when (stats[10]) {
            1L -> "A-pose"
            2L -> "T-pose"
            else -> "Relaxed"
        }
        val flags = stats[11]
        AvatarAutoRigResult(
            file = destination,
            vertexCount = stats[0].toInt(),
            indexCount = stats[1].toInt(),
            triangleCount = stats[2].toInt(),
            submeshCount = stats[3].toInt(),
            jointCount = stats[4].toInt(),
            animationCount = stats[5].toInt(),
            detectedHeightM = stats[6].toFloat() / 1000f,
            appliedScale = stats[7].toFloat() / 1000f,
            leftArmAngleDeg = stats[8].toFloat() / 10f,
            rightArmAngleDeg = stats[9].toFloat() / 10f,
            poseLabel = poseLabel,
            flippedFacingZ = (flags and 1L) != 0L,
            convertedZUp = (flags and 2L) != 0L,
            deformedMeshValidated = stats[12] == 1L,
        )
    }

    /**
     * Retargets humanoid motions (including multi-figure showcase packs) from [motionGlb] onto
     * [targetGlb], auto-rigging [targetGlb] first if it has no AvatarForge skeleton, and writes a
     * self-contained multi-material `.glb` carrying all built-in + retargeted animations.
     */
    suspend fun importMotionsOntoGlb(
        context: Context,
        targetGlb: File,
        motionGlb: File,
        outputName: String = buildAnimatedFilename(targetGlb.name),
        requestedMemoryBudgetBytes: Long = DEFAULT_MEMORY_BUDGET_BYTES,
        preserveLiveRig: Boolean = false,
    ): AvatarMotionBakeResult = runInterruptible(Dispatchers.IO) {
        require(targetGlb.isFile && targetGlb.length() > 0L) { "Target GLB file does not exist or is empty." }
        require(motionGlb.isFile && motionGlb.length() > 0L) { "Motion GLB file does not exist or is empty." }
        GlbValidator.validate(targetGlb)
        GlbValidator.validate(motionGlb)

        val engineHealth = health()
        check(engineHealth.usable) {
            engineHealth.problem ?: "AvatarForge native engine is unavailable"
        }

        val appContext = context.applicationContext
        val resources = DeviceResourceGovernor(appContext).snapshot()
        val budget = maxOf(
            MIN_MEMORY_BUDGET_BYTES,
            minOf(requestedMemoryBudgetBytes, DEFAULT_MEMORY_BUDGET_BYTES, resources.availableRamBytes / 2),
        )

        require(outputName == File(outputName).name && outputName.endsWith(".glb", ignoreCase = true)) {
            "Output name must be a plain .glb filename inside app-private storage"
        }
        val directory = File(appContext.filesDir, "avatars")
        check(directory.isDirectory || directory.mkdirs()) { "Could not create the private avatar library directory" }
        val destination = File(directory, outputName)
        val temporaryOutput = File.createTempFile("motions-", ".glb.part", directory)

        val stats = try {
            NativeMethods.importMotionsOntoGlb(
                targetGlbPath = targetGlb.absolutePath,
                motionGlbPath = motionGlb.absolutePath,
                outputPath = temporaryOutput.absolutePath,
                memoryBudgetBytes = budget,
                cancellationToken = NativeCancellationToken(),
                preserveLiveRig = preserveLiveRig,
            ).also { result ->
                check(result.size == 7) { "Motion bake returned ${result.size} fields; expected 7" }
                check(temporaryOutput.isFile && temporaryOutput.length() > 0L) {
                    "Motion bake reported success but no non-empty GLB was written"
                }
                GlbValidator.validate(temporaryOutput)
            }
        } catch (failure: Throwable) {
            temporaryOutput.delete()
            NativeMethods.clearLiveRig()
            throw failure
        }

        try {
            Files.move(temporaryOutput.toPath(), destination.toPath(), StandardCopyOption.REPLACE_EXISTING)
        } catch (failure: Exception) {
            temporaryOutput.delete()
            NativeMethods.clearLiveRig()
            throw IllegalStateException("Could not atomically publish the motion-baked GLB.", failure)
        }
        if (preserveLiveRig) {
            NativeMethods.bindLiveRigPath(destination.absolutePath)
        }
        AvatarMotionBakeResult(
            file = destination,
            sourceJoints = stats[0].toInt(),
            recognisedJoints = stats[1].toInt(),
            mappedJoints = stats[2].toInt(),
            animationsInFile = stats[3].toInt(),
            animationsAdded = stats[4].toInt(),
            totalAnimations = stats[5].toInt(),
            autoRiggedFirst = stats[6] != 0L,
        )
    }

    private fun buildRiggedFilename(sourceName: String): String {
        val rawStem = sourceName.substringBeforeLast('.').replace(Regex("[^A-Za-z0-9_-]"), "-").trim('-').take(40)
        val cleanStem = rawStem.ifEmpty { "humanoid" }.removePrefix("rigged-")
        return "rigged-$cleanStem-${System.currentTimeMillis()}.glb"
    }

    private fun buildAnimatedFilename(sourceName: String): String {
        val rawStem = sourceName.substringBeforeLast('.').replace(Regex("[^A-Za-z0-9_-]"), "-").trim('-').take(36)
        val cleanStem = rawStem.ifEmpty { "avatar" }.removePrefix("animated-")
        return "animated-$cleanStem-${System.currentTimeMillis()}.glb"
    }

    /** Saves a `.glb` file into the public `Downloads/3D Mega Hub/` folder on Android 10+. */
    fun saveGlbToDownloads(
        context: Context,
        sourceGlb: File,
        displayName: String = sourceGlb.name,
    ): Uri {
        require(sourceGlb.isFile && sourceGlb.length() > 0L) { "GLB file is missing." }
        val safeName = File(displayName).name.let { if (it.endsWith(".glb", ignoreCase = true)) it else "$it.glb" }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            val resolver = context.contentResolver
            val collection = MediaStore.Downloads.EXTERNAL_CONTENT_URI
            val relativePath = "${Environment.DIRECTORY_DOWNLOADS}/3D Mega Hub/"
            val values = ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, safeName)
                put(MediaStore.MediaColumns.MIME_TYPE, "model/gltf-binary")
                put(MediaStore.MediaColumns.RELATIVE_PATH, relativePath)
                put(MediaStore.MediaColumns.IS_PENDING, 1)
            }
            val uri = resolver.insert(collection, values)
                ?: error("Could not create Downloads entry for $safeName")
            try {
                resolver.openOutputStream(uri, "wt")?.use { out ->
                    sourceGlb.inputStream().use { input -> input.copyTo(out) }
                } ?: error("Could not write $safeName to Downloads")
                resolver.update(uri, ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }, null, null)
                return uri
            } catch (failure: Throwable) {
                runCatching { resolver.delete(uri, null, null) }
                throw failure
            }
        }
        val dir = File(context.getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS) ?: context.filesDir, "3D Mega Hub")
        check(dir.isDirectory || dir.mkdirs()) { "Could not create app Downloads directory" }
        val target = File(dir, safeName)
        sourceGlb.copyTo(target, overwrite = true)
        return Uri.fromFile(target)
    }
}

private object NativeMethods {
    external fun abiVersion(): Int
    external fun engineVersion(): String
    external fun generate(
        ints: IntArray,
        floats: FloatArray,
        prompt: String,
        outputPath: String,
        memoryBudgetBytes: Long,
        adultModeConfirmed: Boolean,
        cancellationToken: NativeCancellationToken,
        preserveLiveRig: Boolean,
    ): LongArray
    external fun autoRig(
        inputPath: String,
        outputPath: String,
        memoryBudgetBytes: Long,
        cancellationToken: NativeCancellationToken,
        preserveLiveRig: Boolean,
    ): LongArray
    external fun importMotionsOntoGlb(
        targetGlbPath: String,
        motionGlbPath: String,
        outputPath: String,
        memoryBudgetBytes: Long,
        cancellationToken: NativeCancellationToken,
        preserveLiveRig: Boolean,
    ): LongArray
    external fun bindLiveRigPath(publishedPath: String)
    external fun clearLiveRig()
}

internal class NativeCancellationToken(
    private val ownerThread: Thread = Thread.currentThread(),
) {
    // JNI may poll this method from attached native worker threads. Check the
    // coroutine caller's thread, not the temporary Java Thread wrapper for a worker.
    fun shouldCancel(): Boolean = ownerThread.isInterrupted
}

package com.davemega.hub.avatarforge

import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale
import kotlin.math.ceil

/**
 * Fixed-size window of nanosecond samples used for frame-time statistics.
 *
 * It stores what was measured and nothing else: an empty window reports 0 samples and 0.0 for
 * every statistic, so a caller can never mistake "not measured yet" for "fast".
 */
class FrameSampleWindow(capacity: Int) {
    private val samples = LongArray(capacity.coerceAtLeast(1))
    private var size = 0
    private var next = 0

    fun add(valueNs: Long) {
        samples[next] = valueNs
        next = (next + 1) % samples.size
        if (size < samples.size) size++
    }

    fun count(): Int = size

    fun sumNs(): Long {
        var total = 0L
        for (index in 0 until size) total += samples[index]
        return total
    }

    /** Nearest-rank percentile in milliseconds. [percentile] is 0..100. */
    fun percentileMs(percentile: Double): Double {
        if (size == 0) return 0.0
        val sorted = samples.copyOf(size)
        sorted.sort()
        val rank = ceil(percentile / 100.0 * size).toInt().coerceIn(1, size)
        return sorted[rank - 1] / 1_000_000.0
    }

    fun maxMs(): Double {
        if (size == 0) return 0.0
        var largest = samples[0]
        for (index in 1 until size) if (samples[index] > largest) largest = samples[index]
        return largest / 1_000_000.0
    }

    /** Mean rate over the window: samples per second of accumulated sample time. */
    fun ratePerSecond(): Double {
        val total = sumNs()
        return if (size == 0 || total <= 0L) 0.0 else size * 1_000_000_000.0 / total
    }
}

/** Android PowerManager status names. These are ordinal states, not temperature readings in °C. */
object ThermalStatusNames {
    fun label(status: Int): String = when (status) {
        0 -> "NONE"
        1 -> "LIGHT"
        2 -> "MODERATE"
        3 -> "SEVERE"
        4 -> "CRITICAL"
        5 -> "EMERGENCY"
        6 -> "SHUTDOWN"
        else -> "UNKNOWN_$status"
    }
}

data class ThermalStatusSample(
    val uptimeMs: Long,
    val status: Int?,
    val availability: String
) {
    fun toJson(): JSONObject = JSONObject()
        .put("uptimeMs", uptimeMs)
        .put("status", status ?: JSONObject.NULL)
        .put("label", status?.let(ThermalStatusNames::label) ?: "UNAVAILABLE")
        .put("availability", availability)
}

/** Bounded timestamped thermal history: aggregate extrema alone can hide a transient hot state. */
class ThermalStatusHistory(private val capacity: Int = 1_200) {
    private val readings = ArrayList<ThermalStatusSample>()
    var truncated: Boolean = false
        private set

    fun add(sample: ThermalStatusSample) {
        readings += sample
        if (readings.size > capacity.coerceAtLeast(1)) {
            readings.removeAt(0)
            truncated = true
        }
    }

    fun snapshot(availability: String): ThermalBehavior =
        ThermalBehavior(availability, readings.toList(), truncated)
}

data class ThermalBehavior(
    val availability: String,
    val samples: List<ThermalStatusSample>,
    val historyTruncated: Boolean
) {
    private val measured: List<ThermalStatusSample> = samples.filter { it.status != null }
    val statusTransitions: Int = measured.zipWithNext().count { (a, b) -> a.status != b.status }
    val minimumStatus: Int? = measured.minOfOrNull { it.status!! }
    val maximumStatus: Int? = measured.maxOfOrNull { it.status!! }
    val firstStatus: Int? = measured.firstOrNull()?.status
    val lastStatus: Int? = measured.lastOrNull()?.status
    val windowMs: Long = if (samples.size < 2) 0L else
        (samples.last().uptimeMs - samples.first().uptimeMs).coerceAtLeast(0L)

    fun toJson(): JSONObject {
        val readings = JSONArray()
        samples.forEach { readings.put(it.toJson()) }
        return JSONObject()
            .put("source", "Android PowerManager.currentThermalStatus")
            .put("unit", "framework status ordinal; temperature in Celsius is not exposed here")
            .put("availability", availability)
            .put("sampleCount", samples.size)
            .put("measuredSampleCount", measured.size)
            .put("windowMs", windowMs)
            .put("firstStatus", firstStatus?.let(ThermalStatusNames::label) ?: JSONObject.NULL)
            .put("lastStatus", lastStatus?.let(ThermalStatusNames::label) ?: JSONObject.NULL)
            .put("minimumObservedStatus", minimumStatus?.let(ThermalStatusNames::label) ?: JSONObject.NULL)
            .put("maximumObservedStatus", maximumStatus?.let(ThermalStatusNames::label) ?: JSONObject.NULL)
            .put("statusTransitionCount", statusTransitions)
            .put("statusChanged", statusTransitions > 0)
            .put("historyTruncated", historyTruncated)
            .put("readings", readings)
    }

    fun summaryLine(): String {
        if (measured.isEmpty()) {
            return "Thermal: no readings ($availability; Android status unavailable/unsupported)"
        }
        val first = firstStatus?.let(ThermalStatusNames::label) ?: "unknown"
        val last = lastStatus?.let(ThermalStatusNames::label) ?: "unknown"
        val minimum = minimumStatus?.let(ThermalStatusNames::label) ?: "unknown"
        val maximum = maximumStatus?.let(ThermalStatusNames::label) ?: "unknown"
        val duration = String.format(Locale.US, "%.1f", windowMs / 1_000.0)
        val trend = if (measured.size < 2) " · trend not measured" else " · $statusTransitions transition(s)"
        val truncation = if (historyTruncated) " · earlier readings truncated" else ""
        return "Thermal: ${measured.size} status sample(s) over ${duration}s · $first → $last · observed $minimum–$maximum$trend$truncation"
    }
}

data class MemoryBehavior(
    val sampleCount: Int,
    val windowMs: Long,
    val nativeHeapPeakBytes: Long,
    val javaHeapPeakBytes: Long,
    val availableRamBytes: Long,
    val minimumAvailableRamBytes: Long,
    val totalRamBytes: Long,
    val lowMemoryObserved: Boolean
) {
    fun toJson(nativeHeapBytes: Long, javaHeapBytes: Long): JSONObject = JSONObject()
        .put("source", "Android Debug native heap + Runtime Java heap + ActivityManager system RAM")
        .put("sampleCount", sampleCount)
        .put("windowMs", windowMs)
        .put("nativeHeapAllocatedBytes", nativeHeapBytes)
        .put("nativeHeapPeakBytes", nativeHeapPeakBytes)
        .put("javaHeapUsedBytes", javaHeapBytes)
        .put("javaHeapPeakBytes", javaHeapPeakBytes)
        .put("deviceAvailableRamBytes", availableRamBytes)
        .put("deviceMinimumAvailableRamBytes", minimumAvailableRamBytes)
        .put("deviceTotalRamBytes", totalRamBytes)
        .put("lowMemoryObserved", lowMemoryObserved)

    fun summaryLine(nativeHeapBytes: Long, javaHeapBytes: Long): String {
        fun mib(bytes: Long): String = if (bytes < 0L) "unavailable" else
            String.format(Locale.US, "%.1f MiB", bytes / (1024.0 * 1024.0))
        return "Memory: Java ${mib(javaHeapBytes)} now / ${mib(javaHeapPeakBytes)} peak · " +
            "native ${mib(nativeHeapBytes)} now / ${mib(nativeHeapPeakBytes)} peak · " +
            "system RAM ${mib(availableRamBytes)} available / ${mib(minimumAvailableRamBytes)} minimum of ${mib(totalRamBytes)} · " +
            "$sampleCount sample(s), ${windowMs / 1_000L}s · low-memory=${if (lowMemoryObserved) "observed" else "not observed"}"
    }
}

data class MorphResponseEvidence(
    val status: String,
    val channel: String?,
    val testWeight: Double,
    val verticesTested: Int,
    val verticesAffected: Int,
    val maxDisplacementModelUnits: Double,
    val rmsDisplacementModelUnits: Double,
    val method: String,
    val nativeResultCode: Int?
) {
    fun toJson(): JSONObject = JSONObject()
        .put("status", status)
        .put("channel", channel ?: JSONObject.NULL)
        .put("testWeight", testWeight)
        .put("verticesTested", verticesTested)
        .put("verticesAffected", verticesAffected)
        .put("maxDisplacementModelUnits", finite(maxDisplacementModelUnits))
        .put("rmsDisplacementModelUnits", finite(rmsDisplacementModelUnits))
        .put("method", method)
        .put("nativeResultCode", nativeResultCode ?: JSONObject.NULL)

    fun summaryLine(): String = when (status) {
        "measured_response" -> "Morph response: $channel @ $testWeight moved $verticesAffected/$verticesTested vertices · " +
            "max ${fmt(maxDisplacementModelUnits)} / RMS ${fmt(rmsDisplacementModelUnits)} model units · $method"
        "measured_no_response" -> "Morph response: $channel @ $testWeight measured no vertex movement ($verticesTested tested) · $method"
        "unsupported" -> "Morph response: not supported by this asset/renderer; no displacement measurement was made"
        else -> "Morph response: not measured${nativeResultCode?.let { " (native result $it)" } ?: ""}"
    }

    companion object {
        private const val NATIVE_LAYOUT_VERSION = 1.0
        private const val AF_ERR_UNSUPPORTED = -3

        fun fromNative(values: DoubleArray?, assetFormat: String): MorphResponseEvidence {
            val method = if (assetFormat == "AFHKIT01") {
                "AFHKIT01 sparse jawOpen target deltas at full weight"
            } else {
                "CPU parity evaluation of packed AvatarForge face kernels at loaded vertices"
            }
            if (values == null || values.size != 7 || values[0] != NATIVE_LAYOUT_VERSION ||
                values.any { !it.isFinite() } ||
                (1..4).any { values[it] != values[it].toInt().toDouble() } ||
                (values[1] == 0.0 && (values[2] !in 0.0..51.0 || values[3] <= 0.0 ||
                    values[4] < 0.0 || values[4] > values[3] || values[5] < 0.0 || values[6] < 0.0 ||
                    values[6] > values[5] || (values[4] > 0.0 && values[5] <= 1.0e-8)))
            ) {
                return MorphResponseEvidence("not_measured", null, 1.0, 0, 0, -1.0, -1.0,
                    "$method (native evidence unavailable)", null)
            }
            val resultCode = values[1].toInt()
            val channel = if (values[2].toInt() >= 0) "jawOpen" else null
            val tested = values[3].toInt().coerceAtLeast(0)
            val affected = values[4].toInt().coerceAtLeast(0)
            val maximum = values[5].takeIf(Double::isFinite) ?: -1.0
            val rms = values[6].takeIf(Double::isFinite) ?: -1.0
            val status = when {
                resultCode == 0 && affected > 0 -> "measured_response"
                resultCode == 0 -> "measured_no_response"
                resultCode == AF_ERR_UNSUPPORTED -> "unsupported"
                else -> "not_measured"
            }
            return MorphResponseEvidence(status, channel, 1.0, tested, affected, maximum, rms, method, resultCode)
        }

        private fun finite(value: Double): Double = if (value.isFinite()) value else -1.0
        private fun fmt(value: Double): String = if (!value.isFinite() || value < 0.0) "unavailable" else
            String.format(Locale.US, "%.6f", value)
    }
}

/**
 * One measured snapshot of the native AvatarForge GLES renderer.
 *
 * Nothing in this class is estimated from a nominal refresh rate or from the frame delta handed
 * to the animation system. Frame statistics come from `System.nanoTime()` around the native render
 * call and between successful EGL presents; native durations come from `steady_clock` inside the
 * renderer; counts come from the renderer's own statistics. Durations that have not been measured
 * are reported as -1.0, and GPU byte figures are the sizes the renderer requested from the driver,
 * not physical GPU memory.
 *
 * Every requested frame is counted exactly once: `framesRequested = framesPresented +
 * framesNotPresented + framesCutOffByShutdown`. A cut-off frame is one whose swap failed after
 * Android had already asked the session to stop and released the Surface; it is not an error, so
 * [eglErrorFrames] and [errorCount] cover only failures while the session was meant to be rendering.
 */
data class RendererTelemetry(
    val backend: String,
    val apiVersion: String,
    val deviceName: String,
    val assetName: String,
    val assetFormat: String,
    val assetBytes: Long,
    val surfaceWidth: Int,
    val surfaceHeight: Int,
    val uptimeMs: Long,
    val framesRequested: Long,
    val framesPresented: Long,
    val framesNotPresented: Long,
    val framesWithoutValidContent: Long,
    val stallEvents: Int,
    val framesCutOffByShutdown: Int,
    val shutdownEglError: Int,
    val frameSamples: Int,
    val fps: Double,
    val frameIntervalP50Ms: Double,
    val frameIntervalP95Ms: Double,
    val frameIntervalP99Ms: Double,
    val frameIntervalMaxMs: Double,
    val renderCallP50Ms: Double,
    val renderCallP95Ms: Double,
    val renderCallMaxMs: Double,
    val lastCpuMs: Double,
    val lastSwapMs: Double,
    val drawCalls: Int,
    val trianglesDrawn: Int,
    val verticesUploaded: Int,
    val modelVertices: Int,
    val modelTriangles: Int,
    val submeshes: Int,
    val joints: Int,
    val assetImportMs: Double,
    val importTimingMethod: String,
    val morphResponse: MorphResponseEvidence,
    val initialPoseMs: Double,
    val rendererInitMs: Double,
    val nativeCreateMs: Double,
    val firstFrameMs: Double,
    val textureBytes: Long,
    val geometryBytes: Long,
    val renderTargetBytes: Long,
    val msaaSamples: Int,
    val shadowMapSize: Int,
    val bloomLevels: Int,
    val qualityLevel: Int,
    val glErrorFrames: Int,
    val lastGlError: Int,
    val eglErrorFrames: Int,
    val failedDrawCalls: Int,
    val cameraYawDeg: Double,
    val cameraPitchDeg: Double,
    val cameraDistanceM: Double,
    val nativeHeapBytes: Long,
    val javaHeapBytes: Long,
    val memoryBehavior: MemoryBehavior,
    val thermalBehavior: ThermalBehavior,
    val nativeSessionsCreated: Long,
    val nativeSessionsDestroyed: Long
) {
    /** Legacy key retained for GLB consumers; AFHKIT01 imports are never mislabeled as GLB. */
    val glbImportMs: Double get() = if (assetFormat == "GLB") assetImportMs else -1.0
    val afhumanKitImportMs: Double get() = if (assetFormat == "AFHKIT01") assetImportMs else -1.0

    val errorCount: Int
        get() = glErrorFrames + eglErrorFrames + failedDrawCalls

    fun toJson(): JSONObject = JSONObject()
        .put("schema", SCHEMA)
        .put("backend", backend)
        .put("apiVersion", apiVersion)
        .put("deviceName", deviceName)
        .put("asset", assetName)
        .put("assetFormat", assetFormat)
        .put("assetBytes", assetBytes)
        .put("surfaceWidth", surfaceWidth)
        .put("surfaceHeight", surfaceHeight)
        .put("uptimeMs", uptimeMs)
        .put("framesRequested", framesRequested)
        .put("framesPresented", framesPresented)
        .put("framesNotPresented", framesNotPresented)
        .put("framesWithoutValidContent", framesWithoutValidContent)
        .put("stallEvents", stallEvents)
        .put("framesCutOffByShutdown", framesCutOffByShutdown)
        .put("shutdownEglError", "0x" + shutdownEglError.toString(16))
        .put("frameSamples", frameSamples)
        .put("fps", finite(fps))
        .put("frameIntervalP50Ms", finite(frameIntervalP50Ms))
        .put("frameIntervalP95Ms", finite(frameIntervalP95Ms))
        .put("frameIntervalP99Ms", finite(frameIntervalP99Ms))
        .put("frameIntervalMaxMs", finite(frameIntervalMaxMs))
        .put("renderCallP50Ms", finite(renderCallP50Ms))
        .put("renderCallP95Ms", finite(renderCallP95Ms))
        .put("renderCallMaxMs", finite(renderCallMaxMs))
        .put("lastCpuMs", finite(lastCpuMs))
        .put("lastSwapMs", finite(lastSwapMs))
        .put("drawCalls", drawCalls)
        .put("trianglesDrawn", trianglesDrawn)
        .put("verticesUploaded", verticesUploaded)
        .put("modelVertices", modelVertices)
        .put("modelTriangles", modelTriangles)
        .put("submeshes", submeshes)
        .put("joints", joints)
        .put("assetImportMs", finite(assetImportMs))
        .put("assetImportStatus", if (assetImportMs >= 0.0) "measured" else "not_measured")
        .put("assetImportMethod", importTimingMethod)
        .put("glbImportMs", finite(glbImportMs))
        .put("afhumanKitImportMs", finite(afhumanKitImportMs))
        .put("morphResponse", morphResponse.toJson())
        .put("initialPoseMs", finite(initialPoseMs))
        .put("rendererInitMs", finite(rendererInitMs))
        .put("nativeCreateMs", finite(nativeCreateMs))
        .put("firstFrameMs", finite(firstFrameMs))
        .put("textureBytesRequested", textureBytes)
        .put("geometryBytesRequested", geometryBytes)
        .put("renderTargetBytesRequested", renderTargetBytes)
        .put("msaaSamples", msaaSamples)
        .put("shadowMapSize", shadowMapSize)
        .put("bloomLevels", bloomLevels)
        .put("qualityLevel", qualityLevel)
        .put("glErrorFrames", glErrorFrames)
        .put("lastGlError", "0x" + lastGlError.toString(16))
        .put("eglErrorFrames", eglErrorFrames)
        .put("failedDrawCalls", failedDrawCalls)
        .put("errorCount", errorCount)
        .put("cameraYawDeg", finite(cameraYawDeg))
        .put("cameraPitchDeg", finite(cameraPitchDeg))
        .put("cameraDistanceM", finite(cameraDistanceM))
        .put("nativeHeapBytes", nativeHeapBytes)
        .put("javaHeapBytes", javaHeapBytes)
        .put("memoryBehavior", memoryBehavior.toJson(nativeHeapBytes, javaHeapBytes))
        .put("thermalBehavior", thermalBehavior.toJson())
        .put("nativeSessionsCreated", nativeSessionsCreated)
        .put("nativeSessionsDestroyed", nativeSessionsDestroyed)

    /** Human-readable lines for the on-screen diagnostics panel. */
    fun summaryLines(): List<String> {
        val frameLine = if (frameSamples == 0) {
            "Frame rate: not measured yet ($framesPresented presented)"
        } else {
            "Frame rate: ${fmt(fps, 1)} FPS over the last $frameSamples frames · interval p50 ${fmt(frameIntervalP50Ms, 1)} / " +
                "p95 ${fmt(frameIntervalP95Ms, 1)} / p99 ${fmt(frameIntervalP99Ms, 1)} / max ${fmt(frameIntervalMaxMs, 1)} ms"
        }
        return listOf(
            "$backend · $apiVersion · $deviceName · ${surfaceWidth}x$surfaceHeight",
            frameLine,
            "Render call: p50 ${fmt(renderCallP50Ms, 1)} / p95 ${fmt(renderCallP95Ms, 1)} / max ${fmt(renderCallMaxMs, 1)} ms · " +
                "last frame CPU ${fmt(lastCpuMs, 1)} ms + swap ${fmt(lastSwapMs, 1)} ms",
            "Frames: $framesPresented presented · $framesNotPresented not presented · " +
                "$framesWithoutValidContent without valid content · $stallEvents stall(s)" +
                (if (framesCutOffByShutdown > 0) " · $framesCutOffByShutdown cut off by surface shutdown" else ""),
            "Scene: $drawCalls draw calls · $trianglesDrawn triangles drawn · model $modelTriangles triangles / " +
                "$modelVertices vertices · $submeshes submeshes · $joints joints",
            "Load: $assetFormat import ${duration(assetImportMs)} (${importTimingMethod}) · renderer init ${duration(rendererInitMs)} · " +
                "first frame ${duration(firstFrameMs)} · ${assetBytes / 1024L} KiB file",
            morphResponse.summaryLine(),
            "GPU bytes requested: textures ${mib(textureBytes)} · geometry ${mib(geometryBytes)} · " +
                "render targets ${mib(renderTargetBytes)} (MSAA ${msaaSamples}x, shadow $shadowMapSize, bloom $bloomLevels, tier $qualityLevel)",
            memoryBehavior.summaryLine(nativeHeapBytes, javaHeapBytes),
            thermalBehavior.summaryLine(),
            "Errors: $glErrorFrames GL-error frame(s) (last 0x${lastGlError.toString(16)}) · " +
                "$eglErrorFrames EGL swap failure(s) · $failedDrawCalls failed draw(s)",
            "Camera: yaw ${fmt(cameraYawDeg, 1)}° · pitch ${fmt(cameraPitchDeg, 1)}° · distance ${fmt(cameraDistanceM, 3)} m",
            "Native sessions: $nativeSessionsCreated created · $nativeSessionsDestroyed destroyed"
        )
    }

    companion object {
        const val SCHEMA = "com.davemega.hub.renderer-telemetry.v2"

        private fun finite(value: Double): Double = if (value.isNaN() || value.isInfinite()) -1.0 else value
        private fun fmt(value: Double, decimals: Int): String = String.format(Locale.US, "%.${decimals}f", value)
        private fun duration(milliseconds: Double): String =
            if (milliseconds < 0.0) "not measured" else "${fmt(milliseconds, 1)} ms"
        private fun mib(bytes: Long): String = "${fmt(bytes / (1024.0 * 1024.0), 1)} MiB"
    }
}

/** Process-wide native renderer session accounting, readable with no live renderer. */
object AvatarForgeRendererRuntime {
    init {
        System.loadLibrary("mega_hub_avatarforge")
    }

    data class SessionCounters(val created: Long, val destroyed: Long) {
        /** Native sessions (renderer + engine + ANativeWindow) that have not been released. */
        val live: Long get() = created - destroyed
    }

    private external fun nativeSessionCounters(): LongArray

    fun sessionCounters(): SessionCounters {
        val values = nativeSessionCounters()
        check(values.size == 2) { "AvatarForge returned ${values.size} session counters; expected 2." }
        return SessionCounters(values[0], values[1])
    }
}

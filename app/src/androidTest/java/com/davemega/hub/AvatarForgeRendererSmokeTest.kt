package com.davemega.hub

import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Rect
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.PixelCopy
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import androidx.test.uiautomator.By
import androidx.test.uiautomator.UiDevice
import androidx.test.uiautomator.Until
import com.davemega.hub.avatarforge.AfHumanKitValidator
import com.davemega.hub.avatarforge.AvatarForgeRendererRuntime
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import com.davemega.hub.avatarforge.DiagnosticDownloads
import com.davemega.hub.avatarforge.EvidenceIdentity
import com.davemega.hub.avatarforge.RendererTelemetry
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import org.junit.After
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class AvatarForgeRendererSmokeTest {
    @Before
    fun enableDiagnosticDownloadsForSmokeVerification() {
        DiagnosticDownloads.instrumentationExportEnabled = true
    }
    /**
     * Every test hands the next one an idle GPU. A viewport left open keeps drawing; with a
     * million-triangle avatar on a software-rendered emulator that is several seconds of GPU time
     * per frame, which starved the next test's window until Android ended the run with an
     * input-dispatch timeout (keyDispatchingTimedOut).
     */
    @After
    fun closeTheAppAndWaitForTheRendererToBeReleased() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        instrumentation.runOnMainSync {
            val monitor = ActivityLifecycleMonitorRegistry.getInstance()
            Stage.values().filter { it != Stage.DESTROYED }.forEach { stage ->
                monitor.getActivitiesInStage(stage).forEach { it.finish() }
            }
        }
        val deadline = SystemClock.elapsedRealtime() + 120_000L
        var counters = AvatarForgeRendererRuntime.sessionCounters()
        while (counters.live != 0L && SystemClock.elapsedRealtime() < deadline) {
            SystemClock.sleep(250L)
            counters = AvatarForgeRendererRuntime.sessionCounters()
        }
        android.util.Log.i("AvatarForge", "TEST_CLEANUP_EVIDENCE created=${counters.created} destroyed=${counters.destroyed} live=${counters.live}")
    }

    @Test
    fun importedBundledGlbUsesAvatarForgeGlesAndProducesVisibleGeometry() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val directory = File(context.filesDir, "avatars")
        assertTrue("Could not create app-private avatar test directory", directory.isDirectory || directory.mkdirs())
        val glb = File(directory, "avatarforge-renderer-smoke.glb")
        context.assets.open("models/female.glb").use { source ->
            FileOutputStream(glb).use { target -> source.copyTo(target) }
        }
        assertTrue("Bundled smoke GLB is empty", glb.length() > 0L)
        verifyImportedGlbThroughTheApp(glb)
    }

    @Test(timeout = 300_000)
    fun cc0AfHumanKitLoadsThroughProductionSurfaceViewAndExposesFaceChannels() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val directory = File(context.filesDir, "avatars")
        assertTrue("Could not create app-private avatar test directory", directory.isDirectory || directory.mkdirs())
        val kit = File(directory, "afhuman-runtime-smoke.afhuman")
        instrumentation.context.assets.open("af_human_kit.bin").use { source ->
            FileOutputStream(kit).use { target -> source.copyTo(target) }
        }
        assertTrue("Android instrumentation asset was not AFHKIT01", AfHumanKitValidator.isAfHumanKit(kit))
        val header = AfHumanKitValidator.validate(kit)
        assertTrue("AFHKIT01 fixture must contain all 100 source morph targets", header.morphCount == 100L)
        assertTrue("AFHKIT01 fixture exceeds the bounded bundle size", header.bundleBytes <= AfHumanKitValidator.MAX_BUNDLE_BYTES)
        verifyImportedGlbThroughTheApp(kit, expectAfHumanKit = true)
    }

    @Test
    fun requiredWebpTextureExtensionIsDecodedAndRenderedByAvatarForge() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val directory = File(context.filesDir, "avatars")
        assertTrue("Could not create app-private avatar test directory", directory.isDirectory || directory.mkdirs())
        val glb = File(directory, "avatarforge-webp-extension-smoke.glb")
        writeTexturedTriangleFixture(glb, webp = true)
        assertTrue("Generated WebP GLB fixture is empty", glb.length() > 0L)
        verifyImportedGlbThroughTheApp(glb)
    }

    /**
     * A plain JPEG base-colour texture, with no extension: what most downloaded models carry (all
     * six GLB files of the owner's second reference folder do). The engine has its own PNG decoder
     * only; JPEG goes through the Android platform decoder, like WebP. Until 2026-11-15 no test
     * showed that a JPEG texture reaches the screen.
     */
    @Test
    fun jpegTextureIsDecodedAndRenderedByAvatarForge() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val directory = File(context.filesDir, "avatars")
        assertTrue("Could not create app-private avatar test directory", directory.isDirectory || directory.mkdirs())
        val glb = File(directory, "avatarforge-jpeg-texture-smoke.glb")
        writeTexturedTriangleFixture(glb, webp = false)
        assertTrue("Generated JPEG GLB fixture is empty", glb.length() > 0L)
        verifyImportedGlbThroughTheApp(glb)
    }

    @Test(timeout = 720_000)
    fun generatedAvatarDebugDiagnosticVerifiesImportedGlesPixels() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val device = UiDevice.getInstance(instrumentation)
        context.getSharedPreferences("mega_hub", 0).edit()
            .remove("avatar_uri")
            .remove("avatar_name")
            .commit()
        val prefs = context.getSharedPreferences("avatarforge_renderer_smoke", 0)
        prefs.edit().clear().commit()

        val launch = Intent(context, MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
            .putExtra(EXTRA_OPEN_AVATAR_STUDIO, true)
        val activity = instrumentation.startActivitySync(launch)
        assertNotNull("MainActivity did not launch for the generated-avatar diagnostic", activity)

        val button = By.text("Run generated-avatar GLES diagnostic")
        assertTrue("Debug-only generated-avatar diagnostic button is missing",
            device.wait(Until.hasObject(button), 20_000))
        val diagnosticButton = device.findObject(button)
        assertNotNull("Generated-avatar diagnostic button disappeared", diagnosticButton)
        diagnosticButton!!.click()

        // This exercises the complete native generation -> validated GLB export -> GLES import
        // path. On software-rendered CI emulators native generation can take substantially longer
        // than on a physical device; keep a bounded 10-minute budget rather than misreporting a
        // still-running native generation as a renderer failure after five minutes.
        val generationStartedAt = SystemClock.elapsedRealtime()
        val deadline = generationStartedAt + 600_000L
        while (SystemClock.elapsedRealtime() < deadline) {
            val status = prefs.getString("status", "")
            if (status == "PIXELS_VERIFIED" || status == "FAILED") break
            SystemClock.sleep(500L)
        }

        val status = prefs.getString("status", "")
        assertTrue(
            "Generated-avatar in-app GLES diagnostic did not verify visible geometry within the 10-minute generation budget. elapsedMs=${SystemClock.elapsedRealtime() - generationStartedAt} status=$status error=${prefs.getString("error", "")} generation=${prefs.getString("generation_report", "")}",
            status == "PIXELS_VERIFIED"
        )
        val report = prefs.getString("generation_report", "") ?: ""
        assertTrue("Seed-1337 native generation report is missing or validation failed: $report",
            report.contains("seed=1337") && report.contains("deformed_mesh_validated=true"))
        fun generatedMetric(name: String): Long =
            Regex("""\b${Regex.escape(name)}=(\d+)\b""")
                .find(report)?.groupValues?.getOrNull(1)?.toLongOrNull() ?: 0L
        assertTrue("Generated avatar did not report live vertex count: $report", generatedMetric("vertices") > 0L)
        assertTrue("Generated avatar did not report live triangle count: $report", generatedMetric("triangles") > 0L)
        assertTrue("Generated avatar did not report live joint count: $report", generatedMetric("joints") > 0L)
        assertTrue("Generated avatar did not report live blendshape count: $report", generatedMetric("blendshapes") > 0L)
        assertTrue("Generated GLB output is empty: $report", generatedMetric("bytes") > 0L)
        val apiVersion = prefs.getString("api_version", "") ?: ""
        assertTrue("Generated avatar did not render through OpenGL ES 3.1+: $apiVersion",
            apiVersion.matches(Regex("OpenGL ES 3\\.[1-9].*")))
        assertTrue("Generated avatar had fewer than three successful EGL swaps",
            prefs.getInt("presented_frames", 0) >= 3)
        assertTrue("Generated avatar produced no triangles", prefs.getInt("triangles", 0) > 0)
        assertTrue("Generated avatar bounds were outside the frustum",
            prefs.getBoolean("bounds_in_frustum", false))
        assertTrue("Generated avatar reported a GLES error", prefs.getInt("gl_error", -1) == 0)
        assertTrue("Generated avatar reported an EGL error", prefs.getInt("egl_error", -1) == 0)
        assertTrue("Generated avatar did not produce more than 5,000 geometry pixels",
            prefs.getInt("pixel_count", 0) > 5_000)

        val screenshotPath = prefs.getString("screenshot_path", "") ?: ""
        val screenshot = File(screenshotPath)
        assertTrue("Generated-avatar diagnostic screenshot is missing: $screenshotPath",
            screenshot.isFile && screenshot.length() > 0L)
    }

    /**
     * One magenta-textured triangle. With [webp] the texture is WebP behind a REQUIRED
     * EXT_texture_webp; without it the texture is a plain JPEG and the file uses no extension.
     */
    private fun writeTexturedTriangleFixture(file: File, webp: Boolean) {
        val formatName = if (webp) "WebP" else "JPEG"
        val bitmap = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888)
        val webpBytes = try {
            bitmap.eraseColor(Color.MAGENTA)
            ByteArrayOutputStream().use { output ->
                assertTrue(
                    "Android platform could not encode the $formatName fixture",
                    bitmap.compress(
                        if (webp) Bitmap.CompressFormat.WEBP_LOSSY else Bitmap.CompressFormat.JPEG,
                        100,
                        output
                    )
                )
                output.toByteArray()
            }
        } finally {
            bitmap.recycle()
        }
        if (webp) {
            assertTrue("WebP fixture encoder returned invalid bytes", webpBytes.size >= 12 &&
                webpBytes[0] == 'R'.code.toByte() && webpBytes[8] == 'W'.code.toByte())
        } else {
            assertTrue("JPEG fixture encoder returned invalid bytes", webpBytes.size >= 4 &&
                webpBytes[0] == 0xFF.toByte() && webpBytes[1] == 0xD8.toByte())
        }
        // The JPEG fixture names a foreign exporter, as a downloaded model does, so the app's
        // routing has to decide by content that a one-texture opaque model stays on this renderer.
        val generatorJson = if (webp) {
            "AvatarForge Android WebP smoke fixture"
        } else {
            "pygltflib test fixture (plain JPEG texture)"
        }
        val extensionJson = if (webp) {
            "\"extensionsUsed\":[\"EXT_texture_webp\"],\"extensionsRequired\":[\"EXT_texture_webp\"],"
        } else {
            ""
        }
        val textureJson = if (webp) {
            "{\"extensions\":{\"EXT_texture_webp\":{\"source\":0}}}"
        } else {
            "{\"source\":0}"
        }
        val mimeType = if (webp) "image/webp" else "image/jpeg"

        // POSITION(36) + NORMAL(36) + TEXCOORD_0(24) + indices(6) + 2-byte alignment.
        val imageOffset = 104
        val binarySize = (imageOffset + webpBytes.size + 3) and -4
        val binary = ByteBuffer.allocate(binarySize).order(ByteOrder.LITTLE_ENDIAN)
        floatArrayOf(
            -0.82f, -0.82f, 0.0f,
             0.82f, -0.82f, 0.0f,
             0.00f,  0.82f, 0.0f
        ).forEach(binary::putFloat)
        repeat(3) {
            binary.putFloat(0.0f)
            binary.putFloat(0.0f)
            binary.putFloat(1.0f)
        }
        floatArrayOf(0.0f, 0.0f, 1.0f, 0.0f, 0.5f, 1.0f).forEach { binary.putFloat(it) }
        // Counter-clockwise front face for the viewer at +Z looking toward -Z.
        binary.putShort(0.toShort())
        binary.putShort(1.toShort())
        binary.putShort(2.toShort())
        binary.position(imageOffset)
        binary.put(webpBytes)

        val json = """
            {
              "asset":{"version":"2.0","generator":"$generatorJson"},
              $extensionJson
              "scene":0,
              "scenes":[{"nodes":[0]}],
              "nodes":[{"mesh":0}],
              "meshes":[{"primitives":[{
                "attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},
                "indices":3,
                "material":0
              }]}],
              "materials":[{"pbrMetallicRoughness":{
                "baseColorFactor":[1,1,1,1],
                "metallicFactor":0,
                "roughnessFactor":1,
                "baseColorTexture":{"index":0}
              }}],
              "textures":[$textureJson],
              "images":[{"mimeType":"$mimeType","bufferView":4}],
              "accessors":[
                {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-0.82,-0.82,0],"max":[0.82,0.82,0]},
                {"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},
                {"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"},
                {"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"}
              ],
              "bufferViews":[
                {"buffer":0,"byteOffset":0,"byteLength":36},
                {"buffer":0,"byteOffset":36,"byteLength":36},
                {"buffer":0,"byteOffset":72,"byteLength":24},
                {"buffer":0,"byteOffset":96,"byteLength":6},
                {"buffer":0,"byteOffset":104,"byteLength":${webpBytes.size}}
              ],
              "buffers":[{"byteLength":$binarySize}]
            }
        """.trimIndent().toByteArray(Charsets.UTF_8)
        val paddedJsonSize = (json.size + 3) and -4
        val totalSize = 12 + 8 + paddedJsonSize + 8 + binarySize
        val glb = ByteBuffer.allocate(totalSize).order(ByteOrder.LITTLE_ENDIAN)
        glb.putInt(0x46546C67)
        glb.putInt(2)
        glb.putInt(totalSize)
        glb.putInt(paddedJsonSize)
        glb.putInt(0x4E4F534A)
        glb.put(json)
        repeat(paddedJsonSize - json.size) { glb.put(0x20) }
        glb.putInt(binarySize)
        glb.putInt(0x004E4942)
        glb.put(binary.array())
        file.writeBytes(glb.array())
    }

    private fun verifyImportedGlbThroughTheApp(glb: File, expectAfHumanKit: Boolean = false) {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val device = UiDevice.getInstance(instrumentation)
        assertTrue("GLB fixture is not readable", glb.isFile && glb.canRead() && glb.length() > 0L)

        context.getSharedPreferences("mega_hub", 0).edit()
            .putString("avatar_uri", Uri.fromFile(glb).toString())
            .putString("avatar_name", glb.name)
            .commit()
        context.getSharedPreferences("avatarforge_renderer_smoke", 0).edit().clear().commit()

        val launch = Intent(context, MainActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
            .putExtra(EXTRA_OPEN_AVATAR_STUDIO, true)
        val activity = instrumentation.startActivitySync(launch)
        assertNotNull("MainActivity did not launch", activity)

        val prefs = context.getSharedPreferences("avatarforge_renderer_smoke", 0)
        fun findAvatarForgeSurface(view: View): View? {
            if (view.javaClass.name == "com.davemega.hub.avatarforge.AvatarForgeSurfaceView") return view
            if (view is ViewGroup) {
                for (index in 0 until view.childCount) {
                    findAvatarForgeSurface(view.getChildAt(index))?.let { return it }
                }
            }
            return null
        }

        // The viewport is below the import and generation controls in a vertically scrolling
        // Compose screen. Bring it on-screen so SurfaceView receives surfaceCreated; merely
        // launching the Avatar tab does not guarantee that an off-screen SurfaceView has a surface.
        val scrollDeadline = SystemClock.elapsedRealtime() + 30_000L
        var viewport = findAvatarForgeSurface(activity.window.decorView)
        while ((viewport == null || !viewport.isShown || !viewport.isAttachedToWindow) &&
            SystemClock.elapsedRealtime() < scrollDeadline) {
            val width = device.displayWidth
            val height = device.displayHeight
            device.swipe(width / 2, (height * 0.82f).toInt(), width / 2, (height * 0.22f).toInt(), 18)
            SystemClock.sleep(400L)
            viewport = findAvatarForgeSurface(activity.window.decorView)
        }
        assertNotNull(
            "Imported GLB did not create an AvatarForgeSurfaceView after scrolling the Avatar Studio viewport into view.",
            viewport
        )
        val avatarForgeView = requireNotNull(viewport) { "Imported AvatarForge viewport was not created." }
        val observedFaceChannels = AtomicReference<List<String>?>(null)
        if (expectAfHumanKit) {
            val kitSurface = avatarForgeView as? AvatarForgeSurfaceView
                ?: throw AssertionError("AFHKIT01 did not use the production AvatarForgeSurfaceView")
            kitSurface.setFaceChannelsListener { channels -> observedFaceChannels.set(channels.toList()) }
        }
        assertTrue("AvatarForge SurfaceView is not attached to the Activity window",
            avatarForgeView.isAttachedToWindow && avatarForgeView.isShown &&
                avatarForgeView.width > 100 && avatarForgeView.height > 100)

        val deadline = SystemClock.elapsedRealtime() + 90_000L
        while (SystemClock.elapsedRealtime() < deadline) {
            if (prefs.getString("status", "") == "PIXELS_VERIFIED" ||
                prefs.getString("status", "") == "FAILED") break
            SystemClock.sleep(500L)
        }

        val status = prefs.getString("status", "")
        assertTrue(
            "AvatarForge native GLES renderer did not verify a real frame for ${glb.name}. status=$status error=${prefs.getString("error", "")} api=${prefs.getString("api_version", "")}",
            status == "PIXELS_VERIFIED"
        )
        if (expectAfHumanKit) {
            val channelsDeadline = SystemClock.elapsedRealtime() + 10_000L
            while (observedFaceChannels.get() == null && SystemClock.elapsedRealtime() < channelsDeadline) {
                SystemClock.sleep(50L)
            }
            val channels = observedFaceChannels.get()
            assertTrue("AFHKIT01 renderer exposed no facial channels", channels != null)
            assertTrue("AFHKIT01 did not expose exactly 52 named ARKit facial channels: ${channels?.size}", channels?.size == 52)
            assertTrue("AFHKIT01 tongueOut channel is missing", channels?.contains("tongueOut") == true)
            android.util.Log.i("AvatarForge", "AFHKIT01_FACE_CHANNELS count=${channels?.size} tongueOut=${channels?.contains("tongueOut")}")
        }
        assertTrue("Imported GLB did not exceed the visible-pixel threshold: ${prefs.getInt("pixel_count", 0)}",
            prefs.getInt("pixel_count", 0) >= 5_000)
        val diagnosticScreenshotPath = prefs.getString("screenshot_path", "") ?: ""
        assertTrue("Imported GLB diagnostic screenshot is missing: $diagnosticScreenshotPath",
            File(diagnosticScreenshotPath).isFile && File(diagnosticScreenshotPath).length() > 0L)

        val reportFile = File(context.getExternalFilesDir(null) ?: context.filesDir, "renderer_diagnostics.json")
        val reportDeadline = SystemClock.elapsedRealtime() + 5_000L
        var diagnosticReport: org.json.JSONObject? = null
        while (SystemClock.elapsedRealtime() < reportDeadline) {
            diagnosticReport = runCatching {
                if (reportFile.isFile) org.json.JSONObject(reportFile.readText()) else null
            }.getOrNull()
            if (diagnosticReport?.optString("status") == "PIXELS_VERIFIED") break
            SystemClock.sleep(50L)
        }
        val report = diagnosticReport
        assertNotNull("Self-diagnostic JSON report was not updated after PixelCopy", report)
        val reportAssetFormat = if (expectAfHumanKit) "AFHKIT01" else "GLB"
        assertTrue("Self-diagnostic report lost the asset format: $report", report!!.optString("assetFormat") == reportAssetFormat)
        assertTrue("Self-diagnostic report omitted the APK SHA-256", report.optString("apkSha256").matches(Regex("[0-9a-f]{64}")))
        val expectedAssetDigest = EvidenceIdentity.sha256(glb)
        assertTrue("Self-diagnostic report omitted/mismatched the loaded asset SHA-256", report.optString("assetSha256") == expectedAssetDigest)
        if (expectAfHumanKit) {
            assertTrue("Kit SHA-256 is missing or mislabeled: $report",
                report.optString("kitSha256Status") == "measured" && report.optString("kitSha256") == expectedAssetDigest)
        } else {
            assertTrue("A GLB session must not claim an AFHKIT01 kit hash: $report",
                report.optString("kitSha256Status") == "not_applicable" && report.isNull("kitSha256"))
        }
        val reportTelemetry = report.optJSONObject("telemetry")
        assertNotNull("Self-diagnostic report omitted measured renderer telemetry", reportTelemetry)
        assertTrue("Self-diagnostic report did not label the import timing: $reportTelemetry",
            reportTelemetry!!.optDouble("assetImportMs", -1.0) >= 0.0 &&
                reportTelemetry.optString("assetImportStatus") == "measured" &&
                reportTelemetry.optString("assetFormat") == reportAssetFormat)
        val thermal = reportTelemetry.optJSONObject("thermalBehavior")
        assertNotNull("Self-diagnostic report omitted thermal sampling context", thermal)
        assertTrue("Self-diagnostic report recorded only one thermal snapshot: $thermal",
            thermal!!.optInt("sampleCount", 0) >= 2 && thermal.optLong("windowMs", 0L) > 0L)
        if (expectAfHumanKit) {
            assertTrue("AFHKIT01 import was mislabeled as GLB: $reportTelemetry",
                reportTelemetry.optDouble("afhumanKitImportMs", -1.0) >= 0.0 &&
                    reportTelemetry.optDouble("glbImportMs", 0.0) < 0.0)
            val morph = reportTelemetry.optJSONObject("morphResponse")
            assertNotNull("Self-diagnostic report omitted the actual morph-response measurement", morph)
            assertTrue("AFHKIT01 jawOpen did not produce measured vertex displacement: $morph",
                morph!!.optString("status") == "measured_response" &&
                    morph.optString("channel") == "jawOpen" &&
                    morph.optInt("verticesAffected", 0) > 0 &&
                    morph.optDouble("maxDisplacementModelUnits", 0.0) > 0.0)
        }
        val apiVersion = prefs.getString("api_version", "") ?: ""
        assertTrue("Renderer did not report OpenGL ES 3.1 or newer: $apiVersion", apiVersion.matches(Regex("OpenGL ES 3\\.[1-9].*")))
        assertTrue("Renderer reported fewer than three successful EGL swaps", prefs.getInt("presented_frames", 0) >= 3)
        assertTrue("Renderer reported no draw calls", prefs.getInt("draw_calls", 0) > 0)
        assertTrue("Renderer reported no model triangles", prefs.getInt("triangles", 0) > 0)
        assertTrue("Model bounds were outside the camera frustum", prefs.getBoolean("bounds_in_frustum", false))
        assertTrue("Renderer reported a GLES error", prefs.getInt("gl_error", -1) == 0)
        assertTrue("Renderer reported an EGL presentation error", prefs.getInt("egl_error", -1) == 0)

        /* Capture the SurfaceView buffer itself. UiAutomation.takeScreenshot() can omit or
           capture a separately-composited SurfaceView as its background on emulator/GPU paths;
           it is not valid evidence for a native GLES texture sample. */
        val surfaceView = avatarForgeView as? SurfaceView
            ?: throw AssertionError("AvatarForgeSurfaceView is not backed by Android SurfaceView")
        // SurfaceView presentation and PixelCopy readback are asynchronous. A swapped
        // frame does not guarantee the compositor has exposed its buffer yet, particularly
        // on software-rendered CI emulators. Retry only documented transient readback errors.
        val surfaceReadyDeadline = SystemClock.elapsedRealtime() + 10_000L
        while ((!surfaceView.holder.surface.isValid || !surfaceView.isShown ||
                !surfaceView.isAttachedToWindow) &&
            SystemClock.elapsedRealtime() < surfaceReadyDeadline) {
            SystemClock.sleep(100L)
        }
        assertTrue("AvatarForge SurfaceView surface never became valid for PixelCopy",
            surfaceView.holder.surface.isValid && surfaceView.isShown && surfaceView.isAttachedToWindow)
        SystemClock.sleep(500L)

        var image: Bitmap? = null
        var pixelCopyResult = PixelCopy.ERROR_UNKNOWN
        val retryDelaysMs = longArrayOf(0L, 250L, 500L, 1_000L)
        for ((attempt, delayMs) in retryDelaysMs.withIndex()) {
            if (delayMs > 0L) SystemClock.sleep(delayMs)
            val candidate = Bitmap.createBitmap(surfaceView.width, surfaceView.height, Bitmap.Config.ARGB_8888)
            val pixelCopyLatch = CountDownLatch(1)
            var attemptResult = PixelCopy.ERROR_UNKNOWN
            instrumentation.runOnMainSync {
                PixelCopy.request(surfaceView, candidate, { result ->
                    attemptResult = result
                    pixelCopyLatch.countDown()
                }, Handler(Looper.getMainLooper()))
            }
            val callbackArrived = pixelCopyLatch.await(5, TimeUnit.SECONDS)
            if (callbackArrived) pixelCopyResult = attemptResult
            if (callbackArrived && attemptResult == PixelCopy.SUCCESS) {
                image = candidate
                break
            }
            candidate.recycle()
            assertTrue(
                "PixelCopy callback did not complete on attempt ${attempt + 1}/${retryDelaysMs.size}; surfaceValid=${surfaceView.holder.surface.isValid} size=${surfaceView.width}x${surfaceView.height}",
                callbackArrived
            )
            assertTrue("PixelCopy failed with non-retryable result=$attemptResult on attempt ${attempt + 1}",
                attemptResult == PixelCopy.ERROR_TIMEOUT || attemptResult == PixelCopy.ERROR_SOURCE_NO_DATA)
        }
        assertTrue(
            "PixelCopy could not capture the actual AvatarForge SurfaceView after ${retryDelaysMs.size} attempts; lastResult=$pixelCopyResult",
            image != null
        )
        val capturedImage = requireNotNull(image)
        val crop = Rect(0, 0, capturedImage.width, capturedImage.height)
        assertTrue("AvatarForge SurfaceView capture has invalid dimensions: $crop",
            crop.width() > 0 && crop.height() > 0)

        // Persist the exact renderer buffer before colour/coverage assertions so failures retain evidence.
        val externalDirectory = requireNotNull(context.getExternalFilesDir(null)) {
            "App external files directory is unavailable"
        }
        val output = File(externalDirectory, "avatarforge-renderer-smoke.png")
        FileOutputStream(output).use { stream ->
            assertTrue("Could not encode captured AvatarForge SurfaceView",
                capturedImage.compress(Bitmap.CompressFormat.PNG, 100, stream))
        }
        assertTrue("Captured renderer screenshot is missing", output.isFile && output.length() > 0L)

        if (glb.name.contains("webp-extension") || glb.name.contains("jpeg-texture")) {
            val texturedCenter = capturedImage.getPixel(crop.centerX(), crop.centerY())
            val red = (texturedCenter shr 16) and 0xff
            val green = (texturedCenter shr 8) and 0xff
            val blue = texturedCenter and 0xff
            assertTrue(
                "The fixture's magenta WebP or JPEG texture was not visible in PixelCopy SurfaceView buffer at the triangle centre: RGB=($red,$green,$blue)",
                red > green + 20 && blue > green + 20 && red > 40 && blue > 40
            )
        }

        // Compare against a robust four-corner background estimate. A successful frame counter or
        // post-process draw alone is not accepted as evidence of visible model geometry.
        val cornerSamples = ArrayList<Int>()
        val cornerSizeX = (crop.width() / 12).coerceAtLeast(1)
        val cornerSizeY = (crop.height() / 12).coerceAtLeast(1)
        for (cornerY in listOf(crop.top, crop.bottom - cornerSizeY)) {
            for (cornerX in listOf(crop.left, crop.right - cornerSizeX)) {
                var y = cornerY
                while (y < cornerY + cornerSizeY) {
                    var x = cornerX
                    while (x < cornerX + cornerSizeX) {
                        cornerSamples.add(capturedImage.getPixel(x, y))
                        x += (cornerSizeX / 8).coerceAtLeast(1)
                    }
                    y += (cornerSizeY / 8).coerceAtLeast(1)
                }
            }
        }
        fun medianChannel(shift: Int): Int =
            cornerSamples.map { (it shr shift) and 0xff }.sorted()[cornerSamples.size / 2]
        val backgroundR = medianChannel(16)
        val backgroundG = medianChannel(8)
        val backgroundB = medianChannel(0)

        val gridWidth = 96
        val gridHeight = 96
        var changedSamples = 0
        var centralChangedSamples = 0
        var minChangedX = gridWidth
        var maxChangedX = -1
        var minChangedY = gridHeight
        var maxChangedY = -1
        for (gy in 0 until gridHeight) {
            val y = crop.top + ((gy + 0.5f) * crop.height() / gridHeight).toInt()
            for (gx in 0 until gridWidth) {
                val x = crop.left + ((gx + 0.5f) * crop.width() / gridWidth).toInt()
                val pixel = capturedImage.getPixel(x, y)
                val red = (pixel shr 16) and 0xff
                val green = (pixel shr 8) and 0xff
                val blue = pixel and 0xff
                val difference = maxOf(
                    kotlin.math.abs(red - backgroundR),
                    kotlin.math.abs(green - backgroundG),
                    kotlin.math.abs(blue - backgroundB)
                )
                if (difference > 32) {
                    changedSamples++
                    minChangedX = minOf(minChangedX, gx)
                    maxChangedX = maxOf(maxChangedX, gx)
                    minChangedY = minOf(minChangedY, gy)
                    maxChangedY = maxOf(maxChangedY, gy)
                    if (gx in 12..83 && gy in 8..87) centralChangedSamples++
                }
            }
        }
        val coverage = changedSamples.toFloat() / (gridWidth * gridHeight)
        assertTrue(
            "Viewport pixels do not contain substantial rendered content: changed=${changedSamples}/${gridWidth * gridHeight} (${coverage * 100}%), central=${centralChangedSamples}, bounds=[${minChangedX},${minChangedY}..${maxChangedX},${maxChangedY}], background=(${backgroundR},${backgroundG},${backgroundB}). Screenshot saved at $output",
            coverage >= 0.02f && centralChangedSamples >= 80 &&
                maxChangedX - minChangedX >= 14 && maxChangedY - minChangedY >= 14
        )

        /* ---- Camera controls: real injected touch input must move the native camera, the
           renderer must keep presenting valid frames, and the picture must actually change. ---- */
        val beforeDrag = waitForTelemetry("a measured snapshot of ${glb.name} before the camera drag", 30_000L) {
            it.assetName == glb.name && it.framesPresented >= 3L
        }
        val location = IntArray(2)
        instrumentation.runOnMainSync { surfaceView.getLocationOnScreen(location) }
        val centreX = location[0] + surfaceView.width / 2
        val centreY = location[1] + surfaceView.height / 2
        val halfDrag = surfaceView.width / 8
        repeat(3) {
            device.swipe(centreX - halfDrag, centreY, centreX + halfDrag, centreY, 12)
            SystemClock.sleep(300L)
        }
        val afterDrag = waitForTelemetry("the camera yaw to change after three horizontal drags on ${glb.name}", 45_000L) {
            it.assetName == glb.name &&
                kotlin.math.abs(it.cameraYawDeg - beforeDrag.cameraYawDeg) > 5.0 &&
                it.framesPresented > beforeDrag.framesPresented
        }
        assertTrue("Renderer raised GL errors while orbiting: ${afterDrag.toJson()}", afterDrag.glErrorFrames == 0)
        assertTrue("Renderer had EGL swap failures while orbiting: ${afterDrag.toJson()}", afterDrag.eglErrorFrames == 0)
        assertTrue("Renderer had failed draw calls while orbiting: ${afterDrag.toJson()}", afterDrag.failedDrawCalls == 0)
        assertTrue("Renderer stalled while orbiting: ${afterDrag.toJson()}", afterDrag.stallEvents == 0)
        assertTrue("Renderer reported no draw calls after orbiting: ${afterDrag.toJson()}", afterDrag.drawCalls > 0)

        // Let at least two more frames present with the moved camera, then compare the picture.
        waitForTelemetry("two further presented frames after the camera drag", 45_000L) {
            it.assetName == glb.name && it.framesPresented >= afterDrag.framesPresented + 2L
        }
        val orbited = captureSurface(surfaceView)
        var differingSamples = 0
        for (gy in 0 until gridHeight) {
            val y = ((gy + 0.5f) * orbited.height / gridHeight).toInt().coerceIn(0, orbited.height - 1)
            val referenceY = crop.top + ((gy + 0.5f) * crop.height() / gridHeight).toInt()
            for (gx in 0 until gridWidth) {
                val x = ((gx + 0.5f) * orbited.width / gridWidth).toInt().coerceIn(0, orbited.width - 1)
                val referenceX = crop.left + ((gx + 0.5f) * crop.width() / gridWidth).toInt()
                val first = capturedImage.getPixel(referenceX, referenceY)
                val second = orbited.getPixel(x, y)
                val channelDelta = maxOf(
                    kotlin.math.abs(((first shr 16) and 0xff) - ((second shr 16) and 0xff)),
                    kotlin.math.abs(((first shr 8) and 0xff) - ((second shr 8) and 0xff)),
                    kotlin.math.abs((first and 0xff) - (second and 0xff))
                )
                if (channelDelta > 24) differingSamples++
            }
        }
        FileOutputStream(File(externalDirectory, "avatarforge-renderer-smoke-orbited.png")).use { stream ->
            orbited.compress(Bitmap.CompressFormat.PNG, 100, stream)
        }
        val cameraEvidence = org.json.JSONObject()
            .put("asset", glb.name)
            .put("yawBeforeDeg", beforeDrag.cameraYawDeg)
            .put("yawAfterDeg", afterDrag.cameraYawDeg)
            .put("framesPresentedBefore", beforeDrag.framesPresented)
            .put("framesPresentedAfter", afterDrag.framesPresented)
            .put("differingGridSamples", differingSamples)
            .put("gridSamples", gridWidth * gridHeight)
            .put("telemetryAfterDrag", afterDrag.toJson())
        android.util.Log.i("AvatarForge", "CAMERA_EVIDENCE $cameraEvidence")
        assertTrue(
            "Orbiting the camera did not change the rendered picture: $cameraEvidence",
            differingSamples >= (gridWidth * gridHeight) / 100
        )

        if (expectAfHumanKit) {
            val kitSurface = avatarForgeView as AvatarForgeSurfaceView
            kitSurface.setLiveMicroLife(false)
            kitSurface.focusCamera(faceOnly = true)
            SystemClock.sleep(1_000L)
            kitSurface.setCustomFaceWeights(mapOf("jawOpen" to 0.0f))
            SystemClock.sleep(500L)
            val neutralFace = captureSurface(surfaceView)
            try {
                kitSurface.setCustomFaceWeights(mapOf("jawOpen" to 1.0f))
                SystemClock.sleep(750L)
                val openJawFace = captureSurface(surfaceView)
                try {
                    var changedFaceSamples = 0
                    for (gy in 0 until gridHeight) {
                        val y = ((gy + 0.5f) * openJawFace.height / gridHeight).toInt().coerceIn(0, openJawFace.height - 1)
                        for (gx in 0 until gridWidth) {
                            val x = ((gx + 0.5f) * openJawFace.width / gridWidth).toInt().coerceIn(0, openJawFace.width - 1)
                            val neutral = neutralFace.getPixel(x, y)
                            val opened = openJawFace.getPixel(x, y)
                            val delta = maxOf(
                                kotlin.math.abs(((neutral shr 16) and 0xff) - ((opened shr 16) and 0xff)),
                                kotlin.math.abs(((neutral shr 8) and 0xff) - ((opened shr 8) and 0xff)),
                                kotlin.math.abs((neutral and 0xff) - (opened and 0xff))
                            )
                            if (delta > 8) changedFaceSamples++
                        }
                    }
                    val faceEvidence = org.json.JSONObject()
                        .put("asset", glb.name)
                        .put("morph", "jawOpen")
                        .put("weight", 1.0)
                        .put("changedGridSamples", changedFaceSamples)
                        .put("gridSamples", gridWidth * gridHeight)
                    android.util.Log.i("AvatarForge", "AFHKIT01_MORPH_PIXEL_EVIDENCE $faceEvidence")
                    assertTrue(
                        "AFHKIT01 jawOpen did not change PixelCopy output: $faceEvidence",
                        changedFaceSamples >= 4
                    )
                } finally {
                    openJawFace.recycle()
                }
            } finally {
                neutralFace.recycle()
                kitSurface.setCustomFaceWeights(null)
            }
        }

        /* ---- Native lifetime: closing the screen must release the renderer, engine and window. ---- */
        instrumentation.runOnMainSync { activity.finish() }
        val releaseDeadline = SystemClock.elapsedRealtime() + 60_000L
        var counters = AvatarForgeRendererRuntime.sessionCounters()
        while (counters.live != 0L && SystemClock.elapsedRealtime() < releaseDeadline) {
            SystemClock.sleep(250L)
            counters = AvatarForgeRendererRuntime.sessionCounters()
        }
        android.util.Log.i("AvatarForge", "SESSION_EVIDENCE asset=${glb.name} created=${counters.created} destroyed=${counters.destroyed} live=${counters.live}")
        assertTrue(
            "Native AvatarForge render sessions were not released after the Activity finished: $counters",
            counters.live == 0L && counters.created > 0L
        )

        /* The worker publishes its last measured snapshot just after the native session is gone.
           A frame Android cut off while closing is reported separately; anything else that failed
           during the whole session is a renderer error and fails the test. */
        SystemClock.sleep(500L)
        val finalTelemetry = AvatarForgeSurfaceView.latestTelemetry
        android.util.Log.i("AvatarForge", "FINAL_TELEMETRY ${finalTelemetry?.toJson()}")
        assertTrue(
            "The finished ${glb.name} session reported renderer errors or a stall: ${finalTelemetry?.toJson()}",
            finalTelemetry != null && finalTelemetry.assetName == glb.name &&
                finalTelemetry.errorCount == 0 && finalTelemetry.stallEvents == 0
        )
        val final = requireNotNull(finalTelemetry)
        assertTrue("Final telemetry omitted a measured format-specific import time: ${final.toJson()}",
            final.assetFormat == (if (expectAfHumanKit) "AFHKIT01" else "GLB") && final.assetImportMs >= 0.0)
        assertTrue("Memory evidence has no sampling window: ${final.toJson()}",
            final.memoryBehavior.sampleCount >= 2 && final.memoryBehavior.windowMs > 0L)
        assertTrue("Thermal evidence has no contextual sample history: ${final.toJson()}",
            final.thermalBehavior.samples.size >= 2 && final.thermalBehavior.windowMs > 0L)
        if (expectAfHumanKit) {
            assertTrue("Final AFHKIT01 morph telemetry is not measured: ${final.toJson()}",
                final.morphResponse.status == "measured_response" &&
                    final.morphResponse.verticesAffected > 0 &&
                    final.morphResponse.maxDisplacementModelUnits > 0.0)
        }
        val telemetryFile = File(context.getExternalFilesDir(null) ?: context.filesDir, "renderer_telemetry.json")
        val persistedTelemetryDeadline = SystemClock.elapsedRealtime() + 5_000L
        var persistedTelemetry: org.json.JSONObject? = null
        while (SystemClock.elapsedRealtime() < persistedTelemetryDeadline) {
            persistedTelemetry = runCatching {
                if (telemetryFile.isFile) org.json.JSONObject(telemetryFile.readText()) else null
            }.getOrNull()
            if (persistedTelemetry?.optString("assetSha256") == expectedAssetDigest) break
            SystemClock.sleep(50L)
        }
        assertNotNull("Final renderer telemetry JSON file is missing", persistedTelemetry)
        assertTrue("Final telemetry did not preserve the APK hash", persistedTelemetry!!.optString("apkSha256").matches(Regex("[0-9a-f]{64}")))
        assertTrue("Final telemetry did not preserve the asset hash", persistedTelemetry.optString("assetSha256") == expectedAssetDigest)
        assertTrue("Final telemetry did not identify the loaded asset format", persistedTelemetry.optString("assetFormat") == reportAssetFormat)
    }

    private fun waitForTelemetry(
        what: String,
        timeoutMs: Long,
        accept: (RendererTelemetry) -> Boolean
    ): RendererTelemetry {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        var last: RendererTelemetry? = AvatarForgeSurfaceView.latestTelemetry
        while (SystemClock.elapsedRealtime() < deadline) {
            val current = AvatarForgeSurfaceView.latestTelemetry
            if (current != null) {
                last = current
                if (accept(current)) return current
            }
            SystemClock.sleep(250L)
        }
        throw AssertionError("Timed out after $timeoutMs ms waiting for $what. Last measured telemetry: ${last?.toJson()}")
    }

    /** PixelCopy of the SurfaceView's own buffer, retrying only the documented transient results. */
    private fun captureSurface(surfaceView: SurfaceView): Bitmap {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        var lastResult = PixelCopy.ERROR_UNKNOWN
        for (delayMs in longArrayOf(0L, 250L, 500L, 1_000L, 2_000L)) {
            if (delayMs > 0L) SystemClock.sleep(delayMs)
            val candidate = Bitmap.createBitmap(surfaceView.width, surfaceView.height, Bitmap.Config.ARGB_8888)
            val latch = CountDownLatch(1)
            var result = PixelCopy.ERROR_UNKNOWN
            instrumentation.runOnMainSync {
                PixelCopy.request(surfaceView, candidate, { copyResult ->
                    result = copyResult
                    latch.countDown()
                }, Handler(Looper.getMainLooper()))
            }
            if (latch.await(5, TimeUnit.SECONDS)) {
                lastResult = result
                if (result == PixelCopy.SUCCESS) return candidate
            }
            candidate.recycle()
        }
        throw AssertionError("PixelCopy could not capture the AvatarForge SurfaceView after the camera drag; lastResult=$lastResult")
    }
}

package com.davemega.hub.avatarforge

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.PixelFormat
import android.opengl.GLES20
import android.os.Debug
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.PixelCopy
import android.view.ScaleGestureDetector
import android.view.SurfaceHolder
import android.view.SurfaceView
import com.davemega.hub.avatarforge.animation.AnimationController
import com.davemega.hub.avatarforge.animation.AnimationEntry
import com.davemega.hub.avatarforge.animation.AnimationEvent
import com.davemega.hub.avatarforge.animation.AnimationEventTracker
import com.davemega.hub.avatarforge.animation.AnimationLibrary
import com.davemega.hub.avatarforge.animation.AnimationPlaybackState
import com.davemega.hub.avatarforge.animation.ExpressionPreset
import com.davemega.hub.avatarforge.animation.ExpressionPresets
import com.davemega.hub.avatarforge.animation.FaceAnimator
import com.davemega.hub.avatarforge.animation.FaceChannels
import com.davemega.hub.avatarforge.animation.JointMask
import com.davemega.hub.avatarforge.animation.LipSyncTimeline
import com.davemega.hub.avatarforge.animation.SpeechEmotion
import com.davemega.hub.avatarforge.animation.Viseme
import com.davemega.hub.avatarforge.pose.AvatarPose
import java.io.File
import java.io.FileOutputStream
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.abs
import kotlin.math.max

/**
 * One render worker owns the AvatarForge engine, renderer and ANativeWindow lifetime.
 *
 * [onTelemetry] receives a measured [RendererTelemetry] snapshot about once per second, on the
 * render thread. [onStatus] receives human-readable state changes; a failure message is the final
 * status of a failed session and is never replaced by a generic "stopped" line.
 */
enum class AvatarAssetFormat { GLB, AF_HUMAN_KIT }

class AvatarForgeSurfaceView(
    context: Context,
    private val glbFile: File,
    private val assetFormat: AvatarAssetFormat = AvatarAssetFormat.GLB,
    private val verifyVisiblePixels: Boolean = false,
    private val preferVulkan: Boolean = false,
    private val allowLiveRig: Boolean = true,
    private val onCapabilities: (jointCount: Int, blendshapeCount: Int, isLiveRig: Boolean) -> Unit = { _, _, _ -> },
    private val onRegionPicked: (regionId: Int, distanceM: Float) -> Unit = { _, _ -> },
    private val onTelemetry: ((RendererTelemetry) -> Unit)? = null,
    private val onStatus: (String) -> Unit
) : SurfaceView(context), SurfaceHolder.Callback, AnimationController {
    private val running = AtomicBoolean(false)
    private val startPending = AtomicBoolean(false)
    private val pixelCopyPending = AtomicBoolean(false)
    private val pixelCopyComplete = AtomicBoolean(false)
    private val pixelCopyAttempts = AtomicInteger(0)
    private val pixelCopyActiveAttempt = AtomicInteger(0)
    private val mainHandler = Handler(Looper.getMainLooper())
    @Volatile private var assetDigest = ""
    @Volatile private var surfaceReady = false
    @Volatile private var surfaceWidth = 0
    @Volatile private var surfaceHeight = 0
    @Volatile private var renderThread: Thread? = null

    /** One animation the renderer can play on the model in this view. */
    data class AnimationClip(val index: Int, val name: String, val durationSeconds: Float)

    /** Result of retargeting humanoid motion clips from an external GLB onto the loaded avatar. */
    data class MotionImportResult(
        val rc: Int,
        val sourceJoints: Int,
        val recognisedJoints: Int,
        val mappedJoints: Int,
        val animationsInFile: Int,
        val animationsAdded: Int,
        val compatible: Boolean,
        val message: String
    ) {
        val succeeded: Boolean get() = rc == 0 && animationsAdded > 0
    }

    /**
     * Built-in animation. Requests are recorded here on the UI thread and carried out by the
     * render thread before its next frame, because the native renderer belongs to that thread.
     */
    private data class CrossFadeRequest(
        val index: Int,
        val fadeSeconds: Float,
        val loop: Boolean,
        val speed: Float
    )
    private data class OverlayRequest(
        val index: Int,
        val mask: Int,
        val weight: Float,
        val speed: Float,
        val loop: Boolean,
        val fadeSeconds: Float
    )
    private data class MotionImportRequest(
        val path: String,
        val onResult: (MotionImportResult) -> Unit
    )

    private data class OffscreenCaptureRequest(
        val width: Int,
        val height: Int,
        val transparentCutout: Boolean,
        val onResult: (Result<Bitmap>) -> Unit,
    )

    private data class TurntableCaptureRequest(
        val width: Int,
        val height: Int,
        val frameCount: Int,
        val totalYawDegrees: Float,
        val fps: Int,
        val transparentCutout: Boolean,
        val onFrame: (frameIndex: Int, argbPixels: IntArray) -> Boolean,
        val onComplete: (Result<Int>) -> Unit,
    )

    private val animationLock = Any()
    private var requestedAnimation = NO_ANIMATION
    private var animationRequestPending = false
    private var pendingCrossFade: CrossFadeRequest? = null
    private var pendingOverlay: OverlayRequest? = null
    private val pendingMotionImports = ArrayDeque<MotionImportRequest>()
    private val pendingOffscreenCaptures = ArrayDeque<OffscreenCaptureRequest>()
    private val pendingTurntableCaptures = ArrayDeque<TurntableCaptureRequest>()
    private var requestedSpeed = 1f
    private var requestedLoop = true
    private var requestedPaused = false
    private var playbackRequestPending = false
    private var requestedSeekSeconds = Float.NaN
    private var activeExpressionPreset: ExpressionPreset? = null
    private var customFaceWeights: Map<String, Float>? = null
    private var faceWeightsDirty = false
    private var activePose: AvatarPose? = null
    private var poseDirty = false
    private var autoBlink = true
    @Volatile private var animatorChannelSignature: List<String> = FaceChannels.ARKIT
    @Volatile private var faceAnimator = FaceAnimator(FaceChannels.ARKIT, seed = 1337L)
    private val eventTracker = AnimationEventTracker()
    @Volatile private var animationListener: ((List<AnimationClip>) -> Unit)? = null
    @Volatile private var animationLibraryListener: ((AnimationLibrary) -> Unit)? = null
    @Volatile private var playbackStateListener: ((AnimationPlaybackState) -> Unit)? = null
    @Volatile private var animationEventsListener: ((List<AnimationEvent>) -> Unit)? = null
    @Volatile private var faceChannelsListener: ((List<String>) -> Unit)? = null
    @Volatile private var jointNamesListener: ((List<String>) -> Unit)? = null
    @Volatile private var lipSyncStateListener: ((speaking: Boolean, viseme: Viseme, progress: Float) -> Unit)? = null

    /** The animations of the loaded model; empty until the renderer has started, or if it has none. */
    @Volatile
    var animationClips: List<AnimationClip> = emptyList()
        private set

    /** Categorised, searchable library built from [nativeGetAnimations] + [nativeGetAnimationInfo]. */
    @Volatile
    var animationLibrary: AnimationLibrary = AnimationLibrary.EMPTY
        private set

    /** Latest renderer playback & active face-kernel state read via [nativeGetAnimationState]. */
    @Volatile
    var playbackState: AnimationPlaybackState = AnimationPlaybackState()
        private set

    /** The 52 ARKit face channel names reported by [nativeGetFaceChannels], or empty if unsupported. */
    @Volatile
    var faceChannels: List<String> = emptyList()
        private set

    /** Ordered rig joint names reported by [nativeGetJointNames], or empty if unrigged. */
    @Volatile
    var jointNames: List<String> = emptyList()
        private set

    /** The animation now playing ([NO_ANIMATION] at rest) and where it is, as the renderer reports them. */
    @Volatile
    var playingAnimation: Int = NO_ANIMATION
        private set
    @Volatile
    var animationPositionSeconds: Float = 0f
        private set

    /** Frames presented while an animation was applied; instrumentation waits on this. */
    val animatedFramesPresented = AtomicInteger(0)

    /** Called on the main thread once the renderer knows which animations the model has. */
    fun setAnimationListener(listener: ((List<AnimationClip>) -> Unit)?) {
        animationListener = listener
        val known = animationClips
        if (listener != null && known.isNotEmpty()) mainHandler.post { listener(known) }
    }

    fun setAnimationLibraryListener(listener: ((AnimationLibrary) -> Unit)?) {
        animationLibraryListener = listener
        val known = animationLibrary
        if (listener != null && !known.isEmpty()) mainHandler.post { listener(known) }
    }

    fun setPlaybackStateListener(listener: ((AnimationPlaybackState) -> Unit)?) {
        playbackStateListener = listener
    }

    fun setAnimationEventsListener(listener: ((List<AnimationEvent>) -> Unit)?) {
        animationEventsListener = listener
    }

    fun setFaceChannelsListener(listener: ((List<String>) -> Unit)?) {
        faceChannelsListener = listener
        val known = faceChannels
        if (listener != null && known.isNotEmpty()) mainHandler.post { listener(known) }
    }

    /** Plays the animation at [index] from its start; [NO_ANIMATION] returns the model to rest. */
    fun playAnimation(index: Int) {
        synchronized(animationLock) {
            requestedAnimation = index
            requestedPaused = false
            pendingCrossFade = null
            animationRequestPending = true
        }
    }

    override fun crossFadeTo(index: Int, fadeSeconds: Float, loop: Boolean, speed: Float) {
        synchronized(animationLock) {
            val safeSpeed = if (speed.isFinite()) speed.coerceIn(0.1f, 3.0f) else 1f
            val safeFade = if (fadeSeconds.isFinite()) fadeSeconds.coerceIn(0f, 5f) else 0.25f
            requestedAnimation = index
            requestedLoop = loop
            requestedSpeed = safeSpeed
            requestedPaused = false
            animationRequestPending = false
            pendingCrossFade = CrossFadeRequest(index, safeFade, loop, safeSpeed)
        }
    }

    override fun setOverlay(
        index: Int,
        mask: JointMask,
        weight: Float,
        loop: Boolean,
        fadeSeconds: Float,
        speed: Float
    ) {
        synchronized(animationLock) {
            val safeWeight = if (weight.isFinite()) weight.coerceIn(0f, 1f) else 1f
            val safeSpeed = if (speed.isFinite()) speed.coerceIn(0.1f, 3.0f) else 1f
            val safeFade = if (fadeSeconds.isFinite()) fadeSeconds.coerceIn(0f, 5f) else 0.2f
            pendingOverlay = OverlayRequest(index, mask.id, safeWeight, safeSpeed, loop, safeFade)
        }
    }

    override fun clearOverlay(fadeSeconds: Float) {
        synchronized(animationLock) {
            val safeFade = if (fadeSeconds.isFinite()) fadeSeconds.coerceIn(0f, 5f) else 0.2f
            pendingOverlay = OverlayRequest(NO_ANIMATION, JointMask.FULL_BODY.id, 0f, 1f, false, safeFade)
        }
    }

    fun setAnimationPaused(paused: Boolean) {
        synchronized(animationLock) {
            requestedPaused = paused
            playbackRequestPending = true
        }
    }

    override fun setAnimationSpeed(speed: Float) {
        synchronized(animationLock) {
            requestedSpeed = if (speed.isFinite()) speed.coerceIn(0.1f, 3.0f) else 1f
            playbackRequestPending = true
        }
    }

    fun setAnimationLoop(loop: Boolean) {
        synchronized(animationLock) {
            requestedLoop = loop
            playbackRequestPending = true
        }
    }

    fun seekAnimation(seconds: Float) {
        synchronized(animationLock) {
            requestedSeekSeconds = seconds
        }
    }

    /** Applies a GPU 54-kernel [ExpressionPreset]; [ExpressionPresets.NEUTRAL] or null restores micro-life. */
    fun setExpressionPreset(preset: ExpressionPreset?) {
        val clean = preset?.takeUnless { it.weights.isEmpty() }
        synchronized(animationLock) {
            activeExpressionPreset = clean
            customFaceWeights = null
            faceAnimator.clearChannels()
            faceAnimator.setExpression(clean, if (clean != null) 1f else 0f)
            faceWeightsDirty = true
        }
    }

    /** Applies explicit ARKit channel weights on the GPU FaceRig; null restores micro-life. */
    fun setCustomFaceWeights(weights: Map<String, Float>?) {
        val clean = weights?.takeIf { it.isNotEmpty() }
        synchronized(animationLock) {
            customFaceWeights = clean
            if (clean == null) {
                activeExpressionPreset = null
                faceAnimator.setExpression(null, 0f)
                faceAnimator.clearChannels()
            } else {
                faceAnimator.setExpression(null, 0f)
                faceAnimator.setChannels(clean)
            }
            faceWeightsDirty = true
        }
    }

    fun setAutoBlink(enabled: Boolean) {
        synchronized(animationLock) {
            autoBlink = enabled
            faceAnimator.setBlinking(enabled)
            faceWeightsDirty = true
        }
    }

    fun triggerBlink() {
        faceAnimator.triggerBlink()
    }

    /**
     * Drives real-time 52-channel ARKit viseme lip-sync, conversational upper-face prosody, and
     * automatic blinking on the GPU FaceRig for [text]. Pair with [syncLipSyncToChar] from
     * Android `UtteranceProgressListener.onRangeStart` to keep words locked to TTS audio.
     */
    fun speakWithLipSync(
        text: String,
        charsPerSecond: Float = LipSyncTimeline.DEFAULT_CHARS_PER_SECOND,
        emotion: SpeechEmotion = SpeechEmotion.AUTO
    ): LipSyncTimeline {
        val timeline = faceAnimator.speakText(text, charsPerSecond, emotion)
        synchronized(animationLock) {
            faceWeightsDirty = true
        }
        return timeline
    }

    fun speakTimeline(timeline: LipSyncTimeline, emotion: SpeechEmotion = SpeechEmotion.AUTO) {
        faceAnimator.speak(timeline, emotion)
        synchronized(animationLock) {
            faceWeightsDirty = true
        }
    }

    /** Resynchronizes the active lip-sync clock to the spoken word offset reported by TTS. */
    fun syncLipSyncToChar(charIndex: Int) {
        faceAnimator.syncSpeechToChar(charIndex)
    }

    /** Feeds optional normalized `[0..1]` audio amplitude into the active viseme openness gain. */
    fun setSpeechAmplitude(level01: Float?) {
        faceAnimator.setSpeechAmplitude(level01)
    }

    /** Stops active lip-sync; residual mouth weights ease smoothly back to rest over ~150 ms. */
    fun stopLipSync() {
        faceAnimator.stopSpeech()
        synchronized(animationLock) {
            faceWeightsDirty = true
        }
    }

    val isLipSyncActive: Boolean
        get() = faceAnimator.speaking

    val activeViseme: Viseme
        get() = faceAnimator.activeViseme

    val lipSyncProgress: Float
        get() = faceAnimator.speechProgress

    fun setLipSyncStateListener(listener: ((speaking: Boolean, viseme: Viseme, progress: Float) -> Unit)?) {
        lipSyncStateListener = listener
        listener?.let { cb ->
            mainHandler.post { cb(faceAnimator.speaking, faceAnimator.activeViseme, faceAnimator.speechProgress) }
        }
    }

    /** Retargets humanoid animations from [file] onto the active avatar via [nativeImportMotions]. */
    fun importMotionsFromGlb(file: File, onResult: (MotionImportResult) -> Unit) {
        synchronized(animationLock) {
            pendingMotionImports.addLast(MotionImportRequest(file.absolutePath, onResult))
        }
    }

    fun setJointNamesListener(listener: ((List<String>) -> Unit)?) {
        jointNamesListener = listener
        val known = jointNames
        if (listener != null && known.isNotEmpty()) mainHandler.post { listener(known) }
    }

    /** Applies an [AvatarPose] (FK joint Euler overrides + pelvis offset + 2-bone limb IK) on the GPU rig. */
    fun applyPose(pose: AvatarPose?) {
        synchronized(animationLock) {
            activePose = pose?.takeUnless { it.isIdentity }
            poseDirty = true
        }
    }

    /** Clears any active pose override and returns control to animation/rest pose. */
    fun clearPose() {
        applyPose(null)
    }

    /**
     * Renders an offscreen RGBA8 frame at `(width, height)` on the native GLES render thread
     * (with true `alpha = 0` silhouette cutout when [transparentCutout] is true) and delivers an
     * `ARGB_8888` [Bitmap] on the main thread.
     */
    fun captureOffscreenBitmap(
        width: Int,
        height: Int,
        transparentCutout: Boolean = false,
        onResult: (Result<Bitmap>) -> Unit,
    ) {
        if (!running.get() || !surfaceReady) {
            mainHandler.post {
                onResult(Result.failure(IllegalStateException("AvatarForge 3D renderer is not active yet.")))
            }
            return
        }
        val safeW = width.coerceIn(64, 2048)
        val safeH = height.coerceIn(64, 2048)
        synchronized(animationLock) {
            pendingOffscreenCaptures.addLast(OffscreenCaptureRequest(safeW, safeH, transparentCutout, onResult))
        }
    }

    /**
     * Streams a deterministic multi-frame turntable or animation sequence at `(width, height)`
     * directly from the GLES render thread without buffering full bitmaps in memory.
     * [onFrame] runs on the render thread (or consumer worker) per frame; returning `false` cancels early.
     * [onComplete] is posted to the main thread with the number of captured frames.
     */
    fun captureTurntableFrames(
        width: Int,
        height: Int,
        frameCount: Int,
        totalYawDegrees: Float = 360f,
        fps: Int = 24,
        transparentCutout: Boolean = false,
        onFrame: (frameIndex: Int, argbPixels: IntArray) -> Boolean,
        onComplete: (Result<Int>) -> Unit,
    ) {
        if (!running.get() || !surfaceReady) {
            mainHandler.post {
                onComplete(Result.failure(IllegalStateException("AvatarForge 3D renderer is not active yet.")))
            }
            return
        }
        val safeW = width.coerceIn(64, 2048)
        val safeH = height.coerceIn(64, 2048)
        val safeFrames = frameCount.coerceIn(1, 600)
        val safeFps = fps.coerceIn(4, 60)
        synchronized(animationLock) {
            pendingTurntableCaptures.addLast(
                TurntableCaptureRequest(
                    width = safeW,
                    height = safeH,
                    frameCount = safeFrames,
                    totalYawDegrees = if (totalYawDegrees.isFinite()) totalYawDegrees else 360f,
                    fps = safeFps,
                    transparentCutout = transparentCutout,
                    onFrame = onFrame,
                    onComplete = onComplete,
                )
            )
        }
    }

    private val cameraLock = Any()
    private var pendingYawDeg = 0f
    private var pendingPitchDeg = 0f
    private var pendingZoomScale = 1f
    private var pendingPanRightFrac = 0f
    private var pendingPanUpFrac = 0f
    private var pendingCameraReset = false
    private var pendingCameraFocus: Int? = null
    private var pendingCameraPresetId: Int? = null
    private var pendingLightingPresetId: Int? = null
    private var pendingLightRotationDeg: Float? = null
    private var pendingLiveMicroLife: Boolean? = null
    private var pendingInspectionDirty = false
    private var showSkeleton = false
    private var flatShading = false
    private var pendingClipId: Int? = null
    private var pendingClipSpeed: Float = 1.0f
    private var pendingClipLoop: Boolean = true
    private var pendingExpressionId: Int? = null
    private var pendingPickNormX: Float? = null
    private var pendingPickNormY: Float? = null
    private var pendingClearHighlight = false
    @Volatile private var autoTurntable = false
    @Volatile private var userInteracting = false
    @Volatile var viewportDragMode: ViewportDragMode = ViewportDragMode.ROTATE
    private var lastTouchX = 0f
    private var lastTouchY = 0f
    private var activePointerId = MotionEvent.INVALID_POINTER_ID

    fun setCameraPreset(preset: CameraPreset) {
        synchronized(cameraLock) {
            pendingYawDeg = 0f
            pendingPitchDeg = 0f
            pendingZoomScale = 1f
            pendingCameraReset = false
            pendingCameraFocus = null
            pendingCameraPresetId = preset.nativeId
        }
    }

    /** Frames the face box via [nativeFocusCamera] when [faceOnly] is true, or full body when false. */
    fun focusCamera(faceOnly: Boolean) {
        synchronized(cameraLock) {
            pendingYawDeg = 0f
            pendingPitchDeg = 0f
            pendingZoomScale = 1f
            pendingCameraReset = false
            pendingCameraPresetId = null
            pendingCameraFocus = if (faceOnly) 1 else 0
        }
    }

    fun setLightingPreset(preset: LightingPreset) {
        synchronized(cameraLock) {
            pendingLightingPresetId = preset.nativeId
        }
    }

    fun setLightRotationDeg(offsetDeg: Float) {
        synchronized(cameraLock) {
            pendingLightRotationDeg = offsetDeg
        }
    }

    fun setLiveMicroLife(enabled: Boolean) {
        synchronized(cameraLock) {
            pendingLiveMicroLife = enabled
        }
    }

    /** Captures a lossless full-resolution PNG of the live 3D studio viewport via PixelCopy. */
    fun captureStudioSnapshot(onResult: (Result<File>) -> Unit) {
        val w = surfaceWidth
        val h = surfaceHeight
        if (!surfaceReady || !holder.surface.isValid || w <= 0 || h <= 0) {
            onResult(Result.failure(IllegalStateException("3D viewport surface is not ready yet.")))
            return
        }
        val bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        mainHandler.post {
            try {
                PixelCopy.request(this, bitmap, { copyResult ->
                    if (copyResult != PixelCopy.SUCCESS) {
                        bitmap.recycle()
                        onResult(Result.failure(IllegalStateException("Studio snapshot PixelCopy failed ($copyResult).")))
                        return@request
                    }
                    Thread({
                        val saved = runCatching {
                            val dir = context.getExternalFilesDir("snapshots") ?: File(context.filesDir, "snapshots")
                            dir.mkdirs()
                            val stamp = java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.US)
                                .format(java.util.Date())
                            val outFile = File(dir, "avatar_studio_$stamp.png")
                            FileOutputStream(outFile).use { stream ->
                                bitmap.compress(Bitmap.CompressFormat.PNG, 100, stream)
                            }
                            outFile
                        }.also { bitmap.recycle() }
                        mainHandler.post { onResult(saved) }
                    }, "AvatarForge-Snapshot").apply {
                        isDaemon = true
                        start()
                    }
                }, mainHandler)
            } catch (failure: Throwable) {
                bitmap.recycle()
                onResult(Result.failure(failure))
            }
        }
    }

    fun setSkeletonVisible(visible: Boolean) {
        synchronized(cameraLock) {
            if (showSkeleton != visible) {
                showSkeleton = visible
                pendingInspectionDirty = true
            }
        }
    }

    fun setFlatShading(enabled: Boolean) {
        synchronized(cameraLock) {
            if (flatShading != enabled) {
                flatShading = enabled
                pendingInspectionDirty = true
            }
        }
    }

    fun setAutoTurntable(enabled: Boolean) {
        autoTurntable = enabled
    }

    fun setAnimationClip(clip: AnimationClipPreset, speed: Float = 1.0f, loop: Boolean = true) {
        synchronized(cameraLock) {
            pendingClipId = clip.nativeId
            pendingClipSpeed = speed.coerceIn(0.1f, 3.0f)
            pendingClipLoop = loop
        }
    }

    fun setFacialExpression(expression: FacialExpressionPreset) {
        synchronized(cameraLock) {
            pendingExpressionId = expression.nativeId
        }
    }

    fun clearRegionHighlight() {
        synchronized(cameraLock) {
            pendingPickNormX = null
            pendingPickNormY = null
            pendingClearHighlight = true
        }
    }

    /** Puts the camera back where it started. The same as a double tap on the view. */
    fun resetView() {
        synchronized(cameraLock) {
            pendingCameraPresetId = null
            pendingCameraFocus = null
            pendingCameraReset = true
        }
    }

    /** Moves the camera closer ([factor] below 1) or further away (above 1). */
    fun zoomBy(factor: Float) {
        if (!factor.isFinite() || factor <= 0f) return
        synchronized(cameraLock) { pendingZoomScale = (pendingZoomScale * factor).coerceIn(0.25f, 4.0f) }
    }

    /** Turns the camera round the model by [degrees]. */
    fun turnBy(degrees: Float) {
        if (!degrees.isFinite()) return
        synchronized(cameraLock) { pendingYawDeg += degrees }
    }

    /** Pans the camera target in screen space ([rightFrac], [upFrac]). */
    fun panBy(rightFrac: Float, upFrac: Float) {
        if (!rightFrac.isFinite() || !upFrac.isFinite()) return
        synchronized(cameraLock) {
            pendingPanRightFrac += rightFrac
            pendingPanUpFrac += upFrac
        }
    }

    private val scaleDetector = ScaleGestureDetector(
        context,
        object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val factor = detector.scaleFactor
                if (factor.isFinite() && factor > 0f) {
                    synchronized(cameraLock) {
                        pendingZoomScale = (pendingZoomScale / factor).coerceIn(0.25f, 4.0f)
                    }
                }
                return true
            }
        }
    )

    private val tapDetector = GestureDetector(
        context,
        object : GestureDetector.SimpleOnGestureListener() {
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean {
                val w = width
                val h = height
                if (w > 0 && h > 0) {
                    val nx = (e.x / w.toFloat()).coerceIn(0f, 1f)
                    val ny = (e.y / h.toFloat()).coerceIn(0f, 1f)
                    synchronized(cameraLock) {
                        pendingPickNormX = nx
                        pendingPickNormY = ny
                        pendingClearHighlight = false
                    }
                }
                return true
            }

            override fun onDoubleTap(e: MotionEvent): Boolean {
                synchronized(cameraLock) {
                    pendingYawDeg = 0f
                    pendingPitchDeg = 0f
                    pendingZoomScale = 1f
                    pendingCameraReset = true
                }
                return true
            }
        }
    )

    init {
        holder.setFormat(PixelFormat.OPAQUE)
        holder.addCallback(this)
        isFocusable = true
        isClickable = true
        // Do NOT set a non-transparent View background on SurfaceView: the View layer sits above
        // the default Z = -2 EGL surface queue and would paint over the window punch-hole.
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            parent?.requestDisallowInterceptTouchEvent(true)
        }
        tapDetector.onTouchEvent(event)
        scaleDetector.onTouchEvent(event)

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                userInteracting = true
                activePointerId = event.getPointerId(0)
                lastTouchX = event.x
                lastTouchY = event.y
            }
            MotionEvent.ACTION_MOVE -> {
                if (!scaleDetector.isInProgress && event.pointerCount == 1) {
                    val idx = event.findPointerIndex(activePointerId)
                    if (idx >= 0) {
                        val x = event.getX(idx)
                        val y = event.getY(idx)
                        val dx = x - lastTouchX
                        val dy = y - lastTouchY
                        lastTouchX = x
                        lastTouchY = y
                        val viewSpan = max(1, minOf(width, height)).toFloat()
                        synchronized(cameraLock) {
                            when (viewportDragMode) {
                                ViewportDragMode.ROTATE -> {
                                    pendingYawDeg -= (dx / viewSpan) * 180.0f
                                    pendingPitchDeg += (dy / viewSpan) * 120.0f
                                }
                                ViewportDragMode.ZOOM -> {
                                    val zoomDelta = (1.0f + (dy / viewSpan) * 1.4f).coerceIn(0.6f, 1.6f)
                                    pendingZoomScale = (pendingZoomScale * zoomDelta).coerceIn(0.25f, 4.0f)
                                }
                                ViewportDragMode.PAN -> {
                                    pendingPanRightFrac -= (dx / viewSpan) * 0.9f
                                    pendingPanUpFrac += (dy / viewSpan) * 0.9f
                                }
                            }
                        }
                    }
                }
            }
            MotionEvent.ACTION_POINTER_UP -> {
                val pointerIndex = event.actionIndex
                if (event.getPointerId(pointerIndex) == activePointerId) {
                    val newIndex = if (pointerIndex == 0) 1 else 0
                    if (newIndex < event.pointerCount) {
                        activePointerId = event.getPointerId(newIndex)
                        lastTouchX = event.getX(newIndex)
                        lastTouchY = event.getY(newIndex)
                    }
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                userInteracting = false
                activePointerId = MotionEvent.INVALID_POINTER_ID
                parent?.requestDisallowInterceptTouchEvent(false)
            }
        }
        return true
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        Log.i(TAG, "surfaceCreated valid=${holder.surface.isValid}")
        stopRenderer()
        // A Surface callback runs on the UI thread. Stop the old worker without joining it:
        // native renderer teardown may wait for GPU work and must never block input dispatch.
        surfaceReady = true
        pixelCopyPending.set(false)
        pixelCopyComplete.set(false)
        // Keep the attempt counter monotonic across Surface recreation so a late
        // callback from the previous Surface cannot match a new request token.
        pixelCopyActiveAttempt.set(0)
        startRenderer(holder)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        Log.i(TAG, "surfaceChanged format=$format size=${width}x${height}")
        surfaceWidth = width
        surfaceHeight = height
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        Log.i(TAG, "surfaceDestroyed")
        surfaceReady = false
        pixelCopyActiveAttempt.set(0)
        pixelCopyPending.set(false)
        pixelCopyComplete.set(true)
        stopRenderer()
    }

    private fun stopRenderer() {
        // surfaceDestroyed/surfaceCreated are dispatched on the main thread. The render
        // worker owns EGL, ANativeWindow and engine teardown, so only signal it here.
        // startRenderer() serializes any replacement session behind worker completion.
        //
        // The UI thread deliberately does not wait for the worker, not even briefly. On a slow
        // GPU a frame can take seconds, and anything that holds the UI thread while the GPU is
        // busy moves the app towards an input-dispatch ANR. The native session keeps its own
        // ANativeWindow reference, so the worker can finish after the Surface is gone; the frame
        // Android cuts off is then reported as a cut-off frame, not as a renderer error.
        running.set(false)
    }

    private fun surfaceHolderIsUsable(holder: SurfaceHolder): Boolean =
        holder.surface.isValid && surfaceReady

    private fun startRenderer(surfaceHolder: SurfaceHolder) {
        val previous = renderThread
        if (previous != null && previous.isAlive) {
            // Never join a render worker from the UI thread. Renderer destruction can wait
            // for outstanding GPU commands; a five-second join here is enough to trigger
            // Android's input-dispatch ANR during Activity/Surface recreation.
            if (startPending.compareAndSet(false, true)) {
                Thread({
                    try {
                        previous.join()
                    } catch (interrupted: InterruptedException) {
                        Thread.currentThread().interrupt()
                    } finally {
                        mainHandler.post {
                            startPending.set(false)
                            if (surfaceReady && surfaceHolderIsUsable(surfaceHolder)) {
                                startRenderer(surfaceHolder)
                            }
                        }
                    }
                }, "AvatarForge-GLES-Restart").apply {
                    isDaemon = true
                    start()
                }
            }
            return
        }
        if (renderThread === previous) renderThread = null
        if (!running.compareAndSet(false, true)) return
        val worker = Thread({
            var nativeHandle = 0L
            var terminalFailure: String? = null
            var session: TelemetrySession? = null
            try {
                recordSmokeResult("STARTING")
                val assetLabel = if (assetFormat == AvatarAssetFormat.AF_HUMAN_KIT) "AFHKIT01" else "GLB"
                onStatus("Starting AvatarForge renderer and loading $assetLabel ${glbFile.name}…")
                while (running.get() && surfaceReady && (surfaceWidth <= 0 || surfaceHeight <= 0)) Thread.sleep(10)
                if (!running.get() || !surfaceReady) return@Thread
                check(glbFile.isFile && glbFile.length() > 0L) { "Selected avatar asset is not available in app storage." }
                Log.i(TAG, "nativeCreate format=$assetLabel path=${glbFile.absolutePath} size=${surfaceWidth}x${surfaceHeight} preferVulkan=$preferVulkan allowLiveRig=$allowLiveRig")
                nativeHandle = if (assetFormat == AvatarAssetFormat.AF_HUMAN_KIT) {
                    nativeCreateHumanKit(
                        surfaceHolder.surface,
                        glbFile.absolutePath,
                        max(1, surfaceWidth),
                        max(1, surfaceHeight),
                        preferVulkan
                    )
                } else {
                    nativeCreate(
                        surfaceHolder.surface,
                        glbFile.absolutePath,
                        max(1, surfaceWidth),
                        max(1, surfaceHeight),
                        preferVulkan,
                        allowLiveRig
                    )
                }
                check(nativeHandle != 0L) { "AvatarForge native renderer returned a null session." }
                val caps = nativeGetCapabilities(nativeHandle)
                if (caps.size == 3) {
                    val joints = caps[0]
                    val shapes = caps[1]
                    val liveRig = caps[2] == 1
                    mainHandler.post { onCapabilities(joints, shapes, liveRig) }
                }
                val rendererInfo = nativeGetInfo(nativeHandle)
                val descriptor = RendererBackendPolicy.parse(rendererInfo)
                val backendLabel = descriptor.backend.displayName
                val apiVersion = descriptor.apiVersion
                val firstPresentBudgetNanos = RendererFrameBudget.firstPresentBudgetNanos(rendererInfo)
                val firstPresentBudgetSeconds = firstPresentBudgetNanos / 1_000_000_000L
                val assetFormatLabel = if (assetFormat == AvatarAssetFormat.AF_HUMAN_KIT) "AFHKIT01" else "GLB"
                val morphResponse = MorphResponseEvidence.fromNative(
                    nativeGetMorphResponse(nativeHandle), assetFormatLabel
                )
                latestTelemetry = null
                val telemetry = TelemetrySession(
                    backend = backendLabel,
                    apiVersion = apiVersion,
                    deviceName = rendererInfo.substringAfter('|').substringAfter('|', ""),
                    assetFormatLabel = assetFormatLabel,
                    morphResponse = morphResponse
                )
                session = telemetry
                /* Publish an initial, fully labeled snapshot before the smoke status is persisted:
                   even a short diagnostic session retains import, morph, memory and thermal evidence. */
                val initialSnapshot = telemetry.snapshot(System.nanoTime(), nativeGetMetrics(nativeHandle))
                latestTelemetry = initialSnapshot
                runCatching { onTelemetry?.invoke(initialSnapshot) }
                    .onFailure { Log.e(TAG, "Initial telemetry listener failed", it) }
                recordSmokeResult("RENDERER_ACTIVE", apiVersion = apiVersion, backend = descriptor.backend.id)
                Log.i(TAG, "RENDERER_ACTIVE backend=${descriptor.backend.id} device=${descriptor.deviceSummary} api=${descriptor.apiVersion}")
                onStatus("AvatarForge $backendLabel renderer active · ${descriptor.deviceSummary} · ${glbFile.name}")
                refreshAnimationsAndFaceRig(nativeHandle)
                synchronized(animationLock) {
                    eventTracker.reset()
                    if (requestedAnimation != NO_ANIMATION && pendingCrossFade == null) {
                        animationRequestPending = true
                    }
                    if (activeExpressionPreset != null || customFaceWeights != null) {
                        faceWeightsDirty = true
                    }
                    if (activePose != null) {
                        poseDirty = true
                    }
                }
                var lastFrame = System.nanoTime()
                var lastWidth = surfaceWidth
                var lastHeight = surfaceHeight
                var reportedFrame = false
                var slowStartReported = false
                var stallReported = false
                var wasOverridingFace = false
                var lastLipSyncNotifyNs = 0L
                var wasSpeakingOnUi = false
                val frameWaitStarted = System.nanoTime()
                while (running.get() && surfaceReady) {
                    val width = surfaceWidth
                    val height = surfaceHeight
                    if (width > 0 && height > 0 && (width != lastWidth || height != lastHeight)) {
                        nativeResize(nativeHandle, width, height)
                        lastWidth = width
                        lastHeight = height
                    }
                    var deltaYaw = 0f
                    var deltaPitch = 0f
                    var zoomScale = 1f
                    var panRightNow = 0f
                    var panUpNow = 0f
                    var resetCam = false
                    var cameraFocusNow: Int? = null
                    var cameraPresetId: Int? = null
                    var lightingPresetId: Int? = null
                    var lightRotationNow: Float? = null
                    var liveMicroLifeNow: Boolean? = null
                    var applyInspection = false
                    var skeletonNow = false
                    var flatNow = false
                    var clipIdNow: Int? = null
                    var clipSpeedNow = 1.0f
                    var clipLoopNow = true
                    var exprIdNow: Int? = null
                    var pickXNow: Float? = null
                    var pickYNow: Float? = null
                    var clearHighlightNow = false
                    synchronized(cameraLock) {
                        deltaYaw = pendingYawDeg
                        deltaPitch = pendingPitchDeg
                        zoomScale = pendingZoomScale
                        panRightNow = pendingPanRightFrac
                        panUpNow = pendingPanUpFrac
                        resetCam = pendingCameraReset
                        cameraFocusNow = pendingCameraFocus
                        cameraPresetId = pendingCameraPresetId
                        lightingPresetId = pendingLightingPresetId
                        lightRotationNow = pendingLightRotationDeg
                        liveMicroLifeNow = pendingLiveMicroLife
                        applyInspection = pendingInspectionDirty
                        skeletonNow = showSkeleton
                        flatNow = flatShading
                        clipIdNow = pendingClipId
                        clipSpeedNow = pendingClipSpeed
                        clipLoopNow = pendingClipLoop
                        exprIdNow = pendingExpressionId
                        pickXNow = pendingPickNormX
                        pickYNow = pendingPickNormY
                        clearHighlightNow = pendingClearHighlight
                        pendingYawDeg = 0f
                        pendingPitchDeg = 0f
                        pendingZoomScale = 1f
                        pendingPanRightFrac = 0f
                        pendingPanUpFrac = 0f
                        pendingCameraReset = false
                        pendingCameraFocus = null
                        pendingCameraPresetId = null
                        pendingLightingPresetId = null
                        pendingLightRotationDeg = null
                        pendingLiveMicroLife = null
                        pendingInspectionDirty = false
                        pendingClipId = null
                        pendingExpressionId = null
                        pendingPickNormX = null
                        pendingPickNormY = null
                        pendingClearHighlight = false
                    }
                    var startAnimation = false
                    var animationIndex = NO_ANIMATION
                    var crossFadeNow: CrossFadeRequest? = null
                    var overlayNow: OverlayRequest? = null
                    var importRequestsNow: List<MotionImportRequest> = emptyList()
                    var offscreenCapturesNow: List<OffscreenCaptureRequest> = emptyList()
                    var turntableCapturesNow: List<TurntableCaptureRequest> = emptyList()
                    var playbackChanged = false
                    var speed = 1f
                    var loop = true
                    var paused = false
                    var seekSeconds = Float.NaN
                    var applyFaceNow = false
                    var applyPoseNow = false
                    var poseSnapshot: AvatarPose? = null
                    synchronized(animationLock) {
                        startAnimation = animationRequestPending
                        animationIndex = requestedAnimation
                        crossFadeNow = pendingCrossFade
                        overlayNow = pendingOverlay
                        if (pendingMotionImports.isNotEmpty()) {
                            importRequestsNow = pendingMotionImports.toList()
                            pendingMotionImports.clear()
                        }
                        if (pendingOffscreenCaptures.isNotEmpty()) {
                            offscreenCapturesNow = pendingOffscreenCaptures.toList()
                            pendingOffscreenCaptures.clear()
                        }
                        if (pendingTurntableCaptures.isNotEmpty()) {
                            turntableCapturesNow = pendingTurntableCaptures.toList()
                            pendingTurntableCaptures.clear()
                        }
                        playbackChanged = playbackRequestPending
                        speed = requestedSpeed
                        loop = requestedLoop
                        paused = requestedPaused
                        seekSeconds = requestedSeekSeconds
                        applyFaceNow = faceWeightsDirty
                        applyPoseNow = poseDirty
                        poseSnapshot = activePose
                        animationRequestPending = false
                        pendingCrossFade = null
                        pendingOverlay = null
                        playbackRequestPending = false
                        requestedSeekSeconds = Float.NaN
                        faceWeightsDirty = false
                        poseDirty = false
                    }
                    if (importRequestsNow.isNotEmpty()) {
                        var addedAny = false
                        for (req in importRequestsNow) {
                            val parsed = parseMotionImport(nativeImportMotions(nativeHandle, req.path))
                            if (parsed.animationsAdded > 0) addedAny = true
                            mainHandler.post { req.onResult(parsed) }
                        }
                        if (addedAny) refreshAnimationsAndFaceRig(nativeHandle)
                    }
                    if (crossFadeNow != null) {
                        val cf = crossFadeNow!!
                        val accepted = cf.index == NO_ANIMATION || cf.index in animationClips.indices
                        if (accepted && nativeCrossFadeAnimation(nativeHandle, cf.index, cf.fadeSeconds, cf.speed, cf.loop)) {
                            playingAnimation = cf.index
                        } else {
                            Log.w(TAG, "CrossFade ${cf.index} was refused by the renderer (${animationClips.size} available)")
                        }
                    } else if (startAnimation) {
                        val accepted = animationIndex == NO_ANIMATION || animationIndex in animationClips.indices
                        if (accepted && nativeSetAnimation(nativeHandle, animationIndex, speed, loop)) {
                            playingAnimation = animationIndex
                            nativeSetAnimationPlayback(nativeHandle, speed, loop, paused)
                        } else {
                            playingAnimation = NO_ANIMATION
                            Log.w(TAG, "Animation $animationIndex was refused by the renderer (${animationClips.size} available)")
                        }
                    } else if (playbackChanged) {
                        nativeSetAnimationPlayback(nativeHandle, speed, loop, paused)
                    }
                    if (overlayNow != null) {
                        val ov = overlayNow!!
                        nativeSetAnimationOverlay(nativeHandle, ov.index, ov.mask, ov.weight, ov.speed, ov.loop, ov.fadeSeconds)
                    }
                    if (seekSeconds.isFinite()) nativeSeekAnimation(nativeHandle, seekSeconds)
                    val now = System.nanoTime()
                    val delta = ((now - lastFrame).toDouble() / 1_000_000_000.0).coerceIn(0.001, 0.1).toFloat()
                    lastFrame = now
                    val channelsNow = faceChannels
                    if (channelsNow.isNotEmpty()) {
                        val animator = faceAnimator
                        if (animator.hasActiveOverride()) {
                            wasOverridingFace = true
                            val weights = animator.tick(delta)
                            if (weights != null) {
                                nativeSetFaceWeights(nativeHandle, weights)
                            }
                        } else if (wasOverridingFace || applyFaceNow) {
                            wasOverridingFace = false
                            animator.resetSentState()
                            nativeSetFaceWeights(nativeHandle, null)
                        }
                        val speakingNow = animator.speaking
                        if (speakingNow && now - lastLipSyncNotifyNs >= 50_000_000L) {
                            lastLipSyncNotifyNs = now
                            wasSpeakingOnUi = true
                            val visemeNow = animator.activeViseme
                            val progNow = animator.speechProgress
                            lipSyncStateListener?.let { cb -> mainHandler.post { cb(true, visemeNow, progNow) } }
                        } else if (!speakingNow && wasSpeakingOnUi) {
                            wasSpeakingOnUi = false
                            lipSyncStateListener?.let { cb -> mainHandler.post { cb(false, Viseme.REST, 0f) } }
                        }
                    }
                    if (lightingPresetId != null) {
                        nativeSetLightingPreset(nativeHandle, lightingPresetId!!)
                    }
                    if (lightRotationNow != null) {
                        nativeSetLightRotation(nativeHandle, lightRotationNow!!)
                    }
                    if (liveMicroLifeNow != null) {
                        nativeSetLiveMicroLife(nativeHandle, liveMicroLifeNow!!)
                    }
                    if (applyInspection) {
                        nativeSetInspectionModes(nativeHandle, skeletonNow, flatNow)
                    }
                    if (clipIdNow != null) {
                        nativeSetAnimationClip(nativeHandle, clipIdNow!!, clipSpeedNow, clipLoopNow)
                    }
                    if (exprIdNow != null) {
                        nativeApplyExpression(nativeHandle, exprIdNow!!)
                    }
                    if (cameraFocusNow != null) {
                        nativeFocusCamera(nativeHandle, cameraFocusNow!!)
                    } else if (cameraPresetId != null) {
                        nativeSetCameraPreset(nativeHandle, cameraPresetId!!)
                    } else if (resetCam) {
                        nativeResetCamera(nativeHandle)
                    } else {
                        if (autoTurntable && !userInteracting && reportedFrame) {
                            deltaYaw += delta * 24.0f
                        }
                        if (deltaYaw != 0f || deltaPitch != 0f || zoomScale != 1f) {
                            nativeOrbitCamera(nativeHandle, deltaYaw, deltaPitch, zoomScale)
                        }
                        if (panRightNow != 0f || panUpNow != 0f) {
                            nativePanCamera(nativeHandle, panRightNow, panUpNow)
                        }
                    }
                    if (clearHighlightNow) {
                        nativeClearHighlight(nativeHandle)
                        mainHandler.post { onRegionPicked(-1, 0f) }
                    } else if (pickXNow != null && pickYNow != null) {
                        val picked = nativePickRegion(nativeHandle, pickXNow!!, pickYNow!!)
                        if (picked.size == 2) {
                            val hitRegion = picked[0].toInt()
                            val hitDist = picked[1]
                            mainHandler.post { onRegionPicked(hitRegion, hitDist) }
                        }
                    }
                    if (applyPoseNow) {
                        val packed = poseSnapshot?.packForEngine(jointNames)
                        if (packed == null || packed.isEmpty) {
                            nativeSetPoseOverride(nativeHandle, null, null, null)
                        } else {
                            nativeSetPoseOverride(nativeHandle, packed.eulerDeg, packed.hipsOffset, packed.ikChains)
                        }
                    }
                    if (offscreenCapturesNow.isNotEmpty()) {
                        for (cap in offscreenCapturesNow) {
                            val pixels = nativeCaptureOffscreenFrame(
                                nativeHandle, cap.width, cap.height, cap.transparentCutout, 0f
                            )
                            val outcome = if (pixels != null && pixels.size == cap.width * cap.height) {
                                runCatching {
                                    Bitmap.createBitmap(pixels, cap.width, cap.height, Bitmap.Config.ARGB_8888)
                                }
                            } else {
                                Result.failure(IllegalStateException("Offscreen GLES capture returned empty buffer."))
                            }
                            mainHandler.post { cap.onResult(outcome) }
                        }
                        lastFrame = System.nanoTime()
                    }
                    if (turntableCapturesNow.isNotEmpty()) {
                        for (req in turntableCapturesNow) {
                            val stepDt = 1f / req.fps.toFloat()
                            val stepYaw = if (req.frameCount > 0) req.totalYawDegrees / req.frameCount.toFloat() else 0f
                            var orbitedYaw = 0f
                            var captured = 0
                            var failReason: Throwable? = null
                            for (fi in 0 until req.frameCount) {
                                if (!running.get() || !surfaceReady) {
                                    failReason = IllegalStateException("3D surface closed during turntable capture.")
                                    break
                                }
                                if (channelsNow.isNotEmpty() && faceAnimator.hasActiveOverride()) {
                                    val w = faceAnimator.tick(stepDt)
                                    if (w != null) nativeSetFaceWeights(nativeHandle, w)
                                }
                                val pixels = nativeCaptureOffscreenFrame(
                                    nativeHandle, req.width, req.height, req.transparentCutout, stepDt
                                )
                                if (pixels == null || pixels.size != req.width * req.height) {
                                    failReason = IllegalStateException("Offscreen capture failed on frame ${fi + 1}/${req.frameCount}.")
                                    break
                                }
                                captured++
                                val keepGoing = runCatching { req.onFrame(fi, pixels) }.getOrElse { err ->
                                    failReason = err
                                    false
                                }
                                if (!keepGoing) break
                                if (stepYaw != 0f) {
                                    nativeOrbitCamera(nativeHandle, stepYaw, 0f, 1f)
                                    orbitedYaw += stepYaw
                                }
                            }
                            if (orbitedYaw != 0f) {
                                nativeOrbitCamera(nativeHandle, -orbitedYaw, 0f, 1f)
                            }
                            val doneOutcome = if (failReason != null) {
                                Result.failure(failReason!!)
                            } else {
                                Result.success(captured)
                            }
                            mainHandler.post { req.onComplete(doneOutcome) }
                        }
                        lastFrame = System.nanoTime()
                    }
                    val presentedThisFrame = nativeRender(nativeHandle, delta)
                    val rawState = nativeGetAnimationState(nativeHandle)
                    if (rawState != null) {
                        val state = AnimationPlaybackState.fromNative(rawState)
                        playbackState = state
                        playingAnimation = state.animation
                        animationPositionSeconds = state.timeSeconds
                        if (state.playing && presentedThisFrame) animatedFramesPresented.incrementAndGet()
                        playbackStateListener?.let { listener -> mainHandler.post { listener(state) } }
                        val events = eventTracker.update(state)
                        if (events.isNotEmpty()) {
                            animationEventsListener?.let { listener -> mainHandler.post { listener(events) } }
                        }
                    } else if (playingAnimation != NO_ANIMATION) {
                        animationPositionSeconds = nativeGetAnimationTime(nativeHandle)
                        if (presentedThisFrame) animatedFramesPresented.incrementAndGet()
                    }
                    val renderReturned = System.nanoTime()
                    val stats = nativeGetStats(nativeHandle)
                    check(stats.size == 9) { "AvatarForge returned ${stats.size} renderer statistics; expected 9." }
                    val frames = stats[0]
                    val drawCalls = stats[1]
                    val triangles = stats[2]
                    val framePresented = stats[3] == 1
                    val presentedFrames = stats[4]
                    val boundsInFrustum = stats[5] == 1
                    val outsideCorners = stats[6]
                    val glError = stats[7]
                    val eglError = stats[8]
                    /* Android can take the Surface away while a frame is in flight. A swap that
                       fails after the stop signal is the end of the session, not a renderer error:
                       count it as a cut-off frame and leave the loop. Any swap failure while the
                       session is still supposed to be rendering stays an error. */
                    if (!(presentedThisFrame && framePresented) && eglError != 0 && (!running.get() || !surfaceReady)) {
                        telemetry.recordShutdownCutOff(eglError)
                        Log.i(TAG, "SHUTDOWN_CUTOFF frames=$frames presented=$presentedFrames eglError=0x${eglError.toString(16)} renderCallMs=${(renderReturned - now) / 1_000_000L}")
                        break
                    }
                    /* A valid frame is one that was presented AND drew in-frustum model geometry. */
                    val validFrame = presentedThisFrame && framePresented && drawCalls > 0 && triangles > 0 && boundsInFrustum
                    telemetry.recordFrame(now, renderReturned, presentedThisFrame && framePresented, validFrame)
                    val sinceStartNs = renderReturned - frameWaitStarted
                    if (!reportedFrame) {
                        if (validFrame && presentedFrames >= 3) {
                            reportedFrame = true
                            recordSmokeResult("FRAME_PRESENTED", apiVersion, frames, drawCalls, triangles,
                                presentedFrames, boundsInFrustum, outsideCorners, glError, eglError)
                            Log.i(TAG, "FRAME_PRESENTED api=$apiVersion frames=$frames presented=$presentedFrames draws=$drawCalls triangles=$triangles boundsInFrustum=$boundsInFrustum")
                            onStatus("$backendLabel frame presented · $presentedFrames successful swaps · $drawCalls draw calls · $triangles triangles")
                        } else if (telemetry.validFrames == 0L && sinceStartNs > firstPresentBudgetNanos) {
                            /* Frames are coming back from the renderer but none of them is a valid,
                               presented model frame within the backend's startup budget. */
                            error("No drawable $backendLabel-presented model frame within $firstPresentBudgetSeconds seconds " +
                                "(frames=$frames presented=$presentedFrames framePresented=$framePresented " +
                                "draws=$drawCalls triangles=$triangles boundsInFrustum=$boundsInFrustum " +
                                "outsideCorners=$outsideCorners glError=0x${glError.toString(16)} eglError=0x${eglError.toString(16)})")
                        } else if (!slowStartReported && sinceStartNs > NO_VALID_FRAME_TIMEOUT_NS) {
                            /* Valid frames exist but fewer than three arrived in the first window.
                               The renderer works and is slow; say so with the measured numbers and
                               keep rendering instead of tearing a working session down. */
                            slowStartReported = true
                            val lastMs = (renderReturned - now) / 1_000_000L
                            Log.w(TAG, "SLOW_START validFrames=${telemetry.validFrames} elapsedMs=${sinceStartNs / 1_000_000L} lastRenderCallMs=$lastMs")
                            onStatus("Renderer is presenting slowly: ${telemetry.validFrames} valid frame(s) in " +
                                "${sinceStartNs / 1_000_000_000L} s, last render call $lastMs ms · $drawCalls draw calls · $triangles triangles. Still rendering.")
                        }
                    } else if (telemetry.nanosSinceLastValidFrame(renderReturned) > STALL_TIMEOUT_NS) {
                        if (!stallReported) {
                            stallReported = true
                            telemetry.stallEvents++
                            val stalledSeconds = telemetry.nanosSinceLastValidFrame(renderReturned) / 1_000_000_000L
                            Log.e(TAG, "STALL no valid frame for ${stalledSeconds}s frames=$frames presented=$presentedFrames draws=$drawCalls glError=0x${glError.toString(16)} eglError=0x${eglError.toString(16)}")
                            onStatus("FAILED: no valid frame presented for $stalledSeconds s " +
                                "(framePresented=$framePresented draws=$drawCalls triangles=$triangles boundsInFrustum=$boundsInFrustum " +
                                "glError=0x${glError.toString(16)} eglError=0x${eglError.toString(16)}). Renderer is still retrying.")
                        }
                    } else if (stallReported && validFrame) {
                        stallReported = false
                        onStatus("Renderer recovered: valid frames are being presented again · $drawCalls draw calls · $triangles triangles")
                    }
                    val captureProofTelemetry = verifyVisiblePixels && presentedFrames >= 3 && !pixelCopyComplete.get()
                    if (telemetry.shouldPublish(renderReturned) || captureProofTelemetry) {
                        val metrics = nativeGetMetrics(nativeHandle)
                        val snapshot = telemetry.snapshot(renderReturned, metrics)
                        latestTelemetry = snapshot
                        /* A diagnostics listener must never be able to stop the renderer. */
                        runCatching { onTelemetry?.invoke(snapshot) }
                            .onFailure { Log.e(TAG, "Telemetry listener failed", it) }
                    }
                    if (verifyVisiblePixels && presentedThisFrame && presentedFrames >= 3 &&
                        drawCalls > 0 && triangles > 0 && boundsInFrustum && !pixelCopyComplete.get()) {
                        /* Drain both GLES command queues and backend idle barriers before PixelCopy
                           so SurfaceFlinger's 500 ms readback window never races an in-flight frame
                           on slow software emulators or tiled mobile GPUs. */
                        GLES20.glFinish()
                        nativeWaitIdle(nativeHandle)
                        requestVisiblePixelCopy(apiVersion, frames, drawCalls, triangles, presentedFrames,
                            boundsInFrustum, outsideCorners, glError, eglError)
                        while (pixelCopyPending.get() && running.get() && surfaceReady) Thread.sleep(5)
                    }
                    val remaining = 16_666_667L - (System.nanoTime() - now)
                    if (remaining > 0L) Thread.sleep(remaining / 1_000_000L, (remaining % 1_000_000L).toInt())
                }
            } catch (failure: Throwable) {
                /* Say so when the Surface had already been taken away: an exception that arrives
                   after the stop signal is a start or a frame that Android interrupted. */
                val interrupted = !running.get() || !surfaceReady
                val message = (if (interrupted) "Surface was released while the renderer was starting or drawing: " else "") +
                    (failure.message ?: failure.javaClass.simpleName)
                recordSmokeResult("FAILED", error = message)
                Log.e(TAG, "Renderer failed: $message", failure)
                terminalFailure = "AvatarForge renderer failed: $message"
                onStatus("AvatarForge renderer failed: $message")
            } finally {
                /* Take the final measured snapshot while the native session still exists. */
                val finalSnapshot = if (nativeHandle != 0L) {
                    runCatching {
                        session?.snapshot(System.nanoTime(), nativeGetMetrics(nativeHandle))
                    }.getOrNull()
                } else null
                var cleanupFailure: String? = null
                if (nativeHandle != 0L) runCatching { nativeDestroy(nativeHandle) }
                    .onFailure { cleanupFailure = "AvatarForge cleanup failed: ${it.message ?: it.javaClass.simpleName}" }
                /* The first real cause and a teardown failure are reported together. Neither may
                   replace the other, and neither may be replaced by the generic stopped state. */
                val terminalStatus = listOfNotNull(terminalFailure, cleanupFailure)
                    .joinToString("; ")
                    .takeIf { it.isNotEmpty() }
                if (finalSnapshot != null) {
                    latestTelemetry = finalSnapshot
                    runCatching { onTelemetry?.invoke(finalSnapshot) }
                    persistTelemetry(finalSnapshot, terminalStatus)
                }
                running.set(false)
                var strandedOffscreen: List<OffscreenCaptureRequest> = emptyList()
                var strandedTurntable: List<TurntableCaptureRequest> = emptyList()
                synchronized(animationLock) {
                    if (pendingOffscreenCaptures.isNotEmpty()) {
                        strandedOffscreen = pendingOffscreenCaptures.toList()
                        pendingOffscreenCaptures.clear()
                    }
                    if (pendingTurntableCaptures.isNotEmpty()) {
                        strandedTurntable = pendingTurntableCaptures.toList()
                        pendingTurntableCaptures.clear()
                    }
                }
                for (cap in strandedOffscreen) {
                    mainHandler.post {
                        cap.onResult(Result.failure(IllegalStateException("Renderer stopped before capture completed.")))
                    }
                }
                for (req in strandedTurntable) {
                    mainHandler.post {
                        req.onComplete(Result.failure(IllegalStateException("Renderer stopped before turntable completed.")))
                    }
                }
                if (renderThread === Thread.currentThread()) renderThread = null
                /* The reason a session ended must remain the last status. Reporting a generic
                   "stopped" line here used to overwrite the failure message, which is how the
                   production-surface CI test came to fail with no visible cause. */
                onStatus(
                    terminalStatus
                        ?: if (surfaceReady) "AvatarForge renderer stopped." else "AvatarForge surface released."
                )
            }
        }, "AvatarForge-GLES-Render")
        worker.priority = Thread.NORM_PRIORITY
        renderThread = worker
        worker.start()
    }

    /** Render-thread-only accumulator behind [RendererTelemetry]. */
    private inner class TelemetrySession(
        private val backend: String,
        private val apiVersion: String,
        private val deviceName: String,
        private val assetFormatLabel: String,
        private val morphResponse: MorphResponseEvidence
    ) {
        private val startedNs = System.nanoTime()
        private val presentIntervals = FrameSampleWindow(FRAME_WINDOW)
        private val renderCalls = FrameSampleWindow(FRAME_WINDOW)
        private var lastPresentNs = 0L
        private var lastValidNs = 0L
        private var lastPublishNs = 0L
        private var framesRequested = 0L
        private var framesPresented = 0L
        private var framesNotPresented = 0L
        private var framesWithoutValidContent = 0L
        private var framesCutOffByShutdown = 0
        private var shutdownEglError = 0
        var validFrames = 0L
            private set
        var stallEvents = 0
        private val resourceGovernor = DeviceResourceGovernor(context.applicationContext)
        private val thermalHistory = ThermalStatusHistory()
        private var thermalAvailability = "not_sampled"
        private var resourceSampleCount = 0
        private var firstResourceSampleMs = -1L
        private var lastResourceSampleMs = -1L
        private var currentNativeHeapBytes = -1L
        private var peakNativeHeapBytes = -1L
        private var currentJavaHeapBytes = -1L
        private var peakJavaHeapBytes = -1L
        private var currentAvailableRamBytes = -1L
        private var minimumAvailableRamBytes = -1L
        private var totalRamBytes = -1L
        private var lowMemoryObserved = false

        /** The frame whose swap failed because Android released the Surface during shutdown. */
        fun recordShutdownCutOff(eglError: Int) {
            framesRequested++
            framesCutOffByShutdown++
            shutdownEglError = eglError
        }

        fun recordFrame(callStartNs: Long, callEndNs: Long, presented: Boolean, valid: Boolean) {
            framesRequested++
            renderCalls.add(callEndNs - callStartNs)
            if (presented) {
                framesPresented++
                if (lastPresentNs != 0L) presentIntervals.add(callEndNs - lastPresentNs)
                lastPresentNs = callEndNs
            } else {
                framesNotPresented++
            }
            if (valid) {
                validFrames++
                lastValidNs = callEndNs
            } else {
                framesWithoutValidContent++
            }
        }

        fun nanosSinceLastValidFrame(nowNs: Long): Long =
            if (lastValidNs == 0L) nowNs - startedNs else nowNs - lastValidNs

        fun shouldPublish(nowNs: Long): Boolean {
            if (lastPublishNs != 0L && nowNs - lastPublishNs < TELEMETRY_PERIOD_NS) return false
            lastPublishNs = nowNs
            return true
        }

        private fun sampleResources(uptimeMs: Long) {
            val runtime = Runtime.getRuntime()
            currentNativeHeapBytes = Debug.getNativeHeapAllocatedSize()
            currentJavaHeapBytes = runtime.totalMemory() - runtime.freeMemory()
            if (resourceSampleCount == 0) firstResourceSampleMs = uptimeMs
            resourceSampleCount++
            lastResourceSampleMs = uptimeMs
            peakNativeHeapBytes = max(peakNativeHeapBytes, currentNativeHeapBytes)
            peakJavaHeapBytes = max(peakJavaHeapBytes, currentJavaHeapBytes)

            val resources = runCatching { resourceGovernor.snapshot() }.getOrNull()
            if (resources != null) {
                currentAvailableRamBytes = resources.availableRamBytes
                if (resources.availableRamBytes >= 0L) {
                    minimumAvailableRamBytes = if (minimumAvailableRamBytes < 0L) resources.availableRamBytes
                        else minOf(minimumAvailableRamBytes, resources.availableRamBytes)
                }
                totalRamBytes = resources.totalRamBytes
                lowMemoryObserved = lowMemoryObserved || resources.lowMemory
                thermalAvailability = resources.thermalStatusAvailability
            } else {
                thermalAvailability = "error"
            }
            thermalHistory.add(ThermalStatusSample(
                uptimeMs = uptimeMs,
                status = resources?.thermalStatus,
                availability = thermalAvailability
            ))
        }

        fun snapshot(nowNs: Long, metrics: LongArray?): RendererTelemetry {
            check(metrics != null && metrics.size == METRIC_COUNT && metrics[0] == METRIC_LAYOUT_VERSION) {
                "AvatarForge returned an unexpected renderer metric layout (size=${metrics?.size}, version=${metrics?.getOrNull(0)})."
            }
            fun millis(index: Int): Double = if (metrics[index] < 0L) -1.0 else metrics[index] / 1000.0
            val uptimeMs = (nowNs - startedNs) / 1_000_000L
            sampleResources(uptimeMs)
            val importMs = millis(1)
            val importMethod = when {
                importMs < 0.0 -> "not measured; an existing live rig was reused"
                assetFormatLabel == "AFHKIT01" -> "bounded kit file read + AFHKIT01 decode/load measured with steady_clock"
                else -> "GLB file open/read/decode into the engine measured with steady_clock"
            }
            return RendererTelemetry(
                backend = backend,
                apiVersion = apiVersion,
                deviceName = deviceName,
                assetName = glbFile.name,
                assetFormat = assetFormatLabel,
                assetBytes = glbFile.length(),
                surfaceWidth = surfaceWidth,
                surfaceHeight = surfaceHeight,
                uptimeMs = uptimeMs,
                framesRequested = framesRequested,
                framesPresented = framesPresented,
                framesNotPresented = framesNotPresented,
                framesWithoutValidContent = framesWithoutValidContent,
                stallEvents = stallEvents,
                framesCutOffByShutdown = framesCutOffByShutdown,
                shutdownEglError = shutdownEglError,
                frameSamples = presentIntervals.count(),
                fps = presentIntervals.ratePerSecond(),
                frameIntervalP50Ms = presentIntervals.percentileMs(50.0),
                frameIntervalP95Ms = presentIntervals.percentileMs(95.0),
                frameIntervalP99Ms = presentIntervals.percentileMs(99.0),
                frameIntervalMaxMs = presentIntervals.maxMs(),
                renderCallP50Ms = renderCalls.percentileMs(50.0),
                renderCallP95Ms = renderCalls.percentileMs(95.0),
                renderCallMaxMs = renderCalls.maxMs(),
                lastCpuMs = millis(6),
                lastSwapMs = millis(7),
                drawCalls = metrics[11].toInt(),
                trianglesDrawn = metrics[10].toInt(),
                verticesUploaded = metrics[9].toInt(),
                modelVertices = metrics[26].toInt(),
                modelTriangles = metrics[27].toInt(),
                submeshes = metrics[28].toInt(),
                joints = metrics[29].toInt(),
                assetImportMs = importMs,
                importTimingMethod = importMethod,
                morphResponse = morphResponse,
                initialPoseMs = millis(2),
                rendererInitMs = millis(3),
                nativeCreateMs = millis(4),
                firstFrameMs = millis(5),
                textureBytes = metrics[12],
                geometryBytes = metrics[13],
                renderTargetBytes = metrics[14],
                msaaSamples = metrics[15].toInt(),
                shadowMapSize = metrics[16].toInt(),
                bloomLevels = metrics[17].toInt(),
                qualityLevel = metrics[18].toInt(),
                glErrorFrames = metrics[19].toInt(),
                lastGlError = metrics[20].toInt(),
                /* The native counter includes the swap that failed on the cut-off frame. That frame
                   is reported in framesCutOffByShutdown, so it is not counted twice as an error. */
                eglErrorFrames = (metrics[21].toInt() - framesCutOffByShutdown).coerceAtLeast(0),
                failedDrawCalls = metrics[22].toInt(),
                cameraYawDeg = metrics[23] / 1000.0,
                cameraPitchDeg = metrics[24] / 1000.0,
                cameraDistanceM = metrics[25] / 1_000_000.0,
                nativeHeapBytes = currentNativeHeapBytes,
                javaHeapBytes = currentJavaHeapBytes,
                memoryBehavior = MemoryBehavior(
                    sampleCount = resourceSampleCount,
                    windowMs = if (resourceSampleCount < 2) 0L else
                        (lastResourceSampleMs - firstResourceSampleMs).coerceAtLeast(0L),
                    nativeHeapPeakBytes = peakNativeHeapBytes,
                    javaHeapPeakBytes = peakJavaHeapBytes,
                    availableRamBytes = currentAvailableRamBytes,
                    minimumAvailableRamBytes = minimumAvailableRamBytes,
                    totalRamBytes = totalRamBytes,
                    lowMemoryObserved = lowMemoryObserved
                ),
                thermalBehavior = thermalHistory.snapshot(thermalAvailability),
                nativeSessionsCreated = metrics[30],
                nativeSessionsDestroyed = metrics[31]
            )
        }
    }

    /**
     * Writes the final measured snapshot of a render session next to the renderer report:
     * app-private external files (readable with adb / run-as) and the public Downloads
     * diagnostics folder. A write failure is logged and never hides the session result.
     */
    private fun persistTelemetry(snapshot: RendererTelemetry, failure: String?) {
        val report = attachEvidenceIdentity(snapshot.toJson()
            .put("updatedAtEpochMs", System.currentTimeMillis())
            .put("sessionResult", if (failure == null) "ENDED" else "FAILED")
            .put("failure", failure ?: ""))
        val text = runCatching { report.toString(2) }.getOrElse { failure2 ->
            Log.e(TAG, "Could not serialise renderer telemetry", failure2)
            return
        }
        runCatching {
            context.getExternalFilesDir(null)?.let { directory ->
                File(directory, TELEMETRY_FILE).writeText(text, Charsets.UTF_8)
            }
        }.onFailure { Log.e(TAG, "Could not save renderer telemetry to app files", it) }
        runCatching {
            DiagnosticDownloads.saveIfEnabled(context, TELEMETRY_FILE, "application/json") { output ->
                output.write(text.toByteArray(Charsets.UTF_8))
            }
        }.onFailure { Log.e(TAG, "Could not save renderer telemetry to Downloads", it) }
        Log.i(TAG, "TELEMETRY " + report.toString())
    }

    /* Build, device and asset identity for the saved reports (see EvidenceIdentity). Hashing reads
       whole files, so the UI thread only ever receives values that the render thread has already
       computed; the render thread computes them with its first report, before the import. */
    private fun onUiThread(): Boolean = Looper.myLooper() == Looper.getMainLooper()

    private fun evidenceBuild(): org.json.JSONObject? = runCatching {
        if (onUiThread()) EvidenceIdentity.buildIfReady() else EvidenceIdentity.build(context)
    }.getOrNull()

    private fun attachEvidenceIdentity(report: org.json.JSONObject): org.json.JSONObject {
        val digest = evidenceAssetSha256()
        val build = evidenceBuild()
        val isKit = assetFormat == AvatarAssetFormat.AF_HUMAN_KIT
        val apkDigest = build?.optString("apkSha256", "")?.takeIf { it.isNotBlank() }
        report.put("assetFormat", if (isKit) "AFHKIT01" else "GLB")
            .put("assetSha256", if (digest.isBlank()) org.json.JSONObject.NULL else digest)
            .put("assetSha256Status", if (digest.isBlank()) "unavailable" else "measured")
            .put("kitSha256", if (isKit && digest.isNotBlank()) digest else org.json.JSONObject.NULL)
            .put("kitSha256Status", when {
                !isKit -> "not_applicable"
                digest.isBlank() -> "unavailable"
                else -> "measured"
            })
            .put("apkSha256", apkDigest ?: org.json.JSONObject.NULL)
            .put("apkSha256Status", if (apkDigest == null) "unavailable" else "measured")
            .put("build", build ?: org.json.JSONObject.NULL)
        return report
    }

    /* The digest is kept for the life of the view, so the final report still carries it when the
       file has been removed in the meantime. */
    private fun evidenceAssetSha256(): String {
        val known = assetDigest
        if (known.isNotEmpty()) return known
        val computed = runCatching {
            if (onUiThread()) EvidenceIdentity.assetSha256IfReady(glbFile) else EvidenceIdentity.assetSha256(glbFile)
        }.getOrDefault("")
        if (computed.isNotEmpty()) assetDigest = computed
        return computed
    }

    private fun recordSmokeResult(
        status: String,
        apiVersion: String = "",
        frames: Int = 0,
        drawCalls: Int = 0,
        triangles: Int = 0,
        presentedFrames: Int = 0,
        boundsInFrustum: Boolean = false,
        outsideCorners: Int = 0,
        glError: Int = 0,
        eglError: Int = 0,
        pixelCount: Int = 0,
        screenshotPath: String = "",
        error: String = "",
        backend: String = ""
    ) {
        val preferences = context.getSharedPreferences(SMOKE_PREFS, Context.MODE_PRIVATE)
        val editor = preferences.edit()
            .putString("status", status)
            .putString("api_version", apiVersion)
            .putInt("frames", frames)
            .putInt("draw_calls", drawCalls)
            .putInt("triangles", triangles)
            .putInt("presented_frames", presentedFrames)
            .putBoolean("bounds_in_frustum", boundsInFrustum)
            .putInt("outside_corners", outsideCorners)
            .putInt("gl_error", glError)
            .putInt("egl_error", eglError)
            .putInt("pixel_count", pixelCount)
            .putString("screenshot_path", screenshotPath)
            .putString("error", error)
            .putLong("updated_at_epoch_ms", System.currentTimeMillis())
        if (backend.isNotEmpty()) {
            editor.putString("backend", backend)
        }
        editor.commit()

        // Keep a durable, machine-readable report in Downloads, not only SharedPreferences.
        val report = attachEvidenceIdentity(org.json.JSONObject()
            .put("schema", "com.davemega.hub.renderer-diagnostics.v2")
            .put("updatedAtEpochMs", System.currentTimeMillis())
            .put("asset", glbFile.name)
            .put("assetBytes", glbFile.length())
            .put("status", status)
            .put("backend", "OpenGL ES")
            .put("apiVersion", apiVersion)
            .put("surfaceWidth", surfaceWidth)
            .put("surfaceHeight", surfaceHeight)
            .put("frames", frames)
            .put("drawCalls", drawCalls)
            .put("triangles", triangles)
            .put("presentedFrames", presentedFrames)
            .put("boundsInFrustum", boundsInFrustum)
            .put("outsideCorners", outsideCorners)
            .put("glError", "0x" + glError.toString(16))
            .put("eglError", "0x" + eglError.toString(16))
            .put("visiblePixels", pixelCount)
            .put("minimumVisiblePixels", MIN_VISIBLE_PIXELS)
            .put("screenshotPathAppPrivate", screenshotPath)
            .put("screenshotDownloadsUri", preferences.getString("downloads_screenshot_uri", null))
            .put("error", error)
            .put("downloadsDirectory", DiagnosticDownloads.locationLabel())
            /* The latest measured session snapshot also contains import, morph, memory and thermal evidence. */
            .put("telemetry", latestTelemetry?.toJson() ?: org.json.JSONObject.NULL))
        runCatching {
            context.getExternalFilesDir(null)?.let { directory ->
                File(directory, "renderer_diagnostics.json").writeText(report.toString(2), Charsets.UTF_8)
            }
        }
        if (DiagnosticDownloads.shouldExportToDownloads(context)) {
            runCatching {
                val uri = DiagnosticDownloads.save(
                    context,
                    "renderer_diagnostics.json",
                    "application/json"
                ) { output ->
                    output.write(report.toString(2).toByteArray(Charsets.UTF_8))
                }
                preferences.edit()
                    .putString("downloads_report_uri", uri.toString())
                    .remove("downloads_report_error")
                    .commit()
                Log.i(TAG, "Diagnostic report saved: $uri")
            }.onFailure { failure ->
                preferences.edit()
                    .putString("downloads_report_error", failure.message ?: failure.javaClass.simpleName)
                    .commit()
                Log.e(TAG, "Could not save diagnostic report to Downloads", failure)
            }
        } else {
            preferences.edit()
                .remove("downloads_report_uri")
                .remove("downloads_report_error")
                .commit()
        }
    }

    private fun requestVisiblePixelCopy(
        apiVersion: String,
        frames: Int,
        drawCalls: Int,
        triangles: Int,
        presentedFrames: Int,
        boundsInFrustum: Boolean,
        outsideCorners: Int,
        glError: Int,
        eglError: Int
    ) {
        if (!verifyVisiblePixels || pixelCopyComplete.get() ||
            !pixelCopyPending.compareAndSet(false, true)) return
        val attempt = pixelCopyAttempts.incrementAndGet()
        val posted = mainHandler.post {
            if (!surfaceReady || pixelCopyComplete.get()) {
                pixelCopyActiveAttempt.compareAndSet(attempt, 0)
                pixelCopyPending.set(false)
                return@post
            }
            pixelCopyActiveAttempt.set(attempt)
            val captureWidth = width
            val captureHeight = height
            if (captureWidth <= 0 || captureHeight <= 0 ||
                captureWidth.toLong() * captureHeight.toLong() > Int.MAX_VALUE.toLong()) {
                pixelCopyActiveAttempt.compareAndSet(attempt, 0)
                pixelCopyPending.set(false)
                if (attempt >= MAX_PIXEL_COPY_ATTEMPTS) {
                    pixelCopyComplete.set(true)
                    val failure = "FAILED: PixelCopy has invalid SurfaceView dimensions after $attempt attempts"
                    recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                        presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = failure)
                    onStatus(failure)
                }
                return@post
            }

            val bitmap = runCatching {
                Bitmap.createBitmap(captureWidth, captureHeight, Bitmap.Config.ARGB_8888)
            }.getOrElse { failure ->
                pixelCopyActiveAttempt.compareAndSet(attempt, 0)
                pixelCopyPending.set(false)
                pixelCopyComplete.set(true)
                val message = "FAILED: could not allocate PixelCopy bitmap: ${failure.message}"
                recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                    presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = message)
                onStatus(message)
                return@post
            }

            val bitmapReleased = AtomicBoolean(false)
            fun recycleBitmap() {
                if (bitmapReleased.compareAndSet(false, true)) bitmap.recycle()
            }
            val timeout = Runnable {
                if (pixelCopyActiveAttempt.compareAndSet(attempt, 0) &&
                    pixelCopyPending.compareAndSet(true, false)) {
                    pixelCopyComplete.set(true)
                    recycleBitmap()
                    val message = "FAILED: PixelCopy callback timed out after ${PIXEL_COPY_TIMEOUT_MS / 1000L}s"
                    recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                        presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = message)
                    onStatus(message)
                }
            }
            mainHandler.postDelayed(timeout, PIXEL_COPY_TIMEOUT_MS)

            try {
                PixelCopy.request(this, bitmap, { copyResult ->
                    /* A late callback from a timed-out or destroyed surface must never
                       complete a newer request or overwrite its diagnostic result. */
                    if (!pixelCopyActiveAttempt.compareAndSet(attempt, 0)) {
                        recycleBitmap()
                        return@request
                    }
                    mainHandler.removeCallbacks(timeout)

                    if (copyResult != PixelCopy.SUCCESS) {
                        pixelCopyPending.set(false)
                        recycleBitmap()
                        if (attempt >= MAX_PIXEL_COPY_ATTEMPTS) {
                            pixelCopyComplete.set(true)
                            val message = "FAILED: PixelCopy returned result=$copyResult after $attempt attempts"
                            recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                                presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = message)
                            onStatus(message)
                        } else {
                            Log.w(TAG, "PixelCopy attempt $attempt failed (result=$copyResult); retrying after next presented frame")
                            onStatus("PixelCopy attempt $attempt failed (result=$copyResult); retrying after next presented frame")
                        }
                        return@request
                    }

                    /* Offload pixel scan, PNG compression, MediaStore Downloads export and
                       SharedPreferences commits off the Android UI main thread so rapid activity
                       transitions never trigger keyDispatchingTimedOut ANRs. Keep pixelCopyPending
                       held until verification finishes so software renderers do not starve it. */
                    Thread({
                        try {
                            val pixels = IntArray(captureWidth * captureHeight)
                            bitmap.getPixels(pixels, 0, captureWidth, 0, 0, captureWidth, captureHeight)
                            /* Estimate the actual clear colour from the four corners. A dark
                               blue-grey background must not count as avatar geometry. */
                            val corners = intArrayOf(
                                pixels[0],
                                pixels[captureWidth - 1],
                                pixels[(captureHeight - 1) * captureWidth],
                                pixels[pixels.lastIndex]
                            )
                            fun medianChannel(channel: (Int) -> Int): Int {
                                val values = corners.map(channel).sorted()
                                return (values[1] + values[2]) / 2
                            }
                            val backgroundRed = medianChannel(Color::red)
                            val backgroundGreen = medianChannel(Color::green)
                            val backgroundBlue = medianChannel(Color::blue)
                            val visiblePixels = pixels.count { pixel ->
                                val redDelta = abs(Color.red(pixel) - backgroundRed)
                                val greenDelta = abs(Color.green(pixel) - backgroundGreen)
                                val blueDelta = abs(Color.blue(pixel) - backgroundBlue)
                                redDelta + greenDelta + blueDelta >= 48 &&
                                    maxOf(redDelta, greenDelta, blueDelta) >= 16
                            }
                            val passed = visiblePixels >= MIN_VISIBLE_PIXELS
                            val generatedDiagnostic = glbFile.name.startsWith("diagnostic-seed-1337-")
                            val outputName = when {
                                !passed -> "failed_render.png"
                                generatedDiagnostic -> "generated_avatar_diagnostic.png"
                                else -> "imported_glb_diagnostic.png"
                            }
                            val outputFile = context.getExternalFilesDir(null)?.let { File(it, outputName) }
                            val saved = outputFile != null && runCatching {
                                FileOutputStream(outputFile).use { stream ->
                                    check(bitmap.compress(Bitmap.CompressFormat.PNG, 100, stream)) {
                                        "Bitmap PNG compression failed"
                                    }
                                }
                            }.isSuccess
                            recycleBitmap()
                            pixelCopyComplete.set(true)
                            val screenshot = if (saved) outputFile!!.absolutePath else "UNAVAILABLE"
                            val exportToDownloads = DiagnosticDownloads.shouldExportToDownloads(context)
                            val downloadsScreenshotUri = if (saved && exportToDownloads) runCatching {
                                DiagnosticDownloads.save(context, outputName, "image/png") { output ->
                                    outputFile!!.inputStream().buffered().use { it.copyTo(output) }
                                }
                            }.onFailure { failure ->
                                Log.e(TAG, "Could not save renderer screenshot to Downloads", failure)
                            }.getOrNull() else null
                            context.getSharedPreferences(SMOKE_PREFS, Context.MODE_PRIVATE).edit()
                                .putString("downloads_screenshot_uri", downloadsScreenshotUri?.toString())
                                .commit()
                            val downloadsLabel = when {
                                downloadsScreenshotUri != null -> "; saved to ${DiagnosticDownloads.locationLabel()}/$outputName"
                                exportToDownloads -> "; Downloads screenshot export failed (see renderer_diagnostics.json)"
                                else -> ""
                            }
                            val message = if (passed) {
                                "REAL + VERIFIED: PixelCopy saw $visiblePixels geometry pixels (background RGB=$backgroundRed,$backgroundGreen,$backgroundBlue) after $presentedFrames successful EGL swaps; screenshot=$screenshot$downloadsLabel"
                            } else {
                                "FAILED: PixelCopy saw only $visiblePixels geometry pixels after background subtraction (required >=$MIN_VISIBLE_PIXELS); screenshot=$screenshot$downloadsLabel"
                            }
                            recordSmokeResult(if (passed) "PIXELS_VERIFIED" else "FAILED",
                                apiVersion, frames, drawCalls, triangles, presentedFrames, boundsInFrustum,
                                outsideCorners, glError, eglError, visiblePixels, screenshot,
                                if (passed) "" else message)
                            onStatus(message)
                        } catch (failure: Throwable) {
                            recycleBitmap()
                            pixelCopyComplete.set(true)
                            val message = "FAILED: PixelCopy verification worker threw ${failure.message ?: failure.javaClass.simpleName}"
                            recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                                presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = message)
                            onStatus(message)
                        } finally {
                            pixelCopyPending.set(false)
                        }
                    }, "AvatarForge-PixelVerify").apply {
                        isDaemon = true
                        start()
                    }
                }, mainHandler)
            } catch (failure: Throwable) {
                mainHandler.removeCallbacks(timeout)
                pixelCopyActiveAttempt.compareAndSet(attempt, 0)
                pixelCopyPending.set(false)
                pixelCopyComplete.set(true)
                recycleBitmap()
                val message = "FAILED: PixelCopy request threw ${failure.message ?: failure.javaClass.simpleName}"
                recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                    presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = message)
                onStatus(message)
            }
        }
        if (!posted) {
            pixelCopyActiveAttempt.compareAndSet(attempt, 0)
            pixelCopyPending.set(false)
            pixelCopyComplete.set(true)
            val message = "FAILED: main thread rejected the PixelCopy request"
            recordSmokeResult("FAILED", apiVersion, frames, drawCalls, triangles,
                presentedFrames, boundsInFrustum, outsideCorners, glError, eglError, error = message)
            onStatus(message)
        }
    }
    private external fun nativeCreate(
        surface: android.view.Surface,
        glbPath: String,
        width: Int,
        height: Int,
        preferVulkan: Boolean,
        allowLiveRig: Boolean
    ): Long
    private external fun nativeCreateHumanKit(
        surface: android.view.Surface,
        kitPath: String,
        width: Int,
        height: Int,
        preferVulkan: Boolean
    ): Long
    private external fun nativeResize(handle: Long, width: Int, height: Int)
    private external fun nativeOrbitCamera(handle: Long, deltaYawDeg: Float, deltaPitchDeg: Float, zoomScale: Float)
    private external fun nativePanCamera(handle: Long, deltaRightFrac: Float, deltaUpFrac: Float)
    private external fun nativeResetCamera(handle: Long)
    private external fun nativeSetCameraPreset(handle: Long, presetId: Int)
    private external fun nativeSetLightingPreset(handle: Long, presetId: Int)
    private external fun nativeSetLightRotation(handle: Long, offsetDeg: Float)
    private external fun nativeSetLiveMicroLife(handle: Long, enabled: Boolean)
    private external fun nativeSetInspectionModes(handle: Long, showSkeleton: Boolean, flatShading: Boolean)
    private external fun nativeGetCapabilities(handle: Long): IntArray
    private external fun nativeSetAnimationClip(handle: Long, clipId: Int, speed: Float, loop: Boolean)
    private external fun nativeApplyExpression(handle: Long, expressionId: Int)
    private external fun nativePickRegion(handle: Long, normX: Float, normY: Float): FloatArray
    private external fun nativeClearHighlight(handle: Long)
    private external fun nativeFocusCamera(handle: Long, focus: Int): Boolean
    private external fun nativeRender(handle: Long, deltaSeconds: Float): Boolean
    private external fun nativeWaitIdle(handle: Long)
    private external fun nativeGetInfo(handle: Long): String
    private external fun nativeGetStats(handle: Long): IntArray
    private external fun nativeGetMetrics(handle: Long): LongArray?
    private external fun nativeGetMorphResponse(handle: Long): DoubleArray?
    private external fun nativeGetAnimations(handle: Long): Array<String>?
    private external fun nativeGetAnimationInfo(handle: Long): IntArray?
    private external fun nativeSetAnimation(handle: Long, animation: Int, speed: Float, loop: Boolean): Boolean
    private external fun nativeCrossFadeAnimation(handle: Long, animation: Int, fadeSeconds: Float, speed: Float, loop: Boolean): Boolean
    private external fun nativeSetAnimationOverlay(handle: Long, animation: Int, mask: Int, weight: Float, speed: Float, loop: Boolean, fadeSeconds: Float): Boolean
    private external fun nativeGetAnimationState(handle: Long): FloatArray?
    private external fun nativeSetAnimationPlayback(handle: Long, speed: Float, loop: Boolean, paused: Boolean)
    private external fun nativeSeekAnimation(handle: Long, seconds: Float)
    private external fun nativeGetAnimationTime(handle: Long): Float
    private external fun nativeGetFaceChannels(handle: Long): Array<String>?
    private external fun nativeSetFaceWeights(handle: Long, weights: FloatArray?): Boolean
    private external fun nativeImportMotions(handle: Long, path: String): String?
    private external fun nativeGetJointNames(handle: Long): Array<String>?
    private external fun nativeSetPoseOverride(handle: Long, eulerDeg: FloatArray?, hipsOffset: FloatArray?, ikChains: FloatArray?): Boolean
    private external fun nativeCaptureOffscreenFrame(handle: Long, width: Int, height: Int, transparentCutout: Boolean, deltaSeconds: Float): IntArray?
    private external fun nativeDestroy(handle: Long)

    private fun refreshAnimationsAndFaceRig(handle: Long) {
        val clips = parseAnimations(nativeGetAnimations(handle))
        val infoInts = nativeGetAnimationInfo(handle)
        val entries = clips.mapIndexed { idx, clip ->
            val base = idx * 5
            if (infoInts != null && base + 4 < infoInts.size) {
                AnimationEntry(
                    index = clip.index,
                    name = clip.name,
                    durationSeconds = clip.durationSeconds,
                    looping = infoInts[base] != 0,
                    imported = infoInts[base + 1] != 0,
                    movesRoot = infoInts[base + 2] != 0,
                    travels = infoInts[base + 3] != 0
                )
            } else {
                AnimationEntry(index = clip.index, name = clip.name, durationSeconds = clip.durationSeconds)
            }
        }
        val library = AnimationLibrary(entries)
        val channels = nativeGetFaceChannels(handle)?.toList().orEmpty()
        val joints = nativeGetJointNames(handle)?.toList().orEmpty()
        if (channels.isNotEmpty() && channels != animatorChannelSignature) {
            synchronized(animationLock) {
                val nextAnimator = FaceAnimator(channels, seed = 1337L)
                nextAnimator.setBlinking(autoBlink)
                if (customFaceWeights != null) {
                    nextAnimator.setChannels(customFaceWeights)
                } else if (activeExpressionPreset != null) {
                    nextAnimator.setExpression(activeExpressionPreset, 1f)
                }
                animatorChannelSignature = channels
                faceAnimator = nextAnimator
            }
        } else if (channels.isNotEmpty()) {
            faceAnimator.resetSentState()
        }
        animationClips = clips
        animationLibrary = library
        faceChannels = channels
        jointNames = joints
        Log.i(TAG, "ANIMATIONS count=${clips.size} faceChannels=${channels.size} joints=${joints.size} names=${clips.joinToString(",") { it.name }}")
        animationListener?.let { listener -> mainHandler.post { listener(clips) } }
        animationLibraryListener?.let { listener -> mainHandler.post { listener(library) } }
        faceChannelsListener?.let { listener -> mainHandler.post { listener(channels) } }
        jointNamesListener?.let { listener -> mainHandler.post { listener(joints) } }
    }

    private fun parseMotionImport(line: String?): MotionImportResult {
        if (line.isNullOrBlank()) {
            return MotionImportResult(-1, 0, 0, 0, 0, 0, false, "No motion import response from native engine.")
        }
        val parts = line.split('|', limit = 8)
        return MotionImportResult(
            rc = parts.getOrNull(0)?.toIntOrNull() ?: -1,
            sourceJoints = parts.getOrNull(1)?.toIntOrNull() ?: 0,
            recognisedJoints = parts.getOrNull(2)?.toIntOrNull() ?: 0,
            mappedJoints = parts.getOrNull(3)?.toIntOrNull() ?: 0,
            animationsInFile = parts.getOrNull(4)?.toIntOrNull() ?: 0,
            animationsAdded = parts.getOrNull(5)?.toIntOrNull() ?: 0,
            compatible = (parts.getOrNull(6)?.toIntOrNull() ?: 0) != 0,
            message = parts.getOrNull(7)?.ifBlank { "Completed." } ?: "Completed."
        )
    }

    private fun parseAnimations(entries: Array<String>?): List<AnimationClip> =
        entries.orEmpty().mapIndexed { index, entry ->
            AnimationClip(
                index = index,
                name = entry.substringBeforeLast('|').ifBlank { "animation ${index + 1}" },
                durationSeconds = entry.substringAfterLast('|', "0").toFloatOrNull()?.takeIf { it.isFinite() } ?: 0f
            )
        }

    companion object {
        private const val TAG = "AvatarForge"
        private const val SMOKE_PREFS = "avatarforge_renderer_smoke"
        private const val MIN_VISIBLE_PIXELS = 5_000
        private const val MAX_PIXEL_COPY_ATTEMPTS = 3
        private const val PIXEL_COPY_TIMEOUT_MS = 15_000L
        /** Fail only when frames return for this long without a single valid presented frame. */
        private const val NO_VALID_FRAME_TIMEOUT_NS = 15_000_000_000L
        /** After a session has rendered, report (not kill) a gap this long with no valid frame. */
        private const val STALL_TIMEOUT_NS = 15_000_000_000L
        private const val TELEMETRY_PERIOD_NS = 1_000_000_000L
        private const val FRAME_WINDOW = 240
        /** Must match nativeGetMetrics in avatarforge_renderer_jni.cpp. */
        private const val METRIC_COUNT = 32
        private const val METRIC_LAYOUT_VERSION = 1L
        const val TELEMETRY_FILE = "renderer_telemetry.json"
        /** "No animation": the model stands in its rest pose. */
        const val NO_ANIMATION = -1

        /**
         * Most recent measured snapshot from any AvatarForge render session in this process,
         * including the final snapshot of a session that has ended. Null until a renderer has
         * produced one. Diagnostics screens and instrumentation read this instead of guessing.
         */
        @Volatile
        var latestTelemetry: RendererTelemetry? = null
            private set

        init { System.loadLibrary("mega_hub_avatarforge") }
    }
}


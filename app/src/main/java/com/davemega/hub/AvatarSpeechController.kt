package com.davemega.hub

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.speech.RecognitionListener
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import com.davemega.hub.avatarforge.AvatarForgeSurfaceView
import com.davemega.hub.avatarforge.animation.LipSyncTimeline
import com.davemega.hub.avatarforge.animation.SpeechEmotion
import com.davemega.hub.avatarforge.animation.Viseme
import java.util.Locale
import java.util.UUID

/**
 * Pure, JVM-testable text preparation and timing utilities for spoken avatar utterances.
 */
object AvatarSpeechText {
    data class WordSpan(val word: String, val start: Int, val endExclusive: Int)

    private val CODE_FENCE_REGEX = Regex("```[\\s\\S]*?```")
    private val INLINE_MARKDOWN_REGEX = Regex("[*`_~]+")
    private val HEADING_REGEX = Regex("(?m)^#{1,6}\\s*")
    private val MULTI_SPACE_REGEX = Regex("[ \\t]{2,}")

    /**
     * Strips Markdown formatting so Android TTS speaks clean natural sentences instead of reading
     * `"asterisk"` or `"backtick"` aloud when voicing an AI response.
     */
    fun cleanForSpeech(raw: String): String {
        if (raw.isBlank()) return ""
        val withoutFences = raw.replace(CODE_FENCE_REGEX, " [code snippet] ")
        val withoutHeadings = withoutFences.replace(HEADING_REGEX, "")
        val withoutFormatting = withoutHeadings.replace(INLINE_MARKDOWN_REGEX, "")
        return withoutFormatting.replace(MULTI_SPACE_REGEX, " ").trim()
    }

    /** Maps a `SpeechSettings` rate (`0.25x..4.0x`) onto expected spoken characters per second. */
    fun estimateCharsPerSecond(rate: Float): Float {
        val safeRate = if (rate.isFinite()) rate.coerceIn(SpeechSettings.MIN_RATE, SpeechSettings.MAX_RATE) else 1.0f
        return (LipSyncTimeline.DEFAULT_CHARS_PER_SECOND * safeRate).coerceIn(4f, 48f)
    }

    /** Splits [cleanText] into character-indexed word spans for live subtitle highlighting. */
    fun splitWordSpans(cleanText: String): List<WordSpan> {
        if (cleanText.isEmpty()) return emptyList()
        val out = ArrayList<WordSpan>()
        var i = 0
        while (i < cleanText.length) {
            while (i < cleanText.length && cleanText[i].isWhitespace()) i++
            if (i >= cleanText.length) break
            val start = i
            while (i < cleanText.length && !cleanText[i].isWhitespace()) i++
            out += WordSpan(cleanText.substring(start, i), start, i)
        }
        return out
    }
}

/**
 * Unified Android TTS + 52-channel ARKit GPU FaceRig lip-sync + live microphone `SpeechRecognizer`
 * controller shared across the Avatar Studio, Voice Stage, and AI Companion pages.
 */
class AvatarSpeechController(
    context: Context,
    initialSettings: SpeechSettings,
    private val onPersistSettings: (SpeechSettings) -> Unit = {}
) {
    private val appContext = context.applicationContext
    private val mainHandler = Handler(Looper.getMainLooper())
    private val audioManager = appContext.getSystemService(Context.AUDIO_SERVICE) as? AudioManager

    private val audioFocusRequest: AudioFocusRequest = AudioFocusRequest.Builder(
        AudioManager.AUDIOFOCUS_GAIN_TRANSIENT_MAY_DUCK
    )
        .setAudioAttributes(
            AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_ASSISTANCE_ACCESSIBILITY)
                .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                .build()
        )
        .setOnAudioFocusChangeListener { change ->
            if (change == AudioManager.AUDIOFOCUS_LOSS || change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) {
                mainHandler.post { stopSpeaking() }
            }
        }
        .build()

    private var tts: TextToSpeech? = null
    private var defaultVoiceName: String? = null
    private var speechRecognizer: SpeechRecognizer? = null
    private var boundSurface: AvatarForgeSurfaceView? = null
    private var activeUtteranceId: String? = null
    private var silentFallbackRunnable: Runnable? = null
    private var pendingFinalTranscriptCallback: ((String) -> Unit)? = null

    var settings by mutableStateOf(initialSettings.normalized())
        private set

    var emotion by mutableStateOf(SpeechEmotion.AUTO)

    var ttsReady by mutableStateOf(false)
        private set

    var voiceStatus by mutableStateOf("Speech engine starting…")
        private set

    var availableVoices by mutableStateOf<List<String>>(emptyList())
        private set

    var isSpeaking by mutableStateOf(false)
        private set

    var spokenText by mutableStateOf("")
        private set

    var activeWordStart by mutableIntStateOf(-1)
        private set

    var activeWordEnd by mutableIntStateOf(-1)
        private set

    var activeViseme by mutableStateOf(Viseme.REST)
        private set

    var lipSyncProgress by mutableFloatStateOf(0f)
        private set

    var isListening by mutableStateOf(false)
        private set

    var micLevel01 by mutableFloatStateOf(0f)
        private set

    var liveTranscript by mutableStateOf("")
        private set

    var micStatus by mutableStateOf("Tap Mic to talk")
        private set

    init {
        val engine = TextToSpeech(appContext) { result ->
            mainHandler.post {
                ttsReady = result == TextToSpeech.SUCCESS
                if (ttsReady) {
                    attachProgressListener(tts)
                    applySpeechToEngine(tts, settings)
                    voiceStatus = "Speech engine ready · 52-channel viseme lip-sync linked"
                } else {
                    voiceStatus = "Device TTS unavailable · silent 3D viseme preview ready"
                }
            }
        }
        tts = engine
    }

    private fun attachProgressListener(engine: TextToSpeech?) {
        engine?.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
            override fun onStart(utteranceId: String?) {
                mainHandler.post {
                    if (utteranceId != activeUtteranceId) return@post
                    isSpeaking = true
                }
            }

            override fun onRangeStart(utteranceId: String?, start: Int, end: Int, frame: Int) {
                boundSurface?.syncLipSyncToChar(start)
                mainHandler.post {
                    if (utteranceId != activeUtteranceId) return@post
                    activeWordStart = start
                    activeWordEnd = end
                }
            }

            override fun onDone(utteranceId: String?) {
                mainHandler.post { finishUtteranceIfMatching(utteranceId) }
            }

            override fun onStop(utteranceId: String?, interrupted: Boolean) {
                mainHandler.post { finishUtteranceIfMatching(utteranceId) }
            }

            @Deprecated("Required by UtteranceProgressListener")
            override fun onError(utteranceId: String?) {
                mainHandler.post { finishUtteranceIfMatching(utteranceId) }
            }

            override fun onError(utteranceId: String?, errorCode: Int) {
                mainHandler.post { finishUtteranceIfMatching(utteranceId) }
            }
        })
    }

    private fun finishUtteranceIfMatching(utteranceId: String?) {
        if (utteranceId == null || utteranceId != activeUtteranceId) return
        activeUtteranceId = null
        isSpeaking = false
        activeWordStart = -1
        activeWordEnd = -1
        activeViseme = Viseme.REST
        lipSyncProgress = 0f
        boundSurface?.stopLipSync()
        audioManager?.abandonAudioFocusRequest(audioFocusRequest)
    }

    private fun applySpeechToEngine(engine: TextToSpeech?, s: SpeechSettings) {
        val clean = s.normalized()
        engine?.setSpeechRate(clean.rate)
        engine?.setPitch(clean.pitch)
        val voices = try {
            engine?.voices?.mapNotNull { it.name }?.sorted().orEmpty()
        } catch (_: Exception) {
            emptyList()
        }
        availableVoices = voices
        if (defaultVoiceName == null) {
            defaultVoiceName = try {
                engine?.defaultVoice?.name ?: engine?.voice?.name
            } catch (_: Exception) {
                null
            }
        }
        val resolved = SpeechVoices.resolve(voices, clean.voiceName)
            ?: defaultVoiceName?.takeIf { it in voices }
        if (resolved != null) {
            try {
                engine?.voices?.firstOrNull { it.name == resolved }?.let { engine.voice = it }
            } catch (_: Exception) {
                // Keep engine default if a vendor voice rejects runtime switching.
            }
        }
    }

    fun updateSettings(updated: SpeechSettings) {
        val clean = updated.normalized()
        settings = clean
        applySpeechToEngine(tts, clean)
        onPersistSettings(clean)
    }

    /** Connects or disconnects the currently visible 3D [AvatarForgeSurfaceView] viewport. */
    fun bindSurfaceView(view: AvatarForgeSurfaceView?) {
        if (boundSurface === view) return
        boundSurface?.setLipSyncStateListener(null)
        boundSurface = view
        view?.setLipSyncStateListener { speaking, viseme, progress ->
            activeViseme = viseme
            lipSyncProgress = progress
            if (!speaking && activeUtteranceId == null) {
                isSpeaking = false
            }
        }
        if (view != null && isSpeaking && spokenText.isNotEmpty()) {
            val cps = AvatarSpeechText.estimateCharsPerSecond(settings.rate)
            view.speakWithLipSync(spokenText, charsPerSecond = cps, emotion = emotion)
            if (activeWordStart >= 0) {
                view.syncLipSyncToChar(activeWordStart)
            }
        }
    }

    fun unbindSurfaceView(view: AvatarForgeSurfaceView?) {
        if (view != null && boundSurface === view) {
            boundSurface?.setLipSyncStateListener(null)
            boundSurface = null
        }
    }

    /**
     * Speaks [rawText] through Android TTS (when available) and simultaneously drives the bound
     * 3D avatar's 52 ARKit face channels with word-synced visemes, conversational brows, and blinks.
     */
    fun speak(rawText: String, overrideEmotion: SpeechEmotion? = null) {
        val cleaned = AvatarSpeechText.cleanForSpeech(rawText)
        if (cleaned.isEmpty()) return
        if (isListening) stopListening()
        cancelSilentFallback()

        val chosenEmotion = overrideEmotion ?: emotion
        val cps = AvatarSpeechText.estimateCharsPerSecond(settings.rate)
        val utteranceId = "megahub-utt-${UUID.randomUUID()}"
        activeUtteranceId = utteranceId
        spokenText = cleaned
        activeWordStart = 0
        activeWordEnd = cleaned.indexOfFirst { it.isWhitespace() }.let { if (it < 0) cleaned.length else it }
        isSpeaking = true

        val timeline = boundSurface?.speakWithLipSync(cleaned, charsPerSecond = cps, emotion = chosenEmotion)
            ?: LipSyncTimeline.fromText(cleaned, charsPerSecond = cps)

        val engine = tts
        if (ttsReady && engine != null) {
            applySpeechToEngine(engine, settings)
            audioManager?.requestAudioFocus(audioFocusRequest)
            val params = Bundle().apply {
                putFloat(TextToSpeech.Engine.KEY_PARAM_VOLUME, 1.0f)
            }
            val rc = engine.speak(cleaned, TextToSpeech.QUEUE_FLUSH, params, utteranceId)
            if (rc == TextToSpeech.SUCCESS) {
                voiceStatus = "Speaking with live 52-channel viseme sync (${chosenEmotion.label})"
                return
            }
        }

        // Silent 3D viseme preview fallback (e.g., headless CI emulator without TTS voices installed)
        voiceStatus = "Animating 3D visemes (${chosenEmotion.label}) · device audio TTS unavailable"
        val spans = AvatarSpeechText.splitWordSpans(cleaned)
        val startedAtMs = System.currentTimeMillis()
        val durationMs = (timeline.durationSeconds * 1000f).toLong().coerceAtLeast(600L)
        val tick = object : Runnable {
            override fun run() {
                if (activeUtteranceId != utteranceId) return
                val elapsed = System.currentTimeMillis() - startedAtMs
                if (elapsed >= durationMs) {
                    finishUtteranceIfMatching(utteranceId)
                    return
                }
                val frac = elapsed.toFloat() / durationMs.toFloat()
                if (spans.isNotEmpty()) {
                    val span = spans[(frac * spans.size).toInt().coerceIn(0, spans.lastIndex)]
                    activeWordStart = span.start
                    activeWordEnd = span.endExclusive
                }
                if (boundSurface == null) {
                    val tSec = frac * timeline.durationSeconds
                    activeViseme = timeline.visemeAt(tSec)
                    lipSyncProgress = frac
                }
                mainHandler.postDelayed(this, 60L)
            }
        }
        silentFallbackRunnable = tick
        mainHandler.postDelayed(tick, 60L)
    }

    private fun cancelSilentFallback() {
        silentFallbackRunnable?.let { mainHandler.removeCallbacks(it) }
        silentFallbackRunnable = null
    }

    fun stopSpeaking() {
        cancelSilentFallback()
        activeUtteranceId = null
        try {
            tts?.stop()
        } catch (_: Exception) {
        }
        boundSurface?.stopLipSync()
        audioManager?.abandonAudioFocusRequest(audioFocusRequest)
        isSpeaking = false
        activeWordStart = -1
        activeWordEnd = -1
        activeViseme = Viseme.REST
        lipSyncProgress = 0f
    }

    fun hasRecordAudioPermission(): Boolean =
        ContextCompat.checkSelfPermission(appContext, Manifest.permission.RECORD_AUDIO) ==
            PackageManager.PERMISSION_GRANTED

    /**
     * Starts live microphone speech-to-text recognition on the main thread. Interrupts active TTS
     * playback automatically ("barge-in") so the user can speak naturally at any point.
     */
    fun startListening(onFinalTranscript: (String) -> Unit) {
        if (ContextCompat.checkSelfPermission(appContext, Manifest.permission.RECORD_AUDIO) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            micStatus = "Microphone permission is required for voice input"
            return
        }
        if (!SpeechRecognizer.isRecognitionAvailable(appContext)) {
            micStatus = "Speech recognition service is not installed on this device"
            return
        }
        stopSpeaking()
        stopListening()

        pendingFinalTranscriptCallback = onFinalTranscript
        liveTranscript = ""
        micLevel01 = 0f

        val recognizer = SpeechRecognizer.createSpeechRecognizer(appContext)
        speechRecognizer = recognizer
        recognizer.setRecognitionListener(object : RecognitionListener {
            override fun onReadyForSpeech(params: Bundle?) {
                isListening = true
                micStatus = "Listening… speak naturally"
            }

            override fun onBeginningOfSpeech() {
                isListening = true
                micStatus = "Capturing voice…"
            }

            override fun onRmsChanged(rmsdB: Float) {
                micLevel01 = ((rmsdB + 2f) / 12f).coerceIn(0f, 1f)
            }

            override fun onBufferReceived(buffer: ByteArray?) = Unit

            override fun onEndOfSpeech() {
                micLevel01 = 0f
                micStatus = "Processing speech…"
            }

            override fun onError(error: Int) {
                isListening = false
                micLevel01 = 0f
                micStatus = when (error) {
                    SpeechRecognizer.ERROR_NO_MATCH -> "Didn't catch that — tap Mic to try again"
                    SpeechRecognizer.ERROR_SPEECH_TIMEOUT -> "No speech heard — tap Mic to speak"
                    SpeechRecognizer.ERROR_INSUFFICIENT_PERMISSIONS -> "Microphone permission denied"
                    SpeechRecognizer.ERROR_NETWORK, SpeechRecognizer.ERROR_NETWORK_TIMEOUT ->
                        "Network speech recognizer unavailable"
                    else -> "Voice input stopped (code $error)"
                }
                destroyRecognizerQuietly()
            }

            override fun onPartialResults(partialResults: Bundle?) {
                val partial = partialResults
                    ?.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION)
                    ?.firstOrNull()
                    ?.trim()
                    .orEmpty()
                if (partial.isNotEmpty()) {
                    liveTranscript = partial
                }
            }

            override fun onResults(results: Bundle?) {
                val spoken = results
                    ?.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION)
                    ?.firstOrNull()
                    ?.trim()
                    .orEmpty()
                    .ifEmpty { liveTranscript.trim() }
                isListening = false
                micLevel01 = 0f
                val callback = pendingFinalTranscriptCallback
                pendingFinalTranscriptCallback = null
                destroyRecognizerQuietly()
                if (spoken.isNotEmpty()) {
                    liveTranscript = spoken
                    micStatus = "Heard: \"$spoken\""
                    callback?.invoke(spoken)
                } else {
                    micStatus = "No words recognized — tap Mic to try again"
                }
            }

            override fun onEvent(eventType: Int, params: Bundle?) = Unit
        })

        val intent = Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH).apply {
            putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
            putExtra(RecognizerIntent.EXTRA_LANGUAGE, Locale.getDefault())
            putExtra(RecognizerIntent.EXTRA_PARTIAL_RESULTS, true)
            putExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 1)
        }
        isListening = true
        micStatus = "Starting microphone…"
        recognizer.startListening(intent)
    }

    fun stopListening() {
        pendingFinalTranscriptCallback = null
        isListening = false
        micLevel01 = 0f
        destroyRecognizerQuietly()
    }

    private fun destroyRecognizerQuietly() {
        val current = speechRecognizer ?: return
        speechRecognizer = null
        try {
            current.cancel()
        } catch (_: Exception) {
        }
        try {
            current.destroy()
        } catch (_: Exception) {
        }
    }

    fun shutdown() {
        stopListening()
        stopSpeaking()
        boundSurface?.setLipSyncStateListener(null)
        boundSurface = null
        try {
            tts?.stop()
            tts?.shutdown()
        } catch (_: Exception) {
        }
        tts = null
    }
}

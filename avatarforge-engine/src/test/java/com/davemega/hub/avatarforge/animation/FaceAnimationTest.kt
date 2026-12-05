package com.davemega.hub.avatarforge.animation

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

class FaceAnimationTest {

    @Test
    fun allVisemesAndExpressionsTargetValidArkitChannels() {
        assertEquals(52, FaceChannels.ARKIT.size)
        assertEquals(52, FaceChannels.ARKIT.toSet().size)
        val valid = FaceChannels.ARKIT.toSet()
        for (viseme in Viseme.entries) {
            for ((channel, weight) in viseme.weights) {
                assertTrue("Unknown viseme channel $channel in $viseme", channel in valid)
                assertTrue("Out-of-range weight $weight in $viseme", weight in 0f..1f)
            }
        }
        for (preset in ExpressionPresets.ALL) {
            for ((channel, weight) in preset.weights) {
                assertTrue("Unknown expression channel $channel in ${preset.name}", channel in valid)
                assertTrue("Out-of-range weight $weight in ${preset.name}", weight in 0f..1f)
            }
        }
    }

    @Test
    fun lipSyncTimelineRecognizesEnglishDigraphsDiphthongsAndSilentFinalE() {
        val think = LipSyncTimeline.fromText("think", charsPerSecond = 14f)
        assertTrue(think.keyCount >= 2)
        assertEquals(Viseme.TH, think.key(0).viseme)
        assertTrue((think.key(0).viseme.weights["tongueOut"] ?: 0f) > 0.30f)

        val she = LipSyncTimeline.fromText("she", charsPerSecond = 14f)
        assertEquals(Viseme.SH, she.key(0).viseme)
        assertEquals(Viseme.EE, she.key(1).viseme)

        val phone = LipSyncTimeline.fromText("phone", charsPerSecond = 14f)
        assertEquals(Viseme.FV, phone.key(0).viseme)
        assertEquals(Viseme.OH, phone.key(1).viseme)
        assertEquals(Viseme.TD, phone.key(2).viseme)
        // Silent final 'e' in "phone" goes straight to REST rather than emitting EE
        assertEquals(Viseme.REST, phone.key(3).viseme)

        val now = LipSyncTimeline.fromText("now", charsPerSecond = 14f)
        val visemes = (0 until now.keyCount).map { now.key(it).viseme }
        assertTrue(visemes.contains(Viseme.AA))
        assertTrue(visemes.contains(Viseme.OO))
    }

    @Test
    fun speechEmotionAutoDetectsConversationalCues() {
        assertEquals("surprised", SpeechEmotion.AUTO.resolve("Wow, really").preset.name)
        assertEquals("sad", SpeechEmotion.AUTO.resolve("Sorry about that.").preset.name)
        assertEquals("skeptical", SpeechEmotion.AUTO.resolve("How are you doing today?").preset.name)
        val joyful = SpeechEmotion.AUTO.resolve("Welcome back, great to see you!")
        assertEquals("smile", joyful.preset.name)
        assertTrue(joyful.strength >= 0.45f)
    }

    @Test
    fun faceAnimatorBlendsSpeechOverExpressionBlinksAndEasesShutCleanly() {
        val animator = FaceAnimator(FaceChannels.ARKIT, seed = 42L)
        animator.setBlinking(false)
        animator.setExpression(ExpressionPresets.JOY, 1f)

        repeat(10) { animator.tick(0.05f) }
        val preSpeechSmile = animator.weightOf("mouthSmileLeft")
        val preSpeechCheek = animator.weightOf("cheekSquintLeft")
        assertTrue(preSpeechSmile > 0.65f)
        assertTrue(preSpeechCheek > 0.40f)

        val timeline = animator.speakText("Hello there friend!", charsPerSecond = 12f, emotion = SpeechEmotion.AUTO)
        assertTrue(animator.speaking)
        assertTrue(animator.hasActiveOverride())

        // Jump via word-boundary char offset ("there" starts at index 6 -> TH viseme)
        animator.syncSpeechToChar(6)
        repeat(4) { animator.tick(0.016f) }
        assertEquals(Viseme.TH, animator.activeViseme)
        assertTrue(animator.weightOf("tongueOut") > 0.15f)
        // Upper-face joy remains intact while mouth smile ducks to make room for visemes
        assertTrue(animator.weightOf("cheekSquintLeft") > 0.40f)
        assertTrue(animator.weightOf("mouthSmileLeft") < preSpeechSmile)

        // Manual blink works cleanly during active speech
        animator.setBlinking(true)
        animator.triggerBlink()
        val blinkWeights = animator.tick(0.075f)
        assertNotNull(blinkWeights)
        assertTrue(animator.weightOf("eyeBlinkLeft") > 0.8f)

        // Clear expression & stop speech: residual jaw/lip weights ease smoothly to rest before releasing override
        animator.setBlinking(false)
        animator.setExpression(ExpressionPresets.NEUTRAL, 0f)
        animator.stopSpeech()
        assertFalse(animator.speaking)
        assertTrue("Override must remain true while jaw eases shut", animator.hasActiveOverride())

        repeat(20) { animator.tick(0.05f) }
        assertFalse("Override must release once eased weights reach zero", animator.hasActiveOverride())
        assertTrue(timeline.durationSeconds > 0.5f)
    }

    @Test
    fun vampireRageExpressionAndFeralSpeechKeepUpperFaceLockedWithoutFlicker() {
        assertEquals(ExpressionPresets.VAMPIRE_RAGE, ExpressionPresets.find("vampire_rage"))
        assertEquals(ExpressionPresets.VAMPIRE_RAGE, ExpressionPresets.find("Vampire Rage"))
        assertTrue(ExpressionPresets.ALL.contains(ExpressionPresets.VAMPIRE_RAGE))

        val feral = SpeechEmotion.FERAL.resolve("Any line")
        assertEquals("vampire_rage", feral.preset.name)
        assertEquals(1.0f, feral.strength, 0.001f)
        assertEquals("smirk", SpeechEmotion.SULTRY.resolve("Come closer").preset.name)
        assertEquals("vampire_rage", SpeechEmotion.AUTO.resolve("Watch my fangs gleam in the blood moon!").preset.name)

        // Speaking closed-lip syllables ("mama") in FERAL mode must keep upper-face rage triad high
        // and suppress polite conversational browInnerUp so GPU glowing crimson eyes never flicker.
        val animator = FaceAnimator(FaceChannels.ARKIT, seed = 7L)
        animator.setBlinking(false)
        animator.speakText("mama bite the night", charsPerSecond = 10f, emotion = SpeechEmotion.FERAL)
        repeat(12) { animator.tick(0.025f) }
        assertTrue(animator.weightOf("browDownLeft") > 0.90f)
        assertTrue(animator.weightOf("noseSneerLeft") > 0.90f)
        assertTrue(animator.weightOf("eyeSquintLeft") > 0.60f)
        assertTrue(animator.weightOf("browInnerUp") < 0.01f)
    }
}

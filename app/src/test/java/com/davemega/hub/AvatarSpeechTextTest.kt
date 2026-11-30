package com.davemega.hub

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class AvatarSpeechTextTest {

    @Test
    fun cleanForSpeechStripsMarkdownHeadingsBoldAndCodeBlocks() {
        val raw = """
            ## Greeting
            Hello **friend**! Here is `val x = 1` and a block:
            ```kotlin
            println("hi")
            ```
            Nice to _meet_ you!
        """.trimIndent()

        val cleaned = AvatarSpeechText.cleanForSpeech(raw)
        assertTrue(!cleaned.contains("**"))
        assertTrue(!cleaned.contains("`"))
        assertTrue(!cleaned.contains("##"))
        assertTrue(cleaned.contains("Hello friend!"))
        assertTrue(cleaned.contains("[code snippet]"))
    }

    @Test
    fun splitWordSpansPreservesExactCharacterIndicesForLiveHighlighting() {
        val text = "Hello   there, 3D avatar!"
        val spans = AvatarSpeechText.splitWordSpans(text)
        assertEquals(listOf("Hello", "there,", "3D", "avatar!"), spans.map { it.word })
        for (span in spans) {
            assertEquals(span.word, text.substring(span.start, span.endExclusive))
        }
    }

    @Test
    fun estimateCharsPerSecondScalesAndClampsCleanly() {
        assertEquals(14f, AvatarSpeechText.estimateCharsPerSecond(1.0f), 0.01f)
        assertEquals(21f, AvatarSpeechText.estimateCharsPerSecond(1.5f), 0.01f)
        assertTrue(AvatarSpeechText.estimateCharsPerSecond(Float.NaN) == 14f)
        assertTrue(AvatarSpeechText.estimateCharsPerSecond(99f) <= 48f)
    }
}

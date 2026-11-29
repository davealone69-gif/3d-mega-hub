package com.davemega.hub

import com.davemega.hub.avatarforge.GlbValidator
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class GlbShowcaseConverterTest {
    @get:Rule
    val folder = TemporaryFolder()

    private fun parseJson(glb: File): JSONObject {
        val bytes = glb.readBytes()
        val len = ByteBuffer.wrap(bytes, 12, 4).order(ByteOrder.LITTLE_ENDIAN).int
        return JSONObject(String(bytes, 20, len, Charsets.UTF_8))
    }

    private fun animDuration(doc: JSONObject, anim: JSONObject): Double {
        val samplers = anim.getJSONArray("samplers")
        val accessors = doc.getJSONArray("accessors")
        var mx = 0.0
        for (i in 0 until samplers.length()) {
            val inAcc = accessors.getJSONObject(samplers.getJSONObject(i).getInt("input"))
            mx = maxOf(mx, inAcc.getJSONArray("max").getDouble(0))
        }
        return mx
    }

    private fun buildShowcaseGlb(
        out: File,
        skinCount: Int,
        jointCount: Int,
        rowPlacements: List<Triple<Double, Double, Int>> // (x, z, periodFrames; 0 = static copy)
    ) {
        val bin = ByteArrayOutputStream()
        val views = JSONArray()
        val accs = JSONArray()

        fun addView(bytes: ByteArray): Int {
            while ((bin.size() and 3) != 0) bin.write(0)
            val idx = views.length()
            views.put(JSONObject().put("buffer", 0).put("byteOffset", bin.size()).put("byteLength", bytes.size))
            bin.write(bytes)
            return idx
        }

        fun addFloats(values: FloatArray, count: Int, type: String, bounds: Boolean = false): Int {
            val bb = ByteBuffer.allocate(values.size * 4).order(ByteOrder.LITTLE_ENDIAN)
            values.forEach { bb.putFloat(it) }
            val width = values.size / count
            val entry = JSONObject()
                .put("bufferView", addView(bb.array()))
                .put("componentType", 5126)
                .put("count", count)
                .put("type", type)
            if (bounds) {
                val mn = FloatArray(width) { Float.POSITIVE_INFINITY }
                val mx = FloatArray(width) { Float.NEGATIVE_INFINITY }
                for (r in 0 until count) {
                    for (c in 0 until width) {
                        val v = values[r * width + c]
                        if (v < mn[c]) mn[c] = v
                        if (v > mx[c]) mx[c] = v
                    }
                }
                entry.put("min", JSONArray().apply { mn.forEach { put(it.toDouble()) } })
                entry.put("max", JSONArray().apply { mx.forEach { put(it.toDouble()) } })
            }
            val idx = accs.length()
            accs.put(entry)
            return idx
        }

        fun addShorts(values: ShortArray, count: Int, type: String): Int {
            val bb = ByteBuffer.allocate(values.size * 2).order(ByteOrder.LITTLE_ENDIAN)
            values.forEach { bb.putShort(it) }
            val idx = accs.length()
            accs.put(
                JSONObject()
                    .put("bufferView", addView(bb.array()))
                    .put("componentType", 5123)
                    .put("count", count)
                    .put("type", type)
            )
            return idx
        }

        // Mesh with 3 vertices spanning height 1.65 m
        val posAcc = addFloats(
            floatArrayOf(-0.15f, 0.0f, 0.0f, 0.15f, 0.0f, 0.0f, 0.0f, 1.65f, 0.05f),
            3,
            "VEC3",
            bounds = true
        )
        val jntAcc = addShorts(shortArrayOf(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0), 3, "VEC4")
        val wgtAcc = addFloats(floatArrayOf(1f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 1f, 0f, 0f, 0f), 3, "VEC4")
        val idxAcc = addShorts(shortArrayOf(0, 1, 2), 3, "SCALAR")

        val ibm = FloatArray(jointCount * 16)
        for (j in 0 until jointCount) {
            ibm[j * 16 + 0] = 1f
            ibm[j * 16 + 5] = 1f
            ibm[j * 16 + 10] = 1f
            ibm[j * 16 + 15] = 1f
        }
        val ibmAcc = addFloats(ibm, jointCount, "MAT4")

        val frames = 91 // 3.0s @ 30 Hz
        val times = FloatArray(frames) { (it + 1) / 30f }
        val timeAcc = addFloats(times, frames, "SCALAR", bounds = true)

        val nodes = JSONArray()
        val skins = JSONArray()
        val sceneRoots = JSONArray()
        val samplers = JSONArray()
        val channels = JSONArray()

        val stride = jointCount + 2 // 1 parent frame + jointCount joints + 1 mesh node
        for (s in 0 until skinCount) {
            val (px, pz, period) = rowPlacements[s]
            val base = s * stride
            sceneRoots.put(base)
            sceneRoots.put(base + 1 + jointCount)

            // Copy root frame node carrying world X/Z placement
            nodes.put(
                JSONObject()
                    .put("name", "RootFrame_$s")
                    .put("translation", JSONArray().put(px).put(0.0).put(pz))
                    .put("children", JSONArray().put(base + 1))
            )

            val jointIndices = JSONArray()
            for (j in 0 until jointCount) {
                val nodeIdx = base + 1 + j
                jointIndices.put(nodeIdx)
                val baseName = when (j) {
                    0 -> "mixamorig:Hips"
                    1 -> "mixamorig:LeftArm"
                    2 -> "mixamorig:RightArm"
                    else -> "mixamorig:Joint$j"
                }
                val tx = when (j) {
                    1 -> 0.18
                    2 -> -0.18
                    else -> 0.0
                }
                val ty = if (j == 0) 0.92 else 0.05
                val jNode = JSONObject()
                    .put("name", "${baseName}_$s")
                    .put("translation", JSONArray().put(tx).put(ty).put(0.0))
                if (j + 1 < jointCount) {
                    jNode.put("children", JSONArray().put(nodeIdx + 1))
                }
                nodes.put(jNode)
            }

            // Mesh node
            nodes.put(
                JSONObject()
                    .put("name", "Body_$s")
                    .put("mesh", 0)
                    .put("skin", s)
            )
            skins.put(JSONObject().put("joints", jointIndices).put("inverseBindMatrices", ibmAcc))

            if (period > 0) {
                val quats = FloatArray(frames * 4)
                for (f in 0 until frames) {
                    val phase = 2.0 * PI * (f % period).toDouble() / period.toDouble()
                    val rad = (0.35 + 0.02 * s) * (0.5 - 0.5 * cos(phase))
                    quats[f * 4 + 0] = 0f
                    quats[f * 4 + 1] = 0f
                    quats[f * 4 + 2] = sin(rad * 0.5).toFloat()
                    quats[f * 4 + 3] = cos(rad * 0.5).toFloat()
                }
                val qAcc = addFloats(quats, frames, "VEC4")
                val sampIdx = samplers.length()
                samplers.put(JSONObject().put("input", timeAcc).put("output", qAcc).put("interpolation", "LINEAR"))
                channels.put(
                    JSONObject()
                        .put("sampler", sampIdx)
                        .put("target", JSONObject().put("node", base + 2).put("path", "rotation"))
                )
            }
        }

        val mesh = JSONObject().put(
            "primitives",
            JSONArray().put(
                JSONObject()
                    .put(
                        "attributes",
                        JSONObject().put("POSITION", posAcc).put("JOINTS_0", jntAcc).put("WEIGHTS_0", wgtAcc)
                    )
                    .put("indices", idxAcc)
                    .put("material", 0)
            )
        )
        val doc = JSONObject()
            .put("asset", JSONObject().put("version", "2.0").put("generator", "UnitTestShowcase"))
            .put("scene", 0)
            .put("scenes", JSONArray().put(JSONObject().put("nodes", sceneRoots)))
            .put("nodes", nodes)
            .put("meshes", JSONArray().put(mesh))
            .put("materials", JSONArray().put(JSONObject().put("name", "CharacterSkin_0")))
            .put("skins", skins)
            .put(
                "animations",
                JSONArray().put(JSONObject().put("name", "Animation").put("samplers", samplers).put("channels", channels))
            )
            .put("accessors", accs)
            .put("bufferViews", views)

        while ((bin.size() and 3) != 0) bin.write(0)
        val binBytes = bin.toByteArray()
        doc.put("buffers", JSONArray().put(JSONObject().put("byteLength", binBytes.size)))

        val jsonBytes = doc.toString().toByteArray(Charsets.UTF_8)
        val jsonPad = (4 - (jsonBytes.size and 3)) and 3
        val jsonAligned = jsonBytes.size + jsonPad
        val total = 12 + 8 + jsonAligned + 8 + binBytes.size

        out.outputStream().use { s ->
            val hdr = ByteBuffer.allocate(20).order(ByteOrder.LITTLE_ENDIAN)
            hdr.putInt(0x46546C67).putInt(2).putInt(total).putInt(jsonAligned).putInt(0x4E4F534A)
            s.write(hdr.array())
            s.write(jsonBytes)
            repeat(jsonPad) { s.write(0x20) }
            val bh = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
            bh.putInt(binBytes.size).putInt(0x004E4942)
            s.write(bh.array())
            s.write(binBytes)
        }
    }

    @Test
    fun splitsFourFigureShowcaseIntoOneCenteredFigureAndTrimsRepeatedPeriod() {
        val src = folder.newFile("crowd4.glb")
        val dst = folder.newFile("single4.glb")
        // skins[0] is still T-pose; skins[1..3] stand at x = +2.0, -2.0, 0.0 on z = 0.0
        buildShowcaseGlb(
            out = src,
            skinCount = 4,
            jointCount = 6,
            rowPlacements = listOf(
                Triple(4.0, 0.0, 0),    // static copy
                Triple(2.0, 0.0, 90),   // right-most (3.0s)
                Triple(-2.0, 0.0, 30),  // left-most, repeats every 1.0s (30 frames)
                Triple(0.0, 0.0, 60)    // middle (2.0s; 60 frames in 90-frame track -> overlap 31 >= 15 -> trimmed to 2.0s!)
            )
        )

        val summary = GlbShowcaseConverter.convertIfShowcase(
            src,
            dst,
            explicitClipNames = listOf("March", "Bow", "Wave")
        )
        assertNotNull("Expected 4-skin showcase to convert", summary)
        assertEquals(4, summary!!.sourceSkins)
        assertEquals(4, summary.clipCount)
        GlbValidator.validate(dst)

        val doc = parseJson(dst)
        assertEquals(1, doc.getJSONArray("skins").length())
        assertEquals(1, doc.getJSONArray("meshes").length())

        val anims = doc.getJSONArray("animations")
        val names = List(anims.length()) { anims.getJSONObject(it).getString("name") }
        assertEquals(listOf("March", "Bow", "Wave", "Rest pose"), names)

        assertEquals(1.0, animDuration(doc, anims.getJSONObject(0)), 0.04)
        assertEquals(2.0, animDuration(doc, anims.getJSONObject(1)), 0.04)
        assertEquals(3.0, animDuration(doc, anims.getJSONObject(2)), 0.04)
        assertEquals(1.0, animDuration(doc, anims.getJSONObject(3)), 0.04)

        val routing = GlbPreviewRouting.summarize(dst)
        assertNotNull(routing)
        assertTrue(GlbPreviewRouting.opensInAnimationPreview(routing!!))
    }

    @Test
    fun namesFifteenSkinSixtySixJointMixamoShowcaseWithCanonicalFourteenPlusTposeLabels() {
        val src = folder.newFile("showcase15.glb")
        val dst = folder.newFile("single15.glb")
        val placements = ArrayList<Triple<Double, Double, Int>>()
        placements.add(Triple(4.0, -1.5, 0)) // static copy
        for (i in 0 until 8) placements.add(Triple(-3.5 + i, 1.5, 33))
        for (i in 0 until 6) placements.add(Triple(-2.5 + i, -1.5, 90))

        buildShowcaseGlb(out = src, skinCount = 15, jointCount = 66, rowPlacements = placements)
        val summary = GlbShowcaseConverter.convertIfShowcase(src, dst)
        assertNotNull(summary)
        assertEquals(15, summary!!.clipCount)
        GlbValidator.validate(dst)

        val doc = parseJson(dst)
        val anims = doc.getJSONArray("animations")
        assertEquals("Jumping jacks", anims.getJSONObject(0).getString("name"))
        assertEquals("Arms up flex", anims.getJSONObject(1).getString("name"))
        assertEquals("Idle arms crossed", anims.getJSONObject(13).getString("name"))
        assertEquals("T-pose", anims.getJSONObject(14).getString("name"))

        // Re-running on an already-converted single-figure 15-clip GLB returns null (no-op)
        val again = folder.newFile("again.glb")
        assertNull(GlbShowcaseConverter.convertIfShowcase(dst, again))
    }
}

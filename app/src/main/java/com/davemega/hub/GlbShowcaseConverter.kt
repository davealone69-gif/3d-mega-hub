package com.davemega.hub

import java.io.BufferedOutputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.acos
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt
import org.json.JSONArray
import org.json.JSONObject

/**
 * Converts a multi-figure "showcase" `.glb` (N copies of the same rigged figure standing in rows,
 * all animated inside a single packed glTF animation track) into a clean single-figure `.glb` at
 * the origin facing `+Z`, with one named animation clip per animated copy plus a rest-pose clip.
 *
 * Ported directly from `tools/glb_figures/figures_to_clips.py` so showcase downloads (such as
 * Sketchfab 14-animation packs) open cleanly on Android without desktop preprocessing.
 */
internal object GlbShowcaseConverter {
    private const val MAGIC_GLTF = 0x46546C67
    private const val CHUNK_JSON = 0x4E4F534A
    private const val CHUNK_BIN = 0x004E4942

    private val COPY_SUFFIX_REGEX = Regex("""(\.\d{3})?(_\d+)?$""")
    private val LEFT_REGEX = Regex("""left""", RegexOption.IGNORE_CASE)
    private val RIGHT_REGEX = Regex("""right""", RegexOption.IGNORE_CASE)

    private val KNOWN_14_MIXAMO_CLIPS = listOf(
        "Jumping jacks",
        "Arms up flex",
        "Squats arms up",
        "Sit-ups",
        "Dance 1",
        "Standing gesturing",
        "Walk in place",
        "Dance 2 arm raised",
        "Dance 3 wide stance",
        "Dance 4 spins",
        "Strut in place",
        "Idle looking around",
        "Arms out stepping",
        "Idle arms crossed"
    )

    data class ConversionSummary(
        val sourceSkins: Int,
        val clipCount: Int,
        val jointCount: Int
    )

    fun plainName(name: String?): String =
        if (name.isNullOrEmpty()) "" else COPY_SUFFIX_REGEX.replace(name, "")

    /**
     * If [source] is a multi-figure single-track showcase `.glb`, writes the converted single-figure
     * `.glb` to [target] and returns a [ConversionSummary]; otherwise returns `null` without writing.
     */
    fun convertIfShowcase(
        source: File,
        target: File,
        explicitClipNames: List<String>? = null,
        trimLoops: Boolean = true,
        faceForward: Boolean = true
    ): ConversionSummary? {
        val bytes = try {
            if (!source.isFile || source.length() < 28L || source.length() > 160L * 1024L * 1024L) return null
            source.readBytes()
        } catch (_: Throwable) {
            return null
        }
        return try {
            convertBytesIfShowcase(bytes, source.name, target, explicitClipNames, trimLoops, faceForward)
        } catch (_: Throwable) {
            target.delete()
            null
        }
    }

    private fun convertBytesIfShowcase(
        data: ByteArray,
        sourceName: String,
        target: File,
        explicitClipNames: List<String>?,
        trimLoops: Boolean,
        faceForward: Boolean
    ): ConversionSummary? {
        if (data.size < 28) return null
        val header = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN)
        if (header.getInt(0) != MAGIC_GLTF || header.getInt(4) != 2) return null
        val jsonLen = header.getInt(12)
        val jsonType = header.getInt(16)
        if (jsonType != CHUNK_JSON || jsonLen <= 0 || 20 + jsonLen + 8 > data.size) return null

        val doc = JSONObject(String(data, 20, jsonLen, Charsets.UTF_8))
        val skinsArr = doc.optJSONArray("skins") ?: return null
        val animsArr = doc.optJSONArray("animations") ?: return null
        if (skinsArr.length() < 2 || animsArr.length() != 1) return null

        val buffersArr = doc.optJSONArray("buffers") ?: return null
        if (buffersArr.length() != 1 || buffersArr.getJSONObject(0).has("uri")) return null

        val binHeaderPos = 20 + jsonLen
        val binLen = header.getInt(binHeaderPos)
        val binType = header.getInt(binHeaderPos + 4)
        val binOffset = binHeaderPos + 8
        if (binType != CHUNK_BIN || binLen < 0 || binOffset + binLen > data.size) return null

        val glb = GlbReader(doc, data, binOffset, binLen)
        val nodesArr = doc.optJSONArray("nodes") ?: return null
        val nodeCount = nodesArr.length()
        val skinCount = skinsArr.length()

        val jointCount = skinsArr.getJSONObject(0).optJSONArray("joints")?.length() ?: return null
        if (jointCount < 4) return null

        val skinJoints = Array(skinCount) { s ->
            val ja = skinsArr.getJSONObject(s).optJSONArray("joints") ?: return null
            if (ja.length() != jointCount) return null
            IntArray(jointCount) { k -> ja.getInt(k) }
        }

        val refNames = Array(jointCount) { k ->
            val jn = skinJoints[0][k]
            if (jn !in 0 until nodeCount) return null
            plainName(nodesArr.getJSONObject(jn).optString("name", ""))
        }

        val jointOwnerSkin = IntArray(nodeCount) { -1 }
        val jointSlotInSkin = IntArray(nodeCount) { -1 }
        for (s in 0 until skinCount) {
            var same = 0
            for (k in 0 until jointCount) {
                val jn = skinJoints[s][k]
                if (jn !in 0 until nodeCount || jointOwnerSkin[jn] >= 0) return null
                jointOwnerSkin[jn] = s
                jointSlotInSkin[jn] = k
                if (plainName(nodesArr.getJSONObject(jn).optString("name", "")) == refNames[k]) {
                    same++
                }
            }
            if (same < 0.9 * jointCount) return null
        }

        val meshNodesBySkin = Array(skinCount) { ArrayList<Int>() }
        for (i in 0 until nodeCount) {
            val n = nodesArr.getJSONObject(i)
            if (n.has("mesh") && n.has("skin")) {
                val sk = n.getInt("skin")
                if (sk in 0 until skinCount) meshNodesBySkin[sk].add(i)
            }
        }

        val anim0 = animsArr.getJSONObject(0)
        val samplersArr = anim0.optJSONArray("samplers") ?: return null
        val channelsArr = anim0.optJSONArray("channels") ?: return null

        class RawChannel(val times: DoubleArray, val values: Array<DoubleArray>)
        val channelsBySkin = Array(skinCount) { HashMap<Pair<Int, String>, RawChannel>() }

        for (ci in 0 until channelsArr.length()) {
            val ch = channelsArr.getJSONObject(ci)
            val targetObj = ch.optJSONObject("target") ?: continue
            if (!targetObj.has("node")) continue
            val nodeIdx = targetObj.getInt("node")
            val path = targetObj.optString("path", "")
            if (nodeIdx !in 0 until nodeCount || jointOwnerSkin[nodeIdx] < 0) continue
            if (path != "translation" && path != "rotation" && path != "scale") continue
            val sampler = samplersArr.getJSONObject(ch.getInt("sampler"))
            if (sampler.optString("interpolation", "LINEAR") == "CUBICSPLINE") return null
            val tMat = glb.floats(sampler.getInt("input"))
            val vMat = glb.floats(sampler.getInt("output"))
            if (tMat.isEmpty() || tMat.size != vMat.size) continue
            val times = DoubleArray(tMat.size) { tMat[it][0] }
            channelsBySkin[jointOwnerSkin[nodeIdx]][jointSlotInSkin[nodeIdx] to path] = RawChannel(times, vMat)
        }

        val parentOf = IntArray(nodeCount) { -1 }
        for (i in 0 until nodeCount) {
            val kids = nodesArr.getJSONObject(i).optJSONArray("children") ?: continue
            for (c in 0 until kids.length()) {
                val child = kids.getInt(c)
                if (child in 0 until nodeCount) parentOf[child] = i
            }
        }
        val world = computeWorldMatrices(doc, nodesArr)

        val positions = Array(skinCount) { s ->
            val memberSet = skinJoints[s].toHashSet()
            val top = skinJoints[s].firstOrNull { parentOf[it] !in memberSet } ?: skinJoints[s][0]
            val p = parentOf[top]
            val frame = if (p >= 0) world[p] else mat4Identity()
            doubleArrayOf(frame[3], frame[7], frame[11])
        }

        val animatedRaw = (0 until skinCount).filter { channelsBySkin[it].isNotEmpty() && meshNodesBySkin[it].isNotEmpty() }
        if (animatedRaw.size < 2) return null

        val boundsSpan = bindMaxSpan(doc, nodesArr, glb, meshNodesBySkin[animatedRaw[0]])
        val tolerance = 0.25 * boundsSpan
        val byDepth = animatedRaw.sortedByDescending { positions[it][2] }
        val rows = ArrayList<MutableList<Int>>()
        rows.add(mutableListOf(byDepth[0]))
        for (fig in byDepth.drop(1)) {
            if (positions[rows.last()[0]][2] - positions[fig][2] > tolerance) {
                rows.add(mutableListOf())
            }
            rows.last().add(fig)
        }
        val animated = rows.flatMap { row -> row.sortedBy { positions[it][0] } }
        val still = (0 until skinCount).filter { channelsBySkin[it].isEmpty() && meshNodesBySkin[it].isNotEmpty() }
        val base = still.firstOrNull() ?: animated[0]
        if (meshNodesBySkin[base].isEmpty()) return null

        fun restValue(fig: Int, k: Int, path: String): DoubleArray {
            val node = nodesArr.getJSONObject(skinJoints[fig][k])
            if (node.has("matrix")) throw IllegalArgumentException("Joint carries matrix")
            val arr = node.optJSONArray(path)
            return when (path) {
                "translation" -> if (arr != null) DoubleArray(3) { arr.getDouble(it) } else doubleArrayOf(0.0, 0.0, 0.0)
                "rotation" -> if (arr != null) DoubleArray(4) { arr.getDouble(it) } else doubleArrayOf(0.0, 0.0, 0.0, 1.0)
                "scale" -> if (arr != null) DoubleArray(3) { arr.getDouble(it) } else doubleArrayOf(1.0, 1.0, 1.0)
                else -> doubleArrayOf()
            }
        }

        class SampledClip(
            val rate: Double,
            val frames: Int,
            val tracks: Map<Pair<Int, String>, Array<DoubleArray>>
        ) {
            val duration: Double get() = frames / rate
        }

        val clips = animated.map { fig ->
            val chMap = channelsBySkin[fig]
            var minStart = Double.POSITIVE_INFINITY
            var maxEnd = Double.NEGATIVE_INFINITY
            val diffs = ArrayList<Double>()
            for (rc in chMap.values) {
                minStart = min(minStart, rc.times.first())
                maxEnd = max(maxEnd, rc.times.last())
                for (i in 0 until rc.times.size - 1) {
                    val d = rc.times[i + 1] - rc.times[i]
                    if (d > 1e-7) diffs.add(d)
                }
            }
            val rate = if (diffs.isNotEmpty()) {
                diffs.sort()
                val mid = diffs.size / 2
                val med = if (diffs.size % 2 == 1) diffs[mid] else 0.5 * (diffs[mid - 1] + diffs[mid])
                max(1.0, (1.0 / med).roundToInt().toDouble())
            } else {
                30.0
            }
            var frames = max(1, ((maxEnd - minStart) * rate).roundToInt())
            val grid = DoubleArray(frames + 1) { minStart + it / rate }
            val tracks = HashMap<Pair<Int, String>, Array<DoubleArray>>()
            for (k in 0 until jointCount) {
                for (path in listOf("translation", "rotation", "scale")) {
                    val rc = chMap[k to path]
                    val sampled = if (rc != null) {
                        val tr = resampleTrack(rc.times, rc.values, grid, path == "rotation")
                        if (path == "rotation") makeContinuousQuats(tr) else tr
                    } else {
                        val rv = restValue(fig, k, path)
                        Array(grid.size) { rv.clone() }
                    }
                    tracks[k to path] = sampled
                }
            }
            if (trimLoops) {
                val period = findPeriod(tracks, jointCount, frames, rate)
                if (period != null && period < frames) {
                    frames = period
                    for (entry in tracks.entries) {
                        entry.setValue(entry.value.copyOfRange(0, period + 1))
                    }
                }
            }
            SampledClip(rate, frames, tracks)
        }

        val names: List<String> = when {
            explicitClipNames != null && explicitClipNames.size == clips.size + 1 -> explicitClipNames
            explicitClipNames != null && explicitClipNames.size == clips.size -> explicitClipNames + "Rest pose"
            skinCount == 15 && clips.size == 14 && jointCount == 66 -> KNOWN_14_MIXAMO_CLIPS + "T-pose"
            else -> List(clips.size) { "Clip %02d".format(it + 1) } + "Rest pose"
        }

        val writer = BinWriter()
        val rot3 = if (faceForward) facingRotation(nodesArr, skinJoints[base], world) else mat3Identity()
        val meanJoint = DoubleArray(3)
        for (jn in skinJoints[base]) {
            meanJoint[0] += world[jn][3]
            meanJoint[1] += world[jn][7]
            meanJoint[2] += world[jn][11]
        }
        meanJoint[0] /= jointCount.toDouble()
        meanJoint[1] /= jointCount.toDouble()
        meanJoint[2] /= jointCount.toDouble()
        val centre = mulMat3Vec(rot3, meanJoint)
        val move = doubleArrayOf(
            rot3[0], rot3[1], rot3[2], -centre[0],
            rot3[3], rot3[4], rot3[5], 0.0,
            rot3[6], rot3[7], rot3[8], -centre[2],
            0.0, 0.0, 0.0, 1.0
        )

        val baseJointSet = skinJoints[base].toHashSet()
        val tops = skinJoints[base].filter { parentOf[it] !in baseJointSet }
        if (tops.size != 1) return null
        val top = tops[0]
        val above = parentOf[top]
        val armMat = mulMat4(move, if (above >= 0) world[above] else mat4Identity())

        val newNodes = JSONArray()
        newNodes.put(
            JSONObject()
                .put("name", "Armature")
                .put("matrix", toColumnMajorJson(armMat))
                .put("children", JSONArray().put(1))
        )

        val newIndex = HashMap<Int, Int>()
        val order = ArrayList<Int>()
        val stack = ArrayDeque<Int>()
        stack.addLast(top)
        while (stack.isNotEmpty()) {
            val idx = stack.removeLast()
            newIndex[idx] = newNodes.length() + order.size
            order.add(idx)
            val kids = nodesArr.getJSONObject(idx).optJSONArray("children")
            if (kids != null) {
                for (i in kids.length() - 1 downTo 0) {
                    stack.addLast(kids.getInt(i))
                }
            }
        }
        for (idx in order) {
            val srcNode = nodesArr.getJSONObject(idx)
            if (srcNode.has("mesh") || srcNode.has("camera")) return null
            val entry = JSONObject().put("name", plainName(srcNode.optString("name", "")))
            for (key in listOf("translation", "rotation", "scale", "matrix")) {
                if (srcNode.has(key)) entry.put(key, JSONArray(srcNode.getJSONArray(key).toString()))
            }
            val kids = srcNode.optJSONArray("children")
            if (kids != null && kids.length() > 0) {
                val mappedKids = JSONArray()
                for (i in 0 until kids.length()) {
                    mappedKids.put(newIndex[kids.getInt(i)] ?: return null)
                }
                entry.put("children", mappedKids)
            }
            newNodes.put(entry)
        }
        if (skinJoints[base].any { it !in newIndex }) return null

        val materialMap = HashMap<Int, Int>()
        val textureMap = HashMap<Int, Int>()
        val imageMap = HashMap<Int, Int>()
        val samplerMap = HashMap<Int, Int>()
        val newMaterials = JSONArray()
        val newTextures = JSONArray()
        val newImages = JSONArray()
        val newSamplers = JSONArray()

        fun mapImage(index: Int): Int {
            imageMap[index]?.let { return it }
            val srcImg = JSONObject(doc.getJSONArray("images").getJSONObject(index).toString())
            if (srcImg.has("bufferView")) {
                srcImg.put("bufferView", writer.addView(glb.viewBytes(srcImg.getInt("bufferView"))))
            }
            val outIdx = newImages.length()
            imageMap[index] = outIdx
            newImages.put(srcImg)
            return outIdx
        }

        fun mapTexture(index: Int): Int {
            textureMap[index]?.let { return it }
            val srcTex = JSONObject(doc.getJSONArray("textures").getJSONObject(index).toString())
            if (srcTex.has("source")) {
                srcTex.put("source", mapImage(srcTex.getInt("source")))
            }
            val ext = srcTex.optJSONObject("extensions")
            if (ext != null) {
                val keys = ext.keys()
                while (keys.hasNext()) {
                    val sub = ext.optJSONObject(keys.next())
                    if (sub != null && sub.has("source")) {
                        sub.put("source", mapImage(sub.getInt("source")))
                    }
                }
            }
            if (srcTex.has("sampler")) {
                val sIdx = srcTex.getInt("sampler")
                val mappedSampler = samplerMap.getOrPut(sIdx) {
                    val n = newSamplers.length()
                    newSamplers.put(JSONObject(doc.getJSONArray("samplers").getJSONObject(sIdx).toString()))
                    n
                }
                srcTex.put("sampler", mappedSampler)
            }
            val outIdx = newTextures.length()
            textureMap[index] = outIdx
            newTextures.put(srcTex)
            return outIdx
        }

        fun remapTexturesInJson(node: Any?) {
            when (node) {
                is JSONObject -> {
                    val keySet = HashSet<String>()
                    val it = node.keys()
                    while (it.hasNext()) keySet.add(it.next())
                    val allowed = setOf("index", "texCoord", "scale", "strength", "extensions", "extras")
                    if ("index" in keySet && node.opt("index") is Number && allowed.containsAll(keySet)) {
                        node.put("index", mapTexture(node.getInt("index")))
                    }
                    for (k in keySet) remapTexturesInJson(node.opt(k))
                }
                is JSONArray -> {
                    for (i in 0 until node.length()) remapTexturesInJson(node.opt(i))
                }
            }
        }

        fun mapMaterial(index: Int): Int {
            materialMap[index]?.let { return it }
            val srcMat = JSONObject(doc.getJSONArray("materials").getJSONObject(index).toString())
            remapTexturesInJson(srcMat)
            srcMat.put("name", plainName(srcMat.optString("name", "")).ifEmpty { "material" })
            val outIdx = newMaterials.length()
            materialMap[index] = outIdx
            newMaterials.put(srcMat)
            return outIdx
        }

        val newMeshes = JSONArray()
        val meshNodeIndices = ArrayList<Int>()
        val meshesArr = doc.getJSONArray("meshes")
        val accessorsArr = doc.getJSONArray("accessors")

        for (nodeIdx in meshNodesBySkin[base]) {
            val srcMesh = meshesArr.getJSONObject(nodesArr.getJSONObject(nodeIdx).getInt("mesh"))
            val srcPrims = srcMesh.getJSONArray("primitives")
            val outPrims = JSONArray()
            for (pi in 0 until srcPrims.length()) {
                val prim = srcPrims.getJSONObject(pi)
                if (prim.optJSONArray("targets")?.let { it.length() > 0 } == true) return null
                val attrsObj = prim.getJSONObject("attributes")
                val outAttrs = JSONObject()
                val attrKeys = ArrayList<String>()
                val ait = attrsObj.keys()
                while (ait.hasNext()) attrKeys.add(ait.next())
                attrKeys.sort()

                for (sem in attrKeys) {
                    val accIdx = attrsObj.getInt(sem)
                    val acc = accessorsArr.getJSONObject(accIdx)
                    when {
                        sem == "POSITION" -> {
                            val pts = glb.floats(accIdx)
                            val moved = Array(pts.size) { r ->
                                val p = pts[r]
                                doubleArrayOf(
                                    move[0] * p[0] + move[1] * p[1] + move[2] * p[2] + move[3],
                                    move[4] * p[0] + move[5] * p[1] + move[6] * p[2] + move[7],
                                    move[8] * p[0] + move[9] * p[1] + move[10] * p[2] + move[11]
                                )
                            }
                            outAttrs.put(sem, writer.addFloatAccessor(moved, "VEC3", target = 34962, bounds = true))
                        }
                        sem == "NORMAL" || sem == "TANGENT" -> {
                            val vecs = glb.floats(accIdx)
                            val rotated = Array(vecs.size) { r ->
                                val v = vecs[r].clone()
                                val rx = rot3[0] * v[0] + rot3[1] * v[1] + rot3[2] * v[2]
                                val ry = rot3[3] * v[0] + rot3[4] * v[1] + rot3[5] * v[2]
                                val rz = rot3[6] * v[0] + rot3[7] * v[1] + rot3[8] * v[2]
                                v[0] = rx; v[1] = ry; v[2] = rz
                                v
                            }
                            outAttrs.put(sem, writer.addFloatAccessor(rotated, acc.getString("type"), target = 34962, bounds = false))
                        }
                        sem.startsWith("JOINTS_") && attrsObj.has("WEIGHTS_" + sem.substring(7)) -> {
                            val jRaw = glb.rawInts(accIdx)
                            val wFloats = glb.floats(attrsObj.getInt("WEIGHTS_" + sem.substring(7)))
                            for (r in jRaw.indices) {
                                for (c in 0 until min(jRaw[r].size, wFloats[r].size)) {
                                    if (wFloats[r][c] == 0.0) jRaw[r][c] = 0L
                                }
                            }
                            outAttrs.put(
                                sem,
                                writer.addIntAccessor(jRaw, acc.getString("type"), acc.getInt("componentType"), target = 34962)
                            )
                        }
                        acc.getInt("componentType") == 5126 -> {
                            outAttrs.put(
                                sem,
                                writer.addFloatAccessor(glb.floats(accIdx), acc.getString("type"), target = 34962, bounds = false)
                            )
                        }
                        else -> {
                            outAttrs.put(
                                sem,
                                writer.addIntAccessor(
                                    glb.rawInts(accIdx),
                                    acc.getString("type"),
                                    acc.getInt("componentType"),
                                    target = 34962,
                                    normalized = acc.optBoolean("normalized", false)
                                )
                            )
                        }
                    }
                }
                val outPrim = JSONObject()
                    .put("attributes", outAttrs)
                    .put("mode", prim.optInt("mode", 4))
                if (prim.has("indices")) {
                    val idxAccIdx = prim.getInt("indices")
                    val idxAcc = accessorsArr.getJSONObject(idxAccIdx)
                    outPrim.put(
                        "indices",
                        writer.addIntAccessor(glb.rawInts(idxAccIdx), "SCALAR", idxAcc.getInt("componentType"), target = 34963)
                    )
                }
                if (prim.has("material")) {
                    outPrim.put("material", mapMaterial(prim.getInt("material")))
                }
                outPrims.put(outPrim)
            }
            var label = plainName(nodesArr.getJSONObject(nodeIdx).optString("name", "")).ifEmpty { "mesh" }
            if (outPrims.length() > 0 && outPrims.getJSONObject(0).has("material")) {
                label = newMaterials.getJSONObject(outPrims.getJSONObject(0).getInt("material")).optString("name", label)
            }
            newMeshes.put(JSONObject().put("name", label).put("primitives", outPrims))
            meshNodeIndices.add(newNodes.length())
            newNodes.put(
                JSONObject()
                    .put("name", label)
                    .put("mesh", newMeshes.length() - 1)
                    .put("skin", 0)
            )
        }

        // Skin + inverseBindMatrices * inv(move)
        val baseSkinObj = skinsArr.getJSONObject(base)
        val invMove = invertRigidMat4(move)
        val ibmRows = if (baseSkinObj.has("inverseBindMatrices")) {
            val raw = glb.floats(baseSkinObj.getInt("inverseBindMatrices"))
            Array(jointCount) { k ->
                val colMaj = raw[k]
                val rowMaj = colMajorToRowMajor(colMaj)
                rowMajorToColMajor(mulMat4(rowMaj, invMove))
            }
        } else {
            val colInv = rowMajorToColMajor(invMove)
            Array(jointCount) { colInv.clone() }
        }
        val mappedJointNodes = IntArray(jointCount) { k -> newIndex[skinJoints[base][k]]!! }
        val newSkin = JSONObject()
            .put("joints", JSONArray().apply { mappedJointNodes.forEach { put(it) } })
            .put("inverseBindMatrices", writer.addFloatAccessor(ibmRows, "MAT4", target = null, bounds = false))
            .put("skeleton", newIndex[top]!!)

        // Constant non-rotation tracks become node rest pose
        val restOnly = HashMap<Pair<Int, String>, DoubleArray>()
        for (k in 0 until jointCount) {
            for (path in listOf("translation", "scale")) {
                val first = clips[0].tracks[k to path]!![0]
                val neverChanges = clips.all { c ->
                    val tr = c.tracks[k to path]!!
                    tr.all { row -> row.indices.all { a -> abs(row[a] - first[a]) < 1e-5 } }
                }
                if (neverChanges) {
                    restOnly[k to path] = first
                    val arr = JSONArray()
                    first.forEach { arr.put(it) }
                    newNodes.getJSONObject(mappedJointNodes[k]).put(path, arr)
                }
            }
        }

        val newAnimations = JSONArray()
        for ((ci, clip) in clips.withIndex()) {
            val samplers = JSONArray()
            val channels = JSONArray()
            val timeRows = Array(clip.frames + 1) { doubleArrayOf(it / clip.rate) }
            val timesAcc = writer.addFloatAccessor(timeRows, "SCALAR", target = null, bounds = true)
            var endsAcc: Int? = null

            for (k in 0 until jointCount) {
                for (path in listOf("translation", "rotation", "scale")) {
                    if ((k to path) in restOnly) continue
                    val track = clip.tracks[k to path]!!
                    val kind = if (path == "rotation") "VEC4" else "VEC3"
                    val isConstant = track.all { row -> row.indices.all { a -> abs(row[a] - track[0][a]) < 1e-6 } }
                    val inAcc: Int
                    val outAcc: Int
                    if (isConstant) {
                        if (endsAcc == null) {
                            endsAcc = writer.addFloatAccessor(
                                arrayOf(doubleArrayOf(0.0), doubleArrayOf(clip.duration)),
                                "SCALAR",
                                target = null,
                                bounds = true
                            )
                        }
                        inAcc = endsAcc!!
                        outAcc = writer.addFloatAccessor(arrayOf(track[0], track[0]), kind, target = null, bounds = false)
                    } else {
                        inAcc = timesAcc
                        outAcc = writer.addFloatAccessor(track, kind, target = null, bounds = false)
                    }
                    val sampIdx = samplers.length()
                    samplers.put(JSONObject().put("input", inAcc).put("output", outAcc).put("interpolation", "LINEAR"))
                    channels.put(
                        JSONObject()
                            .put("sampler", sampIdx)
                            .put("target", JSONObject().put("node", mappedJointNodes[k]).put("path", path))
                    )
                }
            }
            newAnimations.put(
                JSONObject()
                    .put("name", names[ci])
                    .put("samplers", samplers)
                    .put("channels", channels)
            )
        }

        // Append rest-pose clip at the end
        if (clips.isNotEmpty()) {
            val samplers = JSONArray()
            val channels = JSONArray()
            val endsAcc = writer.addFloatAccessor(
                arrayOf(doubleArrayOf(0.0), doubleArrayOf(1.0)),
                "SCALAR",
                target = null,
                bounds = true
            )
            for (k in 0 until jointCount) {
                for (path in listOf("translation", "rotation", "scale")) {
                    if ((k to path) in restOnly) continue
                    var rv = restValue(base, k, path)
                    if (path == "rotation") rv = normalizeQuat(rv)
                    val kind = if (path == "rotation") "VEC4" else "VEC3"
                    val outAcc = writer.addFloatAccessor(arrayOf(rv, rv), kind, target = null, bounds = false)
                    val sampIdx = samplers.length()
                    samplers.put(JSONObject().put("input", endsAcc).put("output", outAcc).put("interpolation", "LINEAR"))
                    channels.put(
                        JSONObject()
                            .put("sampler", sampIdx)
                            .put("target", JSONObject().put("node", mappedJointNodes[k]).put("path", path))
                    )
                }
            }
            newAnimations.put(
                JSONObject()
                    .put("name", names[clips.size])
                    .put("samplers", samplers)
                    .put("channels", channels)
            )
        }

        val srcAsset = doc.optJSONObject("asset")
        val assetObj = JSONObject()
            .put("version", "2.0")
            .put(
                "generator",
                "GlbShowcaseConverter (3D Mega Hub); source written by ${srcAsset?.optString("generator", "unknown") ?: "unknown"}"
            )
        val extrasObj = srcAsset?.optJSONObject("extras")?.let { JSONObject(it.toString()) } ?: JSONObject()
        val title = extrasObj.optString("title", "").takeIf { it.isNotBlank() }?.let { "\"$it\"" } ?: sourceName
        extrasObj.put(
            "modified",
            "Derived from $title: one of $skinCount copies kept and moved to the origin; single animation track split into ${clips.size} clips; rest-pose clip added."
        )
        assetObj.put("extras", extrasObj)
        if (srcAsset != null && srcAsset.has("copyright")) {
            assetObj.put("copyright", srcAsset.get("copyright"))
        }

        val sceneNodes = JSONArray().put(0)
        meshNodeIndices.forEach { sceneNodes.put(it) }

        val outDoc = JSONObject()
            .put("asset", assetObj)
            .put("scene", 0)
            .put("scenes", JSONArray().put(JSONObject().put("name", "Scene").put("nodes", sceneNodes)))
            .put("nodes", newNodes)
            .put("meshes", newMeshes)
            .put("skins", JSONArray().put(newSkin))
            .put("animations", newAnimations)
            .put("accessors", writer.accessors)
            .put("bufferViews", writer.views)

        if (newMaterials.length() > 0) outDoc.put("materials", newMaterials)
        if (newTextures.length() > 0) outDoc.put("textures", newTextures)
        if (newImages.length() > 0) outDoc.put("images", newImages)
        if (newSamplers.length() > 0) outDoc.put("samplers", newSamplers)

        val extUsedSrc = doc.optJSONArray("extensionsUsed")
        if (extUsedSrc != null) {
            val matTexDump = newMaterials.toString() + newTextures.toString()
            val keptUsed = ArrayList<String>()
            for (i in 0 until extUsedSrc.length()) {
                val extName = extUsedSrc.getString(i)
                if (matTexDump.contains(extName)) keptUsed.add(extName)
            }
            keptUsed.sort()
            if (keptUsed.isNotEmpty()) {
                outDoc.put("extensionsUsed", JSONArray().apply { keptUsed.forEach { put(it) } })
                val extReqSrc = doc.optJSONArray("extensionsRequired")
                if (extReqSrc != null) {
                    val keptReq = JSONArray()
                    for (i in 0 until extReqSrc.length()) {
                        val r = extReqSrc.getString(i)
                        if (r in keptUsed) keptReq.put(r)
                    }
                    if (keptReq.length() > 0) outDoc.put("extensionsRequired", keptReq)
                }
            }
        }

        val binBytes = writer.finishBlob()
        outDoc.put("buffers", JSONArray().put(JSONObject().put("byteLength", binBytes.size)))

        val jsonRaw = outDoc.toString().toByteArray(Charsets.UTF_8)
        val jsonPad = (4 - (jsonRaw.size and 3)) and 3
        val jsonAlignedLen = jsonRaw.size + jsonPad
        val totalLen = 12 + 8 + jsonAlignedLen + 8 + binBytes.size

        BufferedOutputStream(FileOutputStream(target), 64 * 1024).use { out ->
            val hdr = ByteBuffer.allocate(20).order(ByteOrder.LITTLE_ENDIAN)
            hdr.putInt(MAGIC_GLTF)
            hdr.putInt(2)
            hdr.putInt(totalLen)
            hdr.putInt(jsonAlignedLen)
            hdr.putInt(CHUNK_JSON)
            out.write(hdr.array())
            out.write(jsonRaw)
            repeat(jsonPad) { out.write(0x20) }

            val binHdr = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
            binHdr.putInt(binBytes.size)
            binHdr.putInt(CHUNK_BIN)
            out.write(binHdr.array())
            out.write(binBytes)
        }

        return ConversionSummary(
            sourceSkins = skinCount,
            clipCount = newAnimations.length(),
            jointCount = jointCount
        )
    }

    private fun findPeriod(
        tracks: Map<Pair<Int, String>, Array<DoubleArray>>,
        jointCount: Int,
        total: Int,
        rate: Double
    ): Int? {
        val least = max(8, (0.5 * rate).roundToInt())
        val rotTracks = Array(jointCount) { k -> tracks[k to "rotation"]!! }
        val moveTracks = Array(jointCount) { k -> tracks[k to "translation"]!! }

        for (period in 8 until total) {
            val overlap = total + 1 - period
            if (overlap < least) break

            var rotOk = true
            for (k in 0 until jointCount) {
                val tr = rotTracks[k]
                for (f in 0 until overlap) {
                    val a = tr[f]
                    val b = tr[period + f]
                    val dot = abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3])
                    if (1.0 - dot > 1e-4) {
                        rotOk = false
                        break
                    }
                }
                if (!rotOk) break
            }
            if (!rotOk) continue

            var moveOk = true
            for (k in 0 until jointCount) {
                val tr = moveTracks[k]
                for (f in 0 until overlap) {
                    val a = tr[f]
                    val b = tr[period + f]
                    if (abs(a[0] - b[0]) > 1e-3 || abs(a[1] - b[1]) > 1e-3 || abs(a[2] - b[2]) > 1e-3) {
                        moveOk = false
                        break
                    }
                }
                if (!moveOk) break
            }
            if (!moveOk) continue

            var moving = 0.0
            for (k in 0 until jointCount) {
                val tr = rotTracks[k]
                val a0 = tr[0]
                for (f in 1 until overlap) {
                    val af = tr[f]
                    val dot = abs(a0[0] * af[0] + a0[1] * af[1] + a0[2] * af[2] + a0[3] * af[3])
                    moving = max(moving, 1.0 - dot)
                }
            }
            if (moving < 1e-3) continue
            return period
        }
        return null
    }

    private fun resampleTrack(
        times: DoubleArray,
        values: Array<DoubleArray>,
        grid: DoubleArray,
        rotation: Boolean
    ): Array<DoubleArray> {
        if (times.size == 1) {
            return Array(grid.size) {
                val c = values[0].clone()
                if (rotation) normalizeQuat(c) else c
            }
        }
        return Array(grid.size) { gi ->
            val t = grid[gi]
            var hi = times.binarySearch(t)
            val idx = if (hi >= 0) {
                while (hi + 1 < times.size && times[hi + 1] <= t) hi++
                min(hi, times.size - 2)
            } else {
                val ins = -hi - 1
                (ins - 1).coerceIn(0, times.size - 2)
            }
            val span = times[idx + 1] - times[idx]
            val f = if (span > 0.0) ((t - times[idx]) / span).coerceIn(0.0, 1.0) else 0.0
            val a = values[idx]
            val b = values[idx + 1]
            if (rotation) slerpQuat(a, b, f) else DoubleArray(a.size) { c -> a[c] + (b[c] - a[c]) * f }
        }
    }

    private fun slerpQuat(aRaw: DoubleArray, bRaw: DoubleArray, f: Double): DoubleArray {
        val a = normalizeQuat(aRaw)
        var bx = bRaw[0]; var by = bRaw[1]; var bz = bRaw[2]; var bw = bRaw[3]
        val bn = sqrt(bx * bx + by * by + bz * bz + bw * bw)
        if (bn > 1e-12) { bx /= bn; by /= bn; bz /= bn; bw /= bn } else { bx = 0.0; by = 0.0; bz = 0.0; bw = 1.0 }
        var dot = a[0] * bx + a[1] * by + a[2] * bz + a[3] * bw
        if (dot < 0.0) {
            dot = -dot
            bx = -bx; by = -by; bz = -bz; bw = -bw
        }
        val clamped = dot.coerceIn(0.0, 1.0)
        val theta = acos(clamped)
        val sinTheta = sin(theta)
        val wa: Double
        val wb: Double
        if (sinTheta < 1e-6) {
            wa = 1.0 - f
            wb = f
        } else {
            wa = sin((1.0 - f) * theta) / sinTheta
            wb = sin(f * theta) / sinTheta
        }
        return normalizeQuat(
            doubleArrayOf(
                wa * a[0] + wb * bx,
                wa * a[1] + wb * by,
                wa * a[2] + wb * bz,
                wa * a[3] + wb * bw
            )
        )
    }

    private fun normalizeQuat(q: DoubleArray): DoubleArray {
        val n = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3])
        return if (n > 1e-12) doubleArrayOf(q[0] / n, q[1] / n, q[2] / n, q[3] / n) else doubleArrayOf(0.0, 0.0, 0.0, 1.0)
    }

    private fun makeContinuousQuats(quats: Array<DoubleArray>): Array<DoubleArray> {
        for (i in 1 until quats.size) {
            val prev = quats[i - 1]
            val cur = quats[i]
            if (prev[0] * cur[0] + prev[1] * cur[1] + prev[2] * cur[2] + prev[3] * cur[3] < 0.0) {
                cur[0] = -cur[0]; cur[1] = -cur[1]; cur[2] = -cur[2]; cur[3] = -cur[3]
            }
        }
        return quats
    }

    private fun facingRotation(nodesArr: JSONArray, joints: IntArray, world: Array<DoubleArray>): DoubleArray {
        val left = ArrayList<DoubleArray>()
        val right = ArrayList<DoubleArray>()
        for (jn in joints) {
            val name = plainName(nodesArr.getJSONObject(jn).optString("name", ""))
            val pt = doubleArrayOf(world[jn][3], world[jn][7], world[jn][11])
            if (LEFT_REGEX.containsMatchIn(name)) left.add(pt)
            else if (RIGHT_REGEX.containsMatchIn(name)) right.add(pt)
        }
        if (left.isEmpty() || right.isEmpty()) return mat3Identity()
        var ax = left.sumOf { it[0] } / left.size - right.sumOf { it[0] } / right.size
        var az = left.sumOf { it[2] } / left.size - right.sumOf { it[2] } / right.size
        val len = sqrt(ax * ax + az * az)
        if (len < 1e-4) return mat3Identity()
        ax /= len; az /= len
        // left x up(0,1,0) = (-az, 0, ax)
        val fx = -az
        val fz = ax
        val angle = atan2(fx, fz)
        val c = cos(-angle)
        val s = sin(-angle)
        return doubleArrayOf(
            c, 0.0, s,
            0.0, 1.0, 0.0,
            -s, 0.0, c
        )
    }

    private fun bindMaxSpan(
        doc: JSONObject,
        nodesArr: JSONArray,
        glb: GlbReader,
        meshNodes: List<Int>
    ): Double {
        val low = doubleArrayOf(Double.POSITIVE_INFINITY, Double.POSITIVE_INFINITY, Double.POSITIVE_INFINITY)
        val high = doubleArrayOf(Double.NEGATIVE_INFINITY, Double.NEGATIVE_INFINITY, Double.NEGATIVE_INFINITY)
        val meshes = doc.getJSONArray("meshes")
        for (nodeIdx in meshNodes) {
            val prims = meshes.getJSONObject(nodesArr.getJSONObject(nodeIdx).getInt("mesh")).getJSONArray("primitives")
            for (p in 0 until prims.length()) {
                val posIdx = prims.getJSONObject(p).getJSONObject("attributes").optInt("POSITION", -1)
                if (posIdx < 0) continue
                for (pt in glb.floats(posIdx)) {
                    for (a in 0..2) {
                        if (pt[a] < low[a]) low[a] = pt[a]
                        if (pt[a] > high[a]) high[a] = pt[a]
                    }
                }
            }
        }
        val sx = high[0] - low[0]
        val sy = high[1] - low[1]
        val sz = high[2] - low[2]
        val span = max(sx, max(sy, sz))
        return if (span.isFinite() && span > 0.0) span else 1.7
    }

    private fun computeWorldMatrices(doc: JSONObject, nodesArr: JSONArray): Array<DoubleArray> {
        val n = nodesArr.length()
        val world = Array(n) { mat4Identity() }
        val visited = BooleanArray(n)
        val sceneIdx = doc.optInt("scene", 0)
        val scenes = doc.optJSONArray("scenes")
        val roots = if (scenes != null && sceneIdx in 0 until scenes.length()) {
            scenes.getJSONObject(sceneIdx).optJSONArray("nodes")
        } else null

        val stack = ArrayDeque<Pair<Int, DoubleArray>>()
        if (roots != null) {
            for (i in 0 until roots.length()) {
                val r = roots.getInt(i)
                if (r in 0 until n) stack.addLast(r to mat4Identity())
            }
        }
        while (stack.isNotEmpty()) {
            val (idx, parentM) = stack.removeLast()
            visited[idx] = true
            val w = mulMat4(parentM, localMatrix(nodesArr.getJSONObject(idx)))
            world[idx] = w
            val kids = nodesArr.getJSONObject(idx).optJSONArray("children")
            if (kids != null) {
                for (i in 0 until kids.length()) {
                    val c = kids.getInt(i)
                    if (c in 0 until n) stack.addLast(c to w)
                }
            }
        }
        for (i in 0 until n) {
            if (!visited[i]) world[i] = localMatrix(nodesArr.getJSONObject(i))
        }
        return world
    }

    private fun localMatrix(node: JSONObject): DoubleArray {
        val matArr = node.optJSONArray("matrix")
        if (matArr != null && matArr.length() == 16) {
            val col = DoubleArray(16) { matArr.getDouble(it) }
            return colMajorToRowMajor(col)
        }
        val tArr = node.optJSONArray("translation")
        val rArr = node.optJSONArray("rotation")
        val sArr = node.optJSONArray("scale")
        val tx = tArr?.optDouble(0, 0.0) ?: 0.0
        val ty = tArr?.optDouble(1, 0.0) ?: 0.0
        val tz = tArr?.optDouble(2, 0.0) ?: 0.0
        val q = if (rArr != null && rArr.length() == 4) {
            normalizeQuat(DoubleArray(4) { rArr.getDouble(it) })
        } else doubleArrayOf(0.0, 0.0, 0.0, 1.0)
        val sx = sArr?.optDouble(0, 1.0) ?: 1.0
        val sy = sArr?.optDouble(1, 1.0) ?: 1.0
        val sz = sArr?.optDouble(2, 1.0) ?: 1.0
        val x = q[0]; val y = q[1]; val z = q[2]; val w = q[3]
        return doubleArrayOf(
            (1.0 - 2.0 * (y * y + z * z)) * sx, 2.0 * (x * y - z * w) * sy, 2.0 * (x * z + y * w) * sz, tx,
            2.0 * (x * y + z * w) * sx, (1.0 - 2.0 * (x * x + z * z)) * sy, 2.0 * (y * z - x * w) * sz, ty,
            2.0 * (x * z - y * w) * sx, 2.0 * (y * z + x * w) * sy, (1.0 - 2.0 * (x * x + y * y)) * sz, tz,
            0.0, 0.0, 0.0, 1.0
        )
    }

    private fun mat3Identity() = doubleArrayOf(1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    private fun mat4Identity() = doubleArrayOf(
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0
    )

    private fun mulMat3Vec(m: DoubleArray, v: DoubleArray) = doubleArrayOf(
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2]
    )

    private fun mulMat4(a: DoubleArray, b: DoubleArray): DoubleArray {
        val out = DoubleArray(16)
        for (r in 0..3) {
            for (c in 0..3) {
                out[r * 4 + c] =
                    a[r * 4 + 0] * b[0 * 4 + c] +
                    a[r * 4 + 1] * b[1 * 4 + c] +
                    a[r * 4 + 2] * b[2 * 4 + c] +
                    a[r * 4 + 3] * b[3 * 4 + c]
            }
        }
        return out
    }

    private fun invertRigidMat4(m: DoubleArray): DoubleArray {
        // Upper-left 3x3 is orthonormal rotation R; inverse is [R^T | -R^T * t]
        val r00 = m[0]; val r01 = m[1]; val r02 = m[2]; val tx = m[3]
        val r10 = m[4]; val r11 = m[5]; val r12 = m[6]; val ty = m[7]
        val r20 = m[8]; val r21 = m[9]; val r22 = m[10]; val tz = m[11]
        return doubleArrayOf(
            r00, r10, r20, -(r00 * tx + r10 * ty + r20 * tz),
            r01, r11, r21, -(r01 * tx + r11 * ty + r21 * tz),
            r02, r12, r22, -(r02 * tx + r12 * ty + r22 * tz),
            0.0, 0.0, 0.0, 1.0
        )
    }

    private fun colMajorToRowMajor(col: DoubleArray) = doubleArrayOf(
        col[0], col[4], col[8], col[12],
        col[1], col[5], col[9], col[13],
        col[2], col[6], col[10], col[14],
        col[3], col[7], col[11], col[15]
    )

    private fun rowMajorToColMajor(row: DoubleArray) = doubleArrayOf(
        row[0], row[4], row[8], row[12],
        row[1], row[5], row[9], row[13],
        row[2], row[6], row[10], row[14],
        row[3], row[7], row[11], row[15]
    )

    private fun toColumnMajorJson(rowMaj: DoubleArray): JSONArray {
        val col = rowMajorToColMajor(rowMaj)
        return JSONArray().apply { col.forEach { put(it) } }
    }

    private class GlbReader(
        val doc: JSONObject,
        private val data: ByteArray,
        private val binOffset: Int,
        private val binLen: Int
    ) {
        private val views = doc.getJSONArray("bufferViews")
        private val accessors = doc.getJSONArray("accessors")
        private val buf = ByteBuffer.wrap(data, binOffset, binLen).slice().order(ByteOrder.LITTLE_ENDIAN)

        fun viewBytes(viewIndex: Int): ByteArray {
            val v = views.getJSONObject(viewIndex)
            val start = v.optInt("byteOffset", 0)
            val len = v.getInt("byteLength")
            return data.copyOfRange(binOffset + start, binOffset + start + len)
        }

        fun rawInts(accessorIndex: Int): Array<LongArray> {
            val acc = accessors.getJSONObject(accessorIndex)
            require(!acc.has("sparse")) { "Sparse accessors unsupported" }
            val view = views.getJSONObject(acc.getInt("bufferView"))
            val comp = acc.getInt("componentType")
            val width = typeWidth(acc.getString("type"))
            val count = acc.getInt("count")
            val elemBytes = compSize(comp)
            val packedRow = elemBytes * width
            val stride = view.optInt("byteStride", 0).let { if (it == 0) packedRow else it }
            val start = view.optInt("byteOffset", 0) + acc.optInt("byteOffset", 0)
            return Array(count) { r ->
                val base = start + r * stride
                LongArray(width) { c ->
                    val pos = base + c * elemBytes
                    when (comp) {
                        5120 -> buf.get(pos).toLong()
                        5121 -> (buf.get(pos).toInt() and 0xFF).toLong()
                        5122 -> buf.getShort(pos).toLong()
                        5123 -> (buf.getShort(pos).toInt() and 0xFFFF).toLong()
                        5125 -> buf.getInt(pos).toLong() and 0xFFFFFFFFL
                        else -> throw IllegalArgumentException("Unsupported int component $comp")
                    }
                }
            }
        }

        fun floats(accessorIndex: Int): Array<DoubleArray> {
            val acc = accessors.getJSONObject(accessorIndex)
            require(!acc.has("sparse")) { "Sparse accessors unsupported" }
            val view = views.getJSONObject(acc.getInt("bufferView"))
            val comp = acc.getInt("componentType")
            val width = typeWidth(acc.getString("type"))
            val count = acc.getInt("count")
            val normalized = acc.optBoolean("normalized", false)
            val elemBytes = compSize(comp)
            val packedRow = elemBytes * width
            val stride = view.optInt("byteStride", 0).let { if (it == 0) packedRow else it }
            val start = view.optInt("byteOffset", 0) + acc.optInt("byteOffset", 0)
            return Array(count) { r ->
                val base = start + r * stride
                DoubleArray(width) { c ->
                    val pos = base + c * elemBytes
                    when (comp) {
                        5126 -> buf.getFloat(pos).toDouble()
                        5120 -> {
                            val v = buf.get(pos).toDouble()
                            if (normalized) max(-1.0, v / 127.0) else v
                        }
                        5121 -> {
                            val v = (buf.get(pos).toInt() and 0xFF).toDouble()
                            if (normalized) v / 255.0 else v
                        }
                        5122 -> {
                            val v = buf.getShort(pos).toDouble()
                            if (normalized) max(-1.0, v / 32767.0) else v
                        }
                        5123 -> {
                            val v = (buf.getShort(pos).toInt() and 0xFFFF).toDouble()
                            if (normalized) v / 65535.0 else v
                        }
                        5125 -> {
                            val v = (buf.getInt(pos).toLong() and 0xFFFFFFFFL).toDouble()
                            if (normalized) v / 4294967295.0 else v
                        }
                        else -> throw IllegalArgumentException("Unsupported component $comp")
                    }
                }
            }
        }
    }

    private class BinWriter {
        private val blob = ByteArrayOutputStream(1024 * 1024)
        val views = JSONArray()
        val accessors = JSONArray()

        fun addView(bytes: ByteArray, target: Int? = null): Int {
            while ((blob.size() and 3) != 0) blob.write(0)
            val entry = JSONObject()
                .put("buffer", 0)
                .put("byteOffset", blob.size())
                .put("byteLength", bytes.size)
            if (target != null) entry.put("target", target)
            blob.write(bytes)
            val idx = views.length()
            views.put(entry)
            return idx
        }

        fun addFloatAccessor(
            rows: Array<DoubleArray>,
            kind: String,
            target: Int?,
            bounds: Boolean
        ): Int {
            val width = typeWidth(kind)
            val bb = ByteBuffer.allocate(rows.size * width * 4).order(ByteOrder.LITTLE_ENDIAN)
            val mn = DoubleArray(width) { Double.POSITIVE_INFINITY }
            val mx = DoubleArray(width) { Double.NEGATIVE_INFINITY }
            for (r in rows) {
                for (c in 0 until width) {
                    val fv = r[c].toFloat()
                    bb.putFloat(fv)
                    if (bounds) {
                        val dv = fv.toDouble()
                        if (dv < mn[c]) mn[c] = dv
                        if (dv > mx[c]) mx[c] = dv
                    }
                }
            }
            val entry = JSONObject()
                .put("bufferView", addView(bb.array(), target))
                .put("componentType", 5126)
                .put("count", rows.size)
                .put("type", kind)
            if (bounds && rows.isNotEmpty()) {
                entry.put("min", JSONArray().apply { mn.forEach { put(it) } })
                entry.put("max", JSONArray().apply { mx.forEach { put(it) } })
            }
            val idx = accessors.length()
            accessors.put(entry)
            return idx
        }

        fun addIntAccessor(
            rows: Array<LongArray>,
            kind: String,
            componentType: Int,
            target: Int?,
            normalized: Boolean = false
        ): Int {
            val width = typeWidth(kind)
            val elemSize = compSize(componentType)
            val bb = ByteBuffer.allocate(rows.size * width * elemSize).order(ByteOrder.LITTLE_ENDIAN)
            for (r in rows) {
                for (c in 0 until width) {
                    val v = r[c]
                    when (componentType) {
                        5120, 5121 -> bb.put(v.toByte())
                        5122, 5123 -> bb.putShort(v.toShort())
                        5125 -> bb.putInt(v.toInt())
                        else -> throw IllegalArgumentException("Unsupported int component $componentType")
                    }
                }
            }
            val entry = JSONObject()
                .put("bufferView", addView(bb.array(), target))
                .put("componentType", componentType)
                .put("count", rows.size)
                .put("type", kind)
            if (normalized) entry.put("normalized", true)
            val idx = accessors.length()
            accessors.put(entry)
            return idx
        }

        fun finishBlob(): ByteArray {
            while ((blob.size() and 3) != 0) blob.write(0)
            return blob.toByteArray()
        }
    }

    private fun typeWidth(kind: String): Int = when (kind) {
        "SCALAR" -> 1
        "VEC2" -> 2
        "VEC3" -> 3
        "VEC4", "MAT2" -> 4
        "MAT3" -> 9
        "MAT4" -> 16
        else -> throw IllegalArgumentException("Unknown accessor type $kind")
    }

    private fun compSize(componentType: Int): Int = when (componentType) {
        5120, 5121 -> 1
        5122, 5123 -> 2
        5125, 5126 -> 4
        else -> throw IllegalArgumentException("Unknown componentType $componentType")
    }
}

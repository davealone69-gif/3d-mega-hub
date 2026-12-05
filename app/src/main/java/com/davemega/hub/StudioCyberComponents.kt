package com.davemega.hub

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.davemega.hub.avatarforge.CameraPreset
import com.davemega.hub.avatarforge.HairStyle
import com.davemega.hub.avatarforge.Sex
import com.davemega.hub.avatarforge.ViewportDragMode
import java.util.Locale
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.roundToInt
import kotlin.math.sin

enum class StudioTopTab(val label: String) {
    BUILDER("BUILDER"),
    PRESETS("PRESETS"),
    IMPORT("IMPORT")
}

enum class HairDeckSubTab(val label: String) {
    HAIR_STYLE("HAIR STYLE"),
    HAIR_COLOR("HAIR COLOR"),
    FACIAL_HAIR("FACIAL HAIR"),
    EYEBROWS("EYEBROWS")
}

data class CyberPalette(
    val accent: Color,
    val accentDeep: Color,
    val bgDeep: Color = Color(0xFF07060D),
    val bgPanel: Color = Color(0xFF0F0D1A),
    val bgCard: Color = Color(0xFF161326),
    val bgCardHover: Color = Color(0xFF1E1A33),
    val border: Color = Color(0xFF282242),
    val textPrimary: Color = Color(0xFFF6F4FF),
    val textMuted: Color = Color(0xFF968FB2)
) {
    companion object {
        val ACCENT_PRESETS = listOf("9D4EDD", "00E5FF", "EC4899", "A855F7", "10B981", "F43F5E")

        fun fromHex(hex: String): CyberPalette {
            val rgb = StudioHexColour.hexToSrgbFloats(hex) ?: floatArrayOf(0.616f, 0.306f, 0.867f)
            val accent = Color(rgb[0], rgb[1], rgb[2], 1f)
            val deep = Color(rgb[0] * 0.58f, rgb[1] * 0.58f, rgb[2] * 0.68f, 1f)
            return CyberPalette(accent = accent, accentDeep = deep)
        }
    }
}

fun hexToComposeColor(hex: String, fallback: Color = Color(0xFF9D4EDD)): Color {
    val rgb = StudioHexColour.hexToSrgbFloats(hex) ?: return fallback
    return Color(rgb[0], rgb[1], rgb[2], 1f)
}

/**
 * Clean geometric line-art icons matching the dark neon studio aesthetic, drawn with zero external icon font bloat.
 */
@Composable
fun CategoryVectorIcon(
    category: CreatorCategory,
    tint: Color,
    modifier: Modifier = Modifier.size(20.dp)
) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val sw = (w * 0.085f).coerceAtLeast(1.4f)
        val stroke = Stroke(width = sw, cap = StrokeCap.Round, join = StrokeJoin.Round)
        when (category) {
            CreatorCategory.APPEARANCE -> {
                drawCircle(tint, radius = w * 0.34f, center = Offset(w * 0.5f, h * 0.44f), style = stroke)
                drawCircle(tint, radius = w * 0.06f, center = Offset(w * 0.38f, h * 0.42f))
                drawCircle(tint, radius = w * 0.06f, center = Offset(w * 0.62f, h * 0.42f))
                drawLine(tint, Offset(w * 0.38f, h * 0.78f), Offset(w * 0.62f, h * 0.78f), strokeWidth = sw)
            }
            CreatorCategory.BODY -> {
                drawCircle(tint, radius = w * 0.14f, center = Offset(w * 0.5f, h * 0.22f), style = stroke)
                val p = Path().apply {
                    moveTo(w * 0.24f, h * 0.44f)
                    lineTo(w * 0.76f, h * 0.44f)
                    lineTo(w * 0.64f, h * 0.86f)
                    lineTo(w * 0.36f, h * 0.86f)
                    close()
                }
                drawPath(p, tint, style = stroke)
            }
            CreatorCategory.CLOTHING -> {
                val p = Path().apply {
                    moveTo(w * 0.34f, h * 0.20f)
                    lineTo(w * 0.50f, h * 0.32f)
                    lineTo(w * 0.66f, h * 0.20f)
                    lineTo(w * 0.86f, h * 0.36f)
                    lineTo(w * 0.74f, h * 0.50f)
                    lineTo(w * 0.68f, h * 0.44f)
                    lineTo(w * 0.68f, h * 0.84f)
                    lineTo(w * 0.32f, h * 0.84f)
                    lineTo(w * 0.32f, h * 0.44f)
                    lineTo(w * 0.26f, h * 0.50f)
                    lineTo(w * 0.14f, h * 0.36f)
                    close()
                }
                drawPath(p, tint, style = stroke)
            }
            CreatorCategory.HAIR -> {
                val p = Path().apply {
                    moveTo(w * 0.20f, h * 0.68f)
                    cubicTo(w * 0.16f, h * 0.26f, w * 0.52f, h * 0.12f, w * 0.78f, h * 0.32f)
                    cubicTo(w * 0.86f, h * 0.48f, w * 0.82f, h * 0.72f, w * 0.68f, h * 0.82f)
                }
                drawPath(p, tint, style = stroke)
                drawArc(tint, 200f, 130f, false, Offset(w * 0.28f, h * 0.28f), Size(w * 0.44f, h * 0.44f), style = stroke)
            }
            CreatorCategory.FACE -> {
                drawOval(tint, Offset(w * 0.24f, h * 0.14f), Size(w * 0.52f, h * 0.72f), style = stroke)
                drawLine(tint, Offset(w * 0.36f, h * 0.42f), Offset(w * 0.44f, h * 0.42f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.56f, h * 0.42f), Offset(w * 0.64f, h * 0.42f), strokeWidth = sw)
                drawArc(tint, 20f, 140f, false, Offset(w * 0.38f, h * 0.54f), Size(w * 0.24f, h * 0.16f), style = stroke)
            }
            CreatorCategory.EYES -> {
                val p = Path().apply {
                    moveTo(w * 0.12f, h * 0.50f)
                    quadraticBezierTo(w * 0.50f, h * 0.18f, w * 0.88f, h * 0.50f)
                    quadraticBezierTo(w * 0.50f, h * 0.82f, w * 0.12f, h * 0.50f)
                }
                drawPath(p, tint, style = stroke)
                drawCircle(tint, radius = w * 0.13f, center = Offset(w * 0.50f, h * 0.50f), style = stroke)
            }
            CreatorCategory.ACCESSORIES -> {
                drawArc(tint, 180f, 180f, false, Offset(w * 0.20f, h * 0.20f), Size(w * 0.60f, h * 0.56f), style = stroke)
                drawRoundRect(tint, Offset(w * 0.16f, h * 0.50f), Size(w * 0.16f, h * 0.28f), CornerRadius(4f, 4f), style = stroke)
                drawRoundRect(tint, Offset(w * 0.68f, h * 0.50f), Size(w * 0.16f, h * 0.28f), CornerRadius(4f, 4f), style = stroke)
            }
            CreatorCategory.AUGMENTS -> {
                drawCircle(tint, radius = w * 0.20f, center = Offset(w * 0.50f, h * 0.50f), style = stroke)
                drawLine(tint, Offset(w * 0.50f, h * 0.14f), Offset(w * 0.50f, h * 0.30f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.50f, h * 0.70f), Offset(w * 0.50f, h * 0.86f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.14f, h * 0.50f), Offset(w * 0.30f, h * 0.50f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.70f, h * 0.50f), Offset(w * 0.86f, h * 0.50f), strokeWidth = sw)
                drawCircle(tint, radius = w * 0.06f, center = Offset(w * 0.78f, h * 0.22f))
            }
            CreatorCategory.TATTOOS -> {
                val p = Path().apply {
                    moveTo(w * 0.50f, h * 0.12f)
                    lineTo(w * 0.62f, h * 0.38f)
                    lineTo(w * 0.88f, h * 0.50f)
                    lineTo(w * 0.62f, h * 0.62f)
                    lineTo(w * 0.50f, h * 0.88f)
                    lineTo(w * 0.38f, h * 0.62f)
                    lineTo(w * 0.12f, h * 0.50f)
                    lineTo(w * 0.38f, h * 0.38f)
                    close()
                }
                drawPath(p, tint, style = stroke)
            }
            CreatorCategory.POSE -> {
                drawCircle(tint, radius = w * 0.12f, center = Offset(w * 0.50f, h * 0.20f), style = stroke)
                drawLine(tint, Offset(w * 0.50f, h * 0.34f), Offset(w * 0.48f, h * 0.62f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.50f, h * 0.40f), Offset(w * 0.72f, h * 0.32f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.72f, h * 0.32f), Offset(w * 0.84f, h * 0.16f), strokeWidth = sw)
                drawCircle(tint, radius = w * 0.065f, center = Offset(w * 0.84f, h * 0.16f))
                drawLine(tint, Offset(w * 0.50f, h * 0.40f), Offset(w * 0.24f, h * 0.50f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.48f, h * 0.62f), Offset(w * 0.34f, h * 0.88f), strokeWidth = sw)
                drawLine(tint, Offset(w * 0.48f, h * 0.62f), Offset(w * 0.66f, h * 0.88f), strokeWidth = sw)
            }
            CreatorCategory.MOTION -> {
                drawCircle(tint, radius = w * 0.38f, center = Offset(w * 0.50f, h * 0.50f), style = stroke)
                val tri = Path().apply {
                    moveTo(w * 0.42f, h * 0.34f)
                    lineTo(w * 0.68f, h * 0.50f)
                    lineTo(w * 0.42f, h * 0.66f)
                    close()
                }
                drawPath(tri, tint)
            }
            CreatorCategory.BOOTH -> {
                val cam = Path().apply {
                    moveTo(w * 0.14f, h * 0.34f)
                    lineTo(w * 0.32f, h * 0.34f)
                    lineTo(w * 0.38f, h * 0.22f)
                    lineTo(w * 0.62f, h * 0.22f)
                    lineTo(w * 0.68f, h * 0.34f)
                    lineTo(w * 0.86f, h * 0.34f)
                    lineTo(w * 0.86f, h * 0.80f)
                    lineTo(w * 0.14f, h * 0.80f)
                    close()
                }
                drawPath(cam, tint, style = stroke)
                drawCircle(tint, radius = w * 0.15f, center = Offset(w * 0.50f, h * 0.56f), style = stroke)
            }
        }
    }
}

/**
 * Monochrome studio silhouette card for each HairStyle, matching the bottom-left hair grid in the mockup.
 */
@Composable
fun HairSilhouetteCard(
    style: HairStyle,
    selected: Boolean,
    enabled: Boolean,
    palette: CyberPalette,
    modifier: Modifier = Modifier,
    onClick: () -> Unit
) {
    val shape = RoundedCornerShape(12.dp)
    Box(
        modifier = modifier
            .size(width = 68.dp, height = 64.dp)
            .clip(shape)
            .background(if (selected) palette.accent.copy(alpha = 0.16f) else palette.bgCard)
            .border(if (selected) 1.8.dp else 1.dp, if (selected) palette.accent else palette.border, shape)
            .clickable(enabled = enabled, onClick = onClick)
            .padding(4.dp)
    ) {
        Canvas(modifier = Modifier.fillMaxSize().padding(bottom = 12.dp)) {
            val w = size.width
            val h = size.height
            val headColor = Color(0xFF3E3858)
            val hairColor = if (selected) Color(0xFFE9D5FF) else Color(0xFFC4BDD9)
            // Subtle head contour
            drawOval(
                color = headColor,
                topLeft = Offset(w * 0.30f, h * 0.24f),
                size = Size(w * 0.40f, h * 0.64f),
                style = Stroke(width = 1.6f)
            )
            val p = Path()
            when (style) {
                HairStyle.UNDERCUT -> {
                    p.moveTo(w * 0.34f, h * 0.38f)
                    p.cubicTo(w * 0.38f, h * 0.08f, w * 0.78f, h * 0.12f, w * 0.80f, h * 0.52f)
                    p.lineTo(w * 0.72f, h * 0.84f)
                    p.cubicTo(w * 0.64f, h * 0.56f, w * 0.56f, h * 0.34f, w * 0.34f, h * 0.38f)
                }
                HairStyle.LONG -> {
                    p.moveTo(w * 0.22f, h * 0.92f)
                    p.cubicTo(w * 0.18f, h * 0.16f, w * 0.82f, h * 0.16f, w * 0.78f, h * 0.92f)
                    p.lineTo(w * 0.66f, h * 0.92f)
                    p.cubicTo(w * 0.66f, h * 0.34f, w * 0.34f, h * 0.34f, w * 0.34f, h * 0.92f)
                }
                HairStyle.BANGS -> {
                    p.moveTo(w * 0.24f, h * 0.84f)
                    p.cubicTo(w * 0.20f, h * 0.14f, w * 0.80f, h * 0.14f, w * 0.76f, h * 0.84f)
                    p.lineTo(w * 0.66f, h * 0.46f)
                    p.lineTo(w * 0.34f, h * 0.46f)
                }
                HairStyle.BOB -> {
                    p.moveTo(w * 0.24f, h * 0.68f)
                    p.cubicTo(w * 0.20f, h * 0.14f, w * 0.80f, h * 0.14f, w * 0.76f, h * 0.68f)
                    p.lineTo(w * 0.66f, h * 0.64f)
                    p.cubicTo(w * 0.66f, h * 0.32f, w * 0.34f, h * 0.32f, w * 0.34f, h * 0.64f)
                }
                HairStyle.SHORT, HairStyle.MEDIUM -> {
                    p.moveTo(w * 0.26f, h * 0.52f)
                    p.cubicTo(w * 0.24f, h * 0.14f, w * 0.76f, h * 0.14f, w * 0.74f, h * 0.52f)
                    p.cubicTo(w * 0.62f, h * 0.30f, w * 0.38f, h * 0.30f, w * 0.26f, h * 0.52f)
                }
                HairStyle.MOHAWK -> {
                    p.moveTo(w * 0.42f, h * 0.34f)
                    p.lineTo(w * 0.46f, h * 0.04f)
                    p.lineTo(w * 0.56f, h * 0.04f)
                    p.lineTo(w * 0.58f, h * 0.34f)
                }
                HairStyle.AFRO, HairStyle.CURLY -> {
                    drawCircle(hairColor, radius = w * 0.30f, center = Offset(w * 0.50f, h * 0.38f), style = Stroke(width = 3.2f))
                }
                HairStyle.BUN, HairStyle.PONYTAIL -> {
                    drawCircle(hairColor, radius = w * 0.12f, center = Offset(w * 0.50f, h * 0.14f))
                    p.moveTo(w * 0.28f, h * 0.48f)
                    p.cubicTo(w * 0.28f, h * 0.20f, w * 0.72f, h * 0.20f, w * 0.72f, h * 0.48f)
                }
                HairStyle.BRAIDS, HairStyle.BOX_BRAIDS -> {
                    drawLine(hairColor, Offset(w * 0.30f, h * 0.32f), Offset(w * 0.26f, h * 0.88f), strokeWidth = 4f, cap = StrokeCap.Round)
                    drawLine(hairColor, Offset(w * 0.70f, h * 0.32f), Offset(w * 0.74f, h * 0.88f), strokeWidth = 4f, cap = StrokeCap.Round)
                    p.moveTo(w * 0.28f, h * 0.42f)
                    p.cubicTo(w * 0.30f, h * 0.16f, w * 0.70f, h * 0.16f, w * 0.72f, h * 0.42f)
                }
                HairStyle.PIGTAILS -> {
                    drawCircle(hairColor, radius = w * 0.08f, center = Offset(w * 0.24f, h * 0.24f))
                    drawCircle(hairColor, radius = w * 0.08f, center = Offset(w * 0.76f, h * 0.24f))
                    drawLine(hairColor, Offset(w * 0.22f, h * 0.26f), Offset(w * 0.14f, h * 0.84f), strokeWidth = 4.5f, cap = StrokeCap.Round)
                    drawLine(hairColor, Offset(w * 0.78f, h * 0.26f), Offset(w * 0.86f, h * 0.84f), strokeWidth = 4.5f, cap = StrokeCap.Round)
                    p.moveTo(w * 0.28f, h * 0.40f)
                    p.cubicTo(w * 0.30f, h * 0.16f, w * 0.70f, h * 0.16f, w * 0.72f, h * 0.40f)
                }
                HairStyle.BUZZ -> {
                    drawArc(hairColor, 185f, 170f, false, Offset(w * 0.30f, h * 0.22f), Size(w * 0.40f, h * 0.38f), style = Stroke(width = 2.5f))
                }
                HairStyle.NONE -> Unit
            }
            if (!p.isEmpty) {
                drawPath(p, hairColor)
            }
        }
        Text(
            text = CreatorLabels.hair(style),
            color = if (selected) palette.textPrimary else palette.textMuted,
            fontSize = 9.sp,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.align(Alignment.BottomCenter)
        )
    }
}

/**
 * Interactive HSV Rainbow Ring Color Wheel + Dual Vertical Saturation/Value Sliders + Hex Badge + Recent Swatches,
 * modeled directly after the bottom-center color picker in the AVATAR DESIGN mockup.
 */
@Composable
fun StudioHsvColorWheel(
    currentHex: String,
    recentHexes: List<String>,
    palette: CyberPalette,
    enabled: Boolean,
    compact: Boolean = false,
    onHexSelected: (String) -> Unit
) {
    val clean = StudioHexColour.cleanHex(currentHex)
    val srgb = remember(clean) { StudioHexColour.hexToSrgbFloats(clean) ?: floatArrayOf(0.616f, 0.306f, 0.867f) }
    val hsv = remember(clean) { StudioHexColour.srgbToHsv(srgb[0], srgb[1], srgb[2]) }
    var hue by remember(clean) { mutableStateOf(hsv[0]) }
    var sat by remember(clean) { mutableStateOf(if (hsv[1] < 0.02f) 0.75f else hsv[1]) }
    var value by remember(clean) { mutableStateOf(hsv[2].coerceAtLeast(0.15f)) }

    fun emitFromHsv(h: Float, s: Float, v: Float) {
        val out = StudioHexColour.hsvToSrgb(h, s, v)
        onHexSelected(StudioHexColour.srgbToHex(out[0], out[1], out[2]))
    }

    val wheelSize = if (compact) 104.dp else 118.dp
    val sliderHeight = if (compact) 96.dp else 110.dp
    val rainbowColors = remember {
        listOf(
            Color(0xFFFF0000), Color(0xFFFFFF00), Color(0xFF00FF00),
            Color(0xFF00FFFF), Color(0xFF0000FF), Color(0xFFFF00FF), Color(0xFFFF0000)
        )
    }

    Row(
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(if (compact) 10.dp else 14.dp)
    ) {
        // 1) Rainbow Hue Ring
        Box(
            modifier = Modifier
                .size(wheelSize)
                .pointerInput(enabled) {
                    if (!enabled) return@pointerInput
                    detectTapGestures { offset ->
                        val cx = size.width / 2f
                        val cy = size.height / 2f
                        val dx = offset.x - cx
                        val dy = offset.y - cy
                        val deg = ((atan2(dy, dx) * 180f / PI.toFloat()) + 360f) % 360f
                        hue = deg
                        emitFromHsv(hue, sat, value)
                    }
                }
                .pointerInput(enabled) {
                    if (!enabled) return@pointerInput
                    detectDragGestures { change, _ ->
                        change.consume()
                        val cx = size.width / 2f
                        val cy = size.height / 2f
                        val dx = change.position.x - cx
                        val dy = change.position.y - cy
                        if (hypot(dx, dy) > size.width * 0.12f) {
                            val deg = ((atan2(dy, dx) * 180f / PI.toFloat()) + 360f) % 360f
                            hue = deg
                            emitFromHsv(hue, sat, value)
                        }
                    }
                },
            contentAlignment = Alignment.Center
        ) {
            Canvas(modifier = Modifier.fillMaxSize()) {
                val ringWidth = size.minDimension * 0.22f
                val radius = (size.minDimension - ringWidth) * 0.5f
                val center = Offset(size.width * 0.5f, size.height * 0.5f)
                drawCircle(
                    brush = Brush.sweepGradient(rainbowColors, center = center),
                    radius = radius,
                    center = center,
                    style = Stroke(width = ringWidth)
                )
                // Center preview disc
                val previewRgb = StudioHexColour.hsvToSrgb(hue, sat, value)
                drawCircle(
                    color = Color(previewRgb[0], previewRgb[1], previewRgb[2], 1f),
                    radius = radius - ringWidth * 0.72f,
                    center = center
                )
                drawCircle(
                    color = Color.White.copy(alpha = 0.18f),
                    radius = radius - ringWidth * 0.72f,
                    center = center,
                    style = Stroke(width = 1.5f)
                )
                // Active Hue Thumb on ring
                val rad = hue * (PI.toFloat() / 180f)
                val tx = center.x + cos(rad) * radius
                val ty = center.y + sin(rad) * radius
                drawCircle(Color.Black.copy(alpha = 0.55f), radius = ringWidth * 0.56f, center = Offset(tx, ty))
                val pureHue = StudioHexColour.hsvToSrgb(hue, 1f, 1f)
                drawCircle(Color(pureHue[0], pureHue[1], pureHue[2], 1f), radius = ringWidth * 0.44f, center = Offset(tx, ty))
                drawCircle(Color.White, radius = ringWidth * 0.46f, center = Offset(tx, ty), style = Stroke(width = 2.4f))
            }
        }

        // 2) Dual Vertical Gradient Pill Sliders (Saturation + Brightness)
        val pureHueRgb = StudioHexColour.hsvToSrgb(hue, 1f, 1f)
        val pureHueColor = Color(pureHueRgb[0], pureHueRgb[1], pureHueRgb[2], 1f)
        VerticalColorBar(
            fraction = sat,
            topColor = pureHueColor,
            bottomColor = Color(0xFF9CA3AF),
            height = sliderHeight,
            enabled = enabled
        ) { newSat ->
            sat = newSat
            emitFromHsv(hue, sat, value)
        }
        VerticalColorBar(
            fraction = value,
            topColor = pureHueColor,
            bottomColor = Color(0xFF090812),
            height = sliderHeight,
            enabled = enabled
        ) { newVal ->
            value = newVal.coerceIn(0.08f, 1f)
            emitFromHsv(hue, sat, value)
        }

        // 3) Hex Badge + Recent Swatches
        Column(
            verticalArrangement = Arrangement.spacedBy(8.dp),
            modifier = Modifier.width(if (compact) 118.dp else 136.dp)
        ) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(8.dp))
                    .background(palette.bgCard)
                    .border(1.dp, palette.border, RoundedCornerShape(8.dp))
                    .padding(horizontal = 8.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text("#", color = palette.textMuted, fontSize = 11.sp, fontFamily = FontFamily.Monospace)
                Text(
                    clean,
                    color = palette.textPrimary,
                    fontSize = 12.sp,
                    fontWeight = FontWeight.SemiBold,
                    fontFamily = FontFamily.Monospace
                )
                Box(
                    modifier = Modifier
                        .size(14.dp)
                        .clip(CircleShape)
                        .background(hexToComposeColor(clean))
                        .border(1.dp, Color.White.copy(alpha = 0.35f), CircleShape)
                )
            }
            Text("RECENT", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.8.sp)
            Row(horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                recentHexes.take(5).forEach { hex ->
                    val active = hex.equals(clean, ignoreCase = true)
                    Box(
                        modifier = Modifier
                            .size(21.dp)
                            .clip(RoundedCornerShape(5.dp))
                            .background(hexToComposeColor(hex))
                            .border(
                                if (active) 1.8.dp else 1.dp,
                                if (active) Color.White else palette.border,
                                RoundedCornerShape(5.dp)
                            )
                            .clickable(enabled = enabled) { onHexSelected(hex) }
                    )
                }
            }
        }
    }
}

@Composable
private fun VerticalColorBar(
    fraction: Float,
    topColor: Color,
    bottomColor: Color,
    height: Dp,
    enabled: Boolean,
    onChange: (Float) -> Unit
) {
    Box(
        modifier = Modifier
            .width(20.dp)
            .height(height)
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                detectTapGestures { pos ->
                    val f = 1f - (pos.y / size.height.toFloat()).coerceIn(0f, 1f)
                    onChange(f)
                }
            }
            .pointerInput(enabled) {
                if (!enabled) return@pointerInput
                detectDragGestures { change, _ ->
                    change.consume()
                    val f = 1f - (change.position.y / size.height.toFloat()).coerceIn(0f, 1f)
                    onChange(f)
                }
            },
        contentAlignment = Alignment.Center
    ) {
        Canvas(modifier = Modifier.fillMaxSize()) {
            val trackW = 6.dp.toPx()
            val x0 = (size.width - trackW) * 0.5f
            drawRoundRect(
                brush = Brush.verticalGradient(listOf(topColor, bottomColor)),
                topLeft = Offset(x0, 0f),
                size = Size(trackW, size.height),
                cornerRadius = CornerRadius(trackW, trackW)
            )
            val thumbY = (1f - fraction.coerceIn(0f, 1f)) * size.height
            drawCircle(Color(0xFF141122), radius = 7.dp.toPx(), center = Offset(size.width * 0.5f, thumbY))
            drawCircle(Color.White, radius = 6.dp.toPx(), center = Offset(size.width * 0.5f, thumbY), style = Stroke(width = 2.dp.toPx()))
        }
    }
}

/**
 * Interactive DETAILS & ADD-ONS strip (`PIERCINGS`, `SCARS`, `MAKEUP`, `CYBERWARE`, `FACE PAINT`, `TATTOOS`).
 */
@Composable
fun DetailsAddOnsRow(
    selection: AppearanceSelection,
    palette: CyberPalette,
    enabled: Boolean,
    onChange: (AppearanceSelection) -> Unit
) {
    data class AddOnItem(val title: String, val value: Int, val max: Int, val glyph: String, val onStep: (Int) -> AppearanceSelection)
    val items = listOf(
        AddOnItem("PIERCINGS", selection.piercings, 4, "\u25CE") { selection.copy(piercings = it) },
        AddOnItem("SCARS", selection.scars, 4, "\u27CB") { selection.copy(scars = it) },
        AddOnItem("MAKEUP", selection.makeup, 4, "\u2727") { selection.copy(makeup = it) },
        AddOnItem("CYBERWARE", selection.cyberware, 4, "\u2388") { selection.copy(cyberware = it) },
        AddOnItem("FACE PAINT", selection.facePaint, 7, "\u25C8") { selection.copy(facePaint = it) },
        AddOnItem("TATTOOS", selection.tattoos, 4, "\u2736") { selection.copy(tattoos = it) }
    )
    Row(
        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
        horizontalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        items.forEach { item ->
            val active = item.value > 0
            val shape = RoundedCornerShape(12.dp)
            Column(
                modifier = Modifier
                    .width(74.dp)
                    .clip(shape)
                    .background(if (active) palette.accent.copy(alpha = 0.16f) else palette.bgCard)
                    .border(if (active) 1.5.dp else 1.dp, if (active) palette.accent else palette.border, shape)
                    .clickable(enabled = enabled) {
                        val next = (item.value + 1) % (item.max + 1)
                        onChange(item.onStep(next))
                    }
                    .padding(vertical = 8.dp, horizontal = 6.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(3.dp)
            ) {
                Text(
                    item.glyph,
                    color = if (active) palette.accent else palette.textMuted,
                    fontSize = 18.sp,
                    fontWeight = FontWeight.Bold
                )
                Text(
                    item.title,
                    color = palette.textPrimary,
                    fontSize = 8.5.sp,
                    fontWeight = FontWeight.SemiBold,
                    maxLines = 1
                )
                Text(
                    String.format(Locale.US, "%02d / %02d", item.value, item.max),
                    color = if (active) palette.accent else palette.textMuted,
                    fontSize = 9.sp,
                    fontFamily = FontFamily.Monospace
                )
            }
        }
    }
}

/**
 * Top header bar for AVATAR DESIGN, adapting button count between Upright Portrait and Full Landscape.
 */
@Composable
fun StudioTopHeaderBar(
    activeTab: StudioTopTab,
    onSelectTab: (StudioTopTab) -> Unit,
    isLandscape: Boolean,
    canUndo: Boolean,
    canRedo: Boolean,
    onUndo: () -> Unit,
    onRedo: () -> Unit,
    flatShading: Boolean,
    onToggleFlatShading: () -> Unit,
    showSkeleton: Boolean,
    onToggleSkeleton: () -> Unit,
    onCaptureSnapshot: () -> Unit,
    onNavigateHub: (String) -> Unit,
    palette: CyberPalette
) {
    var hubMenuOpen by remember { mutableStateOf(false) }
    var moreMenuOpen by remember { mutableStateOf(false) }

    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(14.dp))
            .background(palette.bgPanel)
            .border(1.dp, palette.border, RoundedCornerShape(14.dp))
            .padding(horizontal = 10.dp, vertical = if (isLandscape) 6.dp else 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        // Neon "M" Hub Crest (switches back to Home / AI / Voice / Settings anytime)
        Box {
            Box(
                modifier = Modifier
                    .size(34.dp)
                    .clip(RoundedCornerShape(9.dp))
                    .background(Brush.linearGradient(listOf(palette.accent, palette.accentDeep)))
                    .clickable { hubMenuOpen = true },
                contentAlignment = Alignment.Center
            ) {
                Text("M", color = Color.White, fontWeight = FontWeight.ExtraBold, fontSize = 16.sp)
            }
            DropdownMenu(expanded = hubMenuOpen, onDismissRequest = { hubMenuOpen = false }) {
                listOf("HOME" to "Home Workspace", "AI" to "Local AI Chat", "VOICE" to "Voice Studio", "SETTINGS" to "System & Settings")
                    .forEach { (key, title) ->
                        DropdownMenuItem(
                            text = { Text(title) },
                            onClick = {
                                hubMenuOpen = false
                                onNavigateHub(key)
                            }
                        )
                    }
            }
        }

        Column(modifier = if (isLandscape) Modifier.width(148.dp) else Modifier.weight(1f)) {
            Text(
                "AVATAR DESIGN",
                color = palette.textPrimary,
                fontSize = if (isLandscape) 14.sp else 13.sp,
                fontWeight = FontWeight.ExtraBold,
                letterSpacing = 0.8.sp,
                maxLines = 1
            )
            if (isLandscape) {
                Text(
                    "CREATE YOUR IDENTITY",
                    color = palette.textMuted,
                    fontSize = 8.5.sp,
                    letterSpacing = 1.1.sp,
                    maxLines = 1
                )
            }
        }

        if (isLandscape) Spacer(Modifier.weight(1f))

        // BUILDER | PRESETS | IMPORT Segmented Mode Tabs
        Row(
            modifier = Modifier
                .clip(RoundedCornerShape(10.dp))
                .background(palette.bgDeep)
                .border(1.dp, palette.border, RoundedCornerShape(10.dp))
                .padding(2.dp),
            horizontalArrangement = Arrangement.spacedBy(2.dp)
        ) {
            StudioTopTab.entries.forEach { tab ->
                val selected = tab == activeTab
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(8.dp))
                        .background(if (selected) palette.accent.copy(alpha = 0.24f) else Color.Transparent)
                        .border(
                            width = if (selected) 1.dp else 0.dp,
                            color = if (selected) palette.accent else Color.Transparent,
                            shape = RoundedCornerShape(8.dp)
                        )
                        .clickable { onSelectTab(tab) }
                        .padding(horizontal = if (isLandscape) 14.dp else 9.dp, vertical = 6.dp),
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        tab.label,
                        color = if (selected) palette.textPrimary else palette.textMuted,
                        fontSize = if (isLandscape) 11.sp else 10.sp,
                        fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                        letterSpacing = 0.6.sp
                    )
                }
            }
        }

        if (isLandscape) {
            Spacer(Modifier.weight(1f))
            // Full studio action icons in Landscape mode
            HeaderIconPill("\u21B6", enabled = canUndo, active = false, palette = palette, onClick = onUndo)
            HeaderIconPill("\u21B7", enabled = canRedo, active = false, palette = palette, onClick = onRedo)
            HeaderIconPill("\u2B21", enabled = true, active = flatShading, palette = palette, onClick = onToggleFlatShading)
            HeaderIconPill("\u26B2", enabled = true, active = showSkeleton, palette = palette, onClick = onToggleSkeleton)
            HeaderIconPill("\uD83D\uDCF7", enabled = true, active = false, palette = palette, onClick = onCaptureSnapshot)
        }

        // Compact overflow button (keeps Upright Portrait uncluttered!)
        Box {
            HeaderIconPill("\u22EE", enabled = true, active = false, palette = palette) {
                moreMenuOpen = true
            }
            DropdownMenu(expanded = moreMenuOpen, onDismissRequest = { moreMenuOpen = false }) {
                DropdownMenuItem(
                    text = { Text("Undo change") },
                    enabled = canUndo,
                    onClick = { moreMenuOpen = false; onUndo() }
                )
                DropdownMenuItem(
                    text = { Text("Redo change") },
                    enabled = canRedo,
                    onClick = { moreMenuOpen = false; onRedo() }
                )
                DropdownMenuItem(
                    text = { Text(if (flatShading) "Disable Clay Shading" else "Clay / Mesh Shading") },
                    onClick = { moreMenuOpen = false; onToggleFlatShading() }
                )
                DropdownMenuItem(
                    text = { Text(if (showSkeleton) "Hide Skeleton Rig" else "Show 71-Joint Skeleton") },
                    onClick = { moreMenuOpen = false; onToggleSkeleton() }
                )
                DropdownMenuItem(
                    text = { Text("Save HD Viewport Photo (.png)") },
                    onClick = { moreMenuOpen = false; onCaptureSnapshot() }
                )
            }
        }
    }
}

@Composable
private fun HeaderIconPill(
    glyph: String,
    enabled: Boolean,
    active: Boolean,
    palette: CyberPalette,
    onClick: () -> Unit
) {
    Box(
        modifier = Modifier
            .size(32.dp)
            .clip(RoundedCornerShape(8.dp))
            .background(if (active) palette.accent.copy(alpha = 0.25f) else palette.bgCard)
            .border(1.dp, if (active) palette.accent else palette.border, RoundedCornerShape(8.dp))
            .clickable(enabled = enabled, onClick = onClick),
        contentAlignment = Alignment.Center
    ) {
        Text(
            glyph,
            color = when {
                !enabled -> palette.textMuted.copy(alpha = 0.35f)
                active -> palette.accent
                else -> palette.textPrimary
            },
            fontSize = 14.sp,
            fontWeight = FontWeight.Bold
        )
    }
}

/**
 * Landscape vertical icon rail on the far left.
 */
@Composable
fun StudioVerticalCategoryRail(
    selected: CreatorCategory,
    palette: CyberPalette,
    onSelect: (CreatorCategory) -> Unit,
    modifier: Modifier = Modifier
) {
    Column(
        modifier = modifier
            .width(68.dp)
            .fillMaxHeight()
            .clip(RoundedCornerShape(14.dp))
            .background(palette.bgPanel)
            .border(1.dp, palette.border, RoundedCornerShape(14.dp))
            .verticalScroll(rememberScrollState())
            .padding(vertical = 6.dp, horizontal = 4.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp),
        horizontalAlignment = Alignment.CenterHorizontally
    ) {
        CreatorCategory.entries.forEach { cat ->
            val active = cat == selected
            val shape = RoundedCornerShape(10.dp)
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(shape)
                    .background(if (active) palette.accent.copy(alpha = 0.22f) else Color.Transparent)
                    .border(if (active) 1.2.dp else 0.dp, if (active) palette.accent else Color.Transparent, shape)
                    .clickable { onSelect(cat) }
                    .padding(vertical = 6.dp, horizontal = 2.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(3.dp)
            ) {
                CategoryVectorIcon(cat, tint = if (active) palette.accent else palette.textMuted, modifier = Modifier.size(18.dp))
                Text(
                    cat.label.uppercase(Locale.US),
                    color = if (active) palette.textPrimary else palette.textMuted,
                    fontSize = 7.5.sp,
                    fontWeight = if (active) FontWeight.Bold else FontWeight.Medium,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    textAlign = TextAlign.Center
                )
            }
        }
    }
}

/**
 * Portrait slim horizontal category selector (limits screen clutter on upright phones).
 */
@Composable
fun StudioHorizontalCategoryStrip(
    selected: CreatorCategory,
    palette: CyberPalette,
    onSelect: (CreatorCategory) -> Unit
) {
    Row(
        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
        horizontalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        CreatorCategory.entries.forEach { cat ->
            val active = cat == selected
            val shape = RoundedCornerShape(12.dp)
            Row(
                modifier = Modifier
                    .clip(shape)
                    .background(if (active) palette.accent.copy(alpha = 0.24f) else palette.bgPanel)
                    .border(1.dp, if (active) palette.accent else palette.border, shape)
                    .clickable { onSelect(cat) }
                    .padding(horizontal = 11.dp, vertical = 8.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                CategoryVectorIcon(cat, tint = if (active) palette.accent else palette.textMuted, modifier = Modifier.size(15.dp))
                Text(
                    cat.label,
                    color = if (active) palette.textPrimary else palette.textMuted,
                    fontSize = 11.sp,
                    fontWeight = if (active) FontWeight.Bold else FontWeight.Medium,
                    maxLines = 1
                )
            }
        }
    }
}

/**
 * Landscape vertical PRESETS column matching the portrait cards + `+ NEW PRESET` in the reference image.
 */
@Composable
fun StudioPresetsColumn(
    presets: List<StudioIdentityPreset>,
    activePresetId: String?,
    palette: CyberPalette,
    enabled: Boolean,
    onSelectPreset: (StudioIdentityPreset) -> Unit,
    onSaveNewPreset: () -> Unit,
    modifier: Modifier = Modifier
) {
    Column(
        modifier = modifier
            .width(114.dp)
            .fillMaxHeight()
            .clip(RoundedCornerShape(14.dp))
            .background(palette.bgPanel)
            .border(1.dp, palette.border, RoundedCornerShape(14.dp))
            .padding(6.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        Text(
            "PRESETS",
            color = palette.textMuted,
            fontSize = 9.5.sp,
            fontWeight = FontWeight.Bold,
            letterSpacing = 0.9.sp,
            modifier = Modifier.padding(horizontal = 4.dp, vertical = 2.dp)
        )
        Column(
            modifier = Modifier.weight(1f).verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            presets.forEach { preset ->
                val selected = preset.id == activePresetId
                val badgeColor = hexToComposeColor(preset.badgeHex, palette.accent)
                val shape = RoundedCornerShape(10.dp)
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(68.dp)
                        .clip(shape)
                        .background(palette.bgCard)
                        .border(if (selected) 1.8.dp else 1.dp, if (selected) badgeColor else palette.border, shape)
                        .clickable(enabled = enabled) { onSelectPreset(preset) }
                ) {
                    Image(
                        painter = painterResource(
                            PresetThumbnails.outfit(preset.selection.outfit)
                                ?: PresetThumbnails.hair(preset.selection.hairStyle)
                        ),
                        contentDescription = preset.title,
                        contentScale = ContentScale.Crop,
                        alignment = Alignment.TopCenter,
                        modifier = Modifier.fillMaxSize()
                    )
                    // Subtle cyber neon rim wash
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .background(
                                Brush.verticalGradient(
                                    listOf(badgeColor.copy(alpha = 0.18f), Color(0xCC07060D))
                                )
                            )
                    )
                    Column(
                        modifier = Modifier.align(Alignment.BottomStart).padding(6.dp)
                    ) {
                        Text(preset.title, color = Color.White, fontSize = 10.sp, fontWeight = FontWeight.Bold, maxLines = 1)
                        Text(preset.subtitle, color = badgeColor, fontSize = 8.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
            }
        }
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(9.dp))
                .background(palette.bgCard)
                .border(1.dp, palette.accent.copy(alpha = 0.65f), RoundedCornerShape(9.dp))
                .clickable(enabled = enabled, onClick = onSaveNewPreset)
                .padding(vertical = 7.dp),
            contentAlignment = Alignment.Center
        ) {
            Text("+ NEW PRESET", color = palette.textPrimary, fontSize = 9.sp, fontWeight = FontWeight.Bold, letterSpacing = 0.5.sp)
        }
    }
}

/**
 * Floating viewport controls:
 * - Portrait: minimal 4-button bottom pill (limits buttons on upright screen!).
 * - Landscape: right-edge Rotate/Zoom/Pan/Random stack + bottom 5-icon framing/lighting/3D bar!
 */
@Composable
fun ViewportFloatingHud(
    isLandscape: Boolean,
    dragMode: ViewportDragMode,
    onSelectDragMode: (ViewportDragMode) -> Unit,
    onCycleLighting: () -> Unit,
    selectedCameraPreset: CameraPreset,
    faceFocused: Boolean,
    onSelectPortrait: () -> Unit,
    onSelectFullBody: () -> Unit,
    onSelectBust: () -> Unit,
    flatShading: Boolean,
    onToggleInspect3D: () -> Unit,
    onRandomize: () -> Unit,
    onResetView: () -> Unit,
    palette: CyberPalette,
    modifier: Modifier = Modifier
) {
    Box(modifier = modifier.fillMaxSize()) {
        if (isLandscape) {
            // Right-edge floating stack: ROTATE, ZOOM, PAN, RANDOM (matching reference screenshot)
            Column(
                modifier = Modifier
                    .align(Alignment.CenterEnd)
                    .padding(end = 10.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp),
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                GizmoCircleButton(
                    glyph = "R",
                    caption = "ROTATE",
                    active = dragMode == ViewportDragMode.ROTATE,
                    palette = palette
                ) { onSelectDragMode(ViewportDragMode.ROTATE) }
                GizmoCircleButton(
                    glyph = "\u2315",
                    caption = "ZOOM",
                    active = dragMode == ViewportDragMode.ZOOM,
                    palette = palette
                ) { onSelectDragMode(ViewportDragMode.ZOOM) }
                GizmoCircleButton(
                    glyph = "\u2725",
                    caption = "PAN",
                    active = dragMode == ViewportDragMode.PAN,
                    palette = palette
                ) { onSelectDragMode(ViewportDragMode.PAN) }
                GizmoCircleButton(
                    glyph = "\u2684",
                    caption = "RANDOM",
                    active = false,
                    palette = palette,
                    onClick = onRandomize
                )
            }

            // Bottom 5-icon studio framing & lighting bar
            Row(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .padding(bottom = 10.dp)
                    .clip(RoundedCornerShape(12.dp))
                    .background(Color(0xD90E0C1A))
                    .border(1.dp, palette.border, RoundedCornerShape(12.dp))
                    .padding(horizontal = 8.dp, vertical = 5.dp),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                FramingBarIcon("\u2600", active = false, palette = palette, onClick = onCycleLighting)
                FramingBarIcon("\uD83D\uDE42", active = faceFocused || selectedCameraPreset == CameraPreset.PORTRAIT, palette = palette, onClick = onSelectPortrait)
                FramingBarIcon("\uD83E\uDDCD", active = !faceFocused && selectedCameraPreset == CameraPreset.FULL_BODY, palette = palette, onClick = onSelectFullBody)
                FramingBarIcon("\uD83D\uDC64", active = !faceFocused && selectedCameraPreset == CameraPreset.BUST, palette = palette, onClick = onSelectBust)
                FramingBarIcon("\u2B21", active = flatShading, palette = palette, onClick = onToggleInspect3D)
            }
        } else {
            // UPRIGHT PORTRAIT: Clean, minimal 4-button pill (Light, Face/Body toggle, Random, Reset)
            Row(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .padding(bottom = 8.dp)
                    .clip(RoundedCornerShape(50))
                    .background(Color(0xCC0E0C1A))
                    .border(1.dp, palette.border, RoundedCornerShape(50))
                    .padding(horizontal = 10.dp, vertical = 5.dp),
                horizontalArrangement = Arrangement.spacedBy(10.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                FramingBarIcon("\u2600", active = false, palette = palette, onClick = onCycleLighting)
                FramingBarIcon(
                    if (faceFocused) "\uD83E\uDDCD" else "\uD83D\uDE42",
                    active = faceFocused,
                    palette = palette,
                    onClick = if (faceFocused) onSelectFullBody else onSelectPortrait
                )
                FramingBarIcon("\u2684", active = false, palette = palette, onClick = onRandomize)
                FramingBarIcon("\u21BA", active = false, palette = palette, onClick = onResetView)
            }
        }
    }
}

@Composable
private fun GizmoCircleButton(
    glyph: String,
    caption: String,
    active: Boolean,
    palette: CyberPalette,
    onClick: () -> Unit
) {
    Column(
        horizontalAlignment = Alignment.CenterHorizontally,
        modifier = Modifier.clickable(onClick = onClick)
    ) {
        Box(
            modifier = Modifier
                .size(32.dp)
                .clip(CircleShape)
                .background(if (active) palette.accent.copy(alpha = 0.28f) else Color(0xCC120F20))
                .border(1.2.dp, if (active) palette.accent else palette.border, CircleShape),
            contentAlignment = Alignment.Center
        ) {
            Text(glyph, color = if (active) palette.accent else palette.textPrimary, fontSize = 13.sp, fontWeight = FontWeight.Bold)
        }
        Text(caption, color = if (active) palette.accent else palette.textMuted, fontSize = 7.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.5.sp)
    }
}

@Composable
private fun FramingBarIcon(
    glyph: String,
    active: Boolean,
    palette: CyberPalette,
    onClick: () -> Unit
) {
    Box(
        modifier = Modifier
            .size(30.dp)
            .clip(RoundedCornerShape(8.dp))
            .background(if (active) palette.accent.copy(alpha = 0.25f) else Color.Transparent)
            .border(if (active) 1.dp else 0.dp, if (active) palette.accent else Color.Transparent, RoundedCornerShape(8.dp))
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center
    ) {
        Text(glyph, color = if (active) palette.accent else palette.textPrimary, fontSize = 14.sp)
    }
}

/**
 * Right-side APPEARANCE inspector column in Landscape mode (and reused inside Appearance tab in Portrait).
 */
@Composable
fun StudioAppearanceInspector(
    selection: AppearanceSelection,
    palette: CyberPalette,
    enabled: Boolean,
    selectedCameraPreset: CameraPreset,
    onSelectCameraPreset: (CameraPreset) -> Unit,
    onJumpCategory: (CreatorCategory) -> Unit,
    onChange: (AppearanceSelection) -> Unit,
    modifier: Modifier = Modifier,
    showAccordionLinks: Boolean = true
) {
    val sliderColors = SliderDefaults.colors(
        thumbColor = Color.White,
        activeTrackColor = palette.accent,
        inactiveTrackColor = palette.border
    )
    Column(
        modifier = modifier
            .clip(RoundedCornerShape(14.dp))
            .background(palette.bgPanel)
            .border(1.dp, palette.border, RoundedCornerShape(14.dp))
            .padding(10.dp),
        verticalArrangement = Arrangement.spacedBy(9.dp)
    ) {
        Text("APPEARANCE", color = palette.textPrimary, fontSize = 11.sp, fontWeight = FontWeight.Bold, letterSpacing = 0.8.sp)

        // GENDER
        Text("GENDER", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.6.sp)
        Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            listOf(Sex.MALE to "\u2642 Male", Sex.FEMALE to "\u2640 Female", Sex.UNSPECIFIED to "\u26A7 Auto").forEach { (sex, label) ->
                val active = selection.sex == sex
                val shape = RoundedCornerShape(9.dp)
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .clip(shape)
                        .background(if (active) palette.accent.copy(alpha = 0.22f) else palette.bgCard)
                        .border(if (active) 1.5.dp else 1.dp, if (active) palette.accent else palette.border, shape)
                        .clickable(enabled = enabled) { onChange(selection.copy(sex = sex)) }
                        .padding(vertical = 7.dp),
                    contentAlignment = Alignment.Center
                ) {
                    Text(label, color = palette.textPrimary, fontSize = 10.sp, fontWeight = if (active) FontWeight.Bold else FontWeight.Medium)
                }
            }
        }

        // SKIN TONE (7 swatches matching reference)
        Text("SKIN TONE", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.6.sp)
        val melaninStops = listOf(0.06f, 0.16f, 0.28f, 0.42f, 0.58f, 0.74f, 0.90f)
        Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
            melaninStops.forEach { stop ->
                val active = kotlin.math.abs(selection.skinMelanin - stop) < 0.055f
                Box(
                    modifier = Modifier
                        .size(26.dp)
                        .clip(RoundedCornerShape(7.dp))
                        .background(skinSwatch(stop))
                        .border(
                            if (active) 2.dp else 1.dp,
                            if (active) Color.White else palette.border,
                            RoundedCornerShape(7.dp)
                        )
                        .clickable(enabled = enabled) { onChange(selection.copy(skinMelanin = stop)) },
                    contentAlignment = Alignment.Center
                ) {
                    if (active) {
                        Box(Modifier.size(8.dp).clip(CircleShape).border(1.5.dp, Color.White, CircleShape))
                    }
                }
            }
        }

        // HEAD SHAPE 01 / 12
        Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text("HEAD SHAPE", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
            Text(
                "<  ${String.format(Locale.US, "%02d", selection.headShapeIndex + 1)} / 12  >",
                color = palette.textPrimary,
                fontSize = 10.sp,
                fontFamily = FontFamily.Monospace,
                modifier = Modifier.clickable(enabled = enabled) {
                    onChange(selection.withHeadShape(selection.headShapeIndex + 1))
                }
            )
        }
        Slider(
            value = selection.headShapeIndex.toFloat(),
            onValueChange = { onChange(selection.withHeadShape(it.roundToInt())) },
            valueRange = 0f..11f,
            steps = 10,
            enabled = enabled,
            colors = sliderColors,
            modifier = Modifier.height(22.dp)
        )

        // AGE (18..70)
        Row(modifier = Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text("AGE", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
            Text("${selection.ageYears.roundToInt()}", color = palette.textPrimary, fontSize = 10.sp, fontFamily = FontFamily.Monospace)
        }
        Slider(
            value = selection.ageYears.coerceIn(18f, 70f),
            onValueChange = { onChange(selection.copy(ageYears = it.coerceIn(18f, 70f))) },
            valueRange = 18f..70f,
            enabled = enabled,
            colors = sliderColors,
            modifier = Modifier.height(22.dp)
        )

        // SKIN DETAILS (Natural, Freckles, Dewy, Synth)
        Text("SKIN DETAILS", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.6.sp)
        val detailLabels = listOf("Natural", "Freckles", "Dewy", "Synth")
        Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(5.dp)) {
            detailLabels.forEachIndexed { idx, label ->
                val active = selection.skinDetail == idx
                val shape = RoundedCornerShape(8.dp)
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .clip(shape)
                        .background(if (active) palette.accent.copy(alpha = 0.22f) else palette.bgCard)
                        .border(if (active) 1.5.dp else 1.dp, if (active) palette.accent else palette.border, shape)
                        .clickable(enabled = enabled) { onChange(selection.copy(skinDetail = idx)) }
                        .padding(vertical = 6.dp),
                    contentAlignment = Alignment.Center
                ) {
                    Text(label, color = if (active) palette.textPrimary else palette.textMuted, fontSize = 9.sp, maxLines = 1)
                }
            }
        }

        // COLOR ACCENT live neon picker
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(10.dp))
                .background(palette.bgCard)
                .border(1.dp, palette.border, RoundedCornerShape(10.dp))
                .padding(horizontal = 8.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Text("COLOR ACCENT", color = palette.textPrimary, fontSize = 9.sp, fontWeight = FontWeight.SemiBold)
            Row(horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                CyberPalette.ACCENT_PRESETS.forEach { hex ->
                    val active = selection.accentHex.equals(hex, ignoreCase = true)
                    Box(
                        modifier = Modifier
                            .size(16.dp)
                            .clip(CircleShape)
                            .background(hexToComposeColor(hex))
                            .border(if (active) 1.8.dp else 0.dp, Color.White, CircleShape)
                            .clickable { onChange(selection.copy(accentHex = hex)) }
                    )
                }
            }
        }

        if (showAccordionLinks) {
            // Quick-jump section rows + PREVIEW multi-angle camera selector
            listOf(
                CreatorCategory.HAIR to "HAIR",
                CreatorCategory.EYES to "EYES",
                CreatorCategory.FACE to "FACE",
                CreatorCategory.BODY to "BODY",
                CreatorCategory.TATTOOS to "TATTOOS",
                CreatorCategory.AUGMENTS to "AUGMENTS"
            ).forEach { (cat, title) ->
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(8.dp))
                        .background(palette.bgCard)
                        .clickable { onJumpCategory(cat) }
                        .padding(horizontal = 10.dp, vertical = 6.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(title, color = palette.textPrimary, fontSize = 9.5.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
                    Text("\u203A", color = palette.textMuted, fontSize = 13.sp)
                }
            }

            Text("PREVIEW ANGLES", color = palette.textMuted, fontSize = 9.sp, fontWeight = FontWeight.SemiBold, letterSpacing = 0.6.sp)
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(5.dp)
            ) {
                listOf(CameraPreset.PORTRAIT, CameraPreset.MOUTH_MACRO, CameraPreset.THREE_QUARTER, CameraPreset.PROFILE, CameraPreset.BACK, CameraPreset.FULL_BODY)
                    .forEach { cam ->
                        val active = selectedCameraPreset == cam
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(7.dp))
                                .background(if (active) palette.accent.copy(alpha = 0.24f) else palette.bgCard)
                                .border(1.dp, if (active) palette.accent else palette.border, RoundedCornerShape(7.dp))
                                .clickable { onSelectCameraPreset(cam) }
                                .padding(horizontal = 8.dp, vertical = 5.dp)
                        ) {
                            Text(cam.label, color = if (active) palette.textPrimary else palette.textMuted, fontSize = 9.sp)
                        }
                    }
            }
        }
    }
}

/**
 * Guaranteed >= 48dp touch-target chip for imported glTF clip strips (required by GlbClipPreviewTest).
 */
@Composable
fun AccessibleClipChip(
    label: String,
    selected: Boolean,
    palette: CyberPalette,
    onClick: () -> Unit
) {
    val shape = RoundedCornerShape(50)
    Box(
        modifier = Modifier
            .defaultMinSize(minWidth = 64.dp, minHeight = 50.dp)
            .clip(shape)
            .background(if (selected) palette.accent else palette.bgCard)
            .border(1.dp, if (selected) palette.accent else palette.border, shape)
            .clickable(onClick = onClick)
            .padding(horizontal = 16.dp, vertical = 10.dp),
        contentAlignment = Alignment.Center
    ) {
        Text(
            label,
            color = Color.White,
            fontSize = 13.sp,
            fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
            maxLines = 1
        )
    }
}

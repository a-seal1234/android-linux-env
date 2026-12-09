package com.alw.workstation.ui.session.glass

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

/**
 * TASK-062: "Liquid Glass" visual language for the overlay panels.
 *
 * Deliberately cheap to composite: translucent smoked-glass base + a thin
 * specular gradient edge + per-key inner glow. NO heavy blur — the overlay
 * floats in a separate Popup window above the `SurfaceView` whose frames are
 * blitted/scaned out directly by the native presenter; a blurred layer over a
 * direct-scanout surface would fight that path (and the guest Hyprland already
 * owns blur for guest-side layer rules).
 */
object LiquidGlass {

    val PANEL_CORNER = RoundedCornerShape(18.dp)
    val KEY_CORNER = RoundedCornerShape(9.dp)

    /** Thin specular rim: alternating light/dark segments read as a glass edge. */
    internal val SPECULAR_COLORS = listOf(
        Color.White.copy(alpha = 0.42f),
        Color.White.copy(alpha = 0.10f),
        Color.White.copy(alpha = 0.30f),
        Color.White.copy(alpha = 0.08f),
        Color.White.copy(alpha = 0.38f)
    )

    fun specularBorder(width: Dp = 1.dp): BorderStroke =
        BorderStroke(width, Brush.linearGradient(SPECULAR_COLORS))

    /** Subtle resting tint for key caps. */
    fun keyCapBackground(active: Boolean, locked: Boolean): Color = when {
        locked -> Color(0xFF80D8FF).copy(alpha = 0.40f)
        active -> Color(0xFF80D8FF).copy(alpha = 0.24f)
        else -> Color.White.copy(alpha = 0.10f)
    }
}

/** Smoked-glass panel background at the user-chosen opacity. */
fun Modifier.glassPanel(opacity: Float): Modifier = this
    .clip(LiquidGlass.PANEL_CORNER)
    .background(Color.Black.copy(alpha = opacity))
    .background(
        Brush.verticalGradient(
            listOf(
                Color.White.copy(alpha = 0.07f),
                Color.Transparent,
                Color.Black.copy(alpha = 0.18f)
            )
        )
    )
    .border(1.dp, Brush.linearGradient(LiquidGlass.SPECULAR_COLORS), LiquidGlass.PANEL_CORNER)

/** Rounded glass chip used by toolbar buttons. */
fun Modifier.glassChip(
    opacity: Float,
    corner: RoundedCornerShape = RoundedCornerShape(10.dp)
): Modifier = this
    .clip(corner)
    .background(Color.White.copy(alpha = 0.08f + opacity * 0.05f))
    .border(1.dp, Color.White.copy(alpha = 0.18f), corner)
package com.alw.workstation.ui.session.glass

import kotlin.math.hypot
import kotlin.math.min

/**
 * TASK-062: motion model for the glass overlay's trackpad panel.
 *
 * Pure Kotlin (no Android imports) so the acceleration curve is unit-testable.
 *
 * - [applyDelta] converts a raw per-event finger delta (View pixels) into the
 *   relative delta fed to `WaylandServerManager.sendPointerDelta`, applying:
 *   1. an **acceleration curve** — precision gain while dragging slowly,
 *      amplified gain (capped) on fast flicks, so fine cursor placement stays
 *      possible without making flings sluggish;
 *   2. the **profile scale divisor** — View pixels must be divided by the same
 *      `scaleFactor` the mouse path uses (`InputDispatcher.dispatchMouseEvent`)
 *      so the cursor moves 1:1 with the finger in the guest's logical space.
 *
 * - [scrollAxes] converts a two-finger centroid delta into `wl_pointer.axis`
 *   values. The sign convention and the 0.08 multiplier mirror
 *   `TouchGestureRecognizer`'s two-finger scroll exactly
 *   (`axis(0, -dy × mult)`, `axis(1, -dx × mult)`); axis values are NOT scaled
 *   by the divisor, matching the existing gesture path.
 */
class TrackpadMotionModel(
    private val scaleDivisor: Float = 1.0f,
    /** Per-event speed (px) at/below which the gain stays at [precisionGain]. */
    private val slowThresholdPx: Float = 8.0f,
    /** Gain added per threshold-exceeding speed unit, e.g. 0.12 → +12% per 8px. */
    private val accelGain: Float = 0.12f,
    private val maxGain: Float = 3.0f,
    private val precisionGain: Float = 1.0f,
    /** Same default as `GestureConfig.scrollMultiplier`. */
    private val scrollMultiplier: Float = 0.08f
) {

    data class Motion(val dx: Float, val dy: Float)

    companion object {
        const val AXIS_VERTICAL = 0
        const val AXIS_HORIZONTAL = 1
    }

    /** Gain the curve would apply to a per-event speed of [speed] px. */
    fun gainFor(speedPx: Float): Float {
        if (speedPx <= slowThresholdPx || accelGain <= 0f) return precisionGain
        val extra = accelGain * (speedPx - slowThresholdPx) / slowThresholdPx
        return min(maxGain, precisionGain + extra)
    }

    /** Accelerated, scale-divided relative delta for one finger-move event. */
    fun applyDelta(rawDx: Float, rawDy: Float): Motion {
        val divisor = if (scaleDivisor > 0.01f) scaleDivisor else 1.0f
        val gain = gainFor(hypot(rawDx, rawDy))
        return Motion(rawDx * gain / divisor, rawDy * gain / divisor)
    }

    /**
     * Two-finger scroll → axis events. Returns an empty list when the centroid
     * did not move on an axis. Sign/multiplier convention: identical to
     * `TouchGestureRecognizer` (finger up ⇒ negative dy ⇒ positive axis value).
     */
    fun scrollAxes(rawDx: Float, rawDy: Float): List<Pair<Int, Float>> {
        val axes = mutableListOf<Pair<Int, Float>>()
        if (rawDy != 0f) axes.add(AXIS_VERTICAL to -rawDy * scrollMultiplier)
        if (rawDx != 0f) axes.add(AXIS_HORIZONTAL to -rawDx * scrollMultiplier)
        return axes
    }
}
package com.alw.workstation.ui.session.glass

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * TASK-062 AC-06: trackpad acceleration curve, profile scale divisor, and the
 * two-finger scroll sign convention (must match TouchGestureRecognizer).
 */
class TrackpadMotionTest {

    private val model = TrackpadMotionModel()

    @Test
    fun slowDragGetsPrecisionGain() {
        assertEquals(1.0f, model.gainFor(0f), 0.0001f)
        assertEquals(1.0f, model.gainFor(4f), 0.0001f)
        assertEquals("boundary speed stays at precision gain", 1.0f, model.gainFor(8f), 0.0001f)

        val motion = model.applyDelta(3f, 4f) // speed 5 ≤ threshold
        assertEquals(3f, motion.dx, 0.0001f)
        assertEquals(4f, motion.dy, 0.0001f)
    }

    @Test
    fun fastFlickIsAmplifiedButCapped() {
        // speed 16 → 1 + 0.12 × (16-8)/8 = 1.12
        assertEquals(1.12f, model.gainFor(16f), 0.0001f)
        // huge flick saturates at maxGain = 3.0
        assertEquals(3.0f, model.gainFor(100_000f), 0.0001f)

        val flick = model.applyDelta(0f, 100f) // gain 1 + 0.12 × 92/8 = 2.38
        assertEquals(238f, flick.dy, 0.01f)

        val capped = model.applyDelta(0f, 100_000f)
        assertEquals(300_000f, capped.dy, 1f)
    }

    @Test
    fun scaleDivisorDividesDeltasForPhysicalOneToOneFeel() {
        val scaled = TrackpadMotionModel(scaleDivisor = 1.6f)
        // slow move: gain 1 → 1.6 / 1.6 = 1.0
        assertEquals(1.0f, scaled.applyDelta(1.6f, 0f).dx, 0.0001f)
        // fast move: gain 1.12 → 16 × 1.12 / 1.6 = 11.2
        assertEquals(11.2f, scaled.applyDelta(16f, 0f).dx, 0.0001f)
    }

    @Test
    fun nonPositiveScaleDivisorFallsBackToOne() {
        val broken = TrackpadMotionModel(scaleDivisor = 0f)
        assertEquals(5f, broken.applyDelta(5f, 0f).dx, 0.0001f)
    }

    @Test
    fun scrollAxesMatchRecognizerSignConvention() {
        // Finger up (negative dy) → positive vertical axis value (× 0.08),
        // identical to TouchGestureRecognizer's axis(0, -dy × mult).
        val vertical = model.scrollAxes(0f, -50f)
        assertEquals(1, vertical.size)
        assertEquals(TrackpadMotionModel.AXIS_VERTICAL, vertical[0].first)
        assertEquals(4.0f, vertical[0].second, 0.0001f)

        // Finger right (positive dx) → negative horizontal axis value.
        val horizontal = model.scrollAxes(30f, 0f)
        assertEquals(1, horizontal.size)
        assertEquals(TrackpadMotionModel.AXIS_HORIZONTAL, horizontal[0].first)
        assertEquals(-2.4f, horizontal[0].second, 0.0001f)

        assertTrue("no motion → no axes", model.scrollAxes(0f, 0f).isEmpty())
    }

    @Test
    fun scrollAxesEmitsBothAxesInVerticalFirstOrder() {
        val axes = model.scrollAxes(10f, -20f)
        assertEquals(2, axes.size)
        assertEquals(TrackpadMotionModel.AXIS_VERTICAL, axes[0].first)
        assertEquals(1.6f, axes[0].second, 0.0001f)
        assertEquals(TrackpadMotionModel.AXIS_HORIZONTAL, axes[1].first)
        assertEquals(-0.8f, axes[1].second, 0.0001f)
    }

    @Test
    fun customScrollMultiplierIsHonored() {
        val fast = TrackpadMotionModel(scrollMultiplier = 0.16f)
        assertEquals(
            listOf(TrackpadMotionModel.AXIS_VERTICAL to 8.0f),
            fast.scrollAxes(0f, -50f)
        )
    }
}
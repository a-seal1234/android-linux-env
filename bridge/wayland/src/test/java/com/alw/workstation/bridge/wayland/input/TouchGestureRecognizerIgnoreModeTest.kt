package com.alw.workstation.bridge.wayland.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

/**
 * TASK-062 AC-01: `TouchMode.IGNORE` (palm guard) drops every finger touch
 * frame — no raw wl_touch, no derived pointer, no buttons, no axis, no
 * gesture actions — and cancels any drag latched from a previous mode.
 * TRACKPAD behavior is unchanged. The physical mouse (SOURCE_MOUSE) and
 * stylus (zwp_tablet_tool_v2) paths bypass this recognizer entirely.
 */
class TouchGestureRecognizerIgnoreModeTest {

    private data class ButtonEvent(val code: Int, val down: Boolean)

    private class RecordingSink : GestureSink {
        val absolutes = mutableListOf<Pair<Float, Float>>()
        val deltas = mutableListOf<Pair<Float, Float>>()
        val buttons = mutableListOf<ButtonEvent>()
        val axes = mutableListOf<Pair<Int, Float>>()
        val actions = mutableListOf<GestureAction>()
        val rawTouches = mutableListOf<Triple<Int, Int, Pair<Float, Float>>>()

        override fun onPointerAbsolute(x: Float, y: Float) {
            absolutes.add(x to y)
        }

        override fun onPointerDelta(dx: Float, dy: Float) {
            deltas.add(dx to dy)
        }

        override fun onPointerButton(buttonCode: Int, isDown: Boolean) {
            buttons.add(ButtonEvent(buttonCode, isDown))
        }

        override fun onPointerAxis(axis: Int, value: Float) {
            axes.add(axis to value)
        }

        override fun onGestureAction(action: GestureAction) {
            actions.add(action)
        }

        override fun onRawTouch(actionMasked: Int, touchId: Int, x: Float, y: Float) {
            rawTouches.add(Triple(actionMasked, touchId, x to y))
        }

        fun assertSilent() {
            assertTrue("absolutes", absolutes.isEmpty())
            assertTrue("deltas", deltas.isEmpty())
            assertTrue("buttons", buttons.isEmpty())
            assertTrue("axes", axes.isEmpty())
            assertTrue("actions", actions.isEmpty())
            assertTrue("rawTouches", rawTouches.isEmpty())
        }

        fun reset() {
            absolutes.clear()
            deltas.clear()
            buttons.clear()
            axes.clear()
            actions.clear()
            rawTouches.clear()
        }
    }

    private lateinit var sink: RecordingSink
    private lateinit var recognizer: TouchGestureRecognizer

    @Before
    fun setUp() {
        sink = RecordingSink()
        recognizer = TouchGestureRecognizer(sink = sink, mode = TouchMode.IGNORE)
    }

    @Test
    fun ignoreModeDropsEveryFingerFrame() {
        val one = listOf(TouchPoint(0, 100f, 200f))
        val two = listOf(TouchPoint(0, 100f, 200f), TouchPoint(1, 300f, 400f))
        val four = (0 until 4).map { TouchPoint(it, 50f * it, 60f * it) }

        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, one)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 0, false, 1040L,
            listOf(TouchPoint(0, 400f, 700f))
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 1060L, two)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 1, false, 1100L,
            listOf(TouchPoint(0, 120f, 220f), TouchPoint(1, 320f, 420f))
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 1120L, four)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 1, false, 1200L,
            four.map { TouchPoint(it.id, it.x + 150f, it.y + 150f) }
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 3, false, 1240L, four)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_CANCEL, 0, true, 1260L, one)

        sink.assertSilent()
    }

    @Test
    fun ignoreModeCancelsDragHeldFromPreviousMode() {
        recognizer.mode = TouchMode.TRACKPAD
        val p = listOf(TouchPoint(0, 100f, 100f))

        // Tap 1 records the double-tap anchor.
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, p)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1080L, p)
        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, false)
            ),
            sink.buttons
        )

        // Tap 2 inside the double-tap window → drag candidate; moving past
        // slop latches the left button (drag-lock).
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1120L, p)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 0, false, 1160L,
            listOf(TouchPoint(0, 180f, 100f))
        )
        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, false),
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, true)
            ),
            sink.buttons
        )
        assertTrue("drag deltas emitted while latched", sink.deltas.isNotEmpty())

        // Switch to IGNORE mid-drag: the very next frame releases the held
        // button and nothing else is emitted.
        recognizer.mode = TouchMode.IGNORE
        sink.reset()
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1200L, p)
        assertEquals(
            listOf(ButtonEvent(TouchGestureRecognizer.BTN_LEFT, false)),
            sink.buttons
        )

        // Further frames stay completely silent.
        sink.reset()
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 0, false, 1240L,
            listOf(TouchPoint(0, 400f, 400f))
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1280L, p)
        sink.assertSilent()
    }

    @Test
    fun trackpadModeStillEmitsRelativeDeltasAndScrollAxes() {
        recognizer.mode = TouchMode.TRACKPAD

        // Single-finger drag → relative deltas.
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L,
            listOf(TouchPoint(0, 100f, 100f))
        )
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 0, false, 1040L,
            listOf(TouchPoint(0, 160f, 100f))
        )
        assertEquals(listOf(60f to 0f), sink.deltas)
        assertTrue(sink.buttons.isEmpty())

        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_UP, 0, false, 1080L,
            listOf(TouchPoint(0, 160f, 100f))
        )

        // Two-finger parallel scroll → axis events (sign convention preserved).
        sink.deltas.clear()
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_DOWN, 0, false, 2000L,
            listOf(TouchPoint(0, 100f, 100f))
        )
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 2020L,
            listOf(TouchPoint(0, 100f, 100f), TouchPoint(1, 140f, 100f))
        )
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE, 1, false, 2060L,
            listOf(TouchPoint(0, 100f, 60f), TouchPoint(1, 140f, 60f))
        )
        assertEquals(1, sink.axes.size)
        assertEquals(TouchGestureRecognizer.AXIS_VERTICAL, sink.axes[0].first)
        assertEquals(3.2f, sink.axes[0].second, 0.0001f)
    }
}
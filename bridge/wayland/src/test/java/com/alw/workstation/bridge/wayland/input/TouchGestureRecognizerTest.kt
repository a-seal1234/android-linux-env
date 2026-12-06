package com.alw.workstation.bridge.wayland.input

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class TouchGestureRecognizerTest {

    private data class ButtonEvent(val code: Int, val down: Boolean)
    private data class AxisEvent(val axis: Int, val value: Float)
    private data class RawTouchEvent(val action: Int, val id: Int, val x: Float, val y: Float)

    private lateinit var sink: RecordingSink
    private lateinit var recognizer: TouchGestureRecognizer

    private class RecordingSink : GestureSink {
        val absolutes = mutableListOf<Pair<Float, Float>>()
        val deltas = mutableListOf<Pair<Float, Float>>()
        val buttons = mutableListOf<ButtonEvent>()
        val axes = mutableListOf<AxisEvent>()
        val actions = mutableListOf<GestureAction>()
        val rawTouches = mutableListOf<RawTouchEvent>()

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
            axes.add(AxisEvent(axis, value))
        }

        override fun onGestureAction(action: GestureAction) {
            actions.add(action)
        }

        override fun onRawTouch(actionMasked: Int, touchId: Int, x: Float, y: Float) {
            rawTouches.add(RawTouchEvent(actionMasked, touchId, x, y))
        }
    }

    @Before
    fun setUp() {
        sink = RecordingSink()
        recognizer = TouchGestureRecognizer(sink = sink, mode = TouchMode.DIRECT_TOUCH)
    }

    @Test
    fun singleTapInDirectTouchSendsLeftClickAndRawTouch() {
        val p = listOf(TouchPoint(0, 100f, 200f))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, p)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1080L, p)

        assertEquals(listOf(100f to 200f), sink.absolutes)
        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, false)
            ),
            sink.buttons
        )
        assertEquals(2, sink.rawTouches.size)
    }

    @Test
    fun longPressTimerSendsRightClickWithoutWaitingForUp() {
        val p = listOf(TouchPoint(0, 150f, 250f))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, p)
        assertFalse(recognizer.checkLongPress(1200L))
        assertTrue(recognizer.checkLongPress(1450L))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1500L, p)

        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_RIGHT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_RIGHT, false)
            ),
            sink.buttons
        )
    }

    @Test
    fun trackpadDragMovesRelativeDeltaAndDoubleTapDragHoldsLeftButton() {
        recognizer.mode = TouchMode.TRACKPAD
        val p0 = listOf(TouchPoint(0, 200f, 200f))
        // First tap
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, p0)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1060L, p0)
        sink.buttons.clear()

        // Second tap within 300ms + drag
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1200L, p0)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_MOVE, 0, false, 1230L, listOf(TouchPoint(0, 240f, 210f)))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_MOVE, 0, false, 1260L, listOf(TouchPoint(0, 270f, 225f)))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1300L, listOf(TouchPoint(0, 270f, 225f)))

        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, false)
            ),
            sink.buttons
        )
        assertEquals(2, sink.deltas.size)
        assertEquals(40f, sink.deltas[0].first, 0.001f)
        assertEquals(10f, sink.deltas[0].second, 0.001f)
        assertEquals(30f, sink.deltas[1].first, 0.001f)
        assertEquals(15f, sink.deltas[1].second, 0.001f)
    }

    @Test
    fun twoFingerTapAndScrollEmitRightClickAndAxes() {
        val f1 = TouchPoint(0, 100f, 100f)
        val f2 = TouchPoint(1, 200f, 100f)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, listOf(f1))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 1020L, listOf(f1, f2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_UP, 1, false, 1090L, listOf(f1, f2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1110L, listOf(f1))

        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_RIGHT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_RIGHT, false)
            ),
            sink.buttons
        )

        // Now test 2-finger parallel drag -> scroll axis
        sink.buttons.clear()
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 2000L, listOf(f1))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 2010L, listOf(f1, f2))
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE,
            0,
            false,
            2040L,
            listOf(TouchPoint(0, 100f, 150f), TouchPoint(1, 200f, 150f))
        )
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_UP,
            0,
            false,
            2080L,
            listOf(TouchPoint(0, 100f, 150f))
        )

        assertTrue(sink.buttons.isEmpty())
        assertEquals(1, sink.axes.size)
        assertEquals(TouchGestureRecognizer.AXIS_VERTICAL, sink.axes[0].axis)
        assertTrue(sink.axes[0].value < 0f)
    }

    @Test
    fun threeFingerTapAndSwipesDispatchMiddleClickAndIpadGestures() {
        val pts = listOf(TouchPoint(0, 100f, 300f), TouchPoint(1, 200f, 300f), TouchPoint(2, 300f, 300f))

        // 3-finger tap -> middle click
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, listOf(pts[0]))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 1010L, pts.take(2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 2, false, 1020L, pts)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_UP, 2, false, 1080L, pts)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_UP, 1, false, 1090L, pts.take(2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1100L, listOf(pts[0]))
        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_MIDDLE, true),
                ButtonEvent(TouchGestureRecognizer.BTN_MIDDLE, false)
            ),
            sink.buttons
        )

        // 3-finger swipe left -> WORKSPACE_NEXT
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 2000L, listOf(pts[0]))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 2010L, pts.take(2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 2, false, 2020L, pts)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE,
            0,
            false,
            2060L,
            pts.map { it.copy(x = it.x - 120f) }
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 2100L, listOf(pts[0]))

        // 3-finger swipe up -> APP_LAUNCHER
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 3000L, listOf(pts[0]))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 3010L, pts.take(2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 2, false, 3020L, pts)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE,
            0,
            false,
            3060L,
            pts.map { it.copy(y = it.y - 120f) }
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 3100L, listOf(pts[0]))

        assertEquals(listOf(GestureAction.WORKSPACE_NEXT, GestureAction.APP_LAUNCHER), sink.actions)
    }

    @Test
    fun fourFingerTapAndSwipeDownDispatchKeyboardToggleAndTerminal() {
        val pts = listOf(
            TouchPoint(0, 100f, 300f),
            TouchPoint(1, 200f, 300f),
            TouchPoint(2, 300f, 300f),
            TouchPoint(3, 400f, 300f)
        )

        // 4-finger tap -> TOGGLE_KEYBOARD
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, listOf(pts[0]))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 1010L, pts.take(2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 2, false, 1020L, pts.take(3))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 3, false, 1030L, pts)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_UP, 3, false, 1080L, pts)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 1100L, listOf(pts[0]))

        // 4-finger swipe down -> OPEN_TERMINAL
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 2000L, listOf(pts[0]))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 1, false, 2010L, pts.take(2))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 2, false, 2020L, pts.take(3))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_POINTER_DOWN, 3, false, 2030L, pts)
        recognizer.onTouchFrame(
            TouchGestureRecognizer.ACTION_MOVE,
            0,
            false,
            2070L,
            pts.map { it.copy(y = it.y + 120f) }
        )
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_UP, 0, false, 2100L, listOf(pts[0]))

        assertEquals(listOf(GestureAction.TOGGLE_KEYBOARD, GestureAction.OPEN_TERMINAL), sink.actions)
    }

    @Test
    fun canceledTouchReleasesActiveDragWithoutFiringTap() {
        val p0 = listOf(TouchPoint(0, 100f, 100f))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_DOWN, 0, false, 1000L, p0)
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_MOVE, 0, false, 1020L, listOf(TouchPoint(0, 150f, 100f)))
        recognizer.onTouchFrame(TouchGestureRecognizer.ACTION_MOVE, 0, true, 1030L, listOf(TouchPoint(0, 150f, 100f)))

        assertEquals(
            listOf(
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, true),
                ButtonEvent(TouchGestureRecognizer.BTN_LEFT, false)
            ),
            sink.buttons
        )
    }
}

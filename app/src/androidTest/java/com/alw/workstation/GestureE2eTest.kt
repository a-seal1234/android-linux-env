package com.alw.workstation

import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import androidx.test.ext.junit.runners.AndroidJUnit4
import com.alw.workstation.bridge.wayland.InputDispatcher
import com.alw.workstation.bridge.wayland.WaylandServerManager
import com.alw.workstation.bridge.wayland.input.GestureAction
import com.alw.workstation.bridge.wayland.input.TouchMode
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class GestureE2eTest {

    private lateinit var serverManager: WaylandServerManager
    private lateinit var dispatcher: InputDispatcher
    private val recordedActions = mutableListOf<GestureAction>()

    @Before
    fun setUp() {
        recordedActions.clear()
        serverManager = WaylandServerManager()
        dispatcher = InputDispatcher(serverManager)
        dispatcher.touchMode = TouchMode.DIRECT_TOUCH
        dispatcher.onGestureAction = { action ->
            recordedActions.add(action)
            true
        }
    }

    @Test
    fun multiTouchThreeAndFourFingerGesturesFireOnDevice() {
        // 3-finger swipe left -> WORKSPACE_NEXT
        injectMultiSwipe(
            pointers = 3,
            startX = 1600f,
            startY = 1000f,
            dx = -300f,
            dy = 0f
        )

        // 3-finger swipe up -> APP_LAUNCHER
        injectMultiSwipe(
            pointers = 3,
            startX = 1600f,
            startY = 1000f,
            dx = 0f,
            dy = -300f
        )

        // 4-finger tap -> TOGGLE_KEYBOARD
        injectMultiTap(pointers = 4, baseX = 1200f, baseY = 1000f)

        // 4-finger swipe down -> OPEN_TERMINAL
        injectMultiSwipe(
            pointers = 4,
            startX = 1200f,
            startY = 800f,
            dx = 0f,
            dy = 300f
        )

        assertEquals(
            listOf(
                GestureAction.WORKSPACE_NEXT,
                GestureAction.APP_LAUNCHER,
                GestureAction.TOGGLE_KEYBOARD,
                GestureAction.OPEN_TERMINAL
            ),
            recordedActions
        )
    }

    private fun injectMultiTap(pointers: Int, baseX: Float, baseY: Float) {
        val downTime = SystemClock.uptimeMillis()
        for (count in 1..pointers) {
            val action = if (count == 1) {
                MotionEvent.ACTION_DOWN
            } else {
                MotionEvent.ACTION_POINTER_DOWN or ((count - 1) shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
            }
            dispatchMultiEvent(downTime, downTime + count * 10L, action, count, baseX, baseY, 0f, 0f)
        }
        for (count in pointers downTo 1) {
            val action = if (count == 1) {
                MotionEvent.ACTION_UP
            } else {
                MotionEvent.ACTION_POINTER_UP or ((count - 1) shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
            }
            dispatchMultiEvent(downTime, downTime + 80L + (pointers - count) * 10L, action, count, baseX, baseY, 0f, 0f)
        }
    }

    private fun injectMultiSwipe(
        pointers: Int,
        startX: Float,
        startY: Float,
        dx: Float,
        dy: Float
    ) {
        val downTime = SystemClock.uptimeMillis()
        for (count in 1..pointers) {
            val action = if (count == 1) {
                MotionEvent.ACTION_DOWN
            } else {
                MotionEvent.ACTION_POINTER_DOWN or ((count - 1) shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
            }
            dispatchMultiEvent(downTime, downTime + count * 10L, action, count, startX, startY, 0f, 0f)
        }
        dispatchMultiEvent(downTime, downTime + 60L, MotionEvent.ACTION_MOVE, pointers, startX, startY, dx, dy)
        for (count in pointers downTo 1) {
            val action = if (count == 1) {
                MotionEvent.ACTION_UP
            } else {
                MotionEvent.ACTION_POINTER_UP or ((count - 1) shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
            }
            dispatchMultiEvent(downTime, downTime + 90L + (pointers - count) * 10L, action, count, startX, startY, dx, dy)
        }
    }

    private fun dispatchMultiEvent(
        downTime: Long,
        eventTime: Long,
        action: Int,
        pointerCount: Int,
        baseX: Float,
        baseY: Float,
        offsetX: Float,
        offsetY: Float
    ) {
        val props = Array(pointerCount) { i ->
            MotionEvent.PointerProperties().apply {
                id = i
                toolType = MotionEvent.TOOL_TYPE_FINGER
            }
        }
        val coords = Array(pointerCount) { i ->
            MotionEvent.PointerCoords().apply {
                x = baseX + i * 120f + offsetX
                y = baseY + offsetY
                pressure = 1f
                size = 1f
            }
        }
        val event = MotionEvent.obtain(
            downTime,
            eventTime,
            action,
            pointerCount,
            props,
            coords,
            0,
            0,
            1f,
            1f,
            0,
            0,
            InputDevice.SOURCE_TOUCHSCREEN,
            0
        )
        try {
            dispatcher.handleMotionEvent(event, 3200, 2136)
        } finally {
            event.recycle()
        }
    }
}

package com.alw.workstation.bridge.wayland

import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import com.alw.workstation.bridge.wayland.input.DefaultMotionEventStylusProvider
import com.alw.workstation.bridge.wayland.input.EvdevKeyMap
import com.alw.workstation.bridge.wayland.input.GestureAction
import com.alw.workstation.bridge.wayland.input.GestureConfig
import com.alw.workstation.bridge.wayland.input.GestureSink
import com.alw.workstation.bridge.wayland.input.InputProfile
import com.alw.workstation.bridge.wayland.input.StylusDataProvider
import com.alw.workstation.bridge.wayland.input.TouchGestureRecognizer
import com.alw.workstation.bridge.wayland.input.TouchMode
import com.alw.workstation.bridge.wayland.input.TouchPoint
import com.alw.workstation.bridge.wayland.input.XiaomiPenStylusProvider

/**
 * Normalizes Android hardware input to Linux Wayland protocols.
 * Decouples input into three dedicated layers:
 * 1. Tablet-v2 (zwp_tablet_tool_v2) for high-precision stylus & eraser.
 * 2. Relative Pointer (wl_pointer) for desktop mouse capture.
 * 3. Touch (wl_touch) for finger touch gestures.
 *
 * Remaps physical scancodes (e.g. CapsLock -> Super) before guest dispatch.
 */
class InputDispatcher(
    val serverManager: WaylandServerManager,
    var stylusProvider: StylusDataProvider = DefaultMotionEventStylusProvider(),
    var inputProfile: InputProfile = InputProfile.CREATIVE_PEN,
    var rebindCapsToSuper: Boolean = true
) {
    private var lastStylusButtonMask = 0
    private var lastPointerButtonMask = 0
    private var lastTabletInProximity = false
    private var lastStylusActiveTimeMs = 0L

    /** Optional hook for session/UI-handled gesture actions (e.g. toggling guest OSK). */
    var onGestureAction: ((GestureAction) -> Boolean)? = null

    private val gestureSink = object : GestureSink {
        override fun onPointerAbsolute(x: Float, y: Float) {
            serverManager.sendPointerAbsolute(x, y)
        }

        override fun onPointerDelta(dx: Float, dy: Float) {
            serverManager.sendPointerDelta(dx, dy)
        }

        override fun onPointerButton(buttonCode: Int, isDown: Boolean) {
            serverManager.sendPointerButton(buttonCode, isDown)
        }

        override fun onPointerAxis(axis: Int, value: Float) {
            serverManager.sendPointerAxis(axis, value)
        }

        override fun onGestureAction(action: GestureAction) {
            android.util.Log.i("ALW::Gesture", "onGestureAction=$action")
            if (onGestureAction?.invoke(action) == true) return
            dispatchDefaultGestureKeyChord(action)
        }

        override fun onRawTouch(actionMasked: Int, touchId: Int, x: Float, y: Float) {
            serverManager.sendTouchEvent(actionMasked, touchId, x, y)
        }
    }

    private val touchGestureRecognizer = TouchGestureRecognizer(gestureSink)
    private var gestureConfig = GestureConfig()

    fun configureGestures(config: GestureConfig) {
        gestureConfig = config
        touchGestureRecognizer.mode = config.defaultMode
        touchGestureRecognizer.tapSlopPx = config.tapSlopPx
        touchGestureRecognizer.multiFingerTapSlopPx = config.multiFingerTapSlopPx
        touchGestureRecognizer.swipeThresholdPx = config.swipeThresholdPx
        touchGestureRecognizer.longPressMs = config.longPressMs
        touchGestureRecognizer.scrollMultiplier = config.scrollMultiplier
    }

    var touchMode: TouchMode
        get() = touchGestureRecognizer.mode
        set(value) {
            touchGestureRecognizer.mode = value
        }

    fun checkTouchLongPress(nowMs: Long = SystemClock.uptimeMillis()): Boolean {
        return touchGestureRecognizer.checkLongPress(nowMs)
    }

    fun handleMotionEvent(
        event: MotionEvent,
        surfaceWidth: Int = 0,
        surfaceHeight: Int = 0
    ): Boolean {
        val toolType = event.getToolType(0)

        // Some mouse drivers report the tool type as FINGER (or an unknown type) even
        // though the event carries SOURCE_MOUSE. Those must go through the pointer path
        // so clicks are scaled and mapped to evdev buttons; only real fingers reach the
        // touch path.
        val isMouseSource = event.isFromSource(InputDevice.SOURCE_MOUSE)

        return when (toolType) {
            MotionEvent.TOOL_TYPE_STYLUS, MotionEvent.TOOL_TYPE_ERASER -> {
                dispatchStylusEvent(event, surfaceWidth, surfaceHeight)
                true
            }
            MotionEvent.TOOL_TYPE_FINGER -> {
                if (isMouseSource) {
                    dispatchMouseEvent(event, surfaceWidth, surfaceHeight)
                    true
                } else {
                    dispatchTouchEvent(event, surfaceWidth)
                    true
                }
            }
            MotionEvent.TOOL_TYPE_MOUSE -> {
                dispatchMouseEvent(event, surfaceWidth, surfaceHeight)
                true
            }
            else -> {
                // Default fallback for unidentified tools
                if (isMouseSource) {
                    dispatchMouseEvent(event, surfaceWidth, surfaceHeight)
                    true
                } else {
                    false
                }
            }
        }
    }

    private fun dispatchStylusEvent(
        event: MotionEvent,
        surfaceWidth: Int,
        surfaceHeight: Int
    ) {
        lastStylusActiveTimeMs = event.eventTime.takeIf { it > 0L } ?: SystemClock.uptimeMillis()
        val frame = stylusProvider.parseMotionEvent(event, surfaceWidth, surfaceHeight)

        // Proximity notifications
        if (frame.inProximity != lastTabletInProximity) {
            serverManager.sendTabletProximity(frame.toolType.nativeId, frame.inProximity)
            lastTabletInProximity = frame.inProximity
        }

        // Motion & dynamic parameters (tilt, distance, pressure, barrel roll)
        serverManager.sendTabletMotion(
            x = frame.x,
            y = frame.y,
            pressure = frame.pressure,
            tiltXDeg = frame.tiltXDeg,
            tiltYDeg = frame.tiltYDeg,
            distance = frame.distance,
            rotationDeg = frame.rotationDegrees
        )

        // Tip down / up lifecycle
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                serverManager.sendTabletDown(frame.x, frame.y, frame.pressure)
            }
            MotionEvent.ACTION_UP -> {
                serverManager.sendTabletUp()
            }
            MotionEvent.ACTION_MOVE -> {
                // Handle in-motion pressure touch if down state changed
                if (frame.isDown && frame.pressure > 0) {
                    serverManager.sendTabletDown(frame.x, frame.y, frame.pressure)
                }
            }
        }

        // Button events
        if (frame.buttonMask != lastStylusButtonMask) {
            val changed = frame.buttonMask xor lastStylusButtonMask
            for (i in 0..15) {
                val bit = 1 shl i
                if ((changed and bit) != 0) {
                    val isDown = (frame.buttonMask and bit) != 0
                    serverManager.sendTabletButton(bit, isDown)
                }
            }
            lastStylusButtonMask = frame.buttonMask
        }

        // Also drive desktop pointer so stylus can interact with standard Wayland windows
        serverManager.sendPointerAbsolute(frame.x, frame.y)
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            serverManager.sendPointerButton(1, true)
        } else if (event.actionMasked == MotionEvent.ACTION_UP) {
            serverManager.sendPointerButton(1, false)
        }
    }

    /**
     * Physical mouse (SOURCE_MOUSE).
     *
     * Coordinates: Android delivers View-space pixels (the bridge surface is created at
     * the profile's `customWidth`x`customHeight`), while the guest compositor advertises
     * a *logical* size of `width / scale` (Hyprland reports 3200x2136 @ scale 1.6, i.e.
     * a 2000x1335 logical surface). Absolute pointer positions therefore have to be
     * divided by the same scale factor that the View applies, otherwise the cursor
     * lands at (x * scale) on every hover/click — the "teleport on click" symptom.
     *
     * Buttons: MotionEvent.BUTTON_PRIMARY/SECONDARY/TERTIARY are 1/2/4, but Wayland
     * wants Linux evdev codes BTN_LEFT/BTN_RIGHT/BTN_MIDDLE = 272/273/274. Passing the
     * raw Android bit set made right-click look like a "second" (middle-class) button.
     *
     * Scroll: SOURCE_MOUSE wheel axes must be consumed here and must not fall through
     * into the touch path; a mouse-generated ACTION_SCROLL used to be re-dispatched as
     * a synthetic click/scroll pair.
     */
    private fun dispatchMouseEvent(event: MotionEvent, surfaceWidth: Int = 0, surfaceHeight: Int = 0) {
        val scale = if (surfaceWidth > 0) viewScale() else 1f

        // TASK-063 (physical mouse click teleport): a real mouse delivers clicks as
        // ACTION_BUTTON_PRESS/ACTION_BUTTON_RELEASE (onGenericMotionEvent, standard AOSP)
        // and/or touch-like ACTION_DOWN/ACTION_UP (onTouchEvent, e.g. HyperOS). The x/y
        // carried by these button transitions is NOT guaranteed to match the live guest
        // cursor position: captured-pointer button events carry raw View-space coords that
        // lag the natively delta-accumulated position (GAMING_RAW), and OEM touch-like
        // mouse events can carry stale/relative coords. Re-sending them via
        // sendPointerAbsolute teleports the cursor on every click. Desktop parity: the
        // pointer is moved by motion events only — button events just click. The guest
        // ordering (last hover motion -> button) is preserved by the existing flushes:
        // WaylandSurfaceView.flushPendingMotion() before dispatch + the native
        // sendPointerButton() pre-flush (wayland_input.cpp).
        val isButtonTransition = event.actionMasked == MotionEvent.ACTION_DOWN ||
            event.actionMasked == MotionEvent.ACTION_UP ||
            event.actionMasked == MotionEvent.ACTION_BUTTON_PRESS ||
            event.actionMasked == MotionEvent.ACTION_BUTTON_RELEASE

        val dx = event.getAxisValue(MotionEvent.AXIS_RELATIVE_X)
        val dy = event.getAxisValue(MotionEvent.AXIS_RELATIVE_Y)

        // Relative deltas from pointer capture or absolute coordinates.
        //
        // Both coordinate spaces must be the guest's *logical* space (width/scale).
        // Absolute coords are divided by [scale] below; relative deltas arrive in the
        // same View-pixel space (the surface is created at customWidth x customHeight),
        // so they must be divided by the same scale or the cursor drifts at a 1.6x rate
        // while absolute clicks land correctly — the "hover vs click scale parity"
        // break (cursor teleports by exactly x1.6 when capture/relative motion is active).
        //
        // Deltas are incremental, so they stay applied for every mouse event including
        // button transitions (drag-to-click under pointer capture). Absolute position
        // updates are restricted to motion events (TASK-063).
        if (dx != 0f || dy != 0f) {
            serverManager.sendPointerDelta(dx / scale, dy / scale)
        } else if (!isButtonTransition) {
            serverManager.sendPointerAbsolute(event.x / scale, event.y / scale)
        }

        // Wheel axes. ACTION_SCROLL reports the delta on AXIS_VSCROLL/HSCROLL for a
        // mouse, so consume it and return: it must never be re-interpreted as a click.
        val vScroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
        val hScroll = event.getAxisValue(MotionEvent.AXIS_HSCROLL)
        if (vScroll != 0f) serverManager.sendPointerAxis(0, vScroll)
        if (hScroll != 0f) serverManager.sendPointerAxis(1, hScroll)
        if (event.actionMasked == MotionEvent.ACTION_SCROLL) {
            lastPointerButtonMask = event.buttonState
            return
        }

        // Mouse buttons -> Linux evdev BTN_* codes.
        val buttonState = event.buttonState
        if (buttonState != lastPointerButtonMask) {
            val changed = buttonState xor lastPointerButtonMask
            for (bit in intArrayOf(
                MotionEvent.BUTTON_PRIMARY,
                MotionEvent.BUTTON_SECONDARY,
                MotionEvent.BUTTON_TERTIARY,
                MotionEvent.BUTTON_BACK,
                MotionEvent.BUTTON_FORWARD
            )) {
                if ((changed and bit) != 0) {
                    val isDown = (buttonState and bit) != 0
                    serverManager.sendPointerButton(androidButtonToEvdev(bit), isDown)
                }
            }
            lastPointerButtonMask = buttonState
        } else if (event.actionMasked == MotionEvent.ACTION_DOWN && buttonState == 0) {
            serverManager.sendPointerButton(272, true)
            lastPointerButtonMask = MotionEvent.BUTTON_PRIMARY
        } else if (event.actionMasked == MotionEvent.ACTION_UP && lastPointerButtonMask != 0) {
            for (bit in intArrayOf(
                MotionEvent.BUTTON_PRIMARY,
                MotionEvent.BUTTON_SECONDARY,
                MotionEvent.BUTTON_TERTIARY,
                MotionEvent.BUTTON_BACK,
                MotionEvent.BUTTON_FORWARD
            )) {
                if ((lastPointerButtonMask and bit) != 0) {
                    serverManager.sendPointerButton(androidButtonToEvdev(bit), false)
                }
            }
            lastPointerButtonMask = 0
        }
    }

    /** Android MotionEvent.BUTTON_* bit -> Linux evdev BTN_* code. */
    private fun androidButtonToEvdev(androidButton: Int): Int = when (androidButton) {
        MotionEvent.BUTTON_PRIMARY -> 272   // BTN_LEFT
        MotionEvent.BUTTON_SECONDARY -> 273 // BTN_RIGHT
        MotionEvent.BUTTON_TERTIARY -> 274  // BTN_MIDDLE
        MotionEvent.BUTTON_BACK -> 275      // BTN_SIDE
        MotionEvent.BUTTON_FORWARD -> 276   // BTN_EXTRA
        else -> 272
    }

    /**
     * View -> guest logical divisor. Android renders the bridge surface at physical
     * pixels while the nested compositor advertises `size / scale`; the profile's
     * scaleFactor is provided by [WaylandSurfaceView] via [configureSurfaceScale].
     */
    private fun viewScale(): Float = surfaceScale

    fun configureSurfaceScale(scale: Float) {
        surfaceScale = if (scale > 0.1f) scale else 1f
    }

    private var surfaceScale: Float = 1f

    private fun dispatchTouchEvent(event: MotionEvent, surfaceWidth: Int = 0) {
        val nowMs = event.eventTime.takeIf { it > 0L } ?: SystemClock.uptimeMillis()
        val palmCooldownActive = lastStylusActiveTimeMs > 0L &&
            (nowMs - lastStylusActiveTimeMs) < PALM_COOLDOWN_MS

        if (lastTabletInProximity || palmCooldownActive) {
            touchGestureRecognizer.cancelActive()
            return
        }

        val count = maxOf(event.pointerCount, 1)
        val pointers = ArrayList<TouchPoint>(count)
        for (i in 0 until count) {
            val rawX = event.getX(i)
            val rawY = event.getY(i)
            pointers.add(
                TouchPoint(
                    id = event.getPointerId(i),
                    x = rawX,
                    y = rawY,
                    rawX = rawX,
                    rawY = rawY
                )
            )
        }

        val isCanceled = (event.flags and MotionEvent.FLAG_CANCELED) != 0 ||
            event.actionMasked == MotionEvent.ACTION_CANCEL
        touchGestureRecognizer.onTouchFrame(
            actionMasked = event.actionMasked,
            actionIndex = event.actionIndex,
            isCanceled = isCanceled,
            eventTimeMs = nowMs,
            pointers = pointers
        )
    }

    private fun dispatchDefaultGestureKeyChord(action: GestureAction) {
        val customChord = gestureConfig.bindings[action]
        if (!customChord.isNullOrEmpty() && dispatchKeyChordString(customChord)) {
            return
        }
        val targetKey = when (action) {
            GestureAction.WORKSPACE_PREV -> 105 // KEY_LEFT
            GestureAction.WORKSPACE_NEXT -> 106 // KEY_RIGHT
            GestureAction.APP_LAUNCHER -> 32    // KEY_D
            GestureAction.CLOSE_WINDOW -> 16    // KEY_Q
            GestureAction.OPEN_TERMINAL -> 28   // KEY_ENTER
            GestureAction.TOGGLE_KEYBOARD -> 37 // KEY_K
        }
        serverManager.sendKey(125, true, KeyEvent.META_META_ON)
        serverManager.sendKey(targetKey, true, KeyEvent.META_META_ON)
        serverManager.sendKey(targetKey, false, KeyEvent.META_META_ON)
        serverManager.sendKey(125, false, 0)
    }

    private fun dispatchKeyChordString(chord: String): Boolean {
        val parts = chord.split("+").map { it.trim().uppercase() }.filter { it.isNotEmpty() }
        if (parts.isEmpty()) return false
        var metaState = 0
        val modScans = mutableListOf<Int>()
        var mainScan = 0
        for (part in parts) {
            when (part) {
                "SUPER", "META", "LOGO" -> {
                    metaState = metaState or KeyEvent.META_META_ON
                    modScans.add(125)
                }
                "CTRL", "CONTROL" -> {
                    metaState = metaState or KeyEvent.META_CTRL_ON
                    modScans.add(29)
                }
                "ALT" -> {
                    metaState = metaState or KeyEvent.META_ALT_ON
                    modScans.add(56)
                }
                "SHIFT" -> {
                    metaState = metaState or KeyEvent.META_SHIFT_ON
                    modScans.add(42)
                }
                else -> mainScan = namedKeyToEvdev(part)
            }
        }
        if (mainScan == 0) return false
        for (mod in modScans) serverManager.sendKey(mod, true, metaState)
        serverManager.sendKey(mainScan, true, metaState)
        serverManager.sendKey(mainScan, false, metaState)
        for (mod in modScans.asReversed()) serverManager.sendKey(mod, false, 0)
        return true
    }

    private fun namedKeyToEvdev(name: String): Int = when (name) {
        "LEFT" -> 105
        "RIGHT" -> 106
        "UP" -> 103
        "DOWN" -> 108
        "ENTER", "RETURN" -> 28
        "TAB" -> 15
        "ESC", "ESCAPE" -> 1
        "SPACE" -> 57
        "BACKSPACE" -> 14
        else -> if (name.length == 1 && name[0] in 'A'..'Z') {
            EvdevKeyMap.evdevFor(KeyEvent.KEYCODE_A + (name[0] - 'A'))
        } else 0
    }

    companion object {
        private const val PALM_COOLDOWN_MS = 250L
    }

    fun handleKeyEvent(event: KeyEvent): Boolean {
        var scanCode = event.scanCode

        // Prevent Xiaomi HyperOS Super key interception by remapping CapsLock (58) to Super (125)
        if (rebindCapsToSuper && (scanCode == 58 || event.keyCode == KeyEvent.KEYCODE_CAPS_LOCK)) {
            scanCode = 125
        } else if (scanCode == 0) {
            scanCode = EvdevKeyMap.evdevFor(event.keyCode)
        }

        if (scanCode > 0) {
            val isDown = event.action == KeyEvent.ACTION_DOWN
            // Forward Android's effective modifier mask so Ctrl+C / Ctrl+X reach the
            // guest with the correct XKB mods even when only the letter is delivered.
            serverManager.sendKey(scanCode, isDown, event.metaState)
            return true
        }
        return false
    }
}

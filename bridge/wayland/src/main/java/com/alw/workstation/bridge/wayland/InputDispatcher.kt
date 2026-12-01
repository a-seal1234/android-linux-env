package com.alw.workstation.bridge.wayland

import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import com.alw.workstation.bridge.wayland.input.DefaultMotionEventStylusProvider
import com.alw.workstation.bridge.wayland.input.EvdevKeyMap
import com.alw.workstation.bridge.wayland.input.InputProfile
import com.alw.workstation.bridge.wayland.input.StylusDataProvider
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
                    dispatchTouchEvent(event)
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
        if (dx != 0f || dy != 0f) {
            serverManager.sendPointerDelta(dx / scale, dy / scale)
        } else {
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

    private fun dispatchTouchEvent(event: MotionEvent) {
        val action = event.actionMasked
        val pointerIndex = event.actionIndex
        val pointerId = event.getPointerId(pointerIndex)
        val x = event.getX(pointerIndex)
        val y = event.getY(pointerIndex)

        serverManager.sendTouchEvent(action, pointerId, x, y)

        // Single finger touch drives pointer for desktop compositors
        if (event.pointerCount == 1) {
            serverManager.sendPointerAbsolute(x, y)
            when (action) {
                MotionEvent.ACTION_DOWN -> {
                    serverManager.sendPointerButton(1, true)
                    lastPointerButtonMask = 1
                }
                MotionEvent.ACTION_UP -> {
                    serverManager.sendPointerButton(1, false)
                    lastPointerButtonMask = 0
                }
            }
        }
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

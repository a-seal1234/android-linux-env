package com.alw.workstation.bridge.wayland.input

import kotlin.math.abs
import kotlin.math.hypot

/**
 * Finger touch interaction mode for the Wayland surface.
 */
enum class TouchMode {
    /** Tap/drag directly at the finger's coordinates; multi-finger gestures still trigger navigation. */
    DIRECT_TOUCH,

    /** Full-screen relative trackpad; ideal for small IDE/desktop targets. */
    TRACKPAD,

    /**
     * TASK-062 palm guard: finger touch frames are dropped entirely — nothing is
     * forwarded to wl_touch/pointer/gesture dispatch, so a resting palm cannot
     * generate phantom guest input. The physical mouse (SOURCE_MOUSE) and stylus
     * (zwp_tablet_tool_v2) paths bypass this recognizer and are unaffected.
     */
    IGNORE
}

/**
 * High-level compositor/session actions triggered by multi-finger gestures.
 */
enum class GestureAction {
    WORKSPACE_PREV,
    WORKSPACE_NEXT,
    APP_LAUNCHER,
    CLOSE_WINDOW,
    TOGGLE_KEYBOARD,
    OPEN_TERMINAL
}

/**
 * Lightweight, Android-free pointer sample so [TouchGestureRecognizer] is 100% unit-testable.
 */
data class TouchPoint(
    val id: Int,
    val x: Float,
    val y: Float,
    val rawX: Float = x,
    val rawY: Float = y
)

/**
 * Output sink for [TouchGestureRecognizer].
 */
interface GestureSink {
    fun onPointerAbsolute(x: Float, y: Float)
    fun onPointerDelta(dx: Float, dy: Float)
    fun onPointerButton(buttonCode: Int, isDown: Boolean)
    fun onPointerAxis(axis: Int, value: Float)
    fun onGestureAction(action: GestureAction)
    fun onRawTouch(actionMasked: Int, touchId: Int, x: Float, y: Float)
}

/**
 * Recognizes basic navigation (tap, long-press right-click, 2-finger scroll/right-click,
 * 3-finger middle-click), iPad-style 3-finger workspace/window gestures, custom 4-finger
 * Linux gestures, and full-screen Trackpad mode.
 *
 * All coordinates passed in/out are already in the guest's logical coordinate space
 * (i.e. divided by `surfaceScale`).
 */
class TouchGestureRecognizer(
    private val sink: GestureSink,
    var mode: TouchMode = TouchMode.DIRECT_TOUCH,
    var tapSlopPx: Float = 18f,
    var multiFingerTapSlopPx: Float = 55f,
    var swipeThresholdPx: Float = 90f,
    var longPressMs: Long = 400L,
    private val doubleTapWindowMs: Long = 300L,
    private val doubleTapSlopPx: Float = 36f,
    var scrollMultiplier: Float = 0.08f
) {
    companion object {
        const val ACTION_DOWN = 0
        const val ACTION_UP = 1
        const val ACTION_MOVE = 2
        const val ACTION_CANCEL = 3
        const val ACTION_POINTER_DOWN = 5
        const val ACTION_POINTER_UP = 6

        const val BTN_LEFT = 272
        const val BTN_RIGHT = 273
        const val BTN_MIDDLE = 274

        const val AXIS_VERTICAL = 0
        const val AXIS_HORIZONTAL = 1
    }

    private var activeCount = 0
    private var maxPointers = 0
    private var downTimeMs = 0L
    private var startCentroidX = 0f
    private var startCentroidY = 0f
    private var lastCentroidX = 0f
    private var lastCentroidY = 0f
    private var hasMovedBeyondSlop = false
    private var gestureCommitted = false
    private var longPressTriggered = false
    private var directDragActive = false
    private var trackpadDragActive = false
    private var isDoubleTapDragCandidate = false

    private var lastTapUpTimeMs = -1L
    private var lastTapUpX = 0f
    private var lastTapUpY = 0f

    // Track initial two-finger distance to distinguish pinch from parallel scroll in DIRECT_TOUCH
    private var initialPinchSpan = 0f
    private var isPinching = false

    fun onTouchFrame(
        actionMasked: Int,
        actionIndex: Int,
        isCanceled: Boolean,
        eventTimeMs: Long,
        pointers: List<TouchPoint>
    ) {
        // TASK-062 IGNORE (palm guard): drop every finger frame without emitting
        // anything; cancel any drag still held from a previous mode so a button
        // can never stay latched across the switch.
        if (mode == TouchMode.IGNORE) {
            cancelActive()
            return
        }

        if (pointers.isEmpty()) {
            if (isCanceled || actionMasked == ACTION_CANCEL) {
                cancelActive()
            }
            return
        }

        if (isCanceled || actionMasked == ACTION_CANCEL) {
            if (mode == TouchMode.DIRECT_TOUCH) {
                for (p in pointers) {
                    sink.onRawTouch(ACTION_CANCEL, p.id, p.rawX, p.rawY)
                }
            }
            cancelActive()
            return
        }

        val clampedIndex = actionIndex.coerceIn(0, pointers.lastIndex)
        val actionPoint = pointers[clampedIndex]

        when (actionMasked) {
            ACTION_DOWN -> {
                resetGestureState()
                activeCount = pointers.size
                maxPointers = pointers.size
                downTimeMs = eventTimeMs
                val (cx, cy) = centroid(pointers)
                startCentroidX = cx
                startCentroidY = cy
                lastCentroidX = cx
                lastCentroidY = cy

                if (mode == TouchMode.DIRECT_TOUCH) {
                    sink.onRawTouch(ACTION_DOWN, actionPoint.id, actionPoint.rawX, actionPoint.rawY)
                } else {
                    val withinWindow = lastTapUpTimeMs >= 0L &&
                        (eventTimeMs - lastTapUpTimeMs) <= doubleTapWindowMs
                    val withinSlop = hypot(cx - lastTapUpX, cy - lastTapUpY) <= doubleTapSlopPx
                    isDoubleTapDragCandidate = withinWindow && withinSlop
                }
            }

            ACTION_POINTER_DOWN -> {
                releaseActiveDrag()
                activeCount = pointers.size
                maxPointers = maxOf(maxPointers, pointers.size)
                val (cx, cy) = centroid(pointers)
                startCentroidX = cx
                startCentroidY = cy
                lastCentroidX = cx
                lastCentroidY = cy
                hasMovedBeyondSlop = false
                isDoubleTapDragCandidate = false
                if (pointers.size == 2) {
                    initialPinchSpan = span(pointers[0], pointers[1])
                    isPinching = false
                }
                if (mode == TouchMode.DIRECT_TOUCH) {
                    sink.onRawTouch(ACTION_POINTER_DOWN, actionPoint.id, actionPoint.rawX, actionPoint.rawY)
                }
            }

            ACTION_MOVE -> {
                activeCount = pointers.size
                val (cx, cy) = centroid(pointers)
                val dx = cx - lastCentroidX
                val dy = cy - lastCentroidY
                lastCentroidX = cx
                lastCentroidY = cy

                val totalDx = cx - startCentroidX
                val totalDy = cy - startCentroidY
                val activeSlop = if (maxPointers >= 3) multiFingerTapSlopPx else tapSlopPx
                if (pointers.size == maxPointers && hypot(totalDx, totalDy) > activeSlop) {
                    hasMovedBeyondSlop = true
                }

                if (longPressTriggered) {
                    if (mode == TouchMode.DIRECT_TOUCH) {
                        for (p in pointers) {
                            sink.onRawTouch(ACTION_MOVE, p.id, p.rawX, p.rawY)
                        }
                    }
                    return
                }

                when (pointers.size) {
                    1 -> {
                        val p = pointers[0]
                        if (mode == TouchMode.DIRECT_TOUCH) {
                            sink.onRawTouch(ACTION_MOVE, p.id, p.rawX, p.rawY)
                            if (hasMovedBeyondSlop) {
                                if (!directDragActive) {
                                    sink.onPointerAbsolute(p.x, p.y)
                                    sink.onPointerButton(BTN_LEFT, true)
                                    directDragActive = true
                                } else {
                                    sink.onPointerAbsolute(p.x, p.y)
                                }
                            }
                        } else {
                            if (isDoubleTapDragCandidate && hasMovedBeyondSlop && !trackpadDragActive) {
                                sink.onPointerButton(BTN_LEFT, true)
                                trackpadDragActive = true
                            }
                            if (hasMovedBeyondSlop || trackpadDragActive) {
                                sink.onPointerDelta(dx, dy)
                            }
                        }
                    }

                    2 -> {
                        if (mode == TouchMode.DIRECT_TOUCH) {
                            for (p in pointers) {
                                sink.onRawTouch(ACTION_MOVE, p.id, p.rawX, p.rawY)
                            }
                            val currentSpan = span(pointers[0], pointers[1])
                            if (abs(currentSpan - initialPinchSpan) > tapSlopPx * 2f) {
                                isPinching = true
                            }
                        }
                        if (!isPinching && hasMovedBeyondSlop) {
                            gestureCommitted = true
                            if (dy != 0f) {
                                sink.onPointerAxis(AXIS_VERTICAL, -dy * scrollMultiplier)
                            }
                            if (dx != 0f) {
                                sink.onPointerAxis(AXIS_HORIZONTAL, -dx * scrollMultiplier)
                            }
                        }
                    }

                    3, 4 -> {
                        if (mode == TouchMode.DIRECT_TOUCH) {
                            for (p in pointers) {
                                sink.onRawTouch(ACTION_MOVE, p.id, p.rawX, p.rawY)
                            }
                        }
                        if (!gestureCommitted && hypot(totalDx, totalDy) >= swipeThresholdPx) {
                            val action = classifySwipe(pointers.size, totalDx, totalDy)
                            if (action != null) {
                                sink.onGestureAction(action)
                                gestureCommitted = true
                            }
                        }
                    }
                }
            }

            ACTION_POINTER_UP -> {
                if (mode == TouchMode.DIRECT_TOUCH) {
                    sink.onRawTouch(ACTION_POINTER_UP, actionPoint.id, actionPoint.rawX, actionPoint.rawY)
                }
                val remaining = pointers.filterIndexed { idx, _ -> idx != clampedIndex }
                activeCount = remaining.size
                if (remaining.isNotEmpty()) {
                    val (cx, cy) = centroid(remaining)
                    lastCentroidX = cx
                    lastCentroidY = cy
                }
            }

            ACTION_UP -> {
                if (mode == TouchMode.DIRECT_TOUCH) {
                    sink.onRawTouch(ACTION_UP, actionPoint.id, actionPoint.rawX, actionPoint.rawY)
                }
                val wasDragging = directDragActive || trackpadDragActive
                releaseActiveDrag()

                if (!wasDragging &&
                    !gestureCommitted &&
                    !longPressTriggered &&
                    !hasMovedBeyondSlop
                ) {
                    val elapsed = eventTimeMs - downTimeMs
                    if (elapsed < longPressMs) {
                        dispatchTap(maxPointers, actionPoint.x, actionPoint.y, eventTimeMs)
                    } else if (maxPointers == 1) {
                        if (mode == TouchMode.DIRECT_TOUCH) {
                            sink.onPointerAbsolute(actionPoint.x, actionPoint.y)
                        }
                        clickButton(BTN_RIGHT)
                    }
                }
                resetGestureState()
            }
        }
    }

    /**
     * Evaluates whether a single stationary finger has crossed [longPressMs].
     * Can be called from a UI timer so right-click fires immediately without waiting for lift.
     */
    fun checkLongPress(nowMs: Long): Boolean {
        if (activeCount == 1 &&
            maxPointers == 1 &&
            !hasMovedBeyondSlop &&
            !longPressTriggered &&
            !gestureCommitted &&
            !directDragActive &&
            !trackpadDragActive &&
            (nowMs - downTimeMs >= longPressMs)
        ) {
            longPressTriggered = true
            if (mode == TouchMode.DIRECT_TOUCH) {
                sink.onPointerAbsolute(lastCentroidX, lastCentroidY)
            }
            clickButton(BTN_RIGHT)
            return true
        }
        return false
    }

    /**
     * Cancels any in-flight gesture or held pointer button (e.g. on palm rejection).
     */
    fun cancelActive() {
        releaseActiveDrag()
        resetGestureState()
    }

    private fun dispatchTap(pointerCount: Int, x: Float, y: Float, eventTimeMs: Long) {
        when (pointerCount) {
            1 -> {
                if (mode == TouchMode.DIRECT_TOUCH) {
                    sink.onPointerAbsolute(x, y)
                }
                clickButton(BTN_LEFT)
                lastTapUpTimeMs = eventTimeMs
                lastTapUpX = x
                lastTapUpY = y
            }
            2 -> clickButton(BTN_RIGHT)
            3 -> clickButton(BTN_MIDDLE)
            4 -> sink.onGestureAction(GestureAction.TOGGLE_KEYBOARD)
        }
    }

    private fun classifySwipe(pointerCount: Int, totalDx: Float, totalDy: Float): GestureAction? {
        val horizontal = abs(totalDx) > abs(totalDy)
        return when (pointerCount) {
            3 -> when {
                horizontal && totalDx < 0 -> GestureAction.WORKSPACE_NEXT
                horizontal && totalDx > 0 -> GestureAction.WORKSPACE_PREV
                !horizontal && totalDy < 0 -> GestureAction.APP_LAUNCHER
                !horizontal && totalDy > 0 -> GestureAction.CLOSE_WINDOW
                else -> null
            }
            4 -> when {
                horizontal && totalDx < 0 -> GestureAction.WORKSPACE_NEXT
                horizontal && totalDx > 0 -> GestureAction.WORKSPACE_PREV
                !horizontal && totalDy > 0 -> GestureAction.OPEN_TERMINAL
                else -> null
            }
            else -> null
        }
    }

    private fun clickButton(buttonCode: Int) {
        sink.onPointerButton(buttonCode, true)
        sink.onPointerButton(buttonCode, false)
    }

    private fun releaseActiveDrag() {
        if (directDragActive || trackpadDragActive) {
            sink.onPointerButton(BTN_LEFT, false)
            directDragActive = false
            trackpadDragActive = false
        }
    }

    private fun resetGestureState() {
        activeCount = 0
        maxPointers = 0
        downTimeMs = 0L
        hasMovedBeyondSlop = false
        gestureCommitted = false
        longPressTriggered = false
        isDoubleTapDragCandidate = false
        initialPinchSpan = 0f
        isPinching = false
    }

    private fun centroid(pointers: List<TouchPoint>): Pair<Float, Float> {
        var sx = 0f
        var sy = 0f
        for (p in pointers) {
            sx += p.x
            sy += p.y
        }
        val n = pointers.size.toFloat()
        return (sx / n) to (sy / n)
    }

    private fun span(a: TouchPoint, b: TouchPoint): Float = hypot(a.x - b.x, a.y - b.y)
}

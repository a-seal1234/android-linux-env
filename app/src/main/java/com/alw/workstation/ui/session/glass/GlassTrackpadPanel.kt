package com.alw.workstation.ui.session.glass

import android.os.SystemClock
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.MutableState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.PointerEventType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.alw.workstation.bridge.wayland.WaylandServerManager
import com.alw.workstation.bridge.wayland.input.TouchMode
import kotlin.math.hypot

// evdev button codes — identical to TouchGestureRecognizer's constants.
private const val BTN_LEFT = 272
private const val BTN_RIGHT = 273

/** Gesture scratchpad for [GlassTrackpadArea] (plain object: coroutine-local state). */
private class GlassPadGestureState {
    // PointerId.value is a Long (Compose 1.7 pointer ids are 64-bit).
    val pointers = mutableMapOf<Long, Offset>()
    var downTimeMs = 0L
    var maxPointers = 0
    var movedBeyondSlop = false
    var tapCandidate = false
    var doubleTapDragCandidate = false
    var dragButtonLatched = false
    var lastTapUpMs = -1L
    var lastTapX = 0f
    var lastTapY = 0f
    var startCentroid = Offset.Zero
    var lastCentroid = Offset.Zero
}

private fun centroidOf(points: Collection<Offset>): Offset {
    if (points.isEmpty()) return Offset.Zero
    var sx = 0f
    var sy = 0f
    points.forEach { sx += it.x; sy += it.y }
    return Offset(sx / points.size, sy / points.size)
}

/**
 * TASK-062: the overlay trackpad surface.
 *
 * - one finger: relative cursor motion through [TrackpadMotionModel]
 *   (acceleration + scale divisor);
 * - two fingers: scroll via `sendPointerAxis` (sign convention identical to
 *   [com.alw.workstation.bridge.wayland.input.TouchGestureRecognizer]);
 * - tap: left click, two-finger tap: right click;
 * - double-tap-drag: latches a left-button drag until lift;
 * - while an L/R button is held (separate finger or same), finger motion on the
 *   pad drags with the button held (press-and-hold drag-lock).
 */
@Composable
internal fun GlassTrackpadArea(
    serverManager: WaylandServerManager,
    model: TrackpadMotionModel,
    heldButton: MutableState<Int?>,
    modifier: Modifier = Modifier
) {
    val gesture = remember { GlassPadGestureState() }
    val tapSlopPx = with(LocalDensity.current) { 16.dp.toPx() }
    val doubleTapSlopPx = with(LocalDensity.current) { 30.dp.toPx() }

    Box(
        modifier
            .pointerInput(model, heldButton, serverManager, tapSlopPx, doubleTapSlopPx) {
                awaitPointerEventScope {
                    while (true) {
                        val event = awaitPointerEvent()
                        val changes = event.changes
                        val pressedNow = changes.filter { it.pressed }

                        when (event.type) {
                            PointerEventType.Press -> {
                                pressedNow.forEach { c -> gesture.pointers[c.id.value] = c.position }
                                gesture.maxPointers = maxOf(gesture.maxPointers, gesture.pointers.size)
                                if (gesture.pointers.size == 1) {
                                    gesture.downTimeMs = SystemClock.uptimeMillis()
                                    gesture.movedBeyondSlop = false
                                    gesture.tapCandidate = true
                                    gesture.dragButtonLatched = false
                                    val first = gesture.pointers.values.first()
                                    gesture.doubleTapDragCandidate =
                                        gesture.lastTapUpMs >= 0L &&
                                            (gesture.downTimeMs - gesture.lastTapUpMs) <= 300L &&
                                            hypot(
                                                first.x - gesture.lastTapX,
                                                first.y - gesture.lastTapY
                                            ) <= doubleTapSlopPx
                                    val c0 = centroidOf(gesture.pointers.values)
                                    gesture.startCentroid = c0
                                    gesture.lastCentroid = c0
                                }
                                changes.forEach { it.consume() }
                            }

                            PointerEventType.Move -> {
                                // Ignore hover/unpressed moves (e.g. a mouse passing over).
                                if (gesture.pointers.isNotEmpty()) {
                                    pressedNow.forEach { c -> gesture.pointers[c.id.value] = c.position }
                                    val centroid = centroidOf(gesture.pointers.values)
                                    val dx = centroid.x - gesture.lastCentroid.x
                                    val dy = centroid.y - gesture.lastCentroid.y
                                    gesture.lastCentroid = centroid
                                    if (hypot(
                                            centroid.x - gesture.startCentroid.x,
                                            centroid.y - gesture.startCentroid.y
                                        ) > tapSlopPx
                                    ) {
                                        gesture.movedBeyondSlop = true
                                        gesture.tapCandidate = false
                                    }
                                    if (gesture.movedBeyondSlop) {
                                        if (gesture.pointers.size >= 2) {
                                            // Two-finger parallel scroll.
                                            model.scrollAxes(dx, dy).forEach { (axis, value) ->
                                                serverManager.sendPointerAxis(axis, value)
                                            }
                                        } else {
                                            if (gesture.doubleTapDragCandidate &&
                                                heldButton.value == null &&
                                                !gesture.dragButtonLatched
                                            ) {
                                                serverManager.sendPointerButton(BTN_LEFT, true)
                                                gesture.dragButtonLatched = true
                                            }
                                            val motion = model.applyDelta(dx, dy)
                                            serverManager.sendPointerDelta(motion.dx, motion.dy)
                                        }
                                    }
                                }
                                changes.forEach { it.consume() }
                            }

                            PointerEventType.Release, PointerEventType.Exit -> {
                                changes.filter { !it.pressed }.forEach { gesture.pointers.remove(it.id.value) }
                                if (gesture.pointers.isEmpty()) {
                                    if (gesture.dragButtonLatched) {
                                        serverManager.sendPointerButton(BTN_LEFT, false)
                                        gesture.dragButtonLatched = false
                                    } else if (gesture.tapCandidate &&
                                        !gesture.movedBeyondSlop &&
                                        heldButton.value == null &&
                                        (SystemClock.uptimeMillis() - gesture.downTimeMs) < 400L
                                    ) {
                                        val button = if (gesture.maxPointers >= 2) BTN_RIGHT else BTN_LEFT
                                        serverManager.sendPointerButton(button, true)
                                        serverManager.sendPointerButton(button, false)
                                    }
                                    if (gesture.tapCandidate && !gesture.movedBeyondSlop) {
                                        gesture.lastTapUpMs = SystemClock.uptimeMillis()
                                        gesture.lastTapX = gesture.lastCentroid.x
                                        gesture.lastTapY = gesture.lastCentroid.y
                                    }
                                    gesture.maxPointers = 0
                                    gesture.tapCandidate = false
                                    gesture.doubleTapDragCandidate = false
                                }
                                changes.forEach { it.consume() }
                            }

                            else -> changes.forEach { it.consume() }
                        }
                    }
                }
            },
        contentAlignment = Alignment.Center
    ) {
        Text(
            "trackpad",
            fontSize = 10.sp,
            fontFamily = FontFamily.Monospace,
            color = Color.White.copy(alpha = 0.18f)
        )
    }
}

/**
 * L/R physical-button emulation with press-and-hold drag-lock: pressing emits
 * the evdev button down and registers it in [heldButton]; the pad area reads
 * that state to drag with the button held. Release emits button up.
 */
@Composable
internal fun GlassMouseButton(
    label: String,
    buttonCode: Int,
    serverManager: WaylandServerManager,
    heldButton: MutableState<Int?>,
    modifier: Modifier = Modifier
) {
    Box(
        modifier
            .then(Modifier.glassChip(0.5f))
            .pointerInput(buttonCode) {
                awaitPointerEventScope {
                    while (true) {
                        var event = awaitPointerEvent()
                        while (event.changes.none { it.pressed }) {
                            event = awaitPointerEvent()
                        }
                        event.changes.forEach { it.consume() }
                        serverManager.sendPointerButton(buttonCode, true)
                        heldButton.value = buttonCode
                        while (true) {
                            event = awaitPointerEvent()
                            if (event.changes.none { it.pressed }) break
                        }
                        event.changes.forEach { it.consume() }
                        serverManager.sendPointerButton(buttonCode, false)
                        heldButton.value = null
                    }
                }
            },
        contentAlignment = Alignment.Center
    ) {
        Text(
            label,
            fontSize = 13.sp,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.SemiBold,
            color = Color.White.copy(alpha = 0.85f)
        )
    }
}

/**
 * TASK-062 center-panel mini toolbar: opacity slider (20%–85%), collapse to
 * Mini Trackpad Bar / Edge Pill, outside-touch-mode cycler, and the panel
 * reorder lock toggle.
 */
@Composable
internal fun GlassMiniToolbar(
    opacity: Float,
    onOpacityChange: (Float) -> Unit,
    outsideMode: TouchMode,
    onOutsideModeCycle: () -> Unit,
    reorderLocked: Boolean,
    onReorderLockToggle: () -> Unit,
    onCollapseToBar: () -> Unit,
    onCollapseToPill: () -> Unit,
    onDismiss: () -> Unit
) {
    Column(modifier = Modifier.fillMaxWidth()) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            Text(
                "opacity",
                fontSize = 9.sp,
                fontFamily = FontFamily.Monospace,
                color = Color.White.copy(alpha = 0.45f)
            )
            Slider(
                value = opacity,
                onValueChange = onOpacityChange,
                valueRange = 0.2f..0.85f,
                modifier = Modifier.weight(1f),
                colors = SliderDefaults.colors(
                    thumbColor = Color(0xFF80D8FF),
                    activeTrackColor = Color(0xFF80D8FF).copy(alpha = 0.7f),
                    inactiveTrackColor = Color.White.copy(alpha = 0.15f)
                )
            )
            GlassToolbarChip("▁ bar", onCollapseToBar)
            GlassToolbarChip("◗ pill", onCollapseToPill)
            GlassToolbarChip("✕", onDismiss)
        }
        Row(
            modifier = Modifier.fillMaxWidth().padding(top = 4.dp),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            GlassToolbarChip(
                label = "outside: ${outsideMode.name.lowercase().replace('_', ' ')}",
                onClick = onOutsideModeCycle,
                modifier = Modifier.weight(1f)
            )
            GlassToolbarChip(
                label = if (reorderLocked) "🔒 panels" else "🔓 panels",
                onClick = onReorderLockToggle
            )
        }
    }
}

@Composable
internal fun GlassToolbarChip(
    label: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier
) {
    Box(
        modifier
            .then(Modifier.glassChip(0.5f))
            .pointerInput(label) { detectTapGestures { onClick() } }
            .padding(horizontal = 9.dp, vertical = 5.dp),
        contentAlignment = Alignment.Center
    ) {
        Text(
            label,
            fontSize = 10.sp,
            fontFamily = FontFamily.Monospace,
            color = Color.White.copy(alpha = 0.82f)
        )
    }
}

/**
 * Full center panel: trackpad area (fills remaining height) + L/R buttons +
 * mini toolbar.
 */
@Composable
internal fun GlassTrackpadPanel(
    serverManager: WaylandServerManager,
    model: TrackpadMotionModel,
    opacity: Float,
    onOpacityChange: (Float) -> Unit,
    outsideMode: TouchMode,
    onOutsideModeCycle: () -> Unit,
    reorderLocked: Boolean,
    onReorderLockToggle: () -> Unit,
    onCollapseToBar: () -> Unit,
    onCollapseToPill: () -> Unit,
    onDismiss: () -> Unit,
    modifier: Modifier = Modifier
) {
    val heldButton = remember { mutableStateOf<Int?>(null) }
    Column(modifier = modifier.fillMaxWidth()) {
        GlassTrackpadArea(
            serverManager = serverManager,
            model = model,
            heldButton = heldButton,
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth()
                .clip(RoundedCornerShape(12.dp))
                .background(Color.White.copy(alpha = 0.05f))
        )
        Spacer(Modifier.height(6.dp))
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            GlassMouseButton(
                label = "◧ L",
                buttonCode = BTN_LEFT,
                serverManager = serverManager,
                heldButton = heldButton,
                modifier = Modifier.weight(1f).height(38.dp)
            )
            GlassMouseButton(
                label = "R ◨",
                buttonCode = BTN_RIGHT,
                serverManager = serverManager,
                heldButton = heldButton,
                modifier = Modifier.weight(1f).height(38.dp)
            )
        }
        Spacer(Modifier.height(6.dp))
        GlassMiniToolbar(
            opacity = opacity,
            onOpacityChange = onOpacityChange,
            outsideMode = outsideMode,
            onOutsideModeCycle = onOutsideModeCycle,
            reorderLocked = reorderLocked,
            onReorderLockToggle = onReorderLockToggle,
            onCollapseToBar = onCollapseToBar,
            onCollapseToPill = onCollapseToPill,
            onDismiss = onDismiss
        )
    }
}
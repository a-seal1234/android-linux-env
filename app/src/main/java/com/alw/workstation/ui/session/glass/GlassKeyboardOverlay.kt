package com.alw.workstation.ui.session.glass

import android.content.SharedPreferences
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.alw.workstation.bridge.wayland.WaylandServerManager
import com.alw.workstation.bridge.wayland.input.TouchMode

/** Overlay fold states: full 3-panel row, compact functional bar, edge pill. */
internal enum class GlassCollapse { EXPANDED, MINI_BAR, EDGE_PILL }

private fun GlassKbPage.next(): GlassKbPage = when (this) {
    GlassKbPage.LETTERS -> GlassKbPage.SYMBOLS
    GlassKbPage.SYMBOLS -> GlassKbPage.FKEYS
    GlassKbPage.FKEYS -> GlassKbPage.LETTERS
}

private fun panelTitle(panel: GlassPanel): String = when (panel) {
    GlassPanel.LEFT_KEYBOARD -> "keyboard · L"
    GlassPanel.TRACKPAD -> "trackpad"
    GlassPanel.RIGHT_KEYBOARD -> "keyboard · R"
}

/**
 * TASK-062: Liquid Glass 3-Panel Split Keyboard + Trackpad overlay.
 *
 * Rendered by `SessionSurfaceScreen` inside `Popup(focusable = false)` so it
 * floats above the punch-through `WaylandSurfaceView` (same window-stacking
 * pattern as `FloatingControlPill`). Touches inside the popup never reach the
 * surface, so panel areas naturally block guest input while the rest of the
 * screen keeps whatever [TouchMode] the outside-area setting selects.
 *
 * - Panel order is drag-reorderable (grip handle, when unlocked) and persisted
 *   in `SharedPreferences("alw_hud_prefs")` under `panel_order`.
 * - Glass opacity (20%–85%) is persisted under `glass_opacity`.
 * - All keys dispatch through [StickyModifiers] → `WaylandServerManager.sendKey`.
 */
@Composable
fun GlassKeyboardOverlay(
    serverManager: WaylandServerManager,
    sticky: StickyModifiers,
    scaleDivisor: Float,
    hudPrefs: SharedPreferences,
    outsideMode: TouchMode,
    onOutsideModeChange: (TouchMode) -> Unit,
    onDismiss: () -> Unit
) {
    val density = LocalDensity.current
    val model = remember(scaleDivisor) { TrackpadMotionModel(scaleDivisor = scaleDivisor) }

    var order by remember {
        mutableStateOf(GlassPanelOrder.deserialize(hudPrefs.getString("panel_order", null)))
    }
    var opacity by remember {
        mutableFloatStateOf(hudPrefs.getFloat("glass_opacity", 0.55f).coerceIn(0.2f, 0.85f))
    }
    var reorderLocked by remember { mutableStateOf(false) }
    var collapse by remember { mutableStateOf(GlassCollapse.EXPANDED) }
    var page by remember { mutableStateOf(GlassKbPage.LETTERS) }
    // TASK-062 v2: switchable keyboard layouts (feel-comparison A/B/C), persisted.
    var kbLayout by remember {
        mutableStateOf(
            runCatching {
                GlassKbLayout.valueOf(hudPrefs.getString("kb_layout", GlassKbLayout.SPLIT70.name)!!)
            }.getOrDefault(GlassKbLayout.SPLIT70)
        )
    }
    var stickyTick by remember { mutableIntStateOf(0) }
    var draggingIndex by remember { mutableStateOf(-1) }
    var dragOffsetX by remember { mutableFloatStateOf(0f) }

    fun dispatchSticky(events: List<GlassKeyEvent>) {
        if (events.isEmpty()) return
        events.forEach { serverManager.sendKey(it.scanCode, it.isDown, it.metaState) }
        stickyTick++
    }

    fun persistOrder(newOrder: List<GlassPanel>) {
        order = newOrder
        runCatching {
            hudPrefs.edit().putString("panel_order", GlassPanelOrder.serialize(newOrder)).apply()
        }
    }

    fun setOpacity(value: Float) {
        opacity = value.coerceIn(0.2f, 0.85f)
        runCatching { hudPrefs.edit().putFloat("glass_opacity", opacity).apply() }
    }

    fun cycleOutsideMode() {
        onOutsideModeChange(
            when (outsideMode) {
                TouchMode.TRACKPAD -> TouchMode.IGNORE
                TouchMode.IGNORE -> TouchMode.DIRECT_TOUCH
                TouchMode.DIRECT_TOUCH -> TouchMode.TRACKPAD
            }
        )
    }

    fun toggleKbLayout() {
        kbLayout = when (kbLayout) {
            GlassKbLayout.CLASSIC -> GlassKbLayout.SPLIT_THUMB
            GlassKbLayout.SPLIT_THUMB -> GlassKbLayout.SPLIT_MIRRORED
            GlassKbLayout.SPLIT_MIRRORED -> GlassKbLayout.SPLIT70
            GlassKbLayout.SPLIT70 -> GlassKbLayout.CLASSIC
        }
        runCatching { hudPrefs.edit().putString("kb_layout", kbLayout.name).apply() }
    }

    when (collapse) {
        GlassCollapse.EXPANDED -> Row(
            modifier = Modifier
                .fillMaxWidth()
                .height(348.dp)
                .padding(horizontal = 10.dp, vertical = 8.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            order.forEachIndexed { index, panel ->
                val weight = if (panel == GlassPanel.TRACKPAD) 1.15f else 1.0f
                val isDragging = draggingIndex == index
                PanelShell(
                    title = panelTitle(panel),
                    opacity = opacity,
                    reorderEnabled = !reorderLocked,
                    isDragging = isDragging,
                    dragOffsetPx = if (isDragging) dragOffsetX else 0f,
                    onDragStart = {
                        draggingIndex = index
                        dragOffsetX = 0f
                    },
                    onDragDelta = { delta -> dragOffsetX += delta },
                    onDragEnd = {
                        val thresholdPx = with(density) { 56.dp.toPx() }
                        val direction = when {
                            dragOffsetX > thresholdPx -> 1
                            dragOffsetX < -thresholdPx -> -1
                            else -> 0
                        }
                        if (direction != 0 && draggingIndex >= 0) {
                            persistOrder(GlassPanelOrder.swapWithNeighbor(order, draggingIndex, direction))
                        }
                        draggingIndex = -1
                        dragOffsetX = 0f
                    },
                    headerAction = if (panel == GlassPanel.TRACKPAD) null else {
                        {
                            GlassToolbarChip(
                                label = when (kbLayout) {
                                    GlassKbLayout.CLASSIC -> "⌨ classic"
                                    GlassKbLayout.SPLIT_THUMB -> "⌨ split"
                                    GlassKbLayout.SPLIT_MIRRORED -> "⌨ mirrored"
                                    GlassKbLayout.SPLIT70 -> "⌨ split70"
                                },
                                onClick = { toggleKbLayout() }
                            )
                        }
                    },
                    modifier = Modifier.weight(weight).fillMaxHeight()
                ) {
                    when (panel) {
                        GlassPanel.LEFT_KEYBOARD -> GlassKeyPanel(
                            side = GlassPanel.LEFT_KEYBOARD,
                            layout = kbLayout,
                            opacity = opacity,
                            sticky = sticky,
                            stickyTick = stickyTick,
                            page = page,
                            onPageCycle = {},
                            onCharKey = { ch -> dispatchSticky(sticky.pressChar(ch)) },
                            onSpecialKey = { scan -> dispatchSticky(sticky.pressKey(scan)) },
                            onStickyKey = { mod -> dispatchSticky(sticky.tapModifier(mod)) },
                            modifier = Modifier.weight(1f)
                        )
                        GlassPanel.RIGHT_KEYBOARD -> GlassKeyPanel(
                            side = GlassPanel.RIGHT_KEYBOARD,
                            layout = kbLayout,
                            opacity = opacity,
                            sticky = sticky,
                            stickyTick = stickyTick,
                            page = page,
                            onPageCycle = { page = page.next() },
                            onCharKey = { ch -> dispatchSticky(sticky.pressChar(ch)) },
                            onSpecialKey = { scan -> dispatchSticky(sticky.pressKey(scan)) },
                            onStickyKey = { mod -> dispatchSticky(sticky.tapModifier(mod)) },
                            modifier = Modifier.weight(1f)
                        )
                        GlassPanel.TRACKPAD -> GlassTrackpadPanel(
                            serverManager = serverManager,
                            model = model,
                            opacity = opacity,
                            onOpacityChange = { setOpacity(it) },
                            outsideMode = outsideMode,
                            onOutsideModeCycle = { cycleOutsideMode() },
                            reorderLocked = reorderLocked,
                            onReorderLockToggle = { reorderLocked = !reorderLocked },
                            onCollapseToBar = { collapse = GlassCollapse.MINI_BAR },
                            onCollapseToPill = { collapse = GlassCollapse.EDGE_PILL },
                            onDismiss = onDismiss,
                            modifier = Modifier.weight(1f)
                        )
                    }
                }
            }
        }

        GlassCollapse.MINI_BAR -> {
            val heldButton = remember { mutableStateOf<Int?>(null) }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(64.dp)
                    .padding(horizontal = 10.dp, vertical = 6.dp)
                    .then(Modifier.glassPanel(opacity))
                    .padding(6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                GlassToolbarChip("⤴", onClick = { collapse = GlassCollapse.EXPANDED })
                GlassTrackpadArea(
                    serverManager = serverManager,
                    model = model,
                    heldButton = heldButton,
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxHeight()
                        .clip(RoundedCornerShape(10.dp))
                        .background(Color.White.copy(alpha = 0.05f))
                )
                GlassMouseButton(
                    label = "L",
                    buttonCode = 272,
                    serverManager = serverManager,
                    heldButton = heldButton,
                    modifier = Modifier.width(52.dp).fillMaxHeight()
                )
                GlassMouseButton(
                    label = "R",
                    buttonCode = 273,
                    serverManager = serverManager,
                    heldButton = heldButton,
                    modifier = Modifier.width(52.dp).fillMaxHeight()
                )
            }
        }

        GlassCollapse.EDGE_PILL -> Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(12.dp),
            horizontalArrangement = Arrangement.Center
        ) {
            GlassToolbarChip(
                label = "⌨ glass keyboard — tap to open",
                onClick = { collapse = GlassCollapse.EXPANDED }
            )
        }
    }
}

/**
 * One reorderable panel: glass shell + grip handle header + content slot.
 * Dragging the grip (when [reorderEnabled]) reports horizontal deltas so the
 * overlay can swap the panel with its neighbor on release.
 */
@Composable
private fun PanelShell(
    title: String,
    opacity: Float,
    reorderEnabled: Boolean,
    isDragging: Boolean,
    dragOffsetPx: Float,
    onDragStart: () -> Unit,
    onDragDelta: (Float) -> Unit,
    onDragEnd: () -> Unit,
    headerAction: (@Composable () -> Unit)? = null,
    modifier: Modifier = Modifier,
    content: @Composable ColumnScope.() -> Unit
) {
    Column(
        modifier = modifier
            .graphicsLayer { translationX = if (isDragging) dragOffsetPx else 0f }
            .then(Modifier.glassPanel(opacity))
            .padding(8.dp)
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 4.dp, vertical = 2.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(
                "⠿",
                fontSize = 13.sp,
                fontFamily = FontFamily.Monospace,
                color = Color.White.copy(
                    alpha = if (reorderEnabled) 0.6f else 0.22f
                ),
                modifier = Modifier.pointerInput(reorderEnabled) {
                    if (!reorderEnabled) return@pointerInput
                    detectDragGestures(
                        onDragStart = { onDragStart() },
                        onDrag = { change, dragAmount ->
                            change.consume()
                            onDragDelta(dragAmount.x)
                        },
                        onDragEnd = { onDragEnd() },
                        onDragCancel = { onDragEnd() }
                    )
                }
            )
            Spacer(Modifier.width(6.dp))
            Text(
                title,
                fontSize = 10.sp,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.SemiBold,
                color = Color.White.copy(alpha = 0.45f)
            )
            if (headerAction != null) {
                Spacer(Modifier.weight(1f))
                headerAction()
            }
        }
        content()
    }
}
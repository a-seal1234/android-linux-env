package com.alw.workstation.ui.session

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt
import androidx.compose.ui.viewinterop.AndroidView
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.window.Popup
import androidx.compose.ui.window.PopupProperties
import com.alw.workstation.bridge.wayland.InputDispatcher
import com.alw.workstation.bridge.wayland.WaylandServerManager
import com.alw.workstation.bridge.wayland.WaylandSurfaceView
import com.alw.workstation.bridge.wayland.input.GestureAction
import com.alw.workstation.bridge.wayland.input.SessionInputBus
import com.alw.workstation.bridge.wayland.input.TouchMode
import com.alw.workstation.ui.dashboard.DashboardViewModel
import com.alw.workstation.ui.session.glass.GlassKeyboardOverlay
import com.alw.workstation.ui.session.glass.GlassKeyEvent
import com.alw.workstation.ui.session.glass.StickyModifiers

@Composable
fun SessionSurfaceScreen(
    dashboardViewModel: DashboardViewModel,
    serverManager: WaylandServerManager,
    inputDispatcher: InputDispatcher,
    onStopSession: () -> Unit,
    onCloseAllSessions: () -> Unit = {
        dashboardViewModel.closeAllSessions()
        onStopSession()
    }
) {
    val state by dashboardViewModel.uiState.collectAsState()
    val scope = androidx.compose.runtime.rememberCoroutineScope()
    val hostWindow = (LocalView.current.context as? android.app.Activity)?.window

    // TASK-035 immersive mode: the guest desktop owns the whole panel while a
    // session is on screen. Transient bars come back on a swipe and are hidden
    // again, never leaving a stale inset behind on exit.
    DisposableEffect(Unit) {
        val window = hostWindow
        val controller = window?.let {
            androidx.core.view.WindowInsetsControllerCompat(it, it.decorView)
        }
        if (window != null) {
            androidx.core.view.WindowCompat.setDecorFitsSystemWindows(window, false)
            controller?.apply {
                systemBarsBehavior =
                    androidx.core.view.WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                hide(androidx.core.view.WindowInsetsCompat.Type.systemBars())
            }
        }
        onDispose {
            controller?.show(androidx.core.view.WindowInsetsCompat.Type.systemBars())
            window?.let { androidx.core.view.WindowCompat.setDecorFitsSystemWindows(it, true) }
        }
    }

    val context = LocalView.current.context
    val hudPrefs = remember(context) {
        context.getSharedPreferences("alw_hud_prefs", android.content.Context.MODE_PRIVATE)
    }

    // TASK-031: Bi-directional Android ClipboardManager <-> Wayland wl_data_device sync
    // TASK-064: the sync state machine lives in ClipboardSyncController — per-direction
    // dedupe + verified guest->Android writes — so a copy landing while the app is
    // backgrounded is retried instead of silently lost ("clipboard lost when switching
    // apps"). Focus gain / resume force re-push the host clipboard to the guest.
    val view = LocalView.current
    val lifecycleOwner = androidx.lifecycle.compose.LocalLifecycleOwner.current
    val clipboardSync = remember(context, serverManager, view) {
        val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as? android.content.ClipboardManager
        ClipboardSyncController(
            readHostClipboard = {
                runCatching {
                    cm?.primaryClip?.takeIf { it.itemCount > 0 }
                        ?.getItemAt(0)?.coerceToText(context)?.toString()
                }.getOrNull()
            },
            writeHostClipboard = { text ->
                runCatching {
                    cm?.setPrimaryClip(android.content.ClipData.newPlainText("ALW", text))
                    // Read-back verification: on Android 10+ setPrimaryClip fails
                    // silently (no exception) when the app lacks window focus, so the
                    // write only counts as synced when it actually landed.
                    cm?.primaryClip?.takeIf { it.itemCount > 0 }
                        ?.getItemAt(0)?.coerceToText(context)?.toString() == text
                }.getOrDefault(false)
            },
            pushToGuest = { text -> serverManager.setHostClipboardText(text) },
            hasWindowFocus = { view.hasWindowFocus() },
        )
    }
    DisposableEffect(context, serverManager, view, lifecycleOwner, clipboardSync) {
        val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as? android.content.ClipboardManager
        val listener = android.content.ClipboardManager.OnPrimaryClipChangedListener {
            clipboardSync.onHostClipboardChanged()
        }
        val focusListener = android.view.ViewTreeObserver.OnWindowFocusChangeListener { focused ->
            if (focused) {
                clipboardSync.onWindowFocusGained()
            }
        }
        val lifecycleObserver = androidx.lifecycle.LifecycleEventObserver { _, event ->
            if (event == androidx.lifecycle.Lifecycle.Event.ON_RESUME) {
                // Resume behaves like focus acquisition: force re-establish the host
                // clipboard on the guest side (the controller skips it while a guest
                // copy is pending — the guest action is the fresher one).
                view.post { clipboardSync.onWindowFocusGained() }
            }
        }
        clipboardSync.onHostClipboardChanged()
        cm?.addPrimaryClipChangedListener(listener)
        view.viewTreeObserver.addOnWindowFocusChangeListener(focusListener)
        lifecycleOwner.lifecycle.addObserver(lifecycleObserver)
        onDispose {
            cm?.removePrimaryClipChangedListener(listener)
            view.viewTreeObserver.removeOnWindowFocusChangeListener(focusListener)
            lifecycleOwner.lifecycle.removeObserver(lifecycleObserver)
        }
    }
    androidx.compose.runtime.LaunchedEffect(context, serverManager, clipboardSync) {
        while (true) {
            val guestText = serverManager.pollGuestClipboardText()
            clipboardSync.onGuestClipboardPolled(guestText)
            kotlinx.coroutines.delay(400)
        }
    }
    var containerSize by remember { mutableStateOf(IntSize.Zero) }
    var pillSize by remember { mutableStateOf(IntSize.Zero) }
    var pillOffsetX by remember { mutableFloatStateOf(hudPrefs.getFloat("pill_offset_x", 0f)) }
    var pillOffsetY by remember { mutableFloatStateOf(hudPrefs.getFloat("pill_offset_y", 0f)) }

    // --- TASK-062: glass keyboard overlay + sticky modifiers -----------------
    val sticky = remember { StickyModifiers() }
    var overlayVisible by remember { mutableStateOf(false) }
    // Single recompose trigger for every sticky-latch visual (pill CTRL
    // highlight + overlay sticky keys share one controller).
    var stickyTick by remember { mutableIntStateOf(0) }

    fun dispatchStickyEvents(events: List<GlassKeyEvent>) {
        if (events.isEmpty()) return
        events.forEach { serverManager.sendKey(it.scanCode, it.isDown, it.metaState) }
        stickyTick++
    }

    // 4-finger tap (TOGGLE_KEYBOARD) opens/folds the 3-panel overlay. Consuming
    // the action here replaces the default Meta+K guest-OSK chord.
    LaunchedEffect(inputDispatcher) {
        inputDispatcher.onGestureAction = { action ->
            if (action == GestureAction.TOGGLE_KEYBOARD) {
                overlayVisible = !overlayVisible
                true
            } else {
                false
            }
        }
    }
    DisposableEffect(inputDispatcher) {
        onDispose { inputDispatcher.onGestureAction = null }
    }

    // Fold hides the overlay: release every sticky latch on the wire first so no
    // synthetic modifier can linger in the guest.
    LaunchedEffect(overlayVisible) {
        if (!overlayVisible) {
            dispatchStickyEvents(sticky.releaseAll())
            sticky.reset()
        }
    }

    // Session focus loss (notification shade, HyperOS key stealing, ...) clears
    // native modifiers via WaylandSurfaceView; keep the synthetic latches in
    // lockstep through the SessionInputBus hook.
    DisposableEffect(sticky, serverManager) {
        SessionInputBus.onSessionFocusLost = {
            dispatchStickyEvents(sticky.releaseAll())
            sticky.reset()
        }
        onDispose {
            SessionInputBus.onSessionFocusLost = null
            dispatchStickyEvents(sticky.releaseAll())
            sticky.reset()
        }
    }

    fun clampOffsets(x: Float, y: Float, container: IntSize, pill: IntSize): Pair<Float, Float> {
        val minX = -((container.width - pill.width).coerceAtLeast(0)).toFloat()
        val maxY = ((container.height - pill.height).coerceAtLeast(0)).toFloat()
        return x.coerceIn(minX, 0f) to y.coerceIn(0f, maxY)
    }

    fun persistOffsets(x: Float, y: Float) {
        hudPrefs.edit()
            .putFloat("pill_offset_x", x)
            .putFloat("pill_offset_y", y)
            .apply()
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .onSizeChanged { newSize ->
                containerSize = newSize
                val (cx, cy) = clampOffsets(pillOffsetX, pillOffsetY, newSize, pillSize)
                pillOffsetX = cx
                pillOffsetY = cy
            }
    ) {
        // Native Embedded Wayland SurfaceView
        AndroidView(
            modifier = Modifier.fillMaxSize(),
            factory = { context ->
                WaylandSurfaceView(context).apply {
                    this.serverManager = serverManager
                    this.inputDispatcher = inputDispatcher
                    this.inputProfile = state.inputProfile
                    this.applyForcedRefreshRate(
                        state.activeProfile?.display?.refreshRateHz?.toFloat() ?: 0f
                    )
                    // Hide the bars as soon as the surface's window exists too; the
                    // activity-level effect above can run before the window is attached.
                    this.viewTreeObserver.addOnWindowFocusChangeListener { focused ->
                        if (focused) {
                            (context as? android.app.Activity)?.window?.let { w ->
                                androidx.core.view.WindowInsetsControllerCompat(w, w.decorView)
                                    .hide(androidx.core.view.WindowInsetsCompat.Type.systemBars())
                            }
                        }
                    }
                }
            },
            update = { surfaceView ->
                if (surfaceView.inputProfile != state.inputProfile) {
                    surfaceView.inputProfile = state.inputProfile
                }
            }
        )

        // Render scale presets; the session starts at native 1.0x.
        val renderScales = remember { listOf(0.5f, 0.75f, 0.85f, 1.0f) }
        var renderScaleIndex by remember { mutableIntStateOf(renderScales.lastIndex) }
        var touchMode by remember { mutableStateOf(inputDispatcher.touchMode) }
        val context = androidx.compose.ui.platform.LocalContext.current

        // TASK-062: outside-area touch mode (TRACKPAD / IGNORE / DIRECT_TOUCH) —
        // the user's persisted choice wins over the gestures.json default.
        fun setOutsideMode(mode: TouchMode) {
            touchMode = mode
            inputDispatcher.touchMode = mode
            runCatching {
                hudPrefs.edit().putString("outside_touch_mode", mode.name).apply()
            }
        }

        androidx.compose.runtime.LaunchedEffect(state.activeProfile?.id) {
            val gestureFile = java.io.File(
                context.filesDir,
                "rootfs/archlinux-default/home/alw/.config/alw/gestures.json"
            )
            if (gestureFile.isFile) {
                val cfg = com.alw.workstation.bridge.wayland.input.GestureConfig.loadFromFile(gestureFile)
                inputDispatcher.configureGestures(cfg)
                touchMode = cfg.defaultMode
            }
            hudPrefs.getString("outside_touch_mode", null)?.let { saved ->
                runCatching { TouchMode.valueOf(saved) }.getOrNull()?.let { mode ->
                    touchMode = mode
                    inputDispatcher.touchMode = mode
                }
            }
        }

        // Collapsible Floating Control Pill Overlay (hosted in Popup to float above SurfaceView)
        Popup(
            alignment = Alignment.TopEnd,
            offset = IntOffset(pillOffsetX.roundToInt(), pillOffsetY.roundToInt()),
            properties = PopupProperties(focusable = false)
        ) {
            FloatingControlPill(
                inputProfile = state.inputProfile,
                audioStatus = state.audioStatus,
                sessionState = state.sessionState,
                onSwitchInputProfile = { newProfile ->
                    dashboardViewModel.switchInputProfile(newProfile)
                },
                onSetVolume = { vol ->
                    dashboardViewModel.audioBridgeManager.setVolume(vol)
                },
                onReloadHyprland = {
                    dashboardViewModel.sendHyprlandIpc("reload", scope)
                },
                onRegenerateDotfiles = {
                    dashboardViewModel.regenerateDefaultDotfiles(scope)
                },
                onToggleSafeMode = {
                    dashboardViewModel.triggerSafeMode()
                },
                onStopSession = {
                    dashboardViewModel.stopSession()
                    onStopSession()
                },
                onCloseAllSessions = {
                    onCloseAllSessions()
                },
                renderScale = renderScales[renderScaleIndex],
                onCycleRenderScale = {
                    renderScaleIndex = (renderScaleIndex + 1) % renderScales.size
                    serverManager.setRenderScale(renderScales[renderScaleIndex])
                },
                ctrlLatched = remember(stickyTick) { sticky.isHeld(StickyModifiers.MOD_CTRL) },
                onToggleCtrl = {
                    // TASK-062: shared sticky controller — the pill keeps a simple
                    // 2-state toggle (latch / release), the glass keyboard overlay
                    // exposes the full latch semantics (double-tap lock).
                    val events = if (sticky.isHeld(StickyModifiers.MOD_CTRL)) {
                        sticky.releaseModifier(StickyModifiers.MOD_CTRL)
                    } else {
                        sticky.tapModifier(StickyModifiers.MOD_CTRL)
                    }
                    dispatchStickyEvents(events)
                },
                touchMode = touchMode,
                onSwitchTouchMode = { mode ->
                    setOutsideMode(mode)
                },
                onToggleKeyboard = {
                    overlayVisible = !overlayVisible
                },
                onDrag = { delta ->
                    val (cx, cy) = clampOffsets(
                        pillOffsetX + delta.x,
                        pillOffsetY + delta.y,
                        containerSize,
                        pillSize
                    )
                    pillOffsetX = cx
                    pillOffsetY = cy
                    persistOffsets(cx, cy)
                },
                modifier = Modifier
                    .padding(16.dp)
                    .onSizeChanged { newSize ->
                        pillSize = newSize
                        val (cx, cy) = clampOffsets(pillOffsetX, pillOffsetY, containerSize, newSize)
                        pillOffsetX = cx
                        pillOffsetY = cy
                    }
            )
        }

        // TASK-062: Liquid Glass 3-panel overlay — same Popup window pattern as the
        // control pill so it floats above the punch-through SurfaceView; touches
        // inside the popup never reach the guest surface.
        if (overlayVisible) {
            Popup(
                alignment = Alignment.BottomCenter,
                properties = PopupProperties(focusable = false)
            ) {
                GlassKeyboardOverlay(
                    serverManager = serverManager,
                    sticky = sticky,
                    scaleDivisor = state.activeProfile?.display?.scaleFactor ?: 1.0f,
                    hudPrefs = hudPrefs,
                    outsideMode = touchMode,
                    onOutsideModeChange = { mode -> setOutsideMode(mode) },
                    onDismiss = { overlayVisible = false }
                )
            }
        }
    }
}

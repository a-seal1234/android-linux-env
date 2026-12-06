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
import com.alw.workstation.bridge.wayland.input.TouchMode
import com.alw.workstation.ui.dashboard.DashboardViewModel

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
    val view = LocalView.current
    val lifecycleOwner = androidx.lifecycle.compose.LocalLifecycleOwner.current
    val lastSyncedClipboard = remember { arrayOf<String?>(null) }
    val pushAndroidToWayland = remember(context, serverManager) {
        {
            runCatching {
                val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as? android.content.ClipboardManager
                val text = cm?.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(context)?.toString()
                if (!text.isNullOrEmpty() && text != lastSyncedClipboard[0]) {
                    lastSyncedClipboard[0] = text
                    serverManager.setHostClipboardText(text)
                }
            }
        }
    }
    DisposableEffect(context, serverManager, view, lifecycleOwner) {
        val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as? android.content.ClipboardManager
        val listener = android.content.ClipboardManager.OnPrimaryClipChangedListener {
            pushAndroidToWayland()
        }
        val focusListener = android.view.ViewTreeObserver.OnWindowFocusChangeListener { focused ->
            if (focused) {
                pushAndroidToWayland()
            }
        }
        val lifecycleObserver = androidx.lifecycle.LifecycleEventObserver { _, event ->
            if (event == androidx.lifecycle.Lifecycle.Event.ON_RESUME) {
                view.post { pushAndroidToWayland() }
            }
        }
        pushAndroidToWayland()
        cm?.addPrimaryClipChangedListener(listener)
        view.viewTreeObserver.addOnWindowFocusChangeListener(focusListener)
        lifecycleOwner.lifecycle.addObserver(lifecycleObserver)
        onDispose {
            cm?.removePrimaryClipChangedListener(listener)
            view.viewTreeObserver.removeOnWindowFocusChangeListener(focusListener)
            lifecycleOwner.lifecycle.removeObserver(lifecycleObserver)
        }
    }
    androidx.compose.runtime.LaunchedEffect(context, serverManager) {
        val cm = context.getSystemService(android.content.Context.CLIPBOARD_SERVICE) as? android.content.ClipboardManager
        while (true) {
            val guestText = serverManager.pollGuestClipboardText()
            if (!guestText.isNullOrEmpty() && guestText != lastSyncedClipboard[0]) {
                lastSyncedClipboard[0] = guestText
                runCatching {
                    cm?.setPrimaryClip(android.content.ClipData.newPlainText("ALW", guestText))
                }
            }
            kotlinx.coroutines.delay(400)
        }
    }
    var containerSize by remember { mutableStateOf(IntSize.Zero) }
    var pillSize by remember { mutableStateOf(IntSize.Zero) }
    var pillOffsetX by remember { mutableFloatStateOf(hudPrefs.getFloat("pill_offset_x", 0f)) }
    var pillOffsetY by remember { mutableFloatStateOf(hudPrefs.getFloat("pill_offset_y", 0f)) }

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

        var ctrlLatched by remember { mutableStateOf(false) }
        // Render scale presets; the session starts at native 1.0x.
        val renderScales = remember { listOf(0.5f, 0.75f, 0.85f, 1.0f) }
        var renderScaleIndex by remember { mutableIntStateOf(renderScales.lastIndex) }
        var touchMode by remember { mutableStateOf(inputDispatcher.touchMode) }
        val context = androidx.compose.ui.platform.LocalContext.current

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
                ctrlLatched = ctrlLatched,
                onToggleCtrl = {
                    ctrlLatched = !ctrlLatched
                    // KEY_LEFTCTRL (29) with META_CTRL_ON when latched.
                    serverManager.sendKey(29, ctrlLatched, if (ctrlLatched) 0x1000 else 0)
                },
                touchMode = touchMode,
                onSwitchTouchMode = { mode ->
                    touchMode = mode
                    inputDispatcher.touchMode = mode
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
    }
}

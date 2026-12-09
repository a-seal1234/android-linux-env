package com.alw.workstation.bridge.wayland.input

import org.json.JSONObject
import java.io.File

/**
 * Linux-editable gesture configuration (typically `~/.config/alw/gestures.json`).
 * Allows tuning thresholds, default touch mode, and custom key-chord bindings per gesture
 * without rebuilding the Android APK.
 */
data class GestureConfig(
    val defaultMode: TouchMode = TouchMode.DIRECT_TOUCH,
    val tapSlopPx: Float = 18f,
    val multiFingerTapSlopPx: Float = 55f,
    val swipeThresholdPx: Float = 90f,
    val longPressMs: Long = 400L,
    val scrollMultiplier: Float = 0.08f,
    val bindings: Map<GestureAction, String> = emptyMap()
) {
    companion object {
        fun loadFromFile(file: File): GestureConfig {
            if (!file.isFile || !file.canRead()) return GestureConfig()
            return runCatching {
                val json = JSONObject(file.readText())
                val mode = when (json.optString("mode", "").uppercase()) {
                    "TRACKPAD" -> TouchMode.TRACKPAD
                    "IGNORE" -> TouchMode.IGNORE // TASK-062 palm guard
                    "DIRECT_TOUCH" -> TouchMode.DIRECT_TOUCH
                    else -> TouchMode.DIRECT_TOUCH
                }
                val bindingsObj = json.optJSONObject("bindings")
                val parsedBindings = mutableMapOf<GestureAction, String>()
                if (bindingsObj != null) {
                    val keyMap = mapOf(
                        "3_swipe_left" to GestureAction.WORKSPACE_NEXT,
                        "3_swipe_right" to GestureAction.WORKSPACE_PREV,
                        "3_swipe_up" to GestureAction.APP_LAUNCHER,
                        "3_swipe_down" to GestureAction.CLOSE_WINDOW,
                        "4_tap" to GestureAction.TOGGLE_KEYBOARD,
                        "4_swipe_down" to GestureAction.OPEN_TERMINAL
                    )
                    for ((jsonKey, action) in keyMap) {
                        val chord = bindingsObj.optString(jsonKey, "").trim()
                        if (chord.isNotEmpty()) {
                            parsedBindings[action] = chord
                        }
                    }
                }
                GestureConfig(
                    defaultMode = mode,
                    tapSlopPx = json.optDouble("tapSlopPx", 18.0).toFloat(),
                    multiFingerTapSlopPx = json.optDouble("multiFingerTapSlopPx", 55.0).toFloat(),
                    swipeThresholdPx = json.optDouble("swipeThresholdPx", 90.0).toFloat(),
                    longPressMs = json.optLong("longPressMs", 400L),
                    scrollMultiplier = json.optDouble("scrollMultiplier", 0.08).toFloat(),
                    bindings = parsedBindings
                )
            }.getOrDefault(GestureConfig())
        }
    }
}

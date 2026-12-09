package com.alw.workstation.ui.session.glass

/**
 * TASK-062: panel identity + reorder logic for the 3-panel glass overlay.
 *
 * Panels sit in a bottom row; the user drags a panel's grip handle (when
 * reorder is unlocked) left/right to swap it with the neighbor. Neighbor swaps
 * reach every permutation, including the three orders called out in the task:
 * `[L|T|R] ↔ [L|R|T] ↔ [T|L|R]`.
 *
 * Pure Kotlin — persistence helpers deal with plain strings so they are
 * unit-testable without Android; the SharedPreferences glue lives in
 * `SessionSurfaceScreen`/`GlassKeyboardOverlay`.
 */
enum class GlassPanel { LEFT_KEYBOARD, TRACKPAD, RIGHT_KEYBOARD }

object GlassPanelOrder {

    val DEFAULT: List<GlassPanel> = listOf(
        GlassPanel.LEFT_KEYBOARD,
        GlassPanel.TRACKPAD,
        GlassPanel.RIGHT_KEYBOARD
    )

    /** Comma-separated names, e.g. `"LEFT_KEYBOARD,TRACKPAD,RIGHT_KEYBOARD"`. */
    fun serialize(order: List<GlassPanel>): String = order.joinToString(",") { it.name }

    /**
     * Parse a persisted order. Falls back to [DEFAULT] when the string is null,
     * empty, malformed, or does not contain each panel exactly once.
     */
    fun deserialize(raw: String?): List<GlassPanel> {
        if (raw.isNullOrBlank()) return DEFAULT
        val parts = raw.split(",").mapNotNull { name ->
            runCatching { GlassPanel.valueOf(name.trim()) }.getOrNull()
        }
        if (parts.size != GlassPanel.entries.size) return DEFAULT
        if (parts.toSet().size != GlassPanel.entries.size) return DEFAULT
        return parts
    }

    /**
     * Swap the panel at [index] with its neighbor in [direction]
     * (-1 = left, +1 = right). Returns the same instance when the swap is
     * impossible (edge panel or zero direction).
     */
    fun swapWithNeighbor(order: List<GlassPanel>, index: Int, direction: Int): List<GlassPanel> {
        if (direction == 0 || index !in order.indices) return order
        val target = index + if (direction < 0) -1 else 1
        if (target !in order.indices) return order
        val out = order.toMutableList()
        val moved = out[index]
        out[index] = out[target]
        out[target] = moved
        return out
    }
}
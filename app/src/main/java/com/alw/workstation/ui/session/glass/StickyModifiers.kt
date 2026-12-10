package com.alw.workstation.ui.session.glass

/**
 * TASK-062: one key event to dispatch through
 * [com.alw.workstation.bridge.wayland.WaylandServerManager.sendKey].
 */
data class GlassKeyEvent(val scanCode: Int, val isDown: Boolean, val metaState: Int)

/**
 * TASK-062: sticky-modifier state machine for the glass keyboard overlay.
 *
 * Goal: make Hyprland shortcuts (`Super+Return`, `Super+Q`, `Super+1..9`, …)
 * fire from touch. Semantics per modifier (Super 125 / Ctrl 29 / Alt 56 /
 * Shift 42):
 *
 * - tap 1 (RELEASED → PENDING): emit the modifier key-down; it is
 *   **auto-released after the next key press** (single latch).
 * - tap 2 while PENDING (→ LOCKED): stays held — double-tap to lock.
 * - tap while LOCKED (→ RELEASED): emit the modifier key-up.
 *
 * Wire-format contract with the native bridge (`wayland_input.cpp
 * sendKeyEvent`): the C++ side tracks physical modifier bits from scancodes and
 * re-syncs Shift/Ctrl/Alt against the `metaState` carried by every
 * non-modifier key — a synthetic key sent with `metaState=0` would CLEAR the
 * tracked bits. Therefore every target key event carries the FULL held-modifier
 * metaState, and modifier key-up events always travel with `metaState=0`
 * (physical tracking is authoritative for the remaining bits), matching the
 * existing CTRL-latch precedent in `SessionSurfaceScreen`/`FloatingControlPill`.
 *
 * Meta bit values mirror `android.view.KeyEvent.META_*` (inlined as literals so
 * this class stays pure-Kotlin/JVM-testable); they are exactly the bits
 * `modsFromMetaState()` in `wayland_input.cpp` decodes.
 *
 * Pure Kotlin — no Android imports.
 */
class StickyModifiers {

    enum class Latch { RELEASED, PENDING, LOCKED }

    companion object {
        const val MOD_SUPER = 125 // KEY_LEFTMETA
        const val MOD_CTRL = 29   // KEY_LEFTCTRL
        const val MOD_ALT = 56    // KEY_LEFTALT
        const val MOD_SHIFT = 42  // KEY_LEFTSHIFT

        /** All sticky-eligible modifiers, in canonical UI order. */
        val MODIFIERS = intArrayOf(MOD_SUPER, MOD_CTRL, MOD_ALT, MOD_SHIFT)

        // android.view.KeyEvent meta bits (values inlined; see class doc).
        const val META_SHIFT = 0x1
        const val META_ALT = 0x2
        const val META_CTRL = 0x1000
        const val META_SUPER = 0x10000
    }

    private val latches = mutableMapOf<Int, Latch>()
    /** Latch order, oldest first — releases run LIFO like the chord dispatcher. */
    private val latchOrder = mutableListOf<Int>()

    fun latchState(mod: Int): Latch = latches[mod] ?: Latch.RELEASED

    fun isHeld(mod: Int): Boolean = latchState(mod) != Latch.RELEASED

    fun heldModifiers(): Set<Int> = latches.filterValues { it != Latch.RELEASED }.keys

    /**
     * Tap a sticky modifier key. Returns the wire events to dispatch
     * (empty when the tap only changes PENDING → LOCKED, since the modifier
     * is already held on the wire).
     */
    fun tapModifier(mod: Int): List<GlassKeyEvent> = when (latchState(mod)) {
        Latch.RELEASED -> {
            latches[mod] = Latch.PENDING
            latchOrder.add(mod)
            listOf(GlassKeyEvent(mod, true, metaBits(heldModifiers())))
        }
        Latch.PENDING -> {
            latches[mod] = Latch.LOCKED
            emptyList()
        }
        Latch.LOCKED -> {
            latches[mod] = Latch.RELEASED
            latchOrder.remove(mod)
            listOf(GlassKeyEvent(mod, false, 0))
        }
    }

    /**
     * Force-release one modifier (simple-toggle UIs, e.g. the control pill's
     * CTRL latch). No-op with an empty event list when not held.
     */
    fun releaseModifier(mod: Int): List<GlassKeyEvent> {
        if (!isHeld(mod)) return emptyList()
        latches[mod] = Latch.RELEASED
        latchOrder.remove(mod)
        return listOf(GlassKeyEvent(mod, false, 0))
    }

    /**
     * Press a non-modifier key: down+up carrying the full held-modifier
     * metaState, then auto-release every PENDING latch (LIFO). LOCKED latches
     * persist for the next stroke.
     */
    fun pressKey(scanCode: Int): List<GlassKeyEvent> {
        val meta = metaBits(heldModifiers())
        val events = mutableListOf(
            GlassKeyEvent(scanCode, true, meta),
            GlassKeyEvent(scanCode, false, meta)
        )
        events.addAll(releasePendingLatches())
        return events
    }

    /**
     * Press a key whose character requires Shift (upper case / symbols).
     *
     * - Shift already held (sticky): same as [pressKey] — the guest xkb applies
     *   the shift from the metaState, and a PENDING Shift auto-releases after.
     * - Shift not held: wrap the stroke in a temporary Shift down/up chord so
     *   the guest still sees a genuine Shift stroke.
     */
    fun pressShiftedKey(scanCode: Int): List<GlassKeyEvent> {
        if (isHeld(MOD_SHIFT)) return pressKey(scanCode)
        // TASK-065 chord integrity: when a non-Shift modifier is latched, the
        // temporary Shift wrap would turn Ctrl+C into Ctrl+Shift+C (the copy
        // chord) instead of the intended Ctrl+C. Dispatch the base scan with
        // the held modifiers only; an explicit Shift+Ctrl double-latch still
        // produces the shifted chord via the isHeld(MOD_SHIFT) path above.
        if (heldModifiers().any { it != MOD_SHIFT }) return pressKey(scanCode)
        val meta = metaBits(heldModifiers() + MOD_SHIFT)
        val events = mutableListOf(
            GlassKeyEvent(MOD_SHIFT, true, meta),
            GlassKeyEvent(scanCode, true, meta),
            GlassKeyEvent(scanCode, false, meta),
            GlassKeyEvent(MOD_SHIFT, false, 0)
        )
        events.addAll(releasePendingLatches())
        return events
    }

    /**
     * Press a character through [GlassKeymap] (shift-aware). Returns an empty
     * list for unmapped characters.
     *
     * TASK-066: a letter tap types **lower case** unless Shift is actually
     * held (latched or locked) — the panel passes the upper-case glyph as the
     * visual key label, so the case decision lives here, not in the layout.
     * Non-letter shifted characters (`!`, `@`, `#`, …) still wrap a temporary
     * Shift stroke when Shift is not held.
     */
    fun pressChar(ch: Char): List<GlassKeyEvent> {
        val def = GlassKeymap.keyFor(ch) ?: return emptyList()
        val shifted = if (ch.isLetter() && !isHeld(MOD_SHIFT)) false else def.requiresShift
        return if (shifted) pressShiftedKey(def.scanCode) else pressKey(def.scanCode)
    }

    /**
     * Release every held latch (LIFO key-ups). Used on overlay hide/show and on
     * session focus loss (wired via `SessionInputBus.onSessionFocusLost`) so no
     * synthetic modifier survives a focus transition alongside the native
     * `clearKeyboardModifiers()` hygiene pass.
     */
    fun releaseAll(): List<GlassKeyEvent> {
        val events = latchOrder.reversed().map { GlassKeyEvent(it, false, 0) }
        latches.clear()
        latchOrder.clear()
        return events
    }

    /** Drop all state without emitting events (fresh start after a release). */
    fun reset() {
        latches.clear()
        latchOrder.clear()
    }

    private fun releasePendingLatches(): List<GlassKeyEvent> {
        val pending = latchOrder.filter { latchState(it) == Latch.PENDING }.reversed()
        if (pending.isEmpty()) return emptyList()
        val events = pending.map { GlassKeyEvent(it, false, 0) }
        pending.forEach {
            latches[it] = Latch.RELEASED
            latchOrder.remove(it)
        }
        return events
    }

    private fun metaBits(mods: Collection<Int>): Int {
        var bits = 0
        if (MOD_SHIFT in mods) bits = bits or META_SHIFT
        if (MOD_ALT in mods) bits = bits or META_ALT
        if (MOD_CTRL in mods) bits = bits or META_CTRL
        if (MOD_SUPER in mods) bits = bits or META_SUPER
        return bits
    }
}
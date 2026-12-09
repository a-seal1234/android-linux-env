package com.alw.workstation.ui.session.glass

/**
 * TASK-062: character → Linux evdev scancode mapping for the glass keyboard
 * overlay, matching the bridge's fixed US xkb keymap
 * (`xkb_symbols { include "pc+us+inet(evdev)" }` — see
 * `wayland_server.cpp createXkbKeymapFd()`).
 *
 * The guest resolves keysyms through xkbcommon, so the host only ever emits
 * evdev codes ([WaylandServerManager.sendKey] → `wl_keyboard.key`) plus the
 * modifier metaState. Shifted characters therefore carry the *base* scancode
 * with [KeyDef.requiresShift] = true — [StickyModifiers] wraps them in a real
 * Shift stroke (or relies on a latched Shift) instead of inventing scancodes.
 *
 * Pure Kotlin (no Android imports) so it is fully unit-testable on the JVM.
 */
object GlassKeymap {

    /** One physical key: its evdev scancode and whether Shift modifies it. */
    data class KeyDef(val scanCode: Int, val requiresShift: Boolean)

    // --- Special keys (linux/input-event-codes.h) ---
    const val KEY_ESC = 1
    const val KEY_TAB = 15
    const val KEY_BACKSPACE = 14
    const val KEY_ENTER = 28
    const val KEY_SPACE = 57
    const val KEY_CAPSLOCK = 58
    const val KEY_LEFT = 105
    const val KEY_UP = 103
    const val KEY_RIGHT = 106
    const val KEY_DOWN = 108
    val FKEY_SCANCODES = intArrayOf(59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88) // F1..F10, F11, F12

    private val LETTER_SCANCODES = mapOf(
        'a' to 30, 'b' to 48, 'c' to 46, 'd' to 32, 'e' to 18, 'f' to 33, 'g' to 34,
        'h' to 35, 'i' to 23, 'j' to 36, 'k' to 37, 'l' to 38, 'm' to 50, 'n' to 49,
        'o' to 24, 'p' to 25, 'q' to 16, 'r' to 19, 's' to 31, 't' to 20, 'u' to 22,
        'v' to 47, 'w' to 17, 'x' to 45, 'y' to 21, 'z' to 44
    )

    private val CHAR_MAP: Map<Char, KeyDef> = buildMap {
        // Letters — both cases share the base scancode; Shift produces the upper case.
        for ((ch, scan) in LETTER_SCANCODES) {
            put(ch, KeyDef(scan, true))
            put(ch.uppercaseChar(), KeyDef(scan, true))
        }
        // Digits (base + US shifted symbols)
        put('1', KeyDef(2, false)); put('!', KeyDef(2, true))
        put('2', KeyDef(3, false)); put('@', KeyDef(3, true))
        put('3', KeyDef(4, false)); put('#', KeyDef(4, true))
        put('4', KeyDef(5, false)); put('$', KeyDef(5, true))
        put('5', KeyDef(6, false)); put('%', KeyDef(6, true))
        put('6', KeyDef(7, false)); put('^', KeyDef(7, true))
        put('7', KeyDef(8, false)); put('&', KeyDef(8, true))
        put('8', KeyDef(9, false)); put('*', KeyDef(9, true))
        put('9', KeyDef(10, false)); put('(', KeyDef(10, true))
        put('0', KeyDef(11, false)); put(')', KeyDef(11, true))
        // Punctuation & brackets
        put('-', KeyDef(12, false)); put('_', KeyDef(12, true))
        put('=', KeyDef(13, false)); put('+', KeyDef(13, true))
        put('[', KeyDef(26, false)); put('{', KeyDef(26, true))
        put(']', KeyDef(27, false)); put('}', KeyDef(27, true))
        put('\\', KeyDef(43, false)); put('|', KeyDef(43, true))
        put(';', KeyDef(39, false)); put(':', KeyDef(39, true))
        put('\'', KeyDef(40, false)); put('"', KeyDef(40, true))
        put('`', KeyDef(41, false)); put('~', KeyDef(41, true))
        put(',', KeyDef(51, false)); put('<', KeyDef(51, true))
        put('.', KeyDef(52, false)); put('>', KeyDef(52, true))
        put('/', KeyDef(53, false)); put('?', KeyDef(53, true))
        put(' ', KeyDef(KEY_SPACE, false))
    }

    /** Full definition for a character, or null when unmapped. */
    fun keyFor(ch: Char): KeyDef? = CHAR_MAP[ch]

    /** Convenience: base evdev scancode for a character, or null when unmapped. */
    fun scanCodeFor(ch: Char): Int? = CHAR_MAP[ch]?.scanCode
}
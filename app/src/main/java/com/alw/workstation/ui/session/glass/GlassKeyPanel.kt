package com.alw.workstation.ui.session.glass

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay

/** Right-panel page cycling: Letters → Symbols → F1–F12. */
internal enum class GlassKbPage { LETTERS, SYMBOLS, FKEYS }

/**
 * TASK-062 v2: switchable split-keyboard layouts so several can be felt side
 * by side (toggle chip cycles them, persisted in `alw_hud_prefs` under
 * `kb_layout`).
 *
 * - [CLASSIC] — the original layout: Esc/Tab top row, five 5-column rows,
 *   modifier row (left) / arrow+space+enter bottom row (right).
 * - [SPLIT_THUMB] — "real split" layout: classic 5-column finger rows
 *   (Esc/Tab merged into the left rows), arrow cluster row (right), and a
 *   bottom **thumb arc**: left = Super/Ctrl/Alt/Shift stickies, right =
 *   page cycle / Backspace / Space / Enter.
 * - [SPLIT_MIRRORED] — [SPLIT_THUMB] plus **mirrored duplicates** of the
 *   high-frequency keys on the inner (center-facing) ends of both thumb
 *   arcs: Space and Backspace exist on BOTH halves (split-spacebar pattern),
 *   so either thumb can type space/delete without moving the hand.
 * - [SPLIT70] — hardware-faithful "70% split" arrangement (user reference:
 *   EPOMAKER Split70): number row split 1–6 (left, with Esc) / 7–0 plus
 *   `-` `=` `⌫` (right); Edge-column modifiers (Tab/Caps/Shift stacked on
 *   the left, Alt on the right bottom row); Enter on the right edge of the
 *   home row; wide Space on both bottom rows (duplicated), arrows on the
 *   right bottom row; page-cycle key pinned to the right edge of row 4.
 */
enum class GlassKbLayout { CLASSIC, SPLIT_THUMB, SPLIT_MIRRORED, SPLIT70 }

/** One physical key description for the glass keyboard rows. */
internal sealed interface GlassKeySpec {
    data class CharKey(val ch: Char, val weight: Float = 1f) : GlassKeySpec {
        val label: String = ch.uppercaseChar().toString()
    }
    data class SpecialKey(val scanCode: Int, val label: String, val weight: Float = 1f) : GlassKeySpec
    data class StickyKey(val mod: Int, val label: String, val weight: Float = 1f) : GlassKeySpec
    /** Transparent spacer keeping row weights aligned. */
    data class Filler(val weight: Float = 1f) : GlassKeySpec
}

/**
 * TASK-062: one split-QWERTY half. All keys map through
 * [GlassKeymap]/[StickyModifiers] — this composable only routes taps to the
 * supplied callbacks. Row geometry depends on [layout] (see [GlassKbLayout]).
 */
@Composable
internal fun GlassKeyPanel(
    side: GlassPanel,
    layout: GlassKbLayout,
    opacity: Float,
    sticky: StickyModifiers,
    stickyTick: Int,
    page: GlassKbPage,
    onPageCycle: () -> Unit,
    onCharKey: (Char) -> Unit,
    onSpecialKey: (Int) -> Unit,
    onStickyKey: (Int) -> Unit,
    modifier: Modifier = Modifier
) {
    // Recompose latch visuals whenever the sticky controller changes.
    val latches = remember(stickyTick) {
        StickyModifiers.MODIFIERS.associateWith { sticky.latchState(it) }
    }

    Column(modifier = modifier.fillMaxWidth()) {
        when (layout) {
            GlassKbLayout.CLASSIC -> {
                KeyRow(
                    keys = classicTopRow(side, page),
                    opacity = opacity,
                    latches = latches,
                    onCharKey = onCharKey,
                    onSpecialKey = onSpecialKey,
                    onStickyKey = onStickyKey,
                    keyHeight = 44.dp
                )
                Spacer(Modifier.height(6.dp))
                for (row in keyboardRowsClassic(side, page)) {
                    KeyRow(
                        keys = row,
                        opacity = opacity,
                        latches = latches,
                        onCharKey = onCharKey,
                        onSpecialKey = onSpecialKey,
                        onStickyKey = onStickyKey,
                        keyHeight = 44.dp
                    )
                    Spacer(Modifier.height(6.dp))
                }
            }
            GlassKbLayout.SPLIT70 -> {
                for (row in split70Rows(side, page)) {
                    KeyRow(
                        keys = row,
                        opacity = opacity,
                        latches = latches,
                        onCharKey = onCharKey,
                        onSpecialKey = onSpecialKey,
                        onStickyKey = onStickyKey,
                        keyHeight = 44.dp
                    )
                    Spacer(Modifier.height(6.dp))
                }
            }
            else -> {
                for (row in keyboardRowsSplit(side, page)) {
                    KeyRow(
                        keys = row,
                        opacity = opacity,
                        latches = latches,
                        onCharKey = onCharKey,
                        onSpecialKey = onSpecialKey,
                        onStickyKey = onStickyKey,
                        keyHeight = 42.dp
                    )
                    Spacer(Modifier.height(5.dp))
                }
                // Push the thumb arc to the panel bottom (natural thumb rest).
                Spacer(Modifier.weight(1f))
                KeyRow(
                    keys = thumbArcRow(side, page, layout),
                    opacity = opacity,
                    latches = latches,
                    onCharKey = onCharKey,
                    onSpecialKey = onSpecialKey,
                    onStickyKey = onStickyKey,
                    keyHeight = 46.dp,
                    thumbStyle = true
                )
            }
        }
    }
}

/** Sentinel scancode for the page-cycle button (never dispatched). */
const val GLASS_PAGE_CYCLE_SCAN = -1

private fun pageLabel(page: GlassKbPage): String = when (page) {
    GlassKbPage.LETTERS -> "ABC"
    GlassKbPage.SYMBOLS -> "SYM"
    GlassKbPage.FKEYS -> "F1-12"
}

// ---------------------------------------------------------------------------
// CLASSIC layout (v1)
// ---------------------------------------------------------------------------

private fun classicTopRow(side: GlassPanel, page: GlassKbPage): List<GlassKeySpec> =
    if (side == GlassPanel.LEFT_KEYBOARD) listOf(
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_ESC, "Esc", 1.6f),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_TAB, "Tab", 1.6f),
        GlassKeySpec.Filler(1.8f)
    ) else listOf(
        GlassKeySpec.SpecialKey(GLASS_PAGE_CYCLE_SCAN, pageLabel(page), 1.6f),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.6f),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_UP, "↑", 1f)
    )

private fun keyboardRowsClassic(side: GlassPanel, page: GlassKbPage): List<List<GlassKeySpec>> {
    val bottomRow = listOf(
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_LEFT, "←"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_DOWN, "↓"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_RIGHT, "→"),
        GlassKeySpec.CharKey(' ', 2f),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_ENTER, "⏎", 1.2f)
    )
    return when {
        side == GlassPanel.LEFT_KEYBOARD -> listOf(
            listOf(
                GlassKeySpec.CharKey('1'), GlassKeySpec.CharKey('2'), GlassKeySpec.CharKey('3'),
                GlassKeySpec.CharKey('4'), GlassKeySpec.CharKey('5')
            ),
            listOf(
                GlassKeySpec.CharKey('Q'), GlassKeySpec.CharKey('W'), GlassKeySpec.CharKey('E'),
                GlassKeySpec.CharKey('R'), GlassKeySpec.CharKey('T')
            ),
            listOf(
                GlassKeySpec.CharKey('A'), GlassKeySpec.CharKey('S'), GlassKeySpec.CharKey('D'),
                GlassKeySpec.CharKey('F'), GlassKeySpec.CharKey('G')
            ),
            listOf(
                GlassKeySpec.CharKey('Z'), GlassKeySpec.CharKey('X'), GlassKeySpec.CharKey('C'),
                GlassKeySpec.CharKey('V'), GlassKeySpec.CharKey('B')
            ),
            listOf(
                GlassKeySpec.StickyKey(StickyModifiers.MOD_SUPER, "Super", 1.25f),
                GlassKeySpec.StickyKey(StickyModifiers.MOD_CTRL, "Ctrl", 1.25f),
                GlassKeySpec.StickyKey(StickyModifiers.MOD_ALT, "Alt", 1.25f),
                GlassKeySpec.StickyKey(StickyModifiers.MOD_SHIFT, "Shift", 1.25f)
            )
        )
        page == GlassKbPage.SYMBOLS -> listOf(
            listOf(
                GlassKeySpec.CharKey('!'), GlassKeySpec.CharKey('@'), GlassKeySpec.CharKey('#'),
                GlassKeySpec.CharKey('$'), GlassKeySpec.CharKey('%')
            ),
            listOf(
                GlassKeySpec.CharKey('^'), GlassKeySpec.CharKey('&'), GlassKeySpec.CharKey('*'),
                GlassKeySpec.CharKey('('), GlassKeySpec.CharKey(')')
            ),
            listOf(
                GlassKeySpec.CharKey('_'), GlassKeySpec.CharKey('+'), GlassKeySpec.CharKey('{'),
                GlassKeySpec.CharKey('}'), GlassKeySpec.CharKey('|')
            ),
            listOf(
                GlassKeySpec.CharKey(':'), GlassKeySpec.CharKey('"'), GlassKeySpec.CharKey('~'),
                GlassKeySpec.CharKey('\\'), GlassKeySpec.CharKey('`')
            ),
            bottomRow
        )
        page == GlassKbPage.FKEYS -> listOf(
            GlassKeymap.FKEY_SCANCODES.take(5).map { GlassKeySpec.SpecialKey(it, "F${it - 58}") },
            GlassKeymap.FKEY_SCANCODES.drop(5).take(5).map { GlassKeySpec.SpecialKey(it, "F${it - 58}") },
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.FKEY_SCANCODES[10], "F11"),
                GlassKeySpec.SpecialKey(GlassKeymap.FKEY_SCANCODES[11], "F12"),
                GlassKeySpec.Filler(1f), GlassKeySpec.Filler(1f), GlassKeySpec.Filler(1f)
            ),
            bottomRow
        )
        else -> listOf(
            listOf(
                GlassKeySpec.CharKey('6'), GlassKeySpec.CharKey('7'), GlassKeySpec.CharKey('8'),
                GlassKeySpec.CharKey('9'), GlassKeySpec.CharKey('0')
            ),
            listOf(
                GlassKeySpec.CharKey('Y'), GlassKeySpec.CharKey('U'), GlassKeySpec.CharKey('I'),
                GlassKeySpec.CharKey('O'), GlassKeySpec.CharKey('P')
            ),
            listOf(
                GlassKeySpec.CharKey('H'), GlassKeySpec.CharKey('J'), GlassKeySpec.CharKey('K'),
                GlassKeySpec.CharKey('L'), GlassKeySpec.CharKey('\'')
            ),
            listOf(
                GlassKeySpec.CharKey('N'), GlassKeySpec.CharKey('M'), GlassKeySpec.CharKey(','),
                GlassKeySpec.CharKey('.'), GlassKeySpec.CharKey('/')
            ),
            bottomRow
        )
    }
}

// ---------------------------------------------------------------------------
// SPLIT_THUMB layout (v2 — "real split" + thumb arc)
// ---------------------------------------------------------------------------

/**
 * Thumb arc per half: side fillers center the cluster, keys get the taller
 * pill styling of [KeyRow]'s thumb mode. In [GlassKbLayout.SPLIT_MIRRORED]
 * the duplicated Space/Backspace sit on the inner (center-facing) end of each
 * arc so both thumbs reach them without moving.
 */
private fun thumbArcRow(
    side: GlassPanel,
    page: GlassKbPage,
    layout: GlassKbLayout
): List<GlassKeySpec> = when (side) {
    GlassPanel.LEFT_KEYBOARD -> when (layout) {
        GlassKbLayout.CLASSIC -> emptyList() // classic renders its own rows
        GlassKbLayout.SPLIT_THUMB -> listOf(
            GlassKeySpec.Filler(0.35f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_SUPER, "Super", 1.1f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_CTRL, "Ctrl", 1.1f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_ALT, "Alt", 1.1f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_SHIFT, "Shift", 1.1f),
            GlassKeySpec.Filler(0.35f)
        )
        GlassKbLayout.SPLIT_MIRRORED -> listOf(
            GlassKeySpec.StickyKey(StickyModifiers.MOD_SUPER, "Super", 1f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_CTRL, "Ctrl", 1f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_ALT, "Alt", 1f),
            GlassKeySpec.StickyKey(StickyModifiers.MOD_SHIFT, "Shift", 1f),
            // Duplicates on the inner (center-facing) end:
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_SPACE, "Space", 1.3f),
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.1f)
        )
        GlassKbLayout.SPLIT70 -> emptyList() // split70 renders its own bottom rows
    }
    GlassPanel.RIGHT_KEYBOARD -> when (layout) {
        GlassKbLayout.CLASSIC -> emptyList()
        GlassKbLayout.SPLIT_THUMB -> listOf(
            GlassKeySpec.Filler(0.35f),
            GlassKeySpec.SpecialKey(GLASS_PAGE_CYCLE_SCAN, pageLabel(page), 1.05f),
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.05f),
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_SPACE, "Space", 1.6f),
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_ENTER, "⏎", 1.05f),
            GlassKeySpec.Filler(0.35f)
        )
        GlassKbLayout.SPLIT_MIRRORED -> listOf(
            // Duplicates on the inner (center-facing) end:
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.1f),
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_SPACE, "Space", 1.3f),
            GlassKeySpec.SpecialKey(GLASS_PAGE_CYCLE_SCAN, pageLabel(page), 1.05f),
            GlassKeySpec.SpecialKey(GlassKeymap.KEY_ENTER, "⏎", 1.05f),
            GlassKeySpec.Filler(1.5f) // pushes the cluster toward the inner end
        )
        GlassKbLayout.SPLIT70 -> emptyList() // split70 renders its own bottom rows
    }
    GlassPanel.TRACKPAD -> emptyList() // thumb arc only exists on the KB halves
}

private fun keyboardRowsSplit(side: GlassPanel, page: GlassKbPage): List<List<GlassKeySpec>> {
    val arrowRow = listOf(
        GlassKeySpec.Filler(0.5f),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_LEFT, "←"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_DOWN, "↓"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_UP, "↑"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_RIGHT, "→"),
        GlassKeySpec.Filler(0.5f)
    )
    return when {
        side == GlassPanel.LEFT_KEYBOARD -> listOf(
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_ESC, "Esc", 1.25f),
                GlassKeySpec.CharKey('1'), GlassKeySpec.CharKey('2'), GlassKeySpec.CharKey('3'),
                GlassKeySpec.CharKey('4'), GlassKeySpec.CharKey('5')
            ),
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_TAB, "Tab", 1.25f),
                GlassKeySpec.CharKey('Q'), GlassKeySpec.CharKey('W'), GlassKeySpec.CharKey('E'),
                GlassKeySpec.CharKey('R'), GlassKeySpec.CharKey('T')
            ),
            listOf(
                GlassKeySpec.CharKey('A'), GlassKeySpec.CharKey('S'), GlassKeySpec.CharKey('D'),
                GlassKeySpec.CharKey('F'), GlassKeySpec.CharKey('G')
            ),
            listOf(
                GlassKeySpec.CharKey('Z'), GlassKeySpec.CharKey('X'), GlassKeySpec.CharKey('C'),
                GlassKeySpec.CharKey('V'), GlassKeySpec.CharKey('B')
            )
        )
        page == GlassKbPage.SYMBOLS -> listOf(
            listOf(
                GlassKeySpec.CharKey('!'), GlassKeySpec.CharKey('@'), GlassKeySpec.CharKey('#'),
                GlassKeySpec.CharKey('$'), GlassKeySpec.CharKey('%')
            ),
            listOf(
                GlassKeySpec.CharKey('^'), GlassKeySpec.CharKey('&'), GlassKeySpec.CharKey('*'),
                GlassKeySpec.CharKey('('), GlassKeySpec.CharKey(')')
            ),
            listOf(
                GlassKeySpec.CharKey('_'), GlassKeySpec.CharKey('+'), GlassKeySpec.CharKey('{'),
                GlassKeySpec.CharKey('}'), GlassKeySpec.CharKey('|')
            ),
            listOf(
                GlassKeySpec.CharKey(':'), GlassKeySpec.CharKey('"'), GlassKeySpec.CharKey('~'),
                GlassKeySpec.CharKey('\\'), GlassKeySpec.CharKey('`')
            ),
            arrowRow
        )
        page == GlassKbPage.FKEYS -> listOf(
            GlassKeymap.FKEY_SCANCODES.take(5).map { GlassKeySpec.SpecialKey(it, "F${it - 58}") },
            GlassKeymap.FKEY_SCANCODES.drop(5).take(5).map { GlassKeySpec.SpecialKey(it, "F${it - 58}") },
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.FKEY_SCANCODES[10], "F11"),
                GlassKeySpec.SpecialKey(GlassKeymap.FKEY_SCANCODES[11], "F12"),
                GlassKeySpec.Filler(1f), GlassKeySpec.Filler(1f), GlassKeySpec.Filler(1f)
            ),
            arrowRow
        )
        else -> listOf(
            listOf(
                GlassKeySpec.CharKey('6'), GlassKeySpec.CharKey('7'), GlassKeySpec.CharKey('8'),
                GlassKeySpec.CharKey('9'), GlassKeySpec.CharKey('0')
            ),
            listOf(
                GlassKeySpec.CharKey('Y'), GlassKeySpec.CharKey('U'), GlassKeySpec.CharKey('I'),
                GlassKeySpec.CharKey('O'), GlassKeySpec.CharKey('P')
            ),
            listOf(
                GlassKeySpec.CharKey('H'), GlassKeySpec.CharKey('J'), GlassKeySpec.CharKey('K'),
                GlassKeySpec.CharKey('L'), GlassKeySpec.CharKey('\'')
            ),
            listOf(
                GlassKeySpec.CharKey('N'), GlassKeySpec.CharKey('M'), GlassKeySpec.CharKey(','),
                GlassKeySpec.CharKey('.'), GlassKeySpec.CharKey('/')
            ),
            arrowRow
        )
    }
}

// ---------------------------------------------------------------------------
// SPLIT70 layout (hardware-faithful "70% split", user reference)
// ---------------------------------------------------------------------------

/**
 * Left half: Esc+1–6 / Tab+QWERT / Caps+ASDFG / Shift+ZXCVB (edge-column
 * modifiers like a real keyboard) / Super+Ctrl+Alt+wide Space bottom row.
 * Right half: 7–0 - = ⌫ / YUIOP [ ] / HJKL ; ' ⏎ (Enter right edge) /
 * NM , . / + pinned page-cycle / Alt + ← ↓ ↑ → + wide Space bottom row.
 * Page-dependent: only the right half's top rows change (symbols / F-keys).
 */
private fun split70Rows(side: GlassPanel, page: GlassKbPage): List<List<GlassKeySpec>> {
    if (side == GlassPanel.LEFT_KEYBOARD) {
        return listOf(
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_ESC, "Esc", 1.15f),
                GlassKeySpec.CharKey('1'), GlassKeySpec.CharKey('2'), GlassKeySpec.CharKey('3'),
                GlassKeySpec.CharKey('4'), GlassKeySpec.CharKey('5'), GlassKeySpec.CharKey('6')
            ),
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_TAB, "Tab", 1.3f),
                GlassKeySpec.CharKey('Q'), GlassKeySpec.CharKey('W'), GlassKeySpec.CharKey('E'),
                GlassKeySpec.CharKey('R'), GlassKeySpec.CharKey('T')
            ),
            listOf(
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_CAPSLOCK, "⇪", 1.3f),
                GlassKeySpec.CharKey('A'), GlassKeySpec.CharKey('S'), GlassKeySpec.CharKey('D'),
                GlassKeySpec.CharKey('F'), GlassKeySpec.CharKey('G')
            ),
            listOf(
                GlassKeySpec.StickyKey(StickyModifiers.MOD_SHIFT, "⇧", 1.5f),
                GlassKeySpec.CharKey('Z'), GlassKeySpec.CharKey('X'), GlassKeySpec.CharKey('C'),
                GlassKeySpec.CharKey('V'), GlassKeySpec.CharKey('B')
            ),
            listOf(
                GlassKeySpec.StickyKey(StickyModifiers.MOD_SUPER, "Super", 1.2f),
                GlassKeySpec.StickyKey(StickyModifiers.MOD_CTRL, "Ctrl", 1.2f),
                GlassKeySpec.StickyKey(StickyModifiers.MOD_ALT, "Alt", 1.2f),
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_SPACE, "Space", 2.4f)
            )
        )
    }

    // Right half — rows 4/5 are page-independent.
    val row4 = listOf(
        GlassKeySpec.CharKey('N'), GlassKeySpec.CharKey('M'), GlassKeySpec.CharKey(','),
        GlassKeySpec.CharKey('.'), GlassKeySpec.CharKey('/'),
        GlassKeySpec.SpecialKey(GLASS_PAGE_CYCLE_SCAN, pageLabel(page), 1.3f)
    )
    val bottomRow = listOf(
        GlassKeySpec.StickyKey(StickyModifiers.MOD_ALT, "Alt", 1.1f),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_LEFT, "←"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_DOWN, "↓"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_UP, "↑"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_RIGHT, "→"),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_SPACE, "Space", 2.0f)
    )
    val homeRow = listOf(
        GlassKeySpec.CharKey('H'), GlassKeySpec.CharKey('J'), GlassKeySpec.CharKey('K'),
        GlassKeySpec.CharKey('L'), GlassKeySpec.CharKey(';'), GlassKeySpec.CharKey('\''),
        GlassKeySpec.SpecialKey(GlassKeymap.KEY_ENTER, "⏎", 1.5f)
    )

    return when (page) {
        GlassKbPage.SYMBOLS -> listOf(
            listOf(
                GlassKeySpec.CharKey('!'), GlassKeySpec.CharKey('@'), GlassKeySpec.CharKey('#'),
                GlassKeySpec.CharKey('$'), GlassKeySpec.CharKey('%'), GlassKeySpec.CharKey('^'),
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.4f)
            ),
            listOf(
                GlassKeySpec.CharKey('&'), GlassKeySpec.CharKey('*'), GlassKeySpec.CharKey('('),
                GlassKeySpec.CharKey(')'), GlassKeySpec.CharKey('_'), GlassKeySpec.CharKey('+'),
                GlassKeySpec.CharKey('{')
            ),
            listOf(
                GlassKeySpec.CharKey('}'), GlassKeySpec.CharKey('|'), GlassKeySpec.CharKey(':'),
                GlassKeySpec.CharKey('"'), GlassKeySpec.CharKey('~'), GlassKeySpec.CharKey('\\'),
                GlassKeySpec.CharKey('`')
            ),
            row4,
            bottomRow
        )
        GlassKbPage.FKEYS -> listOf(
            GlassKeymap.FKEY_SCANCODES.take(6).map { GlassKeySpec.SpecialKey(it, "F${it - 58}") } +
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.4f),
            GlassKeymap.FKEY_SCANCODES.drop(6).map { GlassKeySpec.SpecialKey(it, "F${it - 58}", 1.2f) },
            homeRow,
            row4,
            bottomRow
        )
        GlassKbPage.LETTERS -> listOf(
            listOf(
                GlassKeySpec.CharKey('7'), GlassKeySpec.CharKey('8'), GlassKeySpec.CharKey('9'),
                GlassKeySpec.CharKey('0'), GlassKeySpec.CharKey('-'), GlassKeySpec.CharKey('='),
                GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.4f)
            ),
            listOf(
                GlassKeySpec.CharKey('Y'), GlassKeySpec.CharKey('U'), GlassKeySpec.CharKey('I'),
                GlassKeySpec.CharKey('O'), GlassKeySpec.CharKey('P'), GlassKeySpec.CharKey('['),
                GlassKeySpec.CharKey(']')
            ),
            homeRow,
            row4,
            bottomRow
        )
    }
}

// ---------------------------------------------------------------------------
// Shared row/button rendering
// ---------------------------------------------------------------------------

@Composable
private fun KeyRow(
    keys: List<GlassKeySpec>,
    opacity: Float,
    latches: Map<Int, StickyModifiers.Latch>,
    onCharKey: (Char) -> Unit,
    onSpecialKey: (Int) -> Unit,
    onStickyKey: (Int) -> Unit,
    keyHeight: Dp = 42.dp,
    thumbStyle: Boolean = false
) {
    val keyCorner = if (thumbStyle) RoundedCornerShape(14.dp) else LiquidGlass.KEY_CORNER
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        keys.forEachIndexed { index, spec ->
            key(index) {
                when (spec) {
                    is GlassKeySpec.Filler -> Spacer(Modifier.weight(spec.weight))
                    is GlassKeySpec.CharKey -> {
                        // TASK-066: letter caps follow the Shift latch state so the
                        // keyboard visibly matches what typing produces.
                        val shiftHeld = latches[StickyModifiers.MOD_SHIFT]
                            ?.let { it != StickyModifiers.Latch.RELEASED } == true
                        GlassKeyButton(
                            label = if (spec.ch.isLetter()) {
                                (if (shiftHeld) spec.ch.uppercaseChar() else spec.ch.lowercaseChar()).toString()
                            } else {
                                spec.label
                            },
                            modifier = Modifier.weight(spec.weight),
                            opacity = opacity,
                            height = keyHeight,
                            corner = keyCorner,
                            onPress = { onCharKey(spec.ch) }
                        )
                    }
                    is GlassKeySpec.SpecialKey -> GlassKeyButton(
                        label = spec.label,
                        modifier = Modifier.weight(spec.weight),
                        opacity = opacity,
                        height = keyHeight,
                        corner = keyCorner,
                        onPress = { onSpecialKey(spec.scanCode) }
                    )
                    is GlassKeySpec.StickyKey -> {
                        val latch = latches[spec.mod] ?: StickyModifiers.Latch.RELEASED
                        GlassKeyButton(
                            label = spec.label,
                            modifier = Modifier.weight(spec.weight),
                            opacity = opacity,
                            height = keyHeight,
                            corner = keyCorner,
                            active = latch == StickyModifiers.Latch.PENDING,
                            locked = latch == StickyModifiers.Latch.LOCKED,
                            onPress = { onStickyKey(spec.mod) }
                        )
                    }
                }
            }
        }
    }
}

/**
 * One glass key cap: tap fires on release, with a short radial inner-glow
 * pulse as press feedback (no heavy blur — see [LiquidGlass]).
 */
@Composable
private fun GlassKeyButton(
    label: String,
    modifier: Modifier = Modifier,
    opacity: Float,
    height: Dp = 42.dp,
    corner: RoundedCornerShape = LiquidGlass.KEY_CORNER,
    active: Boolean = false,
    locked: Boolean = false,
    onPress: () -> Unit
) {
    var pulseTick by remember { mutableIntStateOf(0) }
    val glow by animateFloatAsState(
        targetValue = if (pulseTick > 0) 1f else 0f,
        animationSpec = tween(durationMillis = 130)
    )
    LaunchedEffect(pulseTick) {
        if (pulseTick > 0) {
            delay(110)
            pulseTick = 0
        }
    }

    Box(
        modifier = modifier
            .height(height)
            .clip(corner)
            .background(LiquidGlass.keyCapBackground(active, locked))
            .border(
                1.dp,
                Brush.linearGradient(
                    listOf(Color.White.copy(alpha = 0.22f), Color.White.copy(alpha = 0.06f))
                ),
                corner
            )
            .pointerInput(label) {
                detectTapGestures {
                    pulseTick++
                    onPress()
                }
            },
        contentAlignment = Alignment.Center
    ) {
        if (glow > 0.01f) {
            Box(modifier = Modifier.matchParentSize().background(
                Brush.radialGradient(
                    listOf(
                        Color.White.copy(alpha = 0.34f * glow),
                        Color.White.copy(alpha = 0.10f * glow),
                        Color.Transparent
                    )
                )
            ))
        }
        Text(
            text = label,
            color = if (active || locked) Color.White else Color.White.copy(alpha = 0.88f),
            fontWeight = if (active || locked) FontWeight.SemiBold else FontWeight.Normal,
            fontFamily = FontFamily.Monospace,
            fontSize = if (label.length > 2) 12.sp else 15.sp
        )
    }
}
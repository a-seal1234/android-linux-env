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
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay

/** Right-panel page cycling: Letters → Symbols → F1–F12. */
internal enum class GlassKbPage { LETTERS, SYMBOLS, FKEYS }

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
 * TASK-062: one split-QWERTY half. The left panel carries `Esc`/`Tab` plus the
 * sticky-modifier row; the right panel carries `Backspace`/`Enter`/`Space`, the
 * arrow cluster and the Letters/Symbols/F1–F12 page toggle.
 *
 * All keys map through [GlassKeymap]/[StickyModifiers] — this composable only
 * routes taps to the supplied callbacks.
 */
@Composable
internal fun GlassKeyPanel(
    side: GlassPanel,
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
        if (side == GlassPanel.LEFT_KEYBOARD) {
            KeyRow(
                keys = listOf(
                    GlassKeySpec.SpecialKey(GlassKeymap.KEY_ESC, "Esc", 1.6f),
                    GlassKeySpec.SpecialKey(GlassKeymap.KEY_TAB, "Tab", 1.6f),
                    GlassKeySpec.Filler(1.8f)
                ),
                opacity = opacity,
                latches = latches,
                onCharKey = onCharKey,
                onSpecialKey = onSpecialKey,
                onStickyKey = onStickyKey
            )
        } else {
            // Right panel top row: page cycle + Backspace + Up.
            KeyRow(
                keys = listOf(
                    GlassKeySpec.SpecialKey(GLASS_PAGE_CYCLE_SCAN, pageLabel(page), 1.6f),
                    GlassKeySpec.SpecialKey(GlassKeymap.KEY_BACKSPACE, "⌫", 1.6f),
                    GlassKeySpec.SpecialKey(GlassKeymap.KEY_UP, "↑", 1f)
                ),
                opacity = opacity,
                latches = latches,
                onCharKey = onCharKey,
                onSpecialKey = { scan -> if (scan == GLASS_PAGE_CYCLE_SCAN) onPageCycle() else onSpecialKey(scan) },
                onStickyKey = onStickyKey
            )
        }
        Spacer(Modifier.height(6.dp))

        for (row in keyboardRows(side, page)) {
            KeyRow(
                keys = row,
                opacity = opacity,
                latches = latches,
                onCharKey = onCharKey,
                onSpecialKey = onSpecialKey,
                onStickyKey = onStickyKey
            )
            Spacer(Modifier.height(6.dp))
        }
    }
}

/** Sentinel scancode for the right panel's page-cycle button (never dispatched). */
const val GLASS_PAGE_CYCLE_SCAN = -1

private fun pageLabel(page: GlassKbPage): String = when (page) {
    GlassKbPage.LETTERS -> "ABC"
    GlassKbPage.SYMBOLS -> "SYM"
    GlassKbPage.FKEYS -> "F1-12"
}

private fun keyboardRows(side: GlassPanel, page: GlassKbPage): List<List<GlassKeySpec>> {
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

@Composable
private fun KeyRow(
    keys: List<GlassKeySpec>,
    opacity: Float,
    latches: Map<Int, StickyModifiers.Latch>,
    onCharKey: (Char) -> Unit,
    onSpecialKey: (Int) -> Unit,
    onStickyKey: (Int) -> Unit
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        keys.forEachIndexed { index, spec ->
            key(index) {
                when (spec) {
                    is GlassKeySpec.Filler -> Spacer(Modifier.weight(spec.weight))
                    is GlassKeySpec.CharKey -> GlassKeyButton(
                        label = spec.label,
                        modifier = Modifier.weight(spec.weight),
                        opacity = opacity,
                        onPress = { onCharKey(spec.ch) }
                    )
                    is GlassKeySpec.SpecialKey -> GlassKeyButton(
                        label = spec.label,
                        modifier = Modifier.weight(spec.weight),
                        opacity = opacity,
                        onPress = { onSpecialKey(spec.scanCode) }
                    )
                    is GlassKeySpec.StickyKey -> {
                        val latch = latches[spec.mod] ?: StickyModifiers.Latch.RELEASED
                        GlassKeyButton(
                            label = spec.label,
                            modifier = Modifier.weight(spec.weight),
                            opacity = opacity,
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
            .height(44.dp)
            .clip(LiquidGlass.KEY_CORNER)
            .background(LiquidGlass.keyCapBackground(active, locked))
            .border(
                1.dp,
                Brush.linearGradient(
                    listOf(Color.White.copy(alpha = 0.22f), Color.White.copy(alpha = 0.06f))
                ),
                LiquidGlass.KEY_CORNER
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
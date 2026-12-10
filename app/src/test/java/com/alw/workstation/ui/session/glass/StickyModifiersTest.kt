package com.alw.workstation.ui.session.glass

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

/**
 * TASK-062 AC-05: sticky-modifier state machine. The wire contract with the
 * native bridge matters: every target key carries the FULL held-modifier
 * metaState (the C++ modifier sync clears tracked bits otherwise), and
 * modifier key-ups travel with metaState=0.
 */
class StickyModifiersTest {

    private lateinit var sticky: StickyModifiers

    @Before
    fun setUp() {
        sticky = StickyModifiers()
    }

    @Test
    fun singleTapLatchesPendingAndAutoReleasesAfterNextKey() {
        val tap = sticky.tapModifier(StickyModifiers.MOD_SUPER)
        assertEquals(
            listOf(GlassKeyEvent(StickyModifiers.MOD_SUPER, true, StickyModifiers.META_SUPER)),
            tap
        )
        assertEquals(StickyModifiers.Latch.PENDING, sticky.latchState(StickyModifiers.MOD_SUPER))

        // Super+Return (KEY_ENTER = 28): the key carries META_SUPER, then the
        // pending latch auto-releases.
        val press = sticky.pressKey(GlassKeymap.KEY_ENTER)
        assertEquals(
            listOf(
                GlassKeyEvent(28, true, StickyModifiers.META_SUPER),
                GlassKeyEvent(28, false, StickyModifiers.META_SUPER),
                GlassKeyEvent(StickyModifiers.MOD_SUPER, false, 0)
            ),
            press
        )
        assertEquals(StickyModifiers.Latch.RELEASED, sticky.latchState(StickyModifiers.MOD_SUPER))
    }

    @Test
    fun doubleTapLocksAndUnlockTapReleases() {
        sticky.tapModifier(StickyModifiers.MOD_SUPER) // → PENDING
        val lockTap = sticky.tapModifier(StickyModifiers.MOD_SUPER) // → LOCKED
        assertTrue("locking emits no wire event (already held)", lockTap.isEmpty())
        assertEquals(StickyModifiers.Latch.LOCKED, sticky.latchState(StickyModifiers.MOD_SUPER))

        // Locked modifier survives key presses.
        val press = sticky.pressKey(GlassKeymap.KEY_ENTER)
        assertEquals(
            listOf(
                GlassKeyEvent(28, true, StickyModifiers.META_SUPER),
                GlassKeyEvent(28, false, StickyModifiers.META_SUPER)
            ),
            press
        )
        assertEquals(StickyModifiers.Latch.LOCKED, sticky.latchState(StickyModifiers.MOD_SUPER))

        val unlock = sticky.tapModifier(StickyModifiers.MOD_SUPER)
        assertEquals(listOf(GlassKeyEvent(StickyModifiers.MOD_SUPER, false, 0)), unlock)
        assertEquals(StickyModifiers.Latch.RELEASED, sticky.latchState(StickyModifiers.MOD_SUPER))
    }

    @Test
    fun metaStateCombinesAllHeldModifiers() {
        sticky.tapModifier(StickyModifiers.MOD_SUPER) // pending
        val ctrlTap = sticky.tapModifier(StickyModifiers.MOD_CTRL) // pending
        // The ctrl key-down itself carries super+ctrl bits.
        assertEquals(
            StickyModifiers.META_SUPER or StickyModifiers.META_CTRL,
            ctrlTap.single().metaState
        )

        val press = sticky.pressKey(GlassKeymap.KEY_ENTER)
        assertEquals(
            StickyModifiers.META_SUPER or StickyModifiers.META_CTRL,
            press[0].metaState
        )
        // Both were PENDING → released LIFO (ctrl latched last, released first).
        assertEquals(
            listOf(
                GlassKeyEvent(StickyModifiers.MOD_CTRL, false, 0),
                GlassKeyEvent(StickyModifiers.MOD_SUPER, false, 0)
            ),
            press.drop(2)
        )
        assertTrue(sticky.heldModifiers().isEmpty())
    }

    @Test
    fun metaBitsMatchAndroidKeyEventValues() {
        assertEquals(0x1, StickyModifiers.META_SHIFT)
        assertEquals(0x2, StickyModifiers.META_ALT)
        assertEquals(0x1000, StickyModifiers.META_CTRL)
        assertEquals(0x10000, StickyModifiers.META_SUPER)
        assertEquals(125, StickyModifiers.MOD_SUPER)
        assertEquals(29, StickyModifiers.MOD_CTRL)
        assertEquals(56, StickyModifiers.MOD_ALT)
        assertEquals(42, StickyModifiers.MOD_SHIFT)
    }

    @Test
    fun shiftedSymbolWithoutShiftHeldWrapsTemporaryShiftChord() {
        // Non-letter shifted chars ('!' etc.) still wrap a temporary Shift.
        val events = sticky.pressChar('!')
        assertEquals(
            listOf(
                GlassKeyEvent(StickyModifiers.MOD_SHIFT, true, StickyModifiers.META_SHIFT),
                GlassKeyEvent(2, true, StickyModifiers.META_SHIFT),
                GlassKeyEvent(2, false, StickyModifiers.META_SHIFT),
                GlassKeyEvent(StickyModifiers.MOD_SHIFT, false, 0)
            ),
            events
        )
    }

    @Test
    fun letterTapWithoutShiftTypesLowercase() {
        // TASK-066 regression: the panel passes the upper-case glyph as the
        // visual label, but a plain tap must type lower case (no Shift stroke).
        val events = sticky.pressChar('Q')
        assertEquals(
            listOf(
                GlassKeyEvent(16, true, 0),
                GlassKeyEvent(16, false, 0)
            ),
            events
        )
        assertTrue("no Shift event on a plain letter tap", events.none { it.scanCode == StickyModifiers.MOD_SHIFT })
    }

    @Test
    fun lockedShiftLettersStayUppercase() {
        sticky.tapModifier(StickyModifiers.MOD_SHIFT) // → PENDING
        sticky.tapModifier(StickyModifiers.MOD_SHIFT) // → LOCKED
        val events = sticky.pressChar('z')
        assertEquals(
            listOf(
                GlassKeyEvent(44, true, StickyModifiers.META_SHIFT),
                GlassKeyEvent(44, false, StickyModifiers.META_SHIFT)
            ),
            events
        )
        assertEquals(
            StickyModifiers.Latch.LOCKED,
            sticky.latchState(StickyModifiers.MOD_SHIFT)
        )
    }

    @Test
    fun shiftedCharWithLatchedShiftUsesMetaStateOnly() {
        sticky.tapModifier(StickyModifiers.MOD_SHIFT) // pending
        val events = sticky.pressChar('a')
        assertEquals(
            listOf(
                GlassKeyEvent(30, true, StickyModifiers.META_SHIFT),
                GlassKeyEvent(30, false, StickyModifiers.META_SHIFT),
                GlassKeyEvent(StickyModifiers.MOD_SHIFT, false, 0)
            ),
            events
        )
    }

    @Test
    fun ctrlChordSkipsTemporaryShiftWrap() {
        // TASK-065: Ctrl+C must reach the guest as the plain Ctrl chord —
        // the temporary Shift wrap would emit Ctrl+Shift+C (copy chord).
        sticky.tapModifier(StickyModifiers.MOD_CTRL) // pending
        val events = sticky.pressChar('C')
        assertEquals(
            listOf(
                GlassKeyEvent(46, true, StickyModifiers.META_CTRL),
                GlassKeyEvent(46, false, StickyModifiers.META_CTRL),
                GlassKeyEvent(StickyModifiers.MOD_CTRL, false, 0)
            ),
            events
        )
        assertTrue("no Shift event in a Ctrl chord", events.none { it.scanCode == StickyModifiers.MOD_SHIFT })
    }

    @Test
    fun ctrlShiftDoubleLatchStillProducesShiftedChord() {
        sticky.tapModifier(StickyModifiers.MOD_CTRL) // pending
        sticky.tapModifier(StickyModifiers.MOD_SHIFT) // pending
        val events = sticky.pressChar('C')
        // Shift latched → pressKey path: base scan with ctrl|shift meta only.
        assertEquals(
            listOf(
                GlassKeyEvent(46, true, StickyModifiers.META_CTRL or StickyModifiers.META_SHIFT),
                GlassKeyEvent(46, false, StickyModifiers.META_CTRL or StickyModifiers.META_SHIFT),
                GlassKeyEvent(StickyModifiers.MOD_SHIFT, false, 0),
                GlassKeyEvent(StickyModifiers.MOD_CTRL, false, 0)
            ),
            events
        )
    }

    @Test
    fun unshiftedCharPressesPlain() {
        val events = sticky.pressChar('1')
        assertEquals(
            listOf(
                GlassKeyEvent(2, true, 0),
                GlassKeyEvent(2, false, 0)
            ),
            events
        )
    }

    @Test
    fun unmappedCharProducesNoEvents() {
        assertTrue(sticky.pressChar('€').isEmpty())
    }

    @Test
    fun releaseAllEmitsLifoKeyUpsWithZeroMeta() {
        sticky.tapModifier(StickyModifiers.MOD_SUPER)
        sticky.tapModifier(StickyModifiers.MOD_CTRL)
        sticky.tapModifier(StickyModifiers.MOD_ALT)
        val events = sticky.releaseAll()
        assertEquals(
            listOf(
                GlassKeyEvent(StickyModifiers.MOD_ALT, false, 0),
                GlassKeyEvent(StickyModifiers.MOD_CTRL, false, 0),
                GlassKeyEvent(StickyModifiers.MOD_SUPER, false, 0)
            ),
            events
        )
        assertTrue(sticky.heldModifiers().isEmpty())
        assertTrue(sticky.releaseAll().isEmpty())
    }

    @Test
    fun releaseModifierOnlyWhenHeld() {
        assertTrue("not held → no events", sticky.releaseModifier(StickyModifiers.MOD_CTRL).isEmpty())
        sticky.tapModifier(StickyModifiers.MOD_CTRL)
        sticky.tapModifier(StickyModifiers.MOD_CTRL) // lock
        val release = sticky.releaseModifier(StickyModifiers.MOD_CTRL)
        assertEquals(listOf(GlassKeyEvent(StickyModifiers.MOD_CTRL, false, 0)), release)
        assertFalse(sticky.isHeld(StickyModifiers.MOD_CTRL))
    }

    @Test
    fun lockedLatchesPersistAcrossPresses() {
        sticky.tapModifier(StickyModifiers.MOD_ALT)
        sticky.tapModifier(StickyModifiers.MOD_ALT) // lock
        sticky.pressKey(GlassKeymap.KEY_SPACE)
        sticky.pressKey(GlassKeymap.KEY_ESC)
        assertTrue(sticky.isHeld(StickyModifiers.MOD_ALT))
        assertEquals(
            listOf(GlassKeyEvent(StickyModifiers.MOD_ALT, false, 0)),
            sticky.releaseAll()
        )
    }

    @Test
    fun resetDropsStateWithoutEvents() {
        sticky.tapModifier(StickyModifiers.MOD_SUPER)
        sticky.reset()
        assertTrue(sticky.heldModifiers().isEmpty())
        assertTrue(sticky.releaseAll().isEmpty())
    }
}
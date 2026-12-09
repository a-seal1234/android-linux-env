package com.alw.workstation.ui.session.glass

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * TASK-062 AC-04: the glass keyboard's character → evdev scancode mapping must
 * match the bridge's fixed US xkb keymap (`pc+us+inet(evdev)`).
 */
class GlassKeymapTest {

    @Test
    fun lettersMapToEvdevScancodesWithShiftForBothCases() {
        val expected = mapOf(
            'a' to 30, 'b' to 48, 'c' to 46, 'd' to 32, 'e' to 18, 'f' to 33, 'g' to 34,
            'h' to 35, 'i' to 23, 'j' to 36, 'k' to 37, 'l' to 38, 'm' to 50, 'n' to 49,
            'o' to 24, 'p' to 25, 'q' to 16, 'r' to 19, 's' to 31, 't' to 20, 'u' to 22,
            'v' to 47, 'w' to 17, 'x' to 45, 'y' to 21, 'z' to 44
        )
        for ((ch, scan) in expected) {
            val lower = GlassKeymap.keyFor(ch)
            val upper = GlassKeymap.keyFor(ch.uppercaseChar())
            assertEquals("lowercase '$ch' scancode", scan, lower?.scanCode)
            assertTrue("lowercase '$ch' requires shift", lower?.requiresShift == true)
            assertEquals("uppercase '$ch' scancode", scan, upper?.scanCode)
            assertTrue("uppercase '$ch' requires shift", upper?.requiresShift == true)
        }
    }

    @Test
    fun digitsMapBaseAndShiftedSymbols() {
        val digits = listOf('1', '2', '3', '4', '5', '6', '7', '8', '9', '0')
        val shifted = listOf('!', '@', '#', '$', '%', '^', '&', '*', '(', ')')
        digits.forEachIndexed { i, ch ->
            assertEquals("digit '$ch' scancode", 2 + i, GlassKeymap.scanCodeFor(ch))
            assertFalse("digit '$ch' is unshifted", GlassKeymap.keyFor(ch)!!.requiresShift)
            assertEquals("shifted '$ch' scancode", 2 + i, GlassKeymap.scanCodeFor(shifted[i]))
            assertTrue("shifted '$ch' requires shift", GlassKeymap.keyFor(shifted[i])!!.requiresShift)
        }
    }

    @Test
    fun punctuationPairsShareBaseScancodeWithShift() {
        val pairs = listOf(
            '-' to '_', '=' to '+', '[' to '{', ']' to '}', '\\' to '|',
            ';' to ':', '\'' to '"', '`' to '~', ',' to '<', '.' to '>', '/' to '?'
        )
        val knownBase = mapOf(
            '-' to 12, '=' to 13, '[' to 26, ']' to 27, '\\' to 43,
            ';' to 39, '\'' to 40, '`' to 41, ',' to 51, '.' to 52, '/' to 53
        )
        for ((base, shifted) in pairs) {
            val baseDef = GlassKeymap.keyFor(base)
            val shiftDef = GlassKeymap.keyFor(shifted)
            assertEquals("base '$base' scancode", knownBase[base], baseDef?.scanCode)
            assertEquals("shifted '$shifted' shares base scancode", baseDef?.scanCode, shiftDef?.scanCode)
            assertFalse("'$base' is unshifted", baseDef!!.requiresShift)
            assertTrue("'$shifted' requires shift", shiftDef!!.requiresShift)
        }
    }

    @Test
    fun specialKeysUseLinuxInputEventCodes() {
        assertEquals(1, GlassKeymap.KEY_ESC)
        assertEquals(15, GlassKeymap.KEY_TAB)
        assertEquals(28, GlassKeymap.KEY_ENTER)
        assertEquals(14, GlassKeymap.KEY_BACKSPACE)
        assertEquals(57, GlassKeymap.KEY_SPACE)
        assertEquals(105, GlassKeymap.KEY_LEFT)
        assertEquals(103, GlassKeymap.KEY_UP)
        assertEquals(106, GlassKeymap.KEY_RIGHT)
        assertEquals(108, GlassKeymap.KEY_DOWN)

        assertEquals(57, GlassKeymap.scanCodeFor(' '))
        assertFalse(GlassKeymap.keyFor(' ')!!.requiresShift)
    }

    @Test
    fun functionKeysF1ThroughF12UseEvdevCodes() {
        assertArrayEquals(
            intArrayOf(59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88),
            GlassKeymap.FKEY_SCANCODES
        )
    }

    @Test
    fun unmappedCharactersReturnNull() {
        assertNull(GlassKeymap.keyFor('€'))
        assertNull(GlassKeymap.scanCodeFor('€'))
        assertNull(GlassKeymap.keyFor('\n'))
        assertNull(GlassKeymap.keyFor('\t'))
    }
}
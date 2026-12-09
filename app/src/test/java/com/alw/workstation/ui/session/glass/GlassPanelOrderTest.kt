package com.alw.workstation.ui.session.glass

import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * TASK-062 AC-03: 3-panel order persistence + drag-swap reachability.
 * The task requires `[L|T|R] ↔ [L|R|T] ↔ [T|L|R]` to all be reachable.
 */
class GlassPanelOrderTest {

    @Test
    fun defaultOrderIsLeftTrackpadRight() {
        assertEquals(
            listOf(GlassPanel.LEFT_KEYBOARD, GlassPanel.TRACKPAD, GlassPanel.RIGHT_KEYBOARD),
            GlassPanelOrder.DEFAULT
        )
    }

    @Test
    fun serializeDeserializeRoundTripForAllPermutations() {
        val all = GlassPanel.entries.toList()
        val permutations = all.flatMap { a ->
            (all - a).flatMap { b -> (all - a - b).map { c -> listOf(a, b, c) } }
        }
        assertEquals(6, permutations.size)
        for (perm in permutations) {
            assertEquals(
                "round trip for $perm",
                perm,
                GlassPanelOrder.deserialize(GlassPanelOrder.serialize(perm))
            )
        }
    }

    @Test
    fun deserializeFallsBackToDefaultForGarbage() {
        assertEquals(GlassPanelOrder.DEFAULT, GlassPanelOrder.deserialize(null))
        assertEquals(GlassPanelOrder.DEFAULT, GlassPanelOrder.deserialize(""))
        assertEquals(GlassPanelOrder.DEFAULT, GlassPanelOrder.deserialize("garbage"))
        assertEquals(
            "wrong size",
            GlassPanelOrder.DEFAULT,
            GlassPanelOrder.deserialize("LEFT_KEYBOARD,TRACKPAD")
        )
        assertEquals(
            "duplicate panel",
            GlassPanelOrder.DEFAULT,
            GlassPanelOrder.deserialize("LEFT_KEYBOARD,LEFT_KEYBOARD,RIGHT_KEYBOARD")
        )
    }

    @Test
    fun swapWithNeighborMovesPanel() {
        val base = GlassPanelOrder.DEFAULT // [L, T, R]
        assertEquals(
            listOf(GlassPanel.TRACKPAD, GlassPanel.LEFT_KEYBOARD, GlassPanel.RIGHT_KEYBOARD),
            GlassPanelOrder.swapWithNeighbor(base, 1, -1)
        )
        assertEquals(
            listOf(GlassPanel.LEFT_KEYBOARD, GlassPanel.RIGHT_KEYBOARD, GlassPanel.TRACKPAD),
            GlassPanelOrder.swapWithNeighbor(base, 1, 1)
        )
    }

    @Test
    fun swapWithNeighborIsNoOpAtEdges() {
        val base = GlassPanelOrder.DEFAULT
        assertSame(base, GlassPanelOrder.swapWithNeighbor(base, 0, -1))
        assertSame(base, GlassPanelOrder.swapWithNeighbor(base, 2, 1))
        assertSame(base, GlassPanelOrder.swapWithNeighbor(base, 1, 0))
        assertSame(base, GlassPanelOrder.swapWithNeighbor(base, 5, 1))
        assertSame(base, GlassPanelOrder.swapWithNeighbor(base, -1, 1))
    }

    @Test
    fun taskSpecifiedOrdersAreDirectlyReachable() {
        // [L|T|R] → [L|R|T]
        assertEquals(
            listOf(GlassPanel.LEFT_KEYBOARD, GlassPanel.RIGHT_KEYBOARD, GlassPanel.TRACKPAD),
            GlassPanelOrder.swapWithNeighbor(GlassPanelOrder.DEFAULT, 1, 1)
        )
        // [L|T|R] → [T|L|R]
        assertEquals(
            listOf(GlassPanel.TRACKPAD, GlassPanel.LEFT_KEYBOARD, GlassPanel.RIGHT_KEYBOARD),
            GlassPanelOrder.swapWithNeighbor(GlassPanelOrder.DEFAULT, 1, -1)
        )
    }

    @Test
    fun neighborSwapsReachAllSixPermutations() {
        val seen = mutableSetOf(GlassPanelOrder.DEFAULT)
        var frontier = listOf(GlassPanelOrder.DEFAULT)
        while (frontier.isNotEmpty()) {
            val next = mutableListOf<List<GlassPanel>> ()
            for (state in frontier) {
                for (idx in state.indices) {
                    for (dir in listOf(-1, 1)) {
                        val moved = GlassPanelOrder.swapWithNeighbor(state, idx, dir)
                        if (moved != state && seen.add(moved)) next.add(moved)
                    }
                }
            }
            frontier = next
        }
        assertEquals("all 6 permutations reachable via neighbor swaps", 6, seen.size)
        assertTrue(
            seen.containsAll(
                listOf(
                    listOf(GlassPanel.LEFT_KEYBOARD, GlassPanel.TRACKPAD, GlassPanel.RIGHT_KEYBOARD),
                    listOf(GlassPanel.LEFT_KEYBOARD, GlassPanel.RIGHT_KEYBOARD, GlassPanel.TRACKPAD),
                    listOf(GlassPanel.TRACKPAD, GlassPanel.LEFT_KEYBOARD, GlassPanel.RIGHT_KEYBOARD),
                    listOf(GlassPanel.TRACKPAD, GlassPanel.RIGHT_KEYBOARD, GlassPanel.LEFT_KEYBOARD),
                    listOf(GlassPanel.RIGHT_KEYBOARD, GlassPanel.LEFT_KEYBOARD, GlassPanel.TRACKPAD),
                    listOf(GlassPanel.RIGHT_KEYBOARD, GlassPanel.TRACKPAD, GlassPanel.LEFT_KEYBOARD)
                )
            )
        )
    }
}
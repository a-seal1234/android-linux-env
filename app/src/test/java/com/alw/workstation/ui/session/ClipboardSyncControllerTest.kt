package com.alw.workstation.ui.session

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

/**
 * TASK-064 AC-01..AC-03: clipboard sync state machine.
 *
 * The wire contract that matters:
 * - Dedupe state is PER DIRECTION — a sync in one direction never suppresses the
 *   other direction (the old shared `lastSyncedClipboard` key lost text that way).
 * - Guest -> Android state only advances when the write VERIFIABLY succeeds;
 *   no-focus defers (retry next tick), a failing write retries, and a bounded
 *   streak drops a pathological write WITHOUT advancing the dedupe key.
 * - Focus gain / resume force re-pushes the host clipboard even when unchanged
 *   (the guest may have lost the selection while the app was away) — except while
 *   a fresher guest copy is pending, and an external host change abandons a
 *   stale pending guest copy.
 */
class ClipboardSyncControllerTest {

    private var hostText: String? = null
    private var focus = true
    private var writeResult = true
    private var pushResult = true

    /** Every host->guest dispatch attempt (the lambda always records, return value varies). */
    private val pushAttempts = mutableListOf<String>()

    /** Every guest->Android write attempt. */
    private val writeAttempts = mutableListOf<String>()

    private lateinit var controller: ClipboardSyncController

    @Before
    fun setUp() {
        hostText = null
        focus = true
        writeResult = true
        pushResult = true
        pushAttempts.clear()
        writeAttempts.clear()
        controller = ClipboardSyncController(
            // Android 10+: reading the primary clip only works with window focus.
            readHostClipboard = { if (focus) hostText else null },
            writeHostClipboard = { text ->
                writeAttempts.add(text)
                writeResult
            },
            pushToGuest = { text ->
                pushAttempts.add(text)
                pushResult
            },
            hasWindowFocus = { focus },
        )
    }

    // --- Android -> guest -------------------------------------------------

    @Test
    fun hostClipboardChangePushesToGuestOncePerValue() {
        hostText = "hello"
        controller.onHostClipboardChanged()
        assertEquals(listOf("hello"), pushAttempts)

        // Identical value again: deduped (no re-push).
        controller.onHostClipboardChanged()
        assertEquals(listOf("hello"), pushAttempts)

        // Different value: pushed.
        hostText = "world"
        controller.onHostClipboardChanged()
        assertEquals(listOf("hello", "world"), pushAttempts)
    }

    @Test
    fun focusGainForceRepushesUnchangedHostClipboard() {
        hostText = "hello"
        controller.onHostClipboardChanged()
        // App-switch round-trip: the guest may have lost the selection while the
        // app was away — the dedupe key must NOT block re-establishment.
        controller.onWindowFocusGained()
        assertEquals(listOf("hello", "hello"), pushAttempts)
    }

    @Test
    fun emptyHostClipboardIsNotPushed() {
        hostText = null
        controller.onHostClipboardChanged()
        hostText = ""
        controller.onWindowFocusGained()
        assertTrue(pushAttempts.isEmpty())
    }

    @Test
    fun failedGuestPushDoesNotAdvanceDedupeAndIsRetried() {
        pushResult = false
        hostText = "hello"
        controller.onHostClipboardChanged() // attempt 1 fails
        controller.onHostClipboardChanged() // dedupe key not advanced -> retry
        assertEquals(2, pushAttempts.size)

        pushResult = true
        controller.onHostClipboardChanged() // attempt 3 succeeds -> dedupe key advances
        controller.onHostClipboardChanged() // deduped -> no further attempt
        assertEquals(3, pushAttempts.size)
    }

    // --- Guest -> Android --------------------------------------------------

    @Test
    fun guestCopyWrittenToHostWhenFocusedAndDedupedAfterwards() {
        controller.onGuestClipboardPolled("from-guest")
        assertEquals(listOf("from-guest"), writeAttempts)

        // Dedupe: same guest text again -> no second write.
        controller.onGuestClipboardPolled("from-guest")
        assertEquals(listOf("from-guest"), writeAttempts)
    }

    @Test
    fun guestWriteDeferredWithoutWindowFocusThenRetriedOnRefocus() {
        focus = false
        controller.onGuestClipboardPolled("from-guest")
        assertTrue(writeAttempts.isEmpty()) // deferred, NOT lost

        // Still no focus: still deferred (retried every tick).
        controller.onGuestClipboardPolled(null)
        assertTrue(writeAttempts.isEmpty())

        // Focus regained: the held pending text is written on the next tick.
        focus = true
        controller.onGuestClipboardPolled(null)
        assertEquals(listOf("from-guest"), writeAttempts)

        // After success the dedupe key advanced: same text is not re-written.
        controller.onGuestClipboardPolled("from-guest")
        assertEquals(listOf("from-guest"), writeAttempts)
    }

    @Test
    fun failedWriteDoesNotAdvanceDedupeAndIsRetried() {
        writeResult = false
        controller.onGuestClipboardPolled("from-guest") // attempt 1 fails
        assertEquals(listOf("from-guest"), writeAttempts)

        // Dedupe key NOT advanced: next tick retries the same pending text.
        writeResult = true
        controller.onGuestClipboardPolled(null)
        assertEquals(listOf("from-guest", "from-guest"), writeAttempts)
    }

    @Test
    fun retryCapDropsPathologicalWriteWithoutAdvancingDedupe() {
        writeResult = false
        controller.onGuestClipboardPolled("doomed") // attempt 1, streak = 1
        repeat(ClipboardSyncController.MAX_WRITE_RETRIES - 1) {
            controller.onGuestClipboardPolled(null) // attempts 2..N -> cap reached -> drop
        }
        assertEquals(ClipboardSyncController.MAX_WRITE_RETRIES, writeAttempts.size)

        // Dedupe key was NOT advanced: a fresh guest copy retries immediately.
        writeResult = true
        controller.onGuestClipboardPolled("fresh")
        assertEquals(ClipboardSyncController.MAX_WRITE_RETRIES + 1, writeAttempts.size)
        assertEquals("fresh", writeAttempts.last())
    }

    @Test
    fun emptyOrNullGuestTextIsIgnored() {
        controller.onGuestClipboardPolled(null)
        controller.onGuestClipboardPolled("")
        assertTrue(writeAttempts.isEmpty())
    }

    @Test
    fun newerGuestCopyReplacesPendingText() {
        focus = false
        controller.onGuestClipboardPolled("first")
        controller.onGuestClipboardPolled("second") // latest guest copy wins
        focus = true
        controller.onGuestClipboardPolled(null)
        assertEquals(listOf("second"), writeAttempts)
    }

    // --- Cross-direction independence + races ------------------------------

    @Test
    fun directionsAreIndependent() {
        // Android -> guest: push "same".
        hostText = "same"
        controller.onHostClipboardChanged()
        assertEquals(listOf("same"), pushAttempts)

        // Guest -> Android: the guest copies the SAME text — must NOT be
        // suppressed by the Android->guest dedupe key (old shared-key bug).
        controller.onGuestClipboardPolled("same")
        assertEquals(listOf("same"), writeAttempts)

        // Guest -> Android: pull "other" (that direction's dedupe key advances).
        controller.onGuestClipboardPolled("other")
        assertEquals(listOf("same", "other"), writeAttempts)

        // Android -> guest: the host clipboard changes to "other" — must NOT be
        // suppressed by the guest->Android dedupe key.
        hostText = "other"
        controller.onHostClipboardChanged()
        assertEquals(listOf("same", "other"), pushAttempts)
    }

    @Test
    fun focusGainSkipsForcePushWhileGuestCopyPending() {
        focus = false
        controller.onGuestClipboardPolled("guest-copy") // pending, deferred

        // Focus regained: the guest copy is the fresher action — do NOT clobber
        // it with the (stale) host clipboard; the poll tick writes it instead.
        hostText = "stale-host"
        focus = true
        controller.onWindowFocusGained()
        assertTrue(pushAttempts.isEmpty())

        controller.onGuestClipboardPolled(null)
        assertEquals(listOf("guest-copy"), writeAttempts)
        assertTrue(pushAttempts.isEmpty()) // the guest keeps its own copy
    }

    @Test
    fun externalHostChangeAbandonsPendingGuestTextAndFreshCopyResetsFlag() {
        focus = false
        controller.onGuestClipboardPolled("guest-copy") // pending, deferred

        // An external app copies to the Android clipboard while the guest copy
        // is pending. The listener fires; the read returns null (no focus).
        hostText = "external-copy"
        controller.onHostClipboardChanged()
        assertTrue(pushAttempts.isEmpty())
        assertTrue(writeAttempts.isEmpty())

        // Focus regained: the external change IS newer, so the force push runs
        // (guest converges on the external value)...
        focus = true
        controller.onWindowFocusGained()
        assertEquals(listOf("external-copy"), pushAttempts)

        // ...and the poll tick abandons the stale pending guest copy (no write).
        controller.onGuestClipboardPolled(null)
        assertTrue(writeAttempts.isEmpty())

        // The race flag was reset: a fresh guest copy (happened AFTER the
        // external change) is written normally.
        controller.onGuestClipboardPolled("guest-copy-2")
        assertEquals(listOf("guest-copy-2"), writeAttempts)
    }
}
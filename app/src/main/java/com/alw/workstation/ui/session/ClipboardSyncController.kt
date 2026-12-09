package com.alw.workstation.ui.session

import android.util.Log

/**
 * TASK-064: bi-directional Android ClipboardManager <-> guest Wayland clipboard sync
 * state machine.
 *
 * The previous inline implementation (TASK-031) lost clipboard text in two ways, both
 * surfacing as "clipboard lost when switching apps":
 *
 * 1. ONE dedupe key was shared by both directions, so a sync in one direction could
 *    suppress a pending sync in the other direction even though the far end never
 *    received the text.
 * 2. The guest -> Android path marked the text "synced" BEFORE
 *    [android.content.ClipboardManager.setPrimaryClip] actually succeeded, and swallowed
 *    failures in `runCatching`. On Android 10+ `setPrimaryClip` is a silent no-op when
 *    the app lacks window focus (no exception) — so a guest copy landing during an app
 *    switch was marked synced and never retried.
 *
 * Rules enforced here:
 * - Dedupe state is per direction ([lastPushedToWayland] / [lastPulledToAndroid]); a
 *   sync in one direction never suppresses the other.
 * - Guest -> Android: the pending text is held across poll ticks until the write
 *   VERIFIABLY succeeds (window focus + `setPrimaryClip` + read-back). No-focus defers
 *   the write (retried every tick) and never advances the dedupe key. A bounded streak
 *   ([MAX_WRITE_RETRIES]) drops a pathologically failing write with a log instead of
 *   churning forever.
 * - Android -> guest: the clipboard-changed listener pushes only when the text differs
 *   from the last successfully dispatched push. Window-focus gain (and lifecycle resume,
 *   which callers route through [onWindowFocusGained]) FORCE re-pushes the host
 *   clipboard even when it matches the previous round, so the guest can never be left
 *   without the host clipboard after an app switch — except while a guest copy is
 *   pending and no newer external host change occurred (then the guest copy is the
 *   fresher action: the force push is skipped and the poll tick writes the pending text
 *   to Android instead).
 * - External-change race: if the host clipboard changes while a guest copy is pending,
 *   the external action is newer — the pending text is abandoned on the next poll tick
 *   (logged). A fresh guest copy resets the race flag.
 *
 * All side effects are lambda-injected so the state machine is unit-testable without
 * Android framework classes ([android.util.Log] is the only framework touch; the app
 * module runs unit tests with `isReturnDefaultValues = true`).
 */
class ClipboardSyncController(
    private val readHostClipboard: () -> String?,
    private val writeHostClipboard: (String) -> Boolean,
    private val pushToGuest: (String) -> Boolean,
    private val hasWindowFocus: () -> Boolean = { true },
) {
    /** Last host text successfully dispatched to the guest (Android -> guest dedupe). */
    private var lastPushedToWayland: String? = null

    /** Last guest text verifiably written to the Android clipboard (guest -> Android dedupe). */
    private var lastPulledToAndroid: String? = null

    /** Guest text awaiting a verified Android write (held across poll ticks). */
    private var pendingGuestText: String? = null

    /** Set when the host clipboard changed externally while a guest copy was pending. */
    private var hostClipboardChangedExternally = false

    /** Consecutive failed Android writes for the current pending text. */
    private var failedWriteStreak = 0

    /**
     * Android clipboard changed ([android.content.ClipboardManager.OnPrimaryClipChangedListener]):
     * push host -> guest, deduped against the last successful push. When a guest copy is
     * pending, this change marks the race flag — the external action is the newer user
     * action and the pending text will be abandoned by [onGuestClipboardPolled].
     */
    fun onHostClipboardChanged() {
        if (pendingGuestText != null) {
            hostClipboardChangedExternally = true
        }
        pushHostToGuest(force = false)
    }

    /**
     * Window focus gained — also used for lifecycle ON_RESUME. Force re-pushes the host
     * clipboard even when it matches the previous round: the guest side may have lost
     * the selection while the app was away, and the dedupe key must not block
     * re-establishment. Skipped while a guest copy is pending with no newer external
     * host change — the guest copy is the fresher action and must not be clobbered by
     * the (stale) host clipboard; the poll tick writes it to Android instead.
     */
    fun onWindowFocusGained() {
        if (pendingGuestText != null && !hostClipboardChangedExternally) return
        pushHostToGuest(force = true)
    }

    private fun pushHostToGuest(force: Boolean) {
        val text = readHostClipboard()
        if (text.isNullOrEmpty()) return
        if (!force && text == lastPushedToWayland) return
        if (pushToGuest(text)) {
            lastPushedToWayland = text
        }
    }

    /**
     * One tick of the guest -> Android poll loop. [guestText] is whatever the native
     * side just reported (null/empty = no new guest selection). A fresh guest text
     * replaces the pending one (latest wins) and resets the race flag — it happened
     * after any earlier external host change. The pending text is then held until the
     * Android write verifiably succeeds; while the app lacks window focus the write is
     * deferred (retried next tick) and the dedupe key does NOT advance.
     */
    fun onGuestClipboardPolled(guestText: String?) {
        if (!guestText.isNullOrEmpty() && guestText != lastPulledToAndroid) {
            pendingGuestText = guestText
            failedWriteStreak = 0
            hostClipboardChangedExternally = false
        }
        val pending = pendingGuestText ?: return

        if (hostClipboardChangedExternally) {
            // An external Android clipboard action is newer than the pending guest
            // copy; abandon it (the host clipboard + a forced re-push converge the
            // guest side on the external value).
            Log.i(TAG, "abandoning pending guest clipboard text — external host clipboard change is newer")
            pendingGuestText = null
            hostClipboardChangedExternally = false
            failedWriteStreak = 0
            return
        }
        if (pending == lastPulledToAndroid) {
            pendingGuestText = null
            return
        }
        if (!hasWindowFocus()) return // no focus: hold and retry on the next tick

        if (writeHostClipboard(pending)) {
            lastPulledToAndroid = pending
            pendingGuestText = null
            failedWriteStreak = 0
        } else {
            failedWriteStreak++
            if (failedWriteStreak >= MAX_WRITE_RETRIES) {
                Log.w(
                    TAG,
                    "guest->android clipboard write failed $failedWriteStreak consecutive times; " +
                        "dropping pending text (dedupe key NOT advanced — a fresh guest copy retries)"
                )
                pendingGuestText = null
                failedWriteStreak = 0
            }
        }
    }

    companion object {
        private const val TAG = "AlwClipboardSync"

        /** Safety valve: consecutive failed writes for the same pending text before dropping. */
        const val MAX_WRITE_RETRIES = 5
    }
}
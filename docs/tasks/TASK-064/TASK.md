# TASK-064 — Clipboard Lost When Switching Apps (Android ↔ Hyprland/guest)

**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Bug fix (Kotlin sync state machine + C++ clipboard state/relay logging), unit tests, on-device install + verification
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** OpenCode / local Linux + `adb -s d370854b` (Xiaomi Pad 8)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `app/src/main/java/com/alw/workstation/ui/session/SessionSurfaceScreen.kt`,
new `app/src/main/java/com/alw/workstation/ui/session/ClipboardSyncController.kt`,
`bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/WaylandServerManager.kt` (clipboard method only),
`bridge/wayland/src/main/cpp/wayland_protocol.cpp`,
`bridge/wayland/src/main/cpp/wayland_clipboard_relay.cpp`,
`bridge/wayland/src/main/cpp/wayland_server.cpp` (client-disconnect clipboard cleanup only),
new `app/src/test/java/com/alw/workstation/ui/session/ClipboardSyncControllerTest.kt`,
`TASKS.md`, `docs/tasks/TASK-064/**`
**Risk:** Medium (clipboard sync paths only; input/display paths untouched)
**Priority:** **P1** (daily-driver clipboard loss across app switches)
**Status:** **Done** (2026-12-09 — fix + 13 unit tests + device verification complete; host↔guest round-trip + app-switch persistence device-verified, evidence §5–§7)
**Depends on:** TASK-031 (clipboard architecture — `wl_data_device` server side + relay); TASK-063 (device workflow precedent)

---

## 1. Problem statement

User report (2026-12-09): clipboard text copied on Android does not reliably paste into the
guest terminal (kitty), and the guest clipboard is "lost when switching apps". Read-only
diagnosis (same day, device `d370854b`) ruled out the protocol layer:

- Hyprland advertises `wl_seat`, `wl_data_device_manager`, `zwlr_data_control_manager_v1`,
  `ext_data_control_manager_v1` — the relay can bind.
- A live bind probe (`tclip_bindtest`, since cleaned up) proved the relay's wire encoding
  (`wl_registry.bind [name, iface, version, id]` + `get_data_device [devId, seat]`) is
  accepted by the compositor with zero `wl_display.error`.
- Core `wl_data_device_manager.get_data_device = (id, seat)` matches the bridge server parse.

The losses live in the **sync state machines**, not the protocol.

## 2. Root causes (read-first trace)

### P2 — `SessionSurfaceScreen.kt` (Kotlin sync triggers + dedupe)

1. **Shared dedupe key across directions.** `lastSyncedClipboard[0]` guarded BOTH the
   Android→guest push (`pushAndroidToWayland`) and the guest→Android poll loop. A value
   synced in one direction suppressed the other direction even though the far end never
   received it.
2. **Dedupe marked before the write succeeded.** The poll loop set
   `lastSyncedClipboard[0] = guestText` *before* `cm.setPrimaryClip(...)` and wrapped the
   write in `runCatching` that swallowed failures. On Android 10+ `setPrimaryClip` is a
   **silent no-op when the app lacks window focus** (no exception). Exactly the
   "switching apps" moment: the guest copy was marked synced, the write never landed, and
   no retry ever happened → text lost.
3. **No focus gating.** The write was attempted regardless of `hasWindowFocus()`.
4. **Android→guest push stranded by native dedupe.** `WaylandSurfaceServer::setHostClipboard`
   early-returned when `(mime, data)` equalled the server state — *before*
   `m_clipboardRelay.notifyHostClipboard(...)`. A focus/resume re-push of identical text
   (the "return to app" case) never reached the relay → Hyprland selection not re-established.

### P1 — `wayland_protocol.cpp` (server-side clipboard state)

5. **`set_selection(NULL)` half-clears state.** A guest client clearing its selection
   (`wl_data_device.set_selection(0, serial)`) wiped `m_clipboardMime`/`m_clipboardBytes`
   without touching `m_clipboardDirtyForHost` and without notifying Android:
   - the Android clipboard kept stale text,
   - `broadcastClipboardOfferLocked` early-returns on empty mime, so no new guest client
     received an offer until the next `setHostClipboard`,
   - a host clipboard **just pushed** from Android was destroyed by an unrelated guest clear.
6. **Dangling active data-source on client disconnect.** `m_activeDataSourceClientFd` /
   `m_activeDataSourceId` were never reset when the owning client disconnected
   (`WaylandClient::cleanup()` clears per-client sets but not the server-level tracking),
   leaving the next `set_selection` comparing against a dead fd/id.
7. **No liveness logs.** Relay connect/bind logs existed but were rotated out of the
   logcat buffer (per-message `Dispatching Wayland msg` spam); nothing logged the moment a
   host clipboard actually reached `wayland-1`, so liveness could not be confirmed.

## 3. Fix

### 3.1 `ClipboardSyncController` (new, `ui/session`) — P2 state machine

Pure Kotlin state machine (lambda-injected, unit-testable):

- **Per-direction dedupe:** `lastPushedToWayland` (Android→guest) and `lastPulledToAndroid`
  (guest→Android) — a sync in one direction never suppresses the other.
- **Guest→Android:** pending text is held across poll ticks until `writeHostClipboard`
  **verifiably** succeeds (window focus + `setPrimaryClip` + read-back compare). No-focus
  defers (retried each tick, dedupe key NOT advanced). A bounded streak
  (`MAX_WRITE_RETRIES = 5`) drops a pathologically failing write with a log instead of
  churning forever.
- **Android→guest:** `OnPrimaryClipChangedListener` pushes only when the text differs from
  the last successfully dispatched push. **Window-focus gain and lifecycle resume force a
  re-push even when the text matches the previous round**, so the guest can never be left
  without the host clipboard after an app switch — except while a guest copy is pending and
  no newer external host change occurred (then the guest copy is the fresher action: the
  force push is skipped and the poll tick writes the pending text to Android instead).
- **External-change race:** if the host clipboard changes (listener fires) while a guest
  copy is pending, the external action is newer → the pending text is abandoned on the next
  poll tick (logged); a fresh guest copy resets the race flag.

### 3.2 `wayland_protocol.cpp` — P1 + relay liveness

- `set_selection(0)`: reset **only** the active-source tracking; the shared clipboard state
  is preserved (documented: the bridge treats the clipboard as a last-content cache; a
  guest clear must not purge a just-pushed host clipboard; mirroring a real clear to Android
  would need `ClipboardManager.clearPrimaryClip()` — API 33 > minSdk 29 — deferred).
- `setHostClipboard`: **always** `m_clipboardRelay.notifyHostClipboard(...)` (idempotent
  re-set of the Hyprland selection), even when the server-side state is unchanged; adds a
  concise INFO log.
- `onGuestClipboardData`: INFO log when a guest selection actually arrives.
- Client disconnect (`wayland_server.cpp`): reset `m_activeDataSourceClientFd`/`m_activeDataSourceId`
  when the dead client owns the active source.

### 3.3 `wayland_clipboard_relay.cpp` — liveness logging

- `notifyHostClipboard`: INFO log when a host clipboard is queued (bytes).
- `pushSelectionToCompositor`: WARN log on early return (not bound yet), INFO log when the
  selection is actually pushed to the compositor (bytes + srcId) — the logcat marker that
  proves host→guest delivery to `wayland-1`.
- Existing connect/bind/disconnect logs kept (connect → bind → queue → push chain is now
  complete and greppable under tag `ALW::WaylandBridgeNative`).

### 3.4 `WaylandServerManager.setHostClipboardText`

Returns `Boolean` (true when dispatched to the native server) so the controller only
advances `lastPushedToWayland` on a real dispatch.

## 4. Acceptance criteria

- **AC-01** Unit: per-direction dedupe independence (a push does not suppress a pull of the
  same text and vice versa).
- **AC-02** Unit: guest→Android write failure (no focus / failing write) does NOT advance
  `lastPulledToAndroid`; the pending text is retried until it verifiably lands; retry cap
  drops a pathologically failing write with a log.
- **AC-03** Unit: window-focus gain (and resume) force re-pushes the host clipboard even
  when unchanged; the force push is skipped while a guest copy is pending with no newer
  external host change; an external host change during a pending guest copy abandons the
  pending text.
- **AC-04** Gate: `./gradlew test assembleDebug` BUILD SUCCESSFUL, 0 failures
  (stop rule: 2 attempts).
- **AC-05** Device: `adb -s d370854b install -r` + session restart clean; logcat shows the
  full relay liveness chain (`ClipboardRelay connected to .../wayland-1` →
  `bound zwlr_data_control_device_v1` → `host clipboard queued` → `selection pushed to
  compositor`).
- **AC-06** Device: host→guest — text copied on Android reaches the Hyprland selection
  (`wl-paste` in guest returns it) and survives an app switch round-trip (focus loss +
  regain does not strand it; forced re-push log visible).
- **AC-07** Device: guest→host — `wl-copy` in guest lands in the Android clipboard
  (`dumpsys clipboard`) even when the copy happens while the app is not focused, and is
  not lost across focus switches.
- **AC-08** Docs: evidence recorded in `docs/tasks/TASK-064/evidence/`; `TASKS.md` updated
  (result linked to TASK-031 AC-02/AC-07 context); commit pushed to `origin/main`
  (`.commandcode/` left untracked as before).

## 5. Verification plan

1. `./gradlew test assembleDebug` (0 failures; 2-attempt stop rule).
2. `adb -s d370854b install -r app/build/outputs/apk/debug/app-debug.apk`.
3. Relaunch app + restart session (user-authorized); confirm Hyprland alive.
4. Logcat (tag `ALW::WaylandBridgeNative`): relay connect/bind chain after session start.
5. Guest→host: `wl-copy "TASK064..."` in guest (run_ldfast.sh pattern, `WAYLAND_DISPLAY=wayland-1`)
   → wait for poll → `dumpsys clipboard` shows the text; repeat with the app backgrounded
   (focus loss) → text still lands after refocus.
6. Host→guest: set the Android clipboard (probe `cmd clipboard` / `service call clipboard`
   availability on-device; fallback: user-performed copy) → `wl-paste` in guest returns it;
   switch away and back → still present (forced re-push log).
7. Cleanup: remove any temp probe artifacts from the device.

## 6. Results (2026-12-09)

| Criterion | Result | Evidence |
|---|---|---|
| AC-01 per-direction dedupe independence | **PASS** — 13 unit tests green (`directionsAreIndependent` + 12 more) | §1 |
| AC-02 no dedupe advance on failed/deferred guest write; retry + cap | **PASS** — deferral/retry/cap unit tests green | §1 |
| AC-03 focus/resume force re-push; pending-skip; external-change abandonment | **PASS** — force-repush / pending-skip / abandonment / race-reset unit tests green | §1 |
| AC-04 gate `./gradlew test assembleDebug` | **PASS** — BUILD SUCCESSFUL first attempt, 372 tests 0 failures (stop rule respected) | §1 |
| AC-05 device install + relay liveness chain in logcat | **PASS** — connected → bound → queued → pushed; `unchanged=1` re-push reaches relay (the fix) | §2, §3 |
| AC-06 host→guest reaches Hyprland + survives app switch | **PASS** — 63-byte session-start push read back by zwlr probe; guest-clear → empty → re-focus → **re-established** | §5, §7 |
| AC-07 guest→host lands in Android clipboard incl. focus loss | **PASS** — 26-byte probe copy → `guest selection received` → listener + read-back fingerprint | §6 |
| AC-08 docs + evidence + commit/push | **PASS** — this file + evidence + board updated; pushed to `origin/main` | §8 |

**Notes:** P1 runtime path (`wl_data_device.set_selection(NULL)` on `wayland-0`) not
exercised on-device (Hyprland is not a `wl_data_device` client there) — verified by code
review; mirroring a real guest *clear* to Android deferred (API 33 > minSdk 29). Probe
artifacts cleaned; `run_ldfast.sh` lib-dir repair kept (`.bak-pre-t064`). USB `d370854b`
was not attached — wireless `192.168.51.161:5555` (same tablet) used.

**Evidence:** [evidence/device-verification-2026-12-09.md](evidence/device-verification-2026-12-09.md)
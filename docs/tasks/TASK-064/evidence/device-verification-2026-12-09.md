# TASK-064 evidence — device verification (2026-12-09)

Device: Xiaomi Pad 8 (Android 16, `25097RP43G`). **USB serial `d370854b` was not attached**
at verification time; the wireless path `192.168.51.161:5555` (same tablet, confirmed via
`ro.product.model`) was used for all device operations. User-authorized: build,
`adb install -r`, session restart, clipboard probes.

## 1. Build gate (AC-04)

```
./gradlew test assembleDebug   →  BUILD SUCCESSFUL (first attempt; 2-attempt stop rule respected)
```

Test totals (testDebugUnitTest XML): app 79, bridge/wayland 66, core/proot 151,
core/session 76 → **372 tests, 0 failures, 0 errors**. New
`ClipboardSyncControllerTest`: **13 tests, 0 failures** (per-direction dedupe, verified
write deferral/retry, retry cap, forced re-push, pending-skip while guest copy fresh,
external-change abandonment, race-flag reset).

## 2. Install + session restart

```
adb -s 192.168.51.161:5555 install -r app/build/outputs/apk/debug/app-debug.apk  → Success
```

Reinstall rotated the APK lib dir (known behavior) → `files/run_ldfast.sh` repaired
(old `~~f8ijv0…` → new `~~FJVClFHC…`, 3 refs; backup kept at `run_ldfast.sh.bak-pre-t064`).
App relaunched (`am start`), session started via dashboard "Launch GUI" tap
(`input tap 2908 400`); `Welcome to Hyprland!` logged 23:20:49.663.

## 3. Relay liveness chain (AC-05) — logcat tag `ALW::WaylandBridgeNative`

```
23:20:49.315  Clipboard: setHostClipboard from Android (mime=text/plain;charset=utf-8, 63 bytes, unchanged=0)
23:20:49.315  ClipboardRelay: host clipboard queued (mime=text/plain;charset=utf-8, 63 bytes)
23:20:49.415  Clipboard: setHostClipboard from Android (… 63 bytes, unchanged=1)   ← focus-gain force re-push
23:20:49.415  ClipboardRelay: host clipboard queued (… 63 bytes)                   ← relay notified DESPITE unchanged (the fix)
23:20:49.915  ClipboardRelay connected to /data/user/0/com.alw.workstation/files/fakefs/tmp/rt/wayland-1
23:20:50.120  ClipboardRelay bound zwlr_data_control_device_v1 (devId=6)
23:20:50.120  ClipboardRelay: selection pushed to compositor via zwlr_data_control (… 63 bytes, srcId=7)
```

Full chain visible: **connected → bound → queued → pushed**. The `unchanged=1` pair at
.415 proves the `setHostClipboard` fix: identical re-pushes now reach the relay (old code
early-returned before `notifyHostClipboard`).

## 4. Probe tool

No wl-clipboard in the guest rootfs → built `t064clip` in-guest (gcc via
`run_ldfast.sh`, `_GNU_SOURCE`/zwlr encoding mirrored from the relay): modes
`copy <text>` / `paste` / `clear` (set_selection(NULL)). Two probe bugs fixed during
iteration (registry-global parse guard `12+padded`; copy mode must ignore device
selection events). Probe artifacts removed from the device after verification (§8).

## 5. Host → guest (AC-06)

At session start the Android clipboard held **63 bytes** (a fish-shell MOTD fragment from
an earlier session). The relay pushed it (`srcId=7`, §3). Probe `paste` (zwlr read of the
live Hyprland selection) returned exactly **63 bytes** — the host clipboard reached the
compositor. (`wc -c` = 63.)

## 6. Guest → host (AC-07)

```
t064clip copy TASK064-G2H-PROBE-20261209   →  (copied 26 bytes to selection)
23:28:39.382  Clipboard: guest selection received from relay (mime=text/plain;charset=utf-8, 26 bytes)
23:28:39.546  Clipboard: setHostClipboard from Android (… 26 bytes, unchanged=1)
23:28:39.547  ClipboardRelay: selection pushed to compositor via zwlr_data_control (… 26 bytes, srcId=8)
```

Chain: probe sets Hyprland selection → relay observes + hands data to the server →
poll loop writes the Android clipboard (app focused) → **Android listener fired and the
read-back returned the 26-byte text** (proves `setPrimaryClip` landed — a silent no-focus
failure would have produced no listener event and no read-back) → controller pushed the
text back to the guest; `unchanged=1` + relay notify = the re-push fix; the feedback loop
converged (no repetition beyond srcId=8).

## 7. App-switch persistence + guest-clear recovery (the reported bug)

**Focus cycle** (HOME → `am start` back):

```
23:29:00.246/.276  setHostClipboard (26 bytes, unchanged=1) ×2   ← ON_RESUME + focus-gain force re-push
                   host clipboard queued ×2 → selection pushed (srcId=9, srcId=10)
```

**Guest clear + recovery** (decisive):

```
t064clip clear  → (selection cleared)
t064clip paste  → (selection empty)
[HOME → am start]
23:29:14.844/.858  forced re-push (26 bytes, unchanged=1) ×2 → selection pushed (srcId=11, srcId=12)
t064clip paste  → TASK064-G2H-PROBE-20261209        ← selection RE-ESTABLISHED from the Android clipboard
```

A guest-side selection loss no longer strands the session: re-entering the app re-pushes
the Android clipboard to the compositor even when the server state is unchanged.

## 8. Notes, limitations, cleanup

- **P1 runtime path not exercised:** `wl_data_device.set_selection(NULL)` on `wayland-0`
  requires a `wl_data_device` client of the bridge server; Hyprland does not act as one on
  this device (wayland-0 carried a single connection). The P1 fix (preserve shared state
  on guest NULL selection; disconnect cleanup of `m_activeDataSource*`) is verified by
  code review + unit-level reasoning only. The guest-clear path that IS live (relay →
  Hyprland selection(0)) is ignored by the relay by design (non-destructive), consistent
  with the fix intent.
- Mirroring a real guest clipboard *clear* to Android remains deferred
  (`ClipboardManager.clearPrimaryClip()` — API 33 > minSdk 29).
- The test overwrote the Android clipboard (63-byte fish MOTD fragment → probe string);
  the fragment was terminal junk, not user data. User can re-copy what they need.
- **User-optional interactive check:** with the session running, open a guest terminal,
  copy on Android, Ctrl+Shift+V in the terminal — selection re-push on focus makes this
  work (mechanism verified via the zwlr probe, which reads the same selection kitty does).
- Cleanup: `t064clip.c` + `t064clip` removed from the guest rootfs;
  `/data/local/tmp/alw_t064_uidump.xml` removed. `run_ldfast.sh` repair kept (session
  helper) with `.bak-pre-t064` backup. Session left running on the new build.
# TASK-041 / SUBTASK-2 — Physical Mouse (`SOURCE_MOUSE`): hover/click scale parity + `BUTTON_SECONDARY`→`BTN_RIGHT`

**Owner:** worker (Bonsai 2.5) · **Harness:** local Linux + `adb -s d370854b`
**Prerequisites:** SUBTASK-1 (fresh preload deployed, baseline matrix P7/P8 recorded)
**Branch:** `main` (uncommitted TASK-041 WIP — preserve it)

## Goal

A physical USB/Bluetooth mouse on the Pad 8 must behave with desktop parity under the LD_FAST
session: hover and click land on the **same** guest logical coordinate, right-click emits
`BTN_RIGHT` (273), and wheel scroll never becomes a click. Fix or finish the Kotlin input
bridge only.

## What the uncommitted WIP already covers (do not redo)

`bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/InputDispatcher.kt` (mtime
2026-11-28 23:15, included in the installed APK) already:

- divides absolute pointer coordinates by the surface scale (`dispatchMouseEvent(event, w, h)`
  → `viewScale()` = `surfaceScale`, fed by `DashboardViewModel.startSession()` via
  `inputDispatcher?.configureSurfaceScale(scale)`);
- maps Android `BUTTON_PRIMARY/SECONDARY/TERTIARY/BACK/FORWARD` → evdev `272/273/274/275/276`
  (`androidButtonToEvdev`);
- returns early on `ACTION_SCROLL` (wheel can no longer be reinterpreted as a click);
- forwards `AXIS_RELATIVE_X/Y` deltas raw via `sendPointerDelta`;
- has unit tests for scale division, `BUTTON_SECONDARY→273`, scroll isolation in
  `InputDispatcherTest.kt`.

Bridge side is consistent: `wayland_bridge.cpp sendPointerButton()` accepts both the Android
bit values (1/2/4/8/16) and evdev codes (272/273/…) and emits proper `BTN_*`. Its
`m_pointerState.buttonMask` bookkeeping is self-contained.

## Remaining gaps to diagnose (priority order)

1. **Hover vs click scale parity.** If HyperOS delivers mouse clicks as *touch* (`toolType`
   `FINGER` through `onTouchEvent`) or if some mouse events carry `AXIS_RELATIVE_X/Y`,
   coordinates bypass the `/scale` division (`dispatchTouchEvent` sends raw view pixels;
   relative deltas are sent raw) → hover lands correctly but clicks teleport (or vice versa)
   at scale 1.6. Symptom signature: cursor drifts by exactly ×1.6 only on press/release.
2. **Right-click.** Confirm end-to-end that `BUTTON_SECONDARY` reaches the guest as `273`
   and produces a context menu, and is not routed into the scroll path.

## Allowed Files

You may touch ONLY:

- `bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/InputDispatcher.kt`
- `bridge/wayland/src/test/java/com/alw/workstation/bridge/wayland/InputDispatcherTest.kt`
- `bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/WaylandSurfaceView.kt`
  (ONLY if the root cause is event routing/scale feeding, not dispatcher math)
- `app/src/main/java/com/alw/workstation/ui/dashboard/DashboardViewModel.kt`
  (ONLY the `configureSurfaceScale` call site)

**Forbidden:** `wayland_bridge.cpp`, `pty_bridge.cpp`, any file in `core/`, `libvfs_preload.c`,
`TASKS.md`, `TASK-041/TASK.md`. If evidence points at a native/C++ fix, **STOP and report**
(SUBTASK-2 is Kotlin-only by design).

## On-Device Harness Rule (MANDATORY)

- EVERY device command must be `adb -s d370854b shell run-as com.alw.workstation …`, optionally
  `sh files/run_ldfast.sh '<guest command>'` for guest execution.
- `files/run_ldfast.sh` execs the guest `/bin/bash` — ALWAYS pass a guest command; NEVER pass
  the host `/system/bin/sh` (or any bionic binary) as the guest command.
- NEVER extract the rootfs to `/data/local/tmp`; NEVER use the NDK to build guest artifacts.
- Single-file staging via `adb push /data/local/tmp/` + `run-as cp` is permitted.

## Work Plan

1. Reproduce with injection (no human needed): with the LD_FAST Hyprland session live, drive the
   cursor with mouse-source events and read back the guest cursor position:
   ```bash
   adb -s d370854b shell input mouse move 800 600      # repeat for a grid of points
   ```
   then read the guest cursor: `hyprctl cursorpos` executed in-session (kitty terminal or the
   `files/run_hyprctl.sh` helper). Expected with scale 1.6: `800/1.6=500 600/1.6=375` logical.
   A returned `800 600` (or ×1.6 mismatch only on press) identifies the broken path.
2. Instrument temporarily (Log.d) in `dispatchMouseEvent`/`dispatchTouchEvent` to log
   `toolType`, `actionMasked`, `source`, x/y and whether the absolute or relative branch ran —
   for hover AND for `input mouse tap`. Remove the logging before finishing.
3. Apply the minimal fix for the diagnosed gap, e.g.:
   - divide relative deltas by the same `viewScale()` (or suppress the relative branch when
     pointer capture is not active), so hover/click/delta all use one coordinate space;
   - if clicks arrive as touch, route `toolType == FINGER` events that carry
     `SOURCE_MOUSE`/`SOURCE_CLASS_POINTER` mouse flags into `dispatchMouseEvent` instead of
     `dispatchTouchEvent` (keep finger-touch behavior for real fingers intact).
4. Add/adjust unit tests in `InputDispatcherTest.kt` for the fixed behavior.

## Pass/Fail Verification

- `./gradlew :bridge:wayland:test` → BUILD SUCCESSFUL (exit 0).
- `./gradlew :app:assembleDebug` → BUILD SUCCESSFUL; `adb -s d370854b install -r
  app/build/outputs/apk/debug/app-debug.apk` → `Success`.
- On-device grid test: for (800,600), (1600,1200), (2400,1800): `hyprctl cursorpos` returns
  `x/1.6 y/1.6` (±2 px) **after both a hover move and a click**; click target highlight lands
  under the cursor.
- Physical checklist (record in evidence): right-click opens a context menu in Hyprland/kitty;
  wheel scrolls without producing clicks; no cursor teleport on press/release.
- Regression: finger touch and stylus still dispatch correctly (tap-to-click on the dashboard,
  stylus hover if the pen is at hand).

## Stop Rule

Maximum **2 fix attempts** after the diagnosis. If scale parity or `BTN_RIGHT` still fails,
STOP and report: the raw `hyprctl cursorpos` outputs, the instrumented event log lines, and the
exact code path you believe is broken (with file:line).

## Hand-off

Append results to `docs/tasks/TASK-041/evidence/subtask1-baseline.md` under a `## SUBTASK-2`
heading (verdict per verification bullet) plus screenshots if the desktop was captured.

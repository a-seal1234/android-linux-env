# TASK-063 — Physical Mouse Click Teleport: button events must never reposition the pointer

**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Bug fix (Kotlin input bridge only — no C++/native changes), unit tests, on-device install + verification
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** OpenCode / local Linux + `adb -s d370854b` (Xiaomi Pad 8)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/InputDispatcher.kt`,
`bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/WaylandServerManager.kt` (mock-only),
`bridge/wayland/src/test/java/com/alw/workstation/bridge/wayland/InputDispatcherTest.kt`,
`TASKS.md`, `docs/tasks/TASK-063/**`
**Risk:** Low–Medium (SOURCE_MOUSE path only; touch/stylus/trackpad paths untouched)
**Priority:** **P1** (desktop-parity blocker for physical mouse usage)
**Status:** **Done** (2026-12-09 — fix + unit tests + device verification complete; physical-mouse click confirmation **user-confirmed PASS** — no warp, evidence §5.5)
**Depends on:** TASK-041 SUBTASK-2 (hover/click scale parity — prior fix, kept intact)

---

## 1. Problem statement

User report (2026-12-09, physical mouse on Xiaomi Pad 8): moving a real mouse works normally,
but **the instant a mouse button is pressed the guest cursor warps to a different position**.
Only physical mice exhibit it — the glass trackpad overlay, finger touch, and stylus are fine.

## 2. Read-first trace (SOURCE_MOUSE path only)

### 2.1 `WaylandSurfaceView.kt`

- `onHoverEvent` / `onGenericMotionEvent` / `onTouchEvent` / `onCapturedPointerEvent` all call
  `flushPendingMotion()` before `inputDispatcher.handleMotionEvent(event, width, height)` —
  the Kotlin-side VSync coalescing queue is therefore always committed before a click is
  dispatched. ✔ (no change needed)
- `isCoalesceableMotion` only coalesces `ACTION_MOVE`/`ACTION_HOVER_MOVE` for
  FINGER/STYLUS/ERASER tool types — button actions are never coalesced. ✔

### 2.2 `InputDispatcher.kt` — `dispatchMouseEvent` (root cause)

```kotlin
if (dx != 0f || dy != 0f) {
    serverManager.sendPointerDelta(dx / scale, dy / scale)
} else {
    serverManager.sendPointerAbsolute(event.x / scale, event.y / scale)   // ← BUG
}
```

Every mouse-source event with `dx == dy == 0` repositions the pointer to the event's
`x/y / scale`. For a **real mouse**, clicks arrive as:

1. `ACTION_BUTTON_PRESS` / `ACTION_BUTTON_RELEASE` via `onGenericMotionEvent`
   (standard AOSP delivery — documented: "not a touch event … delivered to
   `View.onGenericMotionEvent`"), and/or
2. touch-like `ACTION_DOWN` / `ACTION_UP` via `onTouchEvent` (OEM stacks such as HyperOS;
   the on-device SUBTASK-2 logcat already showed `input mouse tap` injecting
   `actionMasked=0/1`, `source=8194` (SOURCE_MOUSE), `toolType=3` (TOOL_TYPE_MOUSE)).

All four actions carry `dx == dy == 0`, so all four take the **absolute branch** and call
`sendPointerAbsolute(event.x / scale, event.y / scale)`. The x/y of a button-transition event
is **not** guaranteed to equal the live guest cursor position:

- **Pointer-capture mode (`GAMING_RAW`, `onCapturedPointerEvent`):** movement is delivered as
  relative deltas that the native side *accumulates* into `m_pointerState`
  (`wayland_input.cpp sendPointerMotion`). A captured `ACTION_DOWN`/`ACTION_UP` carries raw
  View-space coordinates that lag (or no longer correspond to) the accumulated position —
  re-sending them as absolute overwrites the accumulated cursor → warp.
- **Non-capture mode:** button-transition events can carry stale/zero or differently-transformed
  coordinates (the platform gives no guarantee that non-hover pointer-event x/y match the
  current pointer position; injected `input mouse tap` events happen to carry fresh
  coordinates, which is why the SUBTASK-2 headless verification saw no warp — a false
  negative that only a real mouse exposes).

Result: on every press/release the guest cursor is re-anchored to the button event's x/y →
**teleport on click**. Trackpad overlay (`GlassTrackpadPanel` → `sendPointerDelta`/
`sendPointerButton` directly), finger touch (`dispatchTouchEvent`) and stylus
(`dispatchStylusEvent`) never pass through this branch → unaffected, matching the report.

### 2.3 `wayland_input.cpp`

- `sendPointerButton` already calls `flushPointerMotion()` **before** emitting the button, so
  the last committed hover motion always precedes the button in the wl_pointer stream. ✔
  (no change needed — the ordering guarantee the fix relies on already exists)
- `sendPointerAbsolute` / `sendPointerMotion` set `m_pendingPointerMotion` and dispatch on
  VSync (or immediately when no VSync clock exists). ✔

## 3. Fix

`InputDispatcher.dispatchMouseEvent`: for physical-mouse button transitions
(`ACTION_DOWN`, `ACTION_UP`, `ACTION_BUTTON_PRESS`, `ACTION_BUTTON_RELEASE`) **never send an
absolute position update**. Relative deltas remain applied on every mouse event (they are
incremental and required for drag / capture-mode correctness). Position updates stay on
motion events only (`ACTION_MOVE`, `ACTION_HOVER_MOVE`, hover enter/exit, scroll) — desktop
parity: *buttons click, motion moves*.

Ordering guarantee (unchanged, already in place):

1. `WaylandSurfaceView` flushes the Kotlin coalescing queue before dispatching any click.
2. Native `sendPointerButton` flushes pending pointer motion before the button.

So the guest still sees `motion(last hover position)` → `button(press)` → … → `button(release)`.

Preserved 100%: trackpad overlay (direct `serverManager` calls), finger touch
(`dispatchTouchEvent`), stylus (`dispatchStylusEvent` incl. its pointer emulation),
wheel/scroll handling, button→evdev mapping, scale division for hover/motion, capture-mode
relative deltas, and the injected-tap `buttonState == 0` special case (click still fires —
it just no longer moves the pointer).

Test-harness note: `input mouse tap X Y` **without** a preceding `input mouse move X Y` no
longer repositions the cursor (buttons never move the pointer now). Injection-based checks
must move first, then tap — mirroring real-mouse usage (hover always precedes a click).

## 4. Acceptance criteria

- **AC-01** Unit: real-mouse sequence `HOVER_MOVE` → (`BUTTON_PRESS`/`DOWN`) → (`BUTTON_RELEASE`/`UP`)
  with stale/mismatched button-event coordinates leaves the pointer position untouched and
  still emits BTN_LEFT (272) press/release. Captured-pointer sequence (relative deltas →
  `ACTION_DOWN` with stale absolute coords) leaves the accumulated position untouched.
- **AC-02** Regression unit: drag while button held still moves the cursor (absolute MOVE and
  relative delta MOVE); hover move still positions; scroll unchanged; finger touch + stylus
  paths byte-identical behavior (existing tests green).
- **AC-03** Gate: `./gradlew test assembleDebug` BUILD SUCCESSFUL, 0 failures (stop rule: 2 attempts).
- **AC-04** Device: `adb install -r` on Xiaomi Pad 8 (USB `d370854b`), app + LD_FAST session
  restart clean, `opencode --version` in-session runs via LD_FAST without `lib_proot.so`.
- **AC-05** Device: injected `input mouse move` → `input mouse tap` (coords differing from the
  hover position) produces a click **without** warping the cursor; recorded via logcat/hyprctl
  where readable. **Physical-mouse click confirmation requires the user** (recorded explicitly).

## 5. Verification plan

1. `./gradlew test assembleDebug` (0 failures).
2. `adb -s d370854b install -r app/build/outputs/apk/debug/app-debug.apk`.
3. Relaunch app (`am start`), start session, confirm Hyprland alive (logcat / guest process list).
4. `run-as` + repaired `files/run_ldfast.sh` (APK lib dir rotates on reinstall):
   `ALW_EXEC_TRACE=1 sh files/run_ldfast.sh /usr/bin/opencode --version` → RC=0, version line,
   trace log shows `kind=1 … branch=loader` for `/usr/bin/opencode`, no `lib_proot.so`.
5. `input mouse move 800 600` then `input mouse tap 2400 1800` → guest cursor must stay at
   (500, 375) logical (hover position), click emitted; read via `hyprctl cursorpos` if the
   session signature issue (TASK-041 P9) is resolved, else record logcat evidence + manual check.
   *(Execution note: this build's `input` tool has no `mouse move` subcommand; the check was
   run as first-tap hover positioning + subsequent taps at differing coords — see evidence §5.4.
   P9 was resolved via `files/hycmd-t063.sh` — evidence §5.1.)*
6. Physical mouse: move → click → cursor must not jump. **User-performed** (no mouse attached
   to the harness); record as pending confirmation with exact steps.

## 6. Results (2026-12-09)

| Criterion | Result | Evidence |
|---|---|---|
| AC-01 real-mouse sequences (stale-coord clicks, captured-pointer) | **PASS** — 6 new tests green | §2, evidence §2 |
| AC-02 regressions (drag, hover, scroll, touch/stylus/trackpad untouched) | **PASS** — 26/26 `InputDispatcherTest`, full bridge suite green | §2, evidence §2 |
| AC-03 gate `./gradlew test assembleDebug` | **PASS** — BUILD SUCCESSFUL, 132 tests, 0 failures (stop rule respected) | evidence §3 |
| AC-04 device install + LD_FAST session + `opencode --version` no lib_proot | **PASS** — v2.1.4 RC=0, trace `kind=1 branch=loader`, `lib_proot=0` ×17 pids (pre-existing rootfs `.so` deployment gap found + closed, evidence §4.1) | evidence §4 |
| AC-05 injected click-no-warp on device | **PASS** — taps at coords differing from the live cursor position never move it (clean build, `hyprctl cursorpos`); P9 unblocked | evidence §5 |
| Physical-mouse confirmation | **PASS — user-confirmed** (2026-12-09, Thai: "เช็กให้แล้ว ใช้งานได้ละ"; mice connected: Xiaomi Focus Pen Pro Mouse + Xiaomi Mouse; no warp on click) | evidence §5.5 |

**Finding (out of scope, follow-up recommended):** pointer scale-accuracy chain — profile
`scaleFactor=1.75` (app divisor) vs guest Hyprland actual scale `1.6` (user dotfile wins over
the session lua) + native surface-local passthrough → absolute hover lands at `vx/2.8` instead
of `vx/1.6`. Pre-existing, does not affect the teleport fix (clicks never reposition) nor
hover/click parity; needs its own task + the now-unblocked cursorpos grid test. Full chain +
recommendation: evidence §7.

**Evidence:** [evidence/device-verification-2026-12-09.md](evidence/device-verification-2026-12-09.md)
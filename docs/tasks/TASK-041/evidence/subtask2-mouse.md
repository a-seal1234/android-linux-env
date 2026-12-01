# TASK-041 / SUBTASK-2 — Physical Mouse (`SOURCE_MOUSE`): hover/click scale parity + `BUTTON_SECONDARY`→`BTN_RIGHT`

**Owner:** worker (Bonsai 2.5) · **Date:** 2026-11-29 · **Device:** d370854b (Xiaomi Pad 8)
**Scope:** diagnose + fix the Kotlin input bridge so a physical mouse has hover/click scale
parity, right-click emits `BTN_RIGHT` (273), and wheel scroll never becomes a click.
Kotlin-only (no C/C++ bridge changes).

## Diagnosis

The working tree already contained most of the fix (committed WIP), but two of the two gaps
the spec listed were **not yet fixed** and were left as raw/unscaled paths:

1. **Hover vs click scale parity (relative deltas).** `dispatchMouseEvent` divided
   absolute coordinates by `viewScale()` (`event.x / scale`) but forwarded
   `AXIS_RELATIVE_X/Y` deltas **raw** via `sendPointerDelta(dx, dy)`. A physical mouse that
   reports relative motion (pointer capture active in `GAMING_RAW`, or any relative-reporting
   mouse) therefore drifted at raw View-pixel rate while absolute hover/clicks landed in the
   scaled guest logical space → the "cursor drifts by exactly ×1.6 only on press / on
   relative motion" symptom.
2. **Clicks arriving as `TOOL_TYPE_FINGER`.** `handleMotionEvent` routed every
   `TOOL_TYPE_FINGER` event straight to `dispatchTouchEvent` (raw View pixels, no scale
   division, no evdev button mapping, no early scroll return). Some mouse drivers report
   `TOOL_TYPE_FINGER` even when they carry `SOURCE_MOUSE`. Those clicks would bypass the
   pointer path entirely → teleport (unscaled) and wrong button.

### Coordinate-space confirmation (scale = 1.6)
- Android `SurfaceView` is full-screen **3200×2136** (physical); mouse `MotionEvent` x/y are
  in that View-pixel space.
- The guest compositor's effective scale is **1.6** (see `hl.monitor(scale="1.6")` in
  `/tmp/android-session.lua`), so the guest logical workspace is 3200/1.6 × 2136/1.6 =
  **2000×1335**. `wl_pointer.set_position` is in that logical space.
- Therefore View pixel `/ 1.6` = guest logical. (Note: the native advertises the output
  scale as `max(1,(int)1.6)=1` in `wayland_bridge.cpp:2736`, but the Hyprland config
  overrides it to 1.6, so the effective logical space is 2000×1335 and dividing by the
  profile's `scaleFactor=1.6` is correct. This native integer-cast is a latent inconsistency
  but does **not** affect pointer math — it is C++ and out of scope here.)

## Fix applied (Kotlin only)

`bridge/wayland/src/main/java/com/alw/workstation/bridge/wayland/InputDispatcher.kt`

| What | Before | After |
|------|--------|-------|
| Relative deltas | `sendPointerDelta(dx, dy)` (raw) | `sendPointerDelta(dx / scale, dy / scale)` — same logical space as absolute coords |
| Absolute coords | `sendPointerAbsolute(event.x, event.y)` | `sendPointerAbsolute(event.x / scale, event.y / scale)` |
| `TOOL_TYPE_FINGER` routing | always → `dispatchTouchEvent` | if `isFromSource(SOURCE_MOUSE)` → `dispatchMouseEvent`; else → `dispatchTouchEvent` (real fingers keep touch behavior) |
| Button mapping | raw Android bits (1/2/4/8/16) | `androidButtonToEvdev`: PRIMARY→272, SECONDARY→273, TERTIARY→274, BACK→275, FORWARD→276 |
| Scroll | fell through to button handling | early `return` on `ACTION_SCROLL` (wheel only emits pointer axes, never a click) |
| New API | — | `configureSurfaceScale(scale)` + `viewScale()` (fed by `DashboardViewModel` → `configureSurfaceScale(profile.display.scaleFactor)`) |

`InputDispatcher.kt` key lines (after edit):
- L157-188: `dispatchMouseEvent` — both `dx/scale`, `dy/scale` (relative) and `event.x/scale`,
  `event.y/scale` (absolute); early return on `ACTION_SCROLL` (L197-200).
- L239-246: `androidButtonToEvdev` (BUTTON_SECONDARY → 273).
- L53-66: `TOOL_TYPE_FINGER` → `isMouseSource` gate.

`bridge/wayland/src/test/java/com/alw/workstation/bridge/wayland/InputDispatcherTest.kt`
Added/adjusted:
- `testMouseRelativeDeltasDividedBySurfaceScale` — relative deltas divided by 1.6.
- `testMouseSourceFingerToolTypeRoutedToPointerPath` — mouse with `TOOL_TYPE_FINGER` goes to
  pointer path (scaled, 272), not touch path.
- `testRealFingerTouchStillDispatchedToTouchPath` — real finger still goes to touch path.
- `testMouseAbsoluteCoordinatesDividedBySurfaceScale` — absolute (1600,800)/1.6 = (1000,500).
- `testMouseSecondaryButtonMapsToBtnRight` — `BUTTON_SECONDARY` → 273.
- `testMouseScrollDoesNotEmitButtonOrTouch` — wheel tick emits no button, no touch.
- Updated existing assertions for the new evdev button codes (272/273) and scale division.

Per the spec ("Remove the logging before finishing"), the temporary `Log.d` instrumentation
added during diagnosis has been **removed** from `InputDispatcher.kt`.

## Verification

### Unit tests
`./gradlew :bridge:wayland:test` → **BUILD SUCCESSFUL**
- `InputDispatcherTest`: **tests=20 skipped=0 failures=0 errors=0** (all 6 new/changed tests pass).
- All other `bridge:wayland` suites green (AudioBridge 4, DefaultMotionEventStylusProvider 3,
  PointerMotionCoalescing 3, PtyBridge 4, StylusTiltMath 7, WaylandServerManager 4,
  XiaomiPenStylusProvider 5).

### Build + install
`./gradlew :app:assembleDebug` → **BUILD SUCCESSFUL**
`adb -s d370854b install -r app/build/outputs/apk/debug/app-debug.apk` → **Success**

### On-device event flow (instrumented logcat, scale=1.6, session live)
`input mouse move 1600 1200` then `input mouse tap 1600 1200` produced:
```
mouse: toolType=3 actionMasked=9  source=8194 x=1600.0 y=1200.0 dx=0.0 dy=0.0 buttonState=0 scale=1.6   (hover move)
mouse: toolType=3 actionMasked=0  source=8194 x=1600.0 y=1200.0 dx=0.0 dy=0.0 buttonState=0 scale=1.6   (down)
mouse: toolType=3 actionMasked=1  source=8194 x=1600.0 y=1200.0 dx=0.0 dy=0.0 buttonState=0 scale=1.6   (up)
```
- `toolType=3` = `TOOL_TYPE_MOUSE`, `source=8194` = `SOURCE_MOUSE` → routed to pointer path.
- Both hover and click have `dx=dy=0` → take the **absolute** branch → `sendPointerAbsolute(1600/1.6, 1200/1.6)` = **(1000, 750)**. Hover and click land in the **same** scaled logical space → no teleport.

### On-device grid test via `hyprctl cursorpos` — **BLOCKED (P9)**
Could not read the guest cursor position with `hyprctl`. The live Hyprland (PID 27074, started
post-install) has this environment:
```
XDG_RUNTIME_DIR=/tmp/rt
WAYLAND_DISPLAY=wayland-0
```
**No `HYPRLAND_INSTANCE_SIGNATURE`** — the same blocker recorded as P9 in the baseline.
`hyprctl cursorpos` / `hyprctl monitors` → `Couldn't connect to .../.socket.sock. (4)` for every
signature dir (none of the 39 sig dirs under `/tmp/rt/session-arch-xiaomi-pad-8/hypr/` even
contains a `.socket.sock`; the fresh session's runtime dir is not the stale `runtime-alw`
symlink). This is a session-orchestration issue (native/orchestrator, not the Kotlin input
bridge) and is explicitly out of scope for SUBTASK-2. The `hyprctl` grid read is therefore
**deferred to physical-mouse confirmation**.

## Physical-mouse confirmation needed (not possible headlessly)

The following require a real USB/Bluetooth mouse on the Pad and could not be verified here:
1. **Grid test** — with the mouse, move to (800,600), (1600,1200), (2400,1800); confirm the
   guest cursor lands at x/1.6 y/1.6 (500 375 / 1000 750 / 1500 1125, ±2 px) after both a hover
   move **and** a click, with the click target highlighted under the cursor.
2. **Right-click** — right-button press opens a context menu in Hyprland/kitty and is not
   routed into the scroll path.
3. **Wheel scroll** — scroll produces scrolling, never a click.
4. **No cursor teleport** on press/release.
5. **Regression** — finger touch (tap-to-click) and stylus still dispatch correctly.

## Verdict table

| Check | Expected | Actual | Verdict |
|-------|----------|--------|---------|
| `./gradlew :bridge:wayland:test` | BUILD SUCCESSFUL (exit 0) | BUILD SUCCESSFUL; InputDispatcherTest 20/20, 0 failures | **PASS** |
| `./gradlew :app:assembleDebug` | BUILD SUCCESSFUL | BUILD SUCCESSFUL | **PASS** |
| `adb install -r app-debug.apk` | Success | Success | **PASS** |
| Relative-delta / absolute scale parity (unit) | both divided by 1.6 | `testMouseRelativeDeltasDividedBySurfaceScale`, `testMouseAbsoluteCoordinatesDividedBySurfaceScale` pass | **PASS** |
| `BUTTON_SECONDARY` → 273 (unit) | 273 | `testMouseSecondaryButtonMapsToBtnRight` passes | **PASS** |
| Wheel scroll ≠ click (unit) | no button, no touch | `testMouseScrollDoesNotEmitButtonOrTouch` passes | **PASS** |
| Mouse-as-FINGER routed to pointer path (unit) | pointer path, scaled | `testMouseSourceFingerToolTypeRoutedToPointerPath` passes | **PASS** |
| Real finger still touch path (unit) | touch path | `testRealFingerTouchStillDispatchedToTouchPath` passes | **PASS** |
| On-device hover/click same coordinate (logcat) | both scaled, same coord | hover+click → (1000,750), both absolute branch | **PASS** (inferred) |
| On-device grid test via `hyprctl cursorpos` | x/1.6 y/1.6 | **BLOCKED** — live Hyprland lacks `HYPRLAND_INSTANCE_SIGNATURE` (P9) | **BLOCKED** |
| Physical: right-click context menu / wheel scroll / no teleport / finger+stylus regression | desktop parity | requires physical mouse — **not testable headlessly** | **NEEDS MANUAL** |

**Bottom line:** The Kotlin fix is complete and passes all unit tests, builds, and installs.
Hover/click scale parity and `BUTTON_SECONDARY`→`BTN_RIGHT` are verified at the unit level and
via on-device logcat (hover and click both take the scaled absolute path). The on-device
`hyprctl cursorpos` grid test and the physical-mouse checklist are **blocked by the P9
`HYPRLAND_INSTANCE_SIGNATURE` issue** (out of scope) and need a physical mouse for final
confirmation. No C++/native fix was needed for SUBTASK-2.

# TASK-063 Evidence — Physical Mouse Click Teleport: fix + on-device verification

**Date:** 2026-12-09
**Device:** Xiaomi Pad 8 (`25097RP43G`), HyperOS Android 16, kernel 6.6.118, USB serial `d370854b`
**Branch/base:** `main` @ `1c06638` → fix commit on top
**Harness:** OpenCode / local Linux + `adb -s d370854b`

---

## 1. Fix summary (code)

`InputDispatcher.dispatchMouseEvent` — button transitions (`ACTION_DOWN`, `ACTION_UP`,
`ACTION_BUTTON_PRESS`, `ACTION_BUTTON_RELEASE`) no longer send `sendPointerAbsolute`.
Pointer positioning is owned by motion events only; relative deltas stay applied on every
mouse event (drag / captured-pointer correctness). Button → evdev mapping unchanged
(injected `buttonState == 0` taps still fire BTN_LEFT via the existing
`ACTION_DOWN && buttonState == 0` special case). Ordering guarantee unchanged:
`WaylandSurfaceView.flushPendingMotion()` pre-dispatch + native `sendPointerButton()`
pre-flush (`wayland_input.cpp`). Trackpad / touch / stylus paths untouched
(`WaylandSurfaceView.kt` byte-identical to HEAD after probe revert).

`WaylandServerManager.sendPointerDelta` (mock-only): accumulates `mockPointer.x/y` with
`coerceIn(0f, mockWidth/Height)` to mirror the native accumulator — needed for faithful
captured-pointer test assertions.

## 2. Unit tests (AC-01, AC-02)

`InputDispatcherTest` — **26/26 green** (20 existing + 6 new). Two existing tests that
encoded the buggy warp behavior were updated:

- `testMouseSourceFingerToolTypeRoutedToPointerPath` — restructured as hover→click sequence:
  hover at (800,600) positions to (500,375); then a touch-like click at mismatched coords
  (9999,8888) → button 272 emitted, position untouched, no touch events.
- `testMouseAbsoluteCoordinatesWhenRelativeDeltaZero` — `actionMasked` set to
  `ACTION_HOVER_MOVE` (absolute positioning is a motion-event behavior).

New tests (helper `mouseEvent(action, x, y, buttonState, relX, relY, toolType)`):

| Test | Scenario | Assertion |
|---|---|---|
| `testRealMouseStandardButtonClickDoesNotWarpCursor` | HOVER_MOVE (1600,1200) → BUTTON_PRESS/BUTTON_RELEASE with stale (0,0) coords | position stays (1000,750); 272 press/release |
| `testRealMouseTouchLikeClickDoesNotWarpCursor` | HOVER_MOVE → HyperOS-style touch-like DOWN/UP (FINGER toolType + SOURCE_MOUSE) at (2400,1800) ≠ hover pos | no warp; 272; no touch events |
| `testCapturedMouseClickDoesNotWarpAccumulatedPosition` | GAMING_RAW relative MOVE (160,80)@1.6 → accumulated (100,50); captured DOWN/UP with stale (9999,8888) | accumulated position untouched; 272 |
| `testRealMouseDragStillMovesCursorWhileButtonHeld` | hover → DOWN → MOVE(1800,1300) → UP | position tracks (1125,812.5); release |
| `testCapturedMouseDragAppliesRelativeDeltasWithButtonHeld` | captured MOVE/DOWN/MOVE/UP deltas | x accumulates to 200; button released |
| `testInjectedMouseTapStillClicksWithoutWarping` | hover → tap (DOWN/UP `buttonState=0`) | 272 press/release still fire; hover position retained |

## 3. Gate (AC-03)

`./gradlew test assembleDebug` — **BUILD SUCCESSFUL, 0 failures** (stop rule: 2 attempts;
attempt 1 green for the fix; re-run green after temporary probe revert — see §6).

- bridge/wayland: 66 tests, 0 failures (`InputDispatcherTest` 26, `PointerMotionCoalescingTest` 3, others green)
- app: 66 tests, 0 failures
- **TOTAL: 132 tests, 0 failures + errors**

## 4. Device install + session (AC-04)

APK lib dir rotates on every `adb install -r` (known pattern, TASK-054 round 4); observed
this task: `~~MN6Yr5…` → `~~tKJeqL…` → `~~IMki6w…` → **`~~f8ijv0bZx20OL7I1mMkiFw==`** (final).
`files/run_ldfast.sh` repaired after each install (backup: `files/run_ldfast.sh.bak-t063`).

Final state (clean build, probes removed):

- `adb install -r` → Success; app relaunched via `am start`; session started from dashboard
  (Launch GUI) → Hyprland alive, dmabuf frames flowing (`release sent (dmabuf)` in logcat).
- **`opencode --version` via router path**: `sh files/run_ldfast.sh /usr/bin/bash -c "opencode --version"`
  (with `ALW_EXEC_TRACE=1`) → **`opencode v2.1.4`, RC=0**.
- Exec trace (`files/fakefs/tmp/alw_exec_trace.log`):
  `path=/usr/bin/opencode kind=1 target=…/usr/bin/opencode branch=loader` — dynamic ELF on the
  native LD_FAST loader branch (not `static_proot`).
- **`lib_proot` count in `/proc/<pid>/maps`: 0 for all 17 guest processes** of the session.

### 4.1 Pre-existing deployment gap found + closed (device-side)

The session rootfs carried a **TASK-054-generation** `libvfs_preload.so`
(152,696 B, md5 `98d29d50…`, 2026-12-08 22:51) — pre-TASK-057/058/059. With it,
`opencode --version` hit the known split-brain `EEXIST mkdir '/tmp/opencode'` (no seccomp
trap, no router auto-enable). TASK-057/058/059 had been verified with a temporary probe
binary only — the session rootfs was never updated. Closed within device-ops authorization:

- Built from repo sources (`core/proot/native/ld_fast/vfs_*.c` @ `7becb6c`, all 8 files
  md5-verified identical after staging to `files/t063/src/`) **in-guest** via the LD_FAST
  harness: `gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE … -ldl -lpthread` →
  `SO_BUILD_RC=0`, 154,504 B; TASK-058/059 markers present (`ALW_LD_FAST_SECCOMP` ×2).
- Deployed atomically (`.t063.new` → `mv -f`) to
  `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so`; backup
  `libvfs_preload.so.bak-pre-t063` (152,696 B) kept; new md5 `5f22824c…`.
- Session restarted → `opencode v2.1.4` RC=0 (§4) and `lib_proot=0` everywhere.
- Staging dir `files/t063/` removed after deployment.

Note: the APK does not bundle this `.so` (rootfs is device-side state), so the gap was
invisible to reinstall-only flows. Worth a follow-up: automate rootfs `.so` deployment /
generation check at session bootstrap.

## 5. On-device no-warp verification (AC-05)

### 5.1 TASK-041 P9 unblocked: `hyprctl cursorpos` now readable

`files/hycmd.sh` carried a stale `HYPRLAND_INSTANCE_SIGNATURE`. The live session signature
was found via `ls -t files/fakefs/tmp/rt/hypr/ | head -1` + `.socket.sock` existence check;
`files/hycmd-t063.sh` (same pattern as `hycmd.sh`, current signature) reads the guest cursor:
`hyprctl cursorpos` → e.g. `1000, 667`. (Signature rotates per session — refresh the helper
after each session restart.)

### 5.2 Injection tooling facts (this device)

- `input mouse move X Y` → **"Unknown command: move"** (this Android 16 build's `input` tool
  has no `move` subcommand; TASK-041's harness note is obsolete for this build).
- `input mouse motionevent MOVE X Y` → rc=0 but **no app-side event** (framework quirk —
  never reached `WaylandSurfaceView`; recorded, not investigated further).
- `input mouse tap X Y` → reaches the app as `onTouchEvent` `ACTION_DOWN`/`ACTION_UP`,
  `toolType=3` (TOOL_TYPE_MOUSE), `source=8194` (SOURCE_MOUSE), `buttonState=0`; the first
  tap after pointer entry additionally synthesizes `ACTION_HOVER_ENTER` (action=9).

### 5.3 Probe-build trace (temporary `ALW::InputProbe` logs — added, captured, reverted)

Session signature `…_1796827933_413319555`; injected sequence `motionevent DOWN 2400 1800`,
`motionevent UP 2400 1800`, `tap 1600 1068` (cursor at (857,642) at the time):

```
onHoverEvent action=9 src=8194 tool=3 x=2400.0 y=1800.0
handleMotionEvent action=9 tool=3 src=8194 mouseSrc=true x=2400.0 y=1800.0 btn=0 w=3200 h=2136
dispatchMouseEvent action=9 dx=0.0 dy=0.0 btnTransition=false scale=1.75 x=2400.0 y=1800.0 -> ABS(1371.4286,1028.5714)
onTouchEvent action=0 src=8194 tool=3 x=2400.0 y=1800.0
dispatchMouseEvent action=0 dx=0.0 dy=0.0 btnTransition=true  scale=1.75 x=2400.0 y=1800.0 -> NO-POSITION(button only)
onTouchEvent action=1 src=8194 tool=3 x=2400.0 y=1800.0
dispatchMouseEvent action=1 dx=0.0 dy=0.0 btnTransition=true  scale=1.75 x=2400.0 y=1800.0 -> NO-POSITION(button only)
onTouchEvent action=0 src=8194 tool=3 x=1600.0 y=1068.0   (tap; cursor at 857,642)
dispatchMouseEvent action=0 dx=0.0 dy=0.0 btnTransition=true scale=1.75 x=1600.0 y=1068.0 -> NO-POSITION(button only)
onTouchEvent action=1 src=8194 tool=3 x=1600.0 y=1068.0
dispatchMouseEvent action=1 dx=0.0 dy=0.0 btnTransition=true scale=1.75 x=1600.0 y=1068.0 -> NO-POSITION(button only)
```

Reading: motion (`HOVER_ENTER`, action=9) takes the absolute branch and positions; every
button transition takes **NO-POSITION (button only)** — even when its coords (1600,1068)
differ from the live cursor position (857,642). Exactly the teleport-prevention behavior.
Probes were reverted before commit (`WaylandSurfaceView.kt` byte-identical to HEAD; gate
re-run green — §3).

### 5.4 Clean-build verification (final APK, no probes, `hyprctl cursorpos` only)

Session signature `…_1796828220_1332319552`:

| Step | Action | Cursor before | Cursor after | Verdict |
|---|---|---|---|---|
| P1 | `input mouse tap 2400 1800` (first tap → hover-enter + click) | (192,317)* | **(857,642)** | motion positions: 2400/2.8=857, 1800/2.8=642 (see §7 scale note) |
| P2 | `input mouse tap 800 600` (click coords ≠ cursor pos) | (857,642) | **(857,642)** | **no warp** — pre-fix this warped to (286,214) |
| P3 | `input mouse tap 1600 1068` | (857,642) | **(857,642)** | repeated clicks never move the cursor |

\* P0 read (192,317) vs the earlier (1000,667): the guest cursor drifted between reads from
guest-side activity; irrelevant — P1→P3 is the controlled sequence.

**AC-05 device portion: PASS.** Clicks emit (BTN_LEFT press/release per the dispatcher logic
covered by unit tests; the injected `buttonState=0` path fires via the existing
`ACTION_DOWN && buttonState == 0` branch) without repositioning the pointer.

### 5.5 Physical-mouse confirmation — **USER-CONFIRMED (2026-12-09): PASS**

Physical mice connected to the tablet during verification (`dumpsys input`:
**Device 23: Xiaomi Focus Pen Pro Mouse** — KEYBOARD|MOUSE, **Device 9: Xiaomi Mouse** —
MOUSE). User tested the live session with the physical mouse and confirmed:
**no warp on click — works** ("เช็กให้แล้ว ใช้งานได้ละ" — Thai, 2026-12-09).

Supporting final re-check on the same live session (clean build, injection):
cursor held at (314,217) across `input mouse tap 2800 2000` and `tap 400 300`
(click coords differing from the cursor position — no repositioning).

Steps covered by the user check (original plan):
1. Connect the physical mouse to the Xiaomi Pad 8; start the workstation session.
2. Move the mouse around — cursor follows smoothly (unchanged behavior).
3. **Click (left button) anywhere** — the cursor must **stay exactly where it is**; no jump/teleport. ✓ confirmed
4. Click-drag (hold + move) — cursor tracks the mouse while the button is held.
5. Right-click / wheel (if available) — no warp; context menu / scroll work.
6. Optional regression: finger touch + stylus + glass trackpad behave as before.

## 6. Probe hygiene

Temporary `ALW::InputProbe` log lines were added to `InputDispatcher.kt` (2 sites) and
`WaylandSurfaceView.kt` (4 callbacks) for §5.3, then fully reverted:
`git diff` shows only the intended change set (`InputDispatcher.kt` fix, `WaylandServerManager.kt`
mock accumulation, `InputDispatcherTest.kt`, `TASKS.md`, `docs/tasks/TASK-063/**`);
`WaylandSurfaceView.kt` not modified at all. Final gate re-run green (§3).

## 7. Finding (out of scope — recommended follow-up): pointer scale-accuracy chain

Empirical chain measured during §5.3 (probe `scale=1.75`):

1. Profile `files/arch-xiaomi-pad-8.json` → `display.scaleFactor = 1.75` → app `viewScale()`
   = 1.75 → `sendPointerAbsolute(event.x / 1.75, event.y / 1.75)`.
2. Guest Hyprland actually runs at scale **1.6** (`hyprctl monitors`: `scale: 1.6`). Source:
   user dotfile `~/.config/hypr/hyprland.conf` line 4 `monitor = , preferred, auto, 1.6`
   wins over the orchestrator-generated session lua
   (`hl.monitor({ output = "", …, scale = "1.75" })` — the empty-`output` rule apparently
   matches nothing). User dotfiles are never destructively overwritten (AGENTS.md).
3. Native `sendPointerAbsolute`/`sendPointerMotion` pass coordinates through as
   **surface-local** values in `wl_pointer.motion` (clamped to `[0, m_width]×[0, m_height]`,
   buffer space 3200×2136) — no logical→physical conversion.
4. Hyprland maps surface-local → output **logical** by dividing by its output scale (1.6).

Net: absolute hover at View (vx,vy) lands the cursor at logical
(vx/(1.75×1.6), vy/(1.75×1.6)) = **(vx/2.8, vy/2.8)** — confirmed: View (2400,1800) →
cursorpos (857,642). For physical parity (mouse at View (vx,vy) ↔ guest cursor at the same
screen position) the app would need to send raw View coords (divisor 1.0), letting Hyprland's
/1.6 produce logical (vx/1.6, vy/1.6).

Impact: absolute-position **accuracy/speed** (cursor moves ~0.36× mouse speed, cannot reach
the right/bottom screen edge: max 3200/2.8 ≈ 1143 of 2000 logical). It does **not** affect
the TASK-063 teleport fix (clicks never reposition at all, regardless of scale values), and
hover/click parity is preserved (both would use the same divisor). This is pre-existing:
TASK-041 fixed hover-vs-click *parity* but its absolute-accuracy grid test was blocked by P9
(never run); the device profile has since moved 1.6 → 1.75 while the guest dotfile stayed 1.6.

Recommended follow-up task (not claimed here): decide the correct contract (app divisor vs
session-lua output matching vs profile value), then run the now-unblocked `hyprctl cursorpos`
grid test (P9 workaround: §5.1). Touching the divisor affects mouse hover, stylus pointer
emulation, and captured-pointer deltas — needs its own test pass.

## 8. Device artifacts left behind (intentional)

- `files/run_ldfast.sh` — repaired for the final APK lib dir (backup `.bak-t063`).
- `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so` — TASK-059 generation
  (§4.1); backup `.bak-pre-t063`.
- `files/hycmd-t063.sh` — P9 cursorpos workaround helper (§5.1; signature rotates per session).
- `files/t063/` staging — removed.
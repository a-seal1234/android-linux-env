# TASK-062 — Liquid Glass 3-Panel Split Keyboard + Trackpad Overlay

**Epic:** [EPIC-ALW-P3 — Phase 3 Onboarding & UI Integrations](../../initiatives/android-linux-workstation/epics/phase-3-onboarding-ui-integrations/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Host-side Compose overlay feature (input UX), no C++/native changes, no device operations
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** OpenCode / local Linux environment (dev-host build only — tablet in active use)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `bridge/wayland/src/main/java/**/input/{TouchGestureRecognizer,GestureConfig,SessionInputBus}.kt`, `bridge/wayland/src/main/java/**/WaylandSurfaceView.kt`, `app/src/main/java/**/ui/session/**` (new `glass/` package, `SessionSurfaceScreen.kt`, `FloatingControlPill.kt`), `app/src/test/**`, `bridge/wayland/src/test/**`, `TASKS.md`, `docs/tasks/TASK-062/**`
**Risk:** Medium (additive UI; touches shared input path via new `TouchMode.IGNORE` only)
**Priority:** **P1**
**Status:** **Done** (2026-12-09) — dev-host gate green (`./gradlew test assembleDebug`, 0 failures, 35 new unit tests); live device verification deferred to a device-test session per the no-device-ops constraint. Evidence: [evidence/build-2026-12-09.md](evidence/build-2026-12-09.md).
**Depends on:** 2026-12-09 Input/Overlay audit (TASKS.md context; audit summarized in §2 below).

---

## 1. Problem Statement

The audit of the current input/overlay stack found:

- The only host-side overlay above the Wayland `SurfaceView` is `FloatingControlPill` (Compose `Popup(focusable=false)`), a HUD — there is **no on-screen keyboard or trackpad panel** on the host side. Text input into the guest depends entirely on the guest-side Quickshell OSK (`SUPER + K` → `qs -c sekaipop ipc call keyboard toggle`, `ConfigSynthesizer.kt:117`) or a physical keyboard.
- The `TOGGLE_KEYBOARD` gesture (4-finger tap) exists in `TouchGestureRecognizer` but `InputDispatcher.onGestureAction` — the documented hook for session/UI-handled gestures — **is not wired in the app module** (only exercised in `GestureE2eTest`), so the gesture only fires the default `Meta+K` chord.
- Finger-touch behavior outside any overlay is all-or-nothing: `DIRECT_TOUCH` (raw `wl_touch` + derived clicks) or full-screen `TRACKPAD`. There is **no palm-guard mode** — a resting palm generates phantom `wl_touch`/pointer events in the guest.
- Sticky modifiers: only a synthetic CTRL latch in `FloatingControlPill`; no Super/Alt/Shift latching, no way to trigger real Hyprland `Super+…` shortcuts from touch.

## 2. Current-state inputs (audit findings that shape the design)

- Key path: `WaylandServerManager.sendKey(scanCode, isDown, metaState)` → JNI `nativeSendKeyEvent` → `WaylandSurfaceServer::sendKeyEvent` (`wayland_input.cpp:212`) emits `wl_keyboard.key` with **raw evdev scan codes**; the guest xkb keymap is fixed US (`pc+us+inet(evdev)`, `wayland_server.cpp:488`). The C++ side tracks physical modifier bits from scancodes (42/54 Shift, 29/97 Ctrl, 56/100 Alt, 125/126 Super, 58 CapsLock) and **syncs Shift/Ctrl/Alt physical bits against the `metaState` of every non-modifier key** (`wayland_input.cpp:236–240`) — a synthetic key sent with `metaState=0` clears those tracked bits. ⇒ Overlay keys must carry the full held-modifier metaState, and sticky latches must be released/re-asserted consistently.
- Pointer path: `sendPointerDelta(dx, dy)` accumulates into absolute position clamped to the surface (`wayland_input.cpp:117`); `sendPointerAxis(axis, value)` emits `wl_pointer.axis` with `-value × 10` fixed scaling (`:176`); buttons map to evdev BTN_LEFT/RIGHT/MIDDLE = 272/273/274. Sign convention for touch scroll (from `TouchGestureRecognizer`): `axis(0, -dy × mult)`, `axis(1, -dx × mult)`, `mult = 0.08` default.
- Coordinate spaces: View pixels must be divided by the profile `scaleFactor` to reach the guest logical space (mouse path precedent, `InputDispatcher.kt:217–235`, `DashboardViewModel.kt:327`).
- Overlay stacking: `WaylandSurfaceView` uses `setZOrderOnTop(true)`; in-window Compose content is underneath the punched-through surface. Overlays must live in a **separate window** — the proven pattern is Compose `Popup(PopupProperties(focusable = false))` (`SessionSurfaceScreen.kt:209`). Touches inside a popup window never reach the `SurfaceView`, so overlay panels naturally block guest input in their area.
- Gesture hook: `InputDispatcher.onGestureAction: ((GestureAction) -> Boolean)?` — returning `true` consumes the action and skips the default chord (`InputDispatcher.kt:59–63`).

## 3. Scope

### 3.1 Outside Area Touch Mode (3 modes)

Extend `TouchMode` (`TouchGestureRecognizer.kt`) with `IGNORE`:

- `TRACKPAD` — area outside the panels acts as a trackpad (existing behavior: relative deltas + 2-finger scroll).
- `IGNORE` (**new**, palm guard) — finger `MotionEvent`s outside the panels are **dropped** (consumed, never forwarded to `wl_touch`/pointer/gesture dispatch). Physical mouse (`SOURCE_MOUSE`) and stylus (`zwp_tablet_tool_v2`) paths are untouched, so a pen still works while a palm is blocked.
- `DIRECT_TOUCH` — existing tap/drag/multi-touch behavior.

UI + persistence:

- Switch from the overlay mini toolbar (cycles modes) and from `FloatingControlPill` (third button in "Touch Interaction").
- Last mode persisted in `SharedPreferences("alw_hud_prefs")` key `outside_touch_mode`; applied at session screen start (overriding the `gestures.json` default when present).
- `GestureConfig.loadFromFile` accepts `"IGNORE"` for completeness.

### 3.2 Liquid Glass 3-Panel Split Keyboard + Trackpad Overlay

New `app/src/main/java/com/alw/workstation/ui/session/glass/` package, rendered from `SessionSurfaceScreen` inside `Popup(alignment = BottomCenter, focusable = false)`:

- **Three independently reorderable panels** in a bottom row; order persisted (`alw_hud_prefs` key `panel_order`). Drag a panel's grip handle (when reorder is unlocked) left/right past a threshold to swap it with the neighbor — reaches all 6 permutations including `[L|T|R] ↔ [L|R|T] ↔ [T|L|R]`.
- **Left KB panel** — split QWERTY left half: rows `1-5`, `Q-T`, `A-G`, `Z-B`, plus `Esc`, `Tab`, and a sticky-modifier row **Super / Ctrl / Alt / Shift**.
- **Center Trackpad panel** —
  - Touch area emitting `sendPointerDelta` through an **acceleration curve** (precision gain at slow drag speeds, up to a capped gain on fast flicks; deltas divided by the profile scale for 1:1 physical feel, matching the mouse-path precedent).
  - **2-finger scroll** → `sendPointerAxis(0/1, -d × 0.08)` (sign convention identical to `TouchGestureRecognizer`).
  - **L / R buttons** (evdev 272/273) with **press-and-hold drag-lock**: hold a button, move a finger on the pad → cursor drag with the button held; double-tap-drag on the pad also latches a left drag (recognizer parity).
  - **Mini toolbar**: opacity slider **20%–85%** (persisted, key `glass_opacity`), collapse to **Mini Trackpad Bar** / **Edge Pill**, **Outside Mode** cycler, **panel reorder lock/unlock**.
- **Right KB panel** — split QWERTY right half: rows `6-0`, `Y-P`, `H-'`, `N-/`, plus `Backspace`, `Enter`, `Space`, arrow cluster, and a page toggle cycling **Letters → Symbols → F1–F12** (symbols page covers the US shifted set `! @ # $ % ^ & * ( ) _ + { } | : " ~ \``; F page covers F1–F12 = evdev 59–68, 87, 88).
- **Liquid Glass style** — translucent smoked-glass base (alpha from the opacity slider), thin **specular gradient border**, **inner glow** press feedback on keys. Explicitly **no heavy blur** (would fight the `SurfaceView` direct scanout path).

### 3.3 Input & sticky modifiers (must make `Super+…` work in Hyprland)

New pure-Kotlin `StickyModifiers` state machine (unit-testable, no Android imports; meta bit constants inlined to match `android.view.KeyEvent` values decoded by `wayland_input.cpp modsFromMetaState`):

- Every overlay key maps to an **evdev scancode** (US `pc+us+inet(evdev)`) + shift flag via `GlassKeymap` (char → scancode + `requiresShift`), dispatched through `WaylandServerManager.sendKey(scanCode, isDown, metaState)`.
- Sticky tap semantics per modifier:
  - tap 1 (RELEASED → **PENDING**): emit modifier key-down with correct metaState; auto-released after the next key press.
  - tap 2 while PENDING (→ **LOCKED**): stays held (double-tap to lock), no extra wire event.
  - tap while LOCKED (→ RELEASED): emit modifier key-up.
- Target key press while latches held: key down+up carry the **full held-modifier metaState** (so the C++ Shift/Ctrl/Alt sync cannot clear latched bits), then every PENDING latch is released LIFO; LOCKED latches persist.
- Shift-requiring chars: if Shift is held (sticky) the guest xkb applies shift from the metaState; otherwise the chord is wrapped in a temporary Shift down/up stroke.
- `releaseAll()` emits LIFO key-ups for all held latches — wired to overlay hide/show and to a new `SessionInputBus.onSessionFocusLost` hook (invoked from `WaylandSurfaceView.updateSessionFocus` next to `clearKeyboardModifiers()`) so no synthetic modifier can survive a focus transition.
- `FloatingControlPill`'s CTRL latch is rewired through the same controller (shared state, simple 2-state toggle preserved: tap = latch, tap again = release) — no double-latch with the overlay.

### 3.4 `TOGGLE_KEYBOARD` wiring

`SessionSurfaceScreen` sets `inputDispatcher.onGestureAction`: `TOGGLE_KEYBOARD` toggles overlay visibility and returns `true` (consumed — replaces the default `Meta+K` chord); all other actions return `false` (default chords keep working). Hook cleared on dispose.

## 4. Out of scope / known limitations (recorded, not fixed)

- **Hardware-key × synthetic-latch interplay:** a physical key event carries Android's real `metaState`; if a synthetic Ctrl/Alt/Shift latch is held and a hardware key arrives with `metaState=0`, the C++ sync clears the tracked bit (pre-existing behavior of the recovery sync). Overlay is a touch-first surface; documented here for follow-up.
- No key auto-repeat from the overlay keys (guest-side repeat via `repeat_info` is untouched).
- No per-panel resize; panel order only (reorder lock prevents accidental swaps).
- `FloatingControlPill` keeps its own position persistence; the overlay Edge Pill is anchored bottom-center (no drag persistence this round).
- Guest-side OSK (sekaipop) remains available via `SUPER + K`; the host overlay is additive.

## 5. Acceptance criteria

- **AC-01** `TouchMode.IGNORE` drops finger touch frames in `TouchGestureRecognizer` (no raw touch, pointer, button, axis, or gesture emissions), cancels any active drag on mode switch, and leaves stylus/mouse dispatch untouched. `TRACKPAD` continues to emit relative deltas. Unit-tested.
- **AC-02** Outside-mode switcher exists on the overlay mini toolbar and in `FloatingControlPill`; selection persists in `SharedPreferences` and is applied at session start.
- **AC-03** 3-panel overlay renders in `Popup(focusable=false)` above the `SurfaceView`; panels reorder by drag (grip handle, lock toggle), order persists across launches; all three task-specified orders reachable.
- **AC-04** Keymap unit tests cover letters (both cases), digits, US symbols (base + shifted), arrows, `Esc/Tab/Enter/Space/Backspace`, F1–F12 evdev codes.
- **AC-05** Sticky-modifier state machine unit tests cover: single latch auto-release after one key, double-tap lock, unlock tap, metaState calculation for Super/Ctrl/Alt/Shift combinations, LIFO release, shifted-char chord behavior, `releaseAll`.
- **AC-06** Trackpad acceleration curve unit tests: slow drag = precision gain, fast flick = amplified gain capped at max, scale divisor applied, scroll axis signs match `TouchGestureRecognizer` convention.
- **AC-07** `TOGGLE_KEYBOARD` (4-finger tap) toggles the overlay in `SessionSurfaceScreen` and consumes the gesture (no default `Meta+K` chord while wired).
- **AC-08** `./gradlew test assembleDebug` passes with 0 failures (stop rule: 2 attempts).
- **AC-09** No device operations performed (no `adb install -r`, no session restart, no `am start`/`input`); dev-host build + tests + commit/push to `origin/main` only.

## 6. Verification plan (this task)

- `./gradlew test assembleDebug` on the dev host (gates AC-01/04/05/06/08).
- New unit tests: `TouchGestureRecognizerIgnoreModeTest` (bridge module), `GlassKeymapTest`, `StickyModifiersTest`, `TrackpadMotionTest`, `GlassPanelOrderTest` (app module).
- Evidence: `docs/tasks/TASK-062/evidence/build-2026-12-09.md`.
- **Deferred to a device-test session** (user tablet is in use): live gesture toggle, Hyprland `Super+Return`/`Super+Q` shortcut verification, palm-guard A/B, panel reorder feel.
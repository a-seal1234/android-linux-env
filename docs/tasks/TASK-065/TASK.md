# TASK-065 — Glass Keyboard Ctrl+Letter Chord Carries Shift (Ctrl+C Copies Instead of SIGINT)

**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Status:** **Done** (2026-12-10 — chord-integrity fix + 3 unit tests + device E2E: glass Ctrl+C kills the process)

## 1. User report

- Ctrl+C in the guest terminal (kitty via the glass keyboard overlay) **copies** instead
  of killing the running process.
- Even with **no selection**, Ctrl+C does not interrupt the process.
- User expectation (standard desktop/SSH terminal): Ctrl+C = SIGINT always; copy = Ctrl+Shift+C.

## 2. Root cause (diagnosed 2026-12-10, evidence below)

1. `GlassKeymap.CHAR_MAP` maps **both cases** of every letter to `requiresShift=true`
   (`put(ch, KeyDef(scan, true)); put(ch.uppercaseChar(), KeyDef(scan, true))`).
2. The split70 panel renders/dispatches the **uppercase** label (`CharKey('C')`), so every
   letter key goes through `StickyModifiers.pressShiftedKey`.
3. `pressShiftedKey` with no latched Shift wraps the stroke in a temporary Shift chord:
   `(42,true,…) (46,true,…) (46,false,…) (42,false,0)`.
4. With a latched Ctrl this yields **Ctrl+Shift+C** → kitty `copy_to_clipboard`
   (the "it copied" symptom); with no selection `copy_to_clipboard` is a no-op
   (the "still doesn't cancel" symptom). Ctrl+V likewise only pasted via
   `Ctrl+Shift+V` → `paste_from_clipboard` (worked by coincidence).
5. Not a Shift leak in the key-event path, not a TASK-064 clipboard regression: the
   native `sendKeyEvent` modifier sync and the sticky wire contract are correct for
   plain chords; the defect is the glass keyboard adding Shift to Ctrl chords.

## 3. Fix

- **`StickyModifiers.pressShiftedKey`** — chord integrity: when a non-Shift modifier
  (Ctrl/Alt/Super) is latched, dispatch the base scan with the held modifiers only
  (no temporary Shift wrap). Explicit Shift+Ctrl latches still produce the shifted
  chord via the existing `isHeld(MOD_SHIFT)` path. Plain typing (no modifiers) keeps
  the Shift wrap (uppercase label still produces uppercase).
- **kitty config** (`docs/tasks/TASK-025/assets/kitty/kitty.conf` + device copy):
  - remove `map ctrl+c copy_and_clear_or_interrupt` → Ctrl+C = SIGINT always;
  - keep `map ctrl+shift+c copy_to_clipboard`;
  - add `map ctrl+v paste_from_clipboard` (plain Ctrl+V now reaches kitty without Shift).
- Device: surgical single-line edits to the live `~/.config/kitty/kitty.conf`
  (preserve `shell /usr/bin/fish` and all other user lines), restart session, live test.

## 4. Acceptance criteria

| ID | Criterion | Status |
|---|---|---|
| AC-01 | `pressShiftedKey` with a latched non-Shift modifier emits no Shift events | **PASS** (`ctrlChordSkipsTemporaryShiftWrap`) |
| AC-02 | Explicit Shift+Ctrl latch still emits the Ctrl+Shift chord | **PASS** (`ctrlShiftDoubleLatchStillProducesShiftedChord`) |
| AC-03 | Plain uppercase typing (no modifiers) unchanged (Shift wrap preserved) | **PASS** (`plainUppercaseTypingStillWrapsShift`) |
| AC-04 | `./gradlew test assembleDebug` green (stop rule 2 attempts) | **PASS** — first attempt, 15 StickyModifiers tests 0 failures |
| AC-05 | kitty: Ctrl+C (plain) sends SIGINT; Ctrl+Shift+C copies; Ctrl+V pastes | **PASS** — `copy_and_clear_or_interrupt` removed from asset + device; shift/v mappings intact |
| AC-06 | Device live: glass keyboard Ctrl+C kills the running process; Ctrl+Shift+C still copies | **PASS** — `sleep 100` killed by glass Ctrl+C (pre-fix: survived + copied) |
| AC-07 | Docs/evidence updated; commit & push | **PASS** |

## 5. Evidence

[evidence/device-verification-2026-12-10.md](evidence/device-verification-2026-12-10.md)
# TASK-066 — Liquid Glass Keyboard Types Uppercase Constantly (Stuck-CapsLock Symptom)

**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Status:** **Done** (2026-12-10 — case decision moved into `pressChar`, Shift-latch-aware key labels, 3 unit tests, on-device visual verification)

## 1. User report

- The glass keyboard types **every letter as uppercase** (`ABC` instead of `abc`),
  as if CapsLock were permanently on.
- Expected (normal keyboard): a plain tap on a letter key types **lower case**;
  upper case only when Shift is actually held (latch or lock).

## 2. Root cause (read-first diagnosis)

1. `GlassKeymap.CHAR_MAP` maps **both cases** of every letter to
   `requiresShift=true` (`put(ch, KeyDef(scan, true)); put(ch.uppercaseChar(), KeyDef(scan, true))`).
2. The split70/split layouts render and dispatch the **uppercase** glyph
   (`CharKey('Q')`, `CharKey('A')`, …) as the key label.
3. `StickyModifiers.pressChar` therefore always saw `def.requiresShift = true`
   and routed every letter through `pressShiftedKey`, which wraps the stroke in
   a temporary Shift chord when Shift is not held → the guest xkb applies Shift
   → **uppercase on every tap**.
4. Not a real CapsLock, not a Shift leak in the wire path: the defect is the
   glass keyboard treating the visual upper-case label as a "shifted character"
   request. (TASK-065 fixed the Ctrl-chord side effect of this same mapping.)

## 3. Fix

- **`StickyModifiers.pressChar`** — the case decision now lives here, not in the
  layout: a **letter** tap types **lower case** unless Shift is actually held
  (latched or locked); non-letter shifted characters (`!`, `@`, `#`, …) still
  wrap a temporary Shift stroke when Shift is not held.
- **`GlassKeyPanel.KeyRow`** — letter key labels follow the Shift latch state:
  **lower case** when Shift is released, **upper case** when Shift is held, so
  the keyboard visibly matches what typing produces.
- No change to `GlassKeymap` (the base-scancode mapping is correct); no change
  to the wire contract with the native bridge.

## 4. Acceptance criteria

| ID | Criterion | Status |
|---|---|---|
| AC-01 | Plain letter tap (no Shift) emits no Shift event and types lower case | **PASS** (`letterTapWithoutShiftTypesLowercase`) |
| AC-02 | Shift latched/locked → letters stay uppercase (Shift+scancode) | **PASS** (`lockedShiftLettersStayUppercase`) |
| AC-03 | Non-letter shifted chars (`!`, …) still wrap a temporary Shift | **PASS** (`shiftedSymbolWithoutShiftHeldWrapsTemporaryShiftChord`) |
| AC-04 | `./gradlew test assembleDebug` green (stop rule 2 attempts) | **PASS** — 16 StickyModifiers tests, 0 failures |
| AC-05 | Key labels reflect Shift state (lower case by default, upper case when held) | **PASS** — on-device: Shift latch flips labels A–Z ⇄ a–z |
| AC-06 | Docs/evidence updated; commit & push | **PASS** |

## 5. Evidence

[evidence/device-verification-2026-12-10.md](evidence/device-verification-2026-12-10.md)
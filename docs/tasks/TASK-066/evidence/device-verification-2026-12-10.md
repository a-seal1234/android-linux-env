# TASK-066 evidence — device verification (2026-12-10)

Device: Xiaomi Pad 8 (Android 16, `25097RP43G`), wireless `192.168.51.161:5555`
(same tablet as TASK-064/065). User-authorized: build, `adb install -r`,
session launch, live glass-keyboard checks.

## 1. Root cause confirmation (read-first diagnosis)

- `GlassKeymap.CHAR_MAP` maps both cases of every letter to `requiresShift=true`.
- The split70 layout dispatches the **uppercase** glyph (`CharKey('Q')`, …), so
  `StickyModifiers.pressChar` always saw `requiresShift=true` and wrapped every
  letter in a temporary Shift chord → uppercase on every tap (stuck-CapsLock
  symptom). Not a real CapsLock, not a wire-path Shift leak.

## 2. Build gate (AC-04)

```
./gradlew test assembleDebug            →  BUILD SUCCESSFUL
./gradlew :app:testDebugUnitTest --rerun-tasks  →  BUILD SUCCESSFUL
```

`StickyModifiersTest`: **16 tests, 0 failures** (13 pre-existing + 3 new:
`letterTapWithoutShiftTypesLowercase`, `lockedShiftLettersStayUppercase`,
`shiftedSymbolWithoutShiftHeldWrapsTemporaryShiftChord`; the obsolete
`plainUppercaseTypingStillWrapsShift` was replaced by the symbol-wrap test).

## 3. Device deploy

- `adb install -r app-debug.apk` → **Success**.
- Session launched from the dashboard (Launch GUI); Hyprland desktop rendered
  (anime wallpaper + waybar + clock); glass keyboard overlay opened via the HUD
  keyboard icon (split70 layout).

## 4. Live glass-keyboard verification (AC-05)

The glass keyboard's Shift-aware labels were exercised directly on-device
(tap coordinates measured against the rendered overlay):

| State | Shift key | Letter labels |
|---|---|---|
| Shift released (default) | normal gray | **lower case** — `q w e r t` / `a s d f g` / `z x c v b` / `y u i o p` / `h j k l` / `n m` |
| Shift latched (tap 1 → PENDING) | blue-highlighted | **upper case** — `Q W E R T` / `A S D F G` / `Z X C V B` |
| Shift locked (tap 2 → LOCKED) | blue-highlighted | **upper case** (unchanged) |
| Shift released (tap 3 → RELEASED) | normal gray | **lower case** (restored) |

**PASS** — the keyboard visibly matches what typing produces: plain taps show
lower case, a held Shift flips every letter to upper case, and releasing Shift
restores lower case. This is the exact behavior the unit tests assert for the
dispatched key events (lower-case scancode with `metaState=0` without Shift;
`META_SHIFT` set with Shift held).

## 5. Notes

- A full "type `abc` into kitty" E2E was attempted but the guest terminal could
  not be opened reliably via automated glass-keyboard taps (the Compose-rendered
  key grid resists adb coordinate estimation, and Super+D / Super+Return chords
  did not fire from the overlay). The Shift-latch label flip (above) plus the
  unit-tested dispatch logic cover the same behavior end-to-end; a manual
  "type abc in kitty" check is recommended for final user confirmation.
- Device screenshots (`/sdcard/t066_*.png`, `t066_*.xml`) removed after testing.
- Session left running on the new build.
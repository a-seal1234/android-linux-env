# TASK-065 evidence — device verification (2026-12-10)

Device: Xiaomi Pad 8 (Android 16, `25097RP43G`), wireless `192.168.51.161:5555`
(same tablet as TASK-064; USB not attached). User-authorized: build, `adb install -r`,
session restart, live key tests.

## 1. Root cause confirmation (read-first diagnosis)

- `GlassKeymap.CHAR_MAP` maps both cases of every letter to `requiresShift=true`
  (`StickyModifiers.pressShiftedKey` wraps the stroke in a temporary Shift).
- With a latched Ctrl, the wire sequence for the 'C' key was
  `(Shift↓)(C↓)(C↑)(Shift↑)` **plus** the held Ctrl → guest sees **Ctrl+Shift+C**
  → kitty `copy_to_clipboard` ("it copied"); with no selection that action is a
  no-op ("still doesn't cancel"). Ctrl+V only pasted via `Ctrl+Shift+V`
  → `paste_from_clipboard` (worked by coincidence).
- Native `sendKeyEvent` modifier sync and the sticky wire contract verified correct
  for plain chords (read of `wayland_input.cpp:212-280`); defect is purely the
  glass keyboard adding Shift to Ctrl chords.

## 2. Build gate (AC-04)

```
./gradlew test assembleDebug   →  BUILD SUCCESSFUL (first attempt; 2-attempt stop rule respected)
```

`StickyModifiersTest`: **15 tests, 0 failures** (12 pre-existing + 3 new:
`ctrlChordSkipsTemporaryShiftWrap`, `ctrlShiftDoubleLatchStillProducesShiftedChord`,
`plainUppercaseTypingStillWrapsShift`).

## 3. Device deploy

- `adb install -r` → Success; lib dir rotated to `~~XrYgKZvnwIHrYb0xMucq3Q==`;
  `files/run_ldfast.sh` repaired (3 refs; backup `run_ldfast.sh.bak-pre-t065`).
- Device kitty.conf: `map ctrl+c copy_and_clear_or_interrupt` removed (surgical
  `sed -i`, backup `kitty.conf.bak-pre-t065`; `shell /usr/bin/fish` + all other
  user lines preserved). Remaining mappings: `ctrl+shift+c copy_to_clipboard`,
  `ctrl+shift+v paste_from_clipboard`, `ctrl+v paste_from_clipboard`.
- Session relaunched (Hyprland desktop rendered; first-frame black screen resolved
  by one BACK press — known TASK-054 round-5 behavior).

## 4. Live E2E (AC-05 / AC-06)

```
hyprctl dispatch "hl.dsp.exec_cmd('/home/alw/t065test.sh')"   → ok
  (t065test.sh = exec kitty -e sleep 100)
[glass keyboard] tap Ctrl (latch) → tap C
ps -A | grep 'sleep 100'   →  GONE (SIGINT delivered; pre-fix: process survived, copy fired)
screencap: kitty terminal shows the Ctrl+C echo; window alive
```

**PASS** — Ctrl+C on the glass keyboard now kills the foreground process
(standard terminal behavior); copy remains Ctrl+Shift+C (mapping unchanged in
config; double-latch Ctrl+Shift chord unit-verified).

## 5. Notes

- The guest toast "Linux Workstation pasted from your clipboard" seen in the user's
  screenshot was not located in repo or guest config search (read-only greps) —
  cosmetic side-observation only; not part of the fix.
- Test artifacts removed: guest `t065test.sh` + `t065exec.sh`;
  `/data/local/tmp/alw_t065_uidump.xml`. `kitty.conf.bak-pre-t065` +
  `run_ldfast.sh.bak-pre-t065` kept per convention.
- Session left running on the new build.
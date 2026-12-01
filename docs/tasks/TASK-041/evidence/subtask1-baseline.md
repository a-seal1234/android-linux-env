# TASK-041 / SUBTASK-1 — Baseline Verification Results

**Owner:** worker · **Date:** 2026-11-29 · **Device:** d370854b (Xiaomi Pad 8)
**Scope:** deploy fresh preload + install APK + run P1–P10 probe matrix.
**Verdict table at end. All FAIL rows are the normative input for SUBTASK-2/3/4.**

---

## 0. Freshness gate (host)

`git status --short --branch` → only the known TASK-041 WIP (15 modified files +
untracked `core/proot/native/ld_fast/`, `LdFastRunner.kt`, `lib_ld_fast.so`,
`LdFastRunnerTest.kt`, `docs/tasks/TASK-041/`, `.commandcode/`). Nothing else.

APK: `app/build/outputs/apk/debug/app-debug.apk` = **30736976 bytes**, mtime
2026-11-29 13:17. All modified `.kt`/`.cpp` sources have mtime ≤ 2026-11-29 13:16
(except excluded `libvfs_preload.c` at 15:59). **No rebuild needed; APK is current.**

Preload source: `core/proot/native/ld_fast/libvfs_preload.c` =
**125516 bytes**, mtime 2026-11-29 15:59 (current).

## 1. APK install

`adb -s d370854b install -r app/build/outputs/apk/debug/app-debug.apk` →
`Success`.

## 2–4. Staging, compile, deploy

- Staged `libvfs_preload.c` → guest `/tmp` via `files/fakefs/tmp`. Confirmed listed.
- Compiled in-guest with guest gcc: `gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE
  /tmp/libvfs_preload.c -o /tmp/libvfs_preload.so -ldl -lpthread` → **exit 0**.
  Warnings were present but are all pre-existing source warnings (unused `real_*`
  function pointers, `nonnull` comparisons, `-Wformat-truncation`). The expected
  `_GNU_SOURCE redefined` warning is present. No errors.
- Deployed with backup:
  - `libvfs_preload.so` (new) = **145872 bytes**, mtime 2026-11-29 17:58.
    (expected 130–150 KB — in range.)
  - `libvfs_preload.so.stale-82344` (backup) = **82344 bytes**, mtime 2026-11-29 17:58.

`LD_PRELOAD` in guest resolves to the new file (145872 bytes).

### ⚠ Critical harness caveat (affects every probe)

`run_ldfast.sh` passes the guest command as `$*` to `exec "$LD_FAST_LD" ...
/bin/bash -c "$*"`. The guest command **must** be quoted so the guest bash, not the
host/device shell, receives it as a single argument. From the local host, wrap the
whole `adb shell` payload in **double quotes** and escape inner `$` as `\$`, e.g.:

```
adb -s d370854b shell "run-as com.alw.workstation sh files/run_ldfast.sh 'bash /tmp/pN.sh'"
```

Using single quotes on the local host strips the quoting and the guest command is
mangled (runs as bionic `/system/bin/sh`, bionic PATH, `USER=shell`, `/bin/bash`
missing). All probes below were run with the corrected quoting and executed as the
guest glibc bash (`PATH=/usr/local/bin:/usr/bin:/bin:…`, `HOME=/home/alw`,
`USER=alw`, `LANG=C.UTF-8`).

---

## 5. Probe matrix results

### P1 — locale
Cmd: `echo $LANG; locale -a | head -3`
```
C.UTF-8
C
C.utf8
POSIX
```
**PASS** — `LANG=C.UTF-8`; locale list contains `C.utf8`.

### P2 — tcsetpgrp/tcgetpgrp (pre-SUBTASK-3 expected FAIL)
Cmd: `python3 -c "import os,pty; m,s=pty.openpty(); os.tcsetpgrp(s,os.getpgrp()); print('PGRP', os.tcgetpgrp(s)==os.getpgrp())"`
```
OSError: [Errno 25] Inappropriate ioctl for device
  File "<string>", line 1, in <module>
    import os,pty; m,s=pty.openpty(); os.tcsetpgrp(s,os.getpgrp()); ...
                                      ~~~~~~~~~~~~
OSError: [Errno 25] Inappropriate ioctl for device
```
**FAIL** — raw errno **25** (`Inappropriate ioctl for device`). `PGRP` never printed.
Matches expected pre-SUBTASK-3 outcome. **Feeds SUBTASK-3.**

### P3 — pty probe (pre-SUBTASK-3 expected `BASH_STATE STOPPED`)
Cmd: `python3 /tmp/pty_probe.py`
```
BASH_STATE RUNNING
```
(canonical `pty_probe.py` output — printed only STOPPED/RUNNING).
Refined probe that also reports exited/signal state:
```
BASH_STATE EXITED 0
```
**FAIL** — expected `BASH_STATE STOPPED` (SIGTTIN); got `BASH_STATE RUNNING`
(canonical) / bash actually **exited 0** (refined). This is the "no job control"
symptom — bash does not stop on SIGTTIN. **Feeds SUBTASK-3.**

### P4 — DNS via getent (pre-SUBTASK-4)
Cmd: `getent hosts example.com; echo rc=$?`
```
rc=2
```
**FAIL** — no IPv4 line, `rc=2`. Note: raw UDP DNS to `8.8.8.8:53` and `1.1.1.1:53`
both succeed (`ancount=2`), but the guest's resolver/`getent` fails to resolve.
This is a real DNS-resolution failure (not just no-network). **Feeds SUBTASK-4.**

### P5 — curl https (pre-SUBTASK-4)
Cmd: `curl -m 10 -sS -o /dev/null -w '%{http_code}' https://example.com; echo " rc=$?"`
```
000 rc=6
curl: (6) Could not resolve host: example.com
```
**FAIL** — `rc=6`, "Could not resolve host: example.com".
Context (network isolation test): guest TCP egress to `1.1.1.1:443` and `8.8.8.8:443`
= OK; to `93.184.216.34:443` (example.com IP) = timed out. The host (bionic) also
cannot ping `93.184.216.34` (100% loss) but can ping `8.8.8.8`. So example.com's IP
is unreachable from this network, and the guest resolver also fails. The primary
guest-side symptom is DNS resolution failure. **Feeds SUBTASK-4.**

### P6 — /dev/shm
Cmd: `echo x > /dev/shm/t && cat /dev/shm/t && rm /dev/shm/t && echo SHM_OK`
```
x
SHM_OK
```
**PASS** — `x` then `SHM_OK`, rc=0.

### P7 — full desktop (regression check)
Action: `adb -s d370854b shell am start -n com.alw.workstation/.MainActivity`,
tapped **Launch GUI** (uiautomator bounds `[2738,334][3079,466]`, center 2909,400).
Hyprland started (PID 27050, comm `Hyprland`); desktop renders — logcat shows
`ALW::WaylandBridgeNative: dmabuf: mmap fallback blit active (3200x2136 …)`.

`logcat -d | grep -cE 'lib_proot\.so'` → **128** (expected 0).
`logcat -d | grep -E 'FallbackTriggered|SafeMode|LabWC'` → no matching lines
(only unrelated `cr_WebViewSafeMode` line, filtered).

All 128 `lib_proot.so` lines are SELinux audit denials from the proot process
(PID 27035, comm `lib_proot.so`):
```
W lib_proot.so: type=1400 audit(...): avc: denied { setattr } for name="/" dev="proc" ...
W lib_proot.so: type=1400 audit(...): avc: denied { setattr } for name="status" dev="proc" ...
```
Parent chain of Hyprland (27050): `Hyprland ← start-hyprland ← dbus-run-session ←
lib_proot.so(27035) ← app_process64`. **The session runs under proot.**
**FAIL** — `lib_proot.so` count = 128 (expected 0). Proot is active in the session
(the WIP does not eliminate proot; the desktop renders but is proot-backed).
No fallback lines.

### P8 — physical mouse
**NOT APPLICABLE** — requires a physical mouse (hover/click). Cannot be performed
headlessly via adb.

### P9 — live session: wayland sockets + kitty (SUBTASK-3)
Cmd: `ls files/runtime/session-arch-xiaomi-pad-8/`
```
… wayland-0 … wayland-1 …
```
Both `wayland-0` and `wayland-1` sockets are present. ✅

`hyprctl dispatch exec kitty` →
```
HYPRLAND_INSTANCE_SIGNATURE not set! (is hyprland running?)
```
**BLOCKED** — `hyprctl` cannot connect because the running Hyprland (PID 27050) has
no `HYPRLAND_INSTANCE_SIGNATURE` in its environment, so the exec step (and the
follow-on `echo $WAYLAND_DISPLAY` check) cannot run. The socket-presence half
passes; the hyprctl/kitty half is blocked by the missing signature. **Feeds
SUBTASK-3.**

### P10 — live session: chromium/firefox (SUBTASK-4)
`hyprctl dispatch exec chromium …` / `firefox …` → **BLOCKED** — same
`HYPRLAND_INSTANCE_SIGNATURE not set` blocker as P9; `hyprctl` cannot dispatch.
Additionally, example.com is unreachable from this network (see P5), so the
`https://example.com` render check cannot pass even if dispatched. **Feeds
SUBTASK-4.**

---

## Verdict table

| # | Probe | Expected (fresh WIP) | Actual | Verdict | Feeds |
|---|---|---|---|---|---|
| P1 | locale (`$LANG`, `locale -a`) | `LANG=C.UTF-8`; `C.utf8` present | `C.UTF-8`; `C.utf8` present | **PASS** | — |
| P2 | `tcsetpgrp`/`tcgetpgrp` | — (pre-SUBTASK-3 FAIL expected) | `OSError: [Errno 25]` | **FAIL** | SUBTASK-3 |
| P3 | pty probe | `BASH_STATE STOPPED` | `BASH_STATE RUNNING` (bash exited 0) | **FAIL** | SUBTASK-3 |
| P4 | `getent hosts example.com` | `rc=0` + IPv4 line | `rc=2`, no output | **FAIL** | SUBTASK-4 |
| P5 | `curl https://example.com` | `200 rc=0` | `000 rc=6` "Could not resolve host" | **FAIL** | SUBTASK-4 |
| P6 | `/dev/shm` write/read | `x` then `SHM_OK`, rc=0 | `x` `SHM_OK` | **PASS** | — |
| P7 | full desktop | renders; `lib_proot.so`=0; no fallback | renders; `lib_proot.so`=128; no fallback | **FAIL** | (regression) |
| P8 | physical mouse | 1:1 cursor; L/R click | n/a — physical mouse required | **N/A** | SUBTASK-2 |
| P9 | wayland sockets + kitty | `wayland-0`+`wayland-1`; kitty prompt; `WAYLAND_DISPLAY`≠`wayland-0` | sockets present; `hyprctl` blocked (no sig) | **BLOCKED** | SUBTASK-3 |
| P10 | chromium/firefox | page renders; no link/proot/NAME_NOT_RESOLVED | `hyprctl` blocked (no sig); net unreachable | **BLOCKED** | SUBTASK-4 |

**Summary:** P1, P6 PASS. P2, P3, P4, P5, P7 FAIL (recorded). P8 not applicable
(physical input). P9, P10 blocked in this baseline session because Hyprland has no
`HYPRLAND_INSTANCE_SIGNATURE` (so `hyprctl` cannot dispatch); example.com is also
unreachable from this network.

## Environment / network notes for SUBTASK-2/3/4

- Guest bash is the real glibc (correct PATH/HOME/USER/LANG). Preload (145872 B) is
  loaded via `LD_PRELOAD`.
- Raw DNS to 8.8.8.8:53 / 1.1.1.1:53 succeeds, but guest resolver (`getent`/
  `gethostbyname`) fails → the DNS-redirect fix is not working in-guest (SUBTASK-4).
- example.com's IP (93.184.216.34) is unreachable from this network (host ping =
  100% loss; guest TCP = timeout), while 8.8.8.8 / 1.1.1.1 are reachable. So P5's
  "could not resolve" is compounded by a network-egress block to that specific host.
- Session runs under proot (128 SELinux audit denials in logcat) — proot not
  eliminated by the WIP (regression note).
- Hyprland lacks `HYPRLAND_INSTANCE_SIGNATURE`, blocking `hyprctl` dispatch for
  P9/P10 in this baseline.

## SUBTASK-2

Physical mouse (`SOURCE_MOUSE`): hover/click scale parity + `BUTTON_SECONDARY`→`BTN_RIGHT`.
Full write-up: `subtask2-mouse.md` (same dir).

- **Fixed (Kotlin, `InputDispatcher.kt`):** relative `AXIS_RELATIVE_X/Y` deltas now divided by
  `viewScale()` (was raw) so hover/click/delta share one guest-logical space; `TOOL_TYPE_FINGER`
  events carrying `SOURCE_MOUSE` now route to `dispatchMouseEvent` (was always to the touch path);
  buttons mapped to evdev `272/273/274/275/276`; `ACTION_SCROLL` early-returns so wheel never
  becomes a click. `configureSurfaceScale(scale)` fed by `DashboardViewModel`.
- **Unit:** `./gradlew :bridge:wayland:test` BUILD SUCCESSFUL — `InputDispatcherTest` 20/20,
  0 failures (incl. new `testMouseRelativeDeltasDividedBySurfaceScale`,
  `testMouseSourceFingerToolTypeRoutedToPointerPath`, `testRealFingerTouchStillDispatchedToTouchPath`,
  `testMouseAbsoluteCoordinatesDividedBySurfaceScale`, `testMouseSecondaryButtonMapsToBtnRight`,
  `testMouseScrollDoesNotEmitButtonOrTouch`).
- **Build/install:** `./gradlew :app:assembleDebug` BUILD SUCCESSFUL; `adb install -r
  app-debug.apk` → Success (on d370854b).
- **On-device logcat:** `input mouse move 1600 1200` + `input mouse tap 1600 1200` → both hover
  and click take the absolute branch → `sendPointerAbsolute(1600/1.6, 1200/1.6)` = (1000,750).
  Hover and click land in the same scaled space (no teleport).
- **Grid test via `hyprctl cursorpos`: BLOCKED** — live Hyprland (PID 27074) has no
  `HYPRLAND_INSTANCE_SIGNATURE` (same P9 blocker), so `hyprctl` cannot connect. Out of scope
  for SUBTASK-2 (Kotlin-only).
- **Physical confirmation needed (needs a real mouse on the Pad):** grid points (800,600)/
  (1600,1200)/(2400,1800) → cursor at x/1.6 y/1.6; right-click opens context menu; wheel scrolls
  without clicks; no teleport on press/release; finger + stylus regression.

**Verdict:** Kotlin fix complete and verified at unit + on-device logcat level. On-device `hyprctl`
grid and physical-mouse checklist **blocked / need manual physical-mouse confirmation** (P9
signature blocker, out of scope).

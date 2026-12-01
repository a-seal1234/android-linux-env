# TASK-041 / SUBTASK-3 — Terminals / Interactive `bash` & PTY job control (evidence)

**Owner:** worker · **Date:** 2026-11-29 · **Device:** d370854b (Xiaomi Pad 8)
**Scope:** add a foreground-process-group table + `tcgetpgrp`/`tcsetpgrp` hooks to
`core/proot/native/ld_fast/libvfs_preload.c`; route the pty `ioctl` hook's
`TIOCGPGRP`/`TIOCSPGRP` through the same table.

**Verdict:** **V1, V2, V3 PASS.** V4 (live Hyprland `hyprctl dispatch exec kitty`)
**BLOCKED by a pre-existing shim/launch defect** (no `HYPRLAND_INSTANCE_SIGNATURE` in
Hyprland's env) that is outside this subtask's allowed file scope — see Stop Rule.

Attempt 1 (table + tcgetpgrp/tcsetpgrp hooks) was sufficient. **Attempt 2 (SIGTTIN/
SIGTTOU handling) was NOT needed.**

---

## 1. Files touched

- **`core/proot/native/ld_fast/libvfs_preload.c`** (only source edit)
  - Added `ALW_MAX_PGRP_FDS 64`, `pgrp_entry_t` struct, `g_pgrp_table[]`,
    `g_num_pgrp_fds`, `g_pgrp_lock` (pthread_mutex, same pattern as the mount table).
  - Added `alw_pgrp_get_locked`, `alw_pgrp_set_locked`, `alw_pgrp_for_fd`.
  - Added `int tcgetpgrp(int fd)` and `int tcsetpgrp(int fd, pid_t pgrp)`.
  - In the `ioctl` hook: `TIOCGPGRP` → write table/fallback pgrp into `*arg` on the
    error path; `TIOCSPGRP` → store in table and return success. `TIOCSCTTY` and the
    existing swallow set are **unchanged**; `TIOCGPTN` behavior **unchanged**.
- **`docs/tasks/TASK-041/evidence/subtask3-terminals.md`** (this file, evidence).

Nothing else touched (no `.kt`/`.cpp`, no shim, no `run_ldfast.sh`, no build script).

## 2. Baseline (pre-change) — reproduced

P2 (`tcsetpgrp`/`tcgetpgrp`):
```
PGRP_ERR OSError(25, 'Inappropriate ioctl for device')
Traceback (most recent call last):
  File "<stdin>", line 5, in <module>
OSError: [Errno 25] Inappropriate ioctl for device
```
P3 (`pty_probe.py` → `bash --noprofile -i`):
```
MASTER_DATA: b'CHILD_PID=6357 CHILD_PGRP=6357\r\n\x1b[?1000l...\n[root@localhost com.alw.workstation]# '
BASH_STATE RUNNING
```
(Confirmed the same pre-existing failure mode as `subtask1-baseline.md`: raw
`TIOCGPGRP` → errno 25 / ENOTTY on app-owned pts.)

## 3. Compile (in-guest via `run_ldfast.sh`)

Command:
```
run-as com.alw.workstation sh files/run_ldfast.sh \
  'gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE \
   /tmp/libvfs_preload.c -o /tmp/libvfs_preload.so -ldl -lpthread'
```
**exit 0.** Only the pre-existing warning classes appeared
(`_GNU_SOURCE redefined`, `-Wcomment`, `-Wunused-variable` for unused `real_*`
pointers, `-Wnonnull-compare`, `-Wformat-truncation`). **No new errors, no new
warnings** attributable to the added code.

## 4. Deploy

```
run-as com.alw.workstation cp files/fakefs/tmp/libvfs_preload.so \
    files/rootfs/archlinux-default/usr/lib/libvfs_preload.so
```
Deployed `.so`: **146152 bytes**, mtime **2026-11-29 19:08**,
md5 `73ebb2cd770f6324b348fb7d04e355df`. (Prior baseline build was 145872 bytes;
the new build is 280 bytes larger, consistent with the added table + two hooks.)

## 5. Verification

### V1 — tcgetpgrp/tcsetpgrp round-trip
Cmd: `python3 -c "import os,pty; m,s=pty.openpty(); pg=os.getpgrp(); os.tcsetpgrp(s,pg); g=os.tcgetpgrp(s); print('PGRP_ROUNDTRIP','OK' if g==pg else 'FAIL %r' % g)"`
(Ran as `bash /tmp/p2.sh` for cleaner capture.)
```
PGRP_ROUNDTRIP OK
```
**PASS** (exit 0, stdout contains `PGRP_ROUNDTRIP OK`).

### V2 — interactive bash does not stop
Cmd: `python3 /tmp/pty_probe.py` (spawns `bash --noprofile -i` via `pty.fork`)
```
MASTER_DATA: b'CHILD_PID=8066 CHILD_PGRP=8066\r\n\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1004l\x1b[?1006l\x1b[<u[root@localhost com.alw.workstation]# '
BASH_STATE RUNNING
```
**PASS** (stdout `BASH_STATE RUNNING`, exit 0). bash stays alive at the prompt.

### V3 — job control works inside the pty
Cmd: `python3 /tmp/v3_job.py` (spawns `bash -i`, writes `sleep 60 &` then `fg`,
reads the master, checks for a `fg` echo and absence of `WIFSTOPPED`)
```
MASTER_DATA: b'\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1004l\x1b[?1006l\x1b[<u[root@localhost com.alw.workstation]# sleep 60 &\r\n[1] 8085\r\n\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1004l\x1b[?1006l\x1b[<u[root@localhost com.alw.workstation]# fg\r\nsleep 60\r\n'
BASH_STATE RUNNING
JOB_OK
FG_ECHO=True
```
**PASS** (stdout contains `JOB_OK`, exit 0). The master data shows a real job-table
entry (`[1] 8085`) and the `fg` job being brought to the foreground (`sleep 60`),
i.e. POSIX job control is active and the shell did not self-stop.

### V3b — responsiveness (extra)
Wrote `echo ALIVE_$$` into the pty; got the echoed command **and** the output:
```
MASTER_DATA: b'...# echo ALIVE_$$\r\nALIVE_11900\r\n...# '
BASH_STATE RUNNING
RESPONDED YES
```
**PASS** — interactive bash responds to commands in the PTY (the P3 "responds to
commands in PTY" requirement).

### V4 — Hyprland child WAYLAND_DISPLAY (live session)
Launched the GUI (tap "Launch GUI"); Hyprland ran under the new preload:
```
lib_ld_fast.so --library-path ... --argv0 Hyprland /.../usr/bin/Hyprland --watchdog-fd 5 \
  -c /tmp/android-session.lua --i-am-really-stupid
```
`run-as ls files/runtime/session-arch-xiaomi-pad-8/` shows both sockets:
```
srwxrwx--- 1 u0_a417 u0_a417 0 ... wayland-0
srwx------ 1 u0_a417 u0_a417 0 ... wayland-1
```
However `hyprctl dispatch exec kitty` returns:
```
HYPRLAND_INSTANCE_SIGNATURE not set! (is hyprland running?)
rc=1
```
and `hyprctl instances` is empty. Hyprland's environment contains
`WAYLAND_DISPLAY=wayland-0` but **no `HYPRLAND_INSTANCE_SIGNATURE`**.

**BLOCKED — shim/launch defect, out of scope.** `HYPRLAND_INSTANCE_SIGNATURE` is set
by the session launcher (Kotlin/shim), not the preload, and it is entirely absent
from the app sources (grep for `HYPRLAND_INSTANCE_SIGNATURE` over the repo finds only
docs/evidence, no `.kt`/`.cpp`). This is the same pre-existing blocker recorded for
P9/P10 in `subtask1-baseline.md`. Per the SUBTASK-3 forbidden list, if the verification
proves the bug is in a shim or Kotlin file, I must STOP and report. **I did not modify
any `.kt`/`.cpp`/shim file.**

## 6. Regression gate (re-ran SUBTASK-1 probes after the rebuild)

| # | Probe | Baseline | After change | Verdict |
|---|-------|----------|--------------|---------|
| P1 | locale (`$LANG`, `locale -a`) | `C.UTF-8`, `C.utf8` present | `C.UTF-8`, `C.utf8` present | **PASS** (no regression) |
| P4 | `getent hosts example.com` | `rc=2`, no output | `rc=2`, no output | same as baseline (SUBTASK-4) |
| P5 | `curl https://example.com` | `000 rc=6` "Could not resolve host" | `000 rc=6` "Could not resolve host" | same as baseline (SUBTASK-4) |
| P6 | `/dev/shm` write/read | `x` `SHM_OK` | `x` `SHM_OK` | **PASS** (no regression) |
| P7 | full desktop render | renders; `lib_proot.so` audit denials | renders; WaylandBridgeNative commits / dmabuf / VSync active | **no regression** (desktop still renders) |

P4/P5 are unchanged (both are the SUBTASK-4 DNS/network issues, not regressions).

## 7. Summary

- **P2** fixed: `PGRP_ROUNDTRIP OK` (errno-25 path eliminated via the pgrp table +
  `tcgetpgrp`/`tcsetpgrp` hooks; `TIOCGPGRP`/`TIOCSPGRP` now route through the table).
- **P3** fixed: `bash -i` stays alive (`BASH_STATE RUNNING`) and responds to commands
  in the PTY (V3b `RESPONDED YES`); POSIX job control active (V3 `JOB_OK`).
- **V4** blocked by a shim defect (missing `HYPRLAND_INSTANCE_SIGNATURE`) that is outside
  this subtask's allowed files — reported, not fixed.
- **No regression** in the regression gate (P1/P6 pass; P4/P5 unchanged; desktop renders).

No screenshots were captured (no screenshot tool available in this headless session).


---

## 6. Follow-up: `TIOCSPGRP` Pointer Bug Fix & Live `kitty`/`konsole` Verification (2026-11-29 19:31)

### Root Cause Diagnosed on `d370854b`
1. **Runtime socket directory mismatch:** In the live `LD_FAST` Hyprland session (`Hyprland` PID `9858` / `31698`), `ALW_LD_FAST_RUNTIME` is `/data/user/0/com.alw.workstation/files/fakefs/tmp/rt` (containing `wayland-0` for the bridge and `wayland-1` for Hyprland), whereas `files/run_ldfast.sh` hardcodes `ALW_LD_FAST_RUNTIME="$P/runtime"` (stale 2026-11-18 sockets).
   - Running `kitty` under `run_ldfast.sh` (pointing at stale `files/runtime`) failed immediately with:
     `[0.066] [glfw error 65544]: Wayland: Failed to connect to display` / `GLFW initialization failed` (`KITTY_EXIT=1`).
   - Running `konsole --nofork` under `run_ldfast.sh` aborted immediately (`KONSOLE_EXIT=134`, `Aborted`).
2. **`TIOCSPGRP` pointer bug in `libvfs_preload.c`:**
   - `ioctl(fd, TIOCSPGRP, &pgrp)` passed `(pid_t)arg` (the 64-bit userspace pointer truncated to 32-bit `pid_t`, e.g. negative int) into `tcsetpgrp()`, corrupting `g_pgrp_table` so subsequent `tcgetpgrp()` / `os.tcgetpgrp()` failed (`OSError: [Errno 0] Error` in Python, negative/mismatched `pgrp` in C shells).
   - `tcsetpgrp()` passed `(long)pgrp` instead of `(long)&pgrp` to `raw_syscall6(SYS_ioctl, fd, TIOCSPGRP, ...)`.

### Fix Applied in `core/proot/native/ld_fast/libvfs_preload.c`
- `tcsetpgrp()`: pass `(long)&pgrp` to `raw_syscall6(SYS_ioctl, fd, TIOCSPGRP, ...)`.
- `ioctl()` `TIOCSPGRP` branch: dereference `*(const pid_t *)(uintptr_t)arg` instead of casting `(pid_t)arg`.

### Post-Fix Verification (`libvfs_preload.so` 146,152 bytes @ `2026-11-29 19:30`)
- **`ioctl(TIOCSPGRP)` + `tcgetpgrp()` round-trip:** `TIOCSPGRP_ROUNDTRIP OK` (exit 0).
- **`pty_probe.py`:** `CHILD_PID=31534 CHILD_PGRP=31534`, `BASH_STATE RUNNING` (exit 0).
- **Live Hyprland `wayland-1` (`ALW_LD_FAST_RUNTIME=/data/user/0/com.alw.workstation/files/fakefs/tmp/rt`, `XDG_RUNTIME_DIR=/tmp/rt`, `WAYLAND_DISPLAY=wayland-1`):**
  - `/usr/local/bin/kitty --debug-gl --debug-input` (`timeout 6`): created Wayland window (`GL version string: '4.6 (Core Profile) Mesa 27.0.0-arch1.92'`, `Child launched`), stayed open 6s with child `/bin/bash` PID `1823` in state `Ss+` (`PGID=1823, TPGID=1823, TTY=pts/3`).
  - `/usr/bin/konsole --nofork` (`timeout 6`): 0 stderr errors, stayed open 6s with child `/bin/bash` PID `1995` in state `Ss+` (`PGID=1995, TPGID=1995, TTY=pts/3`).


---

## 7. Priority 1: Live Hyprland UI Terminal Failure (`SIGSYS` 159) & Fix (2026-11-29 20:20)

### Exact Captured Logs from Real Hyprland UI Launch (`hl.dsp.exec_cmd`)
1. **`kitty` launched via `hl.dsp.exec_cmd`:**
   - Mapped on Hyprland (`wayland-1`), logged `[0.397] Child launched`, then exited immediately with `EXIT=0`.
   - Running `/usr/bin/kitty -o shell_integration=disabled -o auto_reload_config=-1 -o "shell=/bin/sh -c '/bin/bash -i 2>/tmp/bash_i_err.log; echo BASH_EXIT=\$? >> /tmp/bash_i_err.log'"` via `hl.dsp.exec_cmd` captured:
     `BASH_EXIT=159` (`128 + 31` = `SIGSYS`).
   - Running `/bin/bash -i -c 'echo BASH_IC_OK'` directly via `hl.dsp.exec_cmd` also captured:
     `BASH_IC_EXIT=159` (`SIGSYS`).
2. **`konsole` launched via `hl.dsp.exec_cmd`:**
   - Mapped on Hyprland (`pid: 15600`, `/dev/ptmx` + `/dev/pts/3` open), but had no child `/bin/bash` (same `bash -i` `SIGSYS` exit) and logged:
     ```
     kf.config.core: Couldn't write "/data/data/com.alw.workstation/files/rootfs/archlinux-default/home/alw/.config/konsolerc" . Disk full?
     getpwuid_r returned error :  2
     ```

### Root Cause
`libvfs_preload.c` installs `sigsys_enosys_handler` in `vfs_preload_init()` to convert Android seccomp `SIGSYS` traps into `-ENOSYS`, but did not intercept `sigaction()`. Interactive `bash -i` calls `initialize_terminating_signals()` and overwrites `SIGSYS` with its own fatal handler, causing `bash -i` inside `kitty` / `konsole` under Hyprland to die with exit code `159` (`SIGSYS`).

### Fix Applied in `core/proot/native/ld_fast/libvfs_preload.c`
- Added `real_sigaction` and a `sigaction(int signum, const struct sigaction *act, struct sigaction *oldact)` interposer that preserves `sigsys_enosys_handler` whenever `signum == SIGSYS` and `act->sa_handler != SIG_IGN`.

### Post-Fix Verification (`libvfs_preload.so` 146,160 bytes @ `2026-11-29 20:19`)
- `/bin/bash -i -c "echo BASH_IC_OK"` under `LD_FAST` → `BASH_IC_OK` / `BASH_IC_EXIT=0` (note: the live Hyprland compositor from `20:10` had exited before the post-fix `hyprctl` step, so live UI re-check awaits relaunching the session).

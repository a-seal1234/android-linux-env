# TASK-041 / SUBTASK-3 — Terminals / Interactive `bash` & PTY job control (`libvfs_preload.c` only)

**Owner:** worker (Bonsai 2.5) · **Harness:** local Linux + `adb -s d370854b`
**Prerequisites:** SUBTASK-1 (fresh preload deployed + compiled; baseline probes P2/P3/P9 recorded)
**Branch:** `main` (uncommitted TASK-041 WIP — preserve it)

## Goal

Interactive shells under LD_FAST must have working POSIX job control: `bash -i` must not stop
itself with `SIGTTIN`, `tcgetpgrp`/`tcsetpgrp` must round-trip, and Hyprland's child terminals
must target Hyprland's own `WAYLAND_DISPLAY` socket. All changes are confined to the preload.

## What the WIP already covers (verified on-device, do not redo)

`core/proot/native/ld_fast/libvfs_preload.c` already hooks (see TASK-041 TASK.md / progress.md):

- `ttyname_r`/`ttyname`/`__ttyname_r_chk`, `isatty` (resolves `/proc/self/fd/<fd>`, reports
  `/dev/pts/N`), `tcgetattr`/`tcsetattr`/`tcflush`/`tcdrain`/`tcflow`/`tcsendbreak`,
  `setsid`, `grantpt`, `unlockpt`, `chown*`, `chmod*`, `chdir` fallback;
- pty `ioctl` swallow for the denials Android enforces (`TIOCSCTTY`, `TIOCSPGRP`, …);
  `TIOCGPTN` is defined (`0x80045430`) in the pty ioctl section;
- `pty.openpty()` + `fast_data_types.spawn()` verified (`SPAWN_OK` on the PTY);
- Hyprland child socket re-resolution already exists in the `alw-gui-run` shim: children are
  pointed at the newest non-`wayland-0` socket (kitty/quickshell verified 2026-11-28).

## The actual gap (grep-confirmed)

`tcgetpgrp`, `tcsetpgrp`, `tcgetsid` and any `SIGTTIN`/`SIGTTOU` awareness are **completely
absent** from `libvfs_preload.c` (0 matches). Consequence: glibc's `tcgetpgrp()` issues the raw
`TIOCGPGRP` ioctl, which Android app domains deny or which returns garbage for app-owned
`/dev/pts`; `bash -i` sees "not foreground" and stops itself with `SIGTTIN` (`jobs` dead,
"no job control", stopped shells).

## Allowed Files

You may touch ONLY:

- `core/proot/native/ld_fast/libvfs_preload.c`
- `docs/tasks/TASK-041/evidence/subtask3-terminals.md` (create; your evidence)

**Forbidden:** every `.kt`/`.cpp` file, `RiceShimGenerator.kt` (shim fixes belong to SUBTASK-4),
`ld_fast_launch.sh`, `build_vfs_preload.sh`, `TASKS.md`, `TASK-041/TASK.md`. If the verification
proves the bug is in a shim or Kotlin file, **STOP and report** with the evidence.

## On-Device Harness Rule (MANDATORY)

- EVERY device command: `adb -s d370854b shell run-as com.alw.workstation …`, optionally
  `sh files/run_ldfast.sh '<guest command>'` for guest execution.
- `files/run_ldfast.sh` execs the guest `/bin/bash` — ALWAYS pass a guest command; NEVER pass
  the host `/system/bin/sh` (or any bionic binary) as the guest command.
- NEVER extract the rootfs to `/data/local/tmp`; NEVER use the NDK. The only compiler is the
  guest `gcc` invoked through `run_ldfast.sh`.
- Single-file staging via `adb push /data/local/tmp/` + `run-as cp` into `files/fakefs/tmp/`
  is permitted.
- Deploy loop for every source edit (no gradle needed — C only):
  1. `adb push core/proot/native/ld_fast/libvfs_preload.c /data/local/tmp/`
  2. `run-as cp /data/local/tmp/libvfs_preload.c files/fakefs/tmp/libvfs_preload.c`
  3. `run-as sh files/run_ldfast.sh 'gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE /tmp/libvfs_preload.c -o /tmp/libvfs_preload.so -ldl -lpthread'` (exit 0; `_GNU_SOURCE redefined` warning tolerated)
  4. `run-as cp files/fakefs/tmp/libvfs_preload.so files/rootfs/archlinux-default/usr/lib/libvfs_preload.so`
  5. re-run the failing probe

## Work Plan (implement exactly this, nothing speculative)

1. Add a tiny foreground-process-group table in `libvfs_preload.c`, following the file's
   existing style (no allocation in hot paths, same locking/g_init patterns as the mount table):
   a fixed array (e.g. 64 slots of `{int fd; pid_t pgrp;}` + used count, linear scan).
2. Hook `tcgetpgrp(int fd)`: if a pgrp is stored for `fd`, return it; otherwise issue the raw
   `TIOCGPGRP` ioctl via `raw_syscall6`; if that fails (denied), return `getpgrp()` of the
   calling process (a terminal this process owns treats *itself* as foreground — this is what
   stops the `SIGTTIN` self-stop).
3. Hook `tcsetpgrp(int fd, pid_t pgrp)`: store in the table and return `0` (the raw
   `TIOCSPGRP` ioctl may additionally be issued best-effort; it must not fail the call).
4. Route the existing pty `ioctl` hook's `TIOCGPGRP`/`TIOCSPGRP` cases through the same table
   (keep `TIOCSCTTY` and the existing swallow set unchanged; `TIOCGPTN` behavior unchanged).
5. **Attempt 2 only, if the probe below still fails:** handle the residual `SIGTTIN`/`SIGTTOU`
   self-stop (e.g. make `kill`/`tgkill` no-op `SIGTTIN`/`SIGTTOU` when the target is the calling
   process and the fd table says the caller is foreground). Do not go beyond this.

## Pass/Fail Verification

Run each via `adb -s d370854b shell run-as com.alw.workstation sh files/run_ldfast.sh '<cmd>'`:

- **V1 — tcgetpgrp/tcsetpgrp round-trip** (exit 0, stdout contains `PGRP_ROUNDTRIP OK`):
  ```bash
  python3 -c "import os,pty; m,s=pty.openpty(); pg=os.getpgrp(); os.tcsetpgrp(s,pg); g=os.tcgetpgrp(s); print('PGRP_ROUNDTRIP','OK' if g==pg else 'FAIL %r' % g)"
  ```
- **V2 — interactive bash does not stop** (stdout `BASH_STATE RUNNING`, exit 0). Push this as
  `files/fakefs/tmp/pty_probe.py` (via `/data/local/tmp` + `run-as cp`):
  ```python
  import os, pty, time
  pid, fd = pty.fork()
  if pid == 0:
      os.execv('/bin/bash', ['bash', '--noprofile', '-i'])
  time.sleep(2)
  wpid, status = os.waitpid(pid, os.WNOHANG | os.WUNTRACED)
  print('BASH_STATE', 'STOPPED' if os.WIFSTOPPED(status) else 'RUNNING')
  os.kill(pid, 9); os.waitpid(pid, 0)
  ```
  then: `python3 /tmp/pty_probe.py`
- **V3 — job control works inside the pty** (stdout contains `JOB_OK`, exit 0):
  ```python
  # append to the probe (or a second script): spawn bash -i, write "sleep 60 &\nfg\n",
  # read the master for ≥1 "fg" echo and absence of a WIFSTOPPED state.
  ```
- **V4 — Hyprland child `WAYLAND_DISPLAY`** (live session): `hyprctl dispatch exec kitty` →
  in kitty `echo $WAYLAND_DISPLAY` must NOT be `wayland-0`, and
  `run-as ls files/runtime/session-arch-xiaomi-pad-8/` shows both `wayland-0` and Hyprland's
  socket. If a *shim* defect is proven here instead, STOP and report (see Forbidden).
- **Regression gate:** rerun SUBTASK-1 probes P1, P4–P7 — all still PASS (the preload rebuild
  must not regress DNS, `/dev/shm`, locale, or the desktop).

## Stop Rule

Maximum **2 fix attempts** (attempt 1 = the table + tcgetpgrp/tcsetpgrp hooks; attempt 2 = the
signal handling from Work Plan step 5). If V1/V2/V3 still fail, STOP immediately and report the
raw probe stdout/stderr and errno values, plus the exact deployed `.so` size/mtime proving which
build was tested.

## Hand-off

Write `docs/tasks/TASK-041/evidence/subtask3-terminals.md`: compile output, deployed `.so`
size/mtime, V1–V4 raw outputs, screenshots of the interactive kitty if captured.

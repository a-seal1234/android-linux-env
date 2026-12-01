# TASK-041 / SUBTASK-1 — Deploy & Baseline Verify Existing WIP

**Owner:** worker (Bonsai 2.5) · **Harness:** local Linux + `adb -s d370854b` (USB, confirmed connected)
**Prerequisites:** none (execute FIRST) · **Blocks:** SUBTASK-2, SUBTASK-3, SUBTASK-4
**Branch:** `main` (uncommitted TASK-041 WIP — preserve it; never `reset --hard` / `clean`)

## Goal

The TASK-041 fixes for all three remaining blockers exist in source but are **not deployed**:

| Artifact | State |
|---|---|
| `core/proot/native/ld_fast/libvfs_preload.c` | 125,516 bytes, mtime 2026-11-29 15:59 (current) |
| On-device `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so` | **82,344 bytes, mtime 2026-11-29 13:31 — STALE** (built before the 2026-11-29 source changes: `connect()`→real-nameserver DNS redirect, `route_exec` `/proc/self/exe` rewrite, `build_env_for_exec` PROOT env) |
| `app/build/outputs/apk/debug/app-debug.apk` | built 2026-11-29 13:17; installed `lastUpdateTime=2026-11-29 13:17:52`. All Kotlin WIP files have mtimes ≤ 2026-11-28 23:18 → APK is current (re-verify in step 0 anyway) |

This subtask deploys the fresh preload, installs the APK, and runs a fixed probe matrix to
classify each remaining blocker as PASS (no code needed) or FAIL (feed to SUBTASK-2/3/4).

## Allowed Files

You may touch ONLY:

- `app/build/outputs/apk/debug/` (gradle build output)
- `docs/tasks/TASK-041/evidence/subtask1-baseline.md` (create; your probe record)
- On-device files under `run-as com.alw.workstation` (`files/tmp`, `files/fakefs/tmp`, `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so` + its backup)

**Forbidden:** every repo source file (`libvfs_preload.c`, any `.kt`, any `.cpp`), `TASKS.md`,
`TASK-041/TASK.md` (other evidence files are read-only for you).

## On-Device Harness Rule (MANDATORY)

- EVERY device command must be one of:
  - `adb -s d370854b shell run-as com.alw.workstation <cmd>` (working dir = `/data/data/com.alw.workstation`), or
  - `adb -s d370854b shell run-as com.alw.workstation sh files/run_ldfast.sh '<guest command>'` for anything that must execute as a guest glibc process.
- `files/run_ldfast.sh` already execs the guest `/bin/bash -c '<guest command>'`. ALWAYS pass a
  guest command. NEVER pass the host `/system/bin/sh` (or any bionic binary) as the guest command.
- NEVER extract or copy the rootfs to `/data/local/tmp` or anywhere outside the app dirs.
  Pushing a *single source/probe file* to `/data/local/tmp` purely as a transfer hop, then
  `run-as ... cp` into the app dirs, is permitted.
- NEVER cross-compile with the NDK. Compile guest artifacts with the guest `gcc`
  (`files/rootfs/archlinux-default/usr/bin/gcc` → `aarch64-unknown-linux-gnu-gcc`) via `run_ldfast.sh`.
- Key on-device paths (under `run-as` cwd): rootfs `files/rootfs/archlinux-default`, fakefs
  `files/fakefs`, session runtime `files/runtime/session-arch-xiaomi-pad-8` (bridge socket `wayland-0`).

## Work Plan

0. **Freshness gate** (host):
   ```bash
   git status --short --branch          # must show the known WIP; nothing else
   ls -la app/build/outputs/apk/debug/app-debug.apk
   ```
   If any file in `git diff --name-only` (excluding `libvfs_preload.c`, `docs/`, `TASKS.md`) is
   newer than the APK mtime, run `./gradlew test assembleDebug` and require BUILD SUCCESSFUL.
1. **Install the APK:** `adb -s d370854b install -r app/build/outputs/apk/debug/app-debug.apk`
   → expect `Success`.
2. **Stage the current preload source** into the guest-visible fakefs `/tmp`:
   ```bash
   adb push core/proot/native/ld_fast/libvfs_preload.c /data/local/tmp/libvfs_preload.c
   adb -s d370854b shell run-as com.alw.workstation cp /data/local/tmp/libvfs_preload.c files/fakefs/tmp/libvfs_preload.c
   adb -s d370854b shell run-as com.alw.workstation sh files/run_ldfast.sh 'ls -la /tmp/libvfs_preload.c'
   ```
   The last command must list the file. If the fakefs `/tmp` mount is not visible, stage into
   `files/rootfs/archlinux-default/root/libvfs_preload.c` (guest `/root`) and use that path below.
3. **Compile in-guest** (expected exit 0; only warning allowed: `_GNU_SOURCE redefined`):
   ```bash
   adb -s d370854b shell run-as com.alw.workstation sh files/run_ldfast.sh \
     'gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE /tmp/libvfs_preload.c -o /tmp/libvfs_preload.so -ldl -lpthread'
   ```
4. **Deploy with backup:**
   ```bash
   adb -s d370854b shell run-as com.alw.workstation cp files/rootfs/archlinux-default/usr/lib/libvfs_preload.so files/rootfs/archlinux-default/usr/lib/libvfs_preload.so.stale-82344
   adb -s d370854b shell run-as com.alw.workstation cp files/fakefs/tmp/libvfs_preload.so files/rootfs/archlinux-default/usr/lib/libvfs_preload.so
   adb -s d370854b shell run-as com.alw.workstation ls -la files/rootfs/archlinux-default/usr/lib/libvfs_preload.so
   ```
   Expected: size differs from `82344` (approx. 130–150 KB) and mtime is now.
5. **Probe matrix** — run every probe, record actual stdout/exit code verbatim in
   `docs/tasks/TASK-041/evidence/subtask1-baseline.md` under PASS/FAIL per line. Do NOT fix
   anything here except what this subtask owns (deployment).

## Pass/Fail Verification (probe matrix)

Run via `adb -s d370854b shell run-as com.alw.workstation sh files/run_ldfast.sh '<cmd>'`:

| # | Guest command | Expected (fresh WIP) | Feeds |
|---|---|---|---|
| P1 | `echo $LANG; locale -a | head -3` | `LANG=C.UTF-8`; locale list contains `C.utf8` | (locale fix — regression check) |
| P2 | `python3 -c "import os,pty; m,s=pty.openpty(); os.tcsetpgrp(s,os.getpgrp()); print('PGRP', os.tcgetpgrp(s)==os.getpgrp())"` | Pre-SUBTASK-3 this is expected to **FAIL** (`PGRP False` or `OSError errno 25/13`). Record the raw errno. | SUBTASK-3 |
| P3 | `python3 /tmp/pty_probe.py` (script below) | Pre-SUBTASK-3 expected `BASH_STATE STOPPED` (SIGTTIN). Record it. | SUBTASK-3 |
| P4 | `getent hosts example.com; echo rc=$?` | `rc=0` and an IPv4 line (DNS connect-redirect in fresh preload) | SUBTASK-4 |
| P5 | `curl -m 10 -sS -o /dev/null -w '%{http_code}' https://example.com; echo " rc=$?"` | `200 rc=0` | SUBTASK-4 |
| P6 | `echo x > /dev/shm/t && cat /dev/shm/t && rm /dev/shm/t && echo SHM_OK` | `x` then `SHM_OK`, `rc=0` | SUBTASK-4 |
| P7 | Full desktop: `adb -s d370854b shell am start -n com.alw.workstation/.MainActivity`, tap **Launch** (use `uiautomator dump` to find the button bounds; profile backend must read `LD_FAST`), then: `adb -s d370854b logcat -d | grep -cE 'lib_proot\.so'` and `... | grep -E 'FallbackTriggered|SafeMode|LabWC'` | Hyprland desktop renders; `lib_proot.so` count 0; no fallback lines | (regression check) |
| P8 | In the live session, physical mouse: hover → cursor follows 1:1; left-click lands exactly under cursor; right-click opens context menu (not scroll) | Record PASS/FAIL verbatim per row | SUBTASK-2 |
| P9 | In the live session: `adb -s d370854b shell run-as com.alw.workstation ls files/runtime/session-arch-xiaomi-pad-8/` shows `wayland-0` **and** Hyprland's `wayland-1`; then `hyprctl dispatch exec kitty` → interactive `[root@localhost …]#` prompt; inside kitty `echo $WAYLAND_DISPLAY` ≠ `wayland-0` | Record; if `bash -i` shows `bash: no job control` or stops, that is the SUBTASK-3 symptom | SUBTASK-3 |
| P10 | In the live session: `hyprctl dispatch exec chromium --enable-logging=stderr https://example.com` → page renders; stderr has no `CANNOT LINK EXECUTABLE`, no `proot error`, no `ERR_NAME_NOT_RESOLVED`. Repeat with `firefox`. | Record PASS/FAIL | SUBTASK-4 |

`/tmp/pty_probe.py` (push to `/data/local/tmp/`, `run-as cp` into `files/fakefs/tmp/`):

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

## Stop Rule

Maximum **2 fix attempts** total for this subtask (e.g., recompile/redeploy after a failed
compile, or one alternate staging path). If a probe still cannot run or the compile fails
twice, STOP immediately and report the raw stderr/errno and the exact command that failed.

## Hand-off

Write `docs/tasks/TASK-041/evidence/subtask1-baseline.md` with: APK/build hashes or sizes, the
new `.so` size, and the P1–P10 verdict table (raw outputs for every FAIL). The FAIL rows are
the normative input for SUBTASK-2/3/4 scopes.

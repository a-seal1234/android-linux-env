# TASK-050 Phase 0 evidence probes (2026-12-08)

Device: Xiaomi Pad 8, USB ADB `d370854b` (wireless `192.168.51.161:42689` offline —
"No route to host"; USB only for the whole session).
Harness: `files/t50_probe.sh` (guest bash via staged loader, env shape of
`run_ldfast.sh`) and `files/t50_hycmd.sh` (hyprctl against the live session socket).
All guest commands run as uid 0 inside PRoot; guest `/tmp` = `files/fakefs/tmp`.

## Harness health (risk §5 "device/harness drift")

- `files/run_ldfast.sh` hardcodes the APK native-lib path hash
  (`/data/app/~~Yp4c…/com.alw.workstation-3vvKy…==/lib/arm64`). `adb install -r`
  changes that hash, so after the TASK-050 APK reinstall (2026-12-08 19:0x) the
  helper broke ("lib_ld_fast.so: inaccessible or not found").
- Both helpers were rewritten to resolve `APPSO` dynamically from a live loader
  process cmdline (`/proc/*/cmdline` first token ending in `/lib/arm64/lib_ld_fast.so`).
  Hyprctl additionally needs the VFS env (`LD_PRELOAD` + `ALW_LD_FAST_*`, copied
  from `run_ldfast.sh`) or the `/tmp/rt` socket mapping fails ("Couldn't connect
  … (4)").
- HyperOS hides guest processes from `ps`; reliable liveness checks are
  `/proc` cmdline scans (excluding the scanner's own pid) or `hyprctl clients`.
- **HyperOS background-network restriction**: the app sandbox has no network when
  backgrounded. Guest DNS/TCP work requires foregrounding first
  (`adb shell monkey -p com.alw.workstation -c android.intent.category.LAUNCHER 1`).
  Device behaviour, not a bug.
- **Benign noise**: `proot warning: can't chdir(...)/./.` during pacman
  transactions is PRoot init noise from static-ELF routing (ldconfig via
  `lib_proot.so`), not a failure. Recorded, not fixed.

## AC-01 — pacman cache / package-file failures

Baseline (previous agent, verified re-run this session):

- `pacman -Sy` → RC=0; `pacman -S --needed --noconfirm pv` → RC=0 with **no**
  `couldn't find or create package cache` warning and **no** `cannot open package
  file`; `pv` runs afterwards.
- Scriptlets/hooks route correctly per `ALW_EXEC_TRACE=1` (`/tmp/alw_exec_trace.log`):
  pacman via `branch=loader`, ldconfig (static ELF) via `branch=static_proot`,
  `/bin/sh` scriptlets via `branch=loader`.
- Deployed `libvfs_preload.so` proven identical to source: rebuilt in-guest from
  repo sources pushed to `/data/local/tmp/ld_fast_src/`; MD5
  `baa41ddeb05c7cdfc1979000a0852cda`, 152,504 B — matches
  `/usr/lib/libvfs_preload.so` on device.

Root cause (recorded): the failure was syscall-level divergence, not guest state.
aarch64 PRoot/seccomp blocks `faccessat2` (439) and lacks a `statvfs` syscall, so
pacman's cache-dir writability checks failed and it fell back to `/tmp`, then the
downloaded `.pkg.tar.xz` open failed. Fixes live in `vfs_exec_syscall.c` /
`vfs_fs_stat.c` (statvfs→statfs conversion, `faccessat2`→`faccessat` remap,
`chroot()` no-op hook, `strip_guest_preload()` for bionic children,
`LD_LIBRARY_PATH` re-export, usrmerge `/bin`→`/usr/bin` retry).

## AC-02 — PTY job control (SUBTASK-3 probes)

Probe sources: `/tmp/opencode/pty_probe.py`, `pty_job_probe.py`, `fish_job_probe.py`
(staged to guest `/tmp` during the session).

- V1 `PGRP_ROUNDTRIP OK` — tcgetpgrp/tcsetpgrp round-trip through the PTY hook.
- V2 `BASH_STATE RUNNING` — interactive bash does not self-stop (SIGTTIN closed).
- V3 `JOB_OK` — background/foreground, Ctrl+C interrupt, Ctrl+Z suspend and
  resume all behave.
- fish `FISH_JOB_OK` — job control OK (probe needs `TERM=dumb`: fish's terminal
  queries stall a naive pty probe; not a product defect).
- `vfs_pty.c` job-control table unchanged from SUBTASK-3 (two-attempt stop rule
  respected: no new hook attempts were needed).

## AC-03 — absolute DT_NEEDED

On-device (previous agent, re-verified):

- `ldd /usr/bin/mpv` resolves `libmujs.so`; `mpv --version` RC=0.
- pacman hook `/etc/pacman.d/hooks/99-alw-fix-dt-needed.hook` + normalizer
  `/etc/alw/fix-dt-needed.py` fire on transactions; in-session hook output format
  `[fix-dt-needed] APPLY: changes=N rewritten=N cached=N failed=N skip(...)=N`.
- Kill switch `ALW_ABSOLUTE_DT_NEEDED=0` and `--dry-run` present.

This session added a per-file `(mtime, size)` state cache (`/var/lib/alw-dt-needed-state`)
because the hook fires after **every** pacman transaction:

- Cold pass 15.2 s (37,307 files walked; 8,821 ELF candidates read).
- Warm pass 0.45–0.71 s (29,556 cached entries, incl. negative non-ELF decisions).
- Dry-run never populates state; files with unresolvable/missing targets are
  deliberately not cached so a later install can fix them.
- Host-side synthetic-ELF unit test (`/tmp/opencode/test_fix_dt_needed.py`):
  SONAME rewrite, basename fallback, missing-target non-cache + untouched file,
  already-bare untouched, kill switch — **ALL NORMALIZER TESTS PASSED**.

Design decision (board): the spec preferred a loader patch; the loader's raw
`openat` wrappers are not interposable by `libvfs_preload` and dlopen'd libraries
never pass the exec router, so loader binary surgery cannot work. Shipped instead:
pacman PostTransaction hook + one-shot provisioning pass doing same-size,
offset-preserving `.dynstr` rewrites of absolute `DT_NEEDED` → bare SONAME.
No per-binary manual patching; kill switch preserved.

## AC-04 — terminal CWD

- Root cause: `LdFastRunner.kt:248` sets `workingDir = rootfsDir`; the session
  tree (Hyprland → kitty) therefore inherits the host profile root as CWD.
  bash `pwd` reflects logical CWD (`$PWD`/typed path) while hooked `getcwd()`
  reverse-translates correctly — which is why the symptom only shows in
  getcwd-based prompts (fish) and in children that never `cd`.
- Harness proof: `cd /home/alw` + `pwd` + `os.getcwd()` all report `/home/alw`
  under LD_FAST once the chdir happens; the bug is purely the inherited CWD.
- **Live symptom reproduced** (old shim, 2026-12-08 18:33 session): kitty
  dispatched through Hyprland (`hl.dsp.exec_cmd("kitty")`) opened a window whose
  fish prompt showed `root@localhost /d/d/c/files` (= the app files dir), i.e.
  the session-inherited CWD, not `/home/alw`.
- Fix: `KITTY_SHIM` guarded `cd "$HOME"` before exec (spec-recommended shim-side
  chdir; `/usr/local/bin` precedes `/usr/bin` in PATH so keybind, menu and manual
  spawns all pass through it).
- Operational note: **the app re-stages the shim at every session launch** from
  the installed APK's `RiceShimGenerator` code — a mid-session manual deploy is
  overwritten on the next launch (observed 18:31 launch clobbering the 18:30
  deploy). Live verification of the fix therefore requires the rebuilt APK.

## Known issue observed (out of AC scope, recorded for the board)

Kitty startup under the LD_FAST session is slow and flaky: the 18:33 dispatch
showed its window ~3–5 min later; later dispatches (18:44, 19:0x control) never
showed a window within 4–15 min and eventually exited. The session degraded
between dispatches (control dispatch bypassing the shim also failed). Suspects:
GPU/EGL init retries under the freedreno shim and/or session resource pressure.
Not an AC-01..04 failure mode (pacman/PTY/DT_NEEDED/CWD chains are independent
of window mapping) but it blocks touch-driven live-terminal demos; tracked here
so it is not mistaken for a TASK-050 regression. A 19:24 plain `kitty` dispatch
on the fresh 19:02 session was followed by total session loss (Hyprland gone,
dashboard back) ~2 min later — the startup path is session-destabilizing, not
just slow (details in verification.md).
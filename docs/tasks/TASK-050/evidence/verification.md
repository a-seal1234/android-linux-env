# TASK-050 verification record (2026-12-08)

Companion to [phase-0-probes.md](phase-0-probes.md). Device: Xiaomi Pad 8, USB ADB
`d370854b`. Repo state at verification time: branch `main`, ahead 8 of
`origin/main`, all TASK-050 changes uncommitted at probe time and committed
after this record.

## Per-AC status

| AC | Status | Evidence |
|---|---|---|
| AC-01 pacman in live session | **Verified (harness/on-device)** | `pacman -Sy` RC=0; `pacman -S --needed --noconfirm pv` RC=0 with no cache warning and no `cannot open package file`; `pv` runs; hook/scriptlet routing per `ALW_EXEC_TRACE`; root cause (aarch64 `faccessat2`/`statvfs` divergence) recorded in `vfs_exec_syscall.c`/`vfs_fs_stat.c`. Live-window touch demo blocked by the pre-existing kitty startup crash (see "Live verification" below). |
| AC-02 PTY job control | **Verified** | SUBTASK-3 probes V1 `PGRP_ROUNDTRIP OK`, V2 `BASH_STATE RUNNING`, V3 `JOB_OK` (bg/fg, Ctrl+C, Ctrl+Z, resume) + fish `FISH_JOB_OK`; `vfs_pty.c` untouched (two-attempt stop rule respected). |
| AC-03 absolute DT_NEEDED | **Verified + integrated** | On-device: `ldd /usr/bin/mpv` resolves `libmujs.so`, `mpv --version` RC=0, hook + one-shot + `ALW_ABSOLUTE_DT_NEEDED=0` kill switch + `--dry-run`; state cache cold 15.2 s → warm 0.45–0.71 s; host synthetic-ELF tests all pass. Repo: `resources/alw/fix-dt-needed.py` shipped, materialized in provisioning Step 2 + one-shot pass at Step 8 tail; Kotlin test `testAbsoluteDtNeededNormalizerWired`. |
| AC-04 terminal CWD | **Fix implemented + unit-tested; live window confirmation blocked** | Root cause `LdFastRunner.kt:248 workingDir = rootfsDir`; live symptom reproduced under old shim (fish prompt `/d/d/c/files`); `KITTY_SHIM` guarded `cd "$HOME"` added (byte-identical to source-extracted shim); unit test `testKittyShimStartsInHomeDirectory`; fixed shim staged by fresh session from rebuilt APK (verified in deployed file). Window-level confirmation blocked by the pre-existing kitty startup crash (below). |
| AC-05 regression parity | **Green** | `./gradlew test` BUILD SUCCESSFUL (159 tasks); `./gradlew assembleDebug` BUILD SUCCESSFUL (APK 18:40); baselines: `/dev/shm` present, `bash -c true` real 0.014 s, `getent hosts archlinux.org` resolves (app foregrounded), Hyprland desktop boot with waybar + 2× quickshell + hyprpaper (screenshots). Firefox headless not re-run this session (recorded as not-covered, no related changes). |

## Gates & deploy provenance

- `./gradlew test` → BUILD SUCCESSFUL; `./gradlew assembleDebug` → BUILD SUCCESSFUL.
- `libvfs_preload.so` on device == source build: MD5 `baa41ddeb05c7cdfc1979000a0852cda`,
  152,504 B (in-guest rebuild from repo sources).
- Debug APK rebuilt (18:40) and reinstalled (`adb install -r`, data preserved);
  fresh session (19:02) staged the fixed `KITTY_SHIM` — confirmed in
  `files/rootfs/archlinux-default/usr/local/bin/kitty`.
- Helper drift fixed: `files/run_ldfast.sh` hardcodes the APK native-lib path hash,
  which `adb install -r` changes; `files/t50_probe.sh` / `files/t50_hycmd.sh`
  rewritten to resolve `APPSO` from a live loader process cmdline. Hyprctl helper
  needs the VFS env (`LD_PRELOAD` + `ALW_LD_FAST_*`) or `/tmp/rt` socket mapping fails.

## AC-03 design decision (board record)

The spec preferred patching the staged loader (`patch_ld_linux.py`). Rejected after
analysis: the glibc loader's raw `openat` wrappers are not interposable by
`libvfs_preload`, and dlopen'd libraries never pass the exec router, so loader-side
normalization cannot catch the failing opens. Shipped instead: pacman
PostTransaction hook + one-shot provisioning pass performing same-size,
offset-preserving `.dynstr` rewrites of absolute `DT_NEEDED` entries to bare
SONAMEs (basename fallback when the target has no SONAME). No per-binary manual
patching; `ALW_ABSOLUTE_DT_NEEDED=0` kill switch and `--dry-run` preserved.
Files with missing/unresolvable targets are never state-cached so a later install
can fix them.

## Live verification (kitty window) — blocked by pre-existing crash

- Session `hyprland.start` autostart (`alw-gui-run kitty --hold -e /bin/bash -c …`)
  leaves **no kitty process and no window**: the autostarted kitty crashes
  immediately (owner-confirmed behaviour), which looks like "the process never
  started". Reproduced in both the 18:31 and the 19:02 sessions.
- Manual `hl.dsp.exec_cmd("kitty")` dispatches: one window mapped ~3–5 min after
  dispatch (old shim, 18:33); later dispatches (new shim, old-shim control) never
  mapped a window within 4–15 min and exited. The session also degraded between
  dispatches (control dispatch bypassing the shim failed identically), so the
  flakiness is not attributable to the AC-04 shim change.
- Probe-environment kitty runs exit immediately (`RC=0`) regardless of shim
  version; the probe env differs from the session env (wayland socket target,
  dbus/systemd bus). Both observations are recorded, not diagnosed further.
- 2026-12-08 19:24 fresh-session plain `kitty` dispatch: the Hyprland socket
  stopped answering ~2 min later and **the whole session died** (no Hyprland
  process; app back on the dashboard). Logcat had already rotated past the
  event, so the crash cause is unrecovered; the correlation (dispatch →
  session loss) is recorded. Reinforces the follow-up: the kitty startup path
  under LD_FAST is session-destabilizing, not merely slow.
- Consequence: AC-01/AC-02/AC-04 cannot be touch-demonstrated in a live kitty
  window until the kitty startup crash under LD_FAST is fixed. That defect is
  outside the four AC chains (pacman syscall chain, PTY job-control hooks,
  DT_NEEDED normalization, inherited CWD) and is recorded here as a follow-up
  candidate; the harness/on-device evidence above carries the ACs.

## Board findings (non-AC)

- HyperOS background-network restriction: guest DNS/TCP requires the app
  foregrounded (`monkey -p com.alw.workstation …`); device behaviour, not a bug.
- `proot warning: can't chdir(...)/./.` during pacman transactions is benign
  PRoot init noise from static-ELF routing (ldconfig via `lib_proot.so`).
- The app re-stages shims at every session launch from the installed APK; manual
  mid-session shim deploys are clobbered on the next launch (observed 18:31).
- HyperOS hides guest processes from `ps`; use `/proc` cmdline scans (excluding
  the scanner pid) or `hyprctl clients` for liveness.
- `fish` probes need `TERM=dumb` under a naive pty harness (terminal queries
  stall); not a product defect.
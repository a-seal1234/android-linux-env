# TASK-046 — Live Wayland Session Verification (Electron, Zed, OpenCode, App Menu, Control Center & Audio)

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** On-device verification (live Hyprland session launched from Android app)
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** OpenCode agent / local Linux environment + `adb` (USB `d370854b`)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main` / `ab99ebfc2501bd19592c2f62e9ba70140e34f47d`
**Write scope:** `docs/tasks/TASK-046/**`, `TASKS.md`
**Risk:** Medium
**Status:** **In Progress** — claimed 2026-12-03; on-device verification run on `d370854b` @ `ab99ebfc`. **AC-02 PASS, AC-03 PASS, AC-04 PASS; AC-01/AC-05/AC-06 PARTIAL** (caveats below + human visual check recommended; no source changed). Evidence: [evidence/verification.md](evidence/verification.md).
**Depends on:** TASK-042 (LD_FAST VFS storage RW / `/dev/shm`; In Progress — code complete, on-device pending), TASK-043 (Firefox `-contentproc` crash fix; In Progress — headless verified, Wayland GUI check pending), TASK-041 (`LD_FAST`), TASK-046 depends transitively on TASK-024/035/036/039/040/041.

**Verification target:** Xiaomi Pad 8 (`d370854b`, model `25097RP43G`, Android 16/HyperOS), live Hyprland session launched from the Android app, `LD_FAST` execution backend, Freedreno KGSL (`DriverMode.FREEDRENO_KGSL`), Wi-Fi connected.

---

## 1. Problem Statement

`LD_FAST` (`libvfs_preload` + patched `ld-linux`, TASK-041) and the `LD_FAST` VFS/session work (TASK-042/043, `libalw_vfs`, TASK-037; per-app PRoot isolation, TASK-040) are unit- and headless-verified, plus spot-checked inside `run_ldfast.sh`. This task proves the **end-user path**: a **live Hyprland session launched from the Android app** renders and runs real GUI apps on Wayland, exposes the app menu, Control Center, audio, `/sdcard`, and virtual symlinks — with zero crash.

## 2. Pre-verified in `run_ldfast.sh` (2026-12-03, from board)

- `drmGetDevices2` exported in `/usr/lib/libvfs_preload.so`; `antigravity-2` no longer reports `drmGetDevices2() has not found any devices`.
- `opencode v2.4.3` runs cleanly via PRoot fallback (`vfs_exec_syscall.c`).
- `BAT0/capacity`, `BAT0/status`, `alw_backlight/brightness` readable in `LD_FAST`; `/run/user/1000` and `/tmp/rt` both map to `g_runtime_dir`.
- `SUPER+D` bound to `/usr/local/bin/alw-app-menu` (`wofi --show drun`, `ConfigSynthesizer`), `.desktop` entries deployed for `Antigravity 2.0`, `VS Code (Code-OSS)`, `Zed`, `OpenCode`, `Firefox`, `Chromium`, `Krita`, `Dolphin`, terminals.

## 3. Acceptance Criteria (in live Hyprland session launched from Android app)

- [ ] **AC-01 App menu:** `SUPER+D` (or `alw-app-menu`): `wofi` displays all GUI apps including `Antigravity 2.0`, `VS Code (Code-OSS)`, `Zed`, `OpenCode`, `Firefox`, `Krita`, `Dolphin`.
- [ ] **AC-02 Electron/Zed render:** Launch **Antigravity 2.0**, **VS Code (`code-oss`)**, **Zed**: windows render on Wayland without crash.
- [ ] **AC-03 Firefox live + no contentproc crash:** Firefox opens a live webpage (Wi-Fi connected) with zero `-contentproc` crash, `SIGSEGV`, `SIGSYS`, `Tab crashed`.
- [ ] **AC-04 Control Center:** `brightnessctl`, `wpctl`, `pamixer`, `nmcli` work end-to-end.
- [ ] **AC-05 Audio:** `paplay`/`pactl info` via `PULSE_SERVER` works end-to-end.
- [ ] **AC-06 Shared storage + virtual symlink:** `/sdcard/Download` accessible; `libalw_vfs.so` virtual symlink inside app-launched session; `MANAGE_EXTERNAL_STORAGE` granted.

## 4. Verification Method

- Launch `com.alw.workstation/.MainActivity`, start GUI session (`Launch GUI`; `Close & Start Fresh` if a stale session is detected).
- `adb screencap` evidence + `adb logcat` capture + in-guest probes via `run-as com.alw.workstation` + `files/run_ldfast.sh` (guest `/usr/bin/bash` only; no rootfs extraction to `/data/local/tmp`; no NDK).
- `SUPER+D` injected via `adb shell input keyevent KEYCODE_META_LEFT` + `KEYCODE_D`.
- Evidence recorded revision-bound in `docs/tasks/TASK-046/evidence/`.

## 4a. Verification results (2026-12-03, `d370854b`, rev `ab99ebfc`)

Live Hyprland session launched from Android app; `hyprctl` + logcat + in-guest probes + `adb screencap`. **AC-02 PASS** (VS Code `code-oss`, Antigravity 2.0 `antigravity-ide`, Zed `dev.zed.Zed`; `xwayland=false`, no crash, no `drmGetDevices2` error). **AC-03 PASS** (Firefox live cloudflare.com, zero `-contentproc`/`SIGSEGV`/`SIGSYS`/`Tab crashed`). **AC-04 PASS** (`brightnessctl`, `wpctl`, `pamixer`, `nmcli`). **AC-01 PARTIAL** (`alw-app-menu`+`wofi`+`SUPER+D`+`.desktop` confirmed; second `SUPER+D→fullscreen` bind coexists; rendered `wofi` list not visually confirmed; human check). **AC-05 PARTIAL** (`wpctl`/`pamixer` volume end-to-end; raw `pactl info`/`paplay` `Connection terminated` on native bridge; `PULSE_SERVER` socket + `AudioBridgeNative` connect logged). **AC-06 PARTIAL** (`MANAGE_EXTERNAL_STORAGE=allow`; `libalw_vfs.so` + symbols + `FuseSymlinkContributor`; Android `/sdcard/Download` readable; `/sdcard` inside guest not re-verified via custom harness). Full detail + caveats: [evidence/verification.md](evidence/verification.md).

## 5. Stop rules & honesty

- Verification-only; no source edits in scope. A reproduced blocker is **recorded** with logs/screenshots and handed back; it is not silently patched. Failed checks are reported, not hidden; `Done` requires every AC + linked evidence.
- Stale session handling uses app's own `Close & Start Fresh` / `Close All Sessions`; no destructive git commands.

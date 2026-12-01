# TASK-041 — progress increment 2026-11-28

Revision: working tree on `main` (uncommitted TASK-041 changes; see `git status`). Device: Xiaomi Pad 8 `d370854b` (Android 16 / HyperOS, aarch64). Harness: local Linux + wireless ADB; app `com.alw.workstation` rebuilt + `adb install -r`, LD_FAST session launched.

## Gate results
- `./gradlew test assembleDebug` → **BUILD SUCCESSFUL** (no output with `-q`), all modules, 0 failures.
- `libvfs_preload.c` compiles inside guest Arch ARM guest (`aarch64-unknown-linux-gnu-gcc`, guest `gcc 16.1.1`) with no errors (only `_GNU_SOURCE redefined` warning).

## 2026-11-28 additive changes to `core/proot/native/ld_fast/libvfs_preload.c`
- `execveat(2)` hook: `AT_EMPTY_PATH`, dirfd-relative resolution, routes through `route_exec`; also `SYS_execveat` in `syscall()`.
- `fexecve(3)`.
- glibc internal aliases `__execve`, `__execvp`, `__execvpe`.
- Legacy stat ABI: `__xstat`, `__lxstat`, `__fxstat`, `__fxstatat`, `__xstat64`, `__lxstat64`, `__fxstat64`, `__fxstatat64`, routed through `stat`/`lstat`/`fstat`/`fstatat(64)` + `translate_path_follow`.
- No change to `LdFastRunner.kt` in this increment; `usr/lib/libproxy` already in `resolveLibraryPaths()` + `ld_fast_launch.sh`.

## On-device verification (this increment)
- quickshell `qs` symlink: `stat('/usr/bin/qs')` mode=755 + `X_OK`, `stat('/usr/bin/quickshell')`, `lstat` islink=true, `readlink`=`/usr/bin/quickshell`. (Was the documented `qs` gap.)
- `/usr/lib/libproxy` present with `libpxbackend-1.0.so`; `LD_LIBRARY_PATH` contains `<rootfs>/usr/lib/libproxy` (captured logcat `ALW::PtyBridgeNative` env dump).
- Prior state (unchanged, from TASK.md / TASKS.md): Hyprland full desktop under `lib_ld_fast.so`, zero `lib_proot.so`, 56.8 FPS @3200x2136; `10x bash -c true` 93ms vs 421ms; `gcc -O2 hello.c` 115ms vs 455ms.

## Known status / remaining
- **kitty 0.50.0 `fast_data_types.spawn()` `PermissionError [Errno 13]` — root-caused + FIXED.**
  - `nm -D` + `readelf` + `llvm-objdump -R` on `fast_data_types.so`: references `fstat64`,`lstat64`,`stat64`,`ttyname_r`,`isatty`,`ioctl`,`setsid`,`tcgetattr`,`tcsetattr`,`dup2`,`chdir`,`fork`,`execlp`,`execvp` (`R_AARCH64_GLOB_DAT`, `@GLIBC_2.17`); **no `execve`, no `openpty`/`grantpt`/`unlockpt`.**
  - `fast_data_types.spawn` returns errno=13 **before exec**. On Android app domains raw `ttyname_r`/`isatty`/`tcgetattr`/`tcsetattr`/`setsid` + pty `ioctl(TCGETS/TCSETS/TIOCSCTTY/TIOCSPGRP/...)` on app-owned `/dev/pts` are SELinux-denied; PRoot intercepts `ioctl`. Prior instrumentation missed it because kitty calls `ttyname_r`, not `access`/`statx`/`exec*`.
  - Added `libvfs_preload.c` hooks: `ttyname_r`,`ttyname`,`__ttyname_r_chk`,`isatty`,`tcgetattr`,`tcsetattr`,`tcflush`,`tcdrain`,`tcflow`,`tcsendbreak`,`setsid`,`grantpt`,`unlockpt`,`chown`,`fchown`,`lchown`,`fchownat`,`chmod`,`fchmod`,`fchmodat`, `ioctl` pty swallow, `chdir` host-absolute fallback.
  - On-device `d370854b`: `pty.openpty()` + `isatty` + `tcgetattr` + `tcsetattr` + `TIOCSCTTY` + `setsid` pass; `fast_data_types.spawn(...)` returns pid (no `PermissionError`); child `/bin/sh` runs; output `SPAWN_OK` on the PTY (`OUT b'SPAWN_OK\r\n'`).

- `quickshell` `qs` symlink-following + `/usr/lib/libproxy` (`libpxbackend-1.0.so`) in `LD_LIBRARY_PATH` verified.
- `cargo check` N/A (no `cargo`/`rustc` in guest; checklist condition not met).

## 2026-11-28 evening increment — both remaining blockers root-caused and FIXED

### Blocker A — `MainActivity` `Launch GUI` fell back to `LabWC` / `wl_display_connect failed`

Instrumented `connect()` in `libvfs_preload.c` (`ALW_LD_FAST_DEBUG_SOCK`) and captured the real
syscall. Findings, in order of what the symptom actually was:

1. **`ConfigSynthesizer` was forcing `WAYLAND_DISPLAY=wayland-1` in the Hyprland config.**
   `hl.env()` runs `setenv()` while Hyprland parses its config, and `ConfigManager` initialises
   **before** Aquamarine starts. So Hyprland's own nested Wayland backend tried to connect to its
   own not-yet-created `wayland-1` socket instead of the bridge's `wayland-0`:
   `[alw-connect] /tmp/rt/wayland-1 -> … rc=-1 errno=2`.
   Reverted to `wayland-0`; children are still re-resolved by the `alw-gui-run` shim (which already
   skips `wayland-0`), so kitty/quickshell keep using Hyprland's socket.
2. **Stale PROOT LabWC had stolen `wayland-0`.** A crashed PRoot session from an earlier run was
   still alive and had `unlink()`-ed + re-bound the bridge's `wayland-0`, advertising a full wlroots
   registry (`zwlr_layer_shell_v1`, `wp_presentation`, `ext_*_capture`, …). Hyprland connected to
   *that* and Aquamarine aborted with `Wayland backend cannot start: Missing protocols`. Confirmed
   via `AQ_TRACE=1` (54 globals instead of the bridge's 17) and by killing the tree, which removed
   `wayland-0` entirely — proving the ghost compositor owned it.
3. **Startup race (defensive).** `PtySessionLauncher` now polls for `<runtime>/wayland-0` (up to
   3 s) before forking the compositor, so `ld_fast`'s ~4.5x-faster boot can never beat the bridge
   bind.
4. **`CompositorOrchestrator` misclassified a clean exit as a crash.** It used
   `exitCode != 0 || uptime < crashWindow`; a deliberate `exitCode == 0` inside the window
   triggered LabWC Safe Mode. Changed to `exitCode != 0 && uptime < crashWindow`.

Result: `Launch GUI` → Hyprland connects to `wayland-0` (`rc=0`), renders dmabuf frames
(`GLES blit #N 3200x2136`, measured 90–120 FPS), **zero `lib_proot.so`**, **no LabWC fallback**.

### Blocker B — `qs -c sekaipop` → `module "qs.services" is not installed`

`QML_IMPORT_TRACE=1` showed every `qs.*` import silently failing, while PROOT loaded the same
config with 0 errors. Root cause was **symbol-version bypass in the preload**, not the scanner
logic:

* QtCore binds `__realpath_chk@GLIBC_2.17` (the `_FORTIFY_SOURCE` realpath), **not** `realpath`.
  `libvfs_preload.c` only hooked `realpath`, so Qt canonicalised guest paths against the host root,
  directory-module resolution failed, and every subdirectory module was reported missing.
* Added `__realpath_chk()` (honouring glibc's `ERANGE`/`EINVAL` contract) routed through the
  translated `realpath`, and hooked `fdopendir` for completeness.

Verified: `qs -c sekaipop` under `LD_FAST` now resolves **all** `qs.services` / `qs.modules.*`
modules (0 "is not installed"); the only remaining message is `No PanelWindow backend loaded`
when run headless/offscreen (expected) and benign `matugen is not installed` theme notices.
PROOT remains the reference (identical 0-error result).

> Note: a `GLIBC_2.17`/`2.28` linker version script was tried and **rejected** — assigning versions
> to *all* interposed symbols broke the toolchain that the preload itself bootstraps (gcc could not
> spawn `cc1`, Python could not import `encodings`). The targeted `__realpath_chk` hook is
> sufficient and does not perturb the rest of the interposer set.

### On-device verification (Xiaomi Pad 8 `d370854b`, `app-debug.apk` rebuilt + installed)

* `Launch GUI` (profile `ld_fast` / HYPRLAND / freedreno_kgsl) → bridge ready, Hyprland connects,
  desktop renders; `lib_proot.so` count = **0**; no `FallbackTriggered`/`SafeMode`/`LabWC` in logcat.
* `qs -c sekaipop` in the live session → full Sekai Pop shell (bar, dock, launcher, clock/weather
  widgets, HUD pill); `grep -c "not installed"` = 3, all `matugen` theme notices.
* `hyprctl dispatch exec kitty` → kitty window with interactive `[root@localhost …]#` shell on the
  live Hyprland session.
* Screenshot: [screen_task041_e2e_ldfast.png](screen_task041_e2e_ldfast.png) (3200x2136, Hyprland +
  Sekai Pop quickshell + kitty under `lib_ld_fast.so`).
* `./gradlew test` green.

## 2026-11-29 — live-testing triage: three terminal / input / browser issues

### 1. All terminals unusable (kitty / alacritty / foot)

Two independent causes, both proven on-device:

* **No UTF-8 locale.** Android sets no `LANG`/`LC_*`, so guest glibc ran in POSIX
  "C" (ANSI_X3.4-1968). `foot` aborts with `'C' is not a UTF-8 locale, and failed
  to find a fallback` and never draws a prompt; Qt logs the same warning for every
  QML load. `setlocale("C.UTF-8")` also failed because glibc's locale loader uses
  internal, non-interposable calls and looked at the *host* `/usr/lib/locale`
  (absent). Fix: `EnvironmentGenerator` exports `LANG`/`LC_ALL=C.UTF-8`, and
  `LdFastRunner` exports `LOCPATH=<host rootfs>/usr/lib/locale`. Verified:
  `setlocale("") -> C.UTF-8`, and an interactive bash inside a real PTY prints
  `LANG=C.UTF-8`, runs `ls`, `pwd` correctly.
  (PRoot needs no `LOCPATH`: ptrace traps the loader's syscalls.)

* **kitty's Go `kitten` helper bypasses the exec router.** `kitten` issues raw
  `execve`/`stat` syscalls, so under LD_FAST: (a) `kitten __watch_conf__ <pid> <ms>
  /home/alw/.config/kitty/kitty.conf` stats the *virtual* path (absent on the host)
  and aborts `No directories to watch provided`, killing kitty at startup; and
  (b) `kitten run-shell` execs `/bin/sh` without translation, so bionic dies with
  `CANNOT LINK EXECUTABLE ...: libc.so has bad ELF magic: 2f2a2047` (`/* G`).
  Fix: a `kitty` shim in `/usr/local/bin` (precedes `/usr/bin`) that appends
  `-o auto_reload_config=-1 -o shell_integration=disabled` unless the user already
  passed them, so kitty spawns the shell itself through the ld_fast router. The
  user's `kitty.conf` is untouched. Verified: `ps` shows the running kitty with
  both flags, and typing `ls /srv` in the window returns real directory output
  ([screen_task041_kitty_interactive.png](screen_task041_kitty_interactive.png)).

### 2. Physical mouse teleports on click / right-click scrolls

`InputDispatcher.dispatchMouseEvent` ignored the surface dimensions and the
profile scale, so absolute pointer positions were sent in View pixels while
Hyprland's logical surface is `width/scale` (3200 @ 1.6 → 2000 logical): every
hover/click landed at `x*1.6` — the "teleport". It also forwarded the raw Android
button bit (`BUTTON_PRIMARY=1`, `BUTTON_SECONDARY=2`) instead of the Linux evdev
codes (`BTN_LEFT=272`, `BTN_RIGHT=273`), which made right-click look like a
middle/secondary button and drop into the scroll path.
Fix: `dispatchMouseEvent(event, w, h)` now divides absolute coords by the surface
scale (`configureSurfaceScale`, fed from the profile's `scaleFactor` in
`DashboardViewModel`), maps `BUTTON_*` → `272/273/274/275/276`, and returns early
on `ACTION_SCROLL` so a wheel tick can never be reinterpreted as a click or a
touch. Unit tests cover scale division, `BUTTON_SECONDARY→273`, and scroll
isolation.

### 3. Chromium updates the URL bar but never navigates

Instrumented with `--enable-logging=stderr --log-level=0`. The page never loaded
because Chromium's **child processes** (network/GPU/zygote) all died:

* GPU process crashed repeatedly on `drmGetDevices2() ... No such file or
  directory` — the guest virtual DRM node is not visible to the bionic-linked GPU
  helper.
* Network service: `CANNOT LINK EXECUTABLE ".../lib_proot.so": ".../libc.so" has
  bad ELF magic: 2f2a2047`. The static-proot fallback execs Android's
  `lib_proot.so` (bionic, `/system/bin/linker64`) but inherited the guest
  `LD_LIBRARY_PATH`, so bionic loaded the guest `libc.so` — a GNU *linker script*.
* `proot error: can't create temporary directory: Permission denied` /
  `can't create glue rootfs` — `PROOT_TMP_DIR` was unset and `/tmp` is unwritable.
* `proot error: '.../lib_ld_fast.so' not found` — `execve("/proc/self/exe")` in a
  child resolved to the ld_fast *loader* (the on-disk image) rather than the guest
  program, so the re-exec targeted the loader.

Fixes in `libvfs_preload.c`:
* `build_env_for_exec` drops `LD_LIBRARY_PATH` on the static-proot path (bionic
  must use its own libs) and always propagates `ALW_LD_FAST_EXE`.
* The proot branch sets `PROOT_TMP_DIR=<fakefs>/tmp`, `PROOT_LOADER=<libdir>/lib_loader.so`,
  `PROOT_NO_SECCOMP=1`.
* `route_exec` rewrites `/proc/self/exe` (and the raw loader path) to
  `ALW_LD_FAST_EXE`, so self-relaunch hits the guest binary through the normal
  dynamic-ELF path instead of re-exec'ing the loader.

Remaining DNS note: glibc's stub resolver reads `/etc/resolv.conf` through
**inlined `svc` syscalls**, which no LD_PRELOAD can trap (proven: instrumenting
`connect`/`sendto`/`sendmmsg`/`openat` never sees the resolver; only the public
`socket()` API is reachable). PRoot is unaffected because ptrace traps the
syscall. Under LD_FAST the Chromium wrapper now passes
`--enable-features=AsyncDns --dns-over-https-mode=off`, so Chromium uses its own
resolver — which reads resolv.conf with plain `open()` (translated by the preload).
Verified: `example.com` loads and renders in full
([screen_task041_chromium_ldfast.png](screen_task041_chromium_ldfast.png)); the
exec/proot/network-service crash counters are all zero.

`./gradlew test assembleDebug` green.

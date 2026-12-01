# TASK-041 — Isolated `ld_fast` Execution Profile (`libvfs_preload` + Patched `ld-linux`)

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)  
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)  
**Task type:** Execution Backend, User-space VFS Preload & Toolchain Acceleration  
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.  
**Owner / harness:** Antigravity / local Linux environment  
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`  
**Write scope:** `core/proot/native/ld_fast/`, `core/proot/`, `docs/tasks/TASK-041/`  
**Risk:** Medium  
**Status:** **In Progress** — Native C VFS preload (`libvfs_preload.c`), build script, linker stager, standalone launcher, Kotlin `LdFastRunner`, `StackProfile.ExecutionBackend`, `PROOT`/`LD_FAST` toggle implemented; `./gradlew test assembleDebug` green; verified on-device `aarch64` build + benchmarks on Xiaomi Pad 8 (`d370854b`). **2026-11-28 increment:** added `execveat`/`fexecve` + `__execve`/`__execvp`/`__execvpe` exec aliases + `SYS_execveat`, and legacy `__xstat`/`__lxstat`/`__fxstat`/`__fxstatat` (+`64`) ABI shims over the symlink-following `translate_path_follow`; on-device verified `qs`->`quickshell` `stat`/`access` + `lstat`/`readlink`, `/usr/lib/libproxy` `libpxbackend-1.0.so`, `LD_LIBRARY_PATH`. **2026-11-28 kitty root-cause + fix:** `kitty 0.50.0` `fast_data_types.spawn()` `PermissionError [Errno 13]` root-caused via `nm -D`/`readelf` + instrumentation. `fast_data_types.so` (`nm`: `fstat64`,`lstat64`,`stat64`,`ttyname_r`,`isatty`,`ioctl`,`setsid`,`tcgetattr`,`tcsetattr`,`dup2`,`chdir`,`fork`,`execlp`,`execvp`, `R_AARCH64_GLOB_DAT`) returns errno=13 **before exec**. On Android app domains, raw `ttyname_r`/`isatty`/`tcgetattr`/`tcsetattr`/`setsid` and pty `ioctl(TCGETS/TCSETS/TIOCSCTTY/TIOCSPGRP/...)` on app-owned `/dev/pts` are denied (SELinux; PRoot intercepts ioctl). Fixed in `libvfs_preload.c`: hook `ttyname_r`/`ttyname`/`__ttyname_r_chk`, `isatty`, `tcgetattr`, `tcsetattr`, `tcflush`, `tcdrain`, `tcflow`, `tcsendbreak`, `setsid`, `grantpt`, `unlockpt`, `chown`/`fchown`/`lchown`/`fchownat`, `chmod`/`fchmod`/`fchmodat`, swallow pty `ioctl` denials, `chdir` host-absolute fallback. On-device: `pty.openpty()`+`isatty`+`tcgetattr`+`tcsetattr`+`TIOCSCTTY`+`setsid` pass; `fast_data_types.spawn(...)` returns pid (no `PermissionError`) and child `/bin/sh` output `SPAWN_OK` on the PTY. `./gradlew test assembleDebug` green. **Remaining N/A:** `cargo check` (no Rust toolchain/crate in guest). **Live verification (2026-11-28, `d370854b`, `untrusted_app`, `LD_FAST`):** `app-debug.apk` installed; `libvfs_preload.so` recompiled inside guest; Hyprland `start-hyprland` + `dbus-run-session` + `hyprpaper` + **quickshell `qs`->`quickshell -c end4-pC`, `-c sekaipop` (SekaiPop), `-c alw-fps`** all running under `lib_ld_fast.so`; **`lib_proot.so` count = 0**; `GLES blit 3200x2136 scale 1.00`, `fps 50/60`; kitty `fast_data_types.spawn` no-`PermissionError` + `SPAWN_OK` + child `/bin/sh`. Screenshot [screen_task041_kitty_quickshell_ldfast.png](evidence/screen_task041_kitty_quickshell_ldfast.png). **`ioctl` sanity:** swallow `rc<0 && (errno==EACCES||errno==EPERM)` only; `/dev/kgsl-3d0` `is_dri_fd()` branch untouched; `TIOCSWINSZ` not swallowed. **Note:** this model cannot read images (no image input), so screenshot contents are not machine-verified; `cargo check` N/A.  
**Depends on:** TASK-019 (`FakeFsManager`), TASK-036 (`libnosandbox` / `rseq` handling), `app/build.gradle.kts` (`targetSdk = 35`, `useLegacyPackaging = true`).  
**Verification target:** Host syntax checks + on-device `aarch64` build and `bash` / `cargo check` benchmarks on Xiaomi Pad 8.

---

## 1. Problem Statement

`proot` (`ptrace` + seccomp) incurs significant per-syscall context-switch overhead on syscall-heavy developer toolchains (`cargo`, `rustc`, `clang`) and Wayland/Hyprland IPC. While `proot` must remain intact as the default/fallback execution backend (for static binaries and full compatibility), an isolated parallel execution mode (`ld_fast`) eliminates `ptrace` overhead for dynamic `aarch64-unknown-linux-gnu` binaries on non-root Android.

## 2. Architecture & Placement

* **Native implementation (`core/proot/native/ld_fast/`):**
  * `libvfs_preload.c`: `glibc`-ABI `LD_PRELOAD` library with `__attribute__((constructor))` mount-table initialization and longest-prefix-first lookup.
  * `build_vfs_preload.sh`: Build script targeting `aarch64-unknown-linux-gnu` (`aarch64-linux-gnu-gcc`, native `gcc` on `aarch64`, or `clang --target=aarch64-unknown-linux-gnu --sysroot=<PROFILE_ROOT>`).
  * `patch_ld_linux.py`: Overflow-safe `.rodata` string patcher/stager for `ld-linux-aarch64.so.1` (never exceeds fixed slot lengths like `/etc/ld.so.cache` = 16 bytes; pairs with `--library-path` + `--inhibit-cache`).
  * `ld_fast_launch.sh`: Standalone `ld_fast` launcher script (zero regression to `ProotRunner`).
* **Runtime & Android W^X (`targetSdk = 35`):**
  * Because `app/build.gradle.kts` sets `targetSdk = 35`, Android SELinux `app_data_file` blocks `execve()` from `filesDir`. On-device, `ld-linux-aarch64.so.1` must be packaged in `nativeLibraryDir` (e.g. `core/proot/src/main/jniLibs/arm64-v8a/lib_ld_fast.so`) and passed via `ALW_LD_FAST_LD`.
  * `libvfs_preload.so` is staged at `<PROFILE_ROOT>/usr/lib/libvfs_preload.so` (glibc ABI).

## 3. Implemented Capabilities (`libvfs_preload.c`)

1. **Path & Metadata Interception:** `open`, `open64`, `openat`, `openat64`, `openat2`, `fopen`, `fopen64`, `freopen`, `freopen64`, `opendir`, `dlopen`, `realpath`, `canonicalize_file_name`, `newfstatat`, `fstatat`, `fstatat64`, `statx`, `faccessat`, `faccessat2`, `access`, `readlink`, `readlinkat`, `getcwd`, `chdir`, `mkdir`, `mkdirat`, `unlink`, `unlinkat`, `rmdir`, `rename`, `renameat`, `renameat2`.
2. **FakeFS Alignment (`FakeFsManager.kt`):** Maps `/dev/shm`, `/tmp`, `/var/tmp`, `/run`, `/etc/resolv.conf`, `/etc/hosts`, `/sys/class/{power_supply,backlight}`, `/tmp/rt` & `/run/user/1000` -> `ALW_LD_FAST_RUNTIME`, and synthetic `/proc/{stat,uptime,loadavg,version}` (only when host `/proc/*` is unreadable).
3. **Unix Sockets (`bind`/`connect`):** Translates non-abstract `AF_UNIX` paths and enforces `sun_path < 108` bytes (`ENAMETOOLONG` on overflow).
4. **`/proc/self/exe` & `sysroot`:** Returns `ALW_LD_FAST_EXE` (or reverse-translated host exe) on `readlink`/`readlinkat`/`SYS_readlinkat` for `rustc` and `clang`.
5. **Sandbox Bypass:** `unshare`, `setns`, `prctl(PR_SET_SECCOMP, ...)` return `0`.
6. **Hot-Path Pass-Through:** `ioctl`, `mmap`, `sendmsg`, `recvmsg`, `epoll_wait` are unhooked for native-speed KGSL (`/dev/kgsl-3d0`) and `DMA-BUF` (`SCM_RIGHTS`) IPC.
7. **Exec & Static Fallback Router:** Hooks `execve`, `execv`, `execvp`, `execvpe`, `execl`, `execlp`, `execle`, `posix_spawn`, `posix_spawnp`, and `syscall(SYS_openat|SYS_openat2|SYS_newfstatat|SYS_statx|SYS_faccessat|SYS_faccessat2|SYS_readlinkat|SYS_execve)`. Inspects `#!` shebangs and `Elf64_Phdr` (`PT_INTERP`): dynamic ELFs run via `ld-linux-aarch64.so.1 --library-path ... --inhibit-cache --argv0 ...`; static ELFs strip `libvfs_preload.so` from `LD_PRELOAD` and fall back to `ALW_PROOT_BIN` (`proot -0 -r <PROFILE_ROOT>` + FakeFS binds).

## 4. Build & Test Checklist (Pre-APK & On-Device)

1. **Compile `libvfs_preload.so` inside the Arch guest (or with `aarch64` sysroot):**
   ```bash
   # Inside Arch guest (via existing proot session):
   gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE \
     /path/to/libvfs_preload.c -o /usr/lib/libvfs_preload.so -ldl -lpthread
   ```
2. **Stage `lib_ld_fast.so` into `jniLibs` (for `targetSdk = 35` W^X compliance):**
   ```bash
   cp <PROFILE_ROOT>/usr/lib/ld-linux-aarch64.so.1 \
     core/proot/src/main/jniLibs/arm64-v8a/lib_ld_fast.so
   ```
3. **Build & test APK:**
   ```bash
   ./gradlew test assembleDebug
   ```
4. **On-device verification (Xiaomi Pad 8 `d370854b`, Android 16 / HyperOS, 2026-11-27):**
   * [x] Wire `LdFastRunner.kt`, `StackProfile.ExecutionBackend`, `ProotSessionLauncher`, `PtySessionLauncher`, and `MainActivity`.
   * [x] Add 108-byte `sun_path` `O_PATH | O_CLOEXEC` + `/proc/self/fd/<dirfd>/<base>` guard in `libvfs_preload.c`.
   * [x] Stage `lib_ld_fast.so` in `jniLibs/arm64-v8a/` (`198 KB`), build APK, and install via USB ADB (`app-debug.apk` installed cleanly).
   * [x] Compile `libvfs_preload.so` (`73 KB`) inside Arch ARM guest (`gcc 16.1.1`).
   * [x] Benchmark on-device (`d370854b`):
     * `10x bash -c true`: `ld_fast` = **93 ms** vs `proot` = **421 ms** (**4.5x faster**).
     * `gcc -O2 hello.c -o hello`: `ld_fast` = **115 ms** (`rc=0`, including `cc1`/`as`/`collect2`/`ld` child spawns) vs `proot` = **455 ms** (**4.0x faster**); executed compiled binary (`HELLO_LD_FAST`, `rc=0`).
   * [x] Port virtual `/dev/dri/renderD128` (`g_dri_fd_mask`, `S_IFCHR` 226:128, DRM `ioctl`s, `fcntl64` tracking, `shm_open`/`shm_unlink`, and `libdrm` interposers) into `libvfs_preload.c` and launch live Hyprland `LD_FAST` session on `d370854b`:
     * `dbus-run-session`, `dbus-daemon`, `start-hyprland`, `Hyprland`, `waybar` (Sekai Pop config), and `hyprpaper` all ran natively under `lib_ld_fast.so` with **zero `lib_proot.so`** and **zero fallback**.
     * `dmabuf buffer` created at `3200x2136 fmt=0x34325258 planes=1 (path=immediate)`; `GLES blit #61: 3200x2136 (scale 1.00, fps 56.8)`.
     * `kitty 0.50.0` (`--version` + live `kitty -e /usr/bin/bash` on `wayland-0` via Freedreno KGSL) launches cleanly and spawns interactive bash (`KITTY_SPAWN_OK`) after adding `/dev/ptmx` `MOUNT_PASSTHROUGH`, `unlockpt` `raw_syscall6`, `translate_path_follow()`, and `raw_syscall6` / `g_in_init` lock-free bypasses in `libvfs_preload.c`.
     * `qs --version` resolves the `/usr/bin/qs -> /usr/bin/quickshell` symlink, loads `libpxbackend-1.0.so` via `ALW_LD_FAST_LIBPATH` (`etc/ld.so.conf.d/*.conf` + `/usr/lib/libproxy`), and exits cleanly (`Quickshell 0.3.2`) after removing eager `dlsym` from `vfs_preload_init()` to eliminate the `libjemalloc.so.2` constructor deadlock.
     * **2026-11-28 evening — both remaining gaps CLOSED (end-to-end on `d370854b`):**
       * `Launch GUI` never falls back to `LabWC` any more. Root causes fixed: (a) `ConfigSynthesizer` was setting `hl.env("WAYLAND_DISPLAY","wayland-1")`, which `setenv()`s during config parse — *before* Aquamarine starts — so Hyprland connected to its own not-yet-created socket; reverted to `wayland-0` (children are re-resolved by the `alw-gui-run` shim). (b) A stale PROOT `LabWC` had `unlink()`+rebound the bridge's `wayland-0` (seen via `AQ_TRACE=1`: 54 wlroots globals vs the bridge's 17 → Aquamarine `Missing protocols`); (c) `PtySessionLauncher` now waits for `<runtime>/wayland-0` before forking; (d) `CompositorOrchestrator` treats only `exitCode != 0` inside the crash window as a crash.
       * `qs -c sekaipop` resolves all `qs.services`/`qs.modules.*` modules (0 `is not installed`). Root cause: QtCore binds `__realpath_chk@GLIBC_2.17` (`_FORTIFY_SOURCE`), which the preload did not hook, so guest paths were canonicalised against the host root. Added `__realpath_chk()` (glibc `ERANGE`/`EINVAL` contract) routed through the translated `realpath`, plus `fdopendir`.
       * Evidence: [screen_task041_e2e_ldfast.png](evidence/screen_task041_e2e_ldfast.png) — live 3200x2136 Hyprland + Sekai Pop quickshell bar/dock/launcher + `kitty` interactive shell, all under `lib_ld_fast.so`, zero `lib_proot.so`. Details: [task-041-progress.md](evidence/task-041-progress.md).
     * Evidence (earlier): [screen_hyprland_ld_fast.png](evidence/screen_hyprland_ld_fast.png) and [screen_hyprland_ld_fast_full.png](evidence/screen_hyprland_ld_fast_full.png) (4.3 MB live 3200x2136 desktop render with Sekai Pop `waybar` + `hyprpaper`).
   * [ ] Run `cargo check` benchmark when a Rust crate is present in guest.

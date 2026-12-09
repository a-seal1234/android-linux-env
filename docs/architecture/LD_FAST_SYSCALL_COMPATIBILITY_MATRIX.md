# LD_FAST / PRoot / chroot-ng — Syscall & Runtime Compatibility Matrix

**Status:** Approved reference (docs-only audit; no source modified) · **Addendum A** (vendored
`lib_proot.so` intercept-set audit, §12) appended 2026-12-09
**Document:** `docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`
**Date:** 2026-12-09 · **Branch:** `main` · **Task:** [TASK-056](../tasks/TASK-056/TASK.md)
**Audit sources:** `core/proot/native/ld_fast/vfs_{core,fs_stat,exec_syscall,net_dns,pty,dri}.c` + `vfs_internal.h`,
`core/proot/native/alw_vfs/libalw_vfs.c`, `core/proot/native/android_dri/android_dri.c`,
`ProotRunner.kt`, `LdFastRunner.kt`, `RiceShimGenerator.kt` (incl. generated `libnosandbox.c`),
`FuseSymlinkContributor.kt`, `SandboxIsolationContributor.kt`, `CorePinningContributor.kt`,
`ArchProvisioningScriptBuilder.kt`, `EnvironmentGenerator.kt`, and the TASK-055 `fake-chroot-ng`
spike evidence (`docs/tasks/TASK-055/evidence/spike-log.md`,
`docs/tasks/TASK-055/evidence/opencode-native-ldfast-probe-2026-12-08.md`).
No device probes were run for this audit; `/tmp/chroot-ng-spike` is not present on this host —
all chroot-ng facts are sourced from the TASK-055 evidence logs.

---

## 1. Executive summary

Three execution backends coexist in ALW:

| Backend | Mechanism | Role today |
|---|---|---|
| **PRoot** (`lib_proot.so`, vendored v5.4.0 @ `bd5a5f6` + 2 in-repo patches — §12.1) | ptrace syscall interception + path/fd/pid/uid translation; `-0`, `--link2symlink`, `-q` (FEX/box64), `android_dri` extension | Legacy default; still the **only** path for static/Bun-class ELFs and x86_64 emulation; per-app isolation engine (TASK-040) for `PROOT` profiles |
| **LD_FAST** (`libvfs_preload.so` + staged `ld-linux-aarch64.so.1` as `lib_ld_fast.so`) | `LD_PRELOAD` PLT interposition (~100 hooked libc entry points) + in-memory mount-table path translation + exec router | Default fast path (TASK-041): 4–5× faster than PRoot (`bash -c true` 10× ≈ 80–127 ms vs 421 ms; `gcc hello.c` ≈ 115–127 ms vs 455 ms) |
| **chroot-ng** (`sylirre/fake-chroot-ng` 1.6.0) | seccomp `RET_TRAP` → `SIGSYS` userland dispatcher (`ul_exec`), `-R` AoT svc-rewrite tier | **NO-GO for adoption** (TASK-055, 2026-12-08): fails the exact `opencode`/Bun static class it would need to relieve, and is 1.4–2.2× slower than LD_FAST. Its *selective `RET_TRAP`→SIGSYS technique* is retained as the Phase-2 closure strategy for LD_FAST's raw-inline-svc gap |

**Headline finding:** LD_FAST's PLT coverage is broad and battle-tested for glibc-dynamic
aarch64 apps (Hyprland, kitty, quickshell, Firefox, pacman, gcc toolchain). Its structural gap
is **any syscall issued as a raw inline `svc #0`** (Bun/`opencode`, parts of Go/Rust runtimes,
glibc's `libresolv` stub resolver): PLT hooks cannot see those calls, producing "split-brain"
guest/host path views. The current mitigation — force-routing the Bun class through the PRoot
fallback inside the exec router — works and is proven (TASK-055 addendum probe A, RC=0), but it
is exactly the dependency the **PRoot Deprecation Roadmap** (§7) removes.

---

## 2. Backend mechanics (why the columns differ)

### 2.1 PRoot

Launched by `ProotRunner.buildLaunchCommand` (`core/proot/src/main/java/com/alw/workstation/core/proot/ProotRunner.kt`):

- `-0` fake root (line 63); `--link2symlink` when `storage.enableSymlink2File` (lines 66–68;
  default `true` per `StackProfile.kt:152`).
- `-r <rootfs>` (lines 71–72); pseudo-mounts `/proc`, `/dev`, `/sys` (lines 35–39, 84–87);
  `FakeFsManager` binds (lines 100–104); KGSL node bind (lines 136–145); virtual
  `/dev/dri/renderD128` ← `/dev/dma_heap/*` + `android_dri` extension (lines 147–162, 389–391,
  `ALW_ANDROID_DRI=1`); runtime dirs `/tmp/rt`, `/run/user/1000` (lines 181–205); Turnip driver
  store (lines 207–225); storage bridge mounts (lines 227–237).
- `-q <FEXInterpreter|box64>` for x86_64 emulation (lines 254–286, TASK-016);
  `FEX_ROOTFS`/`FEX_THUNK*` env in `EnvironmentGenerator.kt:207–222`.
- Runner env: `PROOT_TMP_DIR`, `PROOT_LOADER`, `PROOT_NO_SECCOMP=1` (lines 386–388 — must remain
  set on Android 15+: the Zygote `SECCOMP_RET_TRAP` filter beats PRoot's `SECCOMP_RET_TRACE` and
  kills guests with SIGSYS, per `CorePinningContributor.kt:12–15`), `ALW_AHB_SOCKET` (line 391),
  `GLIBC_TUNABLES=glibc.pthread.rseq=0` (line 395).
- Because ptrace sees **every** syscall, PRoot also covers raw inline `svc #0` callers — this is
  why `opencode` works under PRoot while failing natively under LD_FAST (TASK-055 addendum §3).
- Known costs: ptrace overhead (4–5× slower), ptrace-panic crash cascades (hence TASK-040
  per-app isolation via `alw-host.sock` `app_spawn`), and the historical `hyprctl`
  108-byte `sun_path` limit (TASK-024 note).
- Intercept-set ground truth: the vendored binary has **no in-repo C source**; its decoded
  intercept tables (DWARF + data-section audit) are documented in **§12 (Addendum A)** — the
  audit corrected several PRoot columns in §4–§8 and added prioritized rows.

### 2.2 LD_FAST

`LdFastRunner.buildLaunchCommand` (`LdFastRunner.kt`) invokes the staged loader
(`nativeLibraryDir/lib_ld_fast.so`, patched via `patch_ld_linux.py`) with
`--library-path <ALW_LD_FAST_LIBPATH> --inhibit-cache --argv0 <guest> <host-target>`
(lines 244–250) and env wiring (lines 214–242: `ALW_LD_FAST_ROOT/FAKEFS/RUNTIME/LD/LIBPATH`,
`ALW_PROOT_BIN`, `ALW_LD_FAST_EXE`, `ALW_LD_FAST_ACTIVE=1`, `ALW_DISABLE_NOSANDBOX=1`,
`GLIBC_TUNABLES`, `LOCPATH`, `LD_LIBRARY_PATH`).

`libvfs_preload.so` (built from `vfs_*.c`, `build_vfs_preload.sh`) is `LD_PRELOAD`ed first
(lines 187–193 — `libnosandbox.so` deliberately excluded, since `libvfs_preload` subsumes it) and
provides:

- **Mount table** (`vfs_core.c:342–560`): longest-prefix `MOUNT_REWRITE`/`MOUNT_PASSTHROUGH`
  entries (`MAX_MOUNTS=64`, `vfs_internal.h:55–61` after the TASK-054 round-5 overflow fix),
  `translate_path`/`translate_path_follow`/`reverse_translate_path`
  (`vfs_core.c:571–676`, incl. `/data/data` ↔ `/data/user/0` alternate-spelling retry).
- **SIGSYS safety net** (`vfs_core.c:245–339`): `sigsys_enosys_handler` returns `-ENOSYS` from
  blocked syscalls (Android app-domain seccomp), and `sigaction`/`signal`/`sigprocmask`/
  `pthread_sigmask` preserve the SIGSYS handler (the `bash -i` exit-159 fix).
- **Exec router** (`vfs_exec_syscall.c:338–531`): shebang expansion, usrmerge retry,
  dynamic-ELF → staged loader, static-ELF → **PRoot fallback** (`lib_proot.so -0 -r …`),
  `/proc/self/exe` re-exec redirect via `ALW_LD_FAST_EXE`.
- **PTY/termios SELinux parity** (`vfs_pty.c`), **DRM/KGSL/dma-heap emulation + AHB zero-copy
  pool client** (`vfs_dri.c`), **UDS/DNS/credential sandbox fakes** (`vfs_net_dns.c`).

### 2.3 chroot-ng (spike, TASK-055)

`fake-chroot-ng` 1.6.0: freestanding static `ET_EXEC` that installs a seccomp filter trapping
syscalls (`RET_TRAP` → `SIGSYS`) and dispatches them in userland (`ul_exec`), translating paths
for a target rootfs; `-R` adds an AoT `svc`-rewrite tier; `-u` fake root. Spike results
(`spike-log.md`): in-guest build green; W^X resolved (static exec from `filesDir` under `run-as`);
`--probe` LIKELY VIABLE (seccomp `RET_ERRNO` + execmem OK on Android 16 / kernel 6.6.118);
Arch rootfs boots (`CHROOT_NG_OK`); DNS leg PASS; benchmarks ~113 ms / 275 ms vs PRoot 421/455 ms
and LD_FAST ~80/127 ms. **Killer test FAIL:** `opencode --version` (218 MB static Bun/jsc
standalone) corrupts in-image `$bunfs` chunk content mid-parse on both tiers (suspected `ul_exec`
loader gap for large jsc-standalone ELFs) — the same binary class that forces PRoot fallback
under LD_FAST today. Verdict: **NO-GO as drop-in**; the *technique* (selective
`SECCOMP_RET_TRAP`→SIGSYS inside `libvfs_preload`) is carried into Phase 2 of §7
(`opencode-native-ldfast-probe-2026-12-08.md` §0, §4).

---

## 3. Status legend

- **PRoot coverage**: `Full` = ptrace-translated by PRoot itself; `Full+flag` = needs a PRoot flag
  (`-0`, `--link2symlink`, `-q`); `Extension` = vendored `android_dri` extension; `Partial` =
  translated but with known limits; `Missing` = absent from the vendored binary's decoded
  intercept tables (Addendum A, §12).
- **LD_FAST status**: `Covered` = PLT hook(s) present with source ref; `Partial` = hook present
  but with a known blind spot; `Missing` = no hook (gap); `Bypassed by inline svc` = structurally
  unreachable by any PLT hook.
- **Closure strategy**: `PLT hook` = add interposer in `libvfs_preload`; `SIGSYS trap` =
  selective `SECCOMP_RET_TRAP`→SIGSYS translation inside `libvfs_preload` (chroot-ng technique,
  Phase 2); `fallback` = keep PRoot static-ELF fallback; `FEX_ROOTFS` = x86_64 via FEX
  (Phase 3); `non-goal` = documented, no action.

Source refs are `file:line` against the audited revision (see §8 for the audit snapshot).

---

## 4. Matrix — Area 1: Path & Filesystem

| Syscall / capability | PRoot coverage | LD_FAST status (source) | Real-world impact | Closure strategy |
|---|---|---|---|---|
| `open`/`open64`/`__open_2` | Full | **Covered** — `vfs_fs_stat.c:180,220,258` (O_TMPFILE→`EOPNOTSUPP` at `:190`; `/proc/mounts*` virtualization at `:194`) | Everything; Qt6 `QFile::copy` relies on the O_TMPFILE fallback signal | — |
| `openat`/`openat64`/`__openat_2`/`__openat64_2` | Full | **Covered** — `vfs_fs_stat.c:266–350`; `syscall()` variant `vfs_exec_syscall.c:732–739` | All glibc-dynamic apps; dirfd-relative paths re-anchored via `/proc/self/fd` | — |
| `openat2` | **Missing** — not in any decoded table of the vendored binary (§12.2): no `PR_openat2` in the 435-entry enum, arm64 nr 437 outside the 0–291 `sysnums_arm64` map, no `enter.c` case (upstream master still lacks it); guest `openat2` callers under PRoot see **host** paths | **Covered** — `vfs_fs_stat.c:352–377`; `syscall()` variant `vfs_exec_syscall.c:740–749` | Rust `std`, newer systemd-adjacent tooling; **Bun-class raw `svc` callers bypass** | Phase 2 (SIGSYS trap, nr 437) for raw callers; verify kernel acceptance of 437 on-device (glibc-aarch64 often falls back to `openat`+`setsockopt` for `RESOLVE_*`) |
| `stat`/`lstat`/`stat64`/`lstat64` (+ owner spoof) | Full | **Covered** — `vfs_fs_stat.c:1021–1047`; uid/gid spoof `:644–665` (`g_real_uid/g_real_gid`), DRI stat spoof `:667–676` | `ls`, file managers, pacman file ownership checks | — |
| `fstat`/`fstat64`/`newfstatat`/`fstatat`/`fstatat64` | Full | **Covered** — `vfs_fs_stat.c:679–715,790–845`; `syscall()` variants `vfs_exec_syscall.c:750–757` | quickshell/`qs` startup probes, `makepkg` | — |
| `statx` | Full | **Covered** — `vfs_fs_stat.c:847–874`; `syscall()` variant `vfs_exec_syscall.c:758–765` | Coreutils 9+, Rust; **Bun raw `statx` is the split-brain trigger** (TASK-055 addendum §3) | Phase 2 (SIGSYS trap) |
| legacy `__xstat`/`__lxstat`/`__fxstat`/`__fxstatat` (+`64`) | Full | **Covered** — `vfs_fs_stat.c:1414–1445` (TASK-041 increment) | Old prebuilt binaries (some AppImage-era tools) | — |
| `access`/`faccessat`/`faccessat2`/`euidaccess`/`eaccess` | Full | **Covered** — `vfs_fs_stat.c:1050–1099`; `syscall()` + aarch64 `faccessat2`→`faccessat` remap (Android seccomp blocks 439) `vfs_exec_syscall.c:766–781` | `qs`→quickshell stat/access; gfxtest `faccessat /sys/bus/pci` pre-check (TASK-054 round 3) | — |
| `readlink`/`readlinkat`/`__readlink(_at)_chk` | Full | **Covered** — `vfs_fs_stat.c:1186–1231` (TASK-057: `/proc/{self,<pid>}/{fd/<n>,cwd}` targets reverse-translated `:1198–1216`) | Terminals, `which`, shell completion | — |
| `/proc/self/exe` | Full (ptrace fd/exe translation) | **Covered** — `is_proc_self_exe`/`handle_proc_self_exe` `vfs_core.c:678–707`, virtual path from `ALW_LD_FAST_EXE`; exec-router redirect `vfs_exec_syscall.c:344–364` | Chromium/Electron zygote + `exec -a` self-relaunch; without it every child re-execs the loader ("proot error: lib_ld_fast.so not found") | — |
| `/proc/self/fd`, `/proc/self/cwd` | Full | **Covered** (TASK-057) — `/proc` is `MOUNT_PASSTHROUGH` (`vfs_core.c:538`); `/proc/self/exe` reverse-translated (`is_proc_self_exe`/`handle_proc_self_exe`); `/proc/{self,<pid>}/{fd/<n>,cwd}` readlink targets reverse-translated via `is_proc_fd_or_cwd_path` `vfs_core.c:707–728` + `vfs_fs_stat.c:1198–1216` + `syscall()` variant `vfs_exec_syscall.c:789–806`; `chdir`/`getcwd` already reverse-translated (`vfs_fs_stat.c:1233–1266`) | Apps that resolve `/proc/self/cwd` for display/debug see host paths; internal consumers like `ttyname_r`/`isatty` tolerate this (`vfs_pty.c:246–301`) | — (closed 2026-12-09; on-device probe: fd + cwd readlink return guest paths, no `/data/` leak) |
| `symlink`/`symlinkat` (guest rootfs) | Full | **Covered** (translation) — `vfs_fs_stat.c:876–884` | Desktop entry parsing, config bootstrap | — |
| `symlink`/`link` on FUSE storage (`/sdcard`, `/storage/emulated/0`) — `link2symlink` parity | `Full+flag` (`--link2symlink`, `ProotRunner.kt:66–68`) | **Partial** — dedicated engine `libalw_vfs.c` (TASK-037: O(1) FNV-1a LUT + WAL Mini-DB, `symlinkat:358`, `readlinkat:385`, `fstatat:419`, `statx:471`, `openat:506`, `faccessat:566`, `unlinkat:586`, `renameat2:606`); wired by `FuseSymlinkContributor.kt` (priority 55, `ALW_VFS_DB`/`ALW_VFS_PREFIXES`/`ALW_VFS_LIB`), **but not yet injected via `/etc/ld.so.preload`** (`ArchProvisioningScriptBuilder.kt:692,778` list only `libalw_shim.so`/`libalw_drm.so`); on-device `/sdcard` symlink unverified (TASK-046 AC-06 PARTIAL) | `yay`/`makepkg`/`npm` unpacking tarballs with symlinks onto shared storage; Android FUSE rejects `symlink()` (`EPERM`) | Phase 1: finish `libalw_vfs.so` injection (preload list) + on-device verification |
| `link`/`linkat` (hardlink) | Full | **Covered** (translation) — `vfs_fs_stat.c:886–901` | `cp -l`, package managers | — |
| `mkdir`/`mkdirat`/`unlink`/`unlinkat`/`rmdir` | Full | **Covered** — `vfs_fs_stat.c:1203–1266` | **Split-brain witness:** Bun's raw `svc mkdirat` sees guest view (PLT) while its raw `statx` sees host view → `EEXIST` on pre-existing state dirs (`~/.local/share/opencode/log`, `/tmp/opencode`) — TASK-055 addendum §3 | Phase 2 (SIGSYS trap makes both views agree) |
| `rename`/`renameat`/`renameat2` | Full | **Covered** — `vfs_fs_stat.c:1268–1299` | Atomic-save editors, pacman transactions | — |
| `truncate`/`ftruncate` | `Full+nuance` — `truncate`/`truncate64` path-translated (`enter.c` SYSARG_1); `ftruncate` deliberately not intercepted (fd-based — nothing to translate, §12.3) | **Covered** (TASK-057) — `truncate` `vfs_fs_stat.c:1147–1159`, `truncate64` `:1165–1167` (guest `glibc` exports no `truncate64` on 64-bit — hook kept for stray references); `ftruncate` pass-through by design (the fd is already bound to the translated file) | Sparse-file creation (`dd conv=sparse`, some downloaders/installers) hits the **host** path → `ENOENT` or wrong-file writes | — (closed 2026-12-09; on-device probe: truncate landed on fakefs tmp, size verified both sides) |
| `utimensat` | Full | **Covered** — `vfs_fs_stat.c:903–911` | `touch`, tar extract, package mtimes | — |
| `getdents64` (raw) | **Mapped, not intercepted** — `PR_getdents64` = arm64 nr 61 in `sysnums_arm64`, but absent from `proot_sysnums` + no `enter.c` case (§12.3); dirent names are basenames → nothing to translate | **Missing as direct hook** — enumeration goes through hooked `opendir`/`fdopendir`/`readdir`/`readdir64`/`scandir`/`scandir64` (`vfs_fs_stat.c:528–578`, `renderD128`→`DT_CHR` fix `:540–556`); raw `getdents64` callers bypass → host view | Go binaries and Bun-style runtimes that enumerate dirs via raw syscall see host paths (e.g. missing guest `/usr/bin` entries) | Phase 1 PLT hook where the libc wrapper exists; Phase 2 SIGSYS trap for raw callers |
| `chroot` | Full (no-op inside translated root) | **Covered (semantic no-op)** — `vfs_fs_stat.c:1101–1138` (TASK-050 AC-01: pacman/libalpm scriptlets `chroot(handle->root)+execve("/usr/bin/sh")`; Android seccomp blocks `chroot` → SIGSYS→ENOSYS; both `/data/data` and `/data/user/0` spellings accepted) | `pacman -S` hook subprocesses inside live LD_FAST sessions | — |
| `chdir`/`getcwd` | Full | **Covered** — `vfs_fs_stat.c:1168–1201` (`chdir` host-absolute fallback `:1198–1200`; `getcwd` reverse-translated) | kitty CWD (TASK-050 AC-04), shells, session launch | — |
| `statfs`/`statvfs` (+`64`) | Full | **Covered** — `vfs_fs_stat.c:717–788` (TASK-042: translate to `/data`-backed root, clear `ST_RDONLY`, `vfs_root_matches:722`) | `df -h /`, `fastfetch` disk, pacman space checks (was "100% full / Read-only" on erofs) | — |
| `/proc/mounts`, `/proc/self/mountinfo`, `setmntent` | Full | **Covered** — virtualized copy `vfs_fs_stat.c:16–174` (`is_proc_mount_table:16`, `virtualize_mounts:73`, `serve_proc_mount_table:114`), `setmntent:513` | fastfetch fs-type detection, `findmnt` | — |
| `/proc/stat`, `/proc/uptime`, `/proc/loadavg`, `/proc/version` | Full (`-b /proc`) | **Covered (conditional)** — synthetic FakeFS nodes only when host node is SELinux-unreadable, `vfs_core.c:436–443` | waybar/Hyprland CPU/mem widgets on PCI-less SoC | — |
| `/proc/bus/pci` | Partial (bind order caveat) | **Covered (conditional)** — FakeFS overlay with empty 0444 `devices` when host node unreadable, `vfs_core.c:445–474` (TASK-054 round 4; longest-prefix beats `/proc` passthrough) | Firefox `gfxtest` PCI-blocklist pre-check abort → `FEATURE_FAILURE_GLXTEST_FAILED` → HW-decode blocklist (rounds 3–4 evidence) | — (PROOT parity via `FakeFsManager` staging + `ProotRunner` binds) |
| `/proc` general | Full (`-b /proc`) | **Covered (passthrough)** — `vfs_core.c:538` | `/proc/self/status`, `/proc/<pid>/*` for monitors | — |
| `/dev/kgsl-3d0` | Full (`-b` bind, `ProotRunner.kt:136–145`) | **Covered (passthrough + tracking)** — `vfs_core.c:529`; dev-fd mask `vfs_dri.c:16–48`; `ALW_KGSL_TRACE` audit | Compositor/Mesa kgsl driver, `mpv --vaapi-device=/dev/kgsl-3d0` (TASK-054 round 2) | — |
| `/dev/dri/renderD128` | `Extension` (`android_dri.c`, `ALW_ANDROID_DRI=1`, binds `ProotRunner.kt:147–162`) | **Covered (virtual node)** — rewrite to `/dev/dma_heap/*` `vfs_core.c:521–526`; dri-fd emulation `vfs_dri.c:263–287,739–931`; `mmap` handle mapping `:1016–1055`; libdrm interposers `:1098–1145`; stat spoof `vfs_fs_stat.c:667–676` | `gbm_create_device`, Mesa GBM probing, linux-dmabuf advertise (226:128) | — |
| `/dev/shm` | Full (`-b` fakefs) | **Covered** — rewrite to `<fakefs>/dev/shm` 01777, `vfs_core.c:414–420` (+ `SandboxIsolationContributor` shm bind for PRoot) | Firefox/Electron `SharedMemory` (TASK-043), Chromium `--disable-dev-shm-usage` | — |
| `/dev/null`, `/dev/zero`, `/dev/urandom`, `/dev/random`, `/dev/tty`, `/dev/ptmx`, `/dev/pts` | Full | **Covered (passthrough)** — `vfs_core.c:531–537` | stdio, RNG, PTY allocation | — |
| `/mnt/sdcard` alias | Full (storage bridge mounts) | **Covered** — rewrite → `/storage/emulated/0`, `vfs_core.c:542–547` (verified on-device 2026-12-07) | Android file-manager conventions in guest apps | — |
| `/data`, `/system`, `/vendor`, `/apex`, `/sdcard`, `/storage` | Full | **Covered (passthrough)** — `vfs_core.c:528–551`; `MAX_MOUNTS=64` headroom after round-5 overflow fix (`vfs_internal.h:55–61`) | Host-path leakage back into guest must not be rootfs-prefixed (black-screen regression, TASK-054 round 5) | — |

---

## 5. Matrix — Area 2: Process, Exec & Signals

| Syscall / capability | PRoot coverage | LD_FAST status (source) | Real-world impact | Closure strategy |
|---|---|---|---|---|
| `execve` | Full | **Covered** — router `vfs_exec_syscall.c:533–536` → `route_exec:338–531` (shebang `:379–397`, usrmerge retry `:399–418`, dynamic→staged loader `:431–466`, static→PRoot fallback `:467–517`, direct `:518–525`) | Every process spawn in the session | — |
| `execveat` (incl. `AT_EMPTY_PATH`, dirfd-relative) | Full | **Covered** — `vfs_exec_syscall.c:540–571` (dirfd re-anchor via `/proc/self/fd/<n>`) | systemd-style exec, `posix_spawn` internals | — |
| `fexecve` | Full | **Covered** — `vfs_exec_syscall.c:574–576` (delegates to `execveat(AT_EMPTY_PATH)`) | memfd-exec patterns | — |
| `execv`/`execvp`/`execvpe`/`execl`/`execlp`/`execle` + glibc aliases `__execve`/`__execvp`/`__execvpe` | Full | **Covered** — `vfs_exec_syscall.c:579–687` | kitty Go `kitten` helper bypassed the router once (TASK-041 live-test triage) — aliases kept | — |
| `posix_spawn`/`posix_spawnp` | Full | **Covered** — `vfs_exec_syscall.c:689–709` (route through `real_posix_spawn`) | kitty `fast_data_types.spawn`, Python `subprocess` | — |
| `syscall()` glibc wrapper | Full (ptrace sees raw syscalls anyway) | **Covered (whitelist translation)** — `vfs_exec_syscall.c:715–864`: `openat`, `openat2`, `newfstatat`, `statx`, `faccessat(2)`, `readlinkat` (+ `/proc/{fd,cwd}` reverse `:789–806`), `clone` (TASK-057 `:814–818`), `clone3` (`:820–837`), `capset` (`:838–843`), `seccomp` (`:844–852`), `execve`, `execveat`; default = pass-through | Go/Rust code that calls `libc::syscall()`/`syscall(2)`; glibc internals | Phase 2 extends coverage to raw `svc` (below) |
| **x86_64 ELF detection / routing** | `Full+flag` (`-q FEXInterpreter`, `ProotRunner.kt:254–286`; overlay binds `:259–265`; `FEX_ROOTFS`/thunks env `EnvironmentGenerator.kt:207–222`, TASK-016) | **Missing** — `inspect_executable` (`vfs_exec_syscall.c:14–82`) only classifies ELFCLASS64 **aarch64**; no `e_machine` check → x86_64 binaries fall to `EXEC_KIND_ERROR`/direct exec and fail at the kernel/loader | Any x86_64-only guest binary (historical use case: x86 tooling under FEX/box64) | **Phase 3**: `e_machine == EM_X86_64` detection in the router → route to `FEXInterpreter` with `FEX_ROOTFS`/thunk env (mirror `ProotRunner.kt:254–286`) |
| `fork`/`clone` (plain) | Full (ptrace vpid mapping) | **Covered (mask-and-forward)** — PLT `clone` hook `vfs_net_dns.c:938–952` strips namespace flags then forwards to `real_clone` (plain clone unaffected); children inherit `LD_PRELOAD` + mount table → consistent VFS view; Android app domain permits fork+exec | Session trees (Hyprland→children), shells | — |
| `clone(CLONE_NEW*)` | Full (ptrace strips/forwards; guests normally pre-disabled) | **Covered** (TASK-057) — PLT `clone` masking `vfs_net_dns.c:938–952` (no fake-success: clone rc=0 means "I am the child" — faking it in the parent would be catastrophic; other errors propagate honestly); `syscall(SYS_clone)` arm64 `flags=arg0` masking `vfs_exec_syscall.c:814–818` (kernel ABI `CONFIG_CLONE_BACKWARDS` verified from kernel/fork.c generic wrapper + glibc aarch64 clone.S); `SYS_clone3` mask on private `struct clone_args` copy `:820–837` (caller struct never mutated; glibc exports no `clone3` wrapper — guest `nm -D` verified — so the dispatcher is the effective coverage). Mask set = `CLONE_NEW{USER,NS,PID,NET,IPC,UTS,CGROUP}` (`vfs_internal.h` `ALW_CLONE_NEW_MASK`), mirroring `libnosandbox.c` | Sandboxed Chromium content procs — previously mitigated by `--no-sandbox` wrappers + `MOZ_DISABLE_*` env (`RiceShimGenerator.kt:467–538`, `LdFastRunner.kt:220–222`); raw inline `clone`/`clone3` svc callers still bypass | — (closed 2026-12-09; on-device A/B: raw unmasked `CLONE_NEWUSER` clone/clone3 → EINVAL on this kernel, masked → real child spawned + ran + exit 0; PLT clone, SYS_clone, SYS_clone3 all verified). Phase 2 for raw callers |
| `sigaction`/`signal` (SIGSYS preservation) | Partial (PRoot's own SIGSYS choreography; `PROOT_NO_SECCOMP=1` disables PRoot seccomp accel, `ProotRunner.kt:388`) | **Covered** — `vfs_core.c:280–308`: SIGSYS handler preserved (`bash -i` exit-159 fix), `signal(SIGSYS, …)`→`SIG_DFL`; installer `install_sigsys_handler:258–278`, `-ENOSYS` trampoline `sigsys_enosys_handler:245–256` | Interactive bash under LD_FAST; Android 15+ Zygote `RET_TRAP` coexistence | — |
| `sigprocmask`/`pthread_sigmask` | Partial | **Covered** — SIGSYS stripped from `SIG_BLOCK`/`SIG_SETMASK`, `vfs_core.c:310–339` | bash job-control signal masks | — |
| `rseq` registration | Full (via `PROOT_NO_SECCOMP` + loader env) | **Covered (env)** — `GLIBC_TUNABLES=glibc.pthread.rseq=0` (`LdFastRunner.kt:227`, `ProotRunner.kt:395`) | glibc 2.35+ `ld.so`/`/usr/bin/env` rseq SIGSYS on Android 15+ | — |

---

## 6. Matrix — Area 3: Sandbox / Namespace / Credentials

| Syscall / capability | PRoot coverage | LD_FAST status (source) | Real-world impact | Closure strategy |
|---|---|---|---|---|
| `getuid`/`geteuid`/`getgid`/`getegid` | `Full+flag` (`-0`, `ProotRunner.kt:63`) | **Covered (fake root)** — return 0, `vfs_net_dns.c:989–992` | `dbus-run-session`, Hyprland, pacman, `sudo` shims without Android-UID `/etc/passwd` | — |
| `getresuid`/`getresgid` | `Full+flag` | **Covered** — zeros, `vfs_net_dns.c:993–1004` | Shell startup, `id` | — |
| `setuid`/`seteuid`/`setgid`/`setegid`/`setreuid`/`setregid`/`setresuid`/`setresgid`/`setgroups`/`setfsuid`/`setfsgid` | `Full+flag` (`fake_id0` fully emulates the set* family in userland; also emulates `setfsuid`/`setfsgid` + `setgroups` EPERM-override — deltas in §12.4) | **Covered (no-op success)** — setuid family `vfs_net_dns.c:1005–1012`; `setgroups`/`setfsuid`/`setfsgid` `:1122–1124` (TASK-057, completes the fake_id0 set — §12.4 rows 12/13 closed) | `fakeroot-tcp`, `makepkg`, scriptlets that "drop" privileges; group-clearing scripts | — |
| `getpwuid_r`/`getpwuid` | `Full+flag` | **Covered** — glibc first, synthetic `root` fallback, `vfs_net_dns.c:1014–1042` | **opencode resolves its data dir via getpwuid, not `$HOME`** (TASK-055 addendum B1 — env-fix path exhausted) | — |
| `getsockopt(SO_PEERCRED)` | `Full+flag` | **Covered (ucred rewrite)** — uid/gid forced to 0, pid intact, `vfs_net_dns.c:970–986` | D-Bus `EXTERNAL` auth parity: clients announce uid 0 while kernel reports Android uid → `dbus-daemon` rejected every client (kdenlive/dolphin "Did not receive a reply" hang) | — |
| `sendmsg(SCM_CREDENTIALS)` | `Full+flag` | **Covered** — ucred in control message rewritten to real ruid/rgid=0, `vfs_net_dns.c:933–958` | Symmetric half of the D-Bus EXTERNAL fix | — |
| `unshare` | Partial (libnosandbox masks flags, below) | **Covered (no-op success)** — `vfs_net_dns.c:851–854`; PRoot path: `libnosandbox.c` masks `CLONE_NEW{USER,NS,PID,NET,IPC,UTS,CGROUP}` (`RiceShimGenerator.kt:437–452`), injected via `20-alw-nosandbox.sh` (`:368–377`); LD_FAST excludes `libnosandbox.so` from preload (`LdFastRunner.kt:187–193`, `ALW_DISABLE_NOSANDBOX=1` `:226`) | Chromium/Firefox/Electron sandbox init under unprivileged Android | — |
| `setns` | Partial | **Covered (no-op success)** — `vfs_net_dns.c:856–860` | Container-ish tooling probes | — |
| `prctl(PR_SET_SECCOMP)` | Partial (`libnosandbox.c:425–435` for PRoot) | **Covered (fake success)** — `vfs_net_dns.c:862–876`; other prctl options pass through | Guest apps that try to install their own seccomp filters (would SIGSYS under Android) | — |
| `seccomp(2)` (`SECCOMP_SET_MODE_{STRICT,FILTER}`) | Partial (`libnosandbox.c` prctl path; no direct `seccomp(2)` trap in PRoot) | **Covered (fake success, TASK-057)** — PLT hook `vfs_net_dns.c:975–981` + `syscall(SYS_seccomp)` dispatcher `vfs_exec_syscall.c:844–852`; informational ops (`SECCOMP_GET_ACTION_AVAIL`/`SECCOMP_GET_NOTIF_SIZES`) pass through. Rationale: an app-installed filter would SIGSYS under the Android app domain and collide with the Phase 2 `SECCOMP_RET_TRAP` plan (one router-gated filter per process). glibc exports no `seccomp` wrapper (guest `nm -D` verified) — the PLT hook future-proofs the symbol path, the dispatcher covers raw/`syscall()` callers | Sandboxed Chromium/Firefox child processes, systemd-adjacent unit tests | — (closed 2026-12-09; on-device: PLT + syscall variants rc=0) |
| `capset` | `Full+flag` (`fake_id0`: EPERM→success under `-0`, §12.4) | **Covered** (TASK-057) — real call then `EPERM`→`0` (fake_id0 parity): PLT `vfs_net_dns.c:957–964`, `syscall(SYS_capset)` `vfs_exec_syscall.c:838–843`; other errors propagate honestly | Minimal: app domain holds no capabilities; systemd-adjacent tools rare in guest; fakeroot-class capability probing | — (closed 2026-12-09; on-device: PLT + syscall variants rc=0) |
| `mount`/`pivot_root`/`umount2` | `Partial` — `enter.c` translates `mount`/`umount`/`umount2`/`pivot_root` path args, but Android app-domain seccomp blocks the syscalls → translation moot (§12.6) | **Missing / non-goal** — no hook; Android app-domain seccomp blocks `mount` (SIGSYS→ENOSYS via `vfs_core.c:245–256`); no guest app in the supported set mounts | Desktop apps don't mount; `systemctl` mount units already shimmed (`RiceShimGenerator` systemctl shim, TASK-020) | Document as non-goal; Phase 2 may `RET_ERRNO`-trap `mount` for view consistency |
| Browser/Electron sandbox flags | Full (env + wrappers) | **Covered (env + wrappers)** — `MOZ_DISABLE_{CONTENT,RDD,GMP,SOCKET_PROCESS}_SANDBOX`, `QTWEBENGINE_DISABLE_SANDBOX` (`SandboxIsolationContributor.kt`, `LdFastRunner.kt:220–222`); `--no-sandbox --disable-dev-shm-usage --ozone-platform=wayland` + LD_FAST-only `--disable-gpu-sandbox --enable-features=AsyncDns --dns-over-https-mode=off` (`RiceShimGenerator.kt:467–538`) | chromium/code/antigravity/electron wrappers | — |

---

## 7. Matrix — Area 4: Sockets, IPC & PTY

| Syscall / capability | PRoot coverage | LD_FAST status (source) | Real-world impact | Closure strategy |
|---|---|---|---|---|
| `bind`/`connect`/`sendto` (AF_UNIX path translation) | `Partial` — `bind`/`connect` sockaddr translated by `enter.c` (+`socketcall` mux; `getsockname`/`getpeername` are exit-stop `FILTER_SYSEXIT`), but **`sendto`/`sendmsg` sockaddr NOT translated** — no `enter.c` case, absent from every decoded table (§12.3); historical `hyprctl` 108-byte limit, TASK-024 | **Covered** — `translate_sockaddr_un` `vfs_net_dns.c:7–76`, `bind:78–93`, `connect:216–218` (via `alw_dns_connect:174–196`), `sendto:220–223` | `wayland-0`, session dbus (`/tmp/rt/dbus.sock`), PulseAudio/PipeWire, `alw-host.sock`, `alw-ahb.sock`, `termux-va.sock` | — |
| 108-byte `sun_path` guard (long translated UDS paths) | Partial (limit historically broke `hyprctl`) | **Covered** — open parent with `O_PATH\|O_CLOEXEC`, rewrite to `/proc/self/fd/<dirfd>/<base>`, `vfs_net_dns.c:30–68` | Hyprland `.socket2.sock`-class long paths under the `/data/user/0/...` host prefix | — |
| DNS: loopback:53 redirect | Full (ptrace; resolv.conf bind visible) | **Covered** — `alw_redirect_dns:151–167`, `alw_load_nameservers:116–143` (guest `<fakefs>/etc/resolv.conf`) | Chromium under LD_FAST: no host `/etc/resolv.conf` → glibc default `127.0.0.1:53` → `ERR_NAME_NOT_RESOLVED` | — |
| `getaddrinfo`/`freeaddrinfo`/`gethostbyname*` | Full | **Covered (custom resolver)** — `vfs_net_dns.c:225–845` (raw UDP DNS client, `/etc/hosts` parse, registry-tracked allocations) | `getent`, curl, browsers that use nsswitch | — |
| glibc `libresolv` stub resolver (inlined `svc`) | Full (ptrace sees it) | **Bypassed by inline svc** — documented at `vfs_net_dns.c:96–111,225–239` (`__open_nocancel`/`__connect`/`__sendto` never hit the PLT) | Chromium page loads (worked around: `--enable-features=AsyncDns --dns-over-https-mode=off`, `RiceShimGenerator.kt:512–525`; PRoot needs no flag — ptrace traps the resolver directly) | **Phase 2**: SIGSYS trap on resolver syscall set, or keep AsyncDns workaround |
| `sendmsg`/`recvmsg` (SCM_RIGHTS) | Full | **Covered (pass-through + audit)** — SCM_RIGHTS fd logging under `ALW_KGSL_TRACE`, `vfs_net_dns.c:881–961`; SCM_CREDENTIALS rewrite `:933–958` | Zero-copy dma-buf fd handoff to `wayland_bridge`; AHB pool fd receipt (`vfs_dri.c:596–604`) | — |
| `shm_open`/`shm_unlink` | Full | **Covered** — translated to `/dev/shm`, `vfs_fs_stat.c:1235–1259` | POSIX shm users (some browsers, ML tooling) | — |
| `memfd_create` + `F_GET_SEALS`/`F_ADD_SEALS` | Full | **Covered (no translation needed + seals shim)** — anonymous fd needs no path translation; Android SELinux denies `open("/proc/self/fd/<memfd>")` → Firefox falls back to `/dev/shm` where seals return `EINVAL` → `fcntl` shim returns `F_SEAL_SHRINK`/0 for shm fds, `vfs_fs_stat.c:422–478` (`is_shm_fd:432–440`) | Firefox `-contentproc` SIGSEGV / `IPDL protocol error: Shared memory PlatformHandle is not safe to map` (TASK-043 root cause + fix) | — |
| `getsockname`/`getpeername` | Full | **Covered** (TASK-057) — non-abstract AF_UNIX (`sun_path[0] == '/'`) returned paths reverse-translated via `alw_reverse_sockaddr_un` `vfs_net_dns.c:101–122`, hooks `:124–140` — symmetric with `bind`/`connect` forward translation; abstract + non-path sockets pass through; `*addrlen` left as the kernel set it (PRoot parity) | Low: few apps inspect UDS peer names; guest saw host-translated path strings | — (closed 2026-12-09; on-device probe: bound + connected guest UDS paths returned intact, no `/data/` leak) |
| `ttyname_r`/`ttyname`/`__ttyname_r_chk`/`isatty` | Full (PRoot internal openpty/forkpty handling; `/dev/pts` kept unmounted, `ProotRunner.kt:90–97`) | **Covered** — `/proc/self/fd/<fd>` readlink classification, `vfs_pty.c:246–301` | kitty `fast_data_types.spawn` returned `EACCES` before exec (TASK-041 fix); quickshell | — |
| `tcgetattr`/`tcsetattr`/`tcflush`/`tcdrain`/`tcflow`/`tcsendbreak` | Full | **Covered** — `vfs_pty.c:108–166`; EACCES/EPERM/ENOTTY/EINVAL swallowed; sane termios defaults `:87–106` | Android app domains deny TCGETS/TCSETS on app-owned pts | — |
| `tcgetpgrp`/`tcsetpgrp` (job control) | Full | **Covered** — per-fd foreground-pgrp table + own-pgrp fallback, `vfs_pty.c:168–240`; raw `ioctl` routing `vfs_dri.c:970–990` | `bash -i` SIGTTIN self-stop ("no job control"), Ctrl+Z/`fg`/`bg` (TASK-041 SUBTASK-3 / TASK-050 AC-02) | — |
| `ioctl` (pty swallow list) | Full | **Covered** — `alw_ioctl_swallow` list (TCSBRK/TCXONC/TCFLSH/TIOCEXCL/TIOCNXCL/TIOCSCTTY/TIOCNOTTY/TIOCSPGRP/TIOCSTI/TIOCSPTLCK/TCSETS*) `vfs_pty.c:66–85`; error-path-only swallow + `TIOCGWINSZ` synthesis (24×80) `vfs_dri.c:955–969,991–999`; `TIOCSWINSZ` never swallowed | kitty spawn + shells on Android pts | — |
| `setsid`/`grantpt`/`unlockpt` | Full | **Covered** — `setsid` EPERM fallback `vfs_pty.c:303–308`; `grantpt`/`unlockpt` best-effort `:310–322` | kitty/terminal spawn chains | — |
| SysV IPC (`semctl`/`shmget`/`msgget`) | Full (ptrace) | **Missing** — no hooks | Low: guest apps using SysV IPC are rare on this stack (audio is PipeWire/Pulse over UDS) | Phase 1 decision: document non-goal or add pass-through hooks |
| POSIX mqueues (`mq_open`) | Full | **Missing** — no hooks | Low | Phase 1 decision row |

---

## 8. Matrix — Area 5: GPU / Media / Raw Inline Syscalls

| Syscall / capability | PRoot coverage | LD_FAST status (source) | Real-world impact | Closure strategy |
|---|---|---|---|---|
| `/dev/kgsl-3d0` access | Full (`-b` bind, `ProotRunner.kt:136–145`; LLVMPIPE fallback `:143–145,294–307`) | **Covered (zero-overhead passthrough)** — `MOUNT_PASSTHROUGH` `vfs_core.c:529`; dev-fd tracking `vfs_dri.c:16–48`; `ALW_KGSL_TRACE` ioctl/mmap audit `:139–160,1005–1014` | Hyprland/Mesa kgsl driver (default `FREEDRENO_KGSL`), termux-va GPU backend, `mpv` VAAPI (needs `--vaapi-device=/dev/kgsl-3d0`, TASK-054 round 2) | — |
| `/dev/dri/renderD128` virtual node | `Extension` (`android_dri.c:1–20` header: openat→dma_heap, stat spoof 226:128, DRM ioctl emulation; enable `ALW_ANDROID_DRI=1`) | **Covered** — full emulation `vfs_dri.c:739–931` (`DRM_IOCTL_VERSION`→"vgem", `GET_CAP` dumb+prime, `CREATE_DUMB` with AHB preference `:776–828`, `MAP_DUMB`, `DESTROY_DUMB`/`GEM_CLOSE` + pooled-slot release v2 `:840–858`), `mmap` offset>>16 handle mapping `:1016–1055`, libdrm interposers `drmGetRenderDeviceNameFromFd`/`drmGetDevices2`/etc. `:1098–1145` | `gbm_create_device`, Mesa GBM probing, linux-dmabuf advertise; SELinux `graphics_device` denial workaround | — |
| `/dev/dma_heap/system` (+`qcom,system`) | Full (bind target for renderD128) | **Covered (passthrough + pool substitution)** — passthrough `vfs_core.c:530`; `DMA_HEAP_IOCTL_ALLOC` on non-dri fds backed by pooled host AHB when layout representable, `vfs_dri.c:946–953` (TASK-049 candidate B: guest KGSL imports pooled dmabuf via `IOCTL_KGSL_GPUOBJ_IMPORT`) | Frame BO allocation without SELinux denial; zero-copy presentation | — |
| `alw-ahb.sock` Zero-Copy AHB pool | N/A (PRoot path has no pool client; host server started regardless) | **Covered** — client `vfs_dri.c:496–649` (`ALW_AHB_POOL` kill switch `:515–523`, `ALW_AHB_DEBUG` `:528–550`, `ALW_AHB_SOCKET` connect through UDS translation `:563–576`, SCM_RIGHTS fd receipt `:596–604`); host pool server + `presentAhbDirectScanout` in `wayland_bridge` (TASK-049; `ALW_AHB_SOCKET` exported `ProotRunner.kt:391`); phase-3 verified 600/600 pooled frames, zero mmap fallback | 2–7 ms/frame CPU `mmap`+`glTexSubImage2D` upload eliminated; tearing guard via v2 release | — |
| `libtva_drm_shim_wayland.so` (termux-va libdrm interposer) | N/A under bare PRoot; mirrored for isolated PRoot spawns (`ProotRunner.kt:317–338`, TASK-054) | **Covered (global LD_PRELOAD)** — appended strictly after `libvfs_preload.so` when present, `LdFastRunner.kt:195–212` (TASK-048 Phase 4); termux-va env `LIBVA_DRIVER_NAME=termuxva`, `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl`, `TERMUX_VA_SOCKET=/tmp/termux-va/termux-va.sock`, `MOZ_DRM_DEVICE=/dev/kgsl-3d0` `:108–121` | `vainfo`/ffmpeg/mpv/kdenlive/Firefox HW decode+encode via host `AMediaCodec` daemon (14128-capability profile, TASK-054 round 4); isolated PRoot spawn parity fix (TASK-054: `ProotRunner` previously dropped the wrapper's preload) | — |
| `/proc/bus/pci` (gfxtest pre-check) | Partial (FakeFS staging + binds) | **Covered (conditional overlay)** — `vfs_core.c:445–474` (TASK-054 round 4) | Firefox HW-decode blocklist chain (`pcilib: Cannot open /proc/bus/pci/devices` → exit 1 → `FEATURE_FAILURE_GLXTEST_FAILED`) | — |
| **Raw inline `svc #0` — Bun / `opencode`** | Full (ptrace intercepts everything — why opencode works under PRoot) | **Closed (TASK-058)** — selective `SECCOMP_RET_TRAP\|0x5646` filter inside `libvfs_preload` (`vfs_seccomp.c`), env-gated `ALW_LD_FAST_SECCOMP=1`; SIGSYS disambiguation in `sigsys_enosys_handler` (`vfs_core.c:259–279`): magic → `vfs_seccomp_dispatch` (async-signal-safe: translate path args, raw-execute via `vfs_raw_syscall6`, forge `regs[0]`; no pc adjustment — kernel 6.6.118 saves PC=SVC+4, device-measured), other SIGSYS keeps `-ENOSYS`. Split-brain proven + fixed on-device: `=1` Probe A 48/48 + Probe B `opencode --version` RC=0 without `lib_proot.so`; `=0` reproduces `PlatformError: AlreadyExists` (TASK-055 addendum §3) | Tablet-side `opencode` agent (the dependency that forces PRoot fallback today); any Bun-compiled CLI | **Done (TASK-058/059)** — trap set = 20-nr path/result set (§10 Phase 2); router auto-enable
 landed (TASK-059: `vfs_exec_syscall.c:14–22,276–283,440–445` — Bun-class execs get
`ALW_LD_FAST_SECCOMP=1` injected unless explicitly set to 0; forced `static_proot` fallback
 retired for the class, branch retained for genuinely static ELFs); `opencode serve` LISTEN
 verified natively (TASK-059 evidence §6) |
| Raw inline `svc #0` — Go runtime | Full | **Partial** — `syscall()` users covered (`vfs_exec_syscall.c:715`); Go's own runtime asm syscalls (e.g. `getdents64`, some `futex`/`rt_sig*` paths) bypass PLT hooks | Go CLIs that stat/enumerate guest paths may see host views | TASK-058 trap set available (`ALW_LD_FAST_SECCOMP=1`); `getdents64`/futex additions + per-app audit remain (§10 Phase 2) |
| Raw inline `svc #0` — Rust (`libc::syscall`, `std` fs ops) | Full | **Partial** — `libc::syscall()` covered via the `syscall()` hook; `std::fs` on musl-style static builds or inline-asm callers bypass | Rust CLIs (some tooling) | TASK-058 trap set available (`ALW_LD_FAST_SECCOMP=1`); extend trap set per observed callers |
| glibc `libresolv` stub resolver | Full | **Bypassed by inline svc** — `vfs_net_dns.c:96–111,225–239` | Chromium/Electron DNS (AsyncDns workaround in place, `RiceShimGenerator.kt:512–525`) | Phase 2 or keep workaround |
| `ALW_EXEC_TRACE` routing audit | N/A | **Covered (diagnostic)** — `vfs_exec_syscall.c:84–112` (logs every `route_exec` decision to guest `/tmp/alw_exec_trace.log`) | On-device routing proofs (TASK-055 addendum §1 trace) | — |

---

## 9. chroot-ng spike findings relevant to this matrix (TASK-055)

| Aspect | Finding | Matrix consequence |
|---|---|---|
| Platform viability | seccomp install + `RET_ERRNO`/`RET_TRAP`→SIGSYS + execmem all pass on Android 16 / kernel 6.6.118 (run-as domain; Zygote-filter coexistence only indirectly supported — caveat C1) | Phase-2 SIGSYS technique is platform-proven |
| W^X | Static freestanding binary execs from `filesDir` under `run-as` (no jniLibs, no `/data/local/tmp`, no reinstall) | A future in-process seccomp tier needs no packaging changes |
| Killer test | `opencode --version` (218 MB static Bun/jsc standalone) fails on both tiers — in-image `$bunfs` chunk corruption (suspected `ul_exec` loader gap) | chroot-ng does **not** relieve the PRoot-fallback dependency; NO-GO for adoption |
| Performance | ~113 ms / 275 ms vs PRoot 421/455 ms, LD_FAST ~80/127 ms | Even where it works it loses to LD_FAST; only the *technique* is worth borrowing |
| Upstream | `sylirre/fake-chroot-ng` @ main, `chroot-ng 1.6.0`; early-development per its README; re-test candidate after an upstream `ul_exec` fix | Phase 2 re-check trigger |

---

## 10. PRoot Deprecation Roadmap

PRoot remains load-bearing for exactly three classes today: **(a)** static/Bun-class ELFs
(raw-inline-svc), **(b)** x86_64 emulation (`-q`), **(c)** `ExecutionBackend.PROOT` profiles
(TASK-040 isolation engine stays functional for those). Deprecation means: no *new* dependency
on PRoot from the default `LD_FAST` path, with PRoot retained as an explicit fallback until each
phase's exit criteria are met on-device.

### Phase 1 — remaining PLT / sandbox gaps in `libvfs_preload`

Close the hookable gaps identified in §4–§7 (all PLT-level, no seccomp needed).
**TASK-057 (2026-12-09) closed items 1, 3, 4, 5, 6, 9, 10** — on-device probe 45/45
(`docs/tasks/TASK-057/evidence/`); items 2, 7, 8, 11, 12 remain open:

1. ~~`truncate`/`ftruncate` path translation (Area 1).~~ **Done (TASK-057)** —
   `vfs_fs_stat.c:1147–1167`; `ftruncate` pass-through by design (§12.3 parity).
2. `getdents64` libc-wrapper hook (Area 1) — complements the existing `opendir`/`readdir`/`scandir` hooks.
3. ~~`readlinkat` reverse-translation for `/proc/self/fd`/`/proc/self/cwd` targets (Area 1).~~
   **Done (TASK-057)** — `vfs_fs_stat.c:1198–1216` + `vfs_core.c:707–728` +
   `vfs_exec_syscall.c:789–806` (PLT + `syscall()` paths).
4. ~~`getsockname`/`getpeername` reverse translation for AF_UNIX (Area 4).~~
   **Done (TASK-057)** — `vfs_net_dns.c:101–140` (non-abstract only; `*addrlen` untouched).
5. ~~`clone(CLONE_NEW*)` flag masking hook mirroring `libnosandbox.c` semantics (Area 2/3).~~
   **Done (TASK-057)** — PLT `vfs_net_dns.c:938–952` + `SYS_clone`/`SYS_clone3` dispatcher
   `vfs_exec_syscall.c:814–837`; no fake-success for clone (rc=0 means "I am the child").
6. ~~`capset` no-op success or documented non-goal (Area 3); `mount`/`pivot_root` non-goal
   statement.~~ **Done (TASK-057)** — capset EPERM→0 PLT `vfs_net_dns.c:957–964` +
   dispatcher `vfs_exec_syscall.c:838–843`; `mount`/`pivot_root` already documented non-goal
   (§6 row). seccomp(2) SET-mode fake-success added as part of the fake sandbox core
   (`vfs_net_dns.c:975–981` + `vfs_exec_syscall.c:844–852`; §6 row).
7. SysV IPC / POSIX mqueue decision rows (document or hook).
8. Finish `libalw_vfs.so` injection (`/etc/ld.so.preload` or `LD_PRELOAD` append via
   `FuseSymlinkContributor`) + on-device `/sdcard` symlink verification (Area 1, TASK-037 Phase 1
   remainder). **TASK-057 overlap check:** `libalw_vfs.c` hooks a different concern (FUSE/sdcard
   symlink engine — zero overlap with the TASK-057 hook set); `libvfs_preload.so` alone covers
   this task's scope; injection stays a separate follow-up.
9. ~~`inotify_add_watch` PLT hook — path translation + `IN_DONT_FOLLOW` parity (§12.4; Node/Bun
   `fs.watch` class).~~ **Done (TASK-057)** — `vfs_fs_stat.c:1169–1184` (`IN_DONT_FOLLOW` →
   `translate_path`, else `translate_path_follow` — openat O_NOFOLLOW parity); on-device verified
   working (watch fired on the translated file — app-domain seccomp does not block nr 27).
10. ~~`setgroups`/`setfsuid`/`setfsgid` no-op-success hooks mirroring `vfs_net_dns.c:1005–1012`
    (`fake_id0` parity, §12.4); `getgroups` → document as non-goal (PRoot's `fake_id0` is
    `/* TODO */` pass-through too — parity).~~ **Done (TASK-057)** —
    `vfs_net_dns.c:1122–1124`; `getgroups` non-goal confirmed (§12.4 row 11).
11. Legacy thin hooks `creat`/`utime`/`utimes`/`futimesat` (§12.4 — mostly glibc-converted to
    `openat`/`utimensat` on aarch64; low value, cheap).
12. `link2symlink` parity decision (§12.5): document non-goal for the f2fs rootfs (native
    hardlinks work there); extend the TASK-037 engine (`link`/`linkat` + `st_nlink` handling)
    only if shared-storage hardlink workflows appear.

**Exit criteria:** unit tests green (`./gradlew test assembleDebug`); on-device probe matrix via
`run_ldfast.sh` (truncate-on-guest-path, `ls` under a Go binary, `/proc/self/cwd` readlink,
`yay` symlink unpack on `/sdcard`); no regression to the live Hyprland session chain.

### Phase 2 — selective `SECCOMP_RET_TRAP` → SIGSYS for inline `svc` / opencode

**Done (TASK-058, 2026-12-09; router auto-enable + serve parity TASK-059, 2026-12-09)** —
`vfs_seccomp.c` + `vfs_core.c` disambiguation; env-gated `ALW_LD_FAST_SECCOMP=1`; on-device
verified (Probe A 48/48 raw-svc, Probe B `opencode --version` RC=0 without `lib_proot.so`).
TASK-059: exec router auto-enables the trap for the Bun class and the forced PRoot fallback
is retired for it. Evidence:
`docs/tasks/TASK-058/evidence/task-058-phase2-seccomp-trap-2026-12-09.md`,
`docs/tasks/TASK-059/evidence/task-059-phase2b-router-autoenable-2026-12-09.md`.

Borrow chroot-ng's technique **inside `libvfs_preload`** (no chroot-ng adoption), per the
TASK-055 hybrid note (`opencode-native-ldfast-probe-2026-12-08.md` §0, §4):

1. ~~Install a seccomp filter (`RET_TRAP`) covering the raw-syscall set~~ **Done** —
   runtime-generated BPF (`vfs_seccomp.c:188–312`): arch check → `dl_iterate_phdr` IP-range
   ALLOW bypass (preload/libc/ld/lib_ld_fast PT_LOAD ranges — zero PLT-path overhead, no
   self-trap) → 20-nr trap set → `SECCOMP_RET_TRAP | 0x5646` (`VFS_TRAP_MAGIC`) → else
   ALLOW. Implemented trap set: `openat`(56), `openat2`(437), `newfstatat`(79), `statx`(291),
   `faccessat`(48), `faccessat2`(439→48 remap), `mkdirat`(34), `unlinkat`(35), `renameat`(38),
   `renameat2`(276), `linkat`(37), `symlinkat`(36), `fchmodat`(53), `fchownat`(54),
   `utimensat`(88), `statfs`(43), `chdir`(49), `truncate`(45), `getcwd`(17), `readlinkat`(78).
   Deliberate deviations from the planned list: `getdents64`/xattr/`inotify_add_watch` omitted
   (dirent names are basenames — nothing to translate; xattr/inotify have PLT hooks and no
   observed raw callers — add on demand). ~~Router auto-enable for the Bun class~~ **Done (TASK-059)** — `route_exec` injects
    `ALW_LD_FAST_SECCOMP=1` for the Bun-class basenames (`vfs_exec_syscall.c:14–22,276–283,440–445`),
    filling the unset case only (explicit user `=0` wins); env opt-in remains the second gate
    as planned.
2. ~~Extend the existing SIGSYS handler~~ **Done** — `sigsys_enosys_handler`
   (`vfs_core.c:259–279`): `si_code == SYS_SECCOMP && si_errno == VFS_TRAP_MAGIC` →
   `vfs_seccomp_dispatch`; any other SIGSYS keeps `regs[0] = -ENOSYS`. All three handler
   modes implemented: path translation (Mode 1), result-register forging (`getcwd`/
   `readlinkat` reverse — Mode 2), EPERM→0 success forging (`fchmodat`/`fchownat` fake_id0
   parity — Mode 3). Device-measured resume contract: **saved PC = SVC+4, no pc adjustment**
   (kernel 6.6.118; the classic `pc += 4` skip corrupts control flow — evidence §4.1).
   `symlinkat` translates linkpath only (target verbatim — PLT parity).
3. Install per-Bun-child, not globally: seccomp filters are inherited across fork/exec, so the
   trap must attach at the Bun process (and its children) only; overhead stays on trapped
   syscalls. **Done (TASK-058/059)** — install happens in the preload constructor (per-process,
   inherited down the tree — correct for the Bun class which spawns children from the trapped
   process); the router flip (TASK-059) makes it automatic for the Bun class, the env gate
   keeps every other process opt-in.
4. ~~Retire the `static_proot` forced fallback for the Bun class~~ **Done (TASK-059)** —
   the forced `EXEC_KIND_STATIC_ELF` block is removed (`vfs_exec_syscall.c:78–86`); opencode
   is ET_EXEC **with PT_INTERP** (device-verified) → natural `EXEC_KIND_DYNAMIC_ELF` →
   native loader branch (`branch=loader` trace witnessed). The `static_proot` branch itself
   is retained for genuinely static ELFs (kill-switch preserved).

**Exit criteria (status):** `opencode --version` native (loader-direct, no `lib_proot.so`
child) RC=0 with zero `EEXIST` split-brain traces — **met (TASK-058 Probe B; TASK-059 Probe A
via the router, auto-enabled)**; `opencode serve` native — **met (TASK-059 Probe B: LISTEN
externally verified, `Seccomp: 2` in the server process, clean kill; the HTTP-response leg is
blocked by a device-environment TCP-loopback blackhole — Tailscale netd policy routing,
TASK-059 evidence §6.2 — not ALW)**; `ALW_EXEC_TRACE` shows `branch=loader`/`direct` for
the Bun class — **met (TASK-059)**; glibc-resolver bypass either trapped or documented as
AsyncDns-permanent (AsyncDns workaround in place, §8); re-test chroot-ng only after an
upstream `ul_exec` fix (separate track).

### Phase 3 — FEX x86_64 on LD_FAST

**Spike executed (TASK-060, 2026-12-09): verdict BLOCKED-ABSENT** — no FEX/box64 overlay
version and no x86_64 rootfs installed on the device (`files/overlays/{fex,box64}/` empty;
no interpreter binary under `files/`); repo-side machinery (install pipeline, overlay
store, guest paths, FEX env, Driver Store tab) fully present but the UI has no emulator
install action wired. Preparation checklist + ready-to-run probe plan:
`docs/tasks/TASK-060/evidence/task-060-phase3-fex-spike-2026-12-09.md`.

**Probe executed (TASK-061, 2026-12-09): verdict BLOCKED** — real FEX build (PPA
`fex-emu-armv8.0` 2612, glibc aarch64 PIE, sha256 `16bb7671…16a7cfa`) staged to temp
`files/t061/` and run loader-direct under LD_FAST (NO_PROOT throughout; original 2412
tarball proven nonexistent upstream — URL 404, FEX publishes no binary assets; user
re-approved the PPA substitute). **What works:** FEX binaries load + execute natively
(`FEXServer --version` → "FEX-Emu (2612)" RC=0); the exec router classifies + routes the
FEXServer spawn correctly (`kind=1 branch=loader` trace) once FEX's bin dir is on PATH
(FEX spawns it via PATH lookup); client-server socket wiring works when the server lives.
**Blockers (all FEX-side or repo-side; LD_FAST machinery exonerated — no product code
changes):** B1 FEXServer 2612 does not stay alive under the run-as/loader harness (silent
RC=0/255 exits; `--persistent` unreliable — 6/6 supervisor retries died, and it dies
**without LD_PRELOAD too** → not LD_FAST) → client auto-spawn+connect races → RC=255.
B2 executing x86_64 code → **SIGILL** in the FEX client 2/2 repro, seccomp-independent
(trap off reproduces; trap never delivers SIGILL) → JIT/CPU-feature level on Snapdragon
8s Gen 4 / kernel 6.6.118, needs FEX-side debugging. B3 repo names the interpreter
`FEXInterpreter` but current FEX releases name it **`FEX`** (target built from
`FEXInterpreter.cpp`; `EmulatorManager.kt:123` scan + `ProotRunner.kt:275` guest path would
fail on a real install) — plus the co-located-FEXServer-on-PATH requirement. Evidence:
`docs/tasks/TASK-061/evidence/task-061-phase3-fex-probe-2026-12-09.md`. Items 1–4 below
remain unimplemented (implementation task follows B1/B2/B3 resolution).

1. Add `e_machine == EM_X86_64` detection to `inspect_executable` (`vfs_exec_syscall.c:47–77`).
2. Route x86_64 ELFs to the FEX interpreter (`/opt/overlays/fex/active/bin/FEX` — current
   release name; legacy `FEXInterpreter` see TASK-061 B3, overlay binds mirroring
   `ProotRunner.kt:254–286`) with `FEX_ROOTFS`/`FEX_THUNKHOSTPATH`/`FEX_THUNKGUESTPATH`
   env (`EnvironmentGenerator.kt:207–222`) passed through `build_env_for_exec`; FEX 2612
   additionally needs co-located `FEXServer` discoverable on PATH (TASK-061 §5.2).
3. box64 parity row (optional; `BOX64_*` env already generated).
4. `uname`/`personality`/auxv translation for x86_64 guests (§12.6): PRoot intercepts `uname`
   (exit-stop; `exit.c` utsname handling) and its `kompat` extension covers the cross-arch
   surface; LD_FAST has no hook — correct natively (aarch64 == aarch64), but FEX-routed x86_64
   guests will report the host arch unless translated.

**Exit criteria:** an x86_64 test binary runs inside an LD_FAST session with translated FS/net
views; PRoot `-q` path remains untouched for `PROOT` profiles.

### Deprecation gate

When Phases 1–3 land and the on-device probe matrix is green, flip the default profile backend
survey: `LD_FAST` for all profiles; PRoot retained (not removed) for `ExecutionBackend.PROOT`
profiles, the Bun/native-fallback kill switch, and x86_64 until Phase 3 ships. Removal of
`lib_proot.so` packaging is a separate, later decision.

---

## 11. References

- `docs/tasks/TASK-055/evidence/spike-log.md` — chroot-ng feasibility spike (verdict NO-GO).
- `docs/tasks/TASK-055/evidence/opencode-native-ldfast-probe-2026-12-08.md` — split-brain
  mechanism proof + hybrid SIGSYS follow-up note.
- `docs/tasks/TASK-058/evidence/task-058-phase2-seccomp-trap-2026-12-09.md` — Phase 2
  implementation: host mechanism test, device PC-semantics discovery (saved PC = SVC+4),
  Probe A/B A/B results, parity findings.
- `docs/tasks/TASK-059/evidence/task-059-phase2b-router-autoenable-2026-12-09.md` — Phase 2b:
  router auto-enable + forced-fallback retirement, `opencode serve` LISTEN proof, device
  TCP-loopback blackhole finding (Tailscale netd policy routing).
- `docs/tasks/TASK-060/evidence/task-060-phase3-fex-spike-2026-12-09.md` — Phase 3 spike:
  FEX overlay/rootfs absence on device (BLOCKED-ABSENT), preparation checklist, probe plan.
- `docs/tasks/TASK-061/evidence/task-061-phase3-fex-probe-2026-12-09.md` — Phase 3 probe
  (real FEX 2612 PPA build): BLOCKED — FEXServer lifecycle + SIGILL-JIT blockers (FEX-side),
  `FEXInterpreter`→`FEX` naming gap (repo-side); LD_FAST router/trap exonerated.
- `docs/tasks/TASK-041/` — LD_FAST origin (benchmarks, PTY, exec router).
- `docs/tasks/TASK-043/` — memfd/`F_GET_SEALS` Firefox root cause.
- `docs/tasks/TASK-048/` — termux-va bridge + global LD_PRELOAD shim.
- `docs/tasks/TASK-049/` — AHB zero-copy pool (phases 1–3, candidate B landed).
- `docs/tasks/TASK-050/` — AC-01 pacman chroot, AC-02 job control, AC-04 kitty CWD.
- `docs/tasks/TASK-054/` — PCI overlay, black-screen mount overflow, LD_FAST app routing.
- `docs/tasks/TASK-056/evidence/proot-binary-audit.md` — **Addendum A**: vendored `lib_proot.so`
  provenance (sha256, build recipe, DWARF facts) + fully decoded intercept tables + upstream
  cross-references + LD_FAST hook verification greps.
- `docs/architecture/PROOT-RUNTIME-DESIGN.md`, `docs/architecture/ARCHITECTURE.md` — backend context.
- Audit snapshot: `git rev-parse HEAD` at authoring time recorded in
  `docs/tasks/TASK-056/evidence/audit-sources.md`.

---

## 12. Addendum A — Vendored PRoot binary intercept-set audit (2026-12-09)

This addendum answers: *what syscalls does the shipped `lib_proot.so` actually intercept?* —
extracted from the binary itself (not from assumptions about upstream), compared 1-to-1 against
§4–§8, and folded into the §10 roadmap with explicit priorities.

### 12.1 There is no PRoot C source in this repo — provenance of `lib_proot.so`

**The repository contains no PRoot C sources.** Grep-verified: no `enter.c`, `exit.c`,
`sysnums*.h`/`sysnums.list`, `fake_id0/`, `link2symlink/`, `portmap/`, or `kompat/` trees exist
anywhere in-repo; the only PRoot code present is ALW's own `vfs_*.c` (LD_FAST), `libalw_vfs.c`,
`android_dri.c`, and evidence files. `docs/tasks/TASK-037/TASK.md:35–38` states the same. The
authoritative artifact is the **prebuilt, unstripped** binary:

| Fact | Value |
|---|---|
| Path | `core/proot/src/main/jniLibs/arm64-v8a/lib_proot.so` |
| sha256 | `b5d6c467adfa17fcc0f0b5da2b79a698bac0a7ec89f4ebe39cc5c67cd21dd45f` |
| Upstream base | `proot-me/proot` **v5.4.0 @ `bd5a5f6`** (build recipe: `core/proot/native/android_dri/README.md`) |
| In-repo deltas | exactly two patches: `docs/tasks/TASK-023/evidence/proot-android16-sigsys.patch` (`src/tracee/event.c` SIGSYS suppression) and `docs/tasks/TASK-024/evidence/proot-android-dri.patch` (adds `src/extension/android_dri/android_dri.c`). **Neither patch touches any `filtered_sysnums`/`proot_sysnums` table** (grep-verified: 0 hits each) |
| DWARF | 38 compile units; `comp_dir …/scratch/proot-build/src`; NDK r27 clang 18.0.4. CU list confirms the source tree: `cli/`, `execve/`, `path/`, `syscall/`, `tracee/`, `ptrace/`, `extension/{extension,kompat,kompat/fake_id0,link2symlink,portmap,portmap/map,android_dri}` |

**Extraction method:** DWARF dump (`readelf --debug-dump=info`) located every
`FilteredSysnum filtered_sysnums[]` symbol with its `decl_file`/`decl_line`; the `{PR_* value,
flags}` pairs were decoded from the binary's data sections; `sysnums_arm64` was decoded from
`syscall/sysnum.c:3`; PR_* names were recovered from the DWARF enum (generated from
`syscall/sysnums.list` per upstream `sysnum.h` — the enum values are dense *internal
identifiers*, not arch syscall numbers). Semantics were cross-referenced against upstream sources
fetched at the pinned commit (`seccomp.c`, `enter.c`, `exit.c`, `fake_id0.c`, `link2symlink.c` @
`bd5a5f6`) and against `enter.c` @ master. Full decoded listings:
`docs/tasks/TASK-056/evidence/proot-binary-audit.md`.

**Dual-mode semantics:** ALW sets `PROOT_NO_SECCOMP=1` (`ProotRunner.kt:388`; the Zygote
`RET_TRAP` conflict forces it on Android 15+, `CorePinningContributor.kt:12–15`) → every syscall
ptrace-stops and `enter.c`/`exit.c` + extension events apply. The decoded tables are therefore
(а) what seccomp-accelerated mode would `RET_TRACE` (BPF: per-arch `RET_TRACE` for table
syscalls → `RET_ALLOW` otherwise → `RET_KILL` other archs, per upstream `seccomp.c`) and
(b) each component's *declared* intercept set. Flags: `0x1` = `FILTER_SYSEXIT` (exit-stop too),
`0x0` = entry-only.

### 12.2 Decoded intercept tables (summary)

| Component | Upstream decl (@ `bd5a5f6`) | Entries | Enabled in ALW? | Role |
|---|---|---|---|---|
| `proot_sysnums` | `syscall/seccomp.c:331` | **85 syscalls** + `PR_void` terminator (86 array entries); 21 exit-stop (`FILTER_SYSEXIT`) entries: accept/accept4/brk/chdir/execve/fchdir/getcwd/getpeername/getsockname/prlimit64/ptrace/readlink/readlinkat/rename/renameat/renameat2/setrlimit/socketcall/uname/wait4/waitpid | always (core) | the path/fd/pid/sock translation set |
| `fake_id0` | `extension/fake_id0/fake_id0.c:65` | **66** + terminator (contains one duplicated `PR_fstat` — upstream source bug, harmless); all exit-stop | always via `-0` (`ProotRunner.kt:63`) | uid/gid emulation + EPERM-override + stat-owner spoof (§12.4) |
| `kompat` | `extension/kompat/kompat.c:975` | **34** + terminator | **NO** — no CLI option in `ProotRunner.buildLaunchCommand` | cross-arch compat surface (socket/socketpair/epoll/eventfd/timerfd/signalfd/pipe2/dup3/fcntl/futex/execve/uname/sethostname/setdomainname + `*at` family); inert |
| `portmap` | `extension/portmap/portmap.c:468` | **4** + terminator (bind/connect/listen/socketcall) | **NO** | TCP port-forwarding; inert |
| `link2symlink` | `extension/link2symlink/link2symlink.c` (INITIALIZATION) | **15** + terminator | **YES by default** (`storage.enableSymlink2File`, default `true` per `StackProfile.kt:152`; `ProotRunner.kt:65–68` "soft symlink emulation on non-POSIX shared storage") | hardlink→symlink-chain conversion (§12.5) |
| `android_dri` | TASK-024 patch (new file) | registers **no** `filtered_sysnums` | YES via `ALW_ANDROID_DRI=1` (`ProotRunner.kt:389–391`) | event-driven only (HOST_PATH/TRANSLATED_PATH + openat→dma_heap rewrite + stat spoof + DRM ioctl emulation) |
| `sysnums_arm64` | `syscall/sysnum.c:3` | **292** entries (host nr 0–291 → `PR_*`; 29 `PR_void` slots) | always | host-nr→PR_* map. Verified anchors: 8=getxattr, 27=inotify_add_watch, 34=mkdirat, 40=mount, 43=statfs, 45=truncate, 48=faccessat, 51=chroot, 56=openat, 61=getdents64, 88=utimensat, 276=renameat2, 291=statx |
| `PR_*` enum | `syscall/sysnum.h` via `sysnums.list` | **435** (`PR_void=0` … `PR_NB_SYSNUM=434`; `PR_statx=432`, `PR_utimensat_time64=433`) | — | internal identifiers. **No** `PR_openat2`/`PR_clone3`/`PR_close_range`/`PR_memfd_create`/`PR_getrandom`/`PR_rseq`/`PR_pidfd_*`/`PR_copy_file_range`/`PR_fchmodat2`. Upstream drift: master's `enter.c` has since gained a `PR_fchmodat2` case, but **still no `openat2`/`getdents64`/`sendto` case** (fetched + grepped) — the vendored gaps are not mere fork lag |

Full 86/67/35/5/16-entry listings, the arm64 map, and all extraction artifacts:
[evidence/proot-binary-audit.md](../tasks/TASK-056/evidence/proot-binary-audit.md).

### 12.3 1-to-1 mapping vs §4–§8 (corrections applied in place)

| Matrix row | Decoded PRoot truth | Disposition |
|---|---|---|
| §4 `openat2` | **Missing** — absent from every table; arm64 nr 437 outside the 0–291 map; no `enter.c` case; upstream master agrees | row corrected (was `Full`) |
| §4 `getdents64` | **Mapped, not intercepted** — nr 61 → `PR_getdents64` in `sysnums_arm64`, but absent from `proot_sysnums` + no `enter.c` case; dirent names are basenames → nothing to translate | row corrected (was `Full`) |
| §4 `truncate`/`ftruncate` | `truncate`/`truncate64` intercepted (`enter.c` SYSARG_1); `ftruncate` deliberately not (fd-based) | row corrected (nuance added) |
| §6 `capset` | `fake_id0` EPERM→success under `-0` | row corrected (was `Partial`) |
| §6 `mount`/`pivot_root`/`umount2` | `enter.c` translates the path args, but Android app-domain seccomp blocks the syscalls → moot | row refined |
| §6 set* family | `fake_id0` fully emulates in userland (syscalls replaced, results forged); `setfsuid`/`setfsgid`/`setgroups` deltas | row refined; deltas → §12.4 |
| §7 AF_UNIX `sendto` | `bind`/`connect` sockaddr translated (+`socketcall` mux); **`sendto`/`sendmsg` sockaddr NOT translated** — no `enter.c` case, absent from every table | row corrected (was `Full`) |
| §7 `getsockname`/`getpeername` | confirmed: exit-stop `FILTER_SYSEXIT` + `enter.c` cases (returned `sockaddr_un` translation) | row `Full` confirmed |
| §4 `statfs`/`statvfs` | confirmed: `statfs`/`statfs64` in `proot_sysnums` + `enter.c` SYSARG_1 | row `Full` confirmed |
| §4 `utimensat` | confirmed: `utimensat`/`utimensat_time64` in `proot_sysnums` + `enter.c` dirfd case (time64 variant correctly unmapped on arm64) | row `Full` confirmed; legacy family → §12.4 |
| §4 stat-family owner spoof | confirmed: `fake_id0` spoofs `st_uid`/`st_gid` (== real uid → emulated id) across the whole stat family | LD_FAST parity (`vfs_fs_stat.c:644–676`, statx `:860–866`) |
| §4 `renameat2` | confirmed: `proot_sysnums` + `enter.c` (2 dirfd paths) + arm64 nr 276 mapped | row `Full` confirmed |
| §4 `faccessat2` | in `proot_sysnums` + `enter.c` dirfd case, **but** arm64 does not map nr 439 (outside 0–291) → unmapped under PRoot on aarch64; Android seccomp blocks 439 anyway (SIGSYS, suppressed under PRoot by the TASK-023 `event.c` patch). LD_FAST's 439→48 remap keeping `AT_EACCESS` (`vfs_exec_syscall.c:766–781`) is the better behavior | see §12.4 row 5 |

### 12.4 New rows — decoded-audit additions (with explicit priorities)

Priority legend: **P1** = Phase 1 PLT hook; **P2** = Phase 2 SIGSYS trap (raw-inline-svc
class) — **P2 trap set landed 2026-12-09 (TASK-058, `vfs_seccomp.c`, env-gated
`ALW_LD_FAST_SECCOMP=1`)**; rows below note which P2 items are now covered;
**none** = parity confirmed / no action; **non-goal** = document, no code.

| # | Syscall(s) | PRoot (decoded) | LD_FAST status (source) | Real-world impact | Priority |
|---|---|---|---|---|---|
| 1 | `*xattr` family — `getxattr`/`lgetxattr`/`listxattr`/`llistxattr`/`setxattr`/`lsetxattr`/`removexattr`/`lremovexattr` (arm64 nr 5–16 path variants) | Full — all 8 in `proot_sysnums` + `enter.c` path translation; `fake_id0` adds `setxattr`/`lsetxattr`/`fsetxattr` EPERM→0. `f*` variants excluded from `proot_sysnums` by design (fd-based — no path arg) | **Covered** — same 8 hooks: `vfs_fs_stat.c:913` (listxattr), `:919` (llistxattr), `:925` (getxattr), `:931` (lgetxattr), `:937` (setxattr), `:943` (lsetxattr), `:949` (removexattr), `:955` (lremovexattr); no `f*` hooks — consistent with PRoot's design | pacman/bsdtar xattr preservation; SELinux strips most namespaces on Android anyway | **none** (parity). Optional P1 `fsetxattr` EPERM-override only if an xattr-setting workflow appears |
| 2 | `inotify_add_watch` (arm64 nr 27) | Full — `proot_sysnums` + `enter.c` path translation incl. `IN_DONT_FOLLOW` handling | **Covered** (TASK-057) — `vfs_fs_stat.c:1169–1184`: `IN_DONT_FOLLOW` → `translate_path`, else `translate_path_follow` (openat O_NOFOLLOW parity); `inotify_init`/`inotify_init1`/`inotify_rm_watch` need no translation (fd-based) | Node.js/Bun `fs.watch`, file managers, config reloaders: guest-absolute path → `ENOENT` on host or wrong watch target | **none** (closed 2026-12-09) — on-device: app-domain seccomp does **not** block nr 27; watch on guest path fired on the translated file (probe T2a–T2c) |
| 3 | `openat2` (generic nr 437) | **Missing** (see §12.3) — guest callers see host paths even under PRoot | Covered PLT — `vfs_fs_stat.c:352–377` + `syscall()` variant `vfs_exec_syscall.c:740–749`; **raw callers: TASK-058 trap** (`vfs_seccomp.c` — `open_how.flags` O_NOFOLLOW parity, `how` struct unmutated) | Rust `std`/`libc` `openat2` users; Bun-class raw `svc` bypass | **Done (TASK-058)** — nr 437 in the trap set; kernel acceptance verified on-device (Probe A T2a) |
| 4 | `renameat2` (arm64 nr 276) | Full — `proot_sysnums` + `enter.c` (2 dirfd paths) | Covered — `vfs_fs_stat.c:1268–1299` + `libalw_vfs.c:606` (FUSE path); **raw callers: TASK-058 trap** (both paths + flags) | Atomic-rename workflows (pacman, editors) | **none** (PLT parity); nr 276 in the TASK-058 trap set for raw callers (verified on-device) |
| 5 | `faccessat2` | In `proot_sysnums` + `enter.c`, but arm64 does not map nr 439 → unmapped under PRoot on aarch64; Android seccomp blocks 439 (SIGSYS; TASK-023 patch suppresses under PRoot) | Covered — hook + **439→48 remap keeping `AT_EACCESS`** (`vfs_exec_syscall.c:766–781`; comment: "aarch64 has no faccessat2 syscall (439); Android seccomp blocks it"); **raw callers: TASK-058 trap applies the same 439→48 remap** | gfxtest-class `faccessat` pre-checks (TASK-054 round 3) | **none** — LD_FAST remap is strictly better than PRoot's unmapped path; raw 439 callers were SIGSYS→ENOSYS before TASK-058, now translated+remapped in the trap handler (Probe A T11a) |
| 6 | `statfs`/`statfs64` (arm64 nr 43) | Full — `proot_sysnums` + `enter.c` SYSARG_1 | Covered — `vfs_fs_stat.c:717–788` (`statfs_translated`), `:782`/`:786`, statvfs conversion `:755–780`; **raw callers: TASK-058 trap** | `df -h`, fastfetch, pacman space checks (TASK-042 erofs fix) | **none** (PLT parity); nr 43 in the TASK-058 trap set for raw callers (verified on-device) |
| 7 | `utimensat` (arm64 nr 88) | Full — `proot_sysnums` (`utimensat` + `utimensat_time64`; time64 correctly unmapped on arm64) + `enter.c` dirfd case | Covered — `vfs_fs_stat.c:903–911`; **raw callers: TASK-058 trap** (AT_SYMLINK_NOFOLLOW parity) | `touch`, tar extract, package mtimes | **none** (PLT parity); nr 88 in the TASK-058 trap set for raw callers (verified on-device) |
| 8 | legacy `utime`/`utimes`/`futimesat` | Full — all three in `proot_sysnums` + `enter.c` cases; **but arm64 maps no host nr to them** (the generic table has no such syscalls — they are x86/legacy-arch numbers, relevant to `-q` x86_64 guests) | Missing — no hooks; **harmless on aarch64**: glibc converts `utime`/`utimes` to `utimensat` (hooked) before the syscall layer | Old prebuilt binaries on emulated x86_64 guests only | **non-goal on aarch64**; revisit under Phase 3 (FEX) if x86_64 guests need it |
| 9 | `creat` | Full — `proot_sysnums` + `enter.c` case (open-flags → SYMLINK-type handling) | Missing — no hook; glibc ≥ 2.26 implements `creat()` via `openat` (hooked) → only binaries importing `creat` directly are affected | Old prebuilt binaries calling `creat(2)` directly | **P1** thin hook (low value, cheap) or document |
| 10 | `name_to_handle_at` | Full — `proot_sysnums` + `enter.c` (dirfd+flags case) | Missing — no hook | Rare: backup/handle-based APIs | **non-goal** / document; revisit if a guest app needs it |
| 11 | `getgroups`/`getgroups32` | Intercepted but **pass-through** — `fake_id0.c` enter handler is `/* TODO */`, no exit emulation → real host group list returned | Missing — no hook → same pass-through | `id -G`, group-aware scripts see Android app groups — **identical under both backends** | **non-goal** (parity with PRoot). Optional P1 fake-`{0}` hook for consistency with the getuid-0 fake — but PRoot doesn't do it either |
| 12 | `setgroups`/`setgroups32` | EPERM→success override (`fake_id0` exit handler, `euid==0`) | **Covered** (TASK-057) — no-op success `vfs_net_dns.c:1122` | Group-clearing scripts, fakeroot-class tooling | **none** (closed 2026-12-09; on-device rc=0) |
| 13 | `setfsuid`/`setfsgid` (+32) | Fully emulated (`fake_id0` SETFSXID macros) | **Covered** (TASK-057) — no-op success `vfs_net_dns.c:1123–1124` (glibc prototypes: both `int`-returning) | Very low (rare callers) | **none** (closed 2026-12-09; on-device rc=0) |
| 14 | `sethostname`/`setdomainname` | EPERM→success override (`fake_id0`) | Missing — no hook → Android blocks (SIGSYS→ENOSYS / EPERM) | Very low — no supported guest app sets the hostname | **non-goal** / document (cheap no-op hook if container-ish tooling appears) |
| 15 | `mknod`/`mknodat` | EPERM→success override (`fake_id0`) — note: forces success *without creating the node* | Missing — no hook → Android seccomp blocks (SIGSYS→ENOSYS — honest failure) | Very low — device-node creation (udev-class scripts) | **non-goal** / document |
| 16 | chmod/chown family (`chmod`/`fchmod`/`fchmodat`/`chown`/`fchown`/`lchown`/`fchownat` +32) | `enter.c` path translation + `fake_id0`: uid-swap trick + EPERM→success + **HOST_PATH rwx override** during path translation (simulates CAP_DAC_OVERRIDE; original mode restored via talloc destructor — transient permission widening on real files) | Covered — hooks translate + **EPERM/EACCES→success** (`vfs_fs_stat.c:961–1018`) — mirrors fake_id0's EPERM semantics; **no rwx override** (not needed: rootfs is app-owned) | pacman/tar ownership+mode operations during unpack | **none** for the EPERM-override half (parity). The rwx override is an intentional PRoot-only divergence → **non-goal** |
| 17 | `execve` (fake_id0 aspect) | `fake_id0` adjusts `AT_UID`/`AT_EUID`/`AT_GID`/`AT_EGID` auxv + promotes euid/egid on setuid/setgid-bit binaries (SYSCALL_EXIT_START) | No auxv patching — guest processes see the real Android `AT_UID` | Very low — few `AT_UID` consumers; path translation is handled by the exec router (row §5) | **non-goal** / document |
| 18 | `chroot` (fake_id0 aspect) | Forces success **only when the new root == current rootfs** (`compare_paths`) | Covered (semantic no-op, §4 row) — parity | pacman/libalpm scriptlets (TASK-050 AC-01) | **none** |
| 19 | AF_UNIX `bind`/`connect`/`sendto` | `bind`/`connect` sockaddr translated (+`socketcall` mux); `sendto`/`sendmsg` sockaddr **not** translated (§12.3) | Covered superset — `bind`/`connect` (`vfs_net_dns.c:78–93`, `:216–218`) + `sendto` (`:220–223`) + `sendmsg` SCM_CREDENTIALS (`:933–958`) | UDS sockets (wayland, dbus, PulseAudio, alw-host/alw-ahb) | **none** — LD_FAST is a superset here; PRoot's `sendto` gap becomes moot when LD_FAST replaces it (deprecation note) |

### 12.5 `link2symlink` internals (enabled by default — what it actually does)

Decoded table (15 syscalls, all exit-stop) + upstream source @ `bd5a5f6`:

- `link`/`linkat` → **converted to `symlink`**: the original file's content is renamed to
  `.l2s.<name>.NNNN.0002`; the original path becomes a symlink chain
  `.l2s.<name>.NNNN` → final; the syscall is rewritten to `symlink()`. Multiple hardlinks to the
  same file share one intermediate, with a reference count encoded in the `.0001` suffix.
- 9 stat-family syscalls (`fstat`/`fstat64`/`fstatat64`/`lstat`/`lstat64`/`newfstatat`/`stat`/
  `statx`/`stat64`): exit-side — when the path resolves through an `.l2s` chain, the stat buffer
  is replaced with `lstat(final)` and `st_nlink` is **spoofed to the encoded refcount** → the
  guest sees a regular file with the correct link count.
- `unlink`/`unlinkat`/`rename`(newpath)/`renameat`(newpath): `decrement_link_count` — refcount
  bookkeeping; the last link removes intermediate + final.
- `TRANSLATED_PATH` event resolves `.l2s` chains back to real paths.

**Consequence:** under PRoot + `--link2symlink` (ALW default), *every* guest `link()` becomes a
symlink chain — even on the f2fs rootfs where native hardlinks work.

**LD_FAST:** no equivalent — `vfs_fs_stat.c:886–901` `link`/`linkat` hooks translate paths only;
`libalw_vfs.c` (TASK-037 FUSE engine) has **no** `link`/`linkat` hooks (grep-verified). On the
f2fs rootfs, native hardlinks work → **no gap for the default workflow**; the gap exists only for
hardlink creation onto FUSE/sdcard-class storage (FUSE returns EPERM/ENOTSUP).

**Priority: P1 decision — document non-goal for the rootfs**; extend the TASK-037 engine
(`link`/`linkat` + `st_nlink` handling) only if shared-storage hardlink workflows (e.g. package
extraction onto `/sdcard`) actually appear. **Not a Phase 2 trap item** — it is a
storage-compatibility feature, not a correctness feature on f2fs, and no raw-svc `link()` by the
Bun class has been observed.

### 12.6 Notes & intentional divergences (non-goals)

- **Legacy/moot intercepts:** `proot_sysnums` carries `acct`, `uselib`, `swapoff`/`swapon`,
  `pivot_root`, `umount`/`umount2`, `mount` — Android app-domain seccomp blocks most of these
  anyway. PRoot: SIGSYS suppressed by the TASK-023 `event.c` patch; LD_FAST: SIGSYS→ENOSYS
  (`vfs_core.c:259–279`); since TASK-058 the same handler additionally dispatches the VFS
  `RET_TRAP` magic to `vfs_seccomp_dispatch` (env-gated). **Priority: non-goal / document.**
- **PRoot machinery syscalls:** `brk` (exit-stop, heap fixup), `ptrace`/`wait4`/`waitpid` (vpid
  translation), `getcwd`/`chdir`/`fchdir` (exit buffer/reverse translation), `execve` (loader
  choreography) are intercepted for PRoot's own bookkeeping. LD_FAST needs no hooks: shared pid
  space (no `CLONE_NEWPID`; `unshare`/`setns` fake-success at `vfs_net_dns.c:851–860`), no heap
  semantics, `chdir`/`getcwd` hooked, `execve` routed. **By design — no action.**
- **`uname`:** PRoot exit-stop intercept (`exit.c` includes `sys/utsname.h` — arch/release
  normalization, relevant to `-q` emulation); LD_FAST has no hook → native aarch64 view (correct
  natively). **Phase 3 note:** FEX-routed x86_64 guests will need `uname`/`personality`/auxv
  translation (§10 Phase 3 item 4).
- **`prctl`:** PRoot intercepts `PR_SET_DUMPABLE` (→void); LD_FAST's prctl hook fakes
  `PR_SET_SECCOMP` success + passes other options through (`vfs_net_dns.c:862–876`). Practical
  parity.
- **`setrlimit`/`prlimit64`:** PRoot exit-stop intercepts (`syscall/rlimit.c`; semantics not
  fully audited — limit normalization); LD_FAST passes through; no guest failures reported →
  **document**.
- **`socketcall`:** PRoot intercept (x86-style socket multiplexer; inert on arm64); also listed
  by `portmap` (not enabled).
- **`kompat` (34) + `portmap` (4):** compiled into the binary but **not enabled** by
  `ProotRunner.buildLaunchCommand` (no corresponding CLI options) → inert in ALW. Documented for
  completeness; their intercept sets must not be mistaken for active behavior.
- **Upstream drift / rebase trigger:** the vendored binary is `bd5a5f6` (v5.4.0). Upstream master
  has since added `PR_fchmodat2` handling (master `enter.c`), but still no `openat2`/
  `getdents64`/`sendto` case. Any future rebase of `lib_proot.so` must re-run this audit
  (§12.1 method) before the matrix is trusted again.
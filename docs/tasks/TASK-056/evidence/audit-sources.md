# TASK-056 evidence — audit snapshot & source inventory

**Date:** 2026-12-09 · **Audited revision:** `ee3bf6b9e6b318579331caeefc2378ee6350c579`
(`ee3bf6b` "TASK-054 round 6: LD_FAST app routing + dangling Vulkan ICD fix") ·
**Branch:** `main` · **Method:** host-side read-only audit (grep + file reads); **no device
probes**, no source modifications.

## Host-state notes

- `/tmp/chroot-ng-spike` **absent on this host** (verified `ls` → ABSENT). All chroot-ng facts in
  the matrix are sourced from `docs/tasks/TASK-055/evidence/spike-log.md` and
  `docs/tasks/TASK-055/evidence/opencode-native-ldfast-probe-2026-12-08.md`.
- `libnosandbox.c` is not a standalone repo file — it is the `LIBNOSANDBOX_C` string constant in
  `core/proot/src/main/java/com/alw/workstation/core/proot/shim/RiceShimGenerator.kt:390–453`,
  materialized to `/etc/alw/libnosandbox.c` and compiled in-guest by `20-alw-nosandbox.sh`
  (`RiceShimGenerator.kt:368–377`).
- Gap confirmations (grep-verified, zero matches across `vfs_*.c` + `libalw_vfs.c`):
  no `truncate`/`ftruncate` hook, no direct `getdents64` hook, no `fork`/`clone` hook, no
  `capset` hook, no `getsockname`/`getpeername` hook.

## Audited files (line ranges cited in the matrix)

| File | Key ranges cited |
|---|---|
| `core/proot/native/ld_fast/vfs_internal.h` | 55–61 (MAX_MOUNTS=64 + round-5 note), 76–99 (`raw_syscall6`/`svc #0`) |
| `core/proot/native/ld_fast/vfs_core.c` | 245–339 (SIGSYS handler + sigaction/signal/sigprocmask/pthread_sigmask), 342–560 (mount table: 408–409 runtime, 414–420 /dev/shm, 422–434 tmp/run/resolv/hosts/sys, 436–443 synthetic proc nodes, 445–474 /proc/bus/pci, 476–478 /dev/dri, 480–515 sys 226:128, 521–526 renderD128, 528–551 passthrough tail), 571–676 (translate/reverse-translate + alt spelling), 678–707 (/proc/self/exe) |
| `core/proot/native/ld_fast/vfs_fs_stat.c` | 16–174 (proc mount-table virtualization), 180–377 (open family + openat2), 422–478 (fcntl F_GET_SEALS/F_ADD_SEALS shm shim), 480–587 (stdio/dlopen/opendir/readdir/scandir), 644–715 (stat owner spoof + fstat), 717–874 (statfs/statvfs/newfstatat/statx), 876–1047 (symlink/link/utimensat/xattr/chmod/chown/stat family), 1050–1099 (access family), 1101–1138 (chroot no-op), 1140–1201 (readlink family/getcwd/chdir), 1203–1299 (mkdir/unlink/rmdir/rename family), 1235–1259 (shm_open), 1301–1445 (mk*temp family + legacy __xstat family) |
| `core/proot/native/ld_fast/vfs_exec_syscall.c` | 14–82 (`inspect_executable`, Bun basename check 68–76), 84–112 (ALW_EXEC_TRACE), 338–531 (`route_exec`: 344–364 self-exe redirect, 379–397 shebang, 399–418 usrmerge, 431–466 loader, 467–517 static_proot fallback), 533–709 (exec family + posix_spawn), 715–801 (`syscall()` whitelist) |
| `core/proot/native/ld_fast/vfs_net_dns.c` | 7–93 (UDS translate + bind, 108-byte guard 30–68), 95–223 (DNS redirect), 225–845 (getaddrinfo/gethostbyname custom resolver), 851–876 (unshare/setns/prctl), 881–961 (recvmsg/sendmsg SCM_RIGHTS/SCM_CREDENTIALS), 970–986 (SO_PEERCRED), 989–1042 (uid/gid fake root + getpwuid) |
| `core/proot/native/ld_fast/vfs_pty.c` | 66–85 (ioctl swallow list), 87–166 (termios), 168–240 (pgrp table + tcgetpgrp/tcsetpgrp), 246–322 (ttyname/isatty/setsid/grantpt/unlockpt) |
| `core/proot/native/ld_fast/vfs_dri.c` | 16–48 (dev fd tracking), 263–287 (dri fd), 496–649 (AHB pool client), 739–931 (`emulate_dri_ioctl`), 933–1003 (`ioctl` + TIOCGWINSZ/TIOCGPGRP/TIOCSPGRP), 1005–1055 (mmap), 1098–1145 (libdrm interposers) |
| `core/proot/native/alw_vfs/libalw_vfs.c` | 358–649 (symlinkat/symlink/readlinkat/fstatat/statx/openat/faccessat/unlinkat/renameat2 virtual symlink engine) |
| `core/proot/native/android_dri/android_dri.c` | 1–20 (PRoot extension header, TASK-024) |
| `core/proot/src/main/java/.../ProotRunner.kt` | 35–39, 63–72 (-0/--link2symlink/-r), 84–104 (pseudo+fakefs binds), 136–162 (KGSL + DRI/dma_heap binds), 181–205 (runtime dirs), 254–286 (-q FEX/box64), 317–338 (tva shim for isolated spawns), 386–395 (runner env) |
| `core/proot/src/main/java/.../LdFastRunner.kt` | 108–121 (termux-va env), 187–193 (preload build, nosandbox excluded), 195–212 (tva shim append), 214–250 (ld_fast env + loader args) |
| `core/proot/src/main/java/.../shim/RiceShimGenerator.kt` | 342–378 (20-alw-nosandbox.sh), 390–453 (LIBNOSANDBOX_C: prctl 425–435, unshare 437–452), 467–538 (Chromium/Electron wrappers, AsyncDns 512–525) |
| `core/proot/src/main/java/.../FuseSymlinkContributor.kt` | 1–70 (priority 55, ALW_VFS_DB/PREFIXES/LIB, /opt/alw/vfs bind) |
| `core/proot/src/main/java/.../SandboxIsolationContributor.kt` | 1–70 (MOZ_* env, /dev/shm bind) |
| `core/proot/src/main/java/.../CorePinningContributor.kt` | 1–20 (PROOT_NO_SECCOMP rationale) |
| `core/proot/src/main/java/.../provisioning/ArchProvisioningScriptBuilder.kt` | 692, 778 (`/etc/ld.so.preload` = libalw_shim.so + libalw_drm.so only — libalw_vfs.so NOT yet injected) |
| `core/session/src/main/java/.../EnvironmentGenerator.kt` | 207–222 (FEX_ROOTFS/thunks, BOX64_*) |
| `core/session/src/main/java/.../model/StackProfile.kt` | 152 (`enableSymlink2File` default true) |

## Cross-checks performed

- `grep -n "truncate\|getdents\|fork\|clone("` over `vfs_*.c` + `libalw_vfs.c` → no hook
  definitions (only a comment at `vfs_exec_syscall.c:345`).
- `grep -rn "ALW_VFS_LIB"` → single producer (`FuseSymlinkContributor.kt:57`), no consumer in
  main source → `libalw_vfs.so` preload injection confirmed **not yet wired** (matrix marks the
  FUSE-symlink row Partial).
- `grep -rn "libnosandbox"` → generated-source + `LdFastRunnerTest.kt:48` (preload must not
  contain it) + `LdFastRunner.kt:187–193` exclusion logic.
- TASK-055 evidence re-read in full; benchmark numbers quoted verbatim from `spike-log.md` §7.
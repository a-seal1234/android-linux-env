# TASK-056 Addendum A evidence — vendored `lib_proot.so` intercept-set audit

**Date:** 2026-12-09 · **Branch:** `main` · **Audited revision:** `ee3bf6b`
**Scope:** docs-only host audit of the prebuilt PRoot binary. No Kotlin/C/shell source modified,
no device probes, no APK operations. Companion to the matrix addendum:
[`docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md` §12](../../../architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md).

---

## 1. Binary provenance

| Fact | Value |
|---|---|
| Path | `core/proot/src/main/jniLibs/arm64-v8a/lib_proot.so` |
| sha256 | `b5d6c467adfa17fcc0f0b5da2b79a698bac0a7ec89f4ebe39cc5c67cd21dd45f` |
| Stripped? | No — full DWARF present (authoritative for this audit) |
| Upstream base | `proot-me/proot` v5.4.0 @ `bd5a5f6` (build recipe: `core/proot/native/android_dri/README.md`) |
| In-repo deltas | `docs/tasks/TASK-023/evidence/proot-android16-sigsys.patch` (`src/tracee/event.c` SIGSYS suppression); `docs/tasks/TASK-024/evidence/proot-android-dri.patch` (adds `src/extension/android_dri/android_dri.c`) |
| Toolchain (DWARF) | NDK r27 clang 18.0.4; `DW_AT_comp_dir` = `/home/seal/.gemini/antigravity/brain/fb6e5560-9265-43d8-88af-90a11df61137/scratch/proot-build/src` |
| Compile units | 38 — `cli/{cli,proot,note}.c`, `execve/{enter,exit,shebang,elf,ldso,auxv,aoxp}.c`, `path/{binding,glue,canon,path,proc,temp}.c`, `syscall/{seccomp,syscall,chain,enter,exit,sysnum,socket,heap,rlimit}.c`, `tracee/{tracee,mem,reg,event}.c`, `ptrace/{ptrace,wait}.c`, `extension/{extension,kompat,kompat/fake_id0,link2symlink,portmap,portmap/map,android_dri}.c` |

**No PRoot C source exists in this repo** (grep-verified: no `enter.c`/`exit.c`/`sysnums*.h`/
`sysnums.list`/`fake_id0/`/`link2symlink/`/`portmap/`/`kompat/` trees; `docs/tasks/TASK-037/TASK.md:35–38`
states the same). All PRoot-side facts below were extracted from the binary itself; upstream
sources were fetched **for semantics cross-reference only** (list in §6).

**Patch analysis:** neither in-repo patch touches any intercept table — `grep -c
"filtered_sysnums\|proot_sysnums"` returns **0** for both patch files. The TASK-023 patch edits
`src/tracee/event.c` (SIGSYS suppression); the TASK-024 patch adds a new extension file whose
`android_dri` component registers **no** `filtered_sysnums` (event-driven: HOST_PATH/
TRANSLATED_PATH + openat→dma_heap rewrite + stat spoof + DRM ioctl emulation; enabled via
`ALW_ANDROID_DRI=1`, `ProotRunner.kt:389–391`).

## 2. Extraction method

1. `readelf --debug-dump=info lib_proot.so` → DWARF dump; locate every symbol of type
   `FilteredSysnum[]` (`proot_sysnums`, per-extension `filtered_sysnums`) together with its
   `DW_AT_decl_file`/`DW_AT_decl_line` (table attribution) and its data-section offset/size.
2. Decode each array as pairs of 32-bit words `{PR_* value, flags}` from `.data.rel.ro`/`.rodata`;
   `flags`: `0x1` = `FILTER_SYSEXIT` (exit-stop too), `0x0` = entry-only (semantics per upstream
   `syscall/seccomp.c`: flags are passed as `SECCOMP_RET_TRACE + flag`).
3. Recover PR_* names from the DWARF enum (435 entries, `PR_void=0` … `PR_NB_SYSNUM=434`);
   upstream `syscall/sysnum.h` generates the enum from `syscall/sysnums.list` via `SYSNUM(item)`.
   **Enum values are dense internal identifiers, not arch syscall numbers.**
4. Decode `sysnums_arm64` (`syscall/sysnum.c:3`) — 292 entries, host nr 0–291 → PR_* (29
   `PR_void` slots); anchors verified against the generic arm64 syscall order.
5. Cross-check semantics against upstream sources @ `bd5a5f6` (and `enter.c` @ master for drift).
6. Analysis scripts lived in ephemeral host storage (`/tmp/opencode/proot_audit*.py`); the
   procedure above is sufficient to reproduce.

**Dual-mode note:** ALW sets `PROOT_NO_SECCOMP=1` (`ProotRunner.kt:388`; Zygote `RET_TRAP`
conflict per `CorePinningContributor.kt:12–15`) → every syscall ptrace-stops; `enter.c`/`exit.c`
+ extension events apply. The decoded tables = (a) the seccomp-accelerated `RET_TRACE` set
(BPF per upstream `seccomp.c`: per-arch RET_TRACE for table syscalls → RET_ALLOW otherwise →
RET_KILL other archs; `enable_syscall_filtering` merges `proot_sysnums` + extension lists) and
(b) each component's declared intercept set.

## 3. Decoded tables (full listings)

### 3.1 `proot_sysnums` — `syscall/seccomp.c:331` — 86 entries (85 syscalls + terminator)

Format: `[idx] <PR_* enum value> <name> flags`. 21 exit-stop entries marked `EXIT`.

```
[ 0]  11 accept        EXIT      [ 1]  12 accept4       EXIT
[ 2]  13 access               [ 3]  14 acct
[ 4]  24 bind                 [ 5]  26 brk           EXIT
[ 6]  30 chdir         EXIT     [ 7]  31 chmod
[ 8]  32 chown                [ 9]  33 chown32
[10]  34 chroot               [11]  42 connect
[12]  43 creat                [13]  58 execve        EXIT
[14]  61 faccessat            [15]  68 fchdir        EXIT
[16]  70 fchmodat             [17]  73 fchownat
[18]  86 fstatat64            [19]  94 futimesat
[20] 100 getcwd        EXIT     [21] 112 getpeername   EXIT
[22] 126 getsockname   EXIT     [23] 132 getxattr
[24] 136 inotify_add_watch     [25] 155 lchown
[26] 156 lchown32              [27] 157 lgetxattr
[28] 158 link                 [29] 159 linkat
[30] 161 listxattr            [31] 162 llistxattr
[32] 165 lremovexattr         [33] 167 lsetxattr
[34] 168 lstat                [35] 169 lstat64
[36] 174 mkdir                [37] 175 mkdirat
[38] 176 mknod                [39] 177 mknodat
[40] 183 mount                [41] 202 name_to_handle_at
[42] 204 newfstatat           [43] 208 oldlstat
[44] 210 oldstat              [45] 212 open
[46] 214 openat               [47] 223 pivot_root
[48] 226 prctl                [49] 229 prlimit64     EXIT
[50] 235 ptrace         EXIT   [51] 244 readlink      EXIT
[52] 245 readlinkat    EXIT    [53] 253 removexattr
[54] 254 rename        EXIT    [55] 255 renameat      EXIT
[56] 256 renameat2     EXIT    [57] 259 rmdir
[58] 318 setrlimit     EXIT    [59] 324 setxattr
[60] 341 socketcall    EXIT    [61] 345 stat
[62] 432 statx                 [63]  62 faccessat2
[64] 346 stat64               [65] 347 statfs
[66] 348 statfs64             [67] 351 swapoff
[68] 352 swapon               [69] 353 symlink
[70] 354 symlinkat            [71] 375 truncate
[72] 376 truncate64           [73] 381 umount
[74] 382 umount2              [75] 383 uname         EXIT
[76] 384 unlink               [77] 385 unlinkat
[78] 387 uselib               [79] 389 utime
[80] 390 utimensat            [81] 433 utimensat_time64
[82] 391 utimes               [83] 398 wait4         EXIT
[84] 400 waitpid       EXIT    [85]   0 PR_void (terminator)
```

**Absent from `proot_sysnums`:** `openat2`, `sendto`, `sendmsg`, `recvmsg`, `getsockopt`,
`getdents64`, `clone`, `unshare`, `ftruncate`, `listen`, `socket` (native; only the x86-style
`socketcall` mux is listed), `faccessat` is present but `faccessat2`'s arm64 mapping does not
exist (§3.6), `memfd_create`, `getrandom`, `rseq`, `close_range`, `pidfd_*`, `copy_file_range`,
`fchmodat2`.

### 3.2 `fake_id0.filtered_sysnums` — `extension/fake_id0/fake_id0.c:65` — 67 entries

All 66 real entries are exit-stop (`FILTER_SYSEXIT`); list contains one duplicated `PR_fstat`
(upstream source bug, harmless). Semantics (upstream source @ `bd5a5f6`): setuid-family fully
emulated in userland (enter handler replaces sysnum with `PR_void`, exit handler forges results
via SETXID/SETREXID/SETRESXID/SETFSXID macros); getuid-family results poked with emulated config
(`-0` → 0); EPERM→success override for `setdomainname`/`sethostname`/`setgroups`/`mknod`/
`capset`/`setxattr`/`lsetxattr`/`fsetxattr`/chmod-family/chown-family (chown also uses a
uid-swap trick at enter); stat-family owner spoof (`st_uid == getuid()` → emulated suid);
`chroot` success forced only when new root == current rootfs (`compare_paths`); `execve`
SYSCALL_EXIT_START adjusts AT_UID/AT_EUID/AT_GID/AT_EGID auxv + setuid/setgid-bit promotion;
HOST_PATH event temporarily chmods paths rwx (CAP_DAC_OVERRIDE simulation, restored via talloc
destructor); **`getgroups`/`getgroups32` enter handler is `/* TODO */` → pure pass-through**.

```
capset, chmod, chown, chown32, chroot, execve, fchmod, fchmodat, fchown, fchown32,
fchownat, fstat, fstat (dup), fstat64, fstatat64, getegid, getegid32, geteuid, geteuid32,
getgid, getgid32, getgroups, getgroups32, getresgid, getresgid32, getresuid, getresuid32,
getuid, getuid32, lchown, lchown32, lstat, lstat64, mknod, mknodat, newfstatat, oldlstat,
oldstat, setfsgid, setfsgid32, setfsuid, setfsuid32, setgid, setgid32, setgroups,
setgroups32, setregid, setregid32, setreuid, setreuid32, setresgid, setresgid32, setresuid,
setresuid32, setuid, setuid32, setxattr, setdomainname, sethostname, lsetxattr, fsetxattr,
stat, statx, stat64, statfs, statfs64   (+ PR_void terminator)
```

### 3.3 `kompat.filtered_sysnums` — `extension/kompat/kompat.c:975` — 35 entries — NOT ENABLED

No corresponding CLI option exists in `ProotRunner.buildLaunchCommand` → inert in ALW.

```
accept4(EXIT), dup3(EXIT), epoll_create1(EXIT), epoll_pwait, eventfd2(EXIT), execve(EXIT),
faccessat, fchmodat, fchownat, fcntl(EXIT), fstatat64, futimesat, futex, inotify_init1(EXIT),
linkat, mkdirat, mknodat, newfstatat, open(EXIT), openat(EXIT), pipe2(EXIT), pselect6,
readlinkat, renameat, renameat2, setdomainname(EXIT), sethostname(EXIT), signalfd4(EXIT),
socket(EXIT), socketpair(EXIT), symlinkat, timerfd_create(EXIT), uname(EXIT), unlinkat
(+ PR_void terminator)
```

Cross-arch/32-bit-on-64-bit compatibility surface.

### 3.4 `portmap.filtered_sysnums` — `extension/portmap/portmap.c:468` — 5 entries — NOT ENABLED

```
bind, connect, listen(EXIT), socketcall   (+ PR_void terminator)
```

TCP port-forwarding extension; not wired by `ProotRunner` → inert.

### 3.5 `link2symlink` table — `extension/link2symlink/link2symlink.c` (INITIALIZATION) — 16 entries — ENABLED BY DEFAULT

Enabled via `--link2symlink` when `storage.enableSymlink2File` (default `true` per
`StackProfile.kt:152`; `ProotRunner.kt:65–68`; also read by `StorageBridgeManager.kt:121`).
All exit-stop. Mechanics (upstream source @ `bd5a5f6`): `link`/`linkat` converted to symlink
chains (`.l2s.<name>.NNNN` intermediates + `.0002` final, refcount encoded in suffix);
9 stat-family syscalls get `st_nlink` spoofed from the encoded refcount (stat buffer replaced
with `lstat(final)`); `unlink`/`unlinkat`/`rename`/`renameat` decrement the refcount (last link
removes intermediate+final); TRANSLATED_PATH event resolves chains. See matrix §12.5.

```
link(EXIT), linkat(EXIT), unlink(EXIT), unlinkat(EXIT), fstat(EXIT), fstat64(EXIT),
fstatat64(EXIT), lstat(EXIT), lstat64(EXIT), newfstatat(EXIT), stat(EXIT), statx(EXIT),
stat64(EXIT), rename(EXIT), renameat(EXIT)   (+ PR_void terminator)
```

### 3.6 `sysnums_arm64` — `syscall/sysnum.c:3` — 292 entries (host nr 0–291 → PR_*, 29 `PR_void` slots)

Verified anchors (host nr → PR_*):

| arm64 nr | PR_* | arm64 nr | PR_* | arm64 nr | PR_* |
|---|---|---|---|---|---|
| 5–16 | xattr family (`setxattr`…`fremovexattr`, generic order) | 27 | `inotify_add_watch` | 40 | `mount` |
| 43 | `statfs` | 45 | `truncate` | 48 | `faccessat` |
| 51 | `chroot` | 56 | `openat` | 61 | `getdents64` |
| 88 | `utimensat` | 276 | `renameat2` | 291 | `statx` |

Negative findings (verified by scanning the full 292-entry map):

- **nr ≥ 292 unmapped** — includes generic `openat2` (437) and `faccessat2` (439): PRoot cannot
  name/translate them on aarch64. Android app-domain seccomp blocks 439 regardless (LD_FAST
  remaps 439→48 keeping `AT_EACCESS`, `vfs_exec_syscall.c:766–781`).
- No arm64 nr maps to `PR_utime`/`PR_utimes`/`PR_futimesat` (legacy x86/32-bit-arch syscalls;
  glibc on aarch64 converts them to `utimensat`/`openat` in userland).
- `PR_utimensat_time64` (enum 433) correctly unmapped on arm64 (time64 variants are 32-bit-arch
  concerns).

### 3.7 `PR_*` enum — `syscall/sysnum.h` via `syscall/sysnums.list` — 435 entries

`PR_void=0` … `PR_NB_SYSNUM=434`; `PR_statx=432`, `PR_utimensat_time64=433`. Contains
architecture-union members (`PR_ARM_BASE` etc.). **Absent:** `PR_openat2`, `PR_clone3`,
`PR_close_range`, `PR_memfd_create`, `PR_getrandom`, `PR_rseq`, `PR_pidfd_*`,
`PR_copy_file_range`, `PR_fchmodat2`. Enum values in the listings above are dense internal
identifiers — not arch syscall numbers.

## 4. `enter.c` switch @ `bd5a5f6` (PRoot's actual enter-side translation set)

Executed cases (from the fetched upstream source at the pinned commit): `execve`, `ptrace`,
`wait4`/`waitpid`, `brk`, `getcwd` (→`PR_void`), `chdir`/`fchdir`, `bind`/`connect`,
`accept`/`accept4`/`getsockname`/`getpeername`, `socketcall`, path-arg group (`access`, `acct`,
`chmod`, `chown`, `chown32`, `chroot`, `getxattr`, `listxattr`, `mknod`, `oldstat`, `creat`,
`removexattr`, `setxattr`, `stat`, `stat64`, `statfs`, `statfs64`, `swapoff`, `swapon`,
`truncate`, `truncate64`, `umount`, `umount2`, `uselib`, `utime`, `utimes` — SYSARG_1),
`open` (O_NOFOLLOW / O_EXCL|O_CREAT → SYMLINK-type handling), dirfd+flags group (`fchownat`,
`fstatat64`, `newfstatat`, `statx`, `utimensat`, `utimensat_time64`, `name_to_handle_at`),
dirfd group (`fchmodat`, `faccessat`, `faccessat2`, `futimesat`, `mknodat`),
`inotify_add_watch` (IN_DONT_FOLLOW), symlink group (`readlink`, `lchown`, `lchown32`,
`lgetxattr`, `llistxattr`, `lremovexattr`, `lsetxattr`, `lstat`, `lstat64`, `oldlstat`,
`unlink`, `rmdir`, `mkdir`), `pivot_root` (2 args), `linkat` (2 dirfd paths), `mount`
(target+dir), `openat` (dirfd+flags), `readlinkat`/`unlinkat`/`mkdirat` (dirfd, SYMLINK),
`link`/`rename` (2 args), `renameat`/`renameat2` (2 dirfd paths), `symlink` (target arg),
`symlinkat` (dirfd), `prctl` (PR_SET_DUMPABLE→void).

**No cases for:** `openat2`, `sendto`, `sendmsg`, `recvmsg`, `getsockopt`, `getdents64`,
`clone`, `unshare`, `ftruncate` (fd-based — nothing to translate).

## 5. LD_FAST verification greps (audited revision `ee3bf6b`)

Present (with line refs cited in matrix §12.4):

- xattr hooks: `vfs_fs_stat.c:913` (listxattr), `:919` (llistxattr), `:925` (getxattr),
  `:931` (lgetxattr), `:937` (setxattr), `:943` (lsetxattr), `:949` (removexattr),
  `:955` (lremovexattr) — all path-translating.
- chmod/chown family + EPERM/EACCES→success: `vfs_fs_stat.c:961–1018` (chown/fchown/lchown/
  fchownat/chmod/fchmod/fchmodat).
- stat owner spoof: `vfs_fs_stat.c:644–676` (`spoof_stat_owner`/`spoof_stat64_owner`/
  `spoof_dri_stat`), statx `stx_uid`/`stx_gid` spoof `:860–866`; statx hook `:847–874`.
- statfs: `vfs_fs_stat.c:732` (`statfs_translated`), `:782` (statfs), `:786` (statfs64),
  `:755–780` (statvfs conversion).
- utimensat: `vfs_fs_stat.c:903–911`. openat2: `:352–377` + `syscall()` variant
  `vfs_exec_syscall.c:740–749`. faccessat(2) remap: `vfs_exec_syscall.c:766–781`.
- uid/gid fakes: `vfs_net_dns.c:989–992` (getuid/geteuid/getgid/getegid→0), `:993–1004`
  (getresuid/getresgid), `:1005–1012` (setuid/seteuid/setgid/setegid/setreuid/setregid/
  setresuid/setresgid no-op success), `:1014–1042` (getpwuid_r synthetic root).
- unshare/setns fake-success: `vfs_net_dns.c:851–860`; prctl PR_SET_SECCOMP fake: `:862–876`.
- link/linkat translation-only: `vfs_fs_stat.c:886–901`.

Absent (grep-verified, no hook anywhere in `vfs_*.c` / `libalw_vfs.c`): `creat`, `utime`,
`utimes`, `futimesat`, `mknod`, `mknodat`, `name_to_handle_at`, `inotify_init`, `inotify_init1`,
`inotify_add_watch`, `inotify_rm_watch`, `getgroups`, `setgroups`, `setfsuid`, `setfsgid`,
`sethostname`, `setdomainname`, `capset`, `getsockname`, `getpeername`, `truncate`,
`ftruncate`, `clone`, `fsetxattr`, `flistxattr`, `fremovexattr`; `libalw_vfs.c` has no
`link`/`linkat` hooks (symlink engine: `symlinkat:358`, `readlinkat:385`, `fstatat:419`,
`statx:471`, `openat:506`, `faccessat:566`, `unlinkat:586`, `renameat2:606`).

## 6. Upstream sources fetched (semantics cross-reference only)

- `proot-me/proot@master` `src/syscall/seccomp.c` — FilteredSysnum/flags semantics, BPF layout,
  `enable_syscall_filtering` merge, `PROOT_NO_SECCOMP` handling.
- `proot-me/proot@bd5a5f6` `src/syscall/enter.c`, `src/syscall/exit.c` — enter/exit translation
  sets (§4).
- `proot-me/proot@bd5a5f6` `src/extension/fake_id0/fake_id0.c` — emulation macros, EPERM
  override list, getgroups TODO, chroot compare_paths, auxv adjustment, rwx override.
- `proot-me/proot@bd5a5f6` `src/extension/link2symlink/link2symlink.c` — `.l2s` chain mechanics,
  refcount encoding, nlink spoof.
- `proot-me/proot@bd5a5f6` `src/extension/kompat/kompat.c` (header), `src/syscall/sysnum.h`
  (enum generated from `syscall/sysnums.list`).
- Drift check: `proot-me/proot@master` `src/syscall/enter.c` — has `PR_fchmodat2` case (added
  after `bd5a5f6`); still **no** `PR_openat2`/`PR_getdents64`/`PR_sendto` case. `@master`
  `src/syscall/sysnum.h` (1389 B) — enum generation unchanged.

## 7. Conclusion

The shipped `lib_proot.so` intercepts **85 core syscalls** (`proot_sysnums`) plus per-extension
sets that are active in ALW (`fake_id0` 66 entries via `-0`; `link2symlink` 15 by default) and
inert (`kompat` 34, `portmap` 4; `android_dri` registers none). Notable ground truths that
corrected the matrix: **no `openat2` anywhere** (PRoot included), `getdents64` mapped-but-not-
intercepted, `sendto`/`sendmsg` sockaddr untranslated, `ftruncate` deliberately skipped
(fd-based), `getgroups` a pass-through TODO, and a family of EPERM-override/emulation behaviors
(`setgroups`, `setfsuid`/`setfsgid`, `sethostname`, `mknod`, `capset`, chmod/chown) with exact
LD_FAST parity deltas and priorities recorded in matrix §12.4–§12.6 and folded into the §10
roadmap.
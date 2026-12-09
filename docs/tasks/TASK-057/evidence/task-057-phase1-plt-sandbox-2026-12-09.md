# TASK-057 Evidence — LD_FAST Phase 1: PLT Gaps + Fake Sandbox Core (2026-12-09)

Device: Xiaomi Pad 8 (`25097RP43G` / yupei), wireless adb `100.78.140.111:34515`,
pkg `com.alw.workstation` (pid 29511 alive throughout; user actively using the native
notes UI — **no guest session was running** during the task, `ps -A | grep -c lib_ld_fast`
= 0 before and after).

## 1. Gate summary

| Gate | Result |
|---|---|
| AC-01 hooks implemented (house style) | ✅ see §2 |
| AC-02 host syntax check + in-guest gcc build | ✅ `BUILD_OK` both stages; host `gcc -fsyntax-only` clean for all new code (one **pre-existing** host-only error `vfs_fs_stat.c:771` `statvfs`/`f_fsid` aggregate — x86_64 glibc mismatch, verified identical on `git show HEAD:` baseline; guest aarch64 build unaffected) |
| AC-03 `./gradlew test assembleDebug` | ✅ BUILD SUCCESSFUL, 0 failures (run twice: post-hooks + post-final-edit; 2-attempt stop rule never needed) |
| AC-04 on-device probe matrix | ✅ **45/45 PASS, rc=0** — see §4 |
| AC-05 matrix rows + evidence + board | ✅ matrix §4/§5/§6/§7/§10/§12.4 updated; TASKS.md flipped |
| AC-06 device constraints honored | ✅ run-as only, temp path only, artifacts removed, session `.so` byte-identical — see §6 |

## 2. Code changes (repo `main`, commit pending)

| Hook | Location |
|---|---|
| `truncate` (translate) | `vfs_fs_stat.c:1147–1159` |
| `truncate64` (alias; guest glibc exports none on 64-bit) | `vfs_fs_stat.c:1165–1167` |
| `inotify_add_watch` (`IN_DONT_FOLLOW` → `translate_path`, else `translate_path_follow`) | `vfs_fs_stat.c:1169–1184` |
| `readlinkat` + `/proc/{self,<pid>}/{fd/<n>,cwd}` reverse (PLT) | `vfs_fs_stat.c:1186–1217` (reverse block `:1198–1216`) |
| `readlink`/`__readlinkat_chk`/`__readlink_chk` (delegate) | `vfs_fs_stat.c:1219–1231` |
| `is_proc_fd_or_cwd_path` predicate | `vfs_core.c:707–728` |
| `alw_reverse_sockaddr_un` + `getsockname`/`getpeername` (non-abstract AF_UNIX) | `vfs_net_dns.c:101–140` |
| `clone` PLT masking (no fake-success) | `vfs_net_dns.c:938–952` |
| `capset` EPERM→0 (PLT) | `vfs_net_dns.c:957–964` |
| `seccomp(2)` SET-mode fake-success (PLT) | `vfs_net_dns.c:975–981` |
| `setgroups`/`setfsuid`/`setfsgid` no-op success | `vfs_net_dns.c:1122–1124` |
| `syscall()` dispatcher: `SYS_readlinkat` reverse | `vfs_exec_syscall.c:782–807` |
| dispatcher `SYS_clone` (arm64 `flags=arg0`, `#ifdef __aarch64__`) | `vfs_exec_syscall.c:814–818` |
| dispatcher `SYS_clone3` (private `clone_args` copy, aligned(8)) | `vfs_exec_syscall.c:820–837` |
| dispatcher `SYS_capset` (EPERM→0) | `vfs_exec_syscall.c:838–843` |
| dispatcher `SYS_seccomp` (SET-mode→0) | `vfs_exec_syscall.c:844–852` |
| `ALW_CLONE_NEW_MASK` + real-pointer decls + new includes | `vfs_internal.h` (+47 lines) |

`prctl(PR_SET_SECCOMP)` fake-success was pre-existing (`vfs_net_dns.c:862–876`) — untouched.
`ftruncate` deliberately not hooked (fd-based — PRoot parity, §12.3).

Repo md5 (post-final-edit, pre-commit):
`vfs_internal.h 9adcbc9f93fc934474ff13d072982ecd` · `vfs_core.c 770106f92aa94ea39035a1f6ea7164d5` ·
`vfs_fs_stat.c 4322b14bde9a75fa3eaa19b94070ac58` · `vfs_net_dns.c 9dc3d4804225c353d6ad48041287c198` ·
`vfs_exec_syscall.c c4946018498ac5eb4556d7f040c88612`

## 3. Build evidence

Staged repo sources (md5-verified transfer) into temp guest dir
`/data/data/com.alw.workstation/files/t057/`, built with guest gcc via the **current**
loader (`/data/app/~~g2W9JFB5otdomxJEu9QWhA==/com.alw.workstation-7ej1Gg9q_qhltDbbp3G4pw==/lib/arm64/lib_ld_fast.so`)
mirroring `build_vfs.sh` (`gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE … -ldl -lpthread`):

- Stage 1 (temp `libvfs_p1.so`): `STAGE1_RC=0`, `SO_PRESENT`.
- Stage 2 (probe `t057`): `STAGE2_RC=0`, `PROBE_PRESENT`.
- Warning scan on new code (truncate/inotify/readlink/sockaddr/clone/capset/seccomp/set*/proc_fd):
  **zero warnings**; remaining build warnings are pre-existing baseline noise
  (`-Wformat-truncation` on `snprintf` into `PATH_MAX` buffers, `vfs_fs_stat.c:25`
  sequence-point, unused `np` in `chroot`).
- Bootstrap preload for the gcc build = session `libvfs_preload.so` **read-only**
  (guest gcc needs it for `cc1`/`as` path translation); the session `.so` was never
  written or replaced.

## 4. On-device probe matrix — 45/45 PASS (final run, `PROBE_RC=0`)

Probe `t057.c` compiled in-guest, run via the loader with `LD_PRELOAD=<temp>/libvfs_p1.so`,
`T057_HOST_EXPECT=<fakefs>/tmp`:

```
PASS: T1a open guest /tmp path
PASS: T1b truncate guest path rc=0
PASS: T1c stat guest path size=50
PASS: T1d landed on host fakefs tmp
PASS: T2a inotify_init
PASS: T2b inotify_add_watch guest path
PASS: T2c watch fired on translated file
PASS: T3a open fd target
PASS: T3b readlink fd rc>0
PASS: T3c readlink fd == guest /tmp/alw_t057_fd
PASS: T3d no host path leak (fd)
PASS: T3e syscall readlinkat fd reverse
PASS: T3f chdir /tmp
PASS: T3g readlink cwd rc>0
PASS: T3h readlink cwd == /tmp
PASS: T3i no host path leak (cwd)
PASS: T4a socket AF_UNIX
PASS: T4b bind guest uds path
PASS: T4c listen
PASS: T4d getsockname rc=0
PASS: T4e getsockname == guest path
PASS: T4f getsockname no leak
PASS: T4g connect
PASS: T4h getpeername rc=0
PASS: T4i getpeername == guest path
PASS: T5a setgroups==0
PASS: T5b setfsuid==0
PASS: T5c setfsgid==0
PASS: T5d capset EPERM->0 (PLT)
PASS: T5e capset EPERM->0 (syscall)
PASS: T5f seccomp FILTER==0 (dlsym->preload)
PASS: T5g seccomp STRICT==0 (dlsym->preload)
PASS: T5h seccomp==0 (syscall)
PASS: T5i prctl PR_SET_SECCOMP==0
PASS: T6b mmap child stack
PASS: T6c clone(CLONE_NEWUSER|SIGCHLD) spawned (masked)
PASS: T6d child ran (real child, not fake rc)
PASS: T6e child exited 0
PASS: T7a syscall(SYS_clone) spawned (masked)
PASS: T7b child ran (real child, not fake rc)
PASS: T7c child exited 0
PASS: T8a syscall(SYS_clone3) spawned (masked)
PASS: T8b caller struct not mutated
PASS: T8c child ran (real child, not fake rc)
PASS: T8d child exited 0
----------------------------------------
RESULT: pass=45 fail=0
```

Notes:
- T1d verifies the truncated file landed on the **host** fakefs tmp (`$FAKE/tmp/alw_t057_trunc`,
  size 50) — translation both ways.
- T3: `/proc/self/fd/<n>` and `/proc/self/cwd` readlink return guest paths via **both** the PLT
  hook and `syscall(SYS_readlinkat)`; no `/data/` leak.
- T5f/T5g resolve `seccomp` via `dlsym(RTLD_DEFAULT)` → finds the preload's export (glibc
  exports no `seccomp` wrapper, guest `nm -D` verified — the PLT hook future-proofs the symbol
  path; T5h covers the effective `syscall()` route).
- T8b verifies the dispatcher masks on a **private copy** — caller's `struct clone_args`
  untouched.

## 5. Raw A/B control (no-preload) — masking proof + kernel facts

`t057b.c` debug probe run **without** `LD_PRELOAD` (raw kernel), same loader env:

```
open /proc/self/uid_map: fd=-1 errno=2 (No such file or directory)
open /proc/self/status: fd=3   (opens fine)
open /proc/self/gid_map: fd=-1 errno=2 (No such file or directory)
V1 flags=NEWUSER|SIGCHLD es=0:       rc=-1 errno=22 (EINVAL)
V2 flags=NEWUSER        es=SIGCHLD:  rc=-1 errno=22 (EINVAL)   <- raw CLONE_NEWUSER rejected
V3 flags=SIGCHLD        es=SIGCHLD:  rc=-1 errno=22 (EINVAL)   <- CSIGNAL bits in clone3 flags: caller-side ABI
V4 flags=0              es=SIGCHLD:  rc=10542                  <- plain clone3 works
V5 flags=NEWUSER|SIGCHLD es=SIGCHLD: rc=-1 errno=22 (EINVAL)
V6 SYS_clone NEWUSER|SIGCHLD (newsp=0): rc=-1 errno=22 (EINVAL) <- raw clone(2) NEWUSER rejected
DEBUG_DONE
```

**A/B masking proof:** raw `CLONE_NEWUSER` clone/clone3 → `EINVAL` on this kernel; masked
(with preload) → real child spawned, ran, exit 0 (T6/T7/T8 above). The spawn success *is*
the masking proof — an unmasked clone cannot succeed here.

**Kernel facts discovered (HyperOS GKI, documented for future probes):**
- `/proc/self/uid_map` + `gid_map` do not exist (even raw); `/proc/self/ns/` contains only
  `cgroup mnt net time time_for_children uts` — no `user`/`pid`/`ipc` entries. The original
  "same userns" verdict (uid_map compare, then ns/user inode compare) is **impossible on this
  kernel**; replaced by spawn+child-ran verdicts. (`/proc/self/status`: `CapEff: 0`,
  `Seccomp: 0`, `Seccomp_filters: 0` — no seccomp on the run-as path.)
- `clone3` with CSIGNAL bits inside `flags` → `EINVAL` **even raw** — caller-side ABI
  (signal belongs in `exit_signal`); not caused by the hook (V3 raw == V3 preloaded).
- The stale `files/run_ldfast.sh` harness still points at the moved round-6 lib dir
  (`~~MN6Yr5_…`); this task used its own temp launcher with the current
  `~~g2W9JFB5…` dir instead of editing the harness (harness left untouched).

## 6. Device constraint compliance (user actively using the app)

- Only `adb shell run-as com.alw.workstation …` + `adb push`/`rm` as shell user; **no**
  `adb install -r`, **no** session restart, **no** `am start`, **no** `input` events.
- Everything staged/built/run under temp `files/t057/`; session
  `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so` **never written**:
  md5 before = after = `98d29d508529c94b4b4746037fb98ce3` (verified post-cleanup).
- Device source tree `/usr/local/src/ld_fast/` inside the rootfs left **untouched**
  (pre-TASK-057 revision; the repo is the source of truth — deliberate, out of temp scope).
- Temp artifacts removed after verification: `files/t057/` (grep count 0) and
  `/data/local/tmp/t057_*` (7 files from the first push attempt, grep count 0).
- App + notes UI unaffected throughout (app pid alive; no session processes existed to disturb).

## 7. `libalw_vfs.so` overlap conclusion (task scope item)

`core/proot/native/alw_vfs/libalw_vfs.c` (TASK-037 FUSE engine) hooks a **different
concern**: symlink/hardlink storage compatibility on FUSE/sdcard-class mounts
(`symlinkat:358`, `readlinkat:385`, `fstatat:419`, `statx:471`, `openat:506`,
`faccessat:566`, `unlinkat:586`, `renameat2:606` + LUT/WAL bookkeeping). Grep-verified:
**zero overlap** with the TASK-057 hook set (no truncate/inotify/clone/capset/seccomp/
set*/getsockname/getpeername hooks there). `libvfs_preload.so` alone covers this task's
scope; no double-preload needed or wanted. Its injection into `/etc/ld.so.preload`
(currently only `libalw_shim.so` + `libalw_drm.so` — `ArchProvisioningScriptBuilder.kt`)
remains matrix §10 Phase 1 item 8 — separate follow-up.

## 8. Known quirks / follow-ups

- PLT `clone` hook reads `ptid`/`tls`/`ctid` via `va_arg` even when callers pass 4 args
  (glibc aarch64 `clone.S` always consumes x4–x6); garbage values are inert without
  `CLONE_{PARENT_SETTID,CHILD_SETTID,CHILD_CLEARTID,SETTLS}` flags — documented, not a bug.
- `truncate64`: guest glibc exports no `truncate64` symbol on 64-bit (arm64 `off64_t == off_t`,
  same syscall nr) — hook kept for stray references, harmless.
- Phase 2 (SIGSYS trap) still owns raw-inline-`svc` callers of all the above (Bun class).
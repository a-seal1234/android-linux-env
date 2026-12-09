# TASK-057 — LD_FAST Phase 1: PLT Gaps + Fake Sandbox Core in `libvfs_preload.so`

**Status:** Done (2026-12-09)
**Owner:** OpenCode / local Linux environment; harness: host repo + wireless adb probes
**Branch:** `main`
**Device:** Xiaomi Pad 8 (`25097RP43G` / yupei), wireless adb `100.78.140.111:34515`
**Write scope:** `core/proot/native/ld_fast/{vfs_internal.h,vfs_core.c,vfs_fs_stat.c,vfs_net_dns.c,vfs_exec_syscall.c}`,
`docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`, `TASKS.md`, `docs/tasks/TASK-057/**`.
No Kotlin source changes expected (native-only); no APK operations.

## Purpose

Implement the PLT/sandbox subset of the PRoot Deprecation Roadmap
([LD_FAST_SYSCALL_COMPATIBILITY_MATRIX](../../architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md)
§10 Phase 1, items 1/3/4/5/6/9/10 + seccomp) inside `libvfs_preload.so`, so LD_FAST
sessions reach feature parity with PRoot's `fake_id0` + path-translation intercept set
for the hookable (PLT-level) surface, without waiting for the Phase 2 SIGSYS trap work.

## Scope (user-pinned subset of §10 Phase 1)

### Path & FS

| Hook | Behavior | Matrix ref |
|---|---|---|
| `truncate` / `truncate64` | translate path → real `truncate`; `ftruncate` deliberately NOT hooked (fd-based — PRoot parity, §12.3) | §4 row `truncate`/`ftruncate` |
| `inotify_add_watch` | translate pathname; `IN_DONT_FOLLOW` → `translate_path`, else `translate_path_follow` (openat O_NOFOLLOW parity) | §12.4 row 2 |
| `readlink` / `readlinkat` (+ `_chk` variants via the shared hook) | when the pathname is `/proc/self/fd[/<n>]`, `/proc/<pid>/fd[/<n>]`, `/proc/self/cwd`, `/proc/<pid>/cwd`: `reverse_translate_path` the symlink target (host rootfs → guest path) so the app-data prefix never leaks; PLT hook + `syscall(SYS_readlinkat)` dispatcher | §4 row `/proc/self/fd`, `/proc/self/cwd` |

### AF_UNIX sockets

| Hook | Behavior | Matrix ref |
|---|---|---|
| `getsockname` / `getpeername` | for `AF_UNIX` with `sun_path[0] != '\0'` (non-abstract) and a `/`-leading path: `reverse_translate_path` the returned `sun_path` back to the guest path — symmetric with the existing `bind`/`connect` forward translation; abstract + non-path sockets pass through; `*addrlen` left as the kernel set it (PRoot parity) | §7 row `getsockname`/`getpeername` |

### Fake Sandbox Core & `fake_id0` parity

| Hook | Behavior | Matrix ref |
|---|---|---|
| `clone` (PLT) / `syscall(SYS_clone)` / `SYS_clone3` | strip `CLONE_NEWUSER\|CLONE_NEWNS\|CLONE_NEWPID\|CLONE_NEWNET\|CLONE_NEWIPC\|CLONE_NEWUTS\|CLONE_NEWCGROUP` before the kernel sees them (libnosandbox.c masking semantics). arm64 kernel ABI verified: `CONFIG_CLONE_BACKWARDS` → `clone(flags, newsp, parent_tid, tls, child_tid)` (flags = arg0, kernel/fork.c generic wrapper); glibc aarch64 `clone.S` maps `clone(fn, stack, flags, arg, ...)` → syscall `(flags, newsp, ptid, tls, ctid)` with the child trampoline in userland. No EPERM→0 fake for `clone` (0 means "I am the child" — faking it in the parent is catastrophic); other errors propagate honestly. `clone3`: `struct clone_args.flags` is the first `__aligned_u64` member (uapi-stable); masked on a private copy (caller's struct never mutated). glibc exports no `clone3` wrapper (host + guest `sched.h` grep-verified) → the `syscall()` dispatcher case is the effective coverage; a PLT `clone3` symbol would interpose nothing. | §5 row `clone(CLONE_NEW*)` |
| `capset` (PLT + `syscall(SYS_capset)`) | real call; `EPERM` → fake return `0` (fake_id0 parity: app domain holds no capabilities) | §6 row `capset`, §12.3 |
| `setgroups`, `setfsuid`, `setfsgid` | fake return `0` — completes the fake_id0 set next to the existing `setuid`-family block (`vfs_net_dns.c`) | §12.4 rows 12/13 |
| `seccomp(SECCOMP_SET_MODE_FILTER\|SECCOMP_SET_MODE_STRICT)` + `syscall(SYS_seccomp)` | fake return `0` — an app-installed filter would SIGSYS under the Android app domain and would collide with the Phase 2 `SECCOMP_RET_TRAP` plan (one router-gated filter per process). Informational ops (`SECCOMP_GET_ACTION_AVAIL`/`SECCOMP_GET_NOTIF_SIZES`) pass through. glibc exports no `seccomp` wrapper (guest `nm -D` verified) → PLT hook future-proofs the symbol path; the dispatcher case covers raw/`syscall()` callers. | §6 row `prctl(PR_SET_SECCOMP)` + §10 Phase 2 |
| `prctl(PR_SET_SECCOMP)` | **pre-existing** — already fakes success (`vfs_net_dns.c` Sandbox Bypass section); kept unchanged | §12.6 |

### `libalw_vfs.so` overlap check (conclusion)

`core/proot/native/alw_vfs/libalw_vfs.c` (TASK-037 FUSE engine) hooks a **different
concern**: symlink/hardlink storage compatibility on FUSE/sdcard-class mounts
(`symlinkat`, `readlinkat`, `fstatat`, `statx`, `openat`, `faccessat`, `unlinkat`,
`renameat2` + LUT/WAL bookkeeping). Grep-verified: **zero overlap** with the TASK-057
hook set (no truncate/inotify/clone/capset/seccomp/set*/getsockname/getpeername hooks
there). `libvfs_preload.so` alone covers this task's scope; no double-preload is needed
or wanted. `libalw_vfs.so` injection into `/etc/ld.so.preload` (currently only
`libalw_shim.so` + `libalw_drm.so` — `ArchProvisioningScriptBuilder.kt:715-716,801-802`)
remains matrix §10 Phase 1 item 8 — a separate follow-up, out of scope here.

## Device constraints (user actively using the app — notes on the tablet)

- `adb shell run-as com.alw.workstation ...` for CLI/background tests only, through a
  **temp path** (new `.so` staged outside `<rootfs>/usr/lib/`).
- **Never** overwrite the session's `<rootfs>/usr/lib/libvfs_preload.so`.
- **No** `adb install -r`, **no** session restart, **no** `am start`, **no** `input` events.
- Temp test artifacts removed after verification.
- Note: the on-device `files/run_ldfast.sh` harness currently points at a stale
  `/data/app/~~MN6Yr5_...` lib dir (post-round-6 reinstall moved it to
  `~~g2W9JFB5...`); this task uses its own temp launcher instead of editing the harness.

## Build & verification plan

1. Host: `gcc -fsyntax-only -D_GNU_SOURCE -Wall -Wextra` over all `vfs_*.c` (x86 host —
   aarch64-only code paths guarded/verified by the in-guest build below).
2. In-guest build (established pattern): stage the repo `vfs_*.c` + `vfs_internal.h` into
   a **temp** guest dir, build with the guest gcc mirroring `build_vfs.sh`
   (`gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE ... -ldl -lpthread`).
3. `./gradlew test assembleDebug` — 0 failures (2-attempt stop rule).
4. On-device probe program (guest gcc, glibc ABI) run via the current
   `lib_ld_fast.so` loader with `LD_PRELOAD=<temp>/.so`:
   - `truncate` on a guest path lands on the translated host path;
   - `inotify_add_watch` on a guest path gets a valid watch;
   - `readlink("/proc/self/fd/<n>")` + `/proc/self/cwd` return guest paths
     (no `/data/user/0/...` leak);
   - `getsockname` on a bound AF_UNIX socket returns the guest path;
   - `setgroups`/`capset`/`seccomp`/`prctl(PR_SET_SECCOMP)` return `0`;
   - `clone` with `CLONE_NEWUSER|SIGCHLD` spawns a child (flags masked);
   - `syscall(SYS_capset)`/`syscall(SYS_seccomp)`/`syscall(SYS_clone3)` variants.
5. Remove temp artifacts; update matrix rows to `Covered` with new `file:line` refs;
   evidence under `docs/tasks/TASK-057/evidence/`; flip TASKS.md to Done.

## Acceptance criteria

- [x] AC-01 — All scope hooks implemented in `core/proot/native/ld_fast/` (table above),
      house style (raw_syscall6 fallbacks, `resolve_syms()`, `__builtin_expect` init guard
      where the file does so), idempotent, no regression to existing hooks.
- [x] AC-02 — Host syntax check clean; in-guest gcc build `BUILD_OK` (temp dir; the
      session `.so` untouched — byte-identical before/after).
- [x] AC-03 — `./gradlew test assembleDebug` BUILD SUCCESSFUL, 0 failures.
- [x] AC-04 — On-device probe matrix (run-as, temp path) passes every bullet above
      (**45/45 PASS**, rc=0; clone verdicts adapted: this kernel hides `uid_map`/`ns/user`,
      so masking is proven by the raw A/B — unmasked `CLONE_NEWUSER` → EINVAL, masked →
      real child spawned + ran + exit 0).
- [x] AC-05 — Matrix rows for the completed items updated to `Covered` with `file:line`;
      `libalw_vfs.so` conclusion recorded; evidence file linked; TASKS.md flipped to Done.
- [x] AC-06 — Device constraints honored throughout (no install/restart/am start/input;
      temp artifacts cleaned).

## Evidence

- [task-057-phase1-plt-sandbox-2026-12-09.md](evidence/task-057-phase1-plt-sandbox-2026-12-09.md)
  — gate table, code map, build logs, full 45/45 probe listing, raw A/B control + kernel
  facts (no `uid_map`, no `ns/user`/`pid`/`ipc`, clone3 CSIGNAL-in-flags EINVAL), constraint
  compliance (session `.so` md5 `98d29d50…` before/after), `libalw_vfs.so` conclusion.
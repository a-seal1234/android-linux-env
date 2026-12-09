# TASK-058 — LD_FAST Phase 2: Selective `SECCOMP_RET_TRAP → SIGSYS` in `libvfs_preload.so`

**Status:** Done (registered + completed 2026-12-09)
**Owner:** OpenCode / local Linux environment; harness: host repo + wireless adb probes
**Branch:** `main`
**Device:** Xiaomi Pad 8 (`25097RP43G` / yupei), wireless adb `100.78.140.111:5555` (fixed
port via `adb tcpip 5555`; the former ephemeral wireless-debugging port 34515 was replaced
at the user's request)
**Write scope:** `core/proot/native/ld_fast/{vfs_seccomp.c (new),vfs_internal.h,vfs_core.c}`,
`docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`, `TASKS.md`, `docs/tasks/TASK-058/**`.
No Kotlin source changes expected (native-only); no APK operations.

## Purpose

Close LD_FAST's raw inline `svc #0` gap (matrix §10 Phase 2): Bun-class binaries
(`opencode`/`bun`/`bunx`) issue syscalls via inline `svc #0` that bypass every PLT hook —
the proven split-brain (raw `statx`/`openat` see the **host** view → ENOENT, PLT `mkdir`
sees the **guest** view → EEXIST → unhandled `PlatformError: AlreadyExists`, TASK-055
addendum §3). Borrow chroot-ng's technique **inside `libvfs_preload`** (no chroot-ng
adoption): a runtime-generated seccomp-BPF filter traps the raw-syscall set with
`SECCOMP_RET_TRAP | 0x5646`, the existing SIGSYS handler disambiguates the magic, and a
new async-signal-safe dispatcher translates/forges the syscall and resumes.

## Host-side mechanism verification (2026-12-09, x86_64 testbed, kernel 7.3.8)

Verified empirically before writing the device code (`/tmp/opencode/t058/host_mech_test.c`):

1. `SECCOMP_RET_TRAP | data` → SIGSYS with `si_code == SYS_SECCOMP (1)` and **`si_errno == data`**
   (magic 0x5646 observed as 22086) — the disambiguation contract below.
   (`si_ptr` = arch<<32|nr, `si_addr` = trapped instruction IP — debug extras.)
2. cBPF `JGE`/`JGT` compare **unsigned 32-bit** (decisive mmap-controlled test: lo32 =
   0xA0000000 traps against `jge #0x40000000`) → the IP-range bypass is exact.
3. Filter encoding accepted by the kernel: `LD_W_ABS=0x20`, `JMP_JEQ_K=0x15`,
   `JMP_JGT_K=0x25`, `JMP_JGE_K=0x35`, `RET_A=0x06`; `seccomp_data` offsets
   nr=0, arch=4, instruction_pointer lo=8/hi=12.
4. Resume semantics differ by kernel generation (host 7.3.8 resumes *past* the trapped
   SVC). **Device-measured correction (2026-12-09):** kernel 6.6.118 arm64 does *not* use
   the classic "saved PC = SVC instruction, handler must `pc += 4`" behavior either — the
   signal frame's saved PC is already **SVC+4** (marker probe: an `adr` capturing the
   post-SVC address equals `uc_mcontext.pc`; the original `pc += 4` skipped one extra
   instruction → layout-dependent SIGSEGV/garbage, fixed by removing the adjustment).
   The design never depends on re-execution in any case: the handler executes the real
   syscall itself (IP-bypass prevents re-trap) and writes the result to `regs[0]`;
   sigreturn resumes at the next instruction by itself.

## Scope

### New file `vfs_seccomp.c` + wiring

| Component | Behavior |
|---|---|
| Activation gate | `ALW_LD_FAST_SECCOMP=1` (strict; clean A/B; router auto-enable for the Bun class is a post-probe follow-up) |
| `vfs_raw_syscall6()` | `__attribute__((noinline))` inline-asm `svc #0` helper (x8=nr, x0–x5); returns the **raw** kernel result (no errno conversion — the handler needs the `-errno` convention for `regs[0]`). Used for filter install (bypasses the TASK-057 fake `seccomp()`/`prctl()` PLT hooks) and for every syscall executed inside the SIGSYS handler |
| IP-range bypass | `dl_iterate_phdr()` at init collects PT_LOAD ranges of: `libvfs_preload.so` (anchor-address match on `vfs_raw_syscall6`), `libc.so*`/`ld-linux*`/`ld.so*`/`lib_ld_fast*` (name match). BPF: IP inside any range → `SECCOMP_RET_ALLOW` immediately (zero PLT-path overhead, no double translation, no self-trap loops) |
| BPF filter | arch check (`AUDIT_ARCH_AARCH64`) → IP-range ALLOW bypass → 20-nr trap set → `SECCOMP_RET_TRAP \| 0x5646` (`VFS_TRAP_MAGIC`) → else ALLOW. Runtime-generated `struct sock_filter` (UAPI-compatible local struct) |
| Install | raw `prctl(PR_SET_NO_NEW_PRIVS, 1)` then raw `seccomp(SECCOMP_SET_MODE_FILTER, 0, &prog)`; failure → short warning line to guest `/tmp/alw_seccomp.log` (raw syscalls, best effort) → continue without the trap (no crash) |
| SIGSYS disambiguation (`vfs_core.c`) | `si_code == SYS_SECCOMP && si_errno == VFS_TRAP_MAGIC` → `vfs_seccomp_dispatch(info, uc)`; any other SIGSYS (Android Zygote domain blocks) keeps the historical `regs[0] = -ENOSYS` |

### Handler modes (`vfs_seccomp_dispatch` — async-signal-safe: stack buffers + `vfs_raw_syscall6` only, no malloc/stdio/snprintf)

- **Mode 1 — path translation** (translate path arg(s), execute raw, forge `regs[0]`):
  `openat`(56, O_NOFOLLOW parity), `openat2`(437, `open_how.flags` O_NOFOLLOW parity;
  `how` struct passed through unmutated), `newfstatat`(79, AT_SYMLINK_NOFOLLOW parity),
  `statx`(291, parity), `faccessat`(48), `faccessat2`(439 → remap to 48 keeping
  AT_EACCESS — mirrors `vfs_exec_syscall.c:773–778`), `mkdirat`(34), `unlinkat`(35),
  `renameat`(38, both paths), `renameat2`(276, both paths + flags), `linkat`(37, both),
  `symlinkat`(36, **linkpath only — target verbatim, PLT parity** so guest `readlink` sees
  the original target), `fchmodat`(53), `fchownat`(54), `utimensat`(88,
  AT_SYMLINK_NOFOLLOW parity), `statfs`(43), `chdir`(49, incl. the PLT hook's
  translate-fail-fallback parity), `truncate`(45). Absolute paths (`path[0]=='/'`)
  translate via the mount table; relative/dirfd-bound paths pass through raw.
  Follow-resolution (`translate_path_follow` parity) uses an async-safe
  `resolve_host_symlink` mirror (bounded hops, raw syscalls, stack buffers).
- **Mode 2 — result forging**: `getcwd`(17): raw execute into a stack buffer →
  reverse-translate host cwd → guest path into the caller's buffer; `readlinkat`(78):
  translate input + reverse-translate the returned target (host-rootfs targets and
  `/proc/{self,<pid>}/{fd,cwd}` results never leak `/data/`).
- **Mode 3 — success forging on EPERM**: `fchmodat`(53)/`fchownat`(54): `-EPERM` → `0`
  (fake_id0 parity, TASK-057 semantics).

Resume: `regs[0] = result`, **no pc adjustment** — on-device measurement (kernel 6.6.118)
proves the signal frame's saved PC already points past the trapped SVC (SVC+4), so sigreturn
resumes at the next instruction by itself; advancing `pc` here skips an extra instruction
(observed and fixed — see evidence §4.1). A `__thread` re-entrancy guard forges `-ENOSYS`
defensively if a self-trap ever lands in the dispatcher.

### Probe plan (run-as, temp `files/t058/`, 2-attempt stop rule)

- **Probe A** — raw inline `svc #0` C probe (never through libc): openat, openat2, statx,
  newfstatat, mkdirat, unlinkat, renameat2, renameat, readlinkat, statfs, utimensat,
  faccessat2, getcwd, chdir, truncate, symlinkat, linkat, fchownat-EPERM, + the
  split-brain consistency witness (pre-created guest dir: raw mkdirat must return EEXIST
  under the filter — both views agree). A/B: `ALW_LD_FAST_SECCOMP=0` (documented
  host-view baseline, split-brain present) vs `=1` (**must pass 100%**).
- **Probe B** — `opencode --version` **native loader-direct** (TASK-055 harness pattern:
  non-preloaded parent execs `lib_ld_fast.so` so `route_exec` never sees the Bun class)
  with temp `libvfs_p2.so` + `ALW_LD_FAST_SECCOMP=1`: expect `opencode v2.1.4`, RC=0,
  no `lib_proot.so` child, no EEXIST split-brain (pre-create the state dir via the PLT
  path first so the split-brain trigger is guaranteed present).

## Device constraints (user actively using the app — notes on the tablet)

- `adb shell run-as com.alw.workstation ...` for build/CLI/background tests only, through
  a **temp path** (`files/t058/`; new `.so` staged outside `<rootfs>/usr/lib/`).
- **Never** overwrite the session's `<rootfs>/usr/lib/libvfs_preload.so` (md5 recorded
  before/after).
- **No** `adb install -r`, **no** session restart, **no** `am start`, **no** `input` events.
- Temp test artifacts removed after verification.

## Build & verification plan

1. Host: `gcc -fsyntax-only -D_GNU_SOURCE -Wall -Wextra` over all `vfs_*.c` (aarch64-only
   paths guarded; the one pre-existing host-only `statvfs`/`f_fsid` error is baseline).
2. In-guest build: stage repo sources + `vfs_seccomp.c` into `files/t058/`, build with the
   guest gcc via the current loader (env-discipline pattern from TASK-057).
3. `./gradlew test assembleDebug` — 0 failures (2-attempt stop rule).
4. Probe A A/B + Probe B (above); session `.so` md5 unchanged; cleanup.

## Acceptance criteria

- [x] AC-01 — `vfs_seccomp.c` + `vfs_core.c`/`vfs_internal.h` wiring complete per the
       tables above; house style; async-signal-safe handler; no regression to TASK-057
       hooks (fake seccomp/prctl untouched — install path uses raw syscalls).
- [x] AC-02 — Host syntax check clean (plain + `-DALW_SECCOMP_DEBUG` configs); in-guest gcc
       build `SO_BUILD_RC=0`/`PROBE_BUILD_RC=0` (temp dir; session `.so` byte-identical
       before/after — md5 `98d29d508529c94b4b4746037fb98ce3`).
- [x] AC-03 — `./gradlew test assembleDebug` BUILD SUCCESSFUL, 0 failures (run twice).
- [x] AC-04 — Probe A with `ALW_LD_FAST_SECCOMP=1`: **48/48 pass, RC=0** (every raw-svc
       test, including the split-brain consistency witness T13b); `=0` run documents the
       host-view baseline (15/27, RC=1 — split-brain present, evidence §5.2).
- [x] AC-05 — Probe B: `opencode --version` native RC=0, `opencode v2.1.4` banner, no
       `lib_proot.so` child (`NO_PROOT_PROCESS`), no EEXIST; `=0` baseline reproduces the
       TASK-055 split-brain (RC=1).
- [x] AC-06 — Matrix §8/§10/§12.4 updated; evidence file linked below; TASKS.md flipped to
       Done; device constraints honored; temp artifacts cleaned.

## Findings from device verification (2026-12-09)

1. **PC semantics** — kernel 6.6.118 arm64 seccomp `RET_TRAP` saves **PC = SVC+4** (not the
   classic "SVC instruction" behavior): the handler must NOT adjust pc. Proven by marker
   probe + debug-build dispatch log; the initial `pc += 4` produced layout-dependent
   crashes. Evidence §4.1.
2. **`symlinkat` target parity** — the PLT hook translates only the linkpath; the handler
   must keep the target verbatim or guest `readlink` sees host paths. Evidence §4.2.
3. **Hardlinks denied in app data dirs by the environment** — PLT `link()` and raw `linkat`
   both get EACCES identically (SELinux/kernel); not a handler bug. Probe asserts raw/PLT
   view consistency instead of rc=0; the `=0` divergence (`raw=-2` vs `plt=13`) is direct
   split-brain evidence. Evidence §4.3.
4. **Debug logging kept** — `-DALW_SECCOMP_DEBUG` build gate + `ALW_LD_FAST_SECCOMP_DEBUG`
   runtime gate (raw write to fd 2); it is what proved the PC semantics — retain for future
   ABI verification. `sigaction`/`signal` SIGSYS preservation hooks (`vfs_core.c:303+`)
   block guest handler overrides, so probe debugging must use in-dispatch logging.

## Evidence

- [task-058-phase2-seccomp-trap-2026-12-09.md](evidence/task-058-phase2-seccomp-trap-2026-12-09.md)
  — host mechanism test, device PC-semantics discovery, parity findings, Probe A/B full
  outputs (A/B × both probes), build + device-constraint compliance, repo md5s.

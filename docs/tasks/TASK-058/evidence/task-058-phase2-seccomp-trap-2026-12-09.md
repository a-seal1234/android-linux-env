# TASK-058 Evidence — LD_FAST Phase 2: Selective `SECCOMP_RET_TRAP → SIGSYS` (2026-12-09)

Device: Xiaomi Pad 8 (`25097RP43G` / yupei), kernel **6.6.118** arm64, wireless adb
`100.78.140.111:5555` (fixed-port `adb tcpip 5555` — the previous ephemeral wireless-debugging
port 34515 was replaced at the user's request), pkg `com.alw.workstation`. User actively using
the native notes UI throughout: **no guest session restart, no `adb install -r`, no `am start`,
no `input` events** — everything ran under `adb shell run-as com.alw.workstation …` in temp
`files/t058/`.

## 1. Gate summary

| Gate | Result |
|---|---|
| AC-01 wiring + async-signal-safe handler | ✅ see §3 |
| AC-02 host syntax + in-guest gcc build | ✅ host `gcc -fsyntax-only` clean (both plain and `-DALW_SECCOMP_DEBUG` configs); in-guest build `SO_BUILD_RC=0`/`PROBE_BUILD_RC=0`; session `.so` byte-identical (md5 §7) |
| AC-03 `./gradlew test assembleDebug` | ✅ BUILD SUCCESSFUL, 0 failures (run twice: post-wiring + post-final-edit; 2-attempt stop rule never needed) |
| AC-04 Probe A A/B | ✅ `=1`: **48/48 PASS, RC=0**; `=0`: 15/27 + RC=1 — host-view baseline + split-brain documented (§5–6) |
| AC-05 Probe B | ✅ `=1`: `opencode v2.1.4`, **RC=0**, `NO_PROOT_PROCESS`; `=0` baseline reproduces the TASK-055 split-brain (`EEXIST … mkdir '/tmp/opencode'`, RC=1) (§6) |
| AC-06 matrix + board + cleanup | ✅ matrix §8/§10/§12.4 updated; TASKS.md flipped; temp artifacts removed (§7) |

## 2. Host-side mechanism verification (x86_64 testbed, kernel 7.3.8)

Verified empirically before writing the device code (`/tmp/opencode/t058/host_mech_test.c`,
re-run output below):

```
Q1 raw getcwd r=0 trapped=1 si_code=1 (SYS_SECCOMP=1) si_errno=22086 si_addr=0x55f81d950373 si_ptr=0xc000003e00000003
Q2 A(lo32>=2^31) stub@0xa0000000 r=3 trapped=1
Q2 B(lo32<2^30)  stub@0x20000000 r=-9 trapped=0
Q3 raw getcwd r=0 trapped=1 (expect trap)
Q4 mode=0 r=3 trapped=1 buf[0]=X handler_rax_before=3
Q4 mode=1 r=0 trapped=1 buf[0]=X handler_rax_before=3
MECH_TEST_DONE
```

1. `SECCOMP_RET_TRAP | data` → SIGSYS with `si_code == SYS_SECCOMP (1)` and **`si_errno == data`**
   — magic `0x5646` observed as **22086**. This is the disambiguation contract the handler uses.
   (`si_ptr` = arch<<32|nr, `si_addr` = trapped instruction IP — debug extras, unused.)
2. cBPF `JGE`/`JGT` compare **unsigned 32-bit** (decisive mmap-controlled test: lo32 =
   0xA0000000 traps against `jge #0x40000000`, lo32 = 0x20000000 does not) → the IP-range
   bypass is exact for the full 32-bit lo/hi window.
3. Filter encoding accepted by the kernel: `LD_W_ABS=0x20`, `JMP_JEQ_K=0x15`, `JMP_JGT_K=0x25`,
   `JMP_JGE_K=0x35`, `RET_A=0x06`; `seccomp_data` offsets nr=0, arch=4, instruction_pointer
   lo=8/hi=12 (LE).
4. Resume semantics were the one open question — resolved on-device (§4). The device design
   deliberately never depends on re-execution: the handler executes the real syscall itself
   (IP-bypass prevents re-trap) and writes the result to `regs[0]`.

## 3. Code changes (repo `main`)

| Component | Location |
|---|---|
| New file: filter gen + install + dispatcher (818 lines) | `core/proot/native/ld_fast/vfs_seccomp.c` |
| `vfs_raw_syscall6()` — `__attribute__((noinline))` inline-asm `svc #0` (x8=nr, x0–x5), raw kernel result, no errno conversion | `vfs_seccomp.c:40` |
| IP-range collection — `dl_iterate_phdr()` PT_LOAD ranges: preload (anchor-address match on `vfs_raw_syscall6`), `libc.so*`/`ld-linux*`/`ld.so*`/`lib_ld_fast*` (name match) | `vfs_seccomp.c:113` |
| BPF filter build — arch check → per-range 6-insn ALLOW bypass blocks → 20-nr `jeq` chain → `RET_TRAP \| 0x5646` → else ALLOW; local UAPI-compatible structs (no header-version surprises) | `vfs_seccomp.c:188–312` |
| Trap set (20 arm64 nrs == dispatcher's handled set by construction) | `vfs_seccomp.c:219–240` |
| Install — constructor(102), env-gated `ALW_LD_FAST_SECCOMP=1` (strict); raw `prctl(PR_SET_NO_NEW_PRIVS)` + raw `seccomp(SET_MODE_FILTER)` (bypasses the TASK-057 fake seccomp/prctl PLT hooks); any failure → one-line warning to guest `/tmp/alw_seccomp.log` (raw syscalls, best effort) → continue **without** the trap, no crash | `vfs_seccomp.c:322–388` |
| Debug logging — build-gated `-DALW_SECCOMP_DEBUG` + runtime `ALW_LD_FAST_SECCOMP_DEBUG`; raw write to fd 2 (async-signal-safe; kept for future PC/ABI verification) | `vfs_seccomp.c:67–91` |
| Dispatcher — async-signal-safe: stack buffers + `vfs_raw_syscall6` + hand-rolled str/printf-free helpers only; `__thread` re-entrancy guard (forge `-ENOSYS` instead of recursing) | `vfs_seccomp.c:525–809` |
| SIGSYS disambiguation — `si_code == SYS_SECCOMP && si_errno == VFS_TRAP_MAGIC` → `vfs_seccomp_dispatch`; **any other SIGSYS (Android Zygote/app-domain blocks) keeps the historical `regs[0] = -ENOSYS`** | `vfs_core.c:259–279` |
| `sigaction`/`signal` preservation — SIGSYS override from guest code (e.g. bash's terminating handler) still blocked, now also protecting the trap dispatch | `vfs_core.c:303–317` |
| Alt-spelling exports for the handler's reverse translation | `vfs_core.c:37–38,389–390` |
| `VFS_TRAP_MAGIC 0x5646`, `SYS_SECCOMP` fallback, `g_vfs_seccomp_active`/`vfs_raw_syscall6`/`vfs_seccomp_dispatch` decls | `vfs_internal.h:63–65,296–314` |
| Build wiring | `build_vfs_preload.sh` uses the `vfs_*.c` glob — `vfs_seccomp.c` picked up automatically, no script change needed |

Handler modes (all verified by Probe A):

- **Mode 1 — path translation** (translate path arg(s), execute raw, forge `regs[0]`):
  `openat`(56, O_NOFOLLOW parity), `openat2`(437, `open_how.flags` O_NOFOLLOW parity; `how`
  struct passed through unmutated), `newfstatat`(79), `statx`(291), `faccessat`(48),
  `faccessat2`(439 → remap to 48 keeping AT_EACCESS — mirrors `vfs_exec_syscall.c`),
  `mkdirat`(34), `unlinkat`(35), `renameat`(38, both paths), `renameat2`(276, both + flags),
  `linkat`(37, both), `symlinkat`(36 — **linkpath translated, target verbatim** — PLT parity,
  §4.2), `fchmodat`(53), `fchownat`(54), `utimensat`(88), `statfs`(43), `chdir`(49, incl.
  translate-fail-fallback parity), `truncate`(45). Absolute paths translate via the mount
  table; relative/dirfd-bound paths pass through raw. Follow-resolution uses an async-safe
  `resolve_host_symlink` mirror (bounded hops, raw syscalls, stack buffers).
- **Mode 2 — result forging**: `getcwd`(17): raw execute into a stack buffer → reverse-translate
  host cwd → guest path into the caller's buffer; `readlinkat`(78): translate input +
  reverse-translate the returned target (host-rootfs and `/proc/{self,<pid>}/{fd,cwd}` results
  never leak `/data/`).
- **Mode 3 — success forging on EPERM**: `fchmodat`/`fchownat`: `-EPERM` → `0` (fake_id0
  parity, TASK-057 semantics).

Repo md5 (post-final-edit, pre-commit):
`vfs_seccomp.c b608d0f5fc3ab0ef5afa991e5b8ff953` · `vfs_core.c e37c8616f1fcb574258a2dd97e46e266` ·
`vfs_internal.h 2d1a93712c9ef9e489c678c648edded2`

## 4. On-device discoveries (the part the host testbed could not answer)

### 4.1 PC semantics — saved PC = SVC+4 (NOT classic arm64 re-execution)

The initial design assumed the classic arm64 seccomp-TRAP behavior (saved PC = the SVC
instruction; handler must `pc += 4` to avoid re-execution). **Device measurement disproved
this**: kernel 6.6.118 arm64 saves **PC = SVC+4** — the signal frame already points *past*
the trapped SVC. Proof (marker probe `t058d5.c` + debug build `libvfs_p2dbg.so`):

- A raw `svc #0` probe with an `adr` capturing the post-SVC address: the marker (post-svc
  address) equals `uc_mcontext.pc` in the signal frame — the kernel skipped the SVC itself.
- Debug dispatch log (`DISP-IN nr pc r0` / `DISP-OUT ret oldpc`, raw-write hex to fd 2):
  `nr=0x38` (56 = openat), `r0=-100` (the raw pre-translation errno) confirmed the
  `regs[0]`=x0 / `regs[8]`=x8 ABI layout and the trap path end-to-end.
- With the original `pc += 4` the probe crashed with layout-dependent SIGSEGV/garbage
  returns (skip-one-extra-instruction); after removing the adjustment + adding the
  `__thread` re-entrancy guard, the marker probe returned the correct fd, RC=0.

**Final resume contract (`vfs_seccomp.c:796–808`): `regs[0] = result`, NO pc adjustment** —
sigreturn resumes at the next instruction by itself. The comment in the code records the
measurement so the assumption is never silently reintroduced.

### 4.2 `symlinkat` target parity (PLT hook contract)

The PLT hook (`vfs_fs_stat.c:876–880`) translates **only the linkpath**; the symlink *target*
stays verbatim — a guest `readlink` must see the original target string, not a host path.
The first handler draft translated both → guest readlink saw `/data/...` (Probe T17b fail).
Fixed to linkpath-only; T17a/b/c green.

### 4.3 `linkat`/hardlink parity + environment limitation

Handler `linkat` mirrors the PLT hook: oldpath translated (with follow when
`AT_SYMLINK_FOLLOW`), newpath plain. **Hardlinks are denied in the app data dir by the
environment** — both PLT `link()` and raw `linkat` return EACCES identically (SELinux/kernel
deny on `run-as`-owned paths); this is *not* a handler bug. Probe T17d/e were therefore
restructured from "hardlink must succeed" to **view-consistency asserts**: raw verdict must
equal PLT verdict (T17d: `raw=-2` vs `plt_errno=13` under `=0` — the divergence the trap
closes; equal under `=1`). The `=0` run's T17d failure is direct evidence of the split-brain
the filter fixes.

## 5. Probe A — raw inline `svc #0` C probe (never through libc)

Probe `t058.c` (18 test groups) compiled in-guest, run via the current loader with
`LD_PRELOAD=<temp>/libvfs_p2.so`, `T058_HOST_EXPECT=<fakefs>`; every syscall issued via
inline-asm `svc #0` (no PLT hook in the path).

### 5.1 `ALW_LD_FAST_SECCOMP=1` — **48/48 PASS, RC=0** (final run, evidence capture)

```
== TASK-058 probe A (ALW_LD_FAST_SECCOMP=1) ==
PASS: T1a raw openat guest /tmp path rc>=0
PASS: T1b raw write
PASS: T1c raw close
PASS: T1d landed on host fakefs tmp
PASS: T1e guest view content matches
PASS: T2a raw openat2 guest path rc>=0 (kernel 437)
PASS: T2b landed on host fakefs tmp
PASS: T3a raw statx guest path rc=0
PASS: T3b statx size == 10
PASS: T4a raw newfstatat guest path rc=0
PASS: T5a raw mkdirat guest path rc=0
PASS: T5b landed on host fakefs
PASS: T6a raw unlinkat guest path rc=0
PASS: T6b gone from host fakefs
PASS: T6c gone from guest view
PASS: T7a raw renameat2 guest paths rc=0
PASS: T7b new name on host fakefs
PASS: T7c old name gone from host fakefs
PASS: T7d new name in guest view
PASS: T8a PLT open fd target
PASS: T8b raw readlinkat rc>0
PASS: T8c target == guest /tmp/alw_t058_e
PASS: T8d no host path leak
PASS: T9a raw statfs /tmp rc=0
PASS: T9b statfs bsize sane
PASS: T10a raw utimensat rc=0
PASS: T10b mtime == fixed time
PASS: T11a raw faccessat2 existing file rc=0
PASS: T12a PLT chdir /tmp
PASS: T12b raw getcwd rc>0
PASS: T12c getcwd == /tmp (guest)
PASS: T12d no host path leak
PASS: T13a PLT mkdir pre-create
PASS: T13b raw mkdirat same path == EEXIST (views agree)
PASS: T14a raw chdir /tmp rc=0
PASS: T14b PLT getcwd after raw chdir == /tmp
PASS: T15a pre-size 10
PASS: T15b raw truncate rc=0
PASS: T15c size now 0 (guest view)
PASS: T15d host fakefs size 0
PASS: T16a raw fchownat uid0 rc=0 (EPERM forged)
PASS: T17a raw symlinkat rc=0
PASS: T17b symlink target == guest path
PASS: T17c symlink on host fakefs
PASS: T17d raw linkat verdict == PLT link verdict (views agree)
PASS: T17e hardlink inode n/a (env denies hardlinks; raw+PLT agree)
PASS: T18a raw renameat rc=0
PASS: T18b new name guest view
----------------------------------------
RESULT: pass=48 fail=0
PROBE_A_RC=0 (SECCOMP=1)
```

Notes: T13b is the **split-brain consistency witness** — a dir pre-created via the PLT path
(guest view) must make the raw `mkdirat` return EEXIST too; under the trap both views agree.
T8c/T12d verify no `/data/` leak through raw `readlinkat`/`getcwd` results.

### 5.2 `ALW_LD_FAST_SECCOMP=0` baseline — 15/27, RC=1 (host view documented)

Same binary, filter off. The 27 failures are the documented split-brain:

- Every raw path syscall against a guest path fails on the **host** view (T1a, T2a, T3a, T4a,
  T5a, T6a, T7a–d, T10a, T11a, T15b, T16a, T17a, T18a) — ENOENT/EACCES against
  `/data/data/com.alw.workstation/files/...` (host `/tmp` is `drwxrwx--x shell:shell`,
  app-unwritable).
- **Host-path leaks**: T8c/T8d raw `readlinkat` returns `/data/data/com.alw.workstation/files/fakefs/tmp/alw_t058_e`;
  T12c/T12d raw `getcwd` returns `/data/data/com.alw.workstation/files/fakefs/tmp`.
- **Witness failure** T13b: raw `mkdirat` on the PLT-pre-created dir does *not* see EEXIST
  (different errno) — the two views disagree; this is exactly the class of inconsistency
  that makes Bun-class runtimes crash.
- **View divergence** T17d: `raw=-2` (ENOENT, host view) vs `plt_errno=13` (EACCES, guest
  view) — under `=1` both agree.

## 6. Probe B — `opencode --version` native loader-direct (TASK-055 harness)

Non-preloaded parent execs the current `lib_ld_fast.so` so `route_exec` never sees the Bun
class → no `lib_proot.so` involvement by construction; temp `libvfs_p2.so` preload;
split-brain trigger pre-created via the PLT path (`mkdir -p
/home/alw/.local/share/opencode/log`); opencode v2.1.4 resolves home via getpwuid (not
`$HOME`); the runtime-dir variant (`/tmp/opencode`) already existed in fakefs from earlier
sessions, guaranteeing the trigger.

| Run | Output |
|---|---|
| `=0` baseline | `PRECREATE_RC=0` → `Error: EEXIST: file already exists, mkdir '/tmp/opencode'` → **`PROBE_B_RC=1`** → `NO_PROOT_PROCESS` — the TASK-055 split-brain reproduced verbatim (raw check says "absent" (host view), PLT mkdir says "exists" (guest view)) |
| `=1` fixed | `PRECREATE_RC=0` → **`opencode v2.1.4`** → **`PROBE_B_RC=0`** → **`NO_PROOT_PROCESS`** — zero EEXIST traces; the trap makes the raw existence check and the PLT mkdir agree |

Both runs re-executed against the final staged build for a consistent evidence set.

## 7. Build + device constraint compliance

- In-guest build: repo sources (md5-verified transfer, §3) staged into temp
  `files/t058/`, built with guest gcc via the **current** loader
  (`/data/app/~~g2W9JFB5otdomxJEu9QWhA==/…/lib/arm64/lib_ld_fast.so`) mirroring
  `build_vfs_preload.sh` flags; `SO_BUILD_RC=0` + `SO_PRESENT`, `PROBE_BUILD_RC=0` +
  `PROBE_PRESENT`; zero warnings on the new code. Bootstrap preload for the gcc build =
  session `libvfs_preload.so` **read-only** (guest gcc needs it for `cc1`/`as` path
  translation); never written or replaced.
- Device env discipline: inline `VAR=VAL` prefixes only — toybox `env` treats arguments
  containing `=` as assignments (the `LIBDIR` path contains `==`); guest `LD_*` env would
  poison Android host binaries.
- Only `adb shell run-as com.alw.workstation …` used; **no** `adb install -r`, **no** session
  restart, **no** `am start`, **no** `input` events. App pid alive throughout; the user's
  notes session was untouched.
- Temp artifacts removed after verification: `files/t058/` (grep count 0) and
  `files/fakefs/tmp/alw_t058_*` (grep count 0). Session
  `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so` **never written**:
  md5 before = after = `98d29d508529c94b4b4746037fb98ce3` (verified post-cleanup, twice —
  once after the first probe round, once after the final evidence re-run).
- Device source tree `/usr/local/src/ld_fast/` inside the rootfs left untouched (repo is the
  source of truth — deliberate, out of temp scope).

## 8. Known quirks / follow-ups

- **Router auto-enable is a deliberate follow-up, not a gap**: activation is strict
  `ALW_LD_FAST_SECCOMP=1` for clean A/B. The Bun-class router gate
  (`vfs_exec_syscall.c:68–76` basename check) can flip the env on for `opencode`/`bun`/`bunx`
  once parity is accepted product-wide; the `static_proot` forced fallback stays as the
  kill-switch until then (matrix §10 Phase 2 item 4).
- Debug logging stays in `vfs_seccomp.c` (build-gated `-DALW_SECCOMP_DEBUG` + runtime
  `ALW_LD_FAST_SECCOMP_DEBUG`, raw write to fd 2) — it is what proved the PC semantics; keep
  it for future ABI verification. Zero cost when not built in.
- `sigaction`/`signal` preservation hooks (`vfs_core.c:303+`) block SIGSYS handler overrides
  from guest code — required for the trap to survive bash-style handlers; debug output had to
  go through the in-dispatch logging instead of a probe-installed SIGSYS handler.
- Hardlink creation in app-data dirs is environment-denied (EACCES for both PLT and raw —
  §4.3); relevant only if hardlink workflows on shared storage appear (matrix §12.5 decision
  stands).
- Probe cleanup note: crashed handler runs can leave pre-translation artifacts behind (the
  handler executes the raw syscall before a later failure); the probe pre-cleans every test
  path with raw `unlinkat` before starting — keep this pattern for future trap probes.